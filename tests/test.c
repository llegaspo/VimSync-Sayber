/* Test the server and both editors. */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "server.h"

#define SOCKET_PAIRS 20
#define TIMEOUT_MS 6000

static char root[] = "/tmp/vimsync-test-XXXXXX";
static char shared[256];
static char other[256];
static char port[16];

static char server_program[PATH_MAX];
static char launcher_program[PATH_MAX];
static char plugin_path[PATH_MAX];
static char test_plugin_path[PATH_MAX];
static const char *editor_program;

static int use_tcp;
static int pairs[SOCKET_PAIRS][2];
static int next_pair;

static pid_t server_pid;
static pid_t editor_pids[2];
static int terminal_fd[2] = {-1, -1};
static char terminal_output[2][2048];

static void read_editor_output(void)
{
    for (int i = 0; i < 2; i++) {
        if (terminal_fd[i] < 0) {
            continue;
        }
        char chunk[sizeof(terminal_output[i]) - 1];
        ssize_t count;
        while ((count = read(terminal_fd[i], chunk, sizeof(chunk))) > 0) {
            size_t used = strlen(terminal_output[i]);
            size_t room = sizeof(chunk) - (size_t)count;
            if (used > room) {
                memmove(terminal_output[i], terminal_output[i] + used - room, room);
                used = room;
            }
            memcpy(terminal_output[i] + used, chunk, (size_t)count);
            terminal_output[i][used + (size_t)count] = '\0';
        }
    }
}

static void stop_children(void)
{
    for (int i = 0; i < 2; i++) {
        if (editor_pids[i] > 0) {
            kill(editor_pids[i], SIGKILL);
            waitpid(editor_pids[i], NULL, 0);
            editor_pids[i] = 0;
        }
    }
    if (server_pid > 0) {
        kill(server_pid, SIGCONT);
        kill(server_pid, SIGTERM);
        waitpid(server_pid, NULL, 0);
        server_pid = 0;
    }
}

static void fail(const char *what, int line)
{
    fprintf(stderr, "\nFAIL at test.c:%d: %s (errno %d: %s)\nFixtures: %s\n",
            line, what, errno, strerror(errno), root);
    read_editor_output();
    for (int i = 0; i < 2; i++) {
        if (terminal_fd[i] >= 0) {
            fputs(terminal_output[i], stderr);
        }
    }
    exit(1);
}

#define CHECK(expr) do { if (!(expr)) fail(#expr, __LINE__); } while (0)

static void sleep_ms(int ms)
{
    read_editor_output();
    struct timespec duration;
    duration.tv_sec = ms / 1000;
    duration.tv_nsec = (ms % 1000) * 1000000L;
    nanosleep(&duration, NULL);
}

static void write_file(const char *path, const char *text)
{
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0640);
    CHECK(fd >= 0 && write_all(fd, text, strlen(text)) == 0 && close(fd) == 0);
}

static char *read_file(const char *path)
{
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return NULL;
    }
    CHECK(fseek(file, 0, SEEK_END) == 0);
    long size = ftell(file);
    CHECK(size >= 0 && fseek(file, 0, SEEK_SET) == 0);
    char *text = calloc((size_t)size + 1, 1);
    CHECK(text != NULL && fread(text, 1, (size_t)size, file) == (size_t)size);
    fclose(file);
    return text;
}

static int file_equals(const char *path, const char *expected)
{
    char *text = read_file(path);
    int same = text != NULL && strcmp(text, expected) == 0;
    free(text);
    return same;
}

static void wait_for_file(const char *path, const char *expected)
{
    int64_t give_up_at = current_time_ms() + TIMEOUT_MS;
    while (current_time_ms() < give_up_at) {
        if (file_equals(path, expected)) {
            return;
        }
        sleep_ms(15);
    }
    char *text = read_file(path);
    fprintf(stderr, "Expected %s to contain <%s>, got <%s>\n",
            path, expected, text != NULL ? text : "(missing)");
    free(text);
    fail("file convergence", __LINE__);
}

static int wait_for_fd(int fd, short events, int timeout_ms)
{
    struct pollfd pfd = {.fd = fd, .events = events};
    return poll(&pfd, 1, timeout_ms);
}

static void start_server(void)
{
    next_pair = 0;
    int output[2];
    CHECK(pipe(output) == 0);

    if (!use_tcp) {
        for (int i = 0; i < SOCKET_PAIRS; i++) {
            CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, pairs[i]) == 0);
        }
    }

    server_pid = fork();
    CHECK(server_pid >= 0);
    if (server_pid == 0) {
        close(output[0]);
        if (use_tcp) {
            dup2(output[1], STDOUT_FILENO);
            close(output[1]);
            execl(server_program, server_program, "-p", "0", root, (char *)NULL);
            _exit(126);
        }
        /* Use connected sockets when loopback is unavailable. */
        close(output[1]);
        int dir = open(root, O_DIRECTORY | O_RDONLY);
        if (dir < 0) {
            _exit(2);
        }
        struct server server;
        server_init(&server, dir, root, -1);
        for (int i = 0; i < SOCKET_PAIRS; i++) {
            close(pairs[i][1]);
            if (server_add_client(&server, pairs[i][0]) < 0) {
                _exit(3);
            }
        }
        while (true) {
            if (server_poll_once(&server, -1) < 0) {
                _exit(4);
            }
        }
    }

    close(output[1]);
    if (use_tcp) {
        CHECK(wait_for_fd(output[0], POLLIN, TIMEOUT_MS) > 0);
        FILE *server_output = fdopen(output[0], "r");
        char line[512];
        unsigned bound_port;
        CHECK(server_output != NULL && fgets(line, sizeof(line), server_output) != NULL);
        CHECK(sscanf(line, "VimSync listening on 127.0.0.1 port %u", &bound_port) == 1);
        snprintf(port, sizeof(port), "%u", bound_port);
        fclose(server_output);
    } else {
        close(output[0]);
        strcpy(port, DEFAULT_PORT);
        for (int i = 0; i < SOCKET_PAIRS; i++) {
            close(pairs[i][0]);
            CHECK(fcntl(pairs[i][1], F_SETFD, FD_CLOEXEC) == 0);
        }
    }
}

static void stop_server(void)
{
    CHECK(kill(server_pid, SIGTERM) == 0 && waitpid(server_pid, NULL, 0) == server_pid);
    server_pid = 0;
    if (!use_tcp) {
        for (int i = next_pair; i < SOCKET_PAIRS; i++) {
            close(pairs[i][1]);
        }
    }
}

static int new_client_socket(void)
{
    int fd;
    if (use_tcp) {
        fd = connect_to_server("127.0.0.1", port);
    } else {
        CHECK(next_pair < SOCKET_PAIRS);
        fd = pairs[next_pair][1];
        next_pair++;
    }
    CHECK(fd >= 0 && set_nonblocking(fd) == 0);
    return fd;
}

struct test_client {
    int fd;
    struct connection conn;
};

static void send_now(struct test_client *client, enum message_type type, uint32_t revision, const char *text)
{
    CHECK(queue_message(&client->conn, type, revision, text) == 0);
    while (client->conn.outgoing.length > 0) {
        CHECK(wait_for_fd(client->fd, POLLOUT, TIMEOUT_MS) > 0);
        CHECK(send_bytes(&client->conn, client->fd) == 0);
    }
}

static void expect_message(struct test_client *client, enum message_type type, uint32_t revision, const char *text)
{
    struct message msg;
    int result;
    int64_t give_up_at = current_time_ms() + TIMEOUT_MS;
    while ((result = next_message(&client->conn, &msg)) == 0) {
        CHECK(current_time_ms() < give_up_at && wait_for_fd(client->fd, POLLIN, TIMEOUT_MS) > 0);
        CHECK(receive_bytes(&client->conn, client->fd) == 0);
    }
    CHECK(result == 1);

    bool wrong = msg.type != type ||
                 msg.revision != revision ||
                 (text != NULL && strcmp(text, msg.text) != 0);
    if (wrong) {
        fprintf(stderr, "Received type %d, revision %u, text %.120s\n", msg.type, msg.revision, msg.text);
        fail("unexpected frame", __LINE__);
    }
    free(msg.text);
}

static struct test_client join_document(const char *path, uint32_t revision, const char *initial_text)
{
    struct test_client client = {.fd = new_client_socket()};
    send_now(&client, MSG_OPEN, 0, path);
    expect_message(&client, MSG_STATE, revision, initial_text);
    return client;
}

static void close_client(struct test_client *client)
{
    close(client->fd);
    connection_free(&client->conn);
}

static void expect_open_rejected(const char *path)
{
    struct test_client client = {.fd = new_client_socket()};
    send_now(&client, MSG_OPEN, 0, path);
    expect_message(&client, MSG_FAILURE, 0, NULL);
    close_client(&client);
}

static void test_protocol_and_parsing(void)
{
    struct address address;
    CHECK(parse_address("[::1]:2345:/two words", &address) == 0);
    CHECK(strcmp(address.host, "::1") == 0);
    CHECK(strcmp(address.port, "2345") == 0);
    CHECK(strcmp(address.path, "/two words") == 0);
    CHECK(parse_address("127.0.0.1:/x", &address) == 0 && strcmp(address.port, DEFAULT_PORT) == 0);
    CHECK(parse_address("127.0.0.1:99999:/x", &address) < 0);
    CHECK(parse_address("host:relative", &address) < 0);

    CHECK(is_valid_text("é\r\n", 4));
    CHECK(is_valid_text("", 0));
    CHECK(!is_valid_text("\xc0\x80", 2));     /* Overlong UTF-8. */
    CHECK(!is_valid_text("\xed\xa0\x80", 3)); /* UTF-16 surrogate. */
    CHECK(!is_valid_text("x\0y", 3));         /* NUL byte. */
    CHECK(!is_valid_text("a\nb\r\n", 5));     /* Mixed line endings. */

    struct connection conn = {0};
    const unsigned char raw[] = {'V', 'S', 1, MSG_EDIT, 0, 0, 0, 3, 0, 0, 0, 7, 'a', 'b', 'c'};
    struct message msg;
    for (size_t i = 0; i < sizeof(raw); i++) {
        CHECK(queue_append(&conn.incoming, raw + i, 1) == 0);
        int complete = (i == sizeof(raw) - 1);
        CHECK(next_message(&conn, &msg) == complete);
    }
    CHECK(msg.type == MSG_EDIT && msg.revision == 7 && strcmp(msg.text, "abc") == 0);
    free(msg.text);

    CHECK(queue_append(&conn.incoming, raw, sizeof(raw)) == 0);
    CHECK(queue_append(&conn.incoming, raw, sizeof(raw)) == 0);
    CHECK(next_message(&conn, &msg) == 1);
    free(msg.text);
    CHECK(next_message(&conn, &msg) == 1);
    free(msg.text);

    unsigned char huge[] = {'V', 'S', 1, MSG_EDIT, 0xff, 0xff, 0xff, 0xff, 0, 0, 0, 0};
    CHECK(queue_append(&conn.incoming, huge, sizeof(huge)) == 0);
    CHECK(next_message(&conn, &msg) < 0);
    connection_free(&conn);

    puts("PASS protocol framing, size limits, endpoint parsing and UTF-8");
}

static void test_server(void)
{
    struct test_client a = join_document(shared, 1, "start\n");
    struct test_client b = join_document(shared, 1, "start\n");
    struct test_client isolated = join_document(other, 1, "another file\n");

    send_now(&a, MSG_EDIT, 1, "first writer\n");
    expect_message(&a, MSG_SAVED, 2, "first writer\n");
    expect_message(&b, MSG_STATE, 2, "first writer\n");
    send_now(&b, MSG_EDIT, 1, "second writer\n");
    expect_message(&a, MSG_STATE, 3, "second writer\n");
    expect_message(&b, MSG_SAVED, 3, "second writer\n");
    CHECK(file_equals(shared, "second writer\n"));
    CHECK(file_equals(other, "another file\n"));
    CHECK(wait_for_fd(isolated.fd, POLLIN, 100) == 0);

    char history[512];
    char path[1024];
    snprintf(history, sizeof(history), "%s/.vimsync-history/shared notes.txt", root);
    snprintf(path, sizeof(path), "%s/previous", history);
    CHECK(file_equals(path, "first writer\n"));
    DIR *dir = opendir(history);
    CHECK(dir != NULL);
    int conflicts = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strncmp(entry->d_name, "conflict-", 9) == 0) {
            snprintf(path, sizeof(path), "%s/%s", history, entry->d_name);
            CHECK(file_equals(path, "first writer\n"));
            conflicts++;
        }
    }
    closedir(dir);
    CHECK(conflicts == 1);

    struct test_client late = join_document(shared, 3, "second writer\n");
    send_now(&late, MSG_EDIT, 3, "second writer\n");
    expect_message(&late, MSG_SAVED, 3, "second writer\n");
    CHECK(wait_for_fd(a.fd, POLLIN, 80) == 0);

    char *big = malloc(MAX_TEXT_SIZE + 1);
    CHECK(big != NULL);
    memset(big, 'z', MAX_TEXT_SIZE);
    big[MAX_TEXT_SIZE] = '\0';
    send_now(&a, MSG_EDIT, 3, big);
    expect_message(&a, MSG_SAVED, 4, big);
    expect_message(&b, MSG_STATE, 4, big);
    expect_message(&late, MSG_STATE, 4, big);
    free(big);

    send_now(&b, MSG_EDIT, 4, "mañana\r\nlast");
    expect_message(&a, MSG_STATE, 5, "mañana\r\nlast");
    expect_message(&b, MSG_SAVED, 5, "mañana\r\nlast");
    expect_message(&late, MSG_STATE, 5, "mañana\r\nlast");

    struct stat info;
    CHECK(stat(shared, &info) == 0 && (info.st_mode & 0777) == 0640);

    send_now(&late, MSG_EDIT, 6, "future");
    expect_message(&late, MSG_FAILURE, 0, NULL);
    close_client(&late);

    write_file(shared, "external\n");
    send_now(&a, MSG_EDIT, 5, "accidental overwrite");
    expect_message(&a, MSG_FAILURE, 0, NULL);
    expect_message(&b, MSG_FAILURE, 0, NULL);
    CHECK(file_equals(shared, "external\n"));
    close_client(&a);
    close_client(&b);
    close_client(&isolated);

    struct test_client reopened = join_document(shared, 1, "external\n");
    close_client(&reopened);

    expect_open_rejected("/outside/file");
    snprintf(path, sizeof(path), "%s/../shared notes.txt", root);
    expect_open_rejected(path);
    snprintf(path, sizeof(path), "%s/link", root);
    CHECK(symlink(shared, path) == 0);
    expect_open_rejected(path);
    snprintf(path, sizeof(path), "%s/alias", root);
    CHECK(symlink(root, path) == 0);
    snprintf(path, sizeof(path), "%s/alias/shared notes.txt", root);
    expect_open_rejected(path);
    snprintf(path, sizeof(path), "%s/previous", history);
    expect_open_rejected(path);
    snprintf(path, sizeof(path), "%s/binary", root);
    int fd = open(path, O_WRONLY | O_CREAT, 0600);
    CHECK(fd >= 0 && write_all(fd, "x\0y", 3) == 0 && close(fd) == 0);
    expect_open_rejected(path);

    snprintf(path, sizeof(path), "%s/sub", root);
    CHECK(mkdir(path, 0700) == 0);
    snprintf(path, sizeof(path), "%s/sub/empty.txt", root);
    write_file(path, "");
    struct test_client empty = join_document(path, 1, "");
    char blocked[512];
    snprintf(blocked, sizeof(blocked), "%s/sub/.vimsync-history", root);
    write_file(blocked, "occupied");
    send_now(&empty, MSG_EDIT, 1, "unsaved");
    expect_message(&empty, MSG_FAILURE, 0, NULL);
    CHECK(file_equals(path, ""));
    CHECK(file_equals(blocked, "occupied"));
    close_client(&empty);

    puts("PASS concurrent writers, backups, late join, isolation, persistence and rejected files");
}

static void start_editor(int index, int transport, int launcher_only)
{
    char address[400];
    char probe_path[512];
    snprintf(address, sizeof(address), "127.0.0.1:%s:%s", port, shared);
    snprintf(probe_path, sizeof(probe_path), "%s/editor-%d", root, index);

    struct winsize size = {.ws_row = 24, .ws_col = 120};
    pid_t pid = forkpty(&terminal_fd[index], NULL, NULL, &size);
    CHECK(pid >= 0);

    if (pid == 0) {
        if (transport >= 0) {
            char number[24];
            snprintf(number, sizeof(number), "%d", transport);
            fcntl(transport, F_SETFD, 0);
            setenv("VIMSYNC_TEST_FD", number, 1);
        }
        setenv("TERM", "xterm", 1);
        setenv("NVIM_NOTTYFAST", "1", 1);
        setenv("VIMINIT", "set nomore shortmess+=I noshowmode noruler laststatus=0 viminfofile=NONE", 1);
        setenv("TMPDIR", root, 1);
        setenv("XDG_STATE_HOME", root, 1);
        setenv("XDG_CACHE_HOME", root, 1);
        setenv("XDG_DATA_HOME", root, 1);
        setenv("XDG_CONFIG_HOME", root, 1);
        setenv("VS_TEST_MODULE", use_tcp ? plugin_path : test_plugin_path, 1);
        setenv("VS_TEST_PROBE", probe_path, 1);
        setenv("VS_TEST_ADDR", address, 1);

        if (launcher_only || use_tcp) {
            const char *editor_flag = strcmp(editor_program, "vim") == 0 ? "--vim" : "--nvim";
            execl(launcher_program, launcher_program, editor_flag,
                  launcher_only ? NULL : address, (char *)NULL);
            _exit(126);
        }
        execlp(editor_program, editor_program, "-u", "NONE", "-i", "NONE", "-n",
               "--cmd", "set shortmess+=I noshowmode noruler laststatus=0 nomore background=dark",
               "-c", "lua assert(package.loadlib(os.getenv('VS_TEST_MODULE'),'luaopen_vimsync'))()",
               "-c", "execute 'VimSync ' . $VS_TEST_ADDR", (char *)NULL);
        _exit(126);
    }

    editor_pids[index] = pid;
    terminal_output[index][0] = '\0';
    if (transport >= 0) {
        close(transport);
    }
    CHECK(set_nonblocking(terminal_fd[index]) == 0);
    CHECK(fcntl(terminal_fd[index], F_SETFD, FD_CLOEXEC) == 0);
}

static void type_keys(int index, const char *keys)
{
    CHECK(write_all(terminal_fd[index], keys, strlen(keys)) == 0);
}

static void wait_for_probe(int index, const char *command, const char *expected)
{
    char path[400];
    snprintf(path, sizeof(path), "%s/editor-%d", root, index);
    unlink(path);

    int64_t give_up_at = current_time_ms() + TIMEOUT_MS;
    do {
        type_keys(index, command);
        for (int i = 0; i < 10; i++) {
            sleep_ms(15);
            if (file_equals(path, expected)) {
                return;
            }
        }
    } while (current_time_ms() < give_up_at);

    char *text = read_file(path);
    fprintf(stderr, "Editor %d: expected <%s>, got <%s>\n",
            index, expected, text != NULL ? text : "(missing)");
    free(text);
    fail("editor probe", __LINE__);
}

static void expect_buffer(int index, const char *lines)
{
    wait_for_probe(index, ":call writefile(getline(1,'$'), $VS_TEST_PROBE, 'b')\r", lines);
}

static void wait_for_editor_exit(int index)
{
    int64_t give_up_at = current_time_ms() + TIMEOUT_MS;
    int status;
    pid_t pid;
    do {
        pid = waitpid(editor_pids[index], &status, WNOHANG);
        if (pid != 0) {
            break;
        }
        sleep_ms(10);
    } while (current_time_ms() < give_up_at);

    if (pid != editor_pids[index] || !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "Editor %d waitpid=%ld, status=%d\n", index, (long)pid, pid > 0 ? status : -1);
        fail("editor exit", __LINE__);
    }
    editor_pids[index] = 0;
    close(terminal_fd[index]);
    terminal_fd[index] = -1;
}

static int editor_transport(void)
{
    if (use_tcp) {
        return -1;
    }
    return new_client_socket();
}

static void test_two_editors(void)
{
    write_file(shared, "seed\r\nlast");
    start_editor(0, editor_transport(), 0);
    start_editor(1, editor_transport(), 0);
    expect_buffer(0, "seed\nlast");
    expect_buffer(1, "seed\nlast");

    type_keys(0, "gg0iLIVE ");
    wait_for_file(shared, "LIVE seed\r\nlast");
    expect_buffer(1, "LIVE seed\nlast");
    type_keys(0, "\033");

    type_keys(1, "Gdd");
    wait_for_file(shared, "LIVE seed");
    expect_buffer(0, "LIVE seed");

    type_keys(0, ":tabprevious\riunrelated\033");
    type_keys(1, "ggA!\033");
    wait_for_file(shared, "LIVE seed!");
    expect_buffer(0, "unrelated");
    type_keys(0, ":tabnext\r");
    expect_buffer(0, "LIVE seed!");

    /* Make both edits start from the same revision. */
    struct test_client observer = join_document(shared, 4, "LIVE seed!");
    CHECK(kill(server_pid, SIGSTOP) == 0);
    int status;
    CHECK(waitpid(server_pid, &status, WUNTRACED) == server_pid && WIFSTOPPED(status));
    type_keys(0, "gg0CAlice\033");
    type_keys(1, "gg0CBen\033");
    const char *status_probe = ":call writefile([luaeval('VimSync.status()')[-6:]], $VS_TEST_PROBE, 'b')\r";
    wait_for_probe(0, status_probe, "saving");
    wait_for_probe(1, status_probe, "saving");
    CHECK(kill(server_pid, SIGCONT) == 0);

    expect_message(&observer, MSG_STATE, 5, NULL);
    expect_message(&observer, MSG_STATE, 6, NULL);
    const char *winner = file_equals(shared, "Alice") ? "Alice" : "Ben";
    CHECK(file_equals(shared, winner));
    expect_buffer(0, winner);
    expect_buffer(1, winner);
    const char *synced_probe =
        ":call writefile([matchstr(luaeval('VimSync.status()'), 'synced')], $VS_TEST_PROBE, 'b')\r";
    wait_for_probe(0, synced_probe, "synced");
    wait_for_probe(1, synced_probe, "synced");
    close_client(&observer);

    char final_text[64];
    char quit_text[80];
    snprintf(final_text, sizeof(final_text), "%s final", winner);
    snprintf(quit_text, sizeof(quit_text), "%s on exit", final_text);
    type_keys(0, "A final\033:wq\r");
    wait_for_file(shared, final_text);
    expect_buffer(1, final_text);
    type_keys(0, ":qa!\r");
    wait_for_editor_exit(0);

    type_keys(1, "A on exit\033:qa!\r");
    wait_for_editor_exit(1);
    CHECK(file_equals(shared, quit_text));

    puts("PASS two editor processes: live Insert mode, Normal mode, concurrent replacements, background buffer and immediate quit");
}

static int draft_exists(const char *text)
{
    DIR *dir = opendir(root);
    CHECK(dir != NULL);
    struct dirent *entry;
    int found = 0;
    while ((entry = readdir(dir)) != NULL) {
        if (strncmp(entry->d_name, "vimsync-draft-", 14) != 0) {
            continue;
        }
        char path[512];
        snprintf(path, sizeof(path), "%s/%s", root, entry->d_name);
        if (file_equals(path, text)) {
            found = 1;
        }
    }
    closedir(dir);
    return found;
}

static void test_delayed_acknowledgement(void)
{
    /* Run an editor against a fake server. */
    int fd;
    if (use_tcp) {
        unsigned bound_port;
        int listen_fd = listen_for_clients("127.0.0.1", "0", &bound_port);
        CHECK(listen_fd >= 0);
        snprintf(port, sizeof(port), "%u", bound_port);
        start_editor(0, -1, 0);
        CHECK(wait_for_fd(listen_fd, POLLIN, TIMEOUT_MS) > 0);
        fd = accept(listen_fd, NULL, NULL);
        close(listen_fd);
    } else {
        int sockets[2];
        CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) == 0);
        CHECK(fcntl(sockets[0], F_SETFD, FD_CLOEXEC) == 0);
        start_editor(0, sockets[1], 0);
        fd = sockets[0];
    }
    CHECK(fd >= 0 && set_nonblocking(fd) == 0);
    struct test_client server = {.fd = fd};

    expect_message(&server, MSG_OPEN, 0, shared);
    send_now(&server, MSG_STATE, 1, "base\n");
    expect_buffer(0, "base");

    /* Check that an older acknowledgement keeps newer typing. */
    type_keys(0, "A one");
    expect_message(&server, MSG_EDIT, 1, "base one\n");
    type_keys(0, " two\033");
    expect_buffer(0, "base one two");
    send_now(&server, MSG_SAVED, 2, "base one\n");
    expect_message(&server, MSG_EDIT, 2, "base one two\n");

    /* Check that a peer update leaves a recovery draft. */
    type_keys(0, "A mine\033");
    expect_buffer(0, "base one two mine");
    send_now(&server, MSG_STATE, 3, "from peer\n");
    expect_buffer(0, "from peer");
    CHECK(draft_exists("base one two mine\n"));

    send_now(&server, MSG_SAVED, 4, "base one two\n");
    expect_buffer(0, "base one two");
    CHECK(wait_for_fd(server.fd, POLLIN, 200) == 0);

    /* Check recovery after a connection drops. */
    type_keys(0, "A offline\033");
    expect_message(&server, MSG_EDIT, 4, "base one two offline\n");
    close_client(&server);
    wait_for_probe(0, ":call writefile([string(&modified) . ' ' . luaeval('VimSync.status()')[0:11]], $VS_TEST_PROBE, 'b')\r",
                   "1 Disconnected");
    expect_buffer(0, "base one two offline");
    CHECK(draft_exists("base one two offline\n"));

    char path[512];
    char command[600];
    snprintf(path, sizeof(path), "%s/offline-copy", root);
    snprintf(command, sizeof(command), ":write! %s\r", path);
    type_keys(0, command);
    wait_for_file(path, "base one two offline\n");
    type_keys(0, ":qa!\r");
    wait_for_editor_exit(0);

    puts("PASS delayed acknowledgement, displaced unsent draft, connection loss and offline recovery");
}

static int remove_entry(const char *path, const struct stat *info, int type, struct FTW *ftw)
{
    (void)info;
    (void)type;
    (void)ftw;
    return remove(path);
}

int main(int argc, char **argv)
{
    CHECK(argc == 6);
    CHECK(realpath(argv[1], server_program) != NULL);
    CHECK(realpath(argv[2], plugin_path) != NULL);
    CHECK(realpath(argv[3], test_plugin_path) != NULL);
    editor_program = argv[4];
    const char *mode = argv[5];

    strcpy(launcher_program, server_program);
    strcpy(strrchr(launcher_program, '/') + 1, "vimsync");

    unsigned bound_port;
    int listen_fd = listen_for_clients("127.0.0.1", "0", &bound_port);
    if (listen_fd >= 0) {
        use_tcp = 1;
        close(listen_fd);
    } else {
        if ((errno != EPERM && errno != EACCES) || strcmp(mode, "tcp") == 0) {
            perror("Cannot run loopback TCP tests");
            return 1;
        }
        puts("Loopback networking denied. Using connected Unix stream pairs for integration tests.");
    }

    CHECK(mkdtemp(root) != NULL);
    atexit(stop_children);
    snprintf(shared, sizeof(shared), "%s/shared notes.txt", root);
    snprintf(other, sizeof(other), "%s/other", root);
    write_file(shared, "start\n");
    write_file(other, "another file\n");
    CHECK(chmod(shared, 0640) == 0);

    test_protocol_and_parsing();

    start_editor(0, -1, 1);
    wait_for_probe(0, ":call writefile([string(exists(':VimSync')),luaeval('VimSync.status()')], $VS_TEST_PROBE, 'b')\r",
                   "2\nDisconnected");
    type_keys(0, ":qa!\r");
    wait_for_editor_exit(0);
    puts("PASS production launcher and native editor command registration");

    start_server();
    test_server();
    stop_server();

    start_server();
    struct test_client restarted = join_document(shared, 1, "external\n");
    close_client(&restarted);
    test_two_editors();
    stop_server();

    test_delayed_acknowledgement();

    CHECK(nftw(root, remove_entry, 16, FTW_DEPTH | FTW_PHYS) == 0);
    printf("All tests passed (%s, %s).\n", editor_program, use_tcp ? "IPv4 TCP" : "connected Unix streams");
    return 0;
}
