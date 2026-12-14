// Keeps track of clients and their shared files.
#ifndef VIMSYNC_SERVER_H
#define VIMSYNC_SERVER_H

#include <stdbool.h>

#include "document.h"
#include "protocol.h"

struct client {
    int fd;
    bool closing;
    struct connection conn;
    struct document *doc;
};

struct server {
    const char *root_path;
    int root_fd;
    int listen_fd;
    struct client clients[MAX_CLIENTS];
    struct document documents[MAX_CLIENTS];
};

// The caller keeps ownership of the shared folder and listening socket.
void server_init(struct server *server, int root_fd, const char *root_path, int listen_fd);
int server_add_client(struct server *server, int fd);
int server_poll_once(struct server *server, int timeout_ms);
void server_shutdown(struct server *server);

#endif
