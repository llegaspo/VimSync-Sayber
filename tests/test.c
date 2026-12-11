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
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define TIMEOUT_MS 3000

static int64_t now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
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
    int64_t deadline = now_ms() + TIMEOUT_MS;
    while (now_ms() < deadline) {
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
    size_t left = strlen(keys);
    while (left > 0) {
        ssize_t count = write(terminal, keys, left);
        if (count < 0 && errno == EINTR) {
            continue;
        }
        if (count <= 0) {
            perror("write Vim keys");
            return 1;
        }
        keys += count;
        left -= (size_t)count;
    }
    return 0;
}

static int wait_for_probe(int terminal, const char *probe)
{
    const char expected[] = "hello from VimSync";
    struct pollfd output = {.fd = terminal, .events = POLLIN};
    int64_t deadline = now_ms() + TIMEOUT_MS;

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
        if (now_ms() >= deadline) {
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
