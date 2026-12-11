// Checks file opening, saving and recovery copies.
#include "document.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void write_file(const char *path, const char *text, size_t length)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0640);
    assert(fd >= 0);
    size_t used = 0;
    while (used < length) {
        ssize_t count = write(fd, text + used, length - used);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        assert(count > 0);
        used += (size_t)count;
    }
    assert(close(fd) == 0);
}

static void check_open(int root_fd, const char *root, const char *path,
                       const char *expected)
{
    struct document doc = {0};
    char error[DOCUMENT_ERROR_SIZE] = {0};
    int result = document_open(&doc, root_fd, root, path, error);
    if (result != 0) {
        fprintf(stderr, "FAIL opening %s: %s\n", path, error);
        exit(1);
    }
    assert(strcmp(doc.text, expected) == 0);
    assert(strcmp(doc.name, "notes.txt") == 0);
    assert(strcmp(doc.path, path) == 0);
    assert(doc.revision == 1);
    assert(doc.users == 0);
    int owned_fd = doc.dir_fd;
    document_close(&doc);
    assert(doc.text == NULL);
    assert(doc.dir_fd == -1);
    assert(fcntl(owned_fd, F_GETFD) == -1 && errno == EBADF);
    assert(fcntl(root_fd, F_GETFD) >= 0);
    document_close(&doc);
}

static void check_refused(int root_fd, const char *root, const char *path)
{
    struct document doc = {0};
    char error[DOCUMENT_ERROR_SIZE] = {0};
    int result = document_open(&doc, root_fd, root, path, error);
    if (result != -1) {
        fprintf(stderr, "FAIL expected file to be refused: %s\n", path);
        document_close(&doc);
        exit(1);
    }
    assert(error[0] != '\0');
    assert(doc.text == NULL);
    assert(doc.dir_fd == -1);
    document_close(&doc);
    assert(fcntl(root_fd, F_GETFD) >= 0);
}

static void check_paths(int root_fd, const char *root, const char *path,
                         const char *folder)
{
    char reserved[128];
    snprintf(reserved, sizeof(reserved), "%s/.vimsync-history", root);
    write_file(reserved, "Recovery\n", 9);
    check_refused(root_fd, root, reserved);
    assert(unlink(reserved) == 0);
    assert(mkdir(reserved, 0700) == 0);
    char previous[256];
    snprintf(previous, sizeof(previous), "%s/previous", reserved);
    write_file(previous, "Recovery\n", 9);
    check_refused(root_fd, root, previous);
    assert(unlink(previous) == 0);
    assert(rmdir(reserved) == 0);

    char nested[256];
    snprintf(nested, sizeof(nested), "%s/notes.txt", folder);
    write_file(nested, "Nested\n", 7);
    check_open(root_fd, root, nested, "Nested\n");
    char invalid[256];
    snprintf(invalid, sizeof(invalid), "%s/../notes.txt", folder);
    check_refused(root_fd, root, invalid);
    snprintf(invalid, sizeof(invalid), "%s/./notes.txt", folder);
    check_refused(root_fd, root, invalid);
    snprintf(invalid, sizeof(invalid), "%s//notes.txt", folder);
    check_refused(root_fd, root, invalid);
    snprintf(invalid, sizeof(invalid), "%s/notes.txt/", folder);
    check_refused(root_fd, root, invalid);
    snprintf(invalid, sizeof(invalid), "%s/.vimsync-tmp-test", folder);
    write_file(invalid, "Temporary\n", 10);
    check_refused(root_fd, root, invalid);
    assert(unlink(invalid) == 0);

    char linked_folder[128];
    snprintf(linked_folder, sizeof(linked_folder), "%s/linked-folder", root);
    assert(symlink(folder, linked_folder) == 0);
    snprintf(invalid, sizeof(invalid), "%s/notes.txt", linked_folder);
    check_refused(root_fd, root, invalid);
    assert(unlink(linked_folder) == 0);
    assert(unlink(nested) == 0);

    write_file(path, "Root\n", 5);
    char hard_link[128];
    snprintf(hard_link, sizeof(hard_link), "%s/hard-link", root);
    assert(link(path, hard_link) == 0);
    check_refused(root_fd, root, path);
    check_refused(root_fd, root, hard_link);
    assert(unlink(hard_link) == 0);
    check_open(root_fd, root, path, "Root\n");

    char pipe_path[128];
    snprintf(pipe_path, sizeof(pipe_path), "%s/pipe", root);
    assert(mkfifo(pipe_path, 0600) == 0);
    check_refused(root_fd, root, pipe_path);
    assert(unlink(pipe_path) == 0);
    puts("PASS nested files, reserved paths, path components, linked folders, hard links and FIFOs");
}

int main(void)
{
    char root[] = "/tmp/vimsync-open-XXXXXX";
    assert(mkdtemp(root) != NULL);
    int root_fd = open(root, O_RDONLY | O_DIRECTORY);
    assert(root_fd >= 0);
    char path[128];
    snprintf(path, sizeof(path), "%s/notes.txt", root);

    write_file(path, "Meeting notes\n", 14);
    check_open(root_fd, root, path, "Meeting notes\n");
    write_file(path, "No final newline", 16);
    check_open(root_fd, root, path, "No final newline");
    write_file(path, "", 0);
    check_open(root_fd, root, path, "");
    puts("PASS text, no final newline, empty file, revision and cleanup");

    char *large = malloc(262145);
    assert(large != NULL);
    memset(large, 'x', 262144);
    large[262144] = '\0';
    write_file(path, large, 262144);
    check_open(root_fd, root, path, large);
    int fd = open(path, O_WRONLY);
    assert(fd >= 0);
    assert(ftruncate(fd, 262145) == 0);
    assert(close(fd) == 0);
    check_refused(root_fd, root, path);
    free(large);
    puts("PASS 256 KiB boundary and oversized-file rejection");

    char outside[128];
    snprintf(outside, sizeof(outside), "%s-outside.txt", root);
    write_file(outside, "Outside\n", 8);
    check_refused(root_fd, root, outside);
    char traversal[128];
    snprintf(traversal, sizeof(traversal), "%s/../%s-outside.txt",
             root, strrchr(root, '/') + 1);
    check_refused(root_fd, root, traversal);
    check_refused(root_fd, root, "notes.txt");
    check_refused(root_fd, root, root);
    char too_long[4097];
    memset(too_long, 'x', sizeof(too_long) - 1);
    too_long[0] = '/';
    too_long[sizeof(too_long) - 1] = '\0';
    check_refused(root_fd, root, too_long);
    char missing[128];
    snprintf(missing, sizeof(missing), "%s/missing.txt", root);
    check_refused(root_fd, root, missing);

    char folder[128];
    snprintf(folder, sizeof(folder), "%s/folder", root);
    assert(mkdir(folder, 0700) == 0);
    check_refused(root_fd, root, folder);
    char link_path[128];
    snprintf(link_path, sizeof(link_path), "%s/link.txt", root);
    assert(symlink(outside, link_path) == 0);
    check_refused(root_fd, root, link_path);
    puts("PASS outside paths, traversal, relative paths, long paths, missing files, directories and symlinks");

    check_paths(root_fd, root, path, folder);

    assert(unlink(link_path) == 0);
    assert(rmdir(folder) == 0);
    assert(unlink(path) == 0);
    assert(unlink(outside) == 0);
    assert(close(root_fd) == 0);
    assert(rmdir(root) == 0);
    puts("All document-opening checks passed.");
    puts("PENDING saving, permissions, history and conflicts.");
    return 0;
}
