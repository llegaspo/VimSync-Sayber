// editor.h - Vim helpers for the plugin.
#ifndef VIMSYNC_EDITOR_H
#define VIMSYNC_EDITOR_H

#include <lua.h>

// Check whether the buffer is still loaded.
int editor_buffer_is_loaded(lua_State *L, int buffer);

#endif
