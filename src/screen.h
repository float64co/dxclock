/* screen.h declares the terminal screen: a grid of coloured cells, raw
 * keyboard input and the full-screen mode. The functions are described fully
 * in screen.c.
 */
#ifndef SCREEN_H
#define SCREEN_H

#include <stdint.h>

#define BAR_BG 0x0b1018     /* background of the panel and lists */

/* Keys that are not plain bytes, as returned by term_key. */
enum {
    KEY_NONE, KEY_ESC = 27, KEY_UP = 256, KEY_DOWN, KEY_LEFT, KEY_RIGHT,
    KEY_HOME, KEY_END, KEY_PAGE_UP, KEY_PAGE_DOWN
};

/* Cell is one character position on the screen. */
typedef struct {
    uint32_t ch, fg, bg;    /* code point, 0xRRGGBB */
} Cell;

/* Screen holds the frame being drawn, cur, and the one on the terminal, old.
 * color256 selects the 256-colour palette.
 */
typedef struct {
    int w, h, color256;
    Cell *cur, *old;
} Screen;

/* screen_free releases the buffers. */
void screen_free(Screen *s);
/* screen_resize allocates a blank w by h screen; 0 on success. */
int screen_resize(Screen *s, int w, int h);
/* screen_put sets one cell. */
void screen_put(Screen *s, int x, int y, uint32_t ch, uint32_t fg, uint32_t bg);
/* screen_fill_row fills a row with one character. */
void screen_fill_row(Screen *s, int y, uint32_t ch, uint32_t fg, uint32_t bg);
/* screen_text draws UTF-8 text; a negative bg keeps the background. */
void screen_text(Screen *s, int x, int y, const char *str, uint32_t fg, long bg);
/* screen_flush writes the changed cells. */
void screen_flush(Screen *s);
/* screen_dump writes the whole frame as lines, for -1. */
void screen_dump(Screen *s);

/* term_init enters full-screen mode. */
void term_init(void);
/* term_restore leaves full-screen mode. */
void term_restore(void);
/* term_key decodes the next key from raw input. */
int term_key(const char *buf, int len, int *pos);
/* term_size reports the terminal dimensions. */
void term_size(int *w, int *h);

#endif
