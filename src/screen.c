/* screen.c draws to the terminal with ANSI escape sequences and reads keys
 * from it, without any curses library.
 */
#include "screen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

/* saved is the terminal mode to restore, and raw is set while term_init() is
 * in effect.
 */
static struct termios saved;
static int raw;

/* screen_free releases the cell buffers. */
void screen_free(Screen *s)
{
    free(s->cur);
    free(s->old);
    s->cur = s->old = NULL;
}

/* screen_resize allocates blank buffers for a w by h screen, discarding the
 * old contents. It returns -1 if out of memory. The caller should clear the
 * terminal, since blank cells are not redrawn.
 */
int screen_resize(Screen *s, int w, int h)
{
    screen_free(s);
    s->w = w;
    s->h = h;
    s->cur = calloc((size_t)w * h, sizeof(Cell));
    s->old = calloc((size_t)w * h, sizeof(Cell));
    return s->cur && s->old ? 0 : -1;
}

/* screen_put sets one cell. Positions off the screen are ignored. */
void screen_put(Screen *s, int x, int y, uint32_t ch, uint32_t fg, uint32_t bg)
{
    if (x >= 0 && y >= 0 && x < s->w && y < s->h)
        s->cur[y * s->w + x] = (Cell){ch, fg, bg};
}

/* screen_fill_row sets every cell of row y to the character ch. */
void screen_fill_row(Screen *s, int y, uint32_t ch, uint32_t fg, uint32_t bg)
{
    for (int x = 0; x < s->w; x++)
        screen_put(s, x, y, ch, fg, bg);
}

/* next_char decodes the UTF-8 character at *str and advances past it.
 * Anything that cannot be shown safely, including control codes, becomes '?',
 * so that text from outside cannot smuggle escape sequences to the terminal.
 */
static uint32_t next_char(const char **str)
{
    const unsigned char *p = (const unsigned char *)*str;
    int extra = p[0] >= 0xf0 ? 3 : p[0] >= 0xe0 ? 2 : p[0] >= 0xc0 ? 1 : 0;
    uint32_t c = extra ? p[0] & (0x3f >> extra) : p[0];
    int i = 1;
    for (; i <= extra && (p[i] & 0xc0) == 0x80; i++)
        c = c << 6 | (p[i] & 0x3f);
    *str += i;
    /* bad UTF-8, control codes, and anything utf8() cannot write */
    if (i <= extra || (!extra && c >= 0x80) || c < 0x20 ||
        (c >= 0x7f && c < 0xa0) || c > 0xffff)
        return '?';
    return c;
}

/* screen_text writes a UTF-8 string starting at (x, y), clipped to the
 * screen, one cell per character (double-width characters are not supported).
 * A negative bg keeps the colour already under the text.
 */
void screen_text(Screen *s, int x, int y, const char *str, uint32_t fg, long bg)
{
    for (; *str; x++) {
        uint32_t ch = next_char(&str);
        if (x < 0 || y < 0 || x >= s->w || y >= s->h)
            continue;
        Cell *c = &s->cur[y * s->w + x];
        uint32_t under = c->ch == 0x2580 ? c->fg : c->bg; /* half block */
        *c = (Cell){ch, fg, bg < 0 ? under : (uint32_t)bg};
    }
}

/* utf8 writes the code point c, which must be below 0x10000, to stdout. */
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

/* to256 returns the nearest xterm 256-colour index to an 0xRRGGBB colour,
 * choosing between the 6x6x6 colour cube and the grey ramp.
 */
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

/* color writes the escape sequence selecting colour c. A layer of 38 sets the
 * foreground and 48 the background.
 */
static void color(const Screen *s, int layer, uint32_t c)
{
    if (s->color256)
        printf("\033[%d;5;%dm", layer, to256(c));
    else
        printf("\033[%d;2;%u;%u;%um", layer, c >> 16 & 255, c >> 8 & 255, c & 255);
}

/* emit writes one cell, sending colour changes only when they differ from *fg
 * and *bg, which it updates.
 */
static void emit(const Screen *s, const Cell *c, long *fg, long *bg)
{
    if ((long)c->fg != *fg)
        color(s, 38, *fg = c->fg);
    if ((long)c->bg != *bg)
        color(s, 48, *bg = c->bg);
    utf8(c->ch ? c->ch : ' ');
}

/* screen_flush sends the terminal only the cells changed since the last
 * flush, which avoids flicker and keeps output small.
 */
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

/* screen_dump writes the whole frame as lines of text, without cursor
 * movement, for -1.
 */
void screen_dump(Screen *s)
{
    for (int y = 0; y < s->h; y++) {
        long fg = -1, bg = -1;
        for (int x = 0; x < s->w; x++)
            emit(s, &s->cur[y * s->w + x], &fg, &bg);
        printf("\033[0m\n");
    }
}

/* term_init puts the terminal into unbuffered, silent input and switches to
 * the alternate screen with the cursor hidden and line wrap off.
 */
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

/* term_restore undoes term_init. It is safe to call more than once. */
void term_restore(void)
{
    if (!raw)
        return;
    raw = 0;
    fputs("\033[0m\033[?7h\033[?25h\033[?1049l", stdout);
    fflush(stdout);
    tcsetattr(STDIN_FILENO, TCSANOW, &saved);
}

/* term_key returns the key starting at buf[*pos] and advances *pos past it.
 * Plain keys are their byte value. Arrow and paging keys arrive as ESC
 * sequences and become KEY_ values; an ESC on its own is KEY_ESC. Sequences
 * we do not use are swallowed whole and give KEY_NONE, so that their letters
 * are not taken for commands.
 */
int term_key(const char *buf, int len, int *pos)
{
    int i = (*pos)++;
    if (buf[i] != 27)
        return (unsigned char)buf[i];
    if (*pos >= len || buf[*pos] == 27)
        return KEY_ESC;
    if (buf[*pos] != '[' && buf[*pos] != 'O') {
        ++*pos; /* Alt with another key */
        return KEY_NONE;
    }
    int number = 0, extra = 0;
    for (++*pos; *pos < len; ++*pos) {
        char c = buf[*pos];
        if (c >= '0' && c <= '9')
            number = extra ? number : number * 10 + c - '0';
        else if (c == ';')
            extra = 1;
        else if (c != '[') /* the Linux console sends ESC [ [ A for F1 */
            break;
    }
    if (*pos >= len)
        return KEY_NONE;
    switch (buf[(*pos)++]) {
    case 'A': return KEY_UP;
    case 'B': return KEY_DOWN;
    case 'C': return KEY_RIGHT;
    case 'D': return KEY_LEFT;
    case 'H': return KEY_HOME;
    case 'F': return KEY_END;
    case '~':
        return number == 1 || number == 7 ? KEY_HOME
             : number == 4 || number == 8 ? KEY_END
             : number == 5 ? KEY_PAGE_UP
             : number == 6 ? KEY_PAGE_DOWN : KEY_NONE;
    }
    return KEY_NONE;
}

/* term_size reports the terminal size, or 80x24 if it cannot be found. */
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
