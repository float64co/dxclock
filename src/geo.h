#ifndef GEO_H
#define GEO_H

#include "sgp4.h"

#define PI 3.14159265358979323846
#define DEG (PI / 180)
#define EARTH_R 6371.0

typedef struct {
    double lat, lon, alt;   /* degrees, degrees, km */
    double ecef[3];         /* km */
} Pos;

/* See geo.c for the full description of each function. */

/* wrap180 brings an angle into [-180, 180) degrees. */
double wrap180(double deg);
/* sat_position locates a satellite over the Earth; 0 on success. */
int sat_position(const Sat *s, double unixt, Pos *p);
/* look_angle gives azimuth, elevation and range from an observer. */
void look_angle(const Pos *p, double lat, double lon,
                double *az, double *el, double *range);
/* subsolar returns where the sun is overhead. */
void subsolar(double unixt, double *lat, double *lon);
/* next_pass finds the next pass within 48 h: 0 found, 1 stays up, -1 none. */
int next_pass(const Sat *s, double from, double lat, double lon,
              double *aos, double *los, double *maxel);
/* grid_to_latlon decodes a Maidenhead locator; 0 on success. */
int grid_to_latlon(const char *grid, double *lat, double *lon);

#endif
