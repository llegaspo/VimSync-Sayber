// Opens shared files and saves changes.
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

static char *read_file(int dir_fd, const char *name, struct stat *info, char *error)
{
    int fd = openat(dir_fd, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0) {
        system_error(error, "Open file");
        return NULL;
    }

    if (fstat(fd, info) < 0) {
        system_error(error, "Inspect file");
        close(fd);
        return NULL;
    }
    if (!S_ISREG(info->st_mode) || info->st_nlink != 1 || info->st_size < 0 ||
        info->st_size > DOCUMENT_MAX_TEXT_SIZE) {
        snprintf(error, DOCUMENT_ERROR_SIZE,
                 "Choose a singly linked regular file of at most 256 KiB");
        close(fd);
        return NULL;
    }

    size_t file_size = (size_t)info->st_size;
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
    struct stat info;
    char *text = read_file(dir_fd, name, &info, error);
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

static int write_text(int fd, const char *text)
{
    size_t length = strlen(text);
    size_t used = 0;
    while (used < length) {
        ssize_t count = write(fd, text + used, length - used);
        if (count < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (count == 0) {
            errno = EIO;
            return -1;
        }
        used += (size_t)count;
    }
    return 0;
}

static int write_new_file(int dir_fd, const char *prefix, const char *text, mode_t mode,
                           char *name, size_t name_size)
{
    static unsigned counter = 0;
    int fd;
    do {
        counter++;
        int length = snprintf(name, name_size, "%s%ld-%u", prefix, (long)getpid(), counter);
        if (length < 0 || (size_t)length >= name_size) {
            errno = ENAMETOOLONG;
            return -1;
        }
        fd = openat(dir_fd, name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    } while (fd < 0 && errno == EEXIST);
    if (fd < 0) {
        return -1;
    }

    int saved_error = 0;
    if (write_text(fd, text) < 0 || fchmod(fd, mode) < 0 || fsync(fd) < 0) {
        saved_error = errno;
    }
    if (close(fd) < 0 && saved_error == 0) {
        saved_error = errno;
    }
    if (saved_error != 0) {
        unlinkat(dir_fd, name, 0);
        errno = saved_error;
        return -1;
    }
    return 0;
}

static int replace_file(int dir_fd, const char *name, const char *text, mode_t mode)
{
    char temporary[96];
    if (write_new_file(dir_fd, ".vimsync-tmp-", text, mode, temporary, sizeof(temporary)) < 0) {
        return -1;
    }
    if (renameat(dir_fd, temporary, dir_fd, name) < 0) {
        int saved_error = errno;
        unlinkat(dir_fd, temporary, 0);
        errno = saved_error;
        return -1;
    }
    return fsync(dir_fd);
}

static int open_history_folder(int dir_fd, const char *name)
{
    if (mkdirat(dir_fd, name, 0700) == 0) {
        if (fsync(dir_fd) < 0) {
            return -1;
        }
    } else if (errno != EEXIST) {
        return -1;
    }
    return openat(dir_fd, name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
}

static int save_conflict_copy(int dir_fd, const char *text)
{
    char name[96];
    if (write_new_file(dir_fd, "conflict-", text, 0600, name, sizeof(name)) < 0) {
        return -1;
    }
    return fsync(dir_fd);
}

static int save_history(struct document *doc, uint32_t base_revision, char *error)
{
    int history_fd = open_history_folder(doc->dir_fd, ".vimsync-history");
    if (history_fd < 0) {
        return system_error(error, "Open history folder");
    }
    int backup_fd = open_history_folder(history_fd, doc->name);
    if (backup_fd < 0) {
        system_error(error, "Open document history");
        close(history_fd);
        return -1;
    }
    close(history_fd);
    int result = replace_file(backup_fd, "previous", doc->text, 0600);
    if (result == 0 && base_revision != doc->revision) {
        result = save_conflict_copy(backup_fd, doc->text);
    }
    if (result < 0) {
        system_error(error, "Save history");
        close(backup_fd);
        return -1;
    }
    close(backup_fd);
    return 0;
}

int document_apply_edit(struct document *doc, const char *new_text,
                        uint32_t base_revision, char *error)
{
    error[0] = '\0';
    if (strlen(new_text) > DOCUMENT_MAX_TEXT_SIZE) {
        snprintf(error, DOCUMENT_ERROR_SIZE, "Text exceeds 256 KiB");
        return -1;
    }
    struct stat info;
    char *on_disk = read_file(doc->dir_fd, doc->name, &info, error);
    if (on_disk == NULL) {
        return -1;
    }
    int matches = strcmp(on_disk, doc->text) == 0;
    free(on_disk);
    if (!matches) {
        snprintf(error, DOCUMENT_ERROR_SIZE, "File changed outside VimSync; reopen it");
        return -1;
    }
    if (strcmp(new_text, doc->text) == 0) {
        return 0;
    }
    if ((info.st_mode & 0222) == 0 || faccessat(doc->dir_fd, doc->name, W_OK, 0) < 0) {
        snprintf(error, DOCUMENT_ERROR_SIZE, "File is read-only");
        return -1;
    }
    if (doc->revision == UINT32_MAX) {
        snprintf(error, DOCUMENT_ERROR_SIZE, "Revision limit reached; reopen the document");
        return -1;
    }

    char *copy = strdup(new_text);
    if (copy == NULL) {
        return system_error(error, "Copy new text");
    }
    if (save_history(doc, base_revision, error) < 0) {
        free(copy);
        return -1;
    }
    if (replace_file(doc->dir_fd, doc->name, new_text, info.st_mode & 0777) < 0) {
        system_error(error, "Save file");
        free(copy);
        return -1;
    }
    free(doc->text);
    doc->text = copy;
    doc->revision++;
    return 1;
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
