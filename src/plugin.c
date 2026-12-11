#include <lauxlib.h>
#include <stdbool.h>
#include <stdlib.h>

/* Local text, pending edit, and last server snapshot. */
static struct sync_session {
    char *local_text;
    char *sent_text;
    char *server_text;
    bool dirty;
} session;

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
    lua_pushliteral(L, "Disconnected");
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
