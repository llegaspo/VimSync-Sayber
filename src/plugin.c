#include <lauxlib.h>

static int vimsync_status(lua_State *L)
{
    lua_pushliteral(L, "Disconnected");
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
        {"status", vimsync_status},
        {NULL, NULL}
    };

    lua_newtable(L);
    for (const luaL_Reg *function = functions; function->name != NULL; function++) {
        lua_pushcfunction(L, function->func);
        lua_setfield(L, -2, function->name);
    }
    lua_pushvalue(L, -1);
    lua_setglobal(L, "VimSync");

    vim_command(L, "command! VimSyncStatus echo luaeval('VimSync.status()')");
    return 1;
}
