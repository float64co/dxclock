/* geo.c turns orbit positions into places on the Earth and directions from
 * an observer, and finds passes, the sun and grid squares.
 */
#include "geo.h"

#include <ctype.h>
#include <math.h>
#include <string.h>

/* WGS_A and WGS_E2 are the WGS-84 equatorial radius in km and eccentricity
 * squared.
 */
#define WGS_A 6378.137
#define WGS_E2 0.00669437999014

/* wrap180 brings an angle in degrees into the range [-180, 180). */
double wrap180(double d)
{
    d = fmod(d + 180, 360);
    return d < 0 ? d + 180 : d - 180;
}

/* gmst returns the Greenwich mean sidereal time in radians: how far the Earth
 * has turned relative to the stars.
 */
static double gmst(double unixt)
{
    double d = unixt / 86400.0 + 2440587.5 - 2451545.0;
    return fmod(280.46061837 + 360.98564736629 * d, 360) * DEG;
}

/* sat_position finds where satellite s is at Unix time unixt. SGP4 works in
 * an inertial frame, so the result is rotated by sidereal time into
 * Earth-fixed coordinates, then converted to WGS-84 latitude, longitude and
 * altitude by iteration.
 *
 * It returns -1 if the orbit cannot be propagated, for example after decay.
 */
int sat_position(const Sat *s, double unixt, Pos *p)
{
    double r[3];
    if (sat_propagate(s, (unixt - s->epoch) / 60, r))
        return -1;
    double g = gmst(unixt);
    double x = r[0] * cos(g) + r[1] * sin(g);
    double y = -r[0] * sin(g) + r[1] * cos(g);
    double z = r[2], h = hypot(x, y);

    double lat = atan2(z, h), n = WGS_A;
    for (int i = 0; i < 5; i++) {
        n = WGS_A / sqrt(1 - WGS_E2 * sin(lat) * sin(lat));
        lat = atan2(z + n * WGS_E2 * sin(lat), h);
    }
    p->lat = lat / DEG;
    p->lon = atan2(y, x) / DEG;
    p->alt = fabs(lat) < 80 * DEG ? h / cos(lat) - n
                                  : z / sin(lat) - n * (1 - WGS_E2);
    if (!isfinite(p->lat) || !isfinite(p->lon) || !isfinite(p->alt))
        return -1; /* nonsense elements */
    p->ecef[0] = x;
    p->ecef[1] = y;
    p->ecef[2] = z;
    return 0;
}

/* look_angle gives the direction and distance to p from an observer at sea
 * level: azimuth in degrees clockwise from north, elevation in degrees above
 * the horizon (negative if below) and slant range in kilometres.
 */
void look_angle(const Pos *p, double lat, double lon,
                double *az, double *el, double *range)
{
    double sl = sin(lat * DEG), cl = cos(lat * DEG);
    double so = sin(lon * DEG), co = cos(lon * DEG);
    double n = WGS_A / sqrt(1 - WGS_E2 * sl * sl);
    double dx = p->ecef[0] - n * cl * co;
    double dy = p->ecef[1] - n * cl * so;
    double dz = p->ecef[2] - n * (1 - WGS_E2) * sl;
    double south = sl * co * dx + sl * so * dy - cl * dz;
    double east = -so * dx + co * dy;
    double up = cl * co * dx + cl * so * dy + sl * dz;
    double rg = sqrt(dx * dx + dy * dy + dz * dz);
    *el = asin(up / rg) / DEG;
    *az = fmod(atan2(east, -south) / DEG + 360, 360);
    *range = rg;
}

/* subsolar returns the point where the sun is overhead at Unix time unixt,
 * using the Astronomical Almanac's low-precision formulae, good to about 0.01
 * degrees.
 */
void subsolar(double unixt, double *lat, double *lon)
{
    double d = unixt / 86400.0 + 2440587.5 - 2451545.0;
    double g = (357.529 + 0.98560028 * d) * DEG;
    double l = (280.459 + 0.98564736 * d) * DEG +
               (1.915 * sin(g) + 0.020 * sin(2 * g)) * DEG;
    double e = (23.439 - 0.00000036 * d) * DEG;
    double ra = atan2(cos(e) * sin(l), cos(l));
    *lat = asin(sin(e) * sin(l)) / DEG;
    *lon = wrap180((ra - gmst(unixt)) / DEG);
}

/* elevation sets *el to the elevation of s seen from lat, lon at time t. It
 * returns -1 if the position cannot be computed.
 */
static int elevation(const Sat *s, double t, double lat, double lon, double *el)
{
    Pos p;
    double az, rg;
    if (sat_position(s, t, &p))
        return -1;
    look_angle(&p, lat, lon, &az, el, &rg);
    return 0;
}

/* horizon_crossing finds by bisection the moment between lo and hi when the
 * satellite rises or sets. The two times must lie on opposite sides of the
 * horizon.
 */
static double horizon_crossing(const Sat *s, double lo, double hi,
                               double lat, double lon)
{
    double a, b;
    if (elevation(s, lo, lat, lon, &a))
        return lo;
    for (int i = 0; i < 20; i++) {
        double mid = (lo + hi) / 2;
        if (elevation(s, mid, lat, lon, &b))
            break;
        if ((b > 0) == (a > 0))
            lo = mid;
        else
            hi = mid;
    }
    return (lo + hi) / 2;
}

/* peak_elevation finds by ternary search the highest elevation between lo and
 * hi, which must bracket a single peak.
 */
static double peak_elevation(const Sat *s, double lo, double hi,
                             double lat, double lon)
{
    for (int i = 0; i < 30; i++) {
        double a = lo + (hi - lo) / 3, b = hi - (hi - lo) / 3, ea, eb;
        if (elevation(s, a, lat, lon, &ea) || elevation(s, b, lat, lon, &eb))
            break;
        if (ea < eb)
            lo = a;
        else
            hi = b;
    }
    double el = -90;
    elevation(s, (lo + hi) / 2, lat, lon, &el);
    return el;
}

/* next_pass looks up to 48 hours ahead from time from for the next pass of s
 * over lat, lon. If a pass is already in progress it describes that one, with
 * *aos set to from.
 *
 * It returns 0 and sets *aos (rise time), *los (set time) and *maxel (peak
 * elevation in degrees). It returns 1 if the satellite is above the horizon
 * at the end of the search without having set, as a geostationary one is, and
 * -1 if it never rises or cannot be propagated.
 *
 * The search steps 30 seconds at a time, so a grazing pass shorter than that
 * may be missed.
 */
int next_pass(const Sat *s, double from, double lat, double lon,
              double *aos, double *los, double *maxel)
{
    const double step = 30;
    double el, prev;
    if (elevation(s, from, lat, lon, &prev))
        return -1;
    int in = prev > 0;
    *aos = from;
    double best = from; /* time of the highest sample */
    *maxel = in ? prev : -90;
    for (double t = from + step; t < from + 48 * 3600; t += step) {
        if (elevation(s, t, lat, lon, &el))
            return -1;
        if (!in && el > 0) {
            in = 1;
            *aos = horizon_crossing(s, t - step, t, lat, lon);
        }
        if (in && el > *maxel) {
            *maxel = el;
            best = t;
        }
        if (in && el <= 0) {
            *los = horizon_crossing(s, t - step, t, lat, lon);
            /* the true peak lies within one step of the best sample */
            double peak = peak_elevation(s, fmax(best - step, *aos),
                                         fmin(best + step, *los), lat, lon);
            *maxel = fmax(*maxel, peak);
            return 0;
        }
    }
    return in ? 1 : -1;
}

/* grid_to_latlon converts a 4 or 6 character Maidenhead locator, such as IO83
 * or IO83vl, to the latitude and longitude of the centre of that square. It
 * returns -1 if the locator is malformed.
 */
int grid_to_latlon(const char *g, double *lat, double *lon)
{
    size_t n = strlen(g);
    if (n != 4 && n != 6)
        return -1;
    int a = toupper((unsigned char)g[0]) - 'A', b = toupper((unsigned char)g[1]) - 'A';
    int c = g[2] - '0', d = g[3] - '0';
    if (a < 0 || a > 17 || b < 0 || b > 17 || c < 0 || c > 9 || d < 0 || d > 9)
        return -1;
    double x = -180 + a * 20 + c * 2, y = -90 + b * 10 + d;
    if (n == 6) {
        int e = toupper((unsigned char)g[4]) - 'A', f = toupper((unsigned char)g[5]) - 'A';
        if (e < 0 || e > 23 || f < 0 || f > 23)
            return -1;
        x += (e + 0.5) / 12;
        y += (f + 0.5) / 24;
    } else {
        x += 1;
        y += 0.5;
    }
    *lat = y;
    *lon = x;
    return 0;
}
