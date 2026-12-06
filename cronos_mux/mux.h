#ifndef MUX_H
#define MUX_H

#include <stdint.h>
#include <stddef.h>
#include <limits.h>

/* ---- config ---- */
#define SOCK_PATH_ENV       "MUX_SOCK"
#define MAX_SESSIONS        64
#define MAX_CONNS           128
#define RING_SIZE           (64 * 1024)
#define SESSION_NAME_LEN    64
#define MAX_TASK_REQUEST    (64 * 1024)
#define TASK_PREFIX         "TASK"

/* ---- wire protocol ----
 * Every message on the socket is a frame:
 *   [1 byte type][4 byte big-endian length][payload]
 *
 * MSG_REQUEST  : client -> daemon, text command ("CREATE name", "LIST",
 *                "ATTACH id", "DETACH", "KILL id")
 *                Task requests begin with "TASK" and a NUL, followed by
 *                NUL-terminated fields. RUN preserves individual argv entries.
 *                A log snapshot has a response frame and a binary data frame.
 *                The client sends "SEEN" after writing the data to stdout.
 *                PANE takes one shortcut character on an attached connection.
 * MSG_VIEW     : positioned terminal output in split mode
 * MSG_NOTICE   : nonfatal message for the attached client
 * MSG_RESPONSE : daemon -> client, text reply ("OK ...", "ERR ...", "ENDED")
 * MSG_DATA     : raw PTY bytes, either direction, once a connection is
 *                attached to a session
 * MSG_WINSIZE  : client -> daemon, "rows cols" text, forwarded to the PTY
 */
#define FRAME_HDR_LEN        5
#define MAX_FRAME_PAYLOAD    (1 << 20)

typedef enum {
    MSG_REQUEST  = 'Q',
    MSG_RESPONSE = 'R',
    MSG_DATA     = 'D',
    MSG_WINSIZE  = 'W',
    MSG_VIEW     = 'V', /* positioned output for the client's alternate screen */
    MSG_NOTICE   = 'N'  /* a recoverable pane command error */
} msg_type_t;

/* growable byte buffer, used for per-connection output queues */
typedef struct {
    char   *data;
    size_t  len;
    size_t  cap;
} buf_t;

void buf_init(buf_t *b);
void buf_free(buf_t *b);
void buf_append(buf_t *b, const void *data, size_t n);
void buf_consume(buf_t *b, size_t n);

/* incremental frame parser, safe to feed from a non-blocking fd */
typedef struct {
    unsigned char hdr[FRAME_HDR_LEN];
    int      hdr_have;
    int      header_done;
    char     type;
    uint32_t len;
    char    *payload;
    uint32_t have;
} frame_parser_t;

void frame_parser_init(frame_parser_t *fp);
void frame_parser_reset(frame_parser_t *fp);

/* returns 1 = full frame ready in fp->{type,len,payload} (extra NUL after payload)
 *         0 = need more data (non-blocking fd only)
 *        -1 = peer closed connection
 *        -2 = protocol / read error */
int frame_parser_feed(frame_parser_t *fp, int fd);

/* append a complete frame (header+payload) to an output buffer */
void frame_enqueue(buf_t *out, char type, const void *payload, uint32_t len);

typedef struct {
    char data[RING_SIZE];
    uint64_t end;
} history_t;

uint64_t history_first(const history_t *history);
void history_append(history_t *history, const char *data, size_t n);
void history_enqueue(const history_t *history, uint64_t from, buf_t *out);

/* one-shot helpers for simple request/response exchanges */
int frame_send_blocking(int fd, char type, const void *payload, uint32_t len);
int frame_recv_blocking(int fd, char *type, char **payload, uint32_t *len);

/* misc utilities shared by daemon and client */
int  write_full(int fd, const void *buf, size_t n);
int  set_nonblocking(int fd);
int  get_sock_path(char *out, size_t outlen);
int  parse_session_id(const char *text);

#endif /* MUX_H */
