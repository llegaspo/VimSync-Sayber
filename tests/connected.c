/* Use connected sockets in editor tests. */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>

#include "network.h"

int __wrap_connect_to_server(const char *host, const char *port)
{
    (void)host;
    (void)port;

    const char *value = getenv("VIMSYNC_TEST_FD");
    if (value == NULL) {
        errno = EBADF;
        return -1;
    }
    int fd = atoi(value);
    if (set_nonblocking(fd) < 0 || fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
        return -1;
    }
    unsetenv("VIMSYNC_TEST_FD");
    return fd;
}

int __wrap_finish_connecting(int fd)
{
    (void)fd;
    return 0;
}
