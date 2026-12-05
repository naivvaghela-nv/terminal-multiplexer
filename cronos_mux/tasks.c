#include "tasks.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_TASKS 64

typedef struct {
    char name[SESSION_NAME_LEN];
    char *recipe;                 /* cwd followed by NUL-terminated argv entries */
    size_t recipe_len;
    uint64_t run;
    pid_t pid;                    /* zero after waitpid */
    int output;                   /* -1 after EOF */
    int status;
    time_t started, ended;
    history_t log;
    uint64_t seen;
} task_t;

static task_t tasks[MAX_TASKS];
static uint64_t next_run = 1;

static time_t monotonic_seconds(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec;
}

static int complete(const task_t *task) {
    return task->pid == 0 && task->output < 0;
}

static void response(buf_t *out, const char *text) {
    frame_enqueue(out, MSG_RESPONSE, text, (uint32_t)strlen(text));
}

/* Request validation checks the final NUL before any fields are read. */
static char *field(char **cursor, const char *end) {
    if (*cursor == end) return NULL;
    char *value = *cursor;
    *cursor += strlen(value) + 1;
    return value;
}

static int find_task(const char *name) {
    for (int i = 0; i < MAX_TASKS; i++)
        if (tasks[i].run && strcmp(tasks[i].name, name) == 0) return i;
    return -1;
}

static int available_slot(void) {
    int oldest = -1;
    for (int i = 0; i < MAX_TASKS; i++) {
        if (!tasks[i].run) return i;
        if (complete(&tasks[i]) && (oldest < 0 || tasks[i].run < tasks[oldest].run))
            oldest = i;
    }
    return oldest;
}

static int redirect_fd(int source, int target) {
    if (source == target) return fcntl(target, F_SETFD, 0);
    return dup2(source, target);
}

static void exec_task(char *recipe, size_t length, int writer, const sigset_t *mask) {
    if (redirect_fd(writer, STDOUT_FILENO) < 0 || redirect_fd(writer, STDERR_FILENO) < 0) _exit(126);
    if (writer > STDERR_FILENO) close(writer);
    int input = open("/dev/null", O_RDONLY);
    if (input < 0 || redirect_fd(input, STDIN_FILENO) < 0 || setsid() < 0) {
        perror("mux: task setup");
        _exit(126);
    }
    if (input != STDIN_FILENO) close(input);
    sigprocmask(SIG_SETMASK, mask, NULL);
    signal(SIGPIPE, SIG_DFL);

    const char *end = recipe + length;
    const char *cwd = recipe;
    char *cursor = recipe + strlen(cwd) + 1;
    if (chdir(cwd) < 0 || setenv("PWD", cwd, 1) < 0) {
        perror("mux: task working directory");
        _exit(126);
    }
    size_t argc = 0;
    for (char *arg = cursor; arg < end; arg += strlen(arg) + 1) argc++;
    char **argv = calloc(argc + 1, sizeof(*argv));
    if (!argv) { perror("mux: task arguments"); _exit(126); }
    for (size_t i = 0; i < argc; i++) argv[i] = field(&cursor, end);
    execvp(argv[0], argv);
    int code = errno == ENOENT ? 127 : 126;
    perror(argv[0]);
    _exit(code);
}

static void start_task(int slot, const char *name, const char *recipe, size_t length,
                       const sigset_t *mask, buf_t *out) {
    char *saved = malloc(length);
    if (!saved) { response(out, "ERR cannot save task command"); return; }
    memcpy(saved, recipe, length);

    int pipes[2];
    if (pipe2(pipes, O_CLOEXEC) < 0) {
        free(saved);
        response(out, "ERR cannot open task output pipe");
        return;
    }
    pid_t pid = -1;
    if (pipes[0] < FD_SETSIZE && set_nonblocking(pipes[0]) == 0) pid = fork();
    if (pid == 0) {
        close(pipes[0]);
        exec_task(saved, length, pipes[1], mask);
        _exit(126);
    }
    close(pipes[1]);
    if (pid < 0) {
        close(pipes[0]);
        free(saved);
        response(out, "ERR cannot start task");
        return;
    }

    task_t *task = &tasks[slot];
    free(task->recipe);
    memset(task, 0, sizeof(*task));
    strcpy(task->name, name);
    task->recipe = saved;
    task->recipe_len = length;
    task->run = next_run++;
    task->pid = pid;
    task->output = pipes[0];
    task->started = monotonic_seconds();
    char msg[SESSION_NAME_LEN + 16];
    snprintf(msg, sizeof(msg), "OK started %s", name);
    response(out, msg);
}

void tasks_select(fd_set *reads, int *maxfd) {
    for (int i = 0; i < MAX_TASKS; i++) {
        int fd = tasks[i].output;
        if (!tasks[i].run || fd < 0) continue;
        FD_SET(fd, reads);
        if (fd > *maxfd) *maxfd = fd;
    }
}

void tasks_read(const fd_set *reads) {
    for (int i = 0; i < MAX_TASKS; i++) {
        task_t *task = &tasks[i];
        if (!task->run || task->output < 0 || !FD_ISSET(task->output, reads)) continue;
        char data[16384];
        ssize_t n = read(task->output, data, sizeof(data));
        if (n > 0) history_append(&task->log, data, (size_t)n);
        else if (n == 0 || (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)) {
            close(task->output);
            task->output = -1;
        }
    }
}

void tasks_reaped(pid_t pid, int status) {
    for (int i = 0; i < MAX_TASKS; i++) {
        if (tasks[i].pid == pid) {
            tasks[i].pid = 0;
            tasks[i].status = status;
            tasks[i].ended = monotonic_seconds();
            return;
        }
    }
}

static void show_status(int slot, buf_t *out) {
    char table[128 + MAX_TASKS * (SESSION_NAME_LEN + 80)];
    size_t len = (size_t)snprintf(table, sizeof(table), "OK\nTASK\tSTATE\tELAPSED\tRESULT\n");
    time_t now = monotonic_seconds();
    for (int i = 0; i < MAX_TASKS; i++) {
        const task_t *task = &tasks[i];
        if (!task->run || (slot >= 0 && slot != i)) continue;
        const char *state = "running";
        char result[32] = "-";
        if (!task->pid) {
            state = complete(task) ? "finished" : "draining";
            if (WIFEXITED(task->status))
                snprintf(result, sizeof(result), "exit %d", WEXITSTATUS(task->status));
            else
                snprintf(result, sizeof(result), "signal %d", WTERMSIG(task->status));
        }
        time_t elapsed = (task->pid ? now : task->ended) - task->started;
        len += (size_t)snprintf(table + len, sizeof(table) - len, "%s\t%s\t%jds\t%s\n",
                                task->name, state, (intmax_t)elapsed, result);
    }
    response(out, table);
}

void tasks_request(char *fields, size_t length, buf_t *out, log_receipt_t *receipt,
                   const sigset_t *mask) {
    if (!length || length > MAX_TASK_REQUEST || fields[length - 1] != '\0') {
        response(out, "ERR invalid task request");
        return;
    }
    char *end = fields + length;
    const char *verb = fields;
    fields += strlen(verb) + 1;
    char *name = field(&fields, end);
    if (!strcmp(verb, "status") && !name) { show_status(-1, out); return; }
    const char *allowed = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-";
    if (!name || !*name || strlen(name) >= SESSION_NAME_LEN || name[strspn(name, allowed)]) {
        response(out, "ERR use a task name of 1-63 letters, digits, dots, underscores or hyphens");
        return;
    }
    int slot = find_task(name);
    if (!strcmp(verb, "run") || !strcmp(verb, "again")) {
        char *recipe = fields;
        size_t recipe_len = (size_t)(end - fields);
        if (!strcmp(verb, "again")) {
            if (fields != end || slot < 0) { response(out, "ERR no saved task command"); return; }
            recipe = tasks[slot].recipe;
            recipe_len = tasks[slot].recipe_len;
        } else {
            char *cwd = field(&fields, end);
            char *command = field(&fields, end);
            if (!cwd || *cwd != '/' || !command || !*command) {
                response(out, "ERR expected a working directory and command");
                return;
            }
        }
        if (slot >= 0 && !complete(&tasks[slot])) { response(out, "ERR task is still active"); return; }
        if (slot < 0) slot = available_slot();
        if (slot < 0) { response(out, "ERR all task slots are active"); return; }
        start_task(slot, name, recipe, recipe_len, mask, out);
        return;
    }
    if (fields != end || slot < 0) { response(out, "ERR unknown task or extra arguments"); return; }
    if (!strcmp(verb, "status")) { show_status(slot, out); return; }
    if (strcmp(verb, "logs") && strcmp(verb, "newlogs")) { response(out, "ERR unknown task command"); return; }

    task_t *task = &tasks[slot];
    uint64_t from = !strcmp(verb, "newlogs") ? task->seen : 0;
    uint64_t first = history_first(&task->log);
    if (from < first) {
        char warning[100];
        snprintf(warning, sizeof(warning), "OK %" PRIu64 " older log bytes unavailable", first - from);
        response(out, warning);
    } else response(out, "OK");
    history_enqueue(&task->log, from, out);
    *receipt = (log_receipt_t){ .slot = slot, .run = task->run, .end = task->log.end };
}

void tasks_seen(const log_receipt_t *receipt) {
    task_t *task = &tasks[receipt->slot];
    if (task->run == receipt->run && task->seen < receipt->end) task->seen = receipt->end;
}
