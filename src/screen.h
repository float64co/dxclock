#ifndef SCREEN_H
#define SCREEN_H

#include <stdint.h>

typedef struct {
    uint32_t ch, fg, bg;    /* code point, 0xRRGGBB */
} Cell;

typedef struct {
    int w, h, color256;
    Cell *cur, *old;
} Screen;

void screen_free(Screen *s);
int screen_resize(Screen *s, int w, int h);
void screen_put(Screen *s, int x, int y, uint32_t ch, uint32_t fg, uint32_t bg);
/* Draw ASCII text; a negative bg keeps the background already there. */
void screen_text(Screen *s, int x, int y, const char *str, uint32_t fg, long bg);
/* Write changed cells. */
void screen_flush(Screen *s);
/* Write the whole frame as plain lines (for --once). */
void screen_dump(Screen *s);

void term_init(void);
void term_restore(void);
void term_size(int *w, int *h);

#endif
