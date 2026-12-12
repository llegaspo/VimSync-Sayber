/*
  try_editor.c - try the editor helpers in a real Vim.
  Temporary ra ni. Member 5's two-Vim test replaces it in phase 2.

  Build from the repo root:
  cc -std=c11 -Wall -Wextra -Wpedantic -fPIC -shared -Isrc \
    tests/try_editor.c src/editor.c src/protocol.c -o /tmp/try_editor.so \
    $(pkg-config --cflags --libs lua5.5)

  This cc line is for Vim with Lua 5.5. Check yours with :lua print(_VERSION).
  If it says Lua 5.1, your Vim uses LuaJIT, so write luajit instead of lua5.5.

  In Vim:
  :lua assert(package.loadlib('/tmp/try_editor.so', 'luaopen_try_editor'))()
  :TryEditorLoaded   prints 1 if this buffer is loaded, 0 if not
  :TryEditorRead /tmp/current.txt   saves the buffer's text in a file
  :TryEditorReplace /tmp/new.txt   puts a file's text in the buffer

  Read check (run in a shell after building):
  (
    set -e
    module=/tmp/try_editor.so
    read_check_dir=$(mktemp -d /tmp/vimsync-read.XXXXXX)
    printf 'one\ntwo\n' > "$read_check_dir/lf"
    printf 'one\r\ntwo\r\n' > "$read_check_dir/crlf"
    printf 'one\ntwo' > "$read_check_dir/no-eol"
    printf 'one\r\ntwo' > "$read_check_dir/crlf-no-eol"
    for name in lf crlf no-eol crlf-no-eol; do
      vim -Nu NONE -i NONE -n -es "$read_check_dir/$name" \
        "+lua assert(package.loadlib('$module', 'luaopen_try_editor'))()" \
        "+TryEditorRead $read_check_dir/$name.out" '+qa!'
      cmp "$read_check_dir/$name" "$read_check_dir/$name.out"
    done
    printf 'PASS: all four files kept their exact bytes\n'
  )

  Shorter-text check: a shorter text should leave no old lines below it.
  (
    set -e
    module=/tmp/try_editor.so
    replace_check_dir=$(mktemp -d /tmp/vimsync-replace.XXXXXX)
    printf 'old one\nold two\nold three\n' > "$replace_check_dir/old"
    printf 'short\n' > "$replace_check_dir/lf"
    printf 'short\r\n' > "$replace_check_dir/crlf"
    printf 'short' > "$replace_check_dir/no-eol"
    printf 'one\r\nshort' > "$replace_check_dir/crlf-no-eol"
    printf 'short\n\n' > "$replace_check_dir/blank-last-line"
    for name in lf crlf no-eol crlf-no-eol blank-last-line; do
      vim -Nu NONE -i NONE -n -es "$replace_check_dir/old" \
        "+lua assert(package.loadlib('$module', 'luaopen_try_editor'))()" \
        "+TryEditorReplace $replace_check_dir/$name" \
        "+TryEditorRead $replace_check_dir/$name.out" '+qa!'
      cmp "$replace_check_dir/$name" "$replace_check_dir/$name.out"
    done
    printf 'PASS: no old lines were left\n'
  )
 */
#include "editor.h"

#include <lauxlib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Lua calls this as TryEditor.loaded(buffer).
static int try_loaded(lua_State *L) {
  int buffer = (int)luaL_checkinteger(L, 1); // argument 1, must be a number
  int loaded = editor_buffer_is_loaded(L, buffer);
  lua_pushinteger(L, loaded);
  return 1; // we give back one value
}

// Lua calls this as TryEditor.read(buffer, path).
static int try_read(lua_State *L) {
  int buffer = (int)luaL_checkinteger(L, 1);
  const char *path = luaL_checkstring(L, 2);
  char error[ERROR_SIZE] = {0};
  char *text = editor_read_buffer(L, buffer, error);
  if (text == NULL) {
    return luaL_error(L, "%s", error);
  }

  // Binary mode writes the returned bytes without changing line endings.
  FILE *file = fopen(path, "wb");
  if (file == NULL) {
    free(text);
    return luaL_error(L, "Could not open output file: %s", path);
  }
  size_t length = strlen(text);
  size_t written = fwrite(text, 1, length, file);
  int close_result = fclose(file);
  free(text);
  if (written != length || close_result != 0) {
    return luaL_error(L, "Could not write output file: %s", path);
  }
  return 0;
}

// Lua calls this as TryEditor.replace(buffer, path).
static int try_replace(lua_State *L) {
  int buffer = (int)luaL_checkinteger(L, 1);
  const char *path = luaL_checkstring(L, 2);

  // static: too big for the stack, and nothing leaks if Vim raises an error.
  static char text[MAX_TEXT_SIZE + 1];
  FILE *file = fopen(path, "rb");
  if (file == NULL) {
    return luaL_error(L, "Could not open replacement file: %s", path);
  }
  size_t length = fread(text, 1, MAX_TEXT_SIZE + 1, file);
  int read_error = ferror(file);
  int close_result = fclose(file);
  if (read_error != 0 || close_result != 0) {
    return luaL_error(L, "Could not read replacement file: %s", path);
  }
  if (length > MAX_TEXT_SIZE) {
    return luaL_error(L, "Replacement exceeds 256 KiB");
  }
  // Check the whole file here: a NUL byte would cut the C string short.
  if (!is_valid_text(text, length)) {
    return luaL_error(
        L, "Replacement contains unsupported binary or text characters");
  }
  text[length] = '\0';
  editor_replace_buffer(L, buffer, text);
  return 0;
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
  lua_pushcfunction(L, try_read);
  lua_setfield(L, -2, "read"); // TryEditor.read = try_read
  lua_pushcfunction(L, try_replace);
  lua_setfield(L, -2, "replace"); // TryEditor.replace = try_replace

  // The command below finds the table by name, so make it a global too.
  lua_pushvalue(L, -1);
  lua_setglobal(L, "TryEditor");

  // luaeval() puts its second argument in _A. Here that is the buffer number.
  run_command(L, "command! TryEditorLoaded echo "
                 "luaeval('TryEditor.loaded(_A)', bufnr('%'))");
  // vim.call("bufnr", "%") is the current buffer's number.
  run_command(
      L, "command! -nargs=1 -complete=file TryEditorRead call "
         "luaeval('TryEditor.read(vim.call(\"bufnr\", \"%\"), _A)', <q-args>)");
  run_command(
      L,
      "command! -nargs=1 -complete=file TryEditorReplace call "
      "luaeval('TryEditor.replace(vim.call(\"bufnr\", \"%\"), _A)', <q-args>)");
  return 1; // give the table back to Lua
}
