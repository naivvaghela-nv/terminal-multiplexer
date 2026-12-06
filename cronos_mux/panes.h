#ifndef CRONOS_PANES_H
#define CRONOS_PANES_H

#include "mux.h"
#include <signal.h>
#include <sys/select.h>
#include <sys/types.h>
#include <vterm.h>

#define MAX_PANES 8

typedef struct {
    int row, col, rows, cols;
} pane_rect_t;

typedef struct {
    pid_t pid;
    int fd, reaped;
    buf_t input;
    VTerm *term;
    pane_rect_t rect;
    int dirty_first, dirty_end, cursor_visible;
} pane_t;

/* Leaves are pane indices. Internal nodes use indices starting at MAX_PANES. */
typedef struct {
    int first, second;
    char axis;
    pane_rect_t rect;
} split_t;

typedef struct {
    pane_t panes[MAX_PANES];
    split_t splits[MAX_PANES - 1];
    int root, focus, count, rows, cols;
    int composed, zoomed, redraw, cursor_dirty;
    const char *notice;
} pane_set_t;

int panes_start(pane_set_t *set, const sigset_t *mask);
void panes_kill(pane_set_t *set);
void pane_remove(pane_set_t *set, int slot);
void panes_resize(pane_set_t *set, int rows, int cols);
const char *panes_command(pane_set_t *set, char key, const sigset_t *mask,
                          const history_t *history);
void pane_feed(pane_t *pane, const char *bytes, size_t len);
void panes_render(pane_set_t *set, buf_t *out);

#endif
