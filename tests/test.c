#define _XOPEN_SOURCE 700

#include <errno.h>
#include <ftw.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include "network.h"
#include "protocol.h"

#define TIMEOUT_MS 3000

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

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

static void expect_wire_message(struct connection *conn, enum message_type type,
                                uint32_t revision, const char *text)
{
    struct message message;
    CHECK(next_message(conn, &message) == 1);
    CHECK(message.type == type);
    CHECK(message.revision == revision);
    CHECK(message.length == strlen(text));
    CHECK(strcmp(message.text, text) == 0);
    free(message.text);
}

static void test_wire_framing(void)
{
    const unsigned char edit[] = {
        0x56, 0x53, 0x01, 0x02, 0, 0, 0, 3, 1, 2, 3, 4, 'a', 'b', 'c',
    };
    const unsigned char saved[] = {
        0x56, 0x53, 0x01, 0x04, 0, 0, 0, 2, 0, 0, 0, 9, 'o', 'k',
    };
    struct connection conn = {0};
    CHECK(queue_message(&conn, MSG_EDIT, 0x01020304, "abc") == 0);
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
    expect_wire_message(&conn, MSG_EDIT, 0x01020304, "abc");
    CHECK(conn.incoming.length == 0);

    // One TCP read can contain two frames.
    CHECK(queue_append(&conn.incoming, edit, sizeof(edit)) == 0);
    CHECK(queue_append(&conn.incoming, saved, sizeof(saved)) == 0);
    expect_wire_message(&conn, MSG_EDIT, 0x01020304, "abc");
    expect_wire_message(&conn, MSG_SAVED, 9, "ok");
    CHECK(conn.incoming.length == 0);

    // Reject a claimed 256 KiB + 1 payload as soon as its header arrives.
    const unsigned char oversized[] = {
        0x56, 0x53, 0x01, 0x02, 0, 4, 0, 1, 0, 0, 0, 0,
    };
    CHECK(queue_append(&conn.incoming, oversized, sizeof(oversized)) == 0);
    CHECK(next_message(&conn, &incomplete) < 0);
    connection_free(&conn);
}

static void wait_for_socket(int fd, short events, int64_t deadline)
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
    wait_for_socket(client, POLLOUT, deadline);
    CHECK(finish_connecting(client) == 0);

    wait_for_socket(listener, POLLIN, deadline);
    int peer = accept(listener, NULL, NULL);
    CHECK(peer >= 0);
    CHECK(set_nonblocking(peer) == 0);

    struct connection sender = {0};
    struct connection receiver = {0};
    const char text[] = "loopback\n";
    CHECK(queue_message(&sender, MSG_EDIT, 7, text) == 0);
    while (sender.outgoing.length > 0) {
        wait_for_socket(client, POLLOUT, deadline);
        CHECK(send_bytes(&sender, client) == 0);
    }
    while (receiver.incoming.length < HEADER_SIZE + sizeof(text) - 1) {
        wait_for_socket(peer, POLLIN, deadline);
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

static pid_t start_vim(const char *vim, const char *home, const char *probe,
                       int *terminal)
{
    struct winsize size = {.ws_row = 24, .ws_col = 80};
    pid_t child = forkpty(terminal, NULL, NULL, &size);
    if (child == 0) {
        // Keep Vim's personal settings and cache inside the test directory.
        if (setenv("TERM", "xterm", 1) < 0 ||
            setenv("VIMINIT", "set nomore shortmess+=I", 1) < 0 ||
            setenv("HOME", home, 1) < 0 ||
            setenv("XDG_CONFIG_HOME", home, 1) < 0 ||
            setenv("XDG_CACHE_HOME", home, 1) < 0 ||
            setenv("VS_TEST_PROBE", probe, 1) < 0) {
            _exit(126);
        }
        execlp(vim, vim, "-i", "NONE", (char *)NULL);
        _exit(127);
    }
    return child;
}

// Drain Vim's screen output so a full terminal cannot block it.
static void drain_vim_output(struct pollfd *output)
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

static int wait_for_vim(pid_t child, int terminal)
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
                fprintf(stderr, "Vim exited with status %d.\n", WEXITSTATUS(status));
            } else {
                fputs("Vim did not exit normally.\n", stderr);
            }
            return 1;
        }
        if (done < 0 && errno != EINTR) {
            perror("waitpid");
            return 1;
        }

        drain_vim_output(&output);
    }

    fprintf(stderr, "Vim did not exit within %d ms.\n", TIMEOUT_MS);
    kill(child, SIGKILL);
    while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {
    }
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
    const char expected[] = "hello from VimSync";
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
        drain_vim_output(&output);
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
                        ":call writefile(getline(1, '$'), $VS_TEST_PROBE, 'b')\r"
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

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "Usage: %s vim\n", argv[0]);
        return 1;
    }

    test_addresses();
    test_text_validation();
    test_wire_framing();
    test_loopback();
    puts("PASS wire bytes, stream framing, address parsing, UTF-8, and loopback TCP");

    char home[] = "/tmp/vimsync-test-XXXXXX";
    if (mkdtemp(home) == NULL) {
        perror("mkdtemp");
        return 1;
    }

    char probe[sizeof(home) + sizeof("/probe") - 1];
    snprintf(probe, sizeof(probe), "%s/probe", home);

    int result = 1;
    int terminal;
    pid_t child = start_vim(argv[1], home, probe, &terminal);
    if (child < 0) {
        perror("forkpty");
    } else {
        result = test_vim_buffer(terminal, probe);
        if (wait_for_vim(child, terminal) != 0) {
            result = 1;
        }
        close(terminal);
    }

    if (nftw(home, remove_test_entry, 8, FTW_DEPTH | FTW_PHYS) < 0) {
        perror("remove temporary Vim home");
        return 1;
    }

    if (result == 0) {
        puts("PASS typed into Vim and read the buffer through a probe file");
    }
    return result;
}
