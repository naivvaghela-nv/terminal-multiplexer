#include "panes.h"

#include <errno.h>
#include <fcntl.h>
#include <pty.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int spawn_shell(pane_t *p, int rows, int cols, const sigset_t *mask) {
    struct winsize ws = { .ws_row = rows, .ws_col = cols };
    int fd;
    pid_t pid = forkpty(&fd, NULL, NULL, &ws);
    if (pid < 0) return -1;
    if (pid == 0) {
        sigprocmask(SIG_SETMASK, mask, NULL);
        signal(SIGPIPE, SIG_DFL);
        const char *shell = getenv("SHELL");
        if (!shell || !*shell) shell = "/bin/bash";
        execl(shell, shell, (char *)NULL);
        perror(shell);
        _exit(127);
    }
    if (fd >= FD_SETSIZE || fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 || set_nonblocking(fd) < 0) {
        kill(pid, SIGKILL);
        close(fd);
        return -1;
    }
    p->fd = fd;
    p->pid = pid;
    return 0;
}

int panes_start(pane_set_t *s, const sigset_t *mask) {
    s->rows = 24;
    s->cols = 80;
    if (spawn_shell(&s->panes[0], s->rows, s->cols, mask) < 0) return -1;
    s->count = 1;
    return 0;
}

static void release_pane(pane_t *p) {
    close(p->fd);
    buf_free(&p->input);
    if (p->term) vterm_free(p->term);
    memset(p, 0, sizeof(*p));
}

void panes_kill(pane_set_t *s) {
    for (int i = 0; i < MAX_PANES; i++) {
        pane_t *p = &s->panes[i];
        if (!p->pid) continue;
        if (!p->reaped) kill(p->pid, SIGKILL);
        release_pane(p);
    }
    s->count = 0;
}

static int damage(VTermRect r, void *user) {
    pane_t *p = user;
    if (r.start_row < p->dirty_first) p->dirty_first = r.start_row;
    if (r.end_row > p->dirty_end) p->dirty_end = r.end_row;
    return 1;
}

static int property(VTermProp prop, VTermValue *value, void *user) {
    pane_t *p = user;
    if (prop == VTERM_PROP_CURSORVISIBLE) p->cursor_visible = value->boolean;
    return 1;
}

static const VTermScreenCallbacks callbacks = { .damage = damage, .settermprop = property };

static void terminal_reply(const char *bytes, size_t len, void *user) {
    pane_t *p = user;
    if (p->input.len + len <= 2 * MAX_FRAME_PAYLOAD) buf_append(&p->input, bytes, len);
}

static VTerm *screen_new(pane_t *p, int rows, int cols) {
    VTerm *vt = vterm_new(rows, cols);
    if (!vt) return NULL;
    vterm_set_utf8(vt, 1);
    VTermScreen *screen = vterm_obtain_screen(vt);
    vterm_screen_enable_altscreen(screen, 1);
    vterm_screen_set_callbacks(screen, &callbacks, p);
    vterm_screen_set_damage_merge(screen, VTERM_DAMAGE_ROW);
    vterm_screen_reset(screen, 1);
    p->cursor_visible = 1;
    return vt;
}

void pane_feed(pane_t *p, const char *bytes, size_t len) {
    vterm_input_write(p->term, bytes, len);
    vterm_screen_flush_damage(vterm_obtain_screen(p->term));
}

static split_t *branch(pane_set_t *s, int node) {
    return &s->splits[node - MAX_PANES];
}

static void replace_node(pane_set_t *s, int old, int replacement) {
    if (s->root == old) {
        s->root = replacement;
        return;
    }
    for (int i = 0; i < MAX_PANES - 1; i++) {
        split_t *b = &s->splits[i];
        if (!b->axis) continue;
        if (b->first == old) { b->first = replacement; return; }
        if (b->second == old) { b->second = replacement; return; }
    }
}

static int layout(pane_set_t *s, int node, pane_rect_t rect) {
    if (rect.rows < 1 || rect.cols < 1) return 0;
    if (node < MAX_PANES) {
        s->panes[node].rect = rect;
        return 1;
    }
    split_t *b = branch(s, node);
    b->rect = rect;
    pane_rect_t a = rect, z = rect;
    if (b->axis == '|') {
        a.cols = (rect.cols - 1) / 2;
        z.col += a.cols + 1;
        z.cols -= a.cols + 1;
    } else {
        a.rows = (rect.rows - 1) / 2;
        z.row += a.rows + 1;
        z.rows -= a.rows + 1;
    }
    return layout(s, b->first, a) && layout(s, b->second, z);
}

/* Bound emulator memory for unusually large or invalid terminal dimensions. */
static int view_rows(const pane_set_t *s) { return s->rows > 160 ? 160 : s->rows; }
static int view_cols(const pane_set_t *s) { return s->cols > 512 ? 512 : s->cols; }

void panes_resize(pane_set_t *s, int rows, int cols) {
    s->rows = rows;
    s->cols = cols;
    pane_rect_t area = { .rows = rows, .cols = cols };
    if (s->composed) {
        area.rows = view_rows(s);
        area.cols = view_cols(s);
        if (area.rows > 1) area.rows--; /* reserve a focus indicator */
    }
    s->zoomed = !layout(s, s->root, area);
    if (s->zoomed) {
        for (int i = 0; i < MAX_PANES; i++) s->panes[i].rect.rows = 0;
        s->panes[s->focus].rect = area;
    }
    for (int i = 0; i < MAX_PANES; i++) {
        pane_t *p = &s->panes[i];
        if (!p->pid || !p->rect.rows) continue;
        struct winsize ws = { .ws_row = p->rect.rows, .ws_col = p->rect.cols };
        ioctl(p->fd, TIOCSWINSZ, &ws);
        if (p->term) vterm_set_size(p->term, p->rect.rows, p->rect.cols);
    }
    s->redraw = 1;
}

void pane_remove(pane_set_t *s, int slot) {
    release_pane(&s->panes[slot]);
    if (--s->count == 0) return;
    for (int i = 0; i < MAX_PANES - 1; i++) {
        split_t *b = &s->splits[i];
        if (!b->axis || (b->first != slot && b->second != slot)) continue;
        int sibling = b->first == slot ? b->second : b->first;
        b->axis = 0;
        replace_node(s, i + MAX_PANES, sibling);
        if (s->focus == slot) {
            while (sibling >= MAX_PANES) sibling = branch(s, sibling)->first;
            s->focus = sibling;
        }
        break;
    }
    panes_resize(s, s->rows, s->cols);
}

const char *panes_command(pane_set_t *s, char key, const sigset_t *mask,
                          const history_t *history) {
    s->notice = NULL;
    pane_t *old = &s->panes[s->focus];
    if (key == 'x') {
        if (!old->reaped) kill(old->pid, SIGKILL);
        pane_remove(s, s->focus);
        return NULL;
    }
    if (key == 'o' || key == 'p') {
        do {
            s->focus = (s->focus + (key == 'o' ? 1 : MAX_PANES - 1)) % MAX_PANES;
        } while (!s->panes[s->focus].pid);
        panes_resize(s, s->rows, s->cols);
        return NULL;
    }
    if (key != '-' && key != '|') return "unknown pane key";
    if (s->count == MAX_PANES) return "eight-pane limit reached";
    int rows = s->composed ? old->rect.rows : view_rows(s) - 1;
    int cols = s->composed ? old->rect.cols : view_cols(s);
    if (s->zoomed || rows < 1 || (key == '-' ? rows < 3 : cols < 3))
        return "terminal too small to split";
    int slot = 0, split = 0;
    while (s->panes[slot].pid) slot++;
    while (s->splits[split].axis) split++;
    pane_t *p = &s->panes[slot];
    int new_rows = key == '-' ? rows / 2 : rows;
    int new_cols = key == '|' ? cols / 2 : cols;
    if (spawn_shell(p, new_rows, new_cols, mask) < 0) return "cannot start pane shell";
    p->term = screen_new(p, new_rows, new_cols);
    if (p->term && !old->term) old->term = screen_new(old, view_rows(s), view_cols(s));
    if (!p->term || !old->term) {
        kill(p->pid, SIGKILL);
        release_pane(p);
        return "cannot allocate pane screen";
    }
    if (!s->composed) {
        uint64_t first = history_first(history);
        size_t offset = first % RING_SIZE, len = history->end - first;
        size_t tail = RING_SIZE - offset;
        if (tail > len) tail = len;
        pane_feed(old, history->data + offset, tail);
        pane_feed(old, history->data, len - tail);
        vterm_output_set_callback(old->term, terminal_reply, old);
        s->composed = 1;
    }
    vterm_output_set_callback(p->term, terminal_reply, p);
    replace_node(s, s->focus, MAX_PANES + split);
    s->splits[split] = (split_t){ .first = s->focus, .second = slot, .axis = key };
    s->focus = slot;
    s->count++;
    panes_resize(s, s->rows, s->cols);
    return NULL;
}

static void put(buf_t *out, const char *str) { buf_append(out, str, strlen(str)); }

static void position(buf_t *out, int row, int col) {
    char esc[32];
    snprintf(esc, sizeof(esc), "\033[%d;%dH", row + 1, col + 1);
    put(out, esc);
}

static void put_char(buf_t *out, uint32_t cp) {
    char bytes[4];
    int n;
    if (cp < 0x80) {
        bytes[0] = (char)cp;
        n = 1;
    } else {
        n = cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
        for (int i = n - 1; i > 0; i--) {
            bytes[i] = (char)(0x80 | (cp & 63));
            cp >>= 6;
        }
        bytes[0] = (char)((n == 2 ? 0xc0 : n == 3 ? 0xe0 : 0xf0) | cp);
    }
    buf_append(out, bytes, n);
}

static void color(buf_t *out, VTermColor c, int foreground) {
    if (c.type & VTERM_COLOR_DEFAULT_MASK) return;
    char code[32];
    if (VTERM_COLOR_IS_INDEXED(&c))
        snprintf(code, sizeof(code), ";%d;5;%u", foreground ? 38 : 48, c.indexed.idx);
    else
        snprintf(code, sizeof(code), ";%d;2;%u;%u;%u", foreground ? 38 : 48,
                 c.rgb.red, c.rgb.green, c.rgb.blue);
    put(out, code);
}

static void style(buf_t *out, const VTermScreenCell *cell) {
    put(out, "\033[0");
    if (cell->attrs.bold) put(out, ";1");
    if (cell->attrs.italic) put(out, ";3");
    if (cell->attrs.underline) put(out, ";4");
    if (cell->attrs.blink) put(out, ";5");
    if (cell->attrs.reverse) put(out, ";7");
    if (cell->attrs.strike) put(out, ";9");
    color(out, cell->fg, 1);
    color(out, cell->bg, 0);
    put(out, "m");
}

static void paint_row(pane_t *p, int y, buf_t *out) {
    VTermScreen *screen = vterm_obtain_screen(p->term);
    position(out, p->rect.row + y, p->rect.col);
    VTermScreenCell previous = {0};
    for (int x = 0; x < p->rect.cols; ) {
        VTermScreenCell cell = {0};
        vterm_screen_get_cell(screen, (VTermPos){ y, x }, &cell);
        if (x == 0 || memcmp(&previous.attrs, &cell.attrs, sizeof(cell.attrs)) ||
            !vterm_color_is_equal(&previous.fg, &cell.fg) ||
            !vterm_color_is_equal(&previous.bg, &cell.bg))
            style(out, &cell);
        previous = cell;
        if (!cell.chars[0] || cell.chars[0] == UINT32_MAX) put(out, " ");
        else {
            for (int i = 0; i < VTERM_MAX_CHARS_PER_CELL && cell.chars[i]; i++)
                put_char(out, cell.chars[i]);
        }
        x += cell.width > 0 ? cell.width : 1;
    }
}

static void paint_layout(pane_set_t *s, buf_t *out) {
    put(out, "\033[0m\033[2J");
    for (int i = 0; !s->zoomed && i < MAX_PANES - 1; i++) {
        split_t *b = &s->splits[i];
        pane_rect_t r = b->rect;
        if (b->axis == '|') {
            for (int y = 0; y < r.rows; y++) {
                position(out, r.row + y, r.col + (r.cols - 1) / 2);
                char mark = '|';
                if (y == r.rows / 2) {
                    if (b->first == s->focus) mark = '<';
                    if (b->second == s->focus) mark = '>';
                }
                buf_append(out, &mark, 1);
            }
        } else if (b->axis == '-') {
            position(out, r.row + (r.rows - 1) / 2, r.col);
            for (int x = 0; x < r.cols; x++) {
                char mark = '-';
                if (x == r.cols / 2) {
                    if (b->first == s->focus) mark = '^';
                    if (b->second == s->focus) mark = 'v';
                }
                buf_append(out, &mark, 1);
            }
        }
    }
    if (s->rows > 1) {
        char status[96];
        snprintf(status, sizeof(status), " pane %d | %d open | %s", s->focus + 1, s->count,
                 s->notice ? s->notice : "Ctrl+B then |/- split  o/p focus  x close");
        if (view_cols(s) < (int)sizeof(status)) status[view_cols(s)] = '\0';
        position(out, view_rows(s) - 1, 0);
        put(out, "\033[7m");
        put(out, status);
        put(out, "\033[0m");
    }
}

static void flush_view(buf_t *frame, buf_t *out) {
    frame_enqueue(out, MSG_VIEW, frame->data, (uint32_t)frame->len);
    frame->len = 0;
}

/* libvterm exposes keyboard modes through the bytes its encoder produces. */
static void collect_key(const char *bytes, size_t len, void *user) {
    buf_append(user, bytes, len);
}

static void keyboard_modes(pane_t *p, buf_t *out) {
    buf_t sequence = {0};
    vterm_output_set_callback(p->term, collect_key, &sequence);
    vterm_keyboard_key(p->term, VTERM_KEY_UP, VTERM_MOD_NONE);
    put(out, sequence.len == 3 && sequence.data[1] == 'O' ? "\033[?1h" : "\033[?1l");
    sequence.len = 0;
    vterm_keyboard_start_paste(p->term);
    put(out, sequence.len ? "\033[?2004h" : "\033[?2004l");
    vterm_keyboard_end_paste(p->term);
    vterm_output_set_callback(p->term, terminal_reply, p);
    buf_free(&sequence);
}

void panes_render(pane_set_t *s, buf_t *out) {
    if (!s->composed || out->len || (!s->redraw && !s->cursor_dirty)) return;
    buf_t frame = {0};
    put(&frame, "\033[?25l\033[?7l");
    if (s->redraw) paint_layout(s, &frame);
    for (int i = 0; i < MAX_PANES; i++) {
        pane_t *p = &s->panes[i];
        if (!p->pid || !p->rect.rows) continue;
        int start = s->redraw ? 0 : p->dirty_first;
        int end = s->redraw ? p->rect.rows : p->dirty_end;
        for (int y = start; y < end && y < p->rect.rows; y++) {
            paint_row(p, y, &frame);
            if (frame.len >= RING_SIZE) flush_view(&frame, out);
        }
        p->dirty_first = p->rect.rows;
        p->dirty_end = 0;
    }
    pane_t *active = &s->panes[s->focus];
    VTermPos cursor;
    vterm_state_get_cursorpos(vterm_obtain_state(active->term), &cursor);
    position(&frame, active->rect.row + cursor.row, active->rect.col + cursor.col);
    put(&frame, "\033[0m\033[?7h");
    keyboard_modes(active, &frame);
    if (active->cursor_visible) put(&frame, "\033[?25h");
    flush_view(&frame, out);
    buf_free(&frame);
    s->cursor_dirty = s->redraw = 0;
}
