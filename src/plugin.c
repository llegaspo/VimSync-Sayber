/* Sync the editor buffer with the server. */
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

#define TIMER_INTERVAL_MS 75
#define CONNECT_TIMEOUT_MS 5000  /* Connection deadline. */
#define SAVE_TIMEOUT_MS 10000    /* Edit deadline. */
#define FLUSH_TIMEOUT_MS 2500    /* Write wait limit. */

static struct session {
    int fd;
    bool connecting;
    struct connection conn;
    struct message incoming;
    int64_t deadline;
    char *address;

    int buf;
    int timer;
    bool busy;

    char *local_text;
    char *server_text;
    char *sent_text;
    bool dirty;
    uint32_t revision;
} session = { .fd = -1, .timer = -1 };

static char status_message[ERROR_SIZE] = "Disconnected";
static char last_draft_path[PATH_MAX];

static char *copy_string(lua_State *L, const char *text)
{
    char *copy = strdup(text);
    if (copy == NULL) {
        luaL_error(L, "Out of memory");
    }
    return copy;
}

/* Write a private recovery draft. */
static int save_draft(lua_State *L, const char *text)
{
    const char *folder = getenv("TMPDIR");
    if (folder == NULL || folder[0] != '/') {
        folder = "/tmp";
    }

    char path[PATH_MAX];
    int length = snprintf(path, sizeof(path), "%s/vimsync-draft-XXXXXX", folder);
    if (length < 0 || (size_t)length >= sizeof(path)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    int fd = mkstemp(path);
    if (fd < 0) {
        return -1;
    }
    int saved_errno = 0;
    if (write_all(fd, text, strlen(text)) < 0 || fsync(fd) < 0) {
        saved_errno = errno;
    }
    if (close(fd) < 0 && saved_errno == 0) {
        saved_errno = errno;
    }
    if (saved_errno != 0) {
        unlink(path);
        errno = saved_errno;
        return -1;
    }

    strcpy(last_draft_path, path);
    char message[PATH_MAX + 32];
    snprintf(message, sizeof(message), "Local recovery copy: %s", path);
    editor_print(L, message);
    return 0;
}

/* Stop syncing and release the session. */
static void end_session(lua_State *L)
{
    if (session.fd >= 0) {
        close(session.fd);
    }
    session.fd = -1;

    if (session.timer >= 0) {
        editor_stop_timer(L, session.timer);
    }
    session.timer = -1;

    if (session.buf != 0 && editor_buffer_is_loaded(L, session.buf)) {
        editor_detach_buffer(L, session.buf);
    }

    connection_free(&session.conn);
    free(session.incoming.text);
    session.incoming.text = NULL;
    free(session.local_text);
    session.local_text = NULL;
    free(session.server_text);
    session.server_text = NULL;
    free(session.sent_text);
    session.sent_text = NULL;
    free(session.address);
    session.address = NULL;

    session.buf = 0;
    session.dirty = false;
    session.connecting = false;
    session.revision = 0;
}

/* Save a recovery draft before disconnecting. */
static void disconnect_with_error(lua_State *L, const char *reason)
{
    snprintf(status_message, sizeof(status_message), "Disconnected: %.230s", reason);

    bool has_unsaved_typing = session.dirty || session.sent_text != NULL;
    if (session.buf != 0 && has_unsaved_typing) {
        if (session.local_text != NULL && save_draft(L, session.local_text) < 0) {
            editor_print(L, "Could not save local recovery copy; use :write! /path/to/draft");
        }
        if (editor_buffer_is_loaded(L, session.buf)) {
            editor_set_modified(L, session.buf, 1);
        }
    }

    end_session(L);
    editor_print(L, status_message);
}

static int check_buffer_for_changes(lua_State *L, char *error)
{
    if (session.buf == 0) {
        return 0;
    }
    if (!editor_buffer_is_loaded(L, session.buf)) {
        strcpy(error, "Shared buffer was unloaded");
        return -1;
    }

    char *text = editor_read_buffer(L, session.buf, error);
    if (text == NULL) {
        return -1;
    }

    if (strcmp(text, session.local_text) != 0) {
        free(session.local_text);
        session.local_text = text;
        session.dirty = true;
    } else {
        free(text);
    }
    return 0;
}

/* Send one edit at a time. */
static int send_edit_if_needed(lua_State *L)
{
    if (!session.dirty || session.sent_text != NULL) {
        return 0;
    }

    if (strcmp(session.local_text, session.server_text) != 0) {
        if (queue_message(&session.conn, MSG_EDIT, session.revision, session.local_text) < 0) {
            return -1;
        }
        session.sent_text = copy_string(L, session.local_text);
        session.deadline = current_time_ms() + SAVE_TIMEOUT_MS;
    } else {
        editor_set_modified(L, session.buf, 0);
    }
    session.dirty = false;
    return 0;
}

/* Validate the snapshot and match the acknowledgement. */
static bool message_makes_sense(const struct message *msg)
{
    if (msg->type != MSG_STATE && msg->type != MSG_SAVED) {
        return false;
    }
    if (msg->revision == 0 || msg->revision < session.revision) {
        return false;
    }
    if (!is_valid_text(msg->text, msg->length)) {
        return false;
    }
    if (msg->type == MSG_SAVED) {
        if (session.sent_text == NULL || strcmp(session.sent_text, msg->text) != 0) {
            return false;
        }
    }
    return true;
}

static bool would_lose_typing(const char *new_text)
{
    bool has_unsaved_typing = session.dirty || session.sent_text != NULL;
    return has_unsaved_typing &&
           strcmp(session.local_text, new_text) != 0 &&
           strcmp(session.local_text, session.server_text) != 0;
}

static void show_server_text(lua_State *L, const char *text, bool first_message)
{
    if (first_message || strcmp(session.local_text, text) != 0) {
        editor_replace_buffer(L, session.buf, text);
        char *new_local = copy_string(L, text);
        free(session.local_text);
        session.local_text = new_local;
    } else {
        editor_set_modified(L, session.buf, 0);
    }
    session.dirty = false;
}

static int handle_server_message(lua_State *L, struct message *msg, char *error)
{
    if (msg->type == MSG_FAILURE) {
        snprintf(error, ERROR_SIZE, "%s", msg->text);
        return -1;
    }
    if (!message_makes_sense(msg)) {
        strcpy(error, "Invalid server snapshot");
        return -1;
    }

    bool is_saved = (msg->type == MSG_SAVED);
    bool first_message = (session.buf == 0);

    if (first_message) {
        session.buf = editor_open_shared_tab(L, session.address);
        session.local_text = copy_string(L, "");
    } else if (!is_saved && would_lose_typing(msg->text)) {
        /* Save unsent typing before applying a peer edit. */
        if (save_draft(L, session.local_text) < 0) {
            strcpy(error, "Could not preserve local edits before a remote replacement");
            return -1;
        }
    }

    /* Keep newer typing when an older edit is acknowledged. */
    if (!is_saved || !session.dirty) {
        show_server_text(L, msg->text, first_message);
    }

    /* Take ownership of the received text. */
    free(session.server_text);
    session.server_text = msg->text;
    msg->text = NULL;
    session.revision = msg->revision;

    if (is_saved) {
        free(session.sent_text);
        session.sent_text = NULL;
    }
    if (first_message) {
        editor_print(L, "Connected. Changes sync automatically.");
    }
    return 0;
}

static int connection_error(char *error)
{
    snprintf(error, ERROR_SIZE, "Connection: %s", strerror(errno));
    return -1;
}

static bool waiting_for_server(void)
{
    return session.buf == 0 || session.sent_text != NULL;
}

static int wait_for_socket(int wait_ms)
{
    struct pollfd pfd;
    pfd.fd = session.fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    if (session.connecting || session.conn.outgoing.length > 0) {
        pfd.events |= POLLOUT;
    }

    int ready = poll(&pfd, 1, wait_ms);
    if (ready < 0 && errno == EINTR) {
        return 0;
    }
    if (ready <= 0) {
        return ready;
    }
    return pfd.revents;
}

static int receive_messages(lua_State *L, char *error)
{
    if (receive_bytes(&session.conn, session.fd) < 0) {
        return connection_error(error);
    }
    while (true) {
        /* Keep the message in session state for error cleanup. */
        int result = next_message(&session.conn, &session.incoming);
        if (result == 0) {
            return 0;
        }
        if (result < 0) {
            return connection_error(error);
        }
        int handled = handle_server_message(L, &session.incoming, error);
        free(session.incoming.text);
        session.incoming.text = NULL;
        if (handled < 0) {
            return -1;
        }
    }
}

static int sync_with_server(lua_State *L, int timeout_ms, char *error)
{
    if (check_buffer_for_changes(L, error) < 0) {
        return -1;
    }

    /* Drain socket traffic in bounded steps. */
    int wait_ms = timeout_ms;
    for (int round = 0; round < 64; round++) {
        if (send_edit_if_needed(L) < 0) {
            return connection_error(error);
        }
        if (waiting_for_server() && current_time_ms() >= session.deadline) {
            strcpy(error, "Timed out waiting for the server");
            return -1;
        }

        int events = wait_for_socket(wait_ms);
        wait_ms = 0;
        if (events < 0) {
            return connection_error(error);
        }
        if (events == 0) {
            return 0;
        }

        if (session.connecting) {
            if (finish_connecting(session.fd) < 0) {
                return connection_error(error);
            }
            session.connecting = false;
        }
        if ((events & POLLOUT) && send_bytes(&session.conn, session.fd) < 0) {
            return connection_error(error);
        }
        if ((events & (POLLIN | POLLHUP)) && receive_messages(L, error) < 0) {
            return -1;
        }
        if (events & (POLLERR | POLLNVAL)) {
            errno = ECONNRESET;
            return connection_error(error);
        }
    }
    return 0;
}

static int sync_step_for_pcall(lua_State *L)
{
    char error[ERROR_SIZE];
    int timeout_ms = (int)lua_tointeger(L, 1);
    if (sync_with_server(L, timeout_ms, error) < 0) {
        return luaL_error(L, "%s", error);
    }
    return 0;
}

/* Run one sync step with Lua error handling. */
static int sync_once(lua_State *L, int timeout_ms)
{
    lua_pushcfunction(L, sync_step_for_pcall);
    lua_pushinteger(L, timeout_ms);

    session.busy = true;
    int failed = lua_pcall(L, 1, 0, 0);
    session.busy = false;

    if (failed) {
        disconnect_with_error(L, lua_tostring(L, -1));
        lua_pop(L, 1);
        return -1;
    }
    return 0;
}

/* Poll for edits and replies every 75 ms. */
static int on_timer(lua_State *L)
{
    if (session.fd >= 0 && !session.busy) {
        sync_once(L, 0);
    }
    return 0;
}

/* Wait up to 2.5 seconds for pending writes. */
static int flush_pending_edits(lua_State *L)
{
    int64_t give_up_at = current_time_ms() + FLUSH_TIMEOUT_MS;
    while (current_time_ms() < give_up_at) {
        if (sync_once(L, 50) < 0) {
            return -1;
        }
        bool all_saved = !session.dirty &&
                         session.sent_text == NULL &&
                         session.conn.outgoing.length == 0;
        if (all_saved) {
            return 0;
        }
    }

    disconnect_with_error(L, "Save acknowledgement timed out");
    return -1;
}

static int vimsync_connect(lua_State *L)
{
    const char *address_text = luaL_checkstring(L, 1);
    if (session.fd >= 0) {
        return luaL_error(L, "Use :VimSyncDisconnect before joining another file");
    }

    struct address address;
    if (parse_address(address_text, &address) < 0) {
        return luaL_error(L, "Use IP:/absolute/server/path or IP:port:/absolute/server/path");
    }

    int fd = connect_to_server(address.host, address.port);
    if (fd < 0) {
        return luaL_error(L, "Connect: %s", strerror(errno));
    }

    session.fd = fd;
    session.address = copy_string(L, address_text);
    session.connecting = true;
    session.deadline = current_time_ms() + CONNECT_TIMEOUT_MS;

    /* Request the document and start the sync timer. */
    bool ok = queue_message(&session.conn, MSG_OPEN, 0, address.path) == 0;
    if (ok) {
        session.timer = editor_start_timer(L, TIMER_INTERVAL_MS, on_timer);
        ok = session.timer >= 0;
    }
    if (!ok) {
        end_session(L);
        return luaL_error(L, "Could not initialize session");
    }

    sync_once(L, 0);
    lua_pushboolean(L, session.fd >= 0);
    return 1;
}

static int vimsync_save(lua_State *L)
{
    if (session.busy || session.fd < 0 || session.buf != luaL_checkinteger(L, 1)) {
        return luaL_error(L, "Disconnected buffer. Use :write! /path/to/draft");
    }
    if (flush_pending_edits(L) < 0) {
        return luaL_error(L, "%s", status_message);
    }
    return 0;
}

static int vimsync_disconnect(lua_State *L)
{
    if (session.fd < 0 || session.busy) {
        return 0;
    }
    if (session.buf != 0 && flush_pending_edits(L) < 0) {
        return 0;
    }
    end_session(L);
    strcpy(status_message, "Disconnected");
    return 0;
}

static int vimsync_detach(lua_State *L)
{
    if (session.buf == luaL_checkinteger(L, 1)) {
        return vimsync_disconnect(L);
    }
    return 0;
}

static int vimsync_status(lua_State *L)
{
    if (session.fd >= 0 && !session.busy) {
        sync_once(L, 0);
    }

    char status[MAX_PATH_LENGTH + PATH_MAX + 256];
    if (session.fd < 0) {
        snprintf(status, sizeof(status), "%s", status_message);
    } else if (session.buf == 0) {
        snprintf(status, sizeof(status), "Connecting to %s", session.address);
    } else {
        const char *state = "synced";
        if (session.dirty || session.sent_text != NULL) {
            state = "saving";
        }
        snprintf(status, sizeof(status), "%s | revision %u | %s",
                 session.address, session.revision, state);
    }

    if (last_draft_path[0] != '\0') {
        size_t used = strlen(status);
        snprintf(status + used, sizeof(status) - used, " | recovery %s", last_draft_path);
    }

    lua_pushstring(L, status);
    return 1;
}

int luaopen_vimsync(lua_State *L)
{
    static const luaL_Reg functions[] = {
        {"connect", vimsync_connect},
        {"save", vimsync_save},
        {"disconnect", vimsync_disconnect},
        {"detach", vimsync_detach},
        {"status", vimsync_status},
        {NULL, NULL}
    };

    lua_newtable(L);
    for (int i = 0; functions[i].name != NULL; i++) {
        lua_pushcfunction(L, functions[i].func);
        lua_setfield(L, -2, functions[i].name);
    }
    lua_pushvalue(L, -1);
    lua_setglobal(L, "VimSync");

    editor_run_command(L, "command! -nargs=1 VimSync call luaeval('VimSync.connect(_A)', <q-args>)");
    editor_run_command(L, "command! VimSyncStatus echo luaeval('VimSync.status()')");
    editor_run_command(L, "command! VimSyncDisconnect lua VimSync.disconnect()");

    /* Flush edits before quitting. */
    editor_run_command(L, "augroup VimSyncEvents");
    editor_run_command(L, "autocmd! VimLeavePre");
    editor_run_command(L, "autocmd VimLeavePre * lua VimSync.disconnect()");
    editor_run_command(L, "augroup END");
    return 1;
}
