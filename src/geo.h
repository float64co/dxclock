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

double wrap180(double deg);
int sat_position(const Sat *s, double unixt, Pos *p);
void look_angle(const Pos *p, double lat, double lon,
                double *az, double *el, double *range);
void subsolar(double unixt, double *lat, double *lon);
/* Next pass above the horizon within 48 h. Returns 0 if found. */
int next_pass(const Sat *s, double from, double lat, double lon,
              double *aos, double *los, double *maxel);
int grid_to_latlon(const char *grid, double *lat, double *lon);

#endif
