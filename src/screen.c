#include "screen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

static struct termios saved;
static int raw;

void screen_free(Screen *s)
{
    free(s->cur);
    free(s->old);
    s->cur = s->old = NULL;
}

int screen_resize(Screen *s, int w, int h)
{
    screen_free(s);
    s->w = w;
    s->h = h;
    s->cur = calloc((size_t)w * h, sizeof(Cell));
    s->old = calloc((size_t)w * h, sizeof(Cell));
    return s->cur && s->old ? 0 : -1;
}

void screen_put(Screen *s, int x, int y, uint32_t ch, uint32_t fg, uint32_t bg)
{
    if (x >= 0 && y >= 0 && x < s->w && y < s->h)
        s->cur[y * s->w + x] = (Cell){ch, fg, bg};
}

void screen_text(Screen *s, int x, int y, const char *str, uint32_t fg, long bg)
{
    for (; *str; str++, x++) {
        if (x < 0 || y < 0 || x >= s->w || y >= s->h)
            continue;
        Cell *c = &s->cur[y * s->w + x];
        uint32_t under = c->ch == 0x2580 ? c->fg : c->bg; /* half block */
        *c = (Cell){(unsigned char)*str, fg, bg < 0 ? under : (uint32_t)bg};
    }
}

static void utf8(uint32_t c)
{
    if (c < 0x80) {
        putchar(c);
    } else if (c < 0x800) {
        putchar(0xC0 | c >> 6);
        putchar(0x80 | (c & 63));
    } else {
        putchar(0xE0 | c >> 12);
        putchar(0x80 | (c >> 6 & 63));
        putchar(0x80 | (c & 63));
    }
}

/* nearest entry in the xterm 6x6x6 cube or grey ramp */
static int to256(uint32_t c)
{
    int r = c >> 16 & 255, g = c >> 8 & 255, b = c & 255;
    int q[3] = {r, g, b}, v[3], idx = 16, cube = 0, grey = 0;
    for (int i = 0; i < 3; i++) {
        int k = q[i] < 48 ? 0 : q[i] < 115 ? 1 : (q[i] - 35) / 40;
        v[i] = k ? 55 + 40 * k : 0;
        idx += k * (i == 0 ? 36 : i == 1 ? 6 : 1);
        cube += (q[i] - v[i]) * (q[i] - v[i]);
    }
    int m = (r + g + b) / 3;
    int gi = m < 8 ? 0 : m > 238 ? 23 : (m - 3) / 10;
    int gv = 8 + 10 * gi;
    for (int i = 0; i < 3; i++)
        grey += (q[i] - gv) * (q[i] - gv);
    return grey < cube ? 232 + gi : idx;
}

static void color(const Screen *s, int layer, uint32_t c)
{
    if (s->color256)
        printf("\033[%d;5;%dm", layer, to256(c));
    else
        printf("\033[%d;2;%u;%u;%um", layer, c >> 16 & 255, c >> 8 & 255, c & 255);
}

static void emit(const Screen *s, const Cell *c, long *fg, long *bg)
{
    if ((long)c->fg != *fg)
        color(s, 38, *fg = c->fg);
    if ((long)c->bg != *bg)
        color(s, 48, *bg = c->bg);
    utf8(c->ch ? c->ch : ' ');
}

void screen_flush(Screen *s)
{
    long fg = -1, bg = -1;
    int cx = -1, cy = -1;
    for (int y = 0; y < s->h; y++) {
        for (int x = 0; x < s->w; x++) {
            int i = y * s->w + x;
            if (!memcmp(&s->cur[i], &s->old[i], sizeof(Cell)))
                continue;
            if (x != cx || y != cy)
                printf("\033[%d;%dH", y + 1, x + 1);
            emit(s, &s->cur[i], &fg, &bg);
            s->old[i] = s->cur[i];
            cx = x + 1;
            cy = y;
        }
    }
    fflush(stdout);
}

void screen_dump(Screen *s)
{
    for (int y = 0; y < s->h; y++) {
        long fg = -1, bg = -1;
        for (int x = 0; x < s->w; x++)
            emit(s, &s->cur[y * s->w + x], &fg, &bg);
        printf("\033[0m\n");
    }
}

void term_init(void)
{
    if (tcgetattr(STDIN_FILENO, &saved))
        return;
    struct termios t = saved;
    t.c_lflag &= ~(ICANON | ECHO);
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &t);
    raw = 1;
    fputs("\033[?1049h\033[?25l\033[?7l\033[2J", stdout);
}

void term_restore(void)
{
    if (!raw)
        return;
    raw = 0;
    fputs("\033[0m\033[?7h\033[?25h\033[?1049l", stdout);
    fflush(stdout);
    tcsetattr(STDIN_FILENO, TCSANOW, &saved);
}

void term_size(int *w, int *h)
{
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) || !ws.ws_col || !ws.ws_row) {
        *w = 80;
        *h = 24;
    } else {
        *w = ws.ws_col;
        *h = ws.ws_row;
    }
}
