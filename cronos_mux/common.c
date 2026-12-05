#include "mux.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <pwd.h>

/* ---------------- buf_t ---------------- */

void buf_init(buf_t *b) {
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void buf_free(buf_t *b) {
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

void buf_append(buf_t *b, const void *data, size_t n) {
    if (n == 0) return;
    if (b->len + n > b->cap) {
        size_t newcap = b->cap ? b->cap * 2 : 4096;
        while (newcap < b->len + n) newcap *= 2;
        char *p = realloc(b->data, newcap);
        if (!p) { perror("realloc"); exit(1); }
        b->data = p;
        b->cap = newcap;
    }
    memcpy(b->data + b->len, data, n);
    b->len += n;
}

void buf_consume(buf_t *b, size_t n) {
    if (n >= b->len) { b->len = 0; return; }
    memmove(b->data, b->data + n, b->len - n);
    b->len -= n;
}

/* ---------------- frame_parser_t ---------------- */

void frame_parser_init(frame_parser_t *fp) {
    memset(fp, 0, sizeof(*fp));
}

void frame_parser_reset(frame_parser_t *fp) {
    free(fp->payload);
    memset(fp, 0, sizeof(*fp));
}

static ssize_t read_retry(int fd, void *buf, size_t n) {
    ssize_t r;
    do {
        r = read(fd, buf, n);
    } while (r < 0 && errno == EINTR);
    return r;
}

int frame_parser_feed(frame_parser_t *fp, int fd) {
    if (!fp->header_done) {
        int need = FRAME_HDR_LEN - fp->hdr_have;
        ssize_t n = read_retry(fd, fp->hdr + fp->hdr_have, (size_t)need);
        if (n == 0) return -1;
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
            return -2;
        }
        fp->hdr_have += (int)n;
        if (fp->hdr_have < FRAME_HDR_LEN) return 0;

        fp->type = (char)fp->hdr[0];
        fp->len = ((uint32_t)fp->hdr[1] << 24) | ((uint32_t)fp->hdr[2] << 16) |
                  ((uint32_t)fp->hdr[3] << 8)  |  (uint32_t)fp->hdr[4];
        if (fp->len > MAX_FRAME_PAYLOAD) {
            errno = EMSGSIZE;
            return -2;
        }

        fp->payload = malloc((size_t)fp->len + 1);
        if (!fp->payload) return -2;
        fp->payload[fp->len] = '\0';
        fp->have = 0;
        fp->header_done = 1;
        if (fp->len == 0) return 1;
        /* fall through to try reading payload immediately */
    }

    uint32_t remaining = fp->len - fp->have;
    ssize_t n = read_retry(fd, fp->payload + fp->have, remaining);
    if (n == 0) return -1;
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
        return -2;
    }
    fp->have += (uint32_t)n;
    if (fp->have == fp->len) return 1;
    return 0;
}

void frame_enqueue(buf_t *out, char type, const void *payload, uint32_t len) {
    unsigned char hdr[FRAME_HDR_LEN];
    hdr[0] = (unsigned char)type;
    hdr[1] = (unsigned char)((len >> 24) & 0xff);
    hdr[2] = (unsigned char)((len >> 16) & 0xff);
    hdr[3] = (unsigned char)((len >> 8) & 0xff);
    hdr[4] = (unsigned char)(len & 0xff);
    buf_append(out, hdr, FRAME_HDR_LEN);
    if (len) buf_append(out, payload, len);
}

/* ---------------- recent output ---------------- */

uint64_t history_first(const history_t *history) {
    return history->end > RING_SIZE ? history->end - RING_SIZE : 0;
}

void history_append(history_t *history, const char *data, size_t n) {
    history->end += n;
    if (n > RING_SIZE) {
        data += n - RING_SIZE;
        n = RING_SIZE;
    }
    size_t pos = (history->end - n) % RING_SIZE;
    size_t first = RING_SIZE - pos;
    if (first > n) first = n;
    memcpy(history->data + pos, data, first);
    memcpy(history->data, data + first, n - first);
}

void history_enqueue(const history_t *history, uint64_t from, buf_t *out) {
    if (from < history_first(history)) from = history_first(history);
    size_t n = (size_t)(history->end - from);
    size_t pos = from % RING_SIZE;
    size_t first = RING_SIZE - pos;
    if (first > n) first = n;
    char snapshot[RING_SIZE];
    memcpy(snapshot, history->data + pos, first);
    memcpy(snapshot + first, history->data, n - first);
    frame_enqueue(out, MSG_DATA, snapshot, (uint32_t)n);
}

/* ---------------- blocking one-shot helpers ---------------- */

int write_full(int fd, const void *buf, size_t n) {
    const char *p = buf;
    size_t left = n;
    while (left > 0) {
        ssize_t w = write(fd, p, left);
        if (w < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct pollfd ready = { .fd = fd, .events = POLLOUT };
                if (poll(&ready, 1, -1) > 0) continue;
            }
            return -1;
        }
        if (w == 0) { errno = EIO; return -1; }
        p += w;
        left -= (size_t)w;
    }
    return 0;
}

int frame_send_blocking(int fd, char type, const void *payload, uint32_t len) {
    unsigned char hdr[FRAME_HDR_LEN];
    hdr[0] = (unsigned char)type;
    hdr[1] = (unsigned char)((len >> 24) & 0xff);
    hdr[2] = (unsigned char)((len >> 16) & 0xff);
    hdr[3] = (unsigned char)((len >> 8) & 0xff);
    hdr[4] = (unsigned char)(len & 0xff);
    if (write_full(fd, hdr, FRAME_HDR_LEN) < 0) return -1;
    if (len && write_full(fd, payload, len) < 0) return -1;
    return 0;
}

int frame_recv_blocking(int fd, char *type, char **payload, uint32_t *len) {
    frame_parser_t fp;
    frame_parser_init(&fp);
    int r;
    while ((r = frame_parser_feed(&fp, fd)) == 0) { /* blocking fd: loop until frame or error */ }
    if (r != 1) { frame_parser_reset(&fp); return -1; }
    *type = fp.type;
    *len = fp.len;
    *payload = fp.payload;
    return 0;
}

/* ---------------- misc ---------------- */

int set_nonblocking(int fd) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

int get_sock_path(char *out, size_t outlen) {
    int written;
    const char *env = getenv(SOCK_PATH_ENV);
    if (env) {
        if (!*env) { errno = EINVAL; return -1; }
        written = snprintf(out, outlen, "%s", env);
    } else {
        const char *home = getenv("HOME");
        if (!home || !*home) {
            struct passwd *pw = getpwuid(getuid());
            if (!pw) { errno = ENOENT; return -1; }
            home = pw->pw_dir;
        }
        written = snprintf(out, outlen, "%s/.mux/mux.sock", home);
    }
    if (written < 0 || (size_t)written >= outlen) {
        errno = ENAMETOOLONG;
        return -1;
    }
    if (!env) {
        char *slash = strrchr(out, '/');
        *slash = '\0';
        int result = mkdir(out, 0700);
        *slash = '/';
        if (result < 0 && errno != EEXIST) return -1;
    }
    return 0;
}

int parse_session_id(const char *text) {
    if (!text || !*text || text[strspn(text, "0123456789")] != '\0') return -1;
    errno = 0;
    long id = strtol(text, NULL, 10);
    return (errno == 0 && id > 0 && id <= INT_MAX) ? (int)id : -1;
}
