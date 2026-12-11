// Checks file opening, saving and recovery copies.
#include "document.h"

#include <assert.h>
#include <dirent.h>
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

static int file_equals(const char *path, const char *expected)
{
    int fd = open(path, O_RDONLY);
    assert(fd >= 0);
    size_t length = strlen(expected);
    char *text = malloc(length + 1);
    assert(text != NULL);
    size_t used = 0;
    while (used < length + 1) {
        ssize_t count = read(fd, text + used, length + 1 - used);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        assert(count >= 0);
        if (count == 0) {
            break;
        }
        used += (size_t)count;
    }
    assert(close(fd) == 0);
    int equal = used == length && memcmp(text, expected, length) == 0;
    free(text);
    return equal;
}

static int check_saving(int root_fd, const char *root, const char *path)
{
    write_file(path, "Before\n", 7);
    assert(chmod(path, 0640) == 0);
    struct stat before;
    assert(stat(path, &before) == 0);
    int old_fd = open(path, O_RDONLY);
    assert(old_fd >= 0);
    struct document doc = {0};
    char error[DOCUMENT_ERROR_SIZE];
    assert(document_open(&doc, root_fd, root, path, error) == 0);
    assert(document_apply_edit(&doc, "After\n", 1, error) == 1);
    assert(file_equals(path, "After\n"));
    assert(strcmp(doc.text, "After\n") == 0 && doc.revision == 2);
    char old_text[16];
    assert(read(old_fd, old_text, sizeof(old_text)) == 7);
    assert(memcmp(old_text, "Before\n", 7) == 0);
    assert(close(old_fd) == 0);
    struct stat after;
    assert(stat(path, &after) == 0);
    int failures = 0;
    if ((before.st_mode & 0777) != (after.st_mode & 0777)) {
        fprintf(stderr, "FAIL permissions: before %03o, after %03o\n",
                (unsigned)(before.st_mode & 0777), (unsigned)(after.st_mode & 0777));
        failures++;
    } else {
        puts("PASS file permissions preserved");
    }
    assert(document_apply_edit(&doc, "After\n", 1, error) == 0);
    assert(doc.revision == 2);
    assert(document_apply_edit(&doc, "", 2, error) == 1);
    assert(file_equals(path, "") && doc.text[0] == '\0' && doc.revision == 3);
    char *large = malloc(262146);
    assert(large != NULL);
    memset(large, 'x', 262145);
    large[262145] = '\0';
    assert(document_apply_edit(&doc, large, 3, error) == -1);
    assert(error[0] != '\0');
    assert(file_equals(path, "") && doc.revision == 3);
    large[262144] = '\0';
    assert(document_apply_edit(&doc, large, 3, error) == 1);
    assert(file_equals(path, large) && doc.revision == 4);
    free(large);
    write_file(path, "External\n", 9);
    assert(document_apply_edit(&doc, "Do not overwrite\n", 4, error) == -1);
    assert(error[0] != '\0');
    assert(file_equals(path, "External\n") && doc.revision == 4);
    document_close(&doc);
    assert(chmod(path, 0440) == 0);
    assert(document_open(&doc, root_fd, root, path, error) == 0);
    assert(document_apply_edit(&doc, "Read only\n", 1, error) == -1);
    assert(file_equals(path, "External\n") && doc.revision == 1);
    assert(chmod(path, 0640) == 0);
    doc.revision = UINT32_MAX;
    assert(document_apply_edit(&doc, "No wrap\n", UINT32_MAX, error) == -1);
    assert(file_equals(path, "External\n") && doc.revision == UINT32_MAX);
    document_close(&doc);
    DIR *dir = opendir(root);
    assert(dir != NULL);
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        assert(strncmp(entry->d_name, ".vimsync-tmp-", strlen(".vimsync-tmp-")) != 0);
    }
    assert(closedir(dir) == 0);
    puts("PASS atomic saves, empty saves, no-op edits, size limits and rejected edits");
    return failures;
}

static void clear_history(const char *root)
{
    char history[128];
    snprintf(history, sizeof(history), "%s/.vimsync-history", root);
    char folder[256];
    snprintf(folder, sizeof(folder), "%s/notes.txt", history);
    DIR *dir = opendir(folder);
    if (dir == NULL) {
        assert(errno == ENOENT);
        return;
    }
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
        assert(unlink(path) == 0);
    }
    assert(closedir(dir) == 0);
    assert(rmdir(folder) == 0);
    assert(rmdir(history) == 0);
}

static int count_conflicts(const char *folder, int *first, int *second)
{
    *first = 0;
    *second = 0;
    int count = 0;
    DIR *dir = opendir(folder);
    assert(dir != NULL);
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, "conflict") != 0 &&
            strncmp(entry->d_name, "conflict-", strlen("conflict-")) != 0) {
            continue;
        }
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
        struct stat info;
        assert(stat(path, &info) == 0 && (info.st_mode & 0777) == 0600);
        if (file_equals(path, "Writer A\n")) {
            (*first)++;
        } else if (file_equals(path, "Writer B\n")) {
            (*second)++;
        } else {
            fprintf(stderr, "FAIL unexpected conflict contents: %s\n", path);
            exit(1);
        }
        count++;
    }
    assert(closedir(dir) == 0);
    return count;
}

static int check_history(int root_fd, const char *root, const char *path,
                         const char *other_folder)
{
    clear_history(root);
    write_file(path, "Start\n", 6);
    struct document doc = {0};
    char error[DOCUMENT_ERROR_SIZE];
    assert(document_open(&doc, root_fd, root, path, error) == 0);
    assert(document_apply_edit(&doc, "Writer A\n", 1, error) == 1);
    char history[128];
    snprintf(history, sizeof(history), "%s/.vimsync-history", root);
    char folder[256];
    snprintf(folder, sizeof(folder), "%s/notes.txt", history);
    char previous[512];
    snprintf(previous, sizeof(previous), "%s/previous", folder);
    if (access(previous, F_OK) < 0) {
        fprintf(stderr, "FAIL previous history copy was not created\n");
        document_close(&doc);
        return 1;
    }
    assert(file_equals(previous, "Start\n"));
    struct stat info;
    assert(stat(history, &info) == 0 && (info.st_mode & 0777) == 0700);
    assert(stat(folder, &info) == 0 && (info.st_mode & 0777) == 0700);
    assert(stat(previous, &info) == 0 && (info.st_mode & 0777) == 0600);
    int first;
    int second;
    assert(count_conflicts(folder, &first, &second) == 0);
    assert(document_apply_edit(&doc, "Writer A\n", 1, error) == 0);
    assert(file_equals(previous, "Start\n"));
    assert(count_conflicts(folder, &first, &second) == 0);
    assert(document_apply_edit(&doc, "Writer B\n", 1, error) == 1);
    assert(file_equals(path, "Writer B\n") && doc.revision == 3);
    assert(file_equals(previous, "Writer A\n"));
    assert(count_conflicts(folder, &first, &second) == 1);
    assert(first == 1 && second == 0);
    assert(document_apply_edit(&doc, "Writer C\n", 1, error) == 1);
    assert(file_equals(path, "Writer C\n") && doc.revision == 4);
    assert(file_equals(previous, "Writer B\n"));
    int count = count_conflicts(folder, &first, &second);
    int failures = 0;
    if (count != 2 || first != 1 || second != 1) {
        fprintf(stderr, "FAIL conflicts: expected 2 copies, found %d (first=%d, second=%d)\n",
                count, first, second);
        failures++;
    } else {
        puts("PASS two stale saves retain both displaced texts");
    }
    document_close(&doc);
    assert(document_open(&doc, root_fd, root, path, error) == 0);
    assert(strcmp(doc.text, "Writer C\n") == 0 && doc.revision == 1);
    assert(count_conflicts(folder, &first, &second) == count);
    assert(document_apply_edit(&doc, "Restart\n", 1, error) == 1);
    assert(file_equals(previous, "Writer C\n"));
    assert(count_conflicts(folder, &first, &second) == count);
    document_close(&doc);
    clear_history(root);

    write_file(path, "Safe\n", 5);
    assert(document_open(&doc, root_fd, root, path, error) == 0);
    write_file(history, "Blocked\n", 8);
    assert(document_apply_edit(&doc, "Lost\n", 1, error) == -1);
    assert(error[0] != '\0');
    assert(file_equals(path, "Safe\n") && strcmp(doc.text, "Safe\n") == 0);
    assert(doc.revision == 1);
    assert(unlink(history) == 0);
    assert(symlink(other_folder, history) == 0);
    assert(document_apply_edit(&doc, "Lost\n", 1, error) == -1);
    assert(file_equals(path, "Safe\n") && doc.revision == 1);
    assert(unlink(history) == 0);
    assert(mkdir(history, 0700) == 0);
    assert(symlink(other_folder, folder) == 0);
    assert(document_apply_edit(&doc, "Lost\n", 1, error) == -1);
    assert(file_equals(path, "Safe\n") && doc.revision == 1);
    assert(unlink(folder) == 0);
    assert(mkdir(folder, 0700) == 0);
    assert(mkdir(previous, 0700) == 0);
    assert(document_apply_edit(&doc, "Lost\n", 1, error) == -1);
    assert(file_equals(path, "Safe\n") && doc.revision == 1);
    assert(rmdir(previous) == 0);
    document_close(&doc);
    clear_history(root);
    puts("PASS previous text, private history, reopening and failed-history saves");
    return failures;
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
    int failures = check_saving(root_fd, root, path);
    failures += check_history(root_fd, root, path, folder);

    assert(unlink(link_path) == 0);
    assert(rmdir(folder) == 0);
    assert(unlink(path) == 0);
    assert(unlink(outside) == 0);
    assert(close(root_fd) == 0);
    assert(rmdir(root) == 0);
    if (failures == 0) {
        puts("All document checks passed.");
    }
    return failures == 0 ? 0 : 1;
}
