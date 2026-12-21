#ifndef PANEL_H
#define PANEL_H

#include "screen.h"
#include "sgp4.h"

/* The side panel about one satellite. See panel.c for the full description of
 * each function. */

/* panel_open shows the panel. */
void panel_open(void);
/* panel_is_open reports whether the panel is showing. */
int panel_is_open(void);
/* panel_key handles closing and scrolling; 1 if the key was used. */
int panel_key(int key);
/* panel_draw draws the panel down the right of the top height rows. */
void panel_draw(Screen *s, int height, const Sat *sat, double t,
                double lat, double lon, int rank, int total);

#endif
