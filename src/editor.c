// editor.c - call Vim functions through Lua.
#include "editor.h"

#include <lauxlib.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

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

// getbufline() gives a Vim List, not a Lua table, so ask Vim for its length.
static long list_length(lua_State *L, int list) {
  lua_getglobal(L, "vim");     // stack: list, vim
  lua_getfield(L, -1, "call"); // stack: list, vim, vim.call
  lua_remove(L, -2);           // stack: list, vim.call
  lua_pushliteral(L, "len");   // stack: list, vim.call, "len"
  lua_pushvalue(L, list);      // stack: list, vim.call, "len", list
  lua_call(L, 2, 1);           // stack: list, length
  return pop_number(L);
}

int editor_buffer_is_loaded(lua_State *L, int buffer) {
  call_vim(L, "bufloaded", "i", buffer);
  return (int)pop_number(L);
}

// Keep the buffer's line endings, apil ang final newline setting.
char *editor_read_buffer(lua_State *L, int buffer, char *error) {
  if (!editor_buffer_is_loaded(L, buffer)) {
    strcpy(error, "Buffer is not loaded");
    return NULL;
  }

  // Vim removes line endings, so use 'fileformat' to put them back.
  call_vim(L, "getbufvar", "is", buffer, "&fileformat");
  const char *format = lua_tostring(L, -1);
  const char *newline = NULL;
  if (format != NULL && strcmp(format, "unix") == 0) {
    newline = "\n";
  } else if (format != NULL && strcmp(format, "dos") == 0) {
    newline = "\r\n";
  }
  lua_pop(L, 1);
  if (newline == NULL) {
    strcpy(error, "Choose unix or dos fileformat");
    return NULL;
  }

  call_vim(L, "getbufvar", "is", buffer, "&endofline");
  bool last_line_has_newline = pop_number(L) != 0;

  call_vim(L, "getbufline", "iis", buffer, 1, "$"); // stack: list
  int list = lua_gettop(L); // where the list is on the stack
  long line_count = list_length(L, list);

  // The text is never bigger than MAX_TEXT_SIZE, so make room once (+1 for '\0').
  char *text = malloc(MAX_TEXT_SIZE + 1);
  if (text == NULL) {
    lua_pop(L, 1);
    strcpy(error, "Out of memory");
    return NULL;
  }

  size_t used = 0;
  for (long i = 1; i <= line_count; i++) {
    lua_pushinteger(L, i);
    lua_gettable(L, list); // stack: list, line
    size_t length = 0;
    const char *line = lua_tolstring(L, -1, &length);

    // The last line gets a newline only when 'endofline' is on.
    size_t ending_length = 0;
    if (i < line_count || last_line_has_newline) {
      ending_length = strlen(newline);
    }

    /*
      Vim shows a NUL byte inside a line as '\n', so that means binary data.
      A '\r' inside a line would break our line endings.
     */
    if (line == NULL || memchr(line, '\n', length) != NULL ||
        memchr(line, '\r', length) != NULL || !is_valid_text(line, length)) {
      lua_pop(L, 2);
      free(text);
      strcpy(error, "Buffer contains unsupported binary or text characters");
      return NULL;
    }
    if (used + length + ending_length > MAX_TEXT_SIZE) {
      lua_pop(L, 2);
      free(text);
      strcpy(error, "Buffer exceeds 256 KiB");
      return NULL;
    }

    memcpy(text + used, line, length);
    used += length;
    memcpy(text + used, newline, ending_length);
    used += ending_length;
    lua_pop(L, 1); // keep the list for the next line
  }
  lua_pop(L, 1);
  text[used] = '\0';
  return text;
}
