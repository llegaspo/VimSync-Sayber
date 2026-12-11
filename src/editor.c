// editor.c - call Vim functions through Lua.
#include "editor.h"

#include <lauxlib.h>
#include <stdarg.h>

// i = int, s = string. One letter per argument.
// Example: call_vim(L, "getbufvar", "is", buffer, "changedtick").
// The result stays on the stack. Remove it after use.
static void call_vim(lua_State *L, const char *function, const char *types,
                     ...) {
  lua_getglobal(L, "vim");     // stack: vim
  lua_getfield(L, -1, "call"); // stack: vim, vim.call
  lua_remove(L, -2);           // stack: vim.call
  lua_pushstring(L, function); // stack: vim.call, name

  // Count the function name as an argument too.
  int argument_count = 1;
  va_list arguments;
  va_start(arguments, types);
  for (int i = 0; types[i] != '\0'; i++) {
    if (types[i] == 'i') {
      lua_pushinteger(L, va_arg(arguments, int));
    } else if (types[i] == 's') {
      lua_pushstring(L, va_arg(arguments, const char *));
    } else {
      va_end(arguments);
      luaL_error(L, "Unknown Vim argument type: %c", types[i]);
      return;
    }
    argument_count++;
  }
  va_end(arguments);

  lua_call(L, argument_count, 1); // stack: result
}

// Some Vim functions return true or false instead of a number.
static long pop_number(lua_State *L) {
  long value;
  if (lua_isboolean(L, -1)) {
    value = lua_toboolean(L, -1);
  } else {
    value = (long)lua_tointeger(L, -1);
  }
  lua_pop(L, 1);
  return value;
}

int editor_buffer_is_loaded(lua_State *L, int buffer) {
  call_vim(L, "bufloaded", "i", buffer);
  return (int)pop_number(L);
}
