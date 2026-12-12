#include <errno.h>
#include <lauxlib.h>
#include <limits.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "editor.h"
#include "network.h"
#include "protocol.h"

#define OPEN_TIMEOUT_MS 5000
#define SYNC_INTERVAL_MS 75

static struct sync_session {
    int fd;
    int buffer;
    int timer;
    uint32_t revision;
    struct connection conn;
    // Local text, pending edit, and last server snapshot.
    char *local_text;
    char *sent_text;
    char *server_text;
    bool dirty;
} session = {.fd = -1, .timer = -1};

static void push_vim_function(lua_State *L, const char *name)
{
    lua_getglobal(L, "vim");
    lua_getfield(L, -1, name);
    lua_remove(L, -2);
}

static void stop_sync_timer(lua_State *L)
{
    if (session.timer >= 0) {
        push_vim_function(L, "call");
        lua_pushliteral(L, "timer_stop");
        lua_pushinteger(L, session.timer);
        session.timer = -1;
        lua_call(L, 2, 0);
    }
}

static int sync_buffer(lua_State *L)
{
    char error[ERROR_SIZE];
    char *text = editor_read_buffer(L, session.buffer, error);
    if (text == NULL) {
        return luaL_error(L, "%s", error);
    }

    free(session.local_text);
    session.local_text = text;
    const char *known = session.sent_text != NULL ? session.sent_text : session.server_text;
    session.dirty = strcmp(text, known) != 0;

    if (session.dirty && session.sent_text == NULL) {
        char *sent = strdup(text);
        if (sent == NULL) {
            return luaL_error(L, "Could not copy the edit");
        }
        size_t queued = session.conn.outgoing.length;
        if (queue_message(&session.conn, MSG_EDIT, session.revision, sent) < 0) {
            int queue_error = errno;
            session.conn.outgoing.length = queued;
            free(sent);
            return luaL_error(L, "Could not queue the edit: %s", strerror(queue_error));
        }
        session.sent_text = sent;
        session.dirty = false;
    }

    if (send_bytes(&session.conn, session.fd) < 0) {
        return luaL_error(L, "Could not send the edit: %s", strerror(errno));
    }
    return 0;
}

static int on_sync_timer(lua_State *L)
{
    // Wait for the server's initial file before reading a buffer.
    if (session.fd < 0 || session.buffer == 0 || session.server_text == NULL) {
        return 0;
    }

    lua_pushcfunction(L, sync_buffer);
    if (lua_pcall(L, 0, 0, 0) != 0) {
        stop_sync_timer(L);
        return lua_error(L);
    }
    return 0;
}

static int start_sync_timer(lua_State *L)
{
    push_vim_function(L, "call");
    lua_pushliteral(L, "timer_start");
    lua_pushinteger(L, SYNC_INTERVAL_MS);
    lua_pushcfunction(L, on_sync_timer);

    push_vim_function(L, "dict");
    lua_newtable(L);
    lua_pushinteger(L, -1);
    lua_setfield(L, -2, "repeat");
    lua_call(L, 1, 1);
    lua_call(L, 4, 1);
    return 1;
}

static int save_draft(const char *text, char path[PATH_MAX])
{
    const char *folder = getenv("TMPDIR");
    if (folder == NULL || folder[0] != '/') {
        folder = "/tmp";
    }

    int length = snprintf(path, PATH_MAX, "%s/vimsync-draft-XXXXXX", folder);
    if (length < 0 || length >= PATH_MAX) {
        errno = ENAMETOOLONG;
        return -1;
    }
    int fd = mkstemp(path);
    if (fd < 0) {
        return -1;
    }

    int error = 0;
    if (write_all(fd, text, strlen(text)) < 0 || fsync(fd) < 0) {
        error = errno != 0 ? errno : EIO;
    }
    if (close(fd) < 0 && error == 0) {
        error = errno;
    }
    if (error != 0) {
        unlink(path);
        errno = error;
        return -1;
    }
    return 0;
}

static int wait_for_open_socket(int fd, int64_t deadline)
{
    struct pollfd socket = {.fd = fd, .events = POLLOUT};
    for (;;) {
        int64_t remaining = deadline - current_time_ms();
        if (remaining <= 0) {
            errno = ETIMEDOUT;
            return -1;
        }

        int ready = poll(&socket, 1, (int)remaining);
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ready <= 0) {
            if (ready == 0) {
                errno = ETIMEDOUT;
            }
            return -1;
        }
        if (socket.revents & POLLOUT) {
            return 0;
        }
        if (finish_connecting(fd) == 0) {
            errno = ECONNRESET;
        }
        return -1;
    }
}

static int send_open_request(int fd, const char *path)
{
    struct connection conn = {0};
    int result = queue_message(&conn, MSG_OPEN, 0, path);
    int64_t deadline = current_time_ms() + OPEN_TIMEOUT_MS;
    if (result == 0 &&
        (wait_for_open_socket(fd, deadline) < 0 || finish_connecting(fd) < 0)) {
        result = -1;
    }
    while (result == 0 && conn.outgoing.length > 0) {
        result = send_bytes(&conn, fd);
        if (result == 0 && conn.outgoing.length > 0) {
            result = wait_for_open_socket(fd, deadline);
        }
    }

    int error = errno;
    connection_free(&conn);
    errno = error;
    return result;
}

static int vimsync_connect(lua_State *L)
{
    const char *target = luaL_checkstring(L, 1);
    if (session.fd >= 0) {
        return luaL_error(L, "Use :VimSyncDisconnect before joining another file");
    }

    struct address address;
    if (parse_address(target, &address) < 0) {
        return luaL_error(L, "Use IP:/absolute/server/path or IP:port:/absolute/server/path");
    }

    int fd = connect_to_server(address.host, address.port);
    if (fd < 0) {
        return luaL_error(L, "Connect: %s", strerror(errno));
    }
    if (send_open_request(fd, address.path) < 0) {
        int error = errno;
        close(fd);
        return luaL_error(L, "Open request: %s", strerror(error));
    }

    lua_pushcfunction(L, start_sync_timer);
    if (lua_pcall(L, 0, 1, 0) != 0) {
        close(fd);
        return lua_error(L);
    }
    int timer = (int)lua_tointeger(L, -1);
    lua_pop(L, 1);
    if (timer <= 0) {
        close(fd);
        return luaL_error(L, "Could not start the sync timer");
    }

    session.fd = fd;
    session.timer = timer;
    lua_pushliteral(L, "Requested file from server");
    return 1;
}

static int vimsync_status(lua_State *L)
{
    const char *status = "Disconnected";
    if (session.fd >= 0) {
        status = session.buffer == 0 ? "Waiting for file" : "Connected";
        if (session.timer < 0) {
            status = "Sync paused";
        }
    }
    lua_pushstring(L, status);
    return 1;
}

static int vimsync_disconnect(lua_State *L)
{
    if (session.local_text != NULL && (session.dirty || session.sent_text != NULL)) {
        char path[PATH_MAX];
        if (save_draft(session.local_text, path) < 0) {
            return luaL_error(L, "Could not save a recovery draft: %s", strerror(errno));
        }
        lua_pushfstring(L, "Recovery draft: %s", path);
    } else {
        lua_pushliteral(L, "Disconnected");
    }

    stop_sync_timer(L);
    if (session.fd >= 0) {
        close(session.fd);
    }
    connection_free(&session.conn);
    free(session.local_text);
    free(session.sent_text);
    free(session.server_text);
    session = (struct sync_session){.fd = -1, .timer = -1};
    return 1;
}

static void vim_command(lua_State *L, const char *command)
{
    push_vim_function(L, "command");
    lua_pushstring(L, command);
    lua_call(L, 1, 0);
}

int luaopen_vimsync(lua_State *L)
{
    static const luaL_Reg functions[] = {
        {"connect", vimsync_connect},
        {"status", vimsync_status},
        {"disconnect", vimsync_disconnect},
        {NULL, NULL}
    };

    lua_newtable(L);
    for (const luaL_Reg *function = functions; function->name != NULL; function++) {
        lua_pushcfunction(L, function->func);
        lua_setfield(L, -2, function->name);
    }
    lua_pushvalue(L, -1);
    lua_setglobal(L, "VimSync");

    vim_command(L, "command! -nargs=1 VimSync echo luaeval('VimSync.connect(_A)', <q-args>)");
    vim_command(L, "command! VimSyncStatus echo luaeval('VimSync.status()')");
    vim_command(L, "command! VimSyncDisconnect echo luaeval('VimSync.disconnect()')");
    return 1;
}
