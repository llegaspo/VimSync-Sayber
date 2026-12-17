// protocol.h - the message format used by the server and the plugin.
// Header (16 bytes): 'V' 'S', version, type, text length, revision, edit start.
// Numbers are big-endian, and the text follows the header.

#ifndef VIMSYNC_PROTOCOL_H
#define VIMSYNC_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MAX_TEXT_SIZE (256 * 1024) // largest file: 256 KiB
#define MAX_PATH_LENGTH 4095       // longest path in an OPEN message
#define DEFAULT_PORT "4545"
#define MAX_CLIENTS 32             // editors per server
#define ERROR_SIZE 256             // error message buffer size
#define HEADER_SIZE 16
#define PROTOCOL_VERSION 2

enum message_type {
    MSG_OPEN = 1,    // client -> server: open this file (text = path)
    MSG_EDIT = 2,    // client -> server: my whole new text
    MSG_STATE = 3,   // server -> client: the current text
    MSG_SAVED = 4,   // server -> author: your edit is saved
    MSG_FAILURE = 5, // server -> client: an error, then it closes
    MSG_RETRY = 6    // client has to resend its edit after applying earlier updates
};

// A growable byte array: add at the back, remove from the front.
struct byte_queue {
    unsigned char *data;
    size_t length; // bytes stored
};

// The queues for one socket.
struct connection {
    struct byte_queue incoming; // received, not yet a full message
    struct byte_queue outgoing; // bytes waiting to be sent
};

// One complete message.
struct message {
    enum message_type type;
    uint32_t revision;
    uint32_t start; // first byte of the edit in the previous version
    char *text;    // malloc'd, '\0'-terminated; the receiver frees it
    size_t length; // bytes in text, without the '\0'
};

// Byte queue
int queue_append(struct byte_queue *queue, const void *data, size_t size);

// Sending and receiving messages
void connection_free(struct connection *conn);
int queue_message(struct connection *conn, enum message_type type, uint32_t revision, const char *text);
int queue_message_at(struct connection *conn, enum message_type type, uint32_t revision,
                     const char *text, uint32_t start);
int send_bytes(struct connection *conn, int fd);
int receive_bytes(struct connection *conn, int fd);
int next_message(struct connection *conn, struct message *msg);

// An edit cannot split a UTF-8 character or a CRLF pair.
bool text_boundary(const char *text, size_t offset);
bool valid_edit_start(const char *before, const char *after, size_t start);

// Can this text be synced?
bool is_valid_text(const char *text, size_t length);

#endif
