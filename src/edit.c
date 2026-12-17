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

// Each sync tick describes one changed range. Trim the matching tail.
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

static size_t move_cursor(size_t cursor, size_t start, size_t end, size_t added)
{
    if (cursor == SIZE_MAX || cursor < start) {
        return cursor;
    }
    if (cursor < end) {
        return start;
    }
    return start + added + (cursor - end);
}

char *merge_edit(const char *base, const char *local, size_t *local_start,
                 const char *peer, size_t peer_start, size_t *cursor)
{
    if (!valid_edit_start(base, peer, peer_start)) {
        return NULL;
    }

    bool pending = strcmp(local, base) != 0;
    size_t peer_size = strlen(peer);
    // Vim gives an empty file one automatic line ending, shared by both writers.
    if (base[0] == '\0' && peer_size > 0 && peer[peer_size - 1] == '\n') {
        base = "\n";
        if (peer_size >= 2 && peer[peer_size - 2] == '\r') {
            base = "\r\n";
        }
    }

    struct edit theirs = find_edit(base, peer, peer_start);
    if (!pending) {
        *cursor = move_cursor(*cursor, theirs.start, theirs.end, theirs.added);
        return strdup(peer);
    }

    // At the same position, the edit accepted by the server goes first.
    struct edit mine = find_edit(base, local, *local_start);
    struct edit first = mine;
    struct edit second = theirs;
    if (theirs.start <= mine.start) {
        first = theirs;
        second = mine;
    }

    // Copy both insertions, but remove overlapping old text only once.
    size_t gap = 0;
    if (first.end < second.start) {
        gap = second.start - first.end;
    }
    size_t end = first.end > second.end ? first.end : second.end;
    size_t second_pos = first.start + first.added + gap;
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
    if (theirs.start <= mine.start) {
        // A deletion may extend past both sides of the local insertion.
        if (theirs.end > mine.end) {
            size_t after_mine = mine.start + mine.added;
            size_t extra = theirs.end - mine.end;
            *cursor = move_cursor(*cursor, after_mine, after_mine + extra, 0);
        }
        size_t until = theirs.end < mine.start ? theirs.end : mine.start;
        *cursor = move_cursor(*cursor, theirs.start, until, theirs.added);
        *local_start = second_pos;
    } else {
        size_t removed = end - mine.end - gap;
        *cursor = move_cursor(*cursor, second_pos, second_pos + removed, theirs.added);
    }
    return merged;
}
