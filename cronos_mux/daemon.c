#include "mux.h"
#include "tasks.h"
#include "panes.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/select.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>

typedef struct {
    int      used;
    pane_set_t view;
    int      id;
    int      client_conn;                 /* index into conns[], -1 if detached */
    char     name[SESSION_NAME_LEN];
    history_t history;
} session_t;

typedef struct {
    int             used;
    int             fd;
    frame_parser_t  parser;
    buf_t           outbuf;
    int             session_idx;          /* -1 if not attached to a session */
    int             pending_close;
    log_receipt_t   receipt;
} conn_t;

static session_t sessions[MAX_SESSIONS];
static conn_t    conns[MAX_CONNS];
static int       next_id = 1;
static sigset_t  wait_mask;

#define MAX_QUEUED_BYTES (2 * MAX_FRAME_PAYLOAD)

static void send_response(int idx, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    frame_enqueue(&conns[idx].outbuf, MSG_RESPONSE, buf, (uint32_t)strlen(buf));
}

static void close_conn(int i) {
    if (conns[i].session_idx >= 0 && sessions[conns[i].session_idx].client_conn == i)
        sessions[conns[i].session_idx].client_conn = -1;
    close(conns[i].fd);
    buf_free(&conns[i].outbuf);
    frame_parser_reset(&conns[i].parser);
    conns[i].used = 0;
}

static void finish_session(int slot, int requester) {
    session_t *s = &sessions[slot];
    if (s->client_conn >= 0) {
        conn_t *client = &conns[s->client_conn];
        client->session_idx = -1;
        if (s->client_conn != requester) {
            send_response(s->client_conn, "ENDED");
            client->pending_close = 1;
        }
    }
    panes_kill(&s->view);
    s->used = 0;
}

static int find_session(int id) {
    for (int i = 0; i < MAX_SESSIONS; i++)
        if (sessions[i].used && sessions[i].id == id) return i;
    return -1;
}

static void on_child_exit(int sig) { (void)sig; }

static void reap_children(void) {
    pid_t pid;
    int status;
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        tasks_reaped(pid, status);
        for (int i = 0; i < MAX_SESSIONS; i++) {
            if (!sessions[i].used) continue;
            for (int j = 0; j < MAX_PANES; j++) {
                pane_t *p = &sessions[i].view.panes[j];
                if (p->pid == pid) p->reaped = 1;
            }
        }
    }
}

static void handle_frame(int idx) {
    conn_t *c = &conns[idx];
    frame_parser_t *fp = &c->parser;

    if (c->receipt.run) {
        if (fp->type == MSG_REQUEST && fp->len == 4 && !memcmp(fp->payload, "SEEN", 4)) {
            tasks_seen(&c->receipt);
            send_response(idx, "OK");
        } else send_response(idx, "ERR expected log acknowledgement");
        c->pending_close = 1;
        return;
    }

    if (fp->type == MSG_REQUEST) {
        if (fp->len >= sizeof(TASK_PREFIX) && !memcmp(fp->payload, TASK_PREFIX, sizeof(TASK_PREFIX))) {
            if (c->session_idx >= 0) { send_response(idx, "ERR already attached"); return; }
            tasks_request(fp->payload + sizeof(TASK_PREFIX), fp->len - sizeof(TASK_PREFIX),
                          &c->outbuf, &c->receipt, &wait_mask);
            c->pending_close = !c->receipt.run;
            return;
        }
        if (fp->len >= 1024 || memchr(fp->payload, '\0', fp->len)) {
            send_response(idx, "ERR invalid command");
            return;
        }
        char *rest;
        char *cmd = strtok_r(fp->payload, " \t\r\n", &rest);
        if (!cmd) { send_response(idx, "ERR empty command"); return; }
        rest += strspn(rest, " \t");

        if (strcmp(cmd, "CREATE") == 0) {
            if (c->session_idx >= 0) { send_response(idx, "ERR already attached"); return; }
            if (strlen(rest) >= SESSION_NAME_LEN) { send_response(idx, "ERR session name too long"); return; }
            for (const unsigned char *ch = (const unsigned char *)rest; *ch; ch++) {
                if (*ch < ' ' || *ch == 127) { send_response(idx, "ERR invalid session name"); return; }
            }
            if (next_id == INT_MAX) { send_response(idx, "ERR session IDs exhausted"); return; }
            int slot = -1;
            for (int i = 0; i < MAX_SESSIONS; i++) if (!sessions[i].used) { slot = i; break; }
            if (slot < 0) { send_response(idx, "ERR no free session slots"); return; }

            memset(&sessions[slot], 0, sizeof(sessions[slot]));
            if (panes_start(&sessions[slot].view, &wait_mask) < 0) {
                send_response(idx, "ERR cannot start session shell"); return;
            }
            sessions[slot].used = 1;
            sessions[slot].id = next_id++;
            sessions[slot].client_conn = idx;
            snprintf(sessions[slot].name, sizeof(sessions[slot].name), "%s",
                     *rest ? rest : "session");

            c->session_idx = slot;
            send_response(idx, "OK %d", sessions[slot].id);
            return;
        }

        if (strcmp(cmd, "LIST") == 0 && !*rest) {
            char out[4 + MAX_SESSIONS * (SESSION_NAME_LEN + 48)];
            size_t off = 0;
            off += (size_t)snprintf(out + off, sizeof(out) - off, "OK\n");
            for (int i = 0; i < MAX_SESSIONS; i++) {
                if (!sessions[i].used) continue;
                off += (size_t)snprintf(out + off, sizeof(out) - off,
                    "%d\t%s\t%d\trunning\t%s\n",
                    sessions[i].id, sessions[i].name, (int)sessions[i].view.panes[sessions[i].view.focus].pid,
                    sessions[i].client_conn >= 0 ? "attached" : "detached");
            }
            frame_enqueue(&c->outbuf, MSG_RESPONSE, out, (uint32_t)off);
            c->pending_close = 1;
            return;
        }

        if (strcmp(cmd, "ATTACH") == 0) {
            if (c->session_idx >= 0) { send_response(idx, "ERR already attached"); return; }
            int id = parse_session_id(rest);
            if (id < 0) { send_response(idx, "ERR invalid session id"); return; }
            int slot = find_session(id);
            if (slot < 0) { send_response(idx, "ERR no such session"); return; }
            if (sessions[slot].client_conn >= 0) { send_response(idx, "ERR session already attached"); return; }

            sessions[slot].client_conn = idx;
            c->session_idx = slot;
            send_response(idx, "OK");

            if (sessions[slot].view.composed) sessions[slot].view.redraw = 1;
            else if (sessions[slot].history.end)
                history_enqueue(&sessions[slot].history, 0, &c->outbuf);
            return;
        }

        if (strcmp(cmd, "DETACH") == 0 && !*rest) {
            if (c->session_idx >= 0) {
                sessions[c->session_idx].client_conn = -1;
                c->session_idx = -1;
            }
            send_response(idx, "OK");
            c->pending_close = 1;
            return;
        }

        if (strcmp(cmd, "KILL") == 0) {
            int slot = c->session_idx;
            if (*rest) {
                int id = parse_session_id(rest);
                if (id < 0) { send_response(idx, "ERR invalid session id"); return; }
                slot = find_session(id);
            }
            if (slot < 0) { send_response(idx, "ERR no such session"); return; }

            finish_session(slot, idx);

            send_response(idx, "OK");
            c->pending_close = 1;
            return;
        }

        if (!strcmp(cmd, "PANE") && c->session_idx >= 0 && strlen(rest) == 1) {
            session_t *s = &sessions[c->session_idx];
            const char *error = panes_command(&s->view, *rest, &wait_mask, &s->history);
            if (error && s->view.composed) {
                s->view.notice = error;
                s->view.redraw = 1;
            } else if (error) {
                frame_enqueue(&c->outbuf, MSG_NOTICE, error, (uint32_t)strlen(error));
            }
            if (!s->view.count) finish_session(c->session_idx, -1);
            return;
        }
        send_response(idx, "ERR unknown command");
        return;
    }

    if (fp->type == MSG_DATA) {
        if (c->session_idx >= 0) {
            pane_set_t *view = &sessions[c->session_idx].view;
            buf_t *input = &view->panes[view->focus].input;
            if (input->len + fp->len <= MAX_QUEUED_BYTES) {
                buf_append(input, fp->payload, fp->len);
            } else {
                send_response(idx, "ERR terminal input queue full");
                c->pending_close = 1;
            }
        }
        return;
    }

    if (fp->type == MSG_WINSIZE) {
        if (c->session_idx >= 0 && fp->len < 32 && !memchr(fp->payload, '\0', fp->len)) {
            char *rest;
            int rows = parse_session_id(strtok_r(fp->payload, " \t", &rest));
            int cols = parse_session_id(strtok_r(NULL, " \t", &rest));
            if (rows > 0 && rows <= USHRT_MAX && cols > 0 && cols <= USHRT_MAX &&
                !strtok_r(NULL, " \t", &rest)) {
                panes_resize(&sessions[c->session_idx].view, rows, cols);
            }
        }
        return;
    }
}

int main(int argc, char **argv) {
    int foreground = (argc > 1 && strcmp(argv[1], "-f") == 0);

    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    if (get_sock_path(addr.sun_path, sizeof(addr.sun_path)) < 0) {
        perror("muxd: socket path");
        return 1;
    }

    /* Hold the lock for the daemon lifetime so competing starts cannot unlink
     * each other's socket between bind() and listen(). */
    char lockpath[sizeof(addr.sun_path) + sizeof(".lock")];
    snprintf(lockpath, sizeof(lockpath), "%s.lock", addr.sun_path);
    int lock_fd = open(lockpath, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lock_fd < 0) { perror("muxd: daemon lock"); return 1; }
    if (flock(lock_fd, LOCK_EX | LOCK_NB) < 0) {
        if (errno == EWOULDBLOCK) return 0;
        perror("muxd: daemon lock");
        return 1;
    }

    struct stat existing;
    if (lstat(addr.sun_path, &existing) == 0) {
        if (!S_ISSOCK(existing.st_mode) || existing.st_uid != geteuid()) {
            fprintf(stderr, "muxd: refusing to replace %s\n", addr.sun_path);
            return 1;
        }
        /* Also recognize a live daemon started before lock files were added. */
        int probe = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
        if (probe < 0) { perror("muxd: socket probe"); return 1; }
        int result = connect(probe, (struct sockaddr *)&addr, sizeof(addr));
        int error = errno;
        close(probe);
        if (result == 0 || error == EAGAIN) return 0;
        if (error != ECONNREFUSED && error != ENOENT) {
            errno = error;
            perror("muxd: socket probe");
            return 1;
        }
        if (unlink(addr.sun_path) < 0 && errno != ENOENT) {
            perror("muxd: stale socket");
            return 1;
        }
    } else if (errno != ENOENT) {
        perror("muxd: socket path");
        return 1;
    }

    int listen_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (listen_fd < 0) { perror("socket"); return 1; }
    if (listen_fd >= FD_SETSIZE) { fprintf(stderr, "muxd: listening fd exceeds select limit\n"); return 1; }
    mode_t old_mask = umask(077);
    int bound = bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr));
    umask(old_mask);
    if (bound < 0) { perror("bind"); return 1; }
    if (listen(listen_fd, 16) < 0) { perror("listen"); return 1; }

    if (!foreground) {
        pid_t pid = fork();
        if (pid < 0) { perror("fork"); return 1; }
        if (pid > 0) return 0; /* parent returns immediately to the launching client */
        if (setsid() < 0) { perror("setsid"); return 1; }
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, 0);
            dup2(devnull, 1);
            dup2(devnull, 2);
            if (devnull > 2) close(devnull);
        }
    }

    signal(SIGPIPE, SIG_IGN);
    /* Block SIGCHLD between reaping and pselect so an exit cannot be missed. */
    struct sigaction action = { .sa_handler = on_child_exit, .sa_flags = SA_NOCLDSTOP };
    sigemptyset(&action.sa_mask);
    sigset_t child_signal;
    sigemptyset(&child_signal);
    sigaddset(&child_signal, SIGCHLD);
    if (sigaction(SIGCHLD, &action, NULL) < 0 || sigprocmask(SIG_BLOCK, &child_signal, &wait_mask) < 0) {
        perror("muxd: SIGCHLD");
        return 1;
    }
    sigdelset(&wait_mask, SIGCHLD);

    for (;;) {
        reap_children();
        fd_set rfds, wfds;
        FD_ZERO(&rfds);
        FD_ZERO(&wfds);
        int maxfd = listen_fd;
        FD_SET(listen_fd, &rfds);

        for (int i = 0; i < MAX_SESSIONS; i++) {
            session_t *s = &sessions[i];
            if (!s->used) continue;
            for (int j = 0; j < MAX_PANES; j++) {
                pane_t *p = &s->view.panes[j];
                if (!p->pid) continue;
                FD_SET(p->fd, &rfds);
                if (p->input.len) FD_SET(p->fd, &wfds);
                if (p->fd > maxfd) maxfd = p->fd;
            }
            int ci = s->client_conn;
            if (ci >= 0 && !conns[ci].pending_close) panes_render(&s->view, &conns[ci].outbuf);
        }
        for (int i = 0; i < MAX_CONNS; i++) {
            if (!conns[i].used) continue;
            if (!conns[i].pending_close && conns[i].outbuf.len < MAX_QUEUED_BYTES)
                FD_SET(conns[i].fd, &rfds);
            if (conns[i].outbuf.len > 0) FD_SET(conns[i].fd, &wfds);
            if (conns[i].fd > maxfd) maxfd = conns[i].fd;
        }

        tasks_select(&rfds, &maxfd);
        int r = pselect(maxfd + 1, &rfds, &wfds, NULL, NULL, &wait_mask);
        if (r < 0) { if (errno == EINTR) continue; perror("select"); break; }

        tasks_read(&rfds);
        if (FD_ISSET(listen_fd, &rfds)) {
            for (;;) {
                int cfd = accept4(listen_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
                if (cfd < 0) { if (errno == EINTR) continue; break; }
                int slot = -1;
                for (int i = 0; i < MAX_CONNS; i++) if (!conns[i].used) { slot = i; break; }
                if (slot < 0 || cfd >= FD_SETSIZE) { close(cfd); continue; }
                memset(&conns[slot], 0, sizeof(conns[slot]));
                conns[slot].used = 1;
                conns[slot].fd = cfd;
                conns[slot].session_idx = -1;
                frame_parser_init(&conns[slot].parser);
                buf_init(&conns[slot].outbuf);
            }
        }

        for (int i = 0; i < MAX_SESSIONS; i++) {
            session_t *s = &sessions[i];
            if (!s->used) continue;
            for (int j = 0; j < MAX_PANES; j++) {
                pane_t *p = &s->view.panes[j];
                if (!p->pid) continue;
                if (FD_ISSET(p->fd, &rfds)) {
                    char tmp[4096];
                    ssize_t n = read(p->fd, tmp, sizeof(tmp));
                    if (n > 0) {
                        if (s->view.composed) {
                            pane_feed(p, tmp, (size_t)n);
                            s->view.cursor_dirty = 1;
                        } else {
                            history_append(&s->history, tmp, (size_t)n);
                            int ci = s->client_conn;
                            if (ci >= 0 && !conns[ci].pending_close) {
                                buf_t *out = &conns[ci].outbuf;
                                if (out->len + (size_t)n + FRAME_HDR_LEN <= MAX_QUEUED_BYTES)
                                    frame_enqueue(out, MSG_DATA, tmp, (uint32_t)n);
                                else
                                    close_conn(ci); /* the session keeps its recent output */
                            }
                        }
                    } else if (n == 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)) {
                        pane_remove(&s->view, j);
                        if (!s->view.count) finish_session(i, -1);
                        continue;
                    }
                }
                if (FD_ISSET(p->fd, &wfds)) {
                    ssize_t w = write(p->fd, p->input.data, p->input.len);
                    if (w > 0) buf_consume(&p->input, (size_t)w);
                    else if (w < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)
                        p->input.len = 0;
                }
            }
        }

        for (int i = 0; i < MAX_CONNS; i++) {
            if (!conns[i].used) continue;

            if (FD_ISSET(conns[i].fd, &wfds) && conns[i].outbuf.len > 0) {
                ssize_t w = write(conns[i].fd, conns[i].outbuf.data, conns[i].outbuf.len);
                if (w > 0) buf_consume(&conns[i].outbuf, (size_t)w);
                else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                    close_conn(i);
                    continue;
                }
            }

            if (!conns[i].pending_close && FD_ISSET(conns[i].fd, &rfds)) {
                int pr = frame_parser_feed(&conns[i].parser, conns[i].fd);
                if (pr == 1) {
                    handle_frame(i);
                    frame_parser_reset(&conns[i].parser);
                } else if (pr == -1 || pr == -2) {
                    close_conn(i);
                    continue;
                }
            }

            if (conns[i].used && conns[i].pending_close && conns[i].outbuf.len == 0)
                close_conn(i);
        }
    }
    return 0;
}
