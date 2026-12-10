/* Start and stop the TCP server. */
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

#include "server.h"

static volatile sig_atomic_t stop_requested = 0;

static void on_stop_signal(int signal_number)
{
    (void)signal_number;
    stop_requested = 1;
}

static void print_usage(FILE *out)
{
    fprintf(out,
            "Usage: vimsync-server [-b IP] [-p PORT] DIRECTORY\n"
            "Defaults: 127.0.0.1, TCP port %s. Port 0 selects a free port.\n",
            DEFAULT_PORT);
}

int main(int argc, char **argv)
{
    const char *host = "127.0.0.1";
    const char *port = DEFAULT_PORT;

    int option;
    while ((option = getopt(argc, argv, "b:p:h")) != -1) {
        if (option == 'b') {
            host = optarg;
        } else if (option == 'p') {
            port = optarg;
        } else if (option == 'h') {
            print_usage(stdout);
            return 0;
        } else {
            print_usage(stderr);
            return 2;
        }
    }

    bool one_folder = (argc - optind == 1);
    int port_value = port_number(port);
    if (!one_folder || port_value < 0 || port_value > 65535) {
        print_usage(stderr);
        return 2;
    }

    char root_path[PATH_MAX];
    if (realpath(argv[optind], root_path) == NULL) {
        perror("Shared directory");
        return 1;
    }

    /* Allow only one server per shared folder. */
    int root_fd = open(root_path, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (root_fd < 0 || flock(root_fd, LOCK_EX | LOCK_NB) < 0) {
        perror("Lock shared directory");
        return 1;
    }

    unsigned bound_port;
    int listen_fd = listen_for_clients(host, port, &bound_port);
    if (listen_fd < 0) {
        perror("TCP listener");
        close(root_fd);
        return 1;
    }

    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_handler = on_stop_signal;
    sigemptyset(&action.sa_mask);
    sigaction(SIGTERM, &action, NULL);
    sigaction(SIGINT, &action, NULL);

    struct server server;
    server_init(&server, root_fd, root_path, listen_fd);

    /* Print the bound port for the tests. */
    printf("VimSync listening on %s port %u, serving %s\n", host, bound_port, root_path);
    fflush(stdout);

    /* Check for shutdown every 250 ms. */
    int exit_code = 0;
    while (!stop_requested) {
        if (server_poll_once(&server, 250) < 0) {
            perror("Server");
            exit_code = 1;
            break;
        }
    }

    server_shutdown(&server);
    close(listen_fd);
    close(root_fd);
    return exit_code;
}
