#include <errno.h>
#include <lauxlib.h>
#include <limits.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "edit.h"
#include "editor.h"
#include "network.h"
#include "protocol.h"

#define OPEN_TIMEOUT_MS 5000
#define SYNC_INTERVAL_MS 75
#define TYPING_PAUSE_MS 300
#define MAX_BATCH_MS 1000
#define SAVE_TIMEOUT_MS 10000

static struct sync_session {
    int fd;
    int buffer;
    int timer;
    uint32_t revision;
    struct connection conn;
    struct message incoming;
    // Local text, pending edit, and last server snapshot.
    char *local_text;
    char *sent_text;
    char *server_text;
    struct edit_positions positions;
    size_t sent_end;
    bool inserting;
    int64_t first_change_ms;
    int64_t last_change_ms;
    bool dirty;
} session = {.fd = -1, .timer = -1};

static int save_draft(const char *text, char path[PATH_MAX]);

static void push_vim_function(lua_State *L, const char *name)
{
    lua_getglobal(L, "vim");
    lua_getfield(L, -1, name);
    lua_remove(L, -2);
}

static void vim_command(lua_State *L, const char *command)
{
    push_vim_function(L, "command");
    lua_pushstring(L, command);
    lua_call(L, 1, 0);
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

static void locate_local_edit(lua_State *L, const char *base)
{
    bool typing = strlen(session.local_text) > strlen(base);
    size_t cursor = editor_cursor(L, session.buffer, session.local_text, typing);
    session.positions.start = edit_start(base, session.local_text, cursor);
}

static void refresh_local_text(lua_State *L)
{
    if (session.buffer != 0) {
        char error[ERROR_SIZE];
        char *text = editor_read_buffer(L, session.buffer, error);
        if (text == NULL) {
            luaL_error(L, "%s", error);
            return;
        }
        // Vim keeps a placeholder line when the buffer is emptied.
        if ((strcmp(text, "\n") == 0 || strcmp(text, "\r\n") == 0) &&
            session.local_text != NULL && strcmp(text, session.local_text) != 0 &&
            editor_line_count(L, session.buffer) == 1) {
            text[0] = '\0';
        }
        if (session.local_text != NULL && strcmp(text, session.local_text) == 0) {
            free(text);
            return;
        }

        if (!session.positions.typing && !session.dirty && session.sent_text == NULL) {
            session.positions.typing_end = 0;
        }
        session.positions.typing = session.inserting;
        free(session.local_text);
        session.local_text = text;
        locate_local_edit(L, session.server_text);
        // Only local typing restarts the pause. Peer updates can arrive at any time.
        session.last_change_ms = current_time_ms();
        if (!session.dirty) {
            session.first_change_ms = session.last_change_ms;
        }
        const char *known = session.sent_text != NULL ? session.sent_text : session.server_text;
        session.dirty = strcmp(text, known) != 0;
    }
}

static bool batch_ready(void)
{
    int64_t now = current_time_ms();
    return now - session.last_change_ms >= TYPING_PAUSE_MS ||
           now - session.first_change_ms >= MAX_BATCH_MS;
}

static void send_local_edit(lua_State *L, bool saving)
{
    if (session.dirty && session.sent_text == NULL && (saving || batch_ready())) {
        char *sent = strdup(session.local_text);
        if (sent == NULL) {
            luaL_error(L, "Could not copy the edit");
            return;
        }
        size_t queued = session.conn.outgoing.length;
        if (queue_message_at(&session.conn, MSG_EDIT, session.revision,
                             sent, session.positions.start) < 0) {
            int queue_error = errno;
            session.conn.outgoing.length = queued;
            free(sent);
            luaL_error(L, "Could not queue the edit: %s", strerror(queue_error));
            return;
        }
        session.sent_text = sent;
        session.dirty = false;
        // More keys may arrive before SAVED, so remember this batch's end now.
        session.sent_end = 0;
        if (session.positions.typing) {
            session.sent_end = insertion_end(session.server_text, sent, session.positions.start);
        }
    }

    if (send_bytes(&session.conn, session.fd) < 0) {
        luaL_error(L, "Could not send the edit: %s", strerror(errno));
    }
}

static int on_insert_mode(lua_State *L)
{
    session.inserting = lua_toboolean(L, 1);
    if (!session.inserting) {
        // Keep the last keys with their batch even if Escape beats the timer.
        refresh_local_text(L);
        session.positions.typing = false;
        if (!session.dirty) {
            session.sent_end = 0;
        }
    }
    return 0;
}

static void open_shared_buffer(lua_State *L)
{
    vim_command(L, "noautocmd keepalt tabnew");
    vim_command(L, "setlocal buftype=acwrite bufhidden=hide noswapfile nomodeline nofixendofline");
    push_vim_function(L, "call");
    lua_pushliteral(L, "bufnr");
    lua_pushliteral(L, "%");
    lua_call(L, 2, 1);
    session.buffer = (int)lua_tointeger(L, -1);
    lua_pop(L, 1);
    char command[128];
    snprintf(command, sizeof(command), "silent noautocmd file vimsync://buffer/%d", session.buffer);
    vim_command(L, command);
    snprintf(command, sizeof(command),
             "autocmd VimSyncWrites BufWriteCmd <buffer=%d> lua VimSync.save(%d)",
             session.buffer, session.buffer);
    vim_command(L, command);
    snprintf(command, sizeof(command),
             "autocmd VimSyncWrites InsertEnter <buffer=%d> lua VimSync.typing(true)",
             session.buffer);
    vim_command(L, command);
    snprintf(command, sizeof(command),
             "autocmd VimSyncWrites InsertLeave <buffer=%d> lua VimSync.typing(false)",
             session.buffer);
    vim_command(L, command);
}

static void set_modified(lua_State *L, bool modified)
{
    push_vim_function(L, "call");
    lua_pushliteral(L, "setbufvar");
    lua_pushinteger(L, session.buffer);
    lua_pushliteral(L, "&modified");
    lua_pushinteger(L, modified);
    lua_call(L, 4, 0);
}

static void apply_update(lua_State *L, const struct message *message)
{
    if (session.buffer == 0) {
        open_shared_buffer(L);
        session.local_text = strdup(message->text);
        if (session.local_text == NULL) {
            luaL_error(L, "Could not copy the server snapshot");
            return;
        }
        editor_replace_buffer(L, session.buffer, session.local_text);
        return;
    }

    session.positions.cursor = editor_cursor(L, session.buffer, session.local_text, false);
    char *merged = merge_edit(session.server_text, session.local_text, message->text,
                              message->start, &session.positions);
    if (merged == NULL) {
        luaL_error(L, "Could not combine the edits within the text and size limits");
        return;
    }
    free(session.local_text);
    session.local_text = merged;
    session.dirty = strcmp(merged, message->text) != 0;
    editor_replace_buffer(L, session.buffer, merged);
    editor_move_cursor(L, merged, session.positions.cursor);
    if (session.dirty) {
        set_modified(L, true);
    }
}

static void handle_server_reply(lua_State *L, struct message *message)
{
    if (message->type == MSG_FAILURE) {
        luaL_error(L, "%s", message->text);
        return;
    }
    // Earlier STATE messages have already moved our typing into place.
    if (message->type == MSG_RETRY) {
        if (session.sent_text == NULL || message->revision != session.revision ||
            message->length != 0) {
            luaL_error(L, "Unexpected retry");
            return;
        }
        free(session.sent_text);
        session.sent_text = NULL;
        session.dirty = strcmp(session.local_text, session.server_text) != 0;
        free(message->text);
        message->text = NULL;
        return;
    }
    if ((message->type != MSG_STATE && message->type != MSG_SAVED) ||
        message->revision == 0 || message->revision < session.revision ||
        !is_valid_text(message->text, message->length)) {
        luaL_error(L, "Invalid server snapshot");
        return;
    }

    if (message->type == MSG_SAVED) {
        if (session.sent_text == NULL || strcmp(session.sent_text, message->text) != 0) {
            luaL_error(L, "Save acknowledgement does not match the edit");
            return;
        }
        free(session.sent_text);
        session.sent_text = NULL;
        session.positions.typing_end = session.sent_end;
        // The user may have typed more while the save was on its way.
        session.dirty = strcmp(session.local_text, message->text) != 0;
        if (session.dirty) {
            locate_local_edit(L, message->text);
        } else {
            set_modified(L, false);
        }
    } else {
        apply_update(L, message);
    }

    session.revision = message->revision;
    free(session.server_text);
    session.server_text = message->text;
    message->text = NULL;
}

static void receive_server_replies(lua_State *L)
{
    if (receive_bytes(&session.conn, session.fd) < 0) {
        luaL_error(L, "Could not receive server replies: %s", strerror(errno));
        return;
    }
    int result;
    while ((result = next_message(&session.conn, &session.incoming)) > 0) {
        handle_server_reply(L, &session.incoming);
    }
    if (result < 0) {
        luaL_error(L, "Could not read server reply: %s", strerror(errno));
    }
}

static int sync_once(lua_State *L)
{
    bool saving = lua_toboolean(L, 1);
    refresh_local_text(L);
    receive_server_replies(L);
    send_local_edit(L, saving);
    return 0;
}

static bool has_pending_text(void)
{
    return session.local_text != NULL && (session.dirty || session.sent_text != NULL);
}

static void end_session(lua_State *L)
{
    if (session.fd >= 0) {
        close(session.fd);
        session.fd = -1;
    }
    stop_sync_timer(L);

    int buffer = session.buffer;
    connection_free(&session.conn);
    free(session.incoming.text);
    free(session.local_text);
    free(session.sent_text);
    free(session.server_text);
    session = (struct sync_session){.fd = -1, .timer = -1};

    if (buffer != 0) {
        vim_command(L, "autocmd! VimSyncWrites");
        if (editor_buffer_is_loaded(L, buffer)) {
            push_vim_function(L, "call");
            lua_pushliteral(L, "setbufvar");
            lua_pushinteger(L, buffer);
            lua_pushliteral(L, "&buftype");
            lua_pushliteral(L, "");
            lua_call(L, 4, 0);
        }
    }
}

static void disconnect_after_error(lua_State *L)
{
    char path[PATH_MAX];
    bool pending = has_pending_text();
    bool saved = pending && save_draft(session.local_text, path) == 0;
    end_session(L);

    if (pending) {
        lua_getglobal(L, "print");
        if (saved) {
            lua_pushfstring(L, "VimSync recovery draft: %s", path);
        } else {
            lua_pushliteral(L, "Could not save a recovery draft. Write the buffer to a local file.");
        }
        lua_call(L, 1, 0);
    }
}

static int run_sync_step(lua_State *L, bool saving)
{
    lua_pushcfunction(L, sync_once);
    lua_pushboolean(L, saving);
    if (lua_pcall(L, 1, 0, 0) != 0) {
        disconnect_after_error(L);
        return -1;
    }
    return 0;
}

static int on_sync_timer(lua_State *L)
{
    if (session.fd >= 0 && run_sync_step(L, false) < 0) {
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
    }
    lua_pushstring(L, status);
    return 1;
}

static int vimsync_save(lua_State *L)
{
    int buffer = (int)luaL_checkinteger(L, 1);
    if (session.fd < 0 || session.timer < 0 || buffer != session.buffer) {
        return luaL_error(L, "Shared buffer is not connected");
    }

    int64_t deadline = current_time_ms() + SAVE_TIMEOUT_MS;
    for (;;) {
        if (run_sync_step(L, true) < 0) {
            return lua_error(L);
        }
        if (!session.dirty && session.sent_text == NULL) {
            set_modified(L, false);
            return 0;
        }

        int64_t remaining = deadline - current_time_ms();
        if (remaining <= 0) {
            lua_pushliteral(L, "Timed out waiting for SAVED");
            disconnect_after_error(L);
            return lua_error(L);
        }

        struct pollfd socket = {.fd = session.fd, .events = POLLIN};
        if (session.conn.outgoing.length > 0) {
            socket.events |= POLLOUT;
        }
        if (poll(&socket, 1, (int)remaining) < 0 && errno != EINTR) {
            lua_pushfstring(L, "Could not wait for SAVED: %s", strerror(errno));
            disconnect_after_error(L);
            return lua_error(L);
        }
    }
}

static int vimsync_disconnect(lua_State *L)
{
    // The user can disconnect before the timer sees the last few keys.
    refresh_local_text(L);
    if (has_pending_text()) {
        char path[PATH_MAX];
        if (save_draft(session.local_text, path) < 0) {
            return luaL_error(L, "Could not save a recovery draft: %s", strerror(errno));
        }
        lua_pushfstring(L, "Recovery draft: %s", path);
    } else {
        lua_pushliteral(L, "Disconnected");
    }

    end_session(L);
    return 1;
}

int luaopen_vimsync(lua_State *L)
{
    static const luaL_Reg functions[] = {
        {"connect", vimsync_connect},
        {"status", vimsync_status},
        {"save", vimsync_save},
        {"typing", on_insert_mode},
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

    vim_command(L, "augroup VimSyncWrites");
    vim_command(L, "augroup END");
    vim_command(L, "command! -nargs=1 VimSync echo luaeval('VimSync.connect(_A)', <q-args>)");
    vim_command(L, "command! VimSyncStatus echo luaeval('VimSync.status()')");
    vim_command(L, "command! VimSyncDisconnect echo luaeval('VimSync.disconnect()')");
    return 1;
}
