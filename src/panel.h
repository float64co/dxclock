/* panel.h declares the side panel about one satellite. The functions are
 * described fully in panel.c.
 */
#ifndef PANEL_H
#define PANEL_H

#include "screen.h"
#include "sgp4.h"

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
