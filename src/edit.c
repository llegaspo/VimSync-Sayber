#include <stdlib.h>
#include <string.h>

#include "edit.h"
#include "protocol.h"

struct edit {
    size_t start;
    size_t end; // first unchanged byte after the removed text
    const char *insert;
    size_t added;
};

size_t edit_start(const char *before, const char *after, size_t cursor)
{
    size_t start = 0;
    while (before[start] != '\0' && before[start] == after[start]) {
        start++;
    }

    // In "aaaa", the matching prefix alone cannot tell which 'a' was typed.
    size_t old_size = strlen(before);
    size_t new_size = strlen(after);
    if (cursor <= new_size && old_size != new_size) {
        size_t tail = new_size - cursor;
        if (tail <= old_size) {
            size_t old_cursor = old_size - tail;
            size_t candidate = cursor < old_cursor ? cursor : old_cursor;
            if (candidate <= start && strcmp(before + old_cursor, after + cursor) == 0) {
                start = candidate;
            }
        }
    }
    while (!text_boundary(before, start) || !text_boundary(after, start)) {
        start--;
    }
    return start;
}

// Vim supplies an automatic final newline when typing into an empty file.
static const char *base_with_ending(const char *base, const char *text)
{
    if (base[0] != '\0') {
        return base;
    }
    size_t size = strlen(text);
    if (size == 0 || text[size - 1] != '\n') {
        return base;
    }
    if (size >= 2 && text[size - 2] == '\r') {
        return "\r\n";
    }
    return "\n";
}

// Each batch describes one changed range. Trim the matching tail.
static struct edit find_edit(const char *base, const char *text, size_t start)
{
    size_t end = strlen(base);
    size_t new_end = strlen(text);
    while (end > start && new_end > start && base[end - 1] == text[new_end - 1]) {
        end--;
        new_end--;
    }
    while (!text_boundary(base, end) || !text_boundary(text, new_end)) {
        end++;
        new_end++;
    }
    return (struct edit){start, end, text + start, new_end - start};
}

// The cursor may have moved elsewhere while this batch waited to be sent.
size_t insertion_end(const char *base, const char *text, size_t start)
{
    base = base_with_ending(base, text);
    struct edit change = find_edit(base, text, start);
    if (change.start != change.end || change.added == 0) {
        return 0;
    }
    return start + change.added;
}

// Inserting at or before a position shifts it right. Deleting before it
// shifts it left, stopping at the start if the deletion covers the position.
static size_t transform_position(size_t position, size_t start, size_t end, size_t added)
{
    if (position == SIZE_MAX || position < start) {
        return position;
    }
    if (position < end) {
        return start;
    }
    return start + added + (position - end);
}

char *merge_edit(const char *base, const char *local, const char *peer,
                 size_t peer_start, struct edit_positions *pos)
{
    if (!valid_edit_start(base, peer, peer_start)) {
        return NULL;
    }

    bool pending = strcmp(local, base) != 0;
    base = base_with_ending(base, peer);
    struct edit theirs = find_edit(base, peer, peer_start);

    // Once the first batch is saved, keep typing on our side of the boundary.
    bool at_typing_end = pos->typing_end != 0 && theirs.start == pos->typing_end &&
                         theirs.start == theirs.end;
    if (theirs.start < pos->typing_end) {
        if (theirs.end >= pos->typing_end) {
            pos->typing_end = 0; // The last character we typed was deleted.
        } else {
            pos->typing_end = transform_position(pos->typing_end, theirs.start,
                                                 theirs.end, theirs.added);
        }
    }
    if (!pending) {
        if (!pos->typing || !at_typing_end || pos->cursor != theirs.start) {
            pos->cursor = transform_position(pos->cursor, theirs.start, theirs.end, theirs.added);
        }
        return strdup(peer);
    }

    struct edit mine = find_edit(base, local, pos->start);
    bool continuation = at_typing_end && mine.start == theirs.start && mine.start == mine.end;
    // For a fresh tie, the server's accepted insertion still goes first.
    bool peer_first = theirs.start <= mine.start && !continuation;
    struct edit first = mine;
    struct edit second = theirs;
    if (peer_first) {
        first = theirs;
        second = mine;
    }

    // Copy both insertions, but remove overlapping old text only once.
    size_t second_pos = transform_position(second.start, first.start, first.end, first.added);
    if (second.start < first.end) {
        second_pos = first.start + first.added;
    }
    size_t gap = second_pos - (first.start + first.added);
    size_t end = first.end > second.end ? first.end : second.end;
    size_t suffix = second_pos + second.added;
    size_t remaining = strlen(base) - end;
    size_t size = suffix + remaining;
    if (size > MAX_TEXT_SIZE) {
        return NULL;
    }
    char *merged = malloc(size + 1);
    if (merged == NULL) {
        return NULL;
    }
    memcpy(merged, base, first.start);
    memcpy(merged + first.start, first.insert, first.added);
    memcpy(merged + first.start + first.added, base + first.end, gap);
    memcpy(merged + second_pos, second.insert, second.added);
    memcpy(merged + suffix, base + end, remaining + 1);
    if (!is_valid_text(merged, size)) {
        free(merged);
        return NULL;
    }

    // Move the cursor in the text Vim already shows, including unsent typing.
    if (peer_first) {
        // A deletion may extend past both sides of the local insertion.
        if (theirs.end > mine.end) {
            size_t after_mine = mine.start + mine.added;
            size_t extra = theirs.end - mine.end;
            pos->cursor = transform_position(pos->cursor, after_mine, after_mine + extra, 0);
        }
        size_t until = theirs.end < mine.start ? theirs.end : mine.start;
        pos->cursor = transform_position(pos->cursor, theirs.start, until, theirs.added);
        pos->start = second_pos;
    } else if (!pos->typing || !continuation || pos->cursor != second_pos) {
        size_t removed = end - mine.end - gap;
        pos->cursor = transform_position(pos->cursor, second_pos, second_pos + removed, theirs.added);
    }
    return merged;
}
