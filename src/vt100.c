#define _GNU_SOURCE
#include "vt100.h"
#include "font5x7.h"
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pthread.h>
#include <pty.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

typedef struct {
    uint8_t ch;
    uint16_t fg;
    uint16_t bg;
} TermCell;

typedef struct {
    int master_fd;
    pid_t shell_pid;
    TermCell grid[TERM_ROWS][TERM_COLS];
    TermCell alt_grid[TERM_ROWS][TERM_COLS];
    int in_alt;
    int cx, cy, saved_cx, saved_cy, alt_saved_cx, alt_saved_cy;
    int scroll_top, scroll_bot;
    int cursor_vis, app_cursor, wrap_pending;
    uint16_t cur_fg, cur_bg, def_fg, def_bg;
    int attr_bold, attr_rev;
    int state;
    char csi_buf[64];
    int csi_len, csi_priv;
    uint32_t utf8_cp;
    int utf8_rem;
} Term;

static Term g_terms[MAX_TTYS];
static uint16_t g_ansi_pal[16];
static char g_login_user[64] = "orangepi";
static pthread_mutex_t g_mtx = PTHREAD_MUTEX_INITIALIZER;

static void init_palette(void) {
    g_ansi_pal[0]  = rgb565_be(14, 17, 23);
    g_ansi_pal[1]  = rgb565_be(235, 77, 75);
    g_ansi_pal[2]  = rgb565_be(38, 222, 129);
    g_ansi_pal[3]  = rgb565_be(254, 211, 48);
    g_ansi_pal[4]  = rgb565_be(69, 170, 242);
    g_ansi_pal[5]  = rgb565_be(165, 94, 234);
    g_ansi_pal[6]  = rgb565_be(43, 203, 186);
    g_ansi_pal[7]  = rgb565_be(222, 228, 238);
    g_ansi_pal[8]  = rgb565_be(110, 120, 138);
    g_ansi_pal[9]  = rgb565_be(255, 107, 107);
    g_ansi_pal[10] = rgb565_be(56, 245, 142);
    g_ansi_pal[11] = rgb565_be(255, 234, 112);
    g_ansi_pal[12] = rgb565_be(116, 185, 255);
    g_ansi_pal[13] = rgb565_be(214, 162, 232);
    g_ansi_pal[14] = rgb565_be(104, 237, 224);
    g_ansi_pal[15] = rgb565_be(255, 255, 255);
}

static uint16_t xterm256_color(int idx) {
    if (idx < 0) idx = 0;
    if (idx < 16) return g_ansi_pal[idx];
    if (idx < 232) {
        int c = idx - 16;
        int r = (c / 36) % 6, g = (c / 6) % 6, b = c % 6;
        return rgb565_be(r ? (uint32_t)(55 + r * 40) : 0,
                         g ? (uint32_t)(55 + g * 40) : 0,
                         b ? (uint32_t)(55 + b * 40) : 0);
    }
    uint32_t gray = (uint32_t)(8 + (idx - 232) * 10);
    if (gray > 255) gray = 255;
    return rgb565_be(gray, gray, gray);
}

static TermCell blank_cell(const Term *t) {
    TermCell c;
    c.ch = ' ';
    c.fg = t->attr_rev ? t->cur_bg : t->cur_fg;
    c.bg = t->attr_rev ? t->cur_fg : t->cur_bg;
    return c;
}

static void term_clear_region(Term *t, int r0, int r1) {
    TermCell bc = {' ', t->def_fg, t->cur_bg};
    for (int r = r0; r <= r1 && r < TERM_ROWS; r++) {
        if (r < 0) continue;
        for (int c = 0; c < TERM_COLS; c++) t->grid[r][c] = bc;
    }
}

static void term_reset_state(Term *t) {
    t->def_fg = g_ansi_pal[7]; t->def_bg = g_ansi_pal[0];
    t->cur_fg = t->def_fg;     t->cur_bg = t->def_bg;
    t->attr_bold = 0; t->attr_rev = 0;
    t->cx = 0; t->cy = 0; t->saved_cx = 0; t->saved_cy = 0;
    t->scroll_top = 0; t->scroll_bot = TERM_ROWS - 1;
    t->cursor_vis = 1; t->app_cursor = 0; t->wrap_pending = 0;
    t->in_alt = 0; t->state = 0; t->utf8_rem = 0;
    term_clear_region(t, 0, TERM_ROWS - 1);
}

static void term_scroll_up(Term *t, int top, int bot, int lines) {
    if (top < 0) top = 0;
    if (bot >= TERM_ROWS) bot = TERM_ROWS - 1;
    if (top >= bot || lines <= 0) return;
    if (lines > bot - top + 1) lines = bot - top + 1;
    for (int r = top; r <= bot - lines; r++)
        memcpy(t->grid[r], t->grid[r + lines], sizeof(TermCell) * TERM_COLS);
    term_clear_region(t, bot - lines + 1, bot);
}

static void term_scroll_down(Term *t, int top, int bot, int lines) {
    if (top < 0) top = 0;
    if (bot >= TERM_ROWS) bot = TERM_ROWS - 1;
    if (top >= bot || lines <= 0) return;
    if (lines > bot - top + 1) lines = bot - top + 1;
    for (int r = bot; r >= top + lines; r--)
        memcpy(t->grid[r], t->grid[r - lines], sizeof(TermCell) * TERM_COLS);
    term_clear_region(t, top, top + lines - 1);
}

static void term_newline(Term *t) {
    t->wrap_pending = 0;
    if (t->cy == t->scroll_bot) term_scroll_up(t, t->scroll_top, t->scroll_bot, 1);
    else if (t->cy < TERM_ROWS - 1) t->cy++;
}

static void term_put_glyph(Term *t, uint8_t ch) {
    if (t->wrap_pending) { t->cx = 0; term_newline(t); }
    if (t->cx < 0) t->cx = 0;
    if (t->cy < 0) t->cy = 0;
    if (t->cx >= TERM_COLS) t->cx = TERM_COLS - 1;
    if (t->cy >= TERM_ROWS) t->cy = TERM_ROWS - 1;

    uint16_t fg = t->attr_rev ? t->cur_bg : t->cur_fg;
    uint16_t bg = t->attr_rev ? t->cur_fg : t->cur_bg;
    t->grid[t->cy][t->cx].ch = ch;
    t->grid[t->cy][t->cx].fg = fg;
    t->grid[t->cy][t->cx].bg = bg;
    if (t->cx == TERM_COLS - 1) t->wrap_pending = 1;
    else t->cx++;
}

static uint8_t map_unicode_cp(uint32_t cp) {
    if (cp >= 0x20 && cp <= 0x7E) return (uint8_t)cp;
    if (cp == 0x2500 || cp == 0x2501 || cp == 0x2550) return CH_HLINE;
    if (cp == 0x2502 || cp == 0x2503 || cp == 0x2551) return CH_VLINE;
    if (cp >= 0x250C && cp <= 0x254B) return CH_CROSS;
    if (cp == 0x2588 || cp == 0x2589 || cp == 0x258A || cp == 0x258B || cp == 0x2593) return CH_FULL_BLOCK;
    if (cp >= 0x2580 && cp <= 0x259F) return CH_HALF_BLOCK;
    if (cp == 0x2022 || cp == 0x00B7) return '*';
    if (cp == 0x2191) return '^';
    if (cp == 0x2193) return 'v';
    if (cp == 0x2192) return '>';
    if (cp == 0x2190) return '<';
    return '?';
}

static void term_handle_sgr(Term *t, int *params, int nparams) {
    if (nparams == 0) { params[0] = 0; nparams = 1; }
    for (int i = 0; i < nparams; i++) {
        int p = params[i];
        if (p == 0) { t->cur_fg = t->def_fg; t->cur_bg = t->def_bg; t->attr_bold = 0; t->attr_rev = 0; }
        else if (p == 1) {
            t->attr_bold = 1;
            for (int k = 0; k < 8; k++) if (t->cur_fg == g_ansi_pal[k]) { t->cur_fg = g_ansi_pal[k + 8]; break; }
        } else if (p == 22) t->attr_bold = 0;
        else if (p == 7)  t->attr_rev = 1;
        else if (p == 27) t->attr_rev = 0;
        else if (p >= 30 && p <= 37) t->cur_fg = g_ansi_pal[(p - 30) + (t->attr_bold ? 8 : 0)];
        else if (p == 39) t->cur_fg = t->def_fg;
        else if (p >= 40 && p <= 47) t->cur_bg = g_ansi_pal[p - 40];
        else if (p == 49) t->cur_bg = t->def_bg;
        else if (p >= 90 && p <= 97) t->cur_fg = g_ansi_pal[(p - 90) + 8];
        else if (p >= 100 && p <= 107) t->cur_bg = g_ansi_pal[(p - 100) + 8];
        else if ((p == 38 || p == 48) && i + 1 < nparams) {
            int is_fg = (p == 38);
            if (params[i + 1] == 5 && i + 2 < nparams) {
                uint16_t col = xterm256_color(params[i + 2]);
                if (is_fg) t->cur_fg = col; else t->cur_bg = col;
                i += 2;
            } else if (params[i + 1] == 2 && i + 4 < nparams) {
                uint16_t col = rgb565_be((uint32_t)params[i + 2], (uint32_t)params[i + 3], (uint32_t)params[i + 4]);
                if (is_fg) t->cur_fg = col; else t->cur_bg = col;
                i += 4;
            }
        }
    }
}

static void term_enter_alt(Term *t, int on) {
    if (on && !t->in_alt) {
        memcpy(t->alt_grid, t->grid, sizeof(t->grid));
        t->alt_saved_cx = t->cx; t->alt_saved_cy = t->cy;
        t->in_alt = 1; t->cx = 0; t->cy = 0;
        t->scroll_top = 0; t->scroll_bot = TERM_ROWS - 1;
        term_clear_region(t, 0, TERM_ROWS - 1);
    } else if (!on && t->in_alt) {
        memcpy(t->grid, t->alt_grid, sizeof(t->grid));
        t->cx = t->alt_saved_cx; t->cy = t->alt_saved_cy;
        t->scroll_top = 0; t->scroll_bot = TERM_ROWS - 1;
        t->in_alt = 0;
    }
}

static void term_dispatch_csi(Term *t, char final_ch) {
    t->csi_buf[t->csi_len] = '\0';
    int params[16], nparams = 0;
    char *p = t->csi_buf;
    if (*p != '\0') {
        while (nparams < 16) {
            char *endp = NULL;
            long v = strtol(p, &endp, 10);
            params[nparams++] = (endp == p) ? 0 : (int)v;
            if (*endp == ';' || *endp == ':') p = endp + 1;
            else break;
        }
    }
    int p0 = (nparams >= 1 && params[0] > 0) ? params[0] : 1;
    int p0_zero = (nparams >= 1) ? params[0] : 0;
    t->wrap_pending = 0;

    if (t->csi_priv == '?') {
        int set = (final_ch == 'h');
        if (final_ch == 'h' || final_ch == 'l') {
            for (int i = 0; i < nparams; i++) {
                int mode = params[i];
                if (mode == 25) t->cursor_vis = set;
                else if (mode == 1) t->app_cursor = set;
                else if (mode == 1049 || mode == 1047 || mode == 47) term_enter_alt(t, set);
            }
        }
        return;
    }

    switch (final_ch) {
        case 'A': t->cy -= p0; if (t->cy < 0) t->cy = 0; break;
        case 'B': t->cy += p0; if (t->cy >= TERM_ROWS) t->cy = TERM_ROWS - 1; break;
        case 'C': t->cx += p0; if (t->cx >= TERM_COLS) t->cx = TERM_COLS - 1; break;
        case 'D': t->cx -= p0; if (t->cx < 0) t->cx = 0; break;
        case 'G': case '`': t->cx = p0 - 1; if (t->cx < 0) t->cx = 0; if (t->cx >= TERM_COLS) t->cx = TERM_COLS - 1; break;
        case 'd': t->cy = p0 - 1; if (t->cy < 0) t->cy = 0; if (t->cy >= TERM_ROWS) t->cy = TERM_ROWS - 1; break;
        case 'H': case 'f': {
            int row = (nparams >= 1 && params[0] > 0) ? params[0] - 1 : 0;
            int col = (nparams >= 2 && params[1] > 0) ? params[1] - 1 : 0;
            if (row < 0) row = 0;
            if (row >= TERM_ROWS) row = TERM_ROWS - 1;
            if (col < 0) col = 0;
            if (col >= TERM_COLS) col = TERM_COLS - 1;
            t->cy = row; t->cx = col;
            break;
        }
        case 'J': {
            TermCell bc = blank_cell(t); bc.fg = t->def_fg; bc.bg = t->cur_bg;
            if (p0_zero == 2 || p0_zero == 3) term_clear_region(t, 0, TERM_ROWS - 1);
            else if (p0_zero == 0) { for (int c = t->cx; c < TERM_COLS; c++) t->grid[t->cy][c] = bc; term_clear_region(t, t->cy + 1, TERM_ROWS - 1); }
            else if (p0_zero == 1) { term_clear_region(t, 0, t->cy - 1); for (int c = 0; c <= t->cx && c < TERM_COLS; c++) t->grid[t->cy][c] = bc; }
            break;
        }
        case 'K': {
            TermCell bc = {' ', t->def_fg, t->attr_rev ? t->cur_fg : t->cur_bg};
            if (p0_zero == 0) { for (int c = t->cx; c < TERM_COLS; c++) t->grid[t->cy][c] = bc; }
            else if (p0_zero == 1) { for (int c = 0; c <= t->cx && c < TERM_COLS; c++) t->grid[t->cy][c] = bc; }
            else if (p0_zero == 2) { for (int c = 0; c < TERM_COLS; c++) t->grid[t->cy][c] = bc; }
            break;
        }
        case 'L': term_scroll_down(t, t->cy, t->scroll_bot, p0); break;
        case 'M': term_scroll_up(t, t->cy, t->scroll_bot, p0); break;
        case 'P': {
            int n = (p0 > TERM_COLS - t->cx) ? (TERM_COLS - t->cx) : p0;
            for (int c = t->cx; c < TERM_COLS - n; c++) t->grid[t->cy][c] = t->grid[t->cy][c + n];
            TermCell bc = blank_cell(t);
            for (int c = TERM_COLS - n; c < TERM_COLS; c++) t->grid[t->cy][c] = bc;
            break;
        }
        case '@': {
            int n = (p0 > TERM_COLS - t->cx) ? (TERM_COLS - t->cx) : p0;
            for (int c = TERM_COLS - 1; c >= t->cx + n; c--) t->grid[t->cy][c] = t->grid[t->cy][c - n];
            TermCell bc = blank_cell(t);
            for (int c = t->cx; c < t->cx + n; c++) t->grid[t->cy][c] = bc;
            break;
        }
        case 'X': {
            TermCell bc = blank_cell(t);
            for (int c = t->cx; c < t->cx + p0 && c < TERM_COLS; c++) t->grid[t->cy][c] = bc;
            break;
        }
        case 'r': {
            int top = (nparams >= 1 && params[0] > 0) ? params[0] - 1 : 0;
            int bot = (nparams >= 2 && params[1] > 0) ? params[1] - 1 : TERM_ROWS - 1;
            if (top >= 0 && bot < TERM_ROWS && top < bot) { t->scroll_top = top; t->scroll_bot = bot; t->cx = 0; t->cy = 0; }
            break;
        }
        case 's': t->saved_cx = t->cx; t->saved_cy = t->cy; break;
        case 'u': t->cx = t->saved_cx; t->cy = t->saved_cy; break;
        case 'm': term_handle_sgr(t, params, nparams); break;
        default: break;
    }
}

static void term_feed_bytes(Term *t, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        uint8_t b = data[i];
        if (t->state == 3) { if (b == 0x07) t->state = 0; else if (b == 0x1B) t->state = 5; continue; }
        if (t->state == 5) { t->state = (b == '\\') ? 0 : 3; continue; }
        if (t->state == 4) { t->state = 0; continue; }
        if (b == 0x1B) { t->state = 1; t->utf8_rem = 0; continue; }

        if (t->state == 1) {
            if (b == '[') { t->state = 2; t->csi_len = 0; t->csi_priv = 0; }
            else if (b == ']') t->state = 3;
            else if (b == '(' || b == ')') t->state = 4;
            else if (b == '7') { t->saved_cx = t->cx; t->saved_cy = t->cy; t->state = 0; }
            else if (b == '8') { t->cx = t->saved_cx; t->cy = t->saved_cy; t->state = 0; }
            else if (b == 'M') {
                if (t->cy == t->scroll_top) term_scroll_down(t, t->scroll_top, t->scroll_bot, 1);
                else if (t->cy > 0) t->cy--;
                t->state = 0;
            }
            else if (b == 'c') term_reset_state(t);
            else t->state = 0;
            continue;
        }
        if (t->state == 2) {
            if (t->csi_len == 0 && (b == '?' || b == '>' || b == '!')) t->csi_priv = (char)b;
            else if (b >= 0x40 && b <= 0x7E) { term_dispatch_csi(t, (char)b); t->state = 0; }
            else if (t->csi_len < (int)sizeof(t->csi_buf) - 1) t->csi_buf[t->csi_len++] = (char)b;
            continue;
        }
        if (b == '\r') { t->cx = 0; t->wrap_pending = 0; }
        else if (b == '\n' || b == '\v' || b == '\f') term_newline(t);
        else if (b == '\b' || b == 0x7F) { t->wrap_pending = 0; if (t->cx > 0) t->cx--; }
        else if (b == '\t') { t->wrap_pending = 0; int nxt = (t->cx + 8) & ~7; t->cx = (nxt >= TERM_COLS) ? (TERM_COLS - 1) : nxt; }
        else if (b < 0x20) { }
        else if (b < 0x80) { t->utf8_rem = 0; term_put_glyph(t, b); }
        else {
            if ((b & 0xC0) == 0x80) {
                if (t->utf8_rem > 0) {
                    t->utf8_cp = (t->utf8_cp << 6) | (b & 0x3F);
                    if (--t->utf8_rem == 0) term_put_glyph(t, map_unicode_cp(t->utf8_cp));
                }
            } else if ((b & 0xE0) == 0xC0) { t->utf8_cp = b & 0x1F; t->utf8_rem = 1; }
            else if ((b & 0xF0) == 0xE0)   { t->utf8_cp = b & 0x0F; t->utf8_rem = 2; }
            else if ((b & 0xF8) == 0xF0)   { t->utf8_cp = b & 0x07; t->utf8_rem = 3; }
        }
    }
}

static int spawn_user_pty(Term *t, int tty_idx) {
    struct winsize ws = {TERM_ROWS, TERM_COLS, LCD_W, LCD_H - BAR_H};
    int master_fd = -1;
    pid_t pid = forkpty(&master_fd, NULL, NULL, &ws);
    if (pid < 0) return -1;
    if (pid == 0) {
        struct passwd *pw = getpwnam(g_login_user);
        if (pw) {
            initgroups(pw->pw_name, pw->pw_gid);
            if (setgid(pw->pw_gid) != 0) _exit(1);
            if (setuid(pw->pw_uid) != 0) _exit(1);
            setenv("HOME", pw->pw_dir, 1);
            setenv("USER", pw->pw_name, 1);
            setenv("LOGNAME", pw->pw_name, 1);
            setenv("SHELL", "/bin/bash", 1);
            if (chdir(pw->pw_dir) != 0) { }
        }
        char tty_num[16];
        snprintf(tty_num, sizeof(tty_num), "%d", tty_idx + 1);
        setenv("TERM", "xterm-256color", 1);
        setenv("LCD_TTY", tty_num, 1);
        setenv("PROMPT_DIRTRIM", "2", 1);
        setenv("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", 1);
        execl("/bin/bash", "-bash", (char *)NULL);
        _exit(127);
    }
    int fl = fcntl(master_fd, F_GETFL, 0);
    fcntl(master_fd, F_SETFL, fl | O_NONBLOCK);
    t->master_fd = master_fd;
    t->shell_pid = pid;
    return 0;
}

void vt100_init(const char *login_user) {
    if (login_user && login_user[0]) {
        snprintf(g_login_user, sizeof(g_login_user), "%s", login_user);
    }
    init_palette();
    for (int i = 0; i < MAX_TTYS; i++) {
        memset(&g_terms[i], 0, sizeof(Term));
        g_terms[i].master_fd = -1;
        term_reset_state(&g_terms[i]);
        spawn_user_pty(&g_terms[i], i);
    }
}

void vt100_poll_ptys(void) {
    uint8_t buf[4096];
    fd_set rfds;
    FD_ZERO(&rfds);
    int maxfd = -1;

    pthread_mutex_lock(&g_mtx);
    for (int i = 0; i < MAX_TTYS; i++) {
        if (g_terms[i].master_fd < 0) {
            term_reset_state(&g_terms[i]);
            spawn_user_pty(&g_terms[i], i);
        } else {
            int st = 0;
            if (waitpid(g_terms[i].shell_pid, &st, WNOHANG) == g_terms[i].shell_pid) {
                close(g_terms[i].master_fd);
                g_terms[i].master_fd = -1;
                term_reset_state(&g_terms[i]);
                spawn_user_pty(&g_terms[i], i);
            }
        }
        if (g_terms[i].master_fd >= 0) {
            FD_SET(g_terms[i].master_fd, &rfds);
            if (g_terms[i].master_fd > maxfd) maxfd = g_terms[i].master_fd;
        }
    }
    pthread_mutex_unlock(&g_mtx);

    struct timeval tv = {0, 25000};
    if (maxfd < 0 || select(maxfd + 1, &rfds, NULL, NULL, &tv) <= 0) return;

    pthread_mutex_lock(&g_mtx);
    for (int i = 0; i < MAX_TTYS; i++) {
        int fd = g_terms[i].master_fd;
        if (fd >= 0 && FD_ISSET(fd, &rfds)) {
            ssize_t n = read(fd, buf, sizeof(buf));
            if (n > 0) term_feed_bytes(&g_terms[i], buf, (size_t)n);
            else if (n == 0 || (n < 0 && errno == EIO)) {
                int st = 0;
                waitpid(g_terms[i].shell_pid, &st, WNOHANG);
                close(fd);
                g_terms[i].master_fd = -1;
            }
        }
    }
    pthread_mutex_unlock(&g_mtx);
}

void vt100_send_key(int tty_idx, const char *seq) {
    if (tty_idx < 0 || tty_idx >= MAX_TTYS || !seq) return;
    pthread_mutex_lock(&g_mtx);
    int fd = g_terms[tty_idx].master_fd;
    pthread_mutex_unlock(&g_mtx);
    if (fd >= 0) {
        ssize_t w = write(fd, seq, strlen(seq));
        (void)w;
    }
}

void vt100_send_arrow(int tty_idx, int dir) {
    if (tty_idx < 0 || tty_idx >= MAX_TTYS || dir < 0 || dir > 3) return;
    static const char *norm_seq[4] = {"\x1b[A", "\x1b[B", "\x1b[C", "\x1b[D"};
    static const char *app_seq[4]  = {"\x1bOA", "\x1bOB", "\x1bOC", "\x1bOD"};
    int app = g_terms[tty_idx].app_cursor;
    vt100_send_key(tty_idx, app ? app_seq[dir] : norm_seq[dir]);
}

pid_t vt100_get_fg_program(int tty_idx, int *is_htop_out) {
    if (is_htop_out) *is_htop_out = 0;
    if (tty_idx < 0 || tty_idx >= MAX_TTYS) return 0;
    const Term *t = &g_terms[tty_idx];
    if (t->master_fd < 0 || t->shell_pid <= 0) return 0;
    pid_t fg = tcgetpgrp(t->master_fd);
    if (fg <= 0 || fg == t->shell_pid) return 0;

    if (is_htop_out) {
        char p[64], c[64];
        snprintf(p, sizeof(p), "/proc/%d/comm", (int)fg);
        FILE *f = fopen(p, "r");
        if (f) {
            if (fgets(c, sizeof(c), f) && strncmp(c, "htop", 4) == 0) *is_htop_out = 1;
            fclose(f);
        }
    }
    return fg;
}

void vt100_toggle_htop_or_kill(int tty_idx) {
    if (tty_idx < 0 || tty_idx >= MAX_TTYS) return;
    int is_htop = 0;
    pid_t fg = vt100_get_fg_program(tty_idx, &is_htop);
    if (fg > 0) {
        kill(-fg, SIGTERM);
        kill(fg, SIGTERM);
        usleep(80000);
        if (kill(fg, 0) == 0) {
            kill(-fg, SIGKILL);
            kill(fg, SIGKILL);
        }
        pthread_mutex_lock(&g_mtx);
        Term *t = &g_terms[tty_idx];
        if (t->in_alt) term_enter_alt(t, 0);
        t->cursor_vis = 1;
        t->app_cursor = 0;
        t->attr_rev = 0;
        t->cur_fg = t->def_fg;
        t->cur_bg = t->def_bg;
        pthread_mutex_unlock(&g_mtx);
        vt100_send_key(tty_idx, "\r");
    } else {
        vt100_send_key(tty_idx, "\x15htop\r");
    }
}

void vt100_render_cells(int tty_idx, uint16_t *fb, uint32_t frame_idx) {
    if (tty_idx < 0 || tty_idx >= MAX_TTYS) tty_idx = 0;
    const uint16_t col_green = rgb565_be(36, 224, 102);

    pthread_mutex_lock(&g_mtx);
    Term *t = &g_terms[tty_idx];
    for (int r = 0; r < TERM_ROWS; r++) {
        int py = TERM_Y0 + r * CELL_H;
        for (int c = 0; c < TERM_COLS; c++) {
            TermCell cell = t->grid[r][c];
            draw_glyph_6x10(fb, c * CELL_W, py, cell.ch, cell.fg, cell.bg);
        }
    }
    if (t->cursor_vis && ((frame_idx / 12U) % 2U == 0) &&
        t->cx >= 0 && t->cx < TERM_COLS && t->cy >= 0 && t->cy < TERM_ROWS) {
        TermCell cell = t->grid[t->cy][t->cx];
        draw_glyph_6x10(fb, t->cx * CELL_W, TERM_Y0 + t->cy * CELL_H, cell.ch, g_ansi_pal[0], col_green);
    }
    pthread_mutex_unlock(&g_mtx);
}

void vt100_shutdown(void) {
    pthread_mutex_lock(&g_mtx);
    for (int i = 0; i < MAX_TTYS; i++) {
        if (g_terms[i].master_fd >= 0) {
            close(g_terms[i].master_fd);
            g_terms[i].master_fd = -1;
        }
    }
    pthread_mutex_unlock(&g_mtx);
}
