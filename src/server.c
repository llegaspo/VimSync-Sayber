/* Handle client sessions and broadcast edits. */
#include "server.h"

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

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
    close(fd);
    errno = ENOSPC;
    return -1;
}

/* Close the document after its last client leaves. */
static void leave_document(struct client *client)
{
    if (client->doc != NULL) {
        client->doc->users--;
        if (client->doc->users == 0) {
            document_close(client->doc);
        }
    }
    client->doc = NULL;
}

static void disconnect_client(struct client *client)
{
    leave_document(client);
    close(client->fd);
    connection_free(&client->conn);
    memset(client, 0, sizeof(*client));
    client->fd = -1;
}

/* Send the error before closing the connection. */
static void reject_client(struct client *client, const char *reason)
{
    leave_document(client);
    if (queue_message(&client->conn, MSG_FAILURE, 0, reason) < 0) {
        disconnect_client(client);
    } else {
        client->closing = true;
    }
}

static void send_snapshot(struct client *client, enum message_type type)
{
    struct document *doc = client->doc;
    if (queue_message(&client->conn, type, doc->revision, doc->text) < 0) {
        disconnect_client(client);
    }
}

/* Reuse an open document or load it from disk. */
static struct document *find_or_open_document(struct server *server, const char *path, char *error)
{
    struct document *free_slot = NULL;
    for (int i = 0; i < MAX_CLIENTS; i++) {
        struct document *doc = &server->documents[i];
        if (doc->users > 0 && strcmp(doc->path, path) == 0) {
            return doc;
        }
        if (doc->users == 0) {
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

static void handle_message(struct server *server, struct client *client, struct message *msg)
{
    char error[ERROR_SIZE];

    /* Require an OPEN before accepting edits. */
    if (client->doc == NULL) {
        if (msg->type != MSG_OPEN || msg->revision != 0) {
            reject_client(client, "Expected OPEN");
            return;
        }
        client->doc = find_or_open_document(server, msg->text, error);
        if (client->doc == NULL) {
            reject_client(client, error);
            return;
        }
        client->doc->users++;
        send_snapshot(client, MSG_STATE);
        return;
    }

    struct document *doc = client->doc;
    bool valid = msg->type == MSG_EDIT &&
                 msg->revision != 0 &&
                 msg->revision <= doc->revision &&
                 is_valid_text(msg->text, msg->length);
    if (!valid) {
        reject_client(client, "Invalid update, base revision, or text encoding");
        return;
    }

    int result = document_apply_edit(doc, msg->text, msg->revision, error);

    /* Send the save result to clients on this document. */
    for (int i = 0; i < MAX_CLIENTS; i++) {
        struct client *other = &server->clients[i];
        if (other->doc != doc) {
            continue;
        }
        if (result < 0) {
            reject_client(other, error);
        } else if (other == client) {
            send_snapshot(other, MSG_SAVED);
        } else if (result > 0) {
            /* Broadcast only actual changes. */
            send_snapshot(other, MSG_STATE);
        }
    }
}

/* Read and handle complete client messages. */
static void read_from_client(struct server *server, struct client *client)
{
    if (receive_bytes(&client->conn, client->fd) < 0) {
        disconnect_client(client);
        return;
    }

    while (client->fd >= 0 && !client->closing) {
        struct message msg;
        int result = next_message(&client->conn, &msg);
        if (result == 0) {
            return;
        }
        if (result < 0) {
            reject_client(client, "Invalid protocol frame");
            return;
        }
        handle_message(server, client, &msg);
        free(msg.text);
    }
}

int server_poll_once(struct server *server, int timeout_ms)
{
    struct pollfd fds[1 + MAX_CLIENTS];
    fds[0].fd = server->listen_fd;
    fds[0].events = POLLIN;
    fds[0].revents = 0;

    for (int i = 0; i < MAX_CLIENTS; i++) {
        struct client *client = &server->clients[i];
        short events = 0;
        if (!client->closing) {
            events |= POLLIN;
        }
        if (client->conn.outgoing.length > 0) {
            events |= POLLOUT;
        }
        fds[i + 1].fd = client->fd;
        fds[i + 1].events = events;
        fds[i + 1].revents = 0;
    }

    int ready = poll(fds, 1 + MAX_CLIENTS, timeout_ms);
    if (ready < 0 && errno == EINTR) {
        return 0;
    }
    if (ready <= 0) {
        return ready;
    }

    for (int i = 0; i < MAX_CLIENTS; i++) {
        struct client *client = &server->clients[i];
        short revents = fds[i + 1].revents;
        if (revents == 0 || client->fd < 0) {
            continue;
        }

        if (revents & (POLLIN | POLLHUP)) {
            read_from_client(server, client);
            if (client->fd < 0) {
                continue;
            }
        }

        bool broken = (revents & (POLLERR | POLLNVAL)) != 0;
        if (!broken && (revents & POLLOUT)) {
            broken = send_bytes(&client->conn, client->fd) < 0;
        }
        bool done_closing = client->closing && client->conn.outgoing.length == 0;
        if (broken || done_closing) {
            disconnect_client(client);
        }
    }

    if (fds[0].revents & POLLIN) {
        int fd = accept(server->listen_fd, NULL, NULL);
        if (fd >= 0) {
            server_add_client(server, fd);
        } else if (errno != EAGAIN && errno != EINTR && errno != ECONNABORTED) {
            return -1;
        }
    }
    return 0;
}

void server_shutdown(struct server *server)
{
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (server->clients[i].fd >= 0) {
            disconnect_client(&server->clients[i]);
        }
    }
}
