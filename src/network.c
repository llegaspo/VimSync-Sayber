// network.c - addresses, non-blocking TCP sockets and small helpers.

#include "network.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdbool.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

// Addresses

// "4545" -> 4545. Returns -1 if the text is not 1 to 5 digits.
int port_number(const char *text)
{
    size_t length = strlen(text);
    if (length == 0 || length > 5) {
        return -1;
    }
    int value = 0;
    for (size_t i = 0; i < length; i++) {
        if (text[i] < '0' || text[i] > '9') {
            return -1;
        }
        value = value * 10 + (text[i] - '0');
    }
    return value;
}

// Split "IP[:PORT]:/path" into host, port and path. Returns 0, or -1 if invalid.
int parse_address(const char *text, struct address *result)
{
    // No tabs or newlines.
    if (strpbrk(text, "\r\n\t") != NULL) {
        return -1;
    }

    const char *path_colon = strstr(text, ":/");
    if (path_colon == NULL) {
        return -1;
    }
    const char *path = path_colon + 1;
    if (strlen(path) > MAX_PATH_LENGTH) {
        return -1;
    }

    const char *host_start = text;
    const char *host_end;          // one past the last character of the host
    const char *port_start = NULL; // stays NULL if no port was given

    if (text[0] == '[') {
        // IPv6: the host is between the brackets.
        host_start = text + 1;
        host_end = strchr(host_start, ']');
        if (host_end == NULL || host_end >= path_colon) {
            return -1;
        }
        const char *after_bracket = host_end + 1;
        if (after_bracket != path_colon) {
            // Anything between ']' and ":/" must be ":PORT".
            if (*after_bracket != ':') {
                return -1;
            }
            port_start = after_bracket + 1;
        }
    } else {
        // IPv4: another ':' before the path means a port.
        host_end = memchr(text, ':', (size_t)(path_colon - text));
        if (host_end != NULL) {
            port_start = host_end + 1;
        } else {
            host_end = path_colon;
        }
    }

    // Copy the host.
    size_t host_length = (size_t)(host_end - host_start);
    if (host_length == 0 || host_length >= sizeof(result->host)) {
        return -1;
    }
    memcpy(result->host, host_start, host_length);
    result->host[host_length] = '\0';

    // Copy the port, or use the default.
    const char *port_text = DEFAULT_PORT;
    size_t port_length = strlen(DEFAULT_PORT);
    if (port_start != NULL) {
        port_text = port_start;
        port_length = (size_t)(path_colon - port_start);
    }
    if (port_length == 0 || port_length >= sizeof(result->port)) {
        return -1;
    }
    memcpy(result->port, port_text, port_length);
    result->port[port_length] = '\0';

    int port = port_number(result->port);
    if (port < 1 || port > 65535) {
        return -1;
    }

    strcpy(result->path, path);
    return 0;
}

// Sockets

int set_nonblocking(int fd)
{
    int flags = fcntl(fd, F_GETFL);
    if (flags == -1) {
        return -1;
    }
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

// Server: bind, listen, and report the port we got (port 0 picks a free one).
static int start_listening(int fd, const struct addrinfo *info, unsigned *bound_port)
{
    int one = 1;
    // Allow a quick restart without "Address already in use".
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    if (bind(fd, info->ai_addr, info->ai_addrlen) < 0) {
        return -1;
    }
    if (listen(fd, MAX_CLIENTS) < 0) {
        return -1;
    }

    struct sockaddr_storage local;
    socklen_t size = sizeof(local);
    if (getsockname(fd, (struct sockaddr *)&local, &size) < 0) {
        return -1;
    }
    if (local.ss_family == AF_INET6) {
        *bound_port = ntohs(((struct sockaddr_in6 *)&local)->sin6_port);
    } else {
        *bound_port = ntohs(((struct sockaddr_in *)&local)->sin_port);
    }
    return 0;
}

// Client: start connecting. EINPROGRESS means "still connecting".
static int start_connecting(int fd, const struct addrinfo *info)
{
    if (connect(fd, info->ai_addr, info->ai_addrlen) < 0 && errno != EINPROGRESS) {
        return -1;
    }
    return 0;
}

// Make a non-blocking TCP socket from a numeric host and port. Returns it, or -1.
static int make_tcp_socket(const char *host, const char *port, bool listening, unsigned *bound_port)
{
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;     // IPv4 or IPv6
    hints.ai_socktype = SOCK_STREAM; // TCP
    hints.ai_flags = AI_NUMERICHOST | AI_NUMERICSERV;

    struct addrinfo *info;
    if (getaddrinfo(host, port, &hints, &info) != 0) {
        errno = EINVAL;
        return -1;
    }

    int result = -1;
    int fd = socket(info->ai_family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd >= 0 && set_nonblocking(fd) == 0) {
        // Send small messages right away.
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

        if (listening) {
            result = start_listening(fd, info, bound_port);
        } else {
            result = start_connecting(fd, info);
        }
    }

    int saved_errno = errno; // keep the real error
    if (result < 0 && fd >= 0) {
        close(fd);
    }
    freeaddrinfo(info);
    errno = saved_errno;

    if (result < 0) {
        return -1;
    }
    return fd;
}

int connect_to_server(const char *host, const char *port)
{
    return make_tcp_socket(host, port, false, NULL);
}

// Call when poll() says the socket is writable. Returns 0, or -1 if it failed.
int finish_connecting(int fd)
{
    int error = 0;
    socklen_t size = sizeof(error);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) < 0) {
        return -1;
    }
    if (error != 0) {
        errno = error;
        return -1;
    }
    return 0;
}

int listen_for_clients(const char *host, const char *port, unsigned *bound_port)
{
    return make_tcp_socket(host, port, true, bound_port);
}

// Small helpers

// Write all the data, even if write() does it in parts. Blocking fds only.
int write_all(int fd, const void *data, size_t length)
{
    const unsigned char *next = data;
    while (length > 0) {
        ssize_t written = write(fd, next, length);
        if (written < 0 && errno == EINTR) {
            continue; // interrupted, try again
        }
        if (written <= 0) {
            return -1;
        }
        next += written;
        length -= (size_t)written;
    }
    return 0;
}

// Milliseconds from a clock that never goes backwards, for timeouts.
int64_t current_time_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}
