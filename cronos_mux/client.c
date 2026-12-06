#include "mux.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <termios.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <sys/ioctl.h>
#include <sys/time.h>

static struct termios g_oldt;
static int g_have_oldt = 0;

static int g_pane_view;

static void leave_pane_view(void) {
    if (g_pane_view) {
        const char reset[] = "\033[0m\033[?7h\033[?25h\033[?1l\033[?2004l\033[?1049l";
        write_full(STDOUT_FILENO, reset, sizeof(reset) - 1);
        g_pane_view = 0;
    }
}

static void restore_term(void) {
    leave_pane_view();
    if (g_have_oldt) tcsetattr(STDIN_FILENO, TCSANOW, &g_oldt);
}

static void set_raw(void) {
    if (!isatty(STDIN_FILENO)) return;
    if (tcgetattr(STDIN_FILENO, &g_oldt) != 0) return;
    g_have_oldt = 1;
    struct termios raw = g_oldt;
    cfmakeraw(&raw);
    tcsetattr(STDIN_FILENO, TCSANOW, &raw);
}

static volatile sig_atomic_t g_winch = 0;
static volatile sig_atomic_t g_stop = 0;
static void on_winch(int sig) { (void)sig; g_winch = 1; }
static void on_stop(int sig) { g_stop = sig; }

static int send_winsize(int fd) {
    struct winsize ws;
    if (ioctl(STDIN_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row && ws.ws_col) {
        char buf[32];
        int n = snprintf(buf, sizeof(buf), "%d %d", ws.ws_row, ws.ws_col);
        return frame_send_blocking(fd, MSG_WINSIZE, buf, (uint32_t)n);
    }
    return 0;
}

static int connect_daemon(const struct sockaddr_un *addr) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    if (connect(fd, (const struct sockaddr *)addr, sizeof(*addr)) < 0) {
        int error = errno;
        close(fd);
        errno = error;
        return -1;
    }
    return fd;
}

static int ensure_daemon(const struct sockaddr_un *addr) {
    int fd = connect_daemon(addr);
    if (fd >= 0) return fd;
    if (errno != ENOENT && errno != ECONNREFUSED) return -1;

    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        char daemon_path[PATH_MAX];
        ssize_t n = readlink("/proc/self/exe", daemon_path, sizeof(daemon_path) - 1);
        if (n > 0 && (size_t)n < sizeof(daemon_path) - 1) {
            daemon_path[n] = '\0';
            char *name = strrchr(daemon_path, '/');
            if (name && (size_t)(name + 1 - daemon_path) + sizeof("muxd") <= sizeof(daemon_path)) {
                memcpy(name + 1, "muxd", sizeof("muxd"));
                execl(daemon_path, daemon_path, (char *)NULL);
            }
        }
        execlp("muxd", "muxd", (char *)NULL);
        _exit(127);
    }
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) { }

    for (int i = 0; i < 50; i++) {
        fd = connect_daemon(addr);
        if (fd >= 0) return fd;
        if (errno != ENOENT && errno != ECONNREFUSED) return -1;
        usleep(50 * 1000);
    }
    return -1;
}

static int interactive_loop(int fd) {
    if (fd >= FD_SETSIZE || send_winsize(fd) < 0 || set_nonblocking(fd) < 0) {
        fprintf(stderr, "mux: cannot start terminal relay\n");
        return 1;
    }
    atexit(restore_term);
    struct sigaction action = { .sa_handler = on_stop };
    sigemptyset(&action.sa_mask);
    sigaction(SIGHUP, &action, NULL);
    sigaction(SIGINT, &action, NULL);
    sigaction(SIGTERM, &action, NULL);
    action.sa_handler = on_winch;
    action.sa_flags = SA_RESTART;
    sigaction(SIGWINCH, &action, NULL);
    set_raw();

    frame_parser_t fp;
    frame_parser_init(&fp);

    int esc_state = 0;   /* 0 = normal, 1 = saw Ctrl-b, waiting for command char */
    int result = 1;
    int stdin_open = 1;  /* stops selecting on stdin after EOF, but keeps draining the socket */
    const char *pending = NULL;

    printf("[attached - Ctrl-b then | or - to split, d to detach, k to kill]\r\n");
    fflush(stdout);

    while (!g_stop) {
        if (g_winch && !pending) {
            g_winch = 0;
            if (send_winsize(fd) < 0) break;
        }

        fd_set rfds;
        FD_ZERO(&rfds);
        if (stdin_open) FD_SET(STDIN_FILENO, &rfds);
        FD_SET(fd, &rfds);
        struct timeval tv = { 1, 0 }; /* wake periodically so SIGWINCH is picked up promptly */

        int r = select(fd + 1, &rfds, NULL, NULL, &tv);
        if (r < 0) { if (errno == EINTR) continue; break; }

        if (r > 0 && stdin_open && FD_ISSET(STDIN_FILENO, &rfds)) {
            unsigned char inbuf[1024];
            ssize_t n = read(STDIN_FILENO, inbuf, sizeof(inbuf));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) {
                /* stdin closed (e.g. piped input exhausted): stop reading it, but
                 * keep the loop alive so we still receive whatever the session
                 * still has to say before we exit. */
                stdin_open = 0;
            } else {
                unsigned char outbuf[2048];
                size_t outn = 0;
                int send_failed = 0;
                for (ssize_t i = 0; i < n && !pending; i++) {
                    unsigned char ch = inbuf[i];
                    if (esc_state == 0) {
                        if (ch == 0x02) { esc_state = 1; }
                        else { outbuf[outn++] = ch; }
                    } else {
                        esc_state = 0;
                        if (ch == 'd' || ch == 'D') {
                            pending = "DETACH";
                        } else if (ch == 'k' || ch == 'K') {
                            pending = "KILL";
                        } else if (ch && strchr("|-opx\t", ch)) {
                            char command[] = "PANE ?";
                            command[5] = ch == '\t' ? 'o' : (char)ch;
                            if ((outn && frame_send_blocking(fd, MSG_DATA, outbuf, (uint32_t)outn) < 0) ||
                                frame_send_blocking(fd, MSG_REQUEST, command, sizeof(command) - 1) < 0) {
                                send_failed = 1;
                                break;
                            }
                            outn = 0;
                        } else if (ch == 0x02) {
                            outbuf[outn++] = 0x02;
                        } else {
                            outbuf[outn++] = 0x02;
                            outbuf[outn++] = ch;
                        }
                    }
                }
                if (send_failed) break;
                if (outn > 0 && frame_send_blocking(fd, MSG_DATA, outbuf, (uint32_t)outn) < 0) break;
                if (pending) {
                    stdin_open = 0;
                    if (frame_send_blocking(fd, MSG_REQUEST, pending, (uint32_t)strlen(pending)) < 0) break;
                }
            }
        }

        if (r > 0 && FD_ISSET(fd, &rfds)) {
            int pr = frame_parser_feed(&fp, fd);
            if (pr == 1) {
                if (fp.type == MSG_DATA || fp.type == MSG_VIEW) {
                    if (fp.type == MSG_VIEW && !g_pane_view) {
                        const char enter[] = "\033[?1049h\033[?6l\033[r\033[4l\033(B\017";
                        if (write_full(STDOUT_FILENO, enter, sizeof(enter) - 1) < 0) break;
                        g_pane_view = 1;
                    }
                    if (write_full(STDOUT_FILENO, fp.payload, fp.len) < 0) break;
                } else if (fp.type == MSG_NOTICE) {
                    fprintf(stderr, "\r\nmux: %s\r\n", fp.payload);
                } else if (fp.type == MSG_RESPONSE) {
                    if (!strcmp(fp.payload, "ERR unknown command")) {
                        fprintf(stderr, "\r\nmux: pane shortcuts require the updated muxd; use a fresh MUX_SOCK\r\n");
                        frame_parser_reset(&fp);
                        continue;
                    }
                    if (fp.len == 5 && memcmp(fp.payload, "ENDED", 5) == 0) {
                        leave_pane_view();
                        printf("\r\n[shell exited]\r\n");
                        result = 0;
                        break;
                    }
                    if (pending && fp.len == 2 && memcmp(fp.payload, "OK", 2) == 0) {
                        leave_pane_view();
                        printf("\r\n[%s]\r\n", pending[0] == 'D' ? "detached" : "session killed");
                        result = 0;
                        break;
                    }
                    fprintf(stderr, "\r\nmux: %s\r\n", fp.payload);
                    break;
                }
                frame_parser_reset(&fp);
            } else if (pr == -1 || pr == -2) {
                leave_pane_view();
                printf("\r\n[connection closed]\r\n");
                break;
            }
        }
    }
    frame_parser_reset(&fp);
    restore_term();
    g_have_oldt = 0;
    return g_stop ? 128 + g_stop : result;
}

static void print_usage(const char *prog) {
    fprintf(stderr,
        "usage:\n"
        "  %s create [name]   create a new session and attach to it\n"
        "  %s attach <id>     attach to an existing session\n"
        "  %s list            list all sessions\n"
        "  %s kill <id>       terminate a session\n"
        "  %s run NAME -- COMMAND [ARG ...]   launch a background task\n"
        "  %s run NAME --again                repeat its saved command\n"
        "  %s status [NAME]                   show task state and exit result\n"
        "  %s logs NAME [--since-last-view]   print captured task output\n"
        "\n"
        "while attached: Ctrl-b then | or - splits, o/p focuses, x closes a pane, d detaches, k kills the session\n",
        prog, prog, prog, prog, prog, prog, prog, prog);
}

static int open_daemon(void) {
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    if (get_sock_path(addr.sun_path, sizeof(addr.sun_path)) < 0) {
        perror("mux: socket path");
        return -1;
    }
    signal(SIGPIPE, SIG_IGN);
    int fd = ensure_daemon(&addr);
    if (fd < 0)
        fprintf(stderr, "mux: cannot start or connect to daemon at %s: %s\n",
                addr.sun_path, strerror(errno));
    return fd;
}

static int append_field(buf_t *request, const char *value) {
    size_t n = strlen(value) + 1;
    if (n > MAX_TASK_REQUEST - request->len) {
        fprintf(stderr, "mux: task request exceeds 64 KiB\n");
        return -1;
    }
    buf_append(request, value, n);
    return 0;
}

static int read_task_reply(int fd, char **reply) {
    char type;
    uint32_t len;
    if (frame_recv_blocking(fd, &type, reply, &len) < 0 || type != MSG_RESPONSE) {
        fprintf(stderr, "mux: missing task response\n");
        return -1;
    }
    if (len < 2 || memcmp(*reply, "OK", 2) ||
        (len > 2 && (*reply)[2] != ' ' && (*reply)[2] != '\n')) {
        fprintf(stderr, "mux: %s\n", *reply);
        if (!strcmp(*reply, "ERR invalid command"))
            fprintf(stderr, "mux: named tasks require an updated muxd; use a fresh MUX_SOCK to start one\n");
        return -1;
    }
    return 0;
}

static int exchange_task(int fd, const buf_t *request, int logs) {
    char *reply = NULL;
    int result = 1;
    if (frame_send_blocking(fd, MSG_REQUEST, request->data, (uint32_t)request->len) < 0 ||
        read_task_reply(fd, &reply) < 0) goto done;
    if (!logs) {
        const char *text = reply + 2;
        if (*text == '\n') fputs(text + 1, stdout);
        else if (*text == ' ') puts(text + 1);
        result = fflush(stdout) != 0;
        goto done;
    }
    if (reply[2] == ' ') fprintf(stderr, "mux: %s\n", reply + 3);
    free(reply);
    reply = NULL;
    char type;
    uint32_t len;
    if (frame_recv_blocking(fd, &type, &reply, &len) < 0 || type != MSG_DATA) {
        fprintf(stderr, "mux: missing task output\n");
        goto done;
    }
    if (write_full(STDOUT_FILENO, reply, len) < 0) { perror("mux: stdout"); goto done; }
    free(reply);
    reply = NULL;
    if (frame_send_blocking(fd, MSG_REQUEST, "SEEN", 4) == 0 && read_task_reply(fd, &reply) == 0)
        result = 0;
done:
    free(reply);
    return result;
}

static int task_cli(int argc, char **argv) {
    const char *verb = argv[1];
    int logs = !strcmp(verb, "logs");
    if (!strcmp(verb, "run")) {
        if (argc == 4 && !strcmp(argv[3], "--again")) verb = "again";
        else if (argc < 5 || strcmp(argv[3], "--") || !*argv[4]) {
            print_usage(argv[0]); return 1;
        }
    } else if (logs) {
        if (argc == 4 && !strcmp(argv[3], "--since-last-view")) verb = "newlogs";
        else if (argc != 3) { print_usage(argv[0]); return 1; }
    } else if (argc > 3) { print_usage(argv[0]); return 1; }

    buf_t request = {0};
    int result = 1;
    append_field(&request, TASK_PREFIX);
    append_field(&request, verb);
    if (argc > 2 && append_field(&request, argv[2]) < 0) goto done;
    if (!strcmp(verb, "run")) {
        char *cwd = getcwd(NULL, 0);
        if (!cwd) { perror("mux: working directory"); goto done; }
        int added = append_field(&request, cwd);
        free(cwd);
        if (added < 0) goto done;
        for (int i = 4; i < argc; i++)
            if (append_field(&request, argv[i]) < 0) goto done;
    }
    int fd = open_daemon();
    if (fd >= 0) {
        result = exchange_task(fd, &request, logs);
        close(fd);
    }
done:
    buf_free(&request);
    return result;
}

int main(int argc, char **argv) {
    if (argc < 2) { print_usage(argv[0]); return 1; }
    if (!strcmp(argv[1], "run") || !strcmp(argv[1], "logs") || !strcmp(argv[1], "status"))
        return task_cli(argc, argv);

    char cmd[SESSION_NAME_LEN + sizeof("CREATE ")];
    int interactive = 0;
    if (strcmp(argv[1], "list") == 0 && argc == 2) {
        strcpy(cmd, "LIST");
    } else if (strcmp(argv[1], "create") == 0 && argc <= 3) {
        const char *name = argc == 3 ? argv[2] : "session";
        if (strlen(name) >= SESSION_NAME_LEN) {
            fprintf(stderr, "mux: session name must be at most %d bytes\n", SESSION_NAME_LEN - 1);
            return 1;
        }
        snprintf(cmd, sizeof(cmd), "CREATE %s", name);
        interactive = 1;
    } else if ((strcmp(argv[1], "attach") == 0 || strcmp(argv[1], "kill") == 0) && argc == 3) {
        int id = parse_session_id(argv[2]);
        if (id < 0) { fprintf(stderr, "mux: invalid session ID\n"); return 1; }
        interactive = strcmp(argv[1], "attach") == 0;
        snprintf(cmd, sizeof(cmd), "%s %d", interactive ? "ATTACH" : "KILL", id);
    } else {
        print_usage(argv[0]);
        return 1;
    }

    int fd = open_daemon();
    if (fd < 0) return 1;

    char type;
    char *payload = NULL;
    uint32_t len;
    if (frame_send_blocking(fd, MSG_REQUEST, cmd, (uint32_t)strlen(cmd)) < 0 ||
        frame_recv_blocking(fd, &type, &payload, &len) < 0 || type != MSG_RESPONSE) {
        fprintf(stderr, "mux: no valid response from daemon\n");
        free(payload);
        close(fd);
        return 1;
    }

    int result = 0;
    if (strcmp(cmd, "LIST") == 0 && len >= 3 && memcmp(payload, "OK\n", 3) == 0) {
        if (len == 3) puts("no sessions");
        else printf("ID\tNAME\tPID\tSTATE\tATTACH\n%s", payload + 3);
    } else if (strcmp(cmd, "LIST") == 0 || len < 2 || memcmp(payload, "OK", 2) != 0 ||
               (len > 2 && payload[2] != ' ')) {
        fprintf(stderr, "mux: %s\n", payload);
        result = 1;
    } else if (interactive) {
        result = interactive_loop(fd);
    } else {
        puts(payload);
    }
    free(payload);
    close(fd);
    return result;
}
