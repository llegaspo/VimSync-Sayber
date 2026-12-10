#ifndef VIMSYNC_PROTOCOL_H
#define VIMSYNC_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MAX_TEXT_SIZE (256 * 1024)
#define MAX_PATH_LENGTH 4095
#define DEFAULT_PORT "4545"
#define MAX_CLIENTS 32
#define ERROR_SIZE 256
#define HEADER_SIZE 12
#define PROTOCOL_VERSION 1

enum message_type {
    MSG_OPEN = 1,    /* Request a file. */
    MSG_EDIT = 2,    /* Send the edited text. */
    MSG_STATE = 3,   /* Send the current version. */
    MSG_SAVED = 4,   /* Confirm a save. */
    MSG_FAILURE = 5  /* Report an error before closing. */
};

struct byte_queue {
    unsigned char *data;
    size_t length;
};

struct connection {
    struct byte_queue incoming;
    struct byte_queue outgoing;
};

struct message {
    enum message_type type;
    uint32_t revision;
    char *text;
    size_t length;
};

int queue_append(struct byte_queue *queue, const void *data, size_t size);

void connection_free(struct connection *conn);
int queue_message(struct connection *conn, enum message_type type, uint32_t revision, const char *text);
int send_bytes(struct connection *conn, int fd);
int receive_bytes(struct connection *conn, int fd);
int next_message(struct connection *conn, struct message *msg);

bool is_valid_text(const char *text, size_t length);

#endif
