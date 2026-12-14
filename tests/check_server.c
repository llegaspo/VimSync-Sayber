// Checks file opening and edits with two TCP clients.
#include "network.h"
#include "protocol.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TIMEOUT_MS 3000

struct test_client {
    int fd;
    struct connection conn;
};

static struct test_client clients[2] = {{.fd = -1}, {.fd = -1}};

static void close_clients(void)
{
    for (int i = 0; i < 2; i++) {
        if (clients[i].fd >= 0) {
            close(clients[i].fd);
        }
        connection_free(&clients[i].conn);
    }
}

static void fail(const char *message)
{
    fprintf(stderr, "FAIL: %s\n", message);
    exit(EXIT_FAILURE);
}

static void wait_for_socket(int fd, short events, int64_t deadline)
{
    while (1) {
        int64_t remaining = deadline - current_time_ms();
        if (remaining <= 0) {
            fail("Timed out waiting for the server");
        }
        struct pollfd ready = {.fd = fd, .events = events};
        int result = poll(&ready, 1, (int)remaining);
        if (result < 0 && errno == EINTR) {
            continue;
        }
        if (result == 0) {
            fail("Timed out waiting for the server");
        }
        if (result < 0) {
            perror("poll");
            exit(EXIT_FAILURE);
        }
        if ((ready.revents & events) == 0) {
            fail("Server connection closed");
        }
        return;
    }
}

static void connect_client(struct test_client *client, const char *port)
{
    client->fd = connect_to_server("127.0.0.1", port);
    if (client->fd < 0) {
        perror("connect_to_server");
        exit(EXIT_FAILURE);
    }
    wait_for_socket(client->fd, POLLOUT, current_time_ms() + TIMEOUT_MS);
    if (finish_connecting(client->fd) < 0) {
        perror("finish_connecting");
        exit(EXIT_FAILURE);
    }
}

static void send_message(struct test_client *client, enum message_type type,
                          uint32_t revision, const char *text)
{
    if (queue_message(&client->conn, type, revision, text) < 0) {
        fail("Could not queue the message");
    }
    int64_t deadline = current_time_ms() + TIMEOUT_MS;
    while (client->conn.outgoing.length > 0) {
        wait_for_socket(client->fd, POLLOUT, deadline);
        if (send_bytes(&client->conn, client->fd) < 0) {
            fail("Could not send the message");
        }
    }
}

static const char *message_name(enum message_type type)
{
    switch (type) {
    case MSG_OPEN:
        return "OPEN";
    case MSG_EDIT:
        return "EDIT";
    case MSG_STATE:
        return "STATE";
    case MSG_SAVED:
        return "SAVED";
    case MSG_FAILURE:
        return "FAILURE";
    default:
        return "unknown message";
    }
}

static void expect_message(struct test_client *client, enum message_type type,
                            uint32_t revision, const char *text)
{
    struct message message;
    int64_t deadline = current_time_ms() + TIMEOUT_MS;
    while (1) {
        int result = next_message(&client->conn, &message);
        if (result == 1) {
            break;
        }
        if (result < 0) {
            fail("Received an invalid message");
        }
        wait_for_socket(client->fd, POLLIN, deadline);
        if (receive_bytes(&client->conn, client->fd) < 0) {
            fail("Connection closed before the reply arrived");
        }
    }
    if (message.type != type || message.revision != revision) {
        fprintf(stderr, "FAIL: expected %s at revision %u, got %s at revision %u\n",
                message_name(type), revision, message_name(message.type), message.revision);
        free(message.text);
        exit(EXIT_FAILURE);
    }
    if (message.length != strlen(text) || memcmp(message.text, text, message.length) != 0) {
        fprintf(stderr, "FAIL: unexpected text in %s\n", message_name(type));
        free(message.text);
        exit(EXIT_FAILURE);
    }
    free(message.text);
}

static void expect_file(const char *path, const char *expected)
{
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        perror("Open saved file");
        exit(EXIT_FAILURE);
    }
    size_t length = strlen(expected);
    char *text = malloc(length + 1);
    if (text == NULL) {
        fclose(file);
        fail("Out of memory");
    }
    size_t count = fread(text, 1, length + 1, file);
    int read_error = ferror(file);
    int close_result = fclose(file);
    int matches = count == length && memcmp(text, expected, length) == 0;
    free(text);
    if (read_error || close_result != 0 || !matches) {
        fail("Saved file does not match the edit");
    }
}

int main(int argc, char **argv)
{
    int open_only = argc == 4 && strcmp(argv[3], "--open-only") == 0;
    if (argc != 3 && !open_only) {
        fprintf(stderr, "Usage: check_server PORT FILE [--open-only]\n");
        return 2;
    }
    int port = port_number(argv[1]);
    if (port <= 0 || port > 65535 || argv[2][0] != '/' || strlen(argv[2]) > MAX_PATH_LENGTH) {
        fprintf(stderr, "Use a valid port and an absolute path to the test file\n");
        return 2;
    }
    if (atexit(close_clients) != 0) {
        fail("Could not register cleanup");
    }
    for (int i = 0; i < 2; i++) {
        connect_client(&clients[i], argv[1]);
        send_message(&clients[i], MSG_OPEN, 0, argv[2]);
        expect_message(&clients[i], MSG_STATE, 1, "start\n");
    }
    puts("PASS OPEN: two clients received STATE with the starting text");
    if (open_only) {
        return 0;
    }
    send_message(&clients[0], MSG_EDIT, 1, "first edit\n");
    expect_message(&clients[0], MSG_SAVED, 2, "first edit\n");
    expect_message(&clients[1], MSG_STATE, 2, "first edit\n");
    expect_file(argv[2], "first edit\n");
    puts("PASS EDIT: writer received SAVED, peer received STATE, file updated");
    return 0;
}
