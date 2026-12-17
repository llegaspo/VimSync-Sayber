// editor.h - Vim helpers for the plugin.
#ifndef VIMSYNC_EDITOR_H
#define VIMSYNC_EDITOR_H

#include <lua.h>

#include "protocol.h"

// Run an Ex command, like typing :command in Vim.
void editor_run_command(lua_State *L, const char *command);

// Show a message that starts with "VimSync: ".
void editor_print(lua_State *L, const char *message);

/*
  Open the shared file in a new tab and return its buffer number.
  Make the VimSyncEvents group before calling this, and give VimSync
  its save() and detach() handlers.
 */
int editor_open_shared_tab(lua_State *L, const char *address);

// Check whether the buffer is still loaded.
int editor_buffer_is_loaded(lua_State *L, int buffer);

// Count the lines in a buffer. Vim keeps one empty line after deleting them all.
long editor_line_count(lua_State *L, int buffer);

/*
  Read the buffer as one string. The caller must free it.
  Use the buffer's fileformat and endofline settings.
  On failure, return NULL and fill error (at least ERROR_SIZE bytes).
 */
char *editor_read_buffer(lua_State *L, int buffer, char *error);

// Use byte positions so Vim and the server count UTF-8 and line breaks alike.
size_t editor_cursor(lua_State *L, int buffer, const char *text, bool after_typing);
void editor_move_cursor(lua_State *L, const char *text, size_t position);

// Replace all buffer lines with text. Raises a Lua error on failure.
void editor_replace_buffer(lua_State *L, int buffer, const char *text);

// Call callback every interval_ms. Keep the returned ID to stop it later.
int editor_start_timer(lua_State *L, int interval_ms, lua_CFunction callback);

// Stop a timer that editor_start_timer() started.
void editor_stop_timer(lua_State *L, int timer);

#endif
