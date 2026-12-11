// Keeps track of one shared file.
#ifndef VIMSYNC_DOCUMENT_H
#define VIMSYNC_DOCUMENT_H

#include <limits.h>
#include <stdint.h>

#define DOCUMENT_MAX_TEXT_SIZE (256 * 1024)
#define DOCUMENT_MAX_PATH_LENGTH 4095
#define DOCUMENT_ERROR_SIZE 256

struct document {
    int dir_fd;
    char name[NAME_MAX + 1];
    char path[DOCUMENT_MAX_PATH_LENGTH + 1];
    char *text;
    uint32_t revision;
    unsigned users;
};

// Open a shared file; returns 0 on success or -1 on failure.
int document_open(struct document *doc, int root_fd, const char *root_path,
                  const char *path, char *error);

// Returns 1 if saved, 0 if unchanged, or -1 if it failed.
int document_apply_edit(struct document *doc, const char *new_text,
                        uint32_t base_revision, char *error);

void document_close(struct document *doc);

#endif
