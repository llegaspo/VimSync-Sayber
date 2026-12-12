// editor.h - Vim helpers for the plugin.
#ifndef VIMSYNC_EDITOR_H
#define VIMSYNC_EDITOR_H

#include <lua.h>

#include "protocol.h"

// Check whether the buffer is still loaded.
int editor_buffer_is_loaded(lua_State *L, int buffer);

/*
  Read the buffer as one string. The caller must free it.
  Use the buffer's fileformat and endofline settings.
  On failure, return NULL and fill error (at least ERROR_SIZE bytes).
 */
char *editor_read_buffer(lua_State *L, int buffer, char *error);

// Replace all buffer lines with text. Raises a Lua error on failure.
void editor_replace_buffer(lua_State *L, int buffer, const char *text);

#endif
