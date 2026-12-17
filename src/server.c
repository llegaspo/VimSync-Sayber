// Shares files and saves client edits.
#include "server.h"
#include "network.h"

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static void log_drop(int fd, const char *reason)
{
    fprintf(stderr, "Dropped client fd %d: %s\n", fd, reason);
}

void server_init(struct server *server, int root_fd, const char *root_path, int listen_fd)
{
    memset(server, 0, sizeof(*server));
    server->root_path = root_path;
    server->root_fd = root_fd;
    server->listen_fd = listen_fd;
    for (int i = 0; i < MAX_CLIENTS; i++) {
        server->clients[i].fd = -1;
    }
}

int server_add_client(struct server *server, int fd)
{
    if (set_nonblocking(fd) < 0) {
        close(fd);
        return -1;
    }
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (server->clients[i].fd == -1) {
            server->clients[i].fd = fd;
            return 0;
        }
    }
    log_drop(fd, "Server is full");
    struct connection conn = {0};
    if (queue_message(&conn, MSG_FAILURE, 0, "Server is full") == 0) {
        send_bytes(&conn, fd);
    }
    connection_free(&conn);
    close(fd);
    errno = ENOSPC;
    return -1;
}

static void leave_document(struct client *client)
{
    if (client->doc != NULL) {
        client->doc->users--;
        if (client->doc->users == 0) {
            document_close(client->doc);
        }
        client->doc = NULL;
    }
}

static void close_client(struct client *client)
{
    leave_document(client);
    close(client->fd);
    connection_free(&client->conn);
    memset(client, 0, sizeof(*client));
    client->fd = -1;
}

static void reject_client(struct client *client, const char *reason)
{
    log_drop(client->fd, reason);
    leave_document(client);
    if (queue_message(&client->conn, MSG_FAILURE, 0, reason) < 0) {
        close_client(client);
        return;
    }
    client->closing = true;
}

static void send_snapshot(struct client *client, enum message_type type, uint32_t start)
{
    struct document *doc = client->doc;
    const char *text = type == MSG_RETRY ? "" : doc->text;
    if (queue_message_at(&client->conn, type, doc->revision, text, start) < 0) {
        if (errno == ENOBUFS) {
            log_drop(client->fd, "Too slow to read");
        } else {
            log_drop(client->fd, "Cannot queue reply");
        }
        close_client(client);
    }
}

static struct document *find_document(struct server *server, const char *path, char *error)
{
    struct document *free_slot = NULL;
    for (int i = 0; i < MAX_CLIENTS; i++) {
        struct document *doc = &server->documents[i];
        if (doc->users > 0 && strcmp(doc->path, path) == 0) {
            return doc;
        }
        if (doc->users == 0 && free_slot == NULL) {
            free_slot = doc;
        }
    }
    if (free_slot == NULL) {
        strcpy(error, "Server is full");
        return NULL;
    }
    if (document_open(free_slot, server->root_fd, server->root_path, path, error) < 0) {
        return NULL;
    }
    return free_slot;
}

static void handle_open(struct server *server, struct client *client, struct message *message)
{
    if (message->type != MSG_OPEN || message->revision != 0) {
        reject_client(client, "Expected OPEN at revision 0");
        return;
    }
    if (message->length == 0 || memchr(message->text, '\0', message->length) != NULL) {
        reject_client(client, "Invalid file path");
        return;
    }
    char error[ERROR_SIZE];
    struct document *doc = find_document(server, message->text, error);
    if (doc == NULL) {
        reject_client(client, error);
        return;
    }
    client->doc = doc;
    doc->users++;
    send_snapshot(client, MSG_STATE, 0);
}

static void handle_message(struct server *server, struct client *client, struct message *message)
{
    if (client->doc == NULL) {
        handle_open(server, client, message);
        return;
    }
    struct document *doc = client->doc;
    if (message->type != MSG_EDIT || message->revision == 0 ||
        message->revision > doc->revision ||
        !is_valid_text(message->text, message->length)) {
        reject_client(client, "Invalid edit, revision or text");
        return;
    }
    // TCP delivers every missed STATE before this retry, in revision order.
    if (message->revision < doc->revision) {
        send_snapshot(client, MSG_RETRY, 0);
        return;
    }
    if (!valid_edit_start(doc->text, message->text, message->start)) {
        reject_client(client, "Invalid edit position");
        return;
    }
    char error[ERROR_SIZE];
    int result = document_apply_edit(doc, message->text, message->revision, error);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        struct client *other = &server->clients[i];
        if (other->doc != doc) {
            continue;
        }
        if (result < 0) {
            reject_client(other, error);
        } else if (other == client) {
            send_snapshot(other, MSG_SAVED, 0);
        } else if (result > 0) {
            send_snapshot(other, MSG_STATE, message->start);
        }
    }
}

static void read_client(struct server *server, struct client *client)
{
    if (receive_bytes(&client->conn, client->fd) < 0) {
        close_client(client);
        return;
    }
    while (client->fd >= 0 && !client->closing) {
        struct message message;
        int result = next_message(&client->conn, &message);
        if (result == 0) {
            return;
        }
        if (result < 0) {
            reject_client(client, "Invalid protocol frame");
            return;
        }
        handle_message(server, client, &message);
        free(message.text);
    }
}

int server_poll_once(struct server *server, int timeout_ms)
{
    struct pollfd fds[MAX_CLIENTS + 1];
    fds[0].fd = server->listen_fd;
    fds[0].events = POLLIN;
    fds[0].revents = 0;
    for (int i = 0; i < MAX_CLIENTS; i++) {
        struct client *client = &server->clients[i];
        fds[i + 1].fd = client->fd;
        fds[i + 1].events = 0;
        fds[i + 1].revents = 0;
        if (!client->closing) {
            fds[i + 1].events |= POLLIN;
        }
        if (client->conn.outgoing.length > 0) {
            fds[i + 1].events |= POLLOUT;
        }
    }
    int result = poll(fds, MAX_CLIENTS + 1, timeout_ms);
    if (result < 0 && errno == EINTR) {
        return 0;
    }
    if (result <= 0) {
        return result;
    }
    for (int i = 0; i < MAX_CLIENTS; i++) {
        struct client *client = &server->clients[i];
        short events = fds[i + 1].revents;
        if (client->fd < 0 || events == 0) {
            continue;
        }
        if (events & (POLLIN | POLLHUP)) {
            read_client(server, client);
            if (client->fd < 0) {
                continue;
            }
        }
        if (events & (POLLERR | POLLNVAL)) {
            close_client(client);
            continue;
        }
        if ((events & POLLOUT) && send_bytes(&client->conn, client->fd) < 0) {
            close_client(client);
            continue;
        }
        if (client->closing && client->conn.outgoing.length == 0) {
            close_client(client);
        }
    }
    if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
        errno = EIO;
        return -1;
    }
    if (fds[0].revents & POLLIN) {
        int fd = accept(server->listen_fd, NULL, NULL);
        if (fd >= 0) {
            server_add_client(server, fd);
        } else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK &&
                   errno != ECONNABORTED) {
            return -1;
        }
    }
    return 0;
}

void server_shutdown(struct server *server)
{
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (server->clients[i].fd >= 0) {
            close_client(&server->clients[i]);
        }
    }
}
