#ifndef VIMSYNC_NETWORK_H
#define VIMSYNC_NETWORK_H

#include <stddef.h>
#include <stdint.h>

#include "protocol.h"

struct address {
    char host[64];
    char port[6];
    char path[MAX_PATH_LENGTH + 1];
};

int parse_address(const char *text, struct address *result);
int port_number(const char *text);

int connect_to_server(const char *host, const char *port);
int finish_connecting(int fd);
int listen_for_clients(const char *host, const char *port, unsigned *bound_port);

int set_nonblocking(int fd);
int write_all(int fd, const void *data, size_t length);
int64_t current_time_ms(void);

#endif
