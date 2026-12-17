#ifndef VIMSYNC_EDIT_H
#define VIMSYNC_EDIT_H

#include <stddef.h>

// Positions count bytes from the beginning of the file.
size_t edit_start(const char *before, const char *after, size_t cursor);

// Return a new buffer and update the local edit and cursor positions.
char *merge_edit(const char *base, const char *local, size_t *local_start,
                 const char *peer, size_t peer_start, size_t *cursor);

#endif
