#ifndef VIMSYNC_EDIT_H
#define VIMSYNC_EDIT_H

#include <stdbool.h>
#include <stddef.h>

// Positions count bytes from the beginning of the file.
struct edit_positions {
    size_t start;      // pending local edit in the last server version
    size_t cursor;     // insertion point in the displayed buffer
    size_t typing_end; // end of the saved text our next batch continues, or zero
    bool typing;       // the cursor still belongs to that Insert session
};

size_t edit_start(const char *before, const char *after, size_t cursor);
size_t insertion_end(const char *base, const char *text, size_t start);

// Return the combined text and move the positions through the peer's edit.
char *merge_edit(const char *base, const char *local, const char *peer,
                 size_t peer_start, struct edit_positions *pos);

#endif
