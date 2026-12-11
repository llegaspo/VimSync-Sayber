#include <errno.h>
#include <lauxlib.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Local text, pending edit, and last server snapshot. */
static struct sync_session {
    char *local_text;
    char *sent_text;
    char *server_text;
    bool dirty;
} session;

static int write_draft_text(int fd, const char *text)
{
    size_t remaining = strlen(text);
    while (remaining > 0) {
        ssize_t written = write(fd, text, remaining);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (written == 0) {
            errno = EIO;
            return -1;
        }
        text += written;
        remaining -= (size_t)written;
    }
    return 0;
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
    if (write_draft_text(fd, text) < 0 || fsync(fd) < 0) {
        error = errno;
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

static int vimsync_connect(lua_State *L)
{
    luaL_checkstring(L, 1);
    lua_pushliteral(L, "Connecting is not available yet");
    return 1;
}

static int vimsync_status(lua_State *L)
{
    lua_pushliteral(L, "Disconnected");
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

    free(session.local_text);
    free(session.sent_text);
    free(session.server_text);
    session = (struct sync_session){0};
    return 1;
}

static void vim_command(lua_State *L, const char *command)
{
    lua_getglobal(L, "vim");
    lua_getfield(L, -1, "command");
    lua_remove(L, -2);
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
