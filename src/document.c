// Opens shared files.
#include "document.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int system_error(char *error, const char *operation)
{
    snprintf(error, DOCUMENT_ERROR_SIZE, "%s: %s", operation, strerror(errno));
    return -1;
}

static char *read_file(int dir_fd, const char *name, char *error)
{
    int fd = openat(dir_fd, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        system_error(error, "Open file");
        return NULL;
    }

    struct stat info;
    if (fstat(fd, &info) < 0) {
        system_error(error, "Inspect file");
        close(fd);
        return NULL;
    }
    if (!S_ISREG(info.st_mode) || info.st_nlink != 1 || info.st_size < 0 ||
        info.st_size > DOCUMENT_MAX_TEXT_SIZE) {
        snprintf(error, DOCUMENT_ERROR_SIZE,
                 "Choose a singly linked regular file of at most 256 KiB");
        close(fd);
        return NULL;
    }

    size_t file_size = (size_t)info.st_size;
    // Leave room to notice if the file grows.
    char *text = malloc(file_size + 1);
    if (text == NULL) {
        system_error(error, "Allocate file contents");
        close(fd);
        return NULL;
    }

    size_t used = 0;
    while (used < file_size + 1) {
        ssize_t count = read(fd, text + used, file_size + 1 - used);
        if (count == 0) {
            break;
        }
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            system_error(error, "Read file");
            free(text);
            close(fd);
            return NULL;
        }
        used += (size_t)count;
    }
    if (close(fd) < 0) {
        system_error(error, "Close file");
        free(text);
        return NULL;
    }
    if (used != file_size) {
        snprintf(error, DOCUMENT_ERROR_SIZE, "File size changed while reading");
        free(text);
        return NULL;
    }

    text[used] = '\0';
    return text;
}

static int valid_component(const char *name)
{
    if (name[0] == '\0' || strlen(name) > NAME_MAX) {
        return 0;
    }
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        return 0;
    }
    if (strncmp(name, ".vimsync-", strlen(".vimsync-")) == 0) {
        return 0;
    }
    if (strpbrk(name, "\r\n\t") != NULL) {
        return 0;
    }
    return 1;
}

int document_open(struct document *doc, int root_fd, const char *root_path,
                  const char *path, char *error)
{
    memset(doc, 0, sizeof(*doc));
    doc->dir_fd = -1;
    error[0] = '\0';

    size_t root_length = strlen(root_path);
    if (strcmp(root_path, "/") == 0) {
        root_length = 0;
    }
    size_t path_length = strlen(path);
    if (root_path[0] != '/' || path_length > DOCUMENT_MAX_PATH_LENGTH ||
        path_length <= root_length ||
        strncmp(path, root_path, root_length) != 0 || path[root_length] != '/') {
        snprintf(error, DOCUMENT_ERROR_SIZE,
                 "Choose an absolute file path inside the shared folder");
        return -1;
    }

    char relative[DOCUMENT_MAX_PATH_LENGTH + 1];
    strcpy(relative, path + root_length + 1);

    // Keep the server's folder open when this document closes.
    int dir_fd = openat(root_fd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir_fd < 0) {
        return system_error(error, "Open shared folder");
    }
    char *name = relative;
    while (1) {
        char *slash = strchr(name, '/');
        if (slash != NULL) {
            *slash = '\0';
        }
        if (!valid_component(name)) {
            snprintf(error, DOCUMENT_ERROR_SIZE, "Invalid or reserved path component");
            close(dir_fd);
            return -1;
        }
        if (slash == NULL) {
            break;
        }
        int next_fd = openat(dir_fd, name,
                             O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        if (next_fd < 0) {
            system_error(error, "Open directory");
            close(dir_fd);
            return -1;
        }
        close(dir_fd);
        dir_fd = next_fd;
        name = slash + 1;
    }
    char *text = read_file(dir_fd, name, error);
    if (text == NULL) {
        close(dir_fd);
        return -1;
    }

    doc->dir_fd = dir_fd;
    strcpy(doc->name, name);
    strcpy(doc->path, path);
    doc->text = text;
    doc->revision = 1;
    return 0;
}

void document_close(struct document *doc)
{
    if (doc->dir_fd >= 0) {
        close(doc->dir_fd);
    }
    free(doc->text);
    memset(doc, 0, sizeof(*doc));
    doc->dir_fd = -1;
}
