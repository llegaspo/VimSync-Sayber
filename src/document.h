#ifndef VIMSYNC_DOCUMENT_H
#define VIMSYNC_DOCUMENT_H

#include <limits.h>
#include <stdint.h>

#include "protocol.h"

struct document {
    int dir_fd;
    char name[NAME_MAX + 1];
    char path[MAX_PATH_LENGTH + 1];
    char *text;
    uint32_t revision;
    unsigned users;
};

int document_open(struct document *doc, int root_fd, const char *root_path,
                  const char *path, char *error);
int document_apply_edit(struct document *doc, const char *new_text,
                        uint32_t base_revision, char *error);
void document_close(struct document *doc);

#endif
