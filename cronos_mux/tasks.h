#ifndef TASKS_H
#define TASKS_H

#include "mux.h"
#include <signal.h>
#include <sys/select.h>

typedef struct {
    int slot;
    uint64_t run;
    uint64_t end;
} log_receipt_t;

void tasks_select(fd_set *reads, int *maxfd);
void tasks_read(const fd_set *reads);
void tasks_reaped(pid_t pid, int status);
void tasks_request(char *fields, size_t length, buf_t *out, log_receipt_t *receipt,
                   const sigset_t *mask);
void tasks_seen(const log_receipt_t *receipt);

#endif
