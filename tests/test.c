#define _XOPEN_SOURCE 700

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "document.h"
#include "edit.h"
#include "network.h"
#include "protocol.h"

#define TIMEOUT_MS 3000

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

static void test_edit_positions(void)
{
    // The cursor disambiguates an insertion in the middle of repeated letters.
    CHECK(edit_start("aaaa", "aaaaa", 3) == 2);
    CHECK(edit_start("a\r\nb", "a\r\n\r\nb", 3) == 1);
    CHECK(edit_start("é", "è", 2) == 0);
    CHECK(edit_start("aaaa", "aaa", 1) == 1);
    CHECK(insertion_end("base", "bZase", 1) == 2);
    CHECK(insertion_end("", "é\r\n", 0) == 2);
    CHECK(insertion_end("abcd", "acd", 1) == 0);
    CHECK(!text_boundary("é", 1));
    CHECK(!text_boundary("a\r\n", 2));

    const struct {
        const char *mine;
        size_t start;
        const char *peer;
        size_t peer_start;
        const char *merged;
        size_t cursor;
        size_t moved;
    } cases[] = {
        {"aXbcd", 1, "abcYd", 3, "aXbcYd", 2, 2},
        {"abcYd", 3, "aXbcd", 1, "aXbcYd", 4, 5},
        {"abXcd", 2, "abYcd", 2, "abYXcd", 3, 4},
        {"abcd", 4, "aé夹bcd", 1, "aé夹bcd", 2, 7},
        {"abcd", 4, "cd", 0, "cd", 3, 1},
        {"abcd", 4, "ad", 1, "ad", 2, 1},
        {"abXcd", 2, "ad", 1, "aXd", 3, 2},
        {"ad", 1, "abXcd", 2, "aXd", 1, 2},
        {"ad", 1, "ab", 2, "a", 1, 1},
        {"aXd", 1, "aY", 1, "aYX", 2, 3},
        {"aXbcd", 1, "abYd", 2, "aXbYd", 4, 4},
        {"abcd", 4, "aXbcd", 1, "aXbcd", SIZE_MAX, SIZE_MAX},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        struct edit_positions pos = {.start = cases[i].start, .cursor = cases[i].cursor};
        char *merged = merge_edit("abcd", cases[i].mine, cases[i].peer,
                                  cases[i].peer_start, &pos);
        CHECK(merged != NULL);
        CHECK(strcmp(merged, cases[i].merged) == 0);
        CHECK(pos.cursor == cases[i].moved);
        free(merged);
    }
    // Vim supplies one final newline even when two people start an empty file.
    struct edit_positions pos = {.cursor = 1};
    char *merged = merge_edit("", "X\n", "X\n", 0, &pos);
    CHECK(merged != NULL && strcmp(merged, "XX\n") == 0);
    CHECK(pos.cursor == 2 && pos.start == 1);
    free(merged);
    pos = (struct edit_positions){0};
    merged = merge_edit("", "", "é\r\n", 0, &pos);
    CHECK(merged != NULL && strcmp(merged, "é\r\n") == 0);
    CHECK(pos.cursor == 2);
    free(merged);
    puts("PASS edits preserve both insertions and move the cursor by UTF-8 bytes");
}

static void test_transform_rules(void)
{
    // Both editors start from "abcd". Check where our pending edit moves.
    const struct {
        const char *local;
        const char *peer;
        size_t local_start;
        size_t peer_start;
        size_t moved;
        const char *result;
    } cases[] = {
        {"abXcd", "abYYcd", 2, 2, 4, "abYYXcd"}, // insert before insert
        {"abd", "abYYcd", 2, 2, 4, "abYYd"},     // insert before delete
        {"abXcd", "bcd", 2, 0, 1, "bXcd"},       // delete before insert
        {"abd", "bcd", 2, 0, 1, "bd"},           // delete before delete
        {"abXcd", "abd", 2, 2, 2, "abXd"},       // delete at the insertion point
        {"abd", "abd", 2, 2, 2, "abd"},          // delete the same letter once
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        struct edit_positions pos = {.start = cases[i].local_start};
        char *text = merge_edit("abcd", cases[i].local, cases[i].peer, cases[i].peer_start, &pos);
        CHECK(text != NULL);
        CHECK(strcmp(text, cases[i].result) == 0);
        CHECK(pos.start == cases[i].moved);
        free(text);
    }
    puts("PASS insert and delete positions follow earlier edits and resolve ties");
}

static void test_addresses(void)
{
    struct address address;
    CHECK(parse_address("127.0.0.1:/notes.txt", &address) == 0);
    CHECK(strcmp(address.host, "127.0.0.1") == 0);
    CHECK(strcmp(address.port, DEFAULT_PORT) == 0);
    CHECK(strcmp(address.path, "/notes.txt") == 0);

    CHECK(parse_address("127.0.0.1:5050:/notes.txt", &address) == 0);
    CHECK(strcmp(address.port, "5050") == 0);
    CHECK(parse_address("[::1]:2345:/two words", &address) == 0);
    CHECK(strcmp(address.host, "::1") == 0);
    CHECK(strcmp(address.port, "2345") == 0);
    CHECK(strcmp(address.path, "/two words") == 0);

    CHECK(parse_address("127.0.0.1:65536:/notes.txt", &address) < 0);
    CHECK(parse_address("[::1:2345:/notes.txt", &address) < 0);
    CHECK(parse_address("127.0.0.1:notes.txt", &address) < 0);
}

static void test_text_validation(void)
{
    CHECK(is_valid_text("\xc3\xa9\r\n", 4));
    CHECK(is_valid_text("", 0));
    CHECK(!is_valid_text("\xc0\x80", 2));
    CHECK(!is_valid_text("\xed\xa0\x80", 3));
    CHECK(!is_valid_text("a\0b", 3));
    CHECK(!is_valid_text("a\nb\r\n", 5));
}

static void check_message(const struct message *message, enum message_type type,
                          uint32_t revision, const char *text)
{
    CHECK(message->type == type);
    CHECK(message->revision == revision);
    CHECK(message->length == strlen(text));
    CHECK(strcmp(message->text, text) == 0);
}

static void expect_wire_message(struct connection *conn, enum message_type type,
                                uint32_t revision, const char *text)
{
    struct message message;
    CHECK(next_message(conn, &message) == 1);
    check_message(&message, type, revision, text);
    free(message.text);
}

static void test_wire_framing(void)
{
    const unsigned char edit[] = {
        0x56, 0x53, 0x02, 0x02, 0, 0, 0, 3, 1, 2, 3, 4, 0, 0, 0, 1, 'a', 'b', 'c',
    };
    const unsigned char saved[] = {
        0x56, 0x53, 0x02, 0x04, 0, 0, 0, 2, 0, 0, 0, 9, 0, 0, 0, 0, 'o', 'k',
    };
    struct connection conn = {0};
    CHECK(queue_message_at(&conn, MSG_EDIT, 0x01020304, "abc", 1) == 0);
    CHECK(conn.outgoing.length == sizeof(edit));
    CHECK(memcmp(conn.outgoing.data, edit, sizeof(edit)) == 0);

    // A partial frame stays queued until its last byte arrives.
    struct message incomplete;
    for (size_t i = 0; i < sizeof(edit); i++) {
        CHECK(queue_append(&conn.incoming, edit + i, 1) == 0);
        if (i + 1 < sizeof(edit)) {
            CHECK(next_message(&conn, &incomplete) == 0);
        }
    }
    CHECK(next_message(&conn, &incomplete) == 1);
    CHECK(incomplete.start == 1);
    check_message(&incomplete, MSG_EDIT, 0x01020304, "abc");
    free(incomplete.text);
    CHECK(conn.incoming.length == 0);

    // One TCP read can contain two frames.
    CHECK(queue_append(&conn.incoming, edit, sizeof(edit)) == 0);
    CHECK(queue_append(&conn.incoming, saved, sizeof(saved)) == 0);
    expect_wire_message(&conn, MSG_EDIT, 0x01020304, "abc");
    expect_wire_message(&conn, MSG_SAVED, 9, "ok");
    CHECK(conn.incoming.length == 0);

    // An edit cannot start past the end of its own text.
    unsigned char bad_position[sizeof(edit)];
    memcpy(bad_position, edit, sizeof(edit));
    bad_position[15] = 4;
    CHECK(queue_append(&conn.incoming, bad_position, sizeof(bad_position)) == 0);
    CHECK(next_message(&conn, &incomplete) < 0);
    connection_free(&conn);

    // Reject a claimed 256 KiB + 1 payload as soon as its header arrives.
    const unsigned char oversized[] = {
        0x56, 0x53, 0x02, 0x02, 0, 4, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0,
    };
    CHECK(queue_append(&conn.incoming, oversized, sizeof(oversized)) == 0);
    CHECK(next_message(&conn, &incomplete) < 0);
    connection_free(&conn);
}

static void wait_for_fd(int fd, short events, int64_t deadline)
{
    struct pollfd ready = {.fd = fd, .events = events};
    int result;
    do {
        int64_t remaining = deadline - current_time_ms();
        CHECK(remaining > 0);
        result = poll(&ready, 1, (int)remaining);
    } while (result < 0 && errno == EINTR);
    CHECK(result == 1);
    CHECK((ready.revents & events) != 0);
}

static void test_loopback(void)
{
    unsigned port;
    int listener = listen_for_clients("127.0.0.1", "0", &port);
    if (listener < 0) {
        perror("listen on 127.0.0.1");
        exit(EXIT_FAILURE);
    }
    CHECK(port > 0 && port <= 65535);
    char port_text[6];
    snprintf(port_text, sizeof(port_text), "%u", port);

    int64_t deadline = current_time_ms() + TIMEOUT_MS;
    int client = connect_to_server("127.0.0.1", port_text);
    CHECK(client >= 0);
    wait_for_fd(client, POLLOUT, deadline);
    CHECK(finish_connecting(client) == 0);

    wait_for_fd(listener, POLLIN, deadline);
    int peer = accept(listener, NULL, NULL);
    CHECK(peer >= 0);
    CHECK(set_nonblocking(peer) == 0);

    struct connection sender = {0};
    struct connection receiver = {0};
    const char text[] = "loopback\n";
    CHECK(queue_message(&sender, MSG_EDIT, 7, text) == 0);
    while (sender.outgoing.length > 0) {
        wait_for_fd(client, POLLOUT, deadline);
        CHECK(send_bytes(&sender, client) == 0);
    }
    while (receiver.incoming.length < HEADER_SIZE + sizeof(text) - 1) {
        wait_for_fd(peer, POLLIN, deadline);
        CHECK(receive_bytes(&receiver, peer) == 0);
    }
    expect_wire_message(&receiver, MSG_EDIT, 7, text);
    CHECK(receiver.incoming.length == 0);

    connection_free(&sender);
    connection_free(&receiver);
    close(peer);
    close(client);
    close(listener);
}

static void write_file(const char *path, const char *text, size_t length)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0640);
    CHECK(fd >= 0);
    CHECK(write_all(fd, text, length) == 0);
    CHECK(close(fd) == 0);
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
    CHECK(strcmp(doc.text, expected) == 0);
    CHECK(strcmp(doc.name, "notes.txt") == 0);
    CHECK(strcmp(doc.path, path) == 0);
    CHECK(doc.revision == 1);
    CHECK(doc.users == 0);
    int owned_fd = doc.dir_fd;
    document_close(&doc);
    CHECK(doc.text == NULL);
    CHECK(doc.dir_fd == -1);
    CHECK(fcntl(owned_fd, F_GETFD) == -1 && errno == EBADF);
    CHECK(fcntl(root_fd, F_GETFD) >= 0);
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
    CHECK(error[0] != '\0');
    CHECK(doc.text == NULL);
    CHECK(doc.dir_fd == -1);
    document_close(&doc);
    CHECK(fcntl(root_fd, F_GETFD) >= 0);
}

static void check_paths(int root_fd, const char *root, const char *path,
                         const char *folder)
{
    char reserved[128];
    snprintf(reserved, sizeof(reserved), "%s/.vimsync-history", root);
    write_file(reserved, "Recovery\n", 9);
    check_refused(root_fd, root, reserved);
    CHECK(unlink(reserved) == 0);
    CHECK(mkdir(reserved, 0700) == 0);
    char previous[256];
    snprintf(previous, sizeof(previous), "%s/previous", reserved);
    write_file(previous, "Recovery\n", 9);
    check_refused(root_fd, root, previous);
    CHECK(unlink(previous) == 0);
    CHECK(rmdir(reserved) == 0);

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
    CHECK(unlink(invalid) == 0);

    char linked_folder[128];
    snprintf(linked_folder, sizeof(linked_folder), "%s/linked-folder", root);
    CHECK(symlink(folder, linked_folder) == 0);
    snprintf(invalid, sizeof(invalid), "%s/notes.txt", linked_folder);
    check_refused(root_fd, root, invalid);
    CHECK(unlink(linked_folder) == 0);
    CHECK(unlink(nested) == 0);

    write_file(path, "Root\n", 5);
    char hard_link[128];
    snprintf(hard_link, sizeof(hard_link), "%s/hard-link", root);
    CHECK(link(path, hard_link) == 0);
    check_refused(root_fd, root, path);
    check_refused(root_fd, root, hard_link);
    CHECK(unlink(hard_link) == 0);
    check_open(root_fd, root, path, "Root\n");

    char pipe_path[128];
    snprintf(pipe_path, sizeof(pipe_path), "%s/pipe", root);
    CHECK(mkfifo(pipe_path, 0600) == 0);
    check_refused(root_fd, root, pipe_path);
    CHECK(unlink(pipe_path) == 0);
    puts("PASS nested files, reserved paths, path components, linked folders, hard links and FIFOs");
}

static int file_equals(const char *path, const char *expected)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0 && errno == ENOENT) {
        return 0;
    }
    CHECK(fd >= 0);
    size_t length = strlen(expected);
    char *text = malloc(length + 1);
    CHECK(text != NULL);
    size_t used = 0;
    while (used < length + 1) {
        ssize_t count = read(fd, text + used, length + 1 - used);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        CHECK(count >= 0);
        if (count == 0) {
            break;
        }
        used += (size_t)count;
    }
    CHECK(close(fd) == 0);
    int equal = used == length && memcmp(text, expected, length) == 0;
    free(text);
    return equal;
}

static int check_saving(int root_fd, const char *root, const char *path)
{
    write_file(path, "Before\n", 7);
    CHECK(chmod(path, 0640) == 0);
    struct stat before;
    CHECK(stat(path, &before) == 0);
    int old_fd = open(path, O_RDONLY);
    CHECK(old_fd >= 0);
    struct document doc = {0};
    char error[DOCUMENT_ERROR_SIZE];
    CHECK(document_open(&doc, root_fd, root, path, error) == 0);
    CHECK(document_apply_edit(&doc, "After\n", 1, error) == 1);
    CHECK(file_equals(path, "After\n"));
    CHECK(strcmp(doc.text, "After\n") == 0 && doc.revision == 2);
    char old_text[16];
    CHECK(read(old_fd, old_text, sizeof(old_text)) == 7);
    CHECK(memcmp(old_text, "Before\n", 7) == 0);
    CHECK(close(old_fd) == 0);
    struct stat after;
    CHECK(stat(path, &after) == 0);
    int failures = 0;
    if ((before.st_mode & 0777) != (after.st_mode & 0777)) {
        fprintf(stderr, "FAIL permissions: before %03o, after %03o\n",
                (unsigned)(before.st_mode & 0777), (unsigned)(after.st_mode & 0777));
        failures++;
    } else {
        puts("PASS file permissions preserved");
    }
    CHECK(document_apply_edit(&doc, "After\n", 1, error) == 0);
    CHECK(doc.revision == 2);
    CHECK(document_apply_edit(&doc, "", 2, error) == 1);
    CHECK(file_equals(path, "") && doc.text[0] == '\0' && doc.revision == 3);
    char *large = malloc(262146);
    CHECK(large != NULL);
    memset(large, 'x', 262145);
    large[262145] = '\0';
    CHECK(document_apply_edit(&doc, large, 3, error) == -1);
    CHECK(error[0] != '\0');
    CHECK(file_equals(path, "") && doc.revision == 3);
    large[262144] = '\0';
    CHECK(document_apply_edit(&doc, large, 3, error) == 1);
    CHECK(file_equals(path, large) && doc.revision == 4);
    free(large);
    write_file(path, "External\n", 9);
    CHECK(document_apply_edit(&doc, "Do not overwrite\n", 4, error) == -1);
    CHECK(error[0] != '\0');
    CHECK(file_equals(path, "External\n") && doc.revision == 4);
    document_close(&doc);
    CHECK(chmod(path, 0440) == 0);
    CHECK(document_open(&doc, root_fd, root, path, error) == 0);
    CHECK(document_apply_edit(&doc, "Read only\n", 1, error) == -1);
    CHECK(file_equals(path, "External\n") && doc.revision == 1);
    CHECK(chmod(path, 0640) == 0);
    doc.revision = UINT32_MAX;
    CHECK(document_apply_edit(&doc, "No wrap\n", UINT32_MAX, error) == -1);
    CHECK(file_equals(path, "External\n") && doc.revision == UINT32_MAX);
    document_close(&doc);
    DIR *dir = opendir(root);
    CHECK(dir != NULL);
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        CHECK(strncmp(entry->d_name, ".vimsync-tmp-", strlen(".vimsync-tmp-")) != 0);
    }
    CHECK(closedir(dir) == 0);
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
        CHECK(errno == ENOENT);
        return;
    }
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) {
            continue;
        }
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
        CHECK(unlink(path) == 0);
    }
    CHECK(closedir(dir) == 0);
    CHECK(rmdir(folder) == 0);
    CHECK(rmdir(history) == 0);
}

// A null expected text counts every conflict copy.
static int count_conflicts(const char *folder, const char *expected)
{
    int count = 0;
    DIR *dir = opendir(folder);
    CHECK(dir != NULL);
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, "conflict") != 0 &&
            strncmp(entry->d_name, "conflict-", strlen("conflict-")) != 0) {
            continue;
        }
        char path[512];
        int length = snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
        CHECK(length >= 0 && (size_t)length < sizeof(path));
        struct stat info;
        CHECK(stat(path, &info) == 0 && (info.st_mode & 0777) == 0600);
        if (expected == NULL || file_equals(path, expected)) {
            count++;
        }
    }
    CHECK(closedir(dir) == 0);
    return count;
}

static int check_history(int root_fd, const char *root, const char *path,
                         const char *other_folder)
{
    clear_history(root);
    write_file(path, "Start\n", 6);
    struct document doc = {0};
    char error[DOCUMENT_ERROR_SIZE];
    CHECK(document_open(&doc, root_fd, root, path, error) == 0);
    CHECK(document_apply_edit(&doc, "Writer A\n", 1, error) == 1);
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
    CHECK(file_equals(previous, "Start\n"));
    struct stat info;
    CHECK(stat(history, &info) == 0 && (info.st_mode & 0777) == 0700);
    CHECK(stat(folder, &info) == 0 && (info.st_mode & 0777) == 0700);
    CHECK(stat(previous, &info) == 0 && (info.st_mode & 0777) == 0600);
    CHECK(count_conflicts(folder, NULL) == 0);
    CHECK(document_apply_edit(&doc, "Writer A\n", 1, error) == 0);
    CHECK(file_equals(previous, "Start\n"));
    CHECK(count_conflicts(folder, NULL) == 0);
    CHECK(document_apply_edit(&doc, "Writer B\n", 1, error) == 1);
    CHECK(file_equals(path, "Writer B\n") && doc.revision == 3);
    CHECK(file_equals(previous, "Writer A\n"));
    CHECK(count_conflicts(folder, NULL) == 1);
    CHECK(count_conflicts(folder, "Writer A\n") == 1);
    CHECK(document_apply_edit(&doc, "Writer C\n", 1, error) == 1);
    CHECK(file_equals(path, "Writer C\n") && doc.revision == 4);
    CHECK(file_equals(previous, "Writer B\n"));
    CHECK(count_conflicts(folder, NULL) == 2);
    CHECK(count_conflicts(folder, "Writer A\n") == 1);
    CHECK(count_conflicts(folder, "Writer B\n") == 1);
    puts("PASS two stale saves retain both displaced texts");
    document_close(&doc);
    CHECK(document_open(&doc, root_fd, root, path, error) == 0);
    CHECK(strcmp(doc.text, "Writer C\n") == 0 && doc.revision == 1);
    CHECK(count_conflicts(folder, NULL) == 2);
    CHECK(document_apply_edit(&doc, "Restart\n", 1, error) == 1);
    CHECK(file_equals(previous, "Writer C\n"));
    CHECK(count_conflicts(folder, NULL) == 2);
    document_close(&doc);
    clear_history(root);

    write_file(path, "Safe\n", 5);
    CHECK(document_open(&doc, root_fd, root, path, error) == 0);
    write_file(history, "Blocked\n", 8);
    CHECK(document_apply_edit(&doc, "Lost\n", 1, error) == -1);
    CHECK(error[0] != '\0');
    CHECK(file_equals(path, "Safe\n") && strcmp(doc.text, "Safe\n") == 0);
    CHECK(doc.revision == 1);
    CHECK(unlink(history) == 0);
    CHECK(symlink(other_folder, history) == 0);
    CHECK(document_apply_edit(&doc, "Lost\n", 1, error) == -1);
    CHECK(file_equals(path, "Safe\n") && doc.revision == 1);
    CHECK(unlink(history) == 0);
    CHECK(mkdir(history, 0700) == 0);
    CHECK(symlink(other_folder, folder) == 0);
    CHECK(document_apply_edit(&doc, "Lost\n", 1, error) == -1);
    CHECK(file_equals(path, "Safe\n") && doc.revision == 1);
    CHECK(unlink(folder) == 0);
    CHECK(mkdir(folder, 0700) == 0);
    CHECK(mkdir(previous, 0700) == 0);
    CHECK(document_apply_edit(&doc, "Lost\n", 1, error) == -1);
    CHECK(file_equals(path, "Safe\n") && doc.revision == 1);
    CHECK(rmdir(previous) == 0);
    document_close(&doc);
    clear_history(root);
    puts("PASS previous text, private history, reopening and failed-history saves");
    return 0;
}

static void test_document(void)
{
    char root[] = "/tmp/vimsync-open-XXXXXX";
    CHECK(mkdtemp(root) != NULL);
    int root_fd = open(root, O_RDONLY | O_DIRECTORY);
    CHECK(root_fd >= 0);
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
    CHECK(large != NULL);
    memset(large, 'x', 262144);
    large[262144] = '\0';
    write_file(path, large, 262144);
    check_open(root_fd, root, path, large);
    int fd = open(path, O_WRONLY);
    CHECK(fd >= 0);
    CHECK(ftruncate(fd, 262145) == 0);
    CHECK(close(fd) == 0);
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
    CHECK(mkdir(folder, 0700) == 0);
    check_refused(root_fd, root, folder);
    char link_path[128];
    snprintf(link_path, sizeof(link_path), "%s/link.txt", root);
    CHECK(symlink(outside, link_path) == 0);
    check_refused(root_fd, root, link_path);
    puts("PASS outside paths, traversal, relative paths, long paths, missing files, directories and symlinks");

    check_paths(root_fd, root, path, folder);
    int failures = check_saving(root_fd, root, path);
    failures += check_history(root_fd, root, path, folder);

    CHECK(unlink(link_path) == 0);
    CHECK(rmdir(folder) == 0);
    CHECK(unlink(path) == 0);
    CHECK(unlink(outside) == 0);
    CHECK(close(root_fd) == 0);
    CHECK(rmdir(root) == 0);
    CHECK(failures == 0);
    puts("All document checks passed.");
}

static pid_t start_vim(const char *launcher, const char *home, const char *probe,
                       const char *address, int *terminal)
{
    struct winsize size = {.ws_row = 24, .ws_col = 80};
    pid_t child = forkpty(terminal, NULL, NULL, &size);
    if (child == 0) {
        const char *path = getenv("PATH");
        if (path == NULL) {
            path = "/usr/bin:/bin";
        }
        size_t length = strlen(home) + strlen(path) + 2;
        char *test_path = malloc(length);
        if (test_path == NULL) {
            _exit(126);
        }
        snprintf(test_path, length, "%s:%s", home, path);
        int path_result = setenv("PATH", test_path, 1);
        free(test_path);

        // Keep Vim's personal settings and cache inside the test directory.
        if (path_result < 0 || setenv("TERM", "xterm", 1) < 0 ||
            setenv("VIMINIT", "set nomore shortmess+=I viminfofile=NONE", 1) < 0 ||
            setenv("HOME", home, 1) < 0 ||
            setenv("TMPDIR", home, 1) < 0 ||
            setenv("XDG_CONFIG_HOME", home, 1) < 0 ||
            setenv("XDG_CACHE_HOME", home, 1) < 0 ||
            setenv("VS_TEST_PROBE", probe, 1) < 0 || chdir(home) < 0) {
            _exit(126);
        }
        execl(launcher, launcher, address, (char *)NULL);
        _exit(127);
    }
    return child;
}

// Drain Vim's screen output so a full terminal cannot block it.
static void drain_terminal(struct pollfd *output)
{
    if (poll(output, 1, 15) <= 0) {
        return;
    }

    char buffer[1024];
    ssize_t count = 0;
    if (output->revents & POLLIN) {
        count = read(output->fd, buffer, sizeof(buffer));
    }
    if (count == 0 || (count < 0 && errno != EINTR)) {
        output->fd = -1;
    }
}

static void kill_test_child(pid_t child)
{
    if (child > 0) {
        kill(child, SIGKILL);
        while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {
        }
    }
}

static int wait_for_child(pid_t child, int terminal, const char *name)
{
    struct pollfd output = {.fd = terminal, .events = POLLIN};
    int64_t deadline = current_time_ms() + TIMEOUT_MS;
    while (current_time_ms() < deadline) {
        int status;
        pid_t done = waitpid(child, &status, WNOHANG);
        if (done == child) {
            if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
                return 0;
            }
            if (WIFEXITED(status)) {
                fprintf(stderr, "%s exited with status %d.\n", name, WEXITSTATUS(status));
            } else {
                fprintf(stderr, "%s did not exit normally.\n", name);
            }
            return 1;
        }
        if (done < 0 && errno != EINTR) {
            perror("waitpid");
            return 1;
        }

        drain_terminal(&output);
    }

    fprintf(stderr, "%s did not exit within %d ms.\n", name, TIMEOUT_MS);
    kill_test_child(child);
    return 1;
}

static int type_keys(int terminal, const char *keys)
{
    if (write_all(terminal, keys, strlen(keys)) == 0) {
        return 0;
    }
    perror("write Vim keys");
    return 1;
}

static int wait_for_probe(int terminal, const char *probe)
{
    const char expected[] = "Disconnected\nhello from VimSync";
    struct pollfd output = {.fd = terminal, .events = POLLIN};
    int64_t deadline = current_time_ms() + TIMEOUT_MS;

    for (;;) {
        FILE *file = fopen(probe, "rb");
        if (file != NULL) {
            char actual[sizeof(expected)];
            size_t count = fread(actual, 1, sizeof(actual), file);
            int matches = !ferror(file) && count == sizeof(expected) - 1 &&
                          memcmp(actual, expected, sizeof(expected) - 1) == 0;
            fclose(file);
            if (matches) {
                return 0;
            }
        } else if (errno != ENOENT) {
            perror("open Vim probe");
            return 1;
        }

        if (output.fd < 0) {
            fprintf(stderr, "Vim closed its terminal before the probe contained \"%s\".\n",
                    expected);
            return 1;
        }
        if (current_time_ms() >= deadline) {
            fprintf(stderr, "Vim probe did not contain \"%s\" within %d ms.\n",
                    expected, TIMEOUT_MS);
            return 1;
        }
        drain_terminal(&output);
    }
}

static int test_vim_buffer(int terminal, const char *probe)
{
    struct pollfd output = {.fd = terminal, .events = POLLIN};
    if (poll(&output, 1, TIMEOUT_MS) <= 0 || (output.revents & POLLIN) == 0) {
        fputs("Vim did not start drawing its screen.\n", stderr);
        return 1;
    }

    // Escape leaves Insert mode, and carriage return runs each command.
    const char keys[] = "ihello from VimSync\033"
                        ":let status = exists(':VimSync') == 2 ? "
                        "luaeval('VimSync.status()') : 'Plugin missing'\r"
                        ":call writefile([status] + getline(1, '$'), $VS_TEST_PROBE, 'b')\r"
                        ":qa!\r";
    if (type_keys(terminal, keys) != 0) {
        return 1;
    }

    return wait_for_probe(terminal, probe);
}

static int remove_test_entry(const char *path, const struct stat *info,
                             int type, struct FTW *entry)
{
    (void)info;
    (void)type;
    (void)entry;
    return remove(path);
}

static pid_t server_pid;
#define SERVER_ROOT_TEMPLATE "/tmp/vimsync-server-XXXXXX"
static char server_root[sizeof(SERVER_ROOT_TEMPLATE)];

struct sync_editor {
    pid_t pid;
    struct pollfd output;
    char probe[sizeof(server_root) + sizeof("/vim-1/probe")];
};

static struct sync_editor sync_editors[2];

static void cleanup_sync_test(void)
{
    for (size_t i = 0; i < 2; i++) {
        kill_test_child(sync_editors[i].pid);
    }
    kill_test_child(server_pid);
    if (server_root[0] != '\0') {
        nftw(server_root, remove_test_entry, 8, FTW_DEPTH | FTW_PHYS);
    }
}

static void create_server_root(void)
{
    char root[] = SERVER_ROOT_TEMPLATE;
    CHECK(mkdtemp(root) != NULL);
    strcpy(server_root, root);
}

static void remove_server_root(void)
{
    CHECK(nftw(server_root, remove_test_entry, 8, FTW_DEPTH | FTW_PHYS) == 0);
    server_root[0] = '\0';
}

static void start_server_with_log(const char *program, char port[6], int log_fd)
{
    int output[2];
    CHECK(pipe(output) == 0);
    server_pid = fork();
    CHECK(server_pid >= 0);
    if (server_pid == 0) {
        close(output[0]);
        if (dup2(output[1], STDOUT_FILENO) < 0) {
            _exit(126);
        }
        if (output[1] != STDOUT_FILENO) {
            close(output[1]);
        }
        if (log_fd >= 0) {
            if (dup2(log_fd, STDERR_FILENO) < 0) {
                _exit(126);
            }
            if (log_fd != STDERR_FILENO) {
                close(log_fd);
            }
        }
        // Let the OS choose a free port so concurrent tests do not clash.
        execl(program, program, "-b", "127.0.0.1", "-p", "0", server_root,
              (char *)NULL);
        perror(program);
        _exit(127);
    }

    CHECK(close(output[1]) == 0);
    wait_for_fd(output[0], POLLIN, current_time_ms() + TIMEOUT_MS);
    char line[256];
    ssize_t count = read(output[0], line, sizeof(line) - 1);
    CHECK(count > 0);
    line[count] = '\0';
    CHECK(close(output[0]) == 0);
    unsigned bound_port;
    CHECK(sscanf(line, "VimSync listening on 127.0.0.1 port %u", &bound_port) == 1);
    CHECK(bound_port > 0 && bound_port <= 65535);
    snprintf(port, 6, "%u", bound_port);
}

static void start_server(const char *program, char port[6])
{
    start_server_with_log(program, port, -1);
}

static void stop_server(void)
{
    CHECK(kill(server_pid, SIGINT) == 0);
    int result = wait_for_child(server_pid, -1, "Server");
    server_pid = 0;
    CHECK(result == 0);
}

struct test_client {
    int fd;
    struct connection conn;
};

static void send_message_at(struct test_client *client, enum message_type type,
                            uint32_t revision, const char *text, uint32_t start)
{
    CHECK(queue_message_at(&client->conn, type, revision, text, start) == 0);
    int64_t deadline = current_time_ms() + TIMEOUT_MS;
    while (client->conn.outgoing.length > 0) {
        wait_for_fd(client->fd, POLLOUT, deadline);
        CHECK(send_bytes(&client->conn, client->fd) == 0);
    }
}

static void send_message(struct test_client *client, enum message_type type,
                         uint32_t revision, const char *text)
{
    send_message_at(client, type, revision, text, 0);
}

static struct message read_server_message(struct test_client *client)
{
    struct message message;
    int64_t deadline = current_time_ms() + TIMEOUT_MS;
    int result = next_message(&client->conn, &message);
    while (result == 0) {
        wait_for_fd(client->fd, POLLIN, deadline);
        CHECK(receive_bytes(&client->conn, client->fd) == 0);
        result = next_message(&client->conn, &message);
    }
    CHECK(result == 1);
    return message;
}

static void expect_server_message(struct test_client *client, enum message_type type,
                                  uint32_t revision, const char *text)
{
    struct message message = read_server_message(client);
    if (message.type != type || message.revision != revision || strcmp(message.text, text) != 0) {
        fprintf(stderr, "Expected type %d at revision %u with text <%s>, "
                        "got type %d at revision %u with text <%s>.\n",
                type, revision, text, message.type, message.revision, message.text);
    }
    check_message(&message, type, revision, text);
    free(message.text);
}

static struct test_client open_shared_file(const char *port, const char *path,
                                          const char *text)
{
    struct test_client client = {.fd = connect_to_server("127.0.0.1", port)};
    CHECK(client.fd >= 0);
    wait_for_fd(client.fd, POLLOUT, current_time_ms() + TIMEOUT_MS);
    CHECK(finish_connecting(client.fd) == 0);
    send_message(&client, MSG_OPEN, 0, path);
    expect_server_message(&client, MSG_STATE, 1, text);
    return client;
}

static void close_test_client(struct test_client *client)
{
    CHECK(close(client->fd) == 0);
    connection_free(&client->conn);
}

static void test_server(const char *program)
{
    char path[sizeof(server_root) + sizeof("/notes.txt")];
    snprintf(path, sizeof(path), "%s/notes.txt", server_root);
    write_file(path, "start\n", strlen("start\n"));

    char port[6];
    start_server(program, port);
    struct test_client first = open_shared_file(port, path, "start\n");
    struct test_client second = open_shared_file(port, path, "start\n");

    send_message(&first, MSG_EDIT, 1, "first edit\n");
    expect_server_message(&first, MSG_SAVED, 2, "first edit\n");
    expect_server_message(&second, MSG_STATE, 2, "first edit\n");
    CHECK(file_equals(path, "first edit\n"));

    send_message(&second, MSG_EDIT, 1, "stale edit\n");
    expect_server_message(&second, MSG_RETRY, 2, "");
    CHECK(file_equals(path, "first edit\n"));

    send_message_at(&second, MSG_EDIT, 2, "first edit!\n", 10);
    expect_server_message(&second, MSG_SAVED, 3, "first edit!\n");
    expect_server_message(&first, MSG_STATE, 3, "first edit!\n");
    CHECK(file_equals(path, "first edit!\n"));
    char history[sizeof(server_root) + sizeof("/.vimsync-history/notes.txt")];
    snprintf(history, sizeof(history), "%s/.vimsync-history/notes.txt", server_root);
    char previous[sizeof(history) + sizeof("/previous")];
    snprintf(previous, sizeof(previous), "%s/previous", history);
    CHECK(file_equals(previous, "first edit\n"));
    CHECK(count_conflicts(history, NULL) == 0);

    // The bytes before the reported start must match the saved revision.
    send_message_at(&second, MSG_EDIT, 3, "wrong prefix", 5);
    expect_server_message(&second, MSG_FAILURE, 0, "Invalid edit position");
    CHECK(file_equals(path, "first edit!\n"));
    close_test_client(&first);
    close_test_client(&second);
    stop_server();

    start_server(program, port);
    struct test_client reopened = open_shared_file(port, path, "first edit!\n");
    close_test_client(&reopened);
    stop_server();
    puts("PASS stale edits retry, bad positions are refused, and saves survive restart");
}

static void test_full_server(const char *program)
{
    char path[sizeof(server_root) + sizeof("/full.txt")];
    snprintf(path, sizeof(path), "%s/full.txt", server_root);
    write_file(path, "start\n", strlen("start\n"));

    char port[6];
    start_server(program, port);
    struct test_client clients[MAX_CLIENTS];
    for (int i = 0; i < MAX_CLIENTS; i++) {
        clients[i] = open_shared_file(port, path, "start\n");
    }

    struct test_client extra = {.fd = connect_to_server("127.0.0.1", port)};
    CHECK(extra.fd >= 0);
    wait_for_fd(extra.fd, POLLOUT, current_time_ms() + TIMEOUT_MS);
    CHECK(finish_connecting(extra.fd) == 0);
    expect_server_message(&extra, MSG_FAILURE, 0, "Server is full");
    wait_for_fd(extra.fd, POLLIN, current_time_ms() + TIMEOUT_MS);
    char byte;
    CHECK(read(extra.fd, &byte, 1) == 0);
    close_test_client(&extra);

    send_message(&clients[0], MSG_EDIT, 1, "start\n");
    expect_server_message(&clients[0], MSG_SAVED, 1, "start\n");
    for (int i = 0; i < MAX_CLIENTS; i++) {
        close_test_client(&clients[i]);
    }
    stop_server();
    puts("PASS full server sends FAILURE before closing an extra client");
}

static void test_empty_save_restart(const char *program)
{
    const char original[] = "delete me\n";
    char path[sizeof(server_root) + sizeof("/empty.txt")];
    snprintf(path, sizeof(path), "%s/empty.txt", server_root);
    write_file(path, original, strlen(original));
    char previous[sizeof(server_root) + sizeof("/.vimsync-history/empty.txt/previous")];
    snprintf(previous, sizeof(previous), "%s/.vimsync-history/empty.txt/previous", server_root);

    char port[6];
    start_server(program, port);
    struct test_client writer = open_shared_file(port, path, original);
    struct test_client peer = open_shared_file(port, path, original);
    send_message(&writer, MSG_EDIT, 1, "");
    expect_server_message(&writer, MSG_SAVED, 2, "");
    expect_server_message(&peer, MSG_STATE, 2, "");
    struct stat info;
    CHECK(stat(path, &info) == 0 && info.st_size == 0);
    CHECK(file_equals(previous, original));
    close_test_client(&writer);
    close_test_client(&peer);
    stop_server();

    start_server(program, port);
    struct test_client reopened = open_shared_file(port, path, "");
    CHECK(stat(path, &info) == 0 && info.st_size == 0);
    CHECK(file_equals(previous, original));
    close_test_client(&reopened);
    stop_server();
    puts("PASS empty save and previous text survive a server restart");
}

static void test_client_drop_logs(const char *program)
{
    char path[sizeof(server_root) + sizeof("/drops.txt")];
    snprintf(path, sizeof(path), "%s/drops.txt", server_root);
    write_file(path, "start\n", strlen("start\n"));
    char log_path[sizeof(server_root) + sizeof("/drops.log")];
    snprintf(log_path, sizeof(log_path), "%s/drops.log", server_root);
    int log_fd = open(log_path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    CHECK(log_fd >= 0);

    char port[6];
    start_server_with_log(program, port, log_fd);
    struct test_client clients[MAX_CLIENTS];
    for (int i = 0; i < MAX_CLIENTS; i++) {
        clients[i] = open_shared_file(port, path, "start\n");
    }
    struct test_client extra = {.fd = connect_to_server("127.0.0.1", port)};
    CHECK(extra.fd >= 0);
    wait_for_fd(extra.fd, POLLOUT, current_time_ms() + TIMEOUT_MS);
    CHECK(finish_connecting(extra.fd) == 0);
    expect_server_message(&extra, MSG_FAILURE, 0, "Server is full");
    close_test_client(&extra);
    send_message(&clients[0], MSG_STATE, 1, "bad");
    expect_server_message(&clients[0], MSG_FAILURE, 0, "Invalid edit, revision or text");
    for (int i = 0; i < MAX_CLIENTS; i++) {
        close_test_client(&clients[i]);
    }
    stop_server();

    start_server_with_log(program, port, log_fd);
    struct test_client writer = open_shared_file(port, path, "start\n");
    struct test_client slow = open_shared_file(port, path, "start\n");
    int receive_size = 1024;
    CHECK(setsockopt(slow.fd, SOL_SOCKET, SO_RCVBUF, &receive_size, sizeof(receive_size)) == 0);
    char *text = malloc(MAX_TEXT_SIZE + 1);
    CHECK(text != NULL);
    memset(text, 'x', MAX_TEXT_SIZE);
    text[MAX_TEXT_SIZE] = '\0';
    for (uint32_t revision = 1; revision <= 64; revision++) {
        if (revision % 2 == 0) {
            text[0] = 'y';
        } else {
            text[0] = 'x';
        }
        send_message(&writer, MSG_EDIT, revision, text);
        expect_server_message(&writer, MSG_SAVED, revision + 1, text);
    }
    free(text);
    close_test_client(&writer);
    close_test_client(&slow);
    stop_server();

    CHECK(lseek(log_fd, 0, SEEK_SET) == 0);
    FILE *log = fdopen(log_fd, "r");
    CHECK(log != NULL);
    int full_count = 0;
    int bad_count = 0;
    int slow_count = 0;
    char line[ERROR_SIZE + 64];
    while (fgets(line, sizeof(line), log) != NULL) {
        int client_fd;
        char reason[ERROR_SIZE];
        CHECK(sscanf(line, "Dropped client fd %d: %255[^\n]", &client_fd, reason) == 2);
        CHECK(client_fd >= 0);
        if (strcmp(reason, "Server is full") == 0) {
            full_count++;
        } else if (strcmp(reason, "Invalid edit, revision or text") == 0) {
            bad_count++;
        } else if (strcmp(reason, "Too slow to read") == 0) {
            slow_count++;
        } else {
            CHECK(0);
        }
    }
    CHECK(!ferror(log));
    CHECK(fclose(log) == 0);
    CHECK(full_count == 1);
    CHECK(bad_count == 1);
    CHECK(slow_count == 1);
    puts("PASS dropped clients are logged once with their socket and reason");
}

static void start_sync_editor(unsigned index, const char *vim, const char *launcher,
                              const char *address)
{
    struct sync_editor *editor = &sync_editors[index];
    char home[sizeof(server_root) + sizeof("/vim-1")];
    snprintf(home, sizeof(home), "%s/vim-%c", server_root,
             index == 0 ? 'a' : 'b');
    CHECK(mkdir(home, 0700) == 0);
    char vim_link[sizeof(home) + sizeof("/vim")];
    snprintf(vim_link, sizeof(vim_link), "%s/vim", home);
    CHECK(symlink(vim, vim_link) == 0);
    snprintf(editor->probe, sizeof(editor->probe), "%s/probe", home);
    editor->pid = start_vim(launcher, home, editor->probe, address, &editor->output.fd);
    CHECK(editor->pid > 0);
    editor->output.events = POLLIN;
    wait_for_fd(editor->output.fd, POLLIN, current_time_ms() + TIMEOUT_MS);
}

static void expect_sync_probe(struct sync_editor *editor, const char *probe_keys,
                              const char *expected)
{
    CHECK(unlink(editor->probe) == 0 || errno == ENOENT);
    int64_t deadline = current_time_ms() + TIMEOUT_MS;
    do {
        CHECK(editor->output.fd >= 0);
        CHECK(type_keys(editor->output.fd, probe_keys) == 0);
        int64_t next_probe = current_time_ms() + 120;
        do {
            if (file_equals(editor->probe, expected)) {
                return;
            }
            drain_terminal(&sync_editors[0].output);
            drain_terminal(&sync_editors[1].output);
        } while (current_time_ms() < next_probe && current_time_ms() < deadline);
    } while (current_time_ms() < deadline);
    fprintf(stderr, "Vim did not report the expected buffer <%s>.\n", expected);
    exit(EXIT_FAILURE);
}

static void expect_sync_buffer(struct sync_editor *editor, const char *expected)
{
    const char probe_keys[] = ":call writefile([luaeval('VimSync.status()'), "
                              "&l:fileformat, string(&l:endofline)] + "
                              "getline(1, '$'), $VS_TEST_PROBE, 'b')\r";
    expect_sync_probe(editor, probe_keys, expected);
}

static void stop_sync_editor(struct sync_editor *editor)
{
    CHECK(type_keys(editor->output.fd, "\033:qa!\r") == 0);
    int result = wait_for_child(editor->pid, editor->output.fd, "Vim");
    editor->pid = 0;
    CHECK(close(editor->output.fd) == 0);
    CHECK(result == 0);
}

static struct test_client start_fake_server(const char *vim, const char *launcher)
{
    strcpy(server_root, "/tmp/vimsync-server-XXXXXX");
    CHECK(mkdtemp(server_root) != NULL);
    unsigned port;
    int listener = listen_for_clients("127.0.0.1", "0", &port);
    CHECK(listener >= 0);

    char path[sizeof(server_root) + sizeof("/notes.txt")];
    snprintf(path, sizeof(path), "%s/notes.txt", server_root);
    char address[sizeof(path) + sizeof("127.0.0.1:65535:")];
    snprintf(address, sizeof(address), "127.0.0.1:%u:%s", port, path);
    start_sync_editor(0, vim, launcher, address);
    wait_for_fd(listener, POLLIN, current_time_ms() + TIMEOUT_MS);
    struct test_client client = {.fd = accept(listener, NULL, NULL)};
    CHECK(client.fd >= 0 && set_nonblocking(client.fd) == 0);
    CHECK(close(listener) == 0);
    expect_server_message(&client, MSG_OPEN, 0, path);
    send_message(&client, MSG_STATE, 1, "base\n");
    expect_sync_buffer(&sync_editors[0], "Connected\nunix\n1\nbase");
    return client;
}

static void stop_fake_server(struct test_client *client)
{
    stop_sync_editor(&sync_editors[0]);
    sync_editors[0].output.fd = -1;
    close_test_client(client);
    CHECK(nftw(server_root, remove_test_entry, 8, FTW_DEPTH | FTW_PHYS) == 0);
    server_root[0] = '\0';
}

static void test_batched_typing(const char *vim, const char *launcher)
{
    struct test_client client = start_fake_server(vim, launcher);
    struct sync_editor *editor = &sync_editors[0];
    struct pollfd ready = {.fd = client.fd, .events = POLLIN};

    // Each key is more than one Vim timer tick apart, but the word is one edit.
    const char *keys[] = {"ggAh", "e", "l", "l", "o"};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        CHECK(type_keys(editor->output.fd, keys[i]) == 0);
        CHECK(poll(&ready, 1, 150) == 0);
    }
    expect_server_message(&client, MSG_EDIT, 1, "basehello\n");
    send_message(&client, MSG_SAVED, 2, "basehello\n");

    // An incoming insertion shifts the unsent text and the active cursor.
    CHECK(type_keys(editor->output.fd, "XY") == 0);
    CHECK(poll(&ready, 1, 150) == 0);
    send_message(&client, MSG_STATE, 3, "Zbasehello\n");
    struct message edit = read_server_message(&client);
    check_message(&edit, MSG_EDIT, 3, "ZbasehelloXY\n");
    CHECK(edit.start == 10);
    free(edit.text);
    send_message(&client, MSG_SAVED, 4, "ZbasehelloXY\n");

    // :write must send immediately, even if the last key just arrived.
    CHECK(type_keys(editor->output.fd, "!\033:write\r") == 0);
    CHECK(poll(&ready, 1, 250) == 1);
    expect_server_message(&client, MSG_EDIT, 4, "ZbasehelloXY!\n");
    send_message(&client, MSG_SAVED, 5, "ZbasehelloXY!\n");
    expect_sync_buffer(editor, "Connected\nunix\n1\nZbasehelloXY!");

    // If both people delete the same word, the next word starts a fresh batch.
    CHECK(type_keys(editor->output.fd, ":call setline(1, 'Zbase')\r") == 0);
    CHECK(poll(&ready, 1, 150) == 0);
    send_message_at(&client, MSG_STATE, 6, "Zbase\n", 5);
    CHECK(poll(&ready, 1, 1000) == 0);
    CHECK(type_keys(editor->output.fd, "Aagain") == 0);
    CHECK(poll(&ready, 1, 150) == 0);
    CHECK(poll(&ready, 1, 600) == 1);
    expect_server_message(&client, MSG_EDIT, 6, "Zbaseagain\n");
    send_message(&client, MSG_SAVED, 7, "Zbaseagain\n");
    stop_fake_server(&client);
    puts("PASS typing batches, peer adjustments, and immediate :write");
}

static void test_continuous_typing(const char *vim, const char *launcher)
{
    struct test_client client = start_fake_server(vim, launcher);
    struct pollfd ready = {.fd = client.fd, .events = POLLIN};
    CHECK(type_keys(sync_editors[0].output.fd, "ggA") == 0);
    int64_t start = current_time_ms();
    // Keep typing faster than the pause interval until the server sees a batch.
    while (poll(&ready, 1, 100) == 0) {
        CHECK(current_time_ms() - start < 1800);
        CHECK(type_keys(sync_editors[0].output.fd, "x") == 0);
    }
    struct message edit = read_server_message(&client);
    CHECK(edit.type == MSG_EDIT && edit.revision == 1 && edit.start == 4);
    CHECK(strncmp(edit.text, "basexxxxxx", 10) == 0);
    send_message(&client, MSG_SAVED, 2, edit.text);
    free(edit.text);
    stop_fake_server(&client);
    puts("PASS continuous typing reaches the server without a pause");
}

static void map_insert_probe(struct sync_editor *editor)
{
    // Read the cursor from Insert mode so Escape cannot move it for us.
    const char keys[] = ":inoremap @ <Cmd>call writefile([getline('.'), string(col('.'))], "
                        "$VS_TEST_PROBE, 'b')<CR>\r";
    CHECK(type_keys(editor->output.fd, keys) == 0);
}

static void test_pending_continuation(const char *vim, const char *launcher)
{
    struct test_client client = start_fake_server(vim, launcher);
    struct sync_editor *editor = &sync_editors[0];
    map_insert_probe(editor);
    CHECK(type_keys(editor->output.fd, "ggAqeq") == 0);
    expect_server_message(&client, MSG_EDIT, 1, "baseqeq\n");
    send_message(&client, MSG_SAVED, 2, "baseqeq\n");

    // The second batch is on its way when two other updates arrive first.
    CHECK(type_keys(editor->output.fd, "eqe") == 0);
    expect_server_message(&client, MSG_EDIT, 2, "baseqeqeqe\n");
    send_message_at(&client, MSG_STATE, 3, "ébaseqeq\n", 0);
    send_message_at(&client, MSG_STATE, 4, "ébaseqeq321\n", 9);
    send_message(&client, MSG_RETRY, 4, "");
    struct message edit = read_server_message(&client);
    check_message(&edit, MSG_EDIT, 4, "ébaseqeqeqe321\n");
    CHECK(edit.start == 9);
    free(edit.text);
    send_message(&client, MSG_SAVED, 5, "ébaseqeqeqe321\n");
    expect_sync_probe(editor, "@", "ébaseqeqeqe321\n13");

    // Re-entering Insert mode at the same byte starts a new typing session.
    CHECK(type_keys(editor->output.fd, "\033a") == 0);
    expect_sync_probe(editor, "@", "ébaseqeqeqe321\n13");
    send_message_at(&client, MSG_STATE, 6, "ébaseqeqeqe!321\n", 12);
    expect_sync_probe(editor, "@", "ébaseqeqeqe!321\n14");

    // Moving off the new character before the batch sends must not claim a new spot.
    CHECK(type_keys(editor->output.fd, "Z\033[C") == 0);
    expect_sync_probe(editor, "@", "ébaseqeqeqe!Z321\n16");
    expect_server_message(&client, MSG_EDIT, 6, "ébaseqeqeqe!Z321\n");
    send_message(&client, MSG_SAVED, 7, "ébaseqeqeqe!Z321\n");
    send_message_at(&client, MSG_STATE, 8, "ébaseqeqeqe!Z3?21\n", 15);
    expect_sync_probe(editor, "@", "ébaseqeqeqe!Z3?21\n17");
    stop_fake_server(&client);
    puts("PASS typing stays together after a retry and Escape releases the cursor");
}

static void test_escape_before_send(const char *vim, const char *launcher)
{
    struct test_client client = start_fake_server(vim, launcher);
    struct sync_editor *editor = &sync_editors[0];
    CHECK(type_keys(editor->output.fd, "ggAqeq") == 0);
    expect_server_message(&client, MSG_EDIT, 1, "baseqeq\n");
    send_message(&client, MSG_SAVED, 2, "baseqeq\n");

    // Escape ends our cursor preference, but the last letters still belong to qeq.
    CHECK(type_keys(editor->output.fd, "eqe\033") == 0);
    expect_sync_buffer(editor, "Connected\nunix\n1\nbaseqeqeqe");
    send_message_at(&client, MSG_STATE, 3, "baseqeq321\n", 7);
    expect_server_message(&client, MSG_EDIT, 3, "baseqeqeqe321\n");
    send_message(&client, MSG_SAVED, 4, "baseqeqeqe321\n");

    // Starting Insert again before a send must not revive the old preference.
    map_insert_probe(editor);
    CHECK(type_keys(editor->output.fd, "AZ\033a") == 0);
    expect_server_message(&client, MSG_EDIT, 4, "baseqeqeqe321Z\n");
    send_message(&client, MSG_SAVED, 5, "baseqeqeqe321Z\n");
    send_message_at(&client, MSG_STATE, 6, "baseqeqeqe321Z!\n", 14);
    expect_sync_probe(editor, "@", "baseqeqeqe321Z!\n16");
    stop_fake_server(&client);
    puts("PASS Escape keeps pending letters together and releases the next cursor");
}

static void test_typing_during_retry(const char *vim, const char *launcher)
{
    struct test_client client = start_fake_server(vim, launcher);
    struct sync_editor *editor = &sync_editors[0];
    map_insert_probe(editor);
    CHECK(type_keys(editor->output.fd, "gg02liX") == 0);
    expect_server_message(&client, MSG_EDIT, 1, "baXse\n");
    CHECK(type_keys(editor->output.fd, "Y") == 0);
    expect_sync_probe(editor, "@", "baXYse\n5");

    send_message(&client, MSG_STATE, 2, "Zbase\n");
    expect_sync_probe(editor, "@", "ZbaXYse\n6");
    CHECK(type_keys(editor->output.fd, "!") == 0);
    expect_sync_probe(editor, "@", "ZbaXY!se\n7");
    send_message(&client, MSG_RETRY, 2, "");
    struct message edit = read_server_message(&client);
    check_message(&edit, MSG_EDIT, 2, "ZbaXY!se\n");
    CHECK(edit.start == 3);
    free(edit.text);

    CHECK(type_keys(editor->output.fd, "?") == 0);
    expect_sync_probe(editor, "@", "ZbaXY!?se\n8");
    send_message(&client, MSG_SAVED, 3, "ZbaXY!se\n");
    expect_server_message(&client, MSG_EDIT, 3, "ZbaXY!?se\n");
    send_message(&client, MSG_SAVED, 4, "ZbaXY!?se\n");
    CHECK(type_keys(editor->output.fd, "\033:write\r") == 0);
    expect_sync_buffer(editor, "Connected\nunix\n1\nZbaXY!?se");
    stop_fake_server(&client);
    puts("PASS Insert mode keeps typing and cursor position across retry and save");
}

static void test_slow_write(const char *vim, const char *launcher)
{
    struct test_client client = start_fake_server(vim, launcher);
    CHECK(type_keys(sync_editors[0].output.fd, ":call setline(1, 'slow save') | write\r") == 0);
    expect_server_message(&client, MSG_EDIT, 1, "slow save\n");

    struct pollfd ready = {.fd = client.fd, .events = POLLIN};
    CHECK(poll(&ready, 1, 3000) == 0);
    send_message(&client, MSG_SAVED, 2, "slow save\n");
    expect_sync_buffer(&sync_editors[0], "Connected\nunix\n1\nslow save");
    stop_fake_server(&client);
    puts("PASS write accepts SAVED after three seconds");
}

static int has_recovery_draft(char editor, const char *expected)
{
    char home[sizeof(server_root) + sizeof("/vim-a")];
    snprintf(home, sizeof(home), "%s/vim-%c", server_root, editor);
    DIR *folder = opendir(home);
    CHECK(folder != NULL);
    int found = 0;
    const struct dirent *entry;
    while ((entry = readdir(folder)) != NULL) {
        if (strncmp(entry->d_name, "vimsync-draft-", sizeof("vimsync-draft-") - 1) == 0) {
            char path[PATH_MAX];
            int length = snprintf(path, sizeof(path), "%s/%s", home, entry->d_name);
            CHECK(length > 0 && (size_t)length < sizeof(path));
            if (file_equals(path, expected)) {
                found = 1;
                break;
            }
        }
    }
    CHECK(closedir(folder) == 0);
    return found;
}

static void test_write_timeout(const char *vim, const char *launcher)
{
    struct test_client client = start_fake_server(vim, launcher);
    int64_t start = current_time_ms();
    CHECK(type_keys(sync_editors[0].output.fd, ":call setline(1, 'timeout') | write\r") == 0);
    expect_server_message(&client, MSG_EDIT, 1, "timeout\n");

    wait_for_fd(client.fd, POLLIN, start + 12000);
    char byte;
    CHECK(recv(client.fd, &byte, 1, 0) == 0);
    CHECK(current_time_ms() - start >= 9800);
    expect_sync_buffer(&sync_editors[0], "Disconnected\nunix\n1\ntimeout");
    CHECK(has_recovery_draft('a', "timeout\n"));
    stop_fake_server(&client);
    puts("PASS write times out after ten seconds and keeps a draft");
}

static void test_empty_write(const char *vim, const char *launcher)
{
    struct test_client client = start_fake_server(vim, launcher);
    CHECK(type_keys(sync_editors[0].output.fd, "ggdG:write\r") == 0);
    expect_server_message(&client, MSG_EDIT, 1, "");
    send_message(&client, MSG_SAVED, 2, "");
    expect_sync_buffer(&sync_editors[0], "Connected\nunix\n1\n");

    struct pollfd ready = {.fd = client.fd, .events = POLLIN};
    CHECK(poll(&ready, 1, 250) == 0);
    CHECK(type_keys(sync_editors[0].output.fd, "gg0iagain\033:write\r") == 0);
    expect_server_message(&client, MSG_EDIT, 2, "again\n");
    send_message(&client, MSG_SAVED, 3, "again\n");

    send_message(&client, MSG_STATE, 4, "\n");
    expect_sync_buffer(&sync_editors[0], "Connected\nunix\n1\n");
    CHECK(poll(&ready, 1, 250) == 0);
    stop_fake_server(&client);
    puts("PASS deleting all lines saves zero bytes and typing keeps the final newline");
}

static void test_disconnect_before_send(const char *vim, const char *launcher)
{
    struct test_client client = start_fake_server(vim, launcher);
    struct sync_editor *editor = &sync_editors[0];
    CHECK(type_keys(editor->output.fd, ":call setline(1, 'unsent') | VimSyncDisconnect\r") == 0);
    expect_sync_buffer(editor, "Disconnected\nunix\n1\nunsent");
    CHECK(has_recovery_draft('a', "unsent\n"));
    stop_fake_server(&client);
    puts("PASS disconnect keeps typing from before the first timer tick");
}

static void test_disconnect_with_pending_edit(const char *vim, const char *launcher)
{
    struct test_client client = start_fake_server(vim, launcher);
    struct sync_editor *editor = &sync_editors[0];
    CHECK(type_keys(editor->output.fd, ":call setline(1, 'pending edit')\r") == 0);
    expect_server_message(&client, MSG_EDIT, 1, "pending edit\n");

    CHECK(type_keys(editor->output.fd, ":VimSyncDisconnect\r") == 0);
    wait_for_fd(client.fd, POLLIN, current_time_ms() + TIMEOUT_MS);
    char byte;
    CHECK(recv(client.fd, &byte, 1, 0) == 0);
    expect_sync_buffer(editor, "Disconnected\nunix\n1\npending edit");
    CHECK(has_recovery_draft('a', "pending edit\n"));
    stop_fake_server(&client);
    puts("PASS disconnect keeps an edit that has not been acknowledged");
}

static void resume_server_after_writes(int observer_fd)
{
    // Flush both batches while the editors still share the same revision.
    CHECK(type_keys(sync_editors[0].output.fd, ":write\r") == 0);
    CHECK(type_keys(sync_editors[1].output.fd, ":write\r") == 0);
    struct pollfd ready = {.fd = observer_fd, .events = POLLIN};
    CHECK(poll(&ready, 1, 250) == 0);
    CHECK(kill(server_pid, SIGCONT) == 0);
}

static void test_simultaneous_edits(struct test_client *observer, const char *path,
                                    uint32_t revision)
{
    const char first[] = "writer a\n";
    const char second[] = "writer b\n";
    send_message(observer, MSG_EDIT, revision, "ready\n");
    revision++;
    expect_server_message(observer, MSG_SAVED, revision, "ready\n");
    expect_sync_buffer(&sync_editors[0], "Connected\nunix\n1\nready");
    expect_sync_buffer(&sync_editors[1], "Connected\nunix\n1\nready");
    CHECK(kill(server_pid, SIGSTOP) == 0);
    int status;
    CHECK(waitpid(server_pid, &status, WUNTRACED) == server_pid && WIFSTOPPED(status));

    CHECK(type_keys(sync_editors[0].output.fd,
                    ":call setline(1, 'writer a')\r") == 0);
    CHECK(type_keys(sync_editors[1].output.fd,
                    ":call setline(1, 'writer b')\r") == 0);
    expect_sync_buffer(&sync_editors[0], "Connected\nunix\n1\nwriter a");
    expect_sync_buffer(&sync_editors[1], "Connected\nunix\n1\nwriter b");
    resume_server_after_writes(observer->fd);

    struct message earlier = read_server_message(observer);
    struct message later = read_server_message(observer);
    bool a_first = strcmp(earlier.text, first) == 0;
    check_message(&earlier, MSG_STATE, revision + 1, a_first ? first : second);
    const char *both = a_first ? "writer awriter b\n" : "writer bwriter a\n";
    check_message(&later, MSG_STATE, revision + 2, both);
    CHECK(file_equals(path, both));
    free(earlier.text);
    free(later.text);
    puts("PASS simultaneous replacements keep both writers' input");
}

static struct test_client start_two_vims(const char *server, const char *vim,
                                         const char *launcher, char path[PATH_MAX],
                                         const char *original)
{
    create_server_root();
    snprintf(path, PATH_MAX, "%s/sync.txt", server_root);
    write_file(path, original, strlen(original));
    char port[6];
    start_server(server, port);
    struct test_client observer = open_shared_file(port, path, original);

    char address[PATH_MAX + sizeof("127.0.0.1:65535:")];
    snprintf(address, sizeof(address), "127.0.0.1:%s:%s", port, path);
    start_sync_editor(0, vim, launcher, address);
    start_sync_editor(1, vim, launcher, address);
    return observer;
}

static void stop_two_vims(struct test_client *observer)
{
    stop_sync_editor(&sync_editors[0]);
    stop_sync_editor(&sync_editors[1]);
    close_test_client(observer);
    stop_server();
    remove_server_root();
}

static void test_same_line_typing(const char *server, const char *vim, const char *launcher)
{
    char path[PATH_MAX];
    struct test_client observer = start_two_vims(server, vim, launcher, path, "---\n");
    struct sync_editor *a = &sync_editors[0];
    struct sync_editor *b = &sync_editors[1];
    expect_sync_buffer(a, "Connected\nunix\n1\n---");
    expect_sync_buffer(b, "Connected\nunix\n1\n---");
    map_insert_probe(a);
    map_insert_probe(b);

    // Neither writer leaves Insert mode between batches.
    CHECK(type_keys(a->output.fd, "ggAqeq") == 0);
    expect_server_message(&observer, MSG_STATE, 2, "---qeq\n");
    expect_sync_buffer(b, "Connected\nunix\n1\n---qeq");
    CHECK(type_keys(b->output.fd, "ggA321") == 0);
    expect_server_message(&observer, MSG_STATE, 3, "---qeq321\n");
    expect_sync_probe(a, "@", "---qeq321\n7");
    CHECK(type_keys(a->output.fd, "eqe") == 0);
    expect_server_message(&observer, MSG_STATE, 4, "---qeqeqe321\n");
    expect_sync_probe(b, "@", "---qeqeqe321\n13");
    CHECK(type_keys(b->output.fd, "321") == 0);
    expect_server_message(&observer, MSG_STATE, 5, "---qeqeqe321321\n");
    expect_sync_probe(a, "@", "---qeqeqe321321\n10");
    expect_sync_probe(b, "@", "---qeqeqe321321\n16");
    CHECK(file_equals(path, "---qeqeqe321321\n"));
    stop_two_vims(&observer);
    puts("PASS continuous typing stays together across batches on one line");
}

static void test_shared_insertions(const char *server, const char *vim, const char *launcher)
{
    char path[PATH_MAX];
    struct test_client observer = start_two_vims(server, vim, launcher, path, "abcd\n");
    struct sync_editor *a = &sync_editors[0];
    struct sync_editor *b = &sync_editors[1];
    expect_sync_buffer(a, "Connected\nunix\n1\nabcd");
    expect_sync_buffer(b, "Connected\nunix\n1\nabcd");

    // Both editors type the same letter at the same spot before either gets a reply.
    CHECK(kill(server_pid, SIGSTOP) == 0);
    int status;
    CHECK(waitpid(server_pid, &status, WUNTRACED) == server_pid && WIFSTOPPED(status));
    CHECK(type_keys(a->output.fd, "gg02liX\033") == 0);
    CHECK(type_keys(b->output.fd, "gg02liX\033") == 0);
    expect_sync_buffer(a, "Connected\nunix\n1\nabXcd");
    expect_sync_buffer(b, "Connected\nunix\n1\nabXcd");
    resume_server_after_writes(observer.fd);
    expect_server_message(&observer, MSG_STATE, 2, "abXcd\n");
    expect_server_message(&observer, MSG_STATE, 3, "abXXcd\n");
    expect_sync_buffer(a, "Connected\nunix\n1\nabXXcd");
    expect_sync_buffer(b, "Connected\nunix\n1\nabXXcd");
    CHECK(file_equals(path, "abXXcd\n"));

    // The cursor on the second X should stay there when a multibyte letter arrives.
    CHECK(type_keys(b->output.fd, "gg03l") == 0);
    const char column[] = ":call writefile([string(col('.'))], $VS_TEST_PROBE, 'b')\r";
    expect_sync_probe(b, column, "4");
    CHECK(type_keys(a->output.fd, "gg0i\xc3\xa9\033") == 0);
    expect_server_message(&observer, MSG_STATE, 4, "\xc3\xa9" "abXXcd\n");
    expect_sync_probe(b, column, "6");
    CHECK(type_keys(b->output.fd, "i!\033") == 0);
    expect_server_message(&observer, MSG_STATE, 5, "\xc3\xa9" "abX!Xcd\n");
    CHECK(file_equals(path, "\xc3\xa9" "abX!Xcd\n"));
    stop_two_vims(&observer);
    puts("PASS identical concurrent inserts and cursor movement within a UTF-8 line");
}

static void test_two_vims(const char *server, const char *vim, const char *launcher)
{
    char path[PATH_MAX];
    const char original[] = "seed\r\nmiddle\r\nlast";
    struct test_client observer = start_two_vims(server, vim, launcher, path, original);
    struct sync_editor *first = &sync_editors[0];
    struct sync_editor *second = &sync_editors[1];
    expect_sync_buffer(first, "Connected\ndos\n0\nseed\nmiddle\nlast");
    expect_sync_buffer(second, "Connected\ndos\n0\nseed\nmiddle\nlast");

    // Record actual mode transitions so the check can catch an early exit from Insert mode.
    const char keys[] = ":autocmd InsertEnter * call writefile(['insert'], $HOME . '/mode', 'b')\r"
                       ":autocmd InsertLeave * call writefile(['normal'], $HOME . '/mode', 'b')\r"
                       "gg0iLIVE ";
    CHECK(type_keys(first->output.fd, keys) == 0);
    expect_server_message(&observer, MSG_STATE, 2, "LIVE seed\r\nmiddle\r\nlast");
    CHECK(file_equals(path, "LIVE seed\r\nmiddle\r\nlast"));
    expect_sync_buffer(second, "Connected\ndos\n0\nLIVE seed\nmiddle\nlast");
    char mode[sizeof(server_root) + sizeof("/vim-a/mode")];
    snprintf(mode, sizeof(mode), "%s/vim-a/mode", server_root);
    CHECK(file_equals(mode, "insert"));
    CHECK(type_keys(first->output.fd, "\033") == 0);

    CHECK(type_keys(second->output.fd, "ggjdG") == 0);
    expect_server_message(&observer, MSG_STATE, 3, "LIVE seed");
    CHECK(file_equals(path, "LIVE seed"));
    expect_sync_buffer(first, "Connected\ndos\n0\nLIVE seed");

    // Send other line endings through the server, then let Vim edit each one.
    const struct {
        const char *text;
        const char *probe;
        const char *edited;
    } fixtures[] = {
        {"one\ntwo\n", "Connected\nunix\n1\none\ntwo", "Xone\ntwo\n"},
        {"one\r\ntwo\r\n", "Connected\ndos\n1\none\ntwo", "Xone\r\ntwo\r\n"},
        {"short", "Connected\ndos\n0\nshort", "Xshort"},
        {"short\n\n", "Connected\nunix\n1\nshort\n", "Xshort\n\n"},
    };
    uint32_t revision = 3;
    for (size_t i = 0; i < sizeof(fixtures) / sizeof(fixtures[0]); i++) {
        send_message(&observer, MSG_EDIT, revision, fixtures[i].text);
        revision++;
        expect_server_message(&observer, MSG_SAVED, revision, fixtures[i].text);
        expect_sync_buffer(first, fixtures[i].probe);
        expect_sync_buffer(second, fixtures[i].probe);
        CHECK(type_keys(first->output.fd, "gg0iX\033") == 0);
        revision++;
        expect_server_message(&observer, MSG_STATE, revision, fixtures[i].edited);
        CHECK(file_equals(path, fixtures[i].edited));
    }

    test_simultaneous_edits(&observer, path, revision);
    stop_two_vims(&observer);
    puts("PASS two Vims shared live typing, shorter text, and exact line endings");
}

static void test_crlf_after_one_line_update(const char *server, const char *vim,
                                            const char *launcher)
{
    char path[PATH_MAX];
    struct test_client observer = start_two_vims(server, vim, launcher, path, "a\r\nb");
    struct sync_editor *first = &sync_editors[0];
    struct sync_editor *second = &sync_editors[1];
    expect_sync_buffer(first, "Connected\ndos\n0\na\nb");
    expect_sync_buffer(second, "Connected\ndos\n0\na\nb");

    CHECK(type_keys(first->output.fd, "Gdd") == 0);
    expect_server_message(&observer, MSG_STATE, 2, "a");
    CHECK(file_equals(path, "a"));

    // Wait for the deletion without assuming which line ending Vim will use.
    const char lines[] = ":call writefile(getline(1, '$'), $VS_TEST_PROBE, 'b')\r";
    expect_sync_probe(second, lines, "a");
    CHECK(type_keys(second->output.fd, "oc\033") == 0);
    expect_sync_probe(first, lines, "a\nc");
    CHECK(file_equals(path, "a\r\nc"));

    stop_two_vims(&observer);
    puts("PASS two Vims kept CRLF after a one-line update");
}

static void test_undo_after_peer_edit(const char *server, const char *vim,
                                      const char *launcher)
{
    char path[PATH_MAX];
    struct test_client observer = start_two_vims(server, vim, launcher, path, "one\ntwo\n");
    struct sync_editor *first = &sync_editors[0];
    struct sync_editor *second = &sync_editors[1];
    expect_sync_buffer(first, "Connected\nunix\n1\none\ntwo");
    expect_sync_buffer(second, "Connected\nunix\n1\none\ntwo");

    CHECK(type_keys(first->output.fd, "Gothree\033") == 0);
    expect_server_message(&observer, MSG_STATE, 2, "one\ntwo\nthree\n");
    expect_sync_buffer(second, "Connected\nunix\n1\none\ntwo\nthree");

    // Wait for :write to finish so we cannot check the file before Vim handles u.
    CHECK(type_keys(second->output.fd, "u:write\r") == 0);
    const char saved[] = ":call writefile([string(&modified)], $VS_TEST_PROBE, 'b')\r";
    expect_sync_probe(second, saved, "0");
    CHECK(file_equals(path, "one\ntwo\nthree\n"));
    expect_sync_buffer(second, "Connected\nunix\n1\none\ntwo\nthree");

    // The second editor should still be able to undo its own typing.
    CHECK(type_keys(second->output.fd, "GA!\033") == 0);
    expect_server_message(&observer, MSG_STATE, 3, "one\ntwo\nthree!\n");
    CHECK(type_keys(second->output.fd, "u") == 0);
    expect_server_message(&observer, MSG_STATE, 4, "one\ntwo\nthree\n");
    CHECK(file_equals(path, "one\ntwo\nthree\n"));

    stop_two_vims(&observer);
    puts("PASS undo kept the other editor's line and removed only local typing");
}

static void test_cursor_after_line_added_above(const char *server, const char *vim,
                                               const char *launcher)
{
    char path[PATH_MAX];
    const char original[] = "one\ntwo\nthree\n";
    struct test_client observer = start_two_vims(server, vim, launcher, path, original);
    struct sync_editor *first = &sync_editors[0];
    struct sync_editor *second = &sync_editors[1];
    expect_sync_buffer(first, "Connected\nunix\n1\none\ntwo\nthree");
    expect_sync_buffer(second, "Connected\nunix\n1\none\ntwo\nthree");

    // Wait until the second cursor is on "two" before adding a line above it.
    CHECK(type_keys(second->output.fd, "2G") == 0);
    const char current_line[] = ":call writefile([getline('.')], $VS_TEST_PROBE, 'b')\r";
    expect_sync_probe(second, current_line, "two");

    CHECK(type_keys(first->output.fd, "ggOzero\033") == 0);
    expect_server_message(&observer, MSG_STATE, 2, "zero\none\ntwo\nthree\n");
    expect_sync_buffer(second, "Connected\nunix\n1\nzero\none\ntwo\nthree");

    // Append to the current line. The cursor should have followed "two" to line 3.
    CHECK(type_keys(second->output.fd, "A!\033") == 0);
    expect_server_message(&observer, MSG_STATE, 3, "zero\none\ntwo!\nthree\n");
    CHECK(file_equals(path, "zero\none\ntwo!\nthree\n"));

    stop_two_vims(&observer);
    puts("PASS the cursor stayed on its line when a teammate added a line above");
}

int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "Usage: %s vim vimsync-server vimsync\n", argv[0]);
        return 1;
    }

    char vim[PATH_MAX];
    char launcher[PATH_MAX];
    if (realpath(argv[1], vim) == NULL || realpath(argv[3], launcher) == NULL) {
        perror("resolve Vim and launcher");
        return 1;
    }

    test_edit_positions();
    test_transform_rules();
    test_addresses();
    test_text_validation();
    test_wire_framing();
    test_loopback();
    puts("PASS wire bytes, stream framing, address parsing, UTF-8, and loopback TCP");
    test_document();

    CHECK(atexit(cleanup_sync_test) == 0);
    create_server_root();
    test_server(argv[2]);
    test_full_server(argv[2]);
    test_empty_save_restart(argv[2]);
    test_client_drop_logs(argv[2]);
    remove_server_root();

    test_same_line_typing(argv[2], vim, launcher);
    test_batched_typing(vim, launcher);
    test_continuous_typing(vim, launcher);
    test_disconnect_before_send(vim, launcher);
    test_shared_insertions(argv[2], vim, launcher);
    test_two_vims(argv[2], vim, launcher);
    test_empty_write(vim, launcher);
    test_pending_continuation(vim, launcher);
    test_escape_before_send(vim, launcher);
    test_typing_during_retry(vim, launcher);
    test_slow_write(vim, launcher);
    test_write_timeout(vim, launcher);
    test_disconnect_with_pending_edit(vim, launcher);
    test_crlf_after_one_line_update(argv[2], vim, launcher);
    test_undo_after_peer_edit(argv[2], vim, launcher);
    test_cursor_after_line_added_above(argv[2], vim, launcher);

    char home[] = "/tmp/vimsync-test-XXXXXX";
    if (mkdtemp(home) == NULL) {
        perror("mkdtemp");
        return 1;
    }

    char probe[sizeof(home) + sizeof("/probe") - 1];
    snprintf(probe, sizeof(probe), "%s/probe", home);
    char vim_link[sizeof(home) + sizeof("/vim") - 1];
    snprintf(vim_link, sizeof(vim_link), "%s/vim", home);

    int result = 1;
    // The launcher looks up vim on PATH, so point it at the build's VIM_BIN.
    if (symlink(vim, vim_link) < 0) {
        perror("link test Vim");
    } else {
        int terminal;
        pid_t child = start_vim(launcher, home, probe, NULL, &terminal);
        if (child < 0) {
            perror("forkpty");
        } else {
            result = test_vim_buffer(terminal, probe);
            if (wait_for_child(child, terminal, "Vim") != 0) {
                result = 1;
            }
            close(terminal);
        }
    }

    if (nftw(home, remove_test_entry, 8, FTW_DEPTH | FTW_PHYS) < 0) {
        perror("remove temporary Vim home");
        return 1;
    }

    if (result == 0) {
        puts("PASS launcher loaded the plugin and the Vim buffer probe passed");
    }
    return result;
}
