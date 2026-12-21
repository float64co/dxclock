/* clocks.h declares the row of city clocks and its editor. The functions are
 * described fully in clocks.c.
 */
#ifndef CLOCKS_H
#define CLOCKS_H

#include "screen.h"

#include <stddef.h>

/* set_tz selects the time zone used by localtime_r. */
void set_tz(const char *tz);
/* squash reduces text to lower-case letters and digits, for searching. */
void squash(char *out, size_t n, const char *text);
/* clocks_zone_exists reports whether a time zone is known. */
int clocks_zone_exists(const char *tz);
/* clocks_add adds a clock given on the command line; -1 if the row is full. */
int clocks_add(const char *label, const char *tz);
/* clocks_load restores the saved layout. */
void clocks_load(void);
/* clocks_draw draws the key help line and the clocks, from row y. */
void clocks_draw(Screen *s, int y, double t);
/* clocks_edit_start enters the editor. */
void clocks_edit_start(int width, double t);
/* clocks_editing reports whether the editor has the keyboard. */
int clocks_editing(void);
/* clocks_picking reports whether the city list is open. */
int clocks_picking(void);
/* clocks_key passes a key press to the editor. */
void clocks_key(int key, int width, double t);
/* clocks_draw_picker draws the city list over the whole screen. */
void clocks_draw_picker(Screen *s, double t);

#endif
