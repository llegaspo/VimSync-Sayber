// launcher.c - starts Vim with the plugin loaded.
// Usage: vimsync [IP[:port]:/absolute/server/file]

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "network.h"

static void print_usage(FILE *out)
{
    fprintf(out,
            "Usage: vimsync [IP[:port]:/absolute/server/file]\n"
            "Starts Vim. With no address, use :VimSync inside Vim.\n");
}

int main(int argc, char **argv)
{
    const char *address = NULL;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--vim") == 0) {
            // Still accepted from older versions; Vim is the only editor now.
        } else if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            print_usage(stdout);
            return 0;
        } else if (arg[0] == '-' || address != NULL) {
            print_usage(stderr); // unknown option or second address
            return 2;
        } else {
            address = arg;
        }
    }

    // Check the address before starting Vim.
    struct address parsed;
    if (address != NULL && parse_address(address, &parsed) < 0) {
        // Explain the format so typos are easy to spot.
        fprintf(stderr,
                "vimsync: \"%s\" is not a valid address.\n"
                "Write it as IP:/absolute/path or IP:PORT:/absolute/path, for example\n"
                "127.0.0.1:/home/me/notes.txt or 127.0.0.1:5050:/home/me/notes.txt.\n"
                "The port must be from 1 to 65535.\n",
                address);
        print_usage(stderr);
        return 2;
    }

    // Find the build folder from our own path (/proc/self/exe).
    char module_dir[PATH_MAX];
    ssize_t length = readlink("/proc/self/exe", module_dir, sizeof(module_dir) - 1);
    if (length < 0 || (size_t)length >= sizeof(module_dir) - 1) {
        perror("Locate VimSync build");
        return 1;
    }
    module_dir[length] = '\0';

    // ".../build/vimsync"  ->  ".../build/vim"
    char *last_slash = strrchr(module_dir, '/');
    if (last_slash == NULL ||
        (size_t)(last_slash - module_dir) + strlen("vim") + 2 >= sizeof(module_dir)) {
        return 1;
    }
    strcpy(last_slash + 1, "vim");

    // Use environment variables so we don't need to quote them in -c.
    if (setenv("VIMSYNC_MODULE_DIR", module_dir, 1) < 0 ||
        (address != NULL && setenv("VIMSYNC_ADDRESS", address, 1) < 0)) {
        perror("VimSync environment");
        return 1;
    }

    // Load the plugin for Vim's Lua version, e.g. 5.1/vimsync.so.
    char *load_plugin =
        "lua assert(package.loadlib(os.getenv('VIMSYNC_MODULE_DIR')..'/'.._VERSION:sub(5)..'/vimsync.so','luaopen_vimsync'))()";
    char *connect = "lua VimSync.connect(os.getenv('VIMSYNC_ADDRESS'))";

    char *args[6];
    int count = 0;
    args[count++] = "vim";
    args[count++] = "-c";
    args[count++] = load_plugin;
    if (address != NULL) {
        args[count++] = "-c";
        args[count++] = connect;
    }
    args[count] = NULL;

    // Become Vim. execvp() only returns on failure.
    execvp("vim", args);
    perror("vim");
    return 1;
}
