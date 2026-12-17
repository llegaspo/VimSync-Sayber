// protocol.c - turn messages into bytes and bytes back into messages.

#include "protocol.h"

#include <arpa/inet.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define READ_CHUNK_SIZE 16384

// Max unsent bytes per connection, so a slow client can't use up memory.
#define MAX_OUTGOING_BYTES (4 * (MAX_TEXT_SIZE + HEADER_SIZE))

// Byte queue

// Add bytes to the end of the queue. Returns 0, or -1 if out of memory.
int queue_append(struct byte_queue *queue, const void *data, size_t size)
{
    if (size == 0) {
        return 0; // nothing to add
    }

    unsigned char *bigger = realloc(queue->data, queue->length + size);
    if (bigger == NULL) {
        return -1;
    }
    queue->data = bigger;

    memcpy(queue->data + queue->length, data, size);
    queue->length += size;
    return 0;
}

// Remove the first `count` bytes.
static void queue_remove_front(struct byte_queue *queue, size_t count)
{
    size_t remaining = queue->length - count;
    memmove(queue->data, queue->data + count, remaining);
    queue->length = remaining;
}

void connection_free(struct connection *conn)
{
    free(conn->incoming.data);
    free(conn->outgoing.data);
    memset(conn, 0, sizeof(*conn));
}

// Sending

// Write a 32-bit number in big-endian (network byte order).
static void write_u32(unsigned char *where, uint32_t value)
{
    uint32_t big_endian = htonl(value);
    memcpy(where, &big_endian, 4);
}

static uint32_t read_u32(const unsigned char *where)
{
    uint32_t big_endian;
    memcpy(&big_endian, where, 4);
    return ntohl(big_endian);
}

// Add one message to the outgoing queue. Returns 0, or -1 on error.
int queue_message(struct connection *conn, enum message_type type, uint32_t revision, const char *text)
{
    return queue_message_at(conn, type, revision, text, 0);
}

int queue_message_at(struct connection *conn, enum message_type type, uint32_t revision,
                     const char *text, uint32_t start)
{
    size_t text_length = strlen(text);

    if (text_length > MAX_TEXT_SIZE ||
        conn->outgoing.length + HEADER_SIZE + text_length > MAX_OUTGOING_BYTES) {
        errno = ENOBUFS;
        return -1;
    }

    unsigned char header[HEADER_SIZE];
    header[0] = 'V';
    header[1] = 'S';
    header[2] = PROTOCOL_VERSION;
    header[3] = (unsigned char)type;
    write_u32(header + 4, (uint32_t)text_length);
    write_u32(header + 8, revision);
    write_u32(header + 12, start);

    if (queue_append(&conn->outgoing, header, HEADER_SIZE) < 0) {
        return -1;
    }
    return queue_append(&conn->outgoing, text, text_length);
}

// Send as much as the socket takes. Returns 0, or -1 if the connection broke.
int send_bytes(struct connection *conn, int fd)
{
    if (conn->outgoing.length == 0) {
        return 0;
    }

    // MSG_NOSIGNAL: return an error instead of a SIGPIPE that kills the editor.
    ssize_t sent = send(fd, conn->outgoing.data, conn->outgoing.length, MSG_NOSIGNAL);
    if (sent > 0) {
        queue_remove_front(&conn->outgoing, (size_t)sent);
        return 0;
    }
    if (sent < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
        return 0; // the socket is full; try again later
    }
    return -1;
}

// Receiving

// Read what is available. Returns 0, or -1 if the connection closed.
int receive_bytes(struct connection *conn, int fd)
{
    unsigned char chunk[READ_CHUNK_SIZE];
    ssize_t count = read(fd, chunk, sizeof(chunk));

    if (count > 0) {
        return queue_append(&conn->incoming, chunk, (size_t)count);
    }
    if (count == 0) {
        errno = ECONNRESET; // the other side closed the connection
        return -1;
    }
    if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
        return 0; // nothing to read yet
    }
    return -1;
}

// Take one message out. Returns 1 (caller frees msg->text), 0 (wait), or -1 (bad).
int next_message(struct connection *conn, struct message *msg)
{
    struct byte_queue *in = &conn->incoming;
    if (in->length < HEADER_SIZE) {
        return 0;
    }

    const unsigned char *header = in->data;
    int type = header[3];
    uint32_t text_length = read_u32(header + 4);
    uint32_t revision = read_u32(header + 8);
    uint32_t start = read_u32(header + 12);

    // Check the header before trusting its length.
    bool bad_start = header[0] != 'V' || header[1] != 'S' || header[2] != PROTOCOL_VERSION;
    bool bad_type = type < MSG_OPEN || type > MSG_RETRY;
    bool too_long = text_length > MAX_TEXT_SIZE ||
                    (type == MSG_OPEN && text_length > MAX_PATH_LENGTH);
    if (bad_start || bad_type || too_long || start > text_length) {
        errno = EPROTO;
        return -1;
    }

    if (in->length < HEADER_SIZE + text_length) {
        return 0; // the rest of this message hasn't arrived yet
    }

    // Text is kept as a C string, so it can't contain '\0'.
    const unsigned char *body = in->data + HEADER_SIZE;
    if (memchr(body, '\0', text_length) != NULL) {
        errno = EPROTO;
        return -1;
    }

    char *text = malloc((size_t)text_length + 1);
    if (text == NULL) {
        return -1;
    }
    memcpy(text, body, text_length);
    text[text_length] = '\0';

    msg->type = (enum message_type)type;
    msg->revision = revision;
    msg->start = start;
    msg->text = text;
    msg->length = text_length;

    queue_remove_front(in, HEADER_SIZE + text_length);
    return 1;
}

// Text checking

bool text_boundary(const char *text, size_t offset)
{
    unsigned char byte = (unsigned char)text[offset];
    if ((byte & 0xc0) == 0x80) {
        return false;
    }
    return offset == 0 || text[offset - 1] != '\r' || byte != '\n';
}

// Everything before the edit must still match on both sides.
bool valid_edit_start(const char *before, const char *after, size_t start)
{
    if (start > strlen(before) || start > strlen(after)) {
        return false;
    }
    return memcmp(before, after, start) == 0 &&
           text_boundary(before, start) && text_boundary(after, start);
}

// Valid text: UTF-8, no '\0', not too big, and only "\n" or only "\r\n".
bool is_valid_text(const char *text, size_t length)
{
    const unsigned char *bytes = (const unsigned char *)text;
    int line_ending = 0; // 0 = none seen yet, 1 = "\n", 2 = "\r\n"

    if (length > MAX_TEXT_SIZE) {
        return false;
    }

    size_t i = 0;
    while (i < length) {
        unsigned char c = bytes[i];
        i++;

        if (c == '\0') {
            return false;
        }

        // '\r' must be followed by '\n'.
        if (c == '\r' && (i == length || bytes[i] != '\n')) {
            return false;
        }

        if (c == '\n') {
            int this_ending = 1;
            if (i >= 2 && bytes[i - 2] == '\r') {
                this_ending = 2;
            }
            if (line_ending != 0 && this_ending != line_ending) {
                return false; // mixed "\n" and "\r\n"
            }
            line_ending = this_ending;
        }

        if (c < 0x80) {
            continue; // plain ASCII
        }

        // The first byte tells how many bytes the character has.
        int extra_bytes;
        uint32_t smallest_allowed;
        uint32_t code_point;
        if (c >= 0xC2 && c <= 0xDF) {
            extra_bytes = 1;
            smallest_allowed = 0x80;
            code_point = c & 0x1F;
        } else if (c >= 0xE0 && c <= 0xEF) {
            extra_bytes = 2;
            smallest_allowed = 0x800;
            code_point = c & 0x0F;
        } else if (c >= 0xF0 && c <= 0xF4) {
            extra_bytes = 3;
            smallest_allowed = 0x10000;
            code_point = c & 0x07;
        } else {
            return false;
        }

        if (length - i < (size_t)extra_bytes) {
            return false; // cut off mid-character
        }

        for (int j = 0; j < extra_bytes; j++) {
            unsigned char next = bytes[i];
            i++;
            if ((next & 0xC0) != 0x80) {
                return false; // must look like 10xxxxxx
            }
            code_point = (code_point << 6) | (next & 0x3F);
        }

        bool overlong = code_point < smallest_allowed;
        bool too_big = code_point > 0x10FFFF;
        bool surrogate = code_point >= 0xD800 && code_point <= 0xDFFF;
        if (overlong || too_big || surrogate) {
            return false;
        }
    }
    return true;
}
