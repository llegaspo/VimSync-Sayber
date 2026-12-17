// editor.c - call Vim functions through Lua.
#include "editor.h"

#include <lauxlib.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Vim needs vim.list() or vim.dict() before it can use a Lua table.
static void convert_table(lua_State *L, const char *kind) {
  lua_getglobal(L, "vim");   // stack: table, vim
  lua_getfield(L, -1, kind); // stack: table, vim, converter
  lua_remove(L, -2);         // stack: table, converter
  lua_insert(L, -2);         // stack: converter, table
  lua_call(L, 1, 1);         // stack: the Vim List or Dict
}

// Leave a Lua table of lines on the stack and return the number of lines.
// Strip LF and CRLF so we can compare the text with Vim's buffer lines.
static int push_lines(lua_State *L, const char *text) {
  lua_newtable(L);
  int count = 0;
  const char *line = text;
  while (true) {
    const char *newline = strchr(line, '\n');
    size_t length;
    if (newline != NULL) {
      length = (size_t)(newline - line);
    } else {
      length = strlen(line);
    }
    if (newline != NULL && length > 0 && line[length - 1] == '\r') {
      length--; // drop the '\r' of "\r\n"
    }

    lua_pushlstring(L, line, length);
    count++;
    lua_rawseti(L, -2, count); // table[count] = line

    if (newline == NULL) {
      break;
    }
    line = newline + 1;
    if (*line == '\0') {
      break; // a final newline does not add another buffer line
    }
  }
  return count;
}

// Push vim.call and the function name before adding arguments.
static void push_vim_call(lua_State *L, const char *function) {
  lua_getglobal(L, "vim");     // stack: vim
  lua_getfield(L, -1, "call"); // stack: vim, vim.call
  lua_remove(L, -2);           // stack: vim.call
  lua_pushstring(L, function); // stack: vim.call, name
}

/*
  i = int, s = string, L = stack index of a Vim List.
  One letter per argument.
  Example: call_vim(L, "getbufvar", "is", buffer, "changedtick").
  The result stays on the stack. Remove it after use.
 */
static void call_vim(lua_State *L, const char *function, const char *types,
                     ...) {
  push_vim_call(L, function); // stack: vim.call, name

  // Count the function name as an argument too.
  int argument_count = 1;
  va_list arguments;
  va_start(arguments, types);
  for (int i = 0; types[i] != '\0'; i++) {
    if (types[i] == 'i') {
      lua_pushinteger(L, va_arg(arguments, int));
    } else if (types[i] == 's') {
      lua_pushstring(L, va_arg(arguments, const char *));
    } else if (types[i] == 'L') {
      lua_pushvalue(L, va_arg(arguments, int));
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

// Run an Ex command, like typing :command in Vim.
void editor_run_command(lua_State *L, const char *command) {
  lua_getglobal(L, "vim");        // stack: vim
  lua_getfield(L, -1, "command"); // stack: vim, vim.command
  lua_remove(L, -2);              // stack: vim.command
  lua_pushstring(L, command);     // stack: vim.command, command
  lua_call(L, 1, 0);              // stack: empty
}

// Show a message in Vim, like "VimSync: Connected".
void editor_print(lua_State *L, const char *message) {
  lua_getglobal(L, "print");                  // stack: print
  lua_pushfstring(L, "VimSync: %s", message); // stack: print, text
  lua_call(L, 1, 0);                          // stack: empty
}

/*
  Open a new tab for the shared file and return its buffer number.
  :w in the tab runs VimSync.save(). Unloading it runs VimSync.detach().
 */
int editor_open_shared_tab(lua_State *L, const char *address) {
  // The shared text is UTF-8, so Vim has to use UTF-8 too.
  call_vim(L, "eval", "s", "&encoding");
  const char *encoding = lua_tostring(L, -1);
  bool is_utf8 = encoding != NULL && strcmp(encoding, "utf-8") == 0;
  lua_pop(L, 1);
  if (!is_utf8) {
    return luaL_error(L, "Set the editor encoding to utf-8 before connecting");
  }
  // Leave room for the IP and port before the path.
  if (strlen(address) > MAX_PATH_LENGTH + 64) {
    return luaL_error(L, "Shared address is too long");
  }

  /*
    noautocmd: the user's autocommands do not run for the new tab.
    keepalt: the user's alternate file (#) stays the same.
   */
  editor_run_command(L, "noautocmd keepalt tabnew");
  call_vim(L, "bufnr", "s", "%");
  int buffer = (int)pop_number(L);

  /*
    acwrite: :w calls the plugin instead of writing a local file.
    bufhidden=hide: the buffer stays loaded while its tab is hidden.
    The other three: no swap file, no modelines, no added final newline.
   */
  editor_run_command(L, "setlocal buftype=acwrite bufhidden=hide noswapfile "
                        "nomodeline nofixendofline");

  // The buffer number keeps the name unique, even for the same address.
  char name[MAX_PATH_LENGTH + 128];
  snprintf(name, sizeof(name), "vimsync://%d/%s", buffer, address);

  // fnameescape() puts a \ before spaces, so the name can at most double.
  call_vim(L, "fnameescape", "s", name); // stack: escaped name
  const char *escaped = lua_tostring(L, -1);
  char command[2 * sizeof(name) + 64];
  snprintf(command, sizeof(command), "silent noautocmd keepalt file %s",
           escaped);
  lua_pop(L, 1); // done with escaped, so Lua can free it now

  // :file gives the buffer its name. silent hides the message about it.
  editor_run_command(L, command);

  // Both autocmds go in the VimSyncEvents group, which the plugin makes.
  snprintf(command, sizeof(command),
           "autocmd VimSyncEvents BufWriteCmd <buffer=%d> lua VimSync.save(%d)",
           buffer, buffer);
  editor_run_command(L, command);
  snprintf(command, sizeof(command),
           "autocmd VimSyncEvents BufUnload <buffer=%d> lua VimSync.detach(%d)",
           buffer, buffer);
  editor_run_command(L, command);
  return buffer;
}

int editor_buffer_is_loaded(lua_State *L, int buffer) {
  call_vim(L, "bufloaded", "i", buffer);
  return (int)pop_number(L);
}

// The shared buffer can be hidden while the user edits another buffer.
long editor_line_count(lua_State *L, int buffer) {
  call_vim(L, "getbufline", "iis", buffer, 1, "$");
  long count = list_length(L, lua_gettop(L));
  lua_pop(L, 1); // remove the list
  return count;
}

size_t editor_cursor(lua_State *L, int buffer, const char *text, bool after_typing) {
  call_vim(L, "bufnr", "s", "%");
  if (pop_number(L) != buffer) {
    return SIZE_MAX; // Leave the cursor in another tab alone.
  }
  call_vim(L, "line", "s", ".");
  long row = pop_number(L);
  call_vim(L, "col", "s", ".");
  long column = pop_number(L);

  size_t position = 0;
  while (row > 1 && text[position] != '\0') {
    if (text[position] == '\n') {
      row--;
    }
    position++;
  }
  while (column > 1 && text[position] != '\0' &&
         text[position] != '\n' && text[position] != '\r') {
    column--;
    position++;
  }

  // After Escape, Vim rests on the last letter typed.
  if (after_typing && text[position] != '\0' &&
      text[position] != '\r' && text[position] != '\n') {
    call_vim(L, "mode", "");
    const char *mode = lua_tostring(L, -1);
    if (mode != NULL && mode[0] == 'n') {
      position++;
      while (!text_boundary(text, position)) {
        position++;
      }
    }
    lua_pop(L, 1);
  }
  return position;
}

void editor_move_cursor(lua_State *L, const char *text, size_t position) {
  if (position == SIZE_MAX) {
    return;
  }
  int row = 1;
  int column = 1;
  for (size_t i = 0; i < position && text[i] != '\0'; i++) {
    if (text[i] == '\n') {
      row++;
      column = 1;
    } else {
      column++;
    }
  }
  call_vim(L, "cursor", "ii", row, column);
  lua_pop(L, 1);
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

  // The text fits in MAX_TEXT_SIZE, so make room once (+1 for '\0').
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

// The old lines are a Vim List. The new lines are still a Lua table.
static bool same_line(lua_State *L, int old_lines, int old_number,
                      int new_lines, int new_number) {
  lua_pushinteger(L, old_number);
  lua_gettable(L, old_lines);
  lua_rawgeti(L, new_lines, new_number);
  bool same = lua_rawequal(L, -2, -1);
  lua_pop(L, 2);
  return same;
}

// Make a Vim List from lines first through last and return its stack index.
static int push_line_range(lua_State *L, int lines, int first, int last) {
  lua_newtable(L);
  for (int i = first; i <= last; i++) {
    lua_rawgeti(L, lines, i);
    lua_rawseti(L, -2, i - first + 1);
  }
  convert_table(L, "list");
  return lua_gettop(L);
}

static int replace_lines_without_undo(lua_State *L) {
  int buffer = (int)luaL_checkinteger(L, 1);
  const char *text = luaL_checkstring(L, 2);

  call_vim(L, "getbufline", "iis", buffer, 1, "$");
  int old_lines = lua_gettop(L);
  int old_last = (int)list_length(L, old_lines);
  int new_last = push_lines(L, text);
  int new_lines = lua_gettop(L);

  // Skip matching lines at the top and bottom. The same line can have
  // different numbers in the two lists when a teammate adds a line above it.
  int first = 1;
  while (first <= old_last && first <= new_last &&
         same_line(L, old_lines, first, new_lines, first)) {
    first++;
  }
  while (old_last >= first && new_last >= first &&
         same_line(L, old_lines, old_last, new_lines, new_last)) {
    old_last--;
    new_last--;
  }

  // This clears earlier undo history so u cannot undo a teammate's edit.
  call_vim(L, "setbufvar", "isi", buffer, "&undolevels", -1);
  lua_pop(L, 1);

  // Replace only the lines that exist in both changed ranges.
  int last_to_replace = old_last;
  if (new_last < old_last) {
    last_to_replace = new_last;
  }
  if (first <= last_to_replace) {
    int lines = push_line_range(L, new_lines, first, last_to_replace);
    call_vim(L, "setbufline", "iiL", buffer, first, lines);
    if (pop_number(L) != 0) {
      return luaL_error(L, "Could not replace the shared buffer");
    }
    lua_pop(L, 1); // lines
  }

  // Let Vim move cursors with the lines below an insertion or deletion.
  if (new_last > old_last) {
    int lines = push_line_range(L, new_lines, old_last + 1, new_last);
    call_vim(L, "appendbufline", "iiL", buffer, old_last, lines);
    if (pop_number(L) != 0) {
      return luaL_error(L, "Could not insert the new lines");
    }
    lua_pop(L, 1); // lines
  } else if (old_last > new_last) {
    call_vim(L, "deletebufline", "iii", buffer, new_last + 1, old_last);
    if (pop_number(L) != 0) {
      return luaL_error(L, "Could not remove the old lines");
    }
  }
  lua_pop(L, 2); // old_lines and new_lines
  return 0;
}

// Apply the server text and restore the buffer's undo setting afterwards.
void editor_replace_buffer(lua_State *L, int buffer, const char *text) {
  if (!editor_buffer_is_loaded(L, buffer)) {
    luaL_error(L, "Buffer is not loaded");
    return;
  }
  size_t length = strlen(text);
  if (!is_valid_text(text, length)) {
    luaL_error(L, "Replacement exceeds 256 KiB or contains unsupported text");
    return;
  }

  // Save the local value, including whether it inherits the global setting.
  // Ask for a string because Vim can truncate large numbers on the way to Lua.
  char expression[64];
  snprintf(expression, sizeof(expression),
           "string(getbufvar(%d, '&l:undolevels'))", buffer);
  call_vim(L, "eval", "s", expression);
  const char *undo_levels = luaL_checkstring(L, -1);

  // Catch errors so we can restore undo even if Vim rejects the update.
  lua_pushcfunction(L, replace_lines_without_undo);
  lua_pushinteger(L, buffer);
  lua_pushstring(L, text);
  int status = lua_pcall(L, 2, 0, 0);

  call_vim(L, "setbufvar", "iss", buffer, "&undolevels", undo_levels);
  lua_pop(L, 1); // setbufvar result
  if (status != 0) {
    lua_error(L); // the error from lua_pcall is back on top
    return;
  }
  lua_pop(L, 1); // saved undo setting

  // Empty text keeps the buffer's final newline setting for the next edit.
  if (length > 0) {
    int ends_with_newline = text[length - 1] == '\n';
    call_vim(L, "setbufvar", "isi", buffer, "&endofline", ends_with_newline);
    lua_pop(L, 1);
  }

  // Without a line break we cannot tell LF from CRLF, so keep 'fileformat'.
  if (strchr(text, '\n') != NULL) {
    const char *format = "unix";
    if (strstr(text, "\r\n") != NULL) {
      format = "dos";
    }
    call_vim(L, "setbufvar", "iss", buffer, "&fileformat", format);
    lua_pop(L, 1);
  }
  call_vim(L, "setbufvar", "isi", buffer, "&modified", 0);
  lua_pop(L, 1);
}

// Call callback every interval_ms until editor_stop_timer() stops it.
int editor_start_timer(lua_State *L, int interval_ms, lua_CFunction callback) {
  /*
    call_vim() cannot pass a callback or Dict, so push these by hand.
    Vim can call a Lua function, so the C function works as the callback.
   */
  push_vim_call(L, "timer_start"); // stack: vim.call, name
  lua_pushinteger(L, interval_ms); // stack: vim.call, name, interval
  lua_pushcfunction(L, callback);  // stack: ..., interval, callback
  lua_newtable(L);                 // stack: ..., callback, options
  lua_pushinteger(L, -1);          // stack: ..., callback, options, -1
  lua_setfield(L, -2, "repeat");   // options.repeat = -1, until stopped
  convert_table(L, "dict");        // stack: ..., callback, Vim Dict
  lua_call(L, 4, 1);               // stack: timer ID
  return (int)pop_number(L);
}

// Stop a timer that editor_start_timer() started.
void editor_stop_timer(lua_State *L, int timer) {
  call_vim(L, "timer_stop", "i", timer);
  lua_pop(L, 1); // timer_stop() gives back nothing we need
}
