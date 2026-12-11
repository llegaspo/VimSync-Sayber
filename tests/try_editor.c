/*
  try_editor.c - try the editor helpers in a real Vim.
  Temporary ra ni. Member 5's two-Vim test replaces it in phase 2.

  Build from the repo root:
  cc -std=c11 -Wall -Wextra -Wpedantic -fPIC -shared -Isrc tests/try_editor.c
  src/editor.c -o /tmp/try_editor.so $(pkg-config --cflags --libs lua5.5)

  This cc line is for Vim with Lua 5.5. Check yours with :lua print(_VERSION).
  If it says Lua 5.1, your Vim uses LuaJIT, so write luajit instead of lua5.5.

  In Vim:
  :lua assert(package.loadlib('/tmp/try_editor.so', 'luaopen_try_editor'))()
  :TryEditorLoaded   prints 1 if this buffer is loaded, 0 if not
 */
#include "editor.h"

#include <lauxlib.h>

// Lua calls this as TryEditor.loaded(buffer).
static int try_loaded(lua_State *L) {
  int buffer = (int)luaL_checkinteger(L, 1); // argument 1, must be a number
  int loaded = editor_buffer_is_loaded(L, buffer);
  lua_pushinteger(L, loaded);
  return 1; // we give back one value
}

/*
  Run an Ex command, like typing :command in Vim.
  Wala pay editor_run_command() sa editor.c, so we use this for now.
 */
static void run_command(lua_State *L, const char *command) {
  lua_getglobal(L, "vim");        // stack: vim
  lua_getfield(L, -1, "command"); // stack: vim, vim.command
  lua_remove(L, -2);              // stack: vim.command
  lua_pushstring(L, command);     // stack: vim.command, command
  lua_call(L, 1, 0);              // stack: empty
}

// Vim runs this when it loads the module.
int luaopen_try_editor(lua_State *L) {
  lua_newtable(L);
  lua_pushcfunction(L, try_loaded);
  lua_setfield(L, -2, "loaded"); // TryEditor.loaded = try_loaded

  // The command below finds the table by name, so make it a global too.
  lua_pushvalue(L, -1);
  lua_setglobal(L, "TryEditor");

  // luaeval() puts its second argument in _A. Here that is the buffer number.
  run_command(L, "command! TryEditorLoaded echo "
                 "luaeval('TryEditor.loaded(_A)', bufnr('%'))");
  return 1; // give the table back to Lua
}
