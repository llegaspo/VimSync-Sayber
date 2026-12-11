#define _XOPEN_SOURCE 700

#include <errno.h>
#include <ftw.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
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

static pid_t start_vim(const char *vim, const char *home, int *terminal)
{
    struct winsize size = {.ws_row = 24, .ws_col = 80};
    pid_t child = forkpty(terminal, NULL, NULL, &size);
    if (child == 0) {
        /* Keep Vim's personal settings and cache inside the test directory. */
        if (setenv("TERM", "xterm", 1) < 0 ||
            setenv("VIMINIT", "set nomore shortmess+=I", 1) < 0 ||
            setenv("HOME", home, 1) < 0 ||
            setenv("XDG_CONFIG_HOME", home, 1) < 0 ||
            setenv("XDG_CACHE_HOME", home, 1) < 0) {
            _exit(126);
        }
        execlp(vim, vim, "-i", "NONE", "-c", "qa!", (char *)NULL);
        _exit(127);
    }
    return child;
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

        /* Drain Vim's screen output so a full terminal cannot block it. */
        if (poll(&output, 1, 20) > 0) {
            char buffer[1024];
            ssize_t count = 0;
            if (output.revents & POLLIN) {
                count = read(terminal, buffer, sizeof(buffer));
            }
            if (count == 0 || (count < 0 && errno != EINTR)) {
                output.fd = -1;
            }
        }
    }

    fprintf(stderr, "Vim did not exit within %d ms.\n", TIMEOUT_MS);
    kill(child, SIGKILL);
    while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {
    }
    return 1;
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

    int result = 1;
    int terminal;
    pid_t child = start_vim(argv[1], home, &terminal);
    if (child < 0) {
        perror("forkpty");
    } else {
        result = wait_for_vim(child, terminal);
        close(terminal);
    }

    if (nftw(home, remove_test_entry, 8, FTW_DEPTH | FTW_PHYS) < 0) {
        perror("remove temporary Vim home");
        return 1;
    }

    if (result == 0) {
        puts("PASS Vim started and exited in a pseudo-terminal");
    }
    return result;
}
