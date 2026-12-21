/* The side panel: everything known about the selected satellite. */
#include "panel.h"
#include "freq.h"
#include "geo.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

/* WIDTH is the panel's width in columns. MAX_LINES and LINE_LEN bound its
 * text, PASSES is how many passes are listed, FG and BG are white on black,
 * LIGHT_KM_S is the speed of light and SGP4_RE the unit of Sat.ao in km.
 */
#define WIDTH 62
#define MAX_LINES 400
#define LINE_LEN 128
#define PASSES 5
#define FG 0xffffff
#define BG 0x000000
#define LIGHT_KM_S 299792.458
#define SGP4_RE 6378.135    /* the unit of Sat.ao */

/* visible is set while the panel is open. scroll is the first line shown and
 * page how many fit.
 */
static int visible, scroll, page = 10;
/* lines is the panel's text, rebuilt for every frame; nlines of it are used.
 */
static char lines[MAX_LINES][LINE_LEN];
static int nlines;

/* Pass is one predicted pass: rise and set times, peak elevation and the
 * azimuths at each end.
 */
typedef struct {
    double aos, los, maxel, az_aos, az_los;
} Pass;

/* cache holds the predicted passes for one satellite and observer. */
static struct {
    int catnum, count, always_up;
    double computed, lat, lon, epoch;
    Pass pass[PASSES];
} cache = {.catnum = -1};

/* panel_open shows the panel, scrolled to the top. */
void panel_open(void)
{
    visible = 1;
    scroll = 0;
}

/* panel_is_open reports whether the panel is showing. */
int panel_is_open(void)
{
    return visible;
}

/* panel_key closes the panel on Enter, Esc or Backspace and scrolls it with PgUp,
 * PgDn, Home and End. It returns 0 for any other key, or if the panel is
 * closed, so that the caller can act on it.
 */
int panel_key(int key)
{
    if (!visible)
        return 0;
    switch (key) {
    case '\r': case '\n': case KEY_ESC: case 127: case '\b': visible = 0; break;
    case KEY_PAGE_UP:   scroll -= page; break;
    case KEY_PAGE_DOWN: scroll += page; break;
    case KEY_HOME:      scroll = 0; break;
    case KEY_END:       scroll = MAX_LINES; break; /* clamped when drawn */
    default: return 0;
    }
    return 1;
}

/* add appends a formatted line to the panel text. */
static void add(const char *format, ...)
{
    if (nlines >= MAX_LINES)
        return;
    va_list args;
    va_start(args, format);
    vsnprintf(lines[nlines++], LINE_LEN, format, args);
    va_end(args);
}

/* compass names the nearest of the eight points to an azimuth. */
static const char *compass(double az)
{
    static const char *const points[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
    return points[(int)((az + 22.5) / 45) % 8];
}

/* stamp formats a Unix time as a UTC day and time. */
static void stamp(char *out, size_t n, double t)
{
    time_t tt = (time_t)t;
    struct tm tm;
    gmtime_r(&tt, &tm);
    strftime(out, n, "%a %H:%M:%S", &tm);
}

/* azimuth_at returns the direction of the satellite from lat, lon at time t,
 * or 0 if its position cannot be computed.
 */
static double azimuth_at(const Sat *s, double t, double lat, double lon)
{
    Pos p;
    double az, el, range;
    if (sat_position(s, t, &p))
        return 0;
    look_angle(&p, lat, lon, &az, &el, &range);
    return az;
}

/* predict fills the cache with the next few passes from time t. It does
 * nothing while the cached list still starts with the next pass of the same
 * elements and observer, as the search is too slow to repeat for every frame.
 */
static void predict(const Sat *s, double t, double lat, double lon)
{
    if (cache.catnum == s->catnum && cache.epoch == s->epoch && cache.lat == lat && cache.lon == lon &&
        t >= cache.computed &&
        (cache.count ? t <= cache.pass[0].los : t < cache.computed + 3600))
        return;
    cache.catnum = s->catnum;
    cache.epoch = s->epoch;
    cache.lat = lat;
    cache.lon = lon;
    cache.computed = t;
    cache.count = cache.always_up = 0;
    for (double from = t; cache.count < PASSES;) {
        Pass *p = &cache.pass[cache.count];
        int result = next_pass(s, from, lat, lon, &p->aos, &p->los, &p->maxel);
        if (result) {
            cache.always_up = result > 0 && !cache.count;
            break;
        }
        p->az_aos = azimuth_at(s, p->aos, lat, lon);
        p->az_los = azimuth_at(s, p->los, lat, lon);
        cache.count++;
        from = p->los + 60;
    }
}

/* in_sunlight reports whether a satellite at p is lit at time t, treating the
 * Earth's shadow as a cylinder pointing away from the sun.
 */
static int in_sunlight(const Pos *p, double t)
{
    double slat, slon;
    subsolar(t, &slat, &slon);
    double sun[3] = {cos(slat * DEG) * cos(slon * DEG),
                     cos(slat * DEG) * sin(slon * DEG), sin(slat * DEG)};
    double along = 0, r2 = 0;
    for (int i = 0; i < 3; i++) {
        along += p->ecef[i] * sun[i];
        r2 += p->ecef[i] * p->ecef[i];
    }
    return along > 0 || r2 - along * along > EARTH_R * EARTH_R;
}

/* orbit_speed returns the satellite's speed in km/s in the inertial frame,
 * from two positions a second apart.
 */
static double orbit_speed(const Sat *s, double t)
{
    double a[3], b[3], minutes = (t - s->epoch) / 60;
    if (sat_propagate(s, minutes - 0.5 / 60, a) || sat_propagate(s, minutes + 0.5 / 60, b))
        return 0;
    return hypot(hypot(b[0] - a[0], b[1] - a[1]), b[2] - a[2]);
}

/* range_rate returns how fast the satellite is moving away from the observer,
 * in km/s; negative while it approaches. This is what causes Doppler shift.
 */
static double range_rate(const Sat *s, double t, double lat, double lon)
{
    Pos a, b;
    double az, el, before, after;
    if (sat_position(s, t - 0.5, &a) || sat_position(s, t + 0.5, &b))
        return 0;
    look_angle(&a, lat, lon, &az, &el, &before);
    look_angle(&b, lat, lon, &az, &el, &after);
    return after - before;
}

/* add_band appends one direction of a radio link, in MHz, if it has one. */
static void add_band(const char *label, double lo, double hi)
{
    if (lo <= 0)
        return;
    if (hi > lo)
        add("    %s %.3f - %.3f MHz", label, lo / 1e6, hi / 1e6);
    else
        add("    %s %.3f MHz", label, lo / 1e6);
}

/* add_radio lists every active transmitter, followed by the frequencies of the
 * main link corrected for Doppler shift when the satellite is up. For a
 * passband the correction is given at its centre.
 */
static void add_radio(const Sat *sat, double rate, int up)
{
    add("");
    add("TRANSMITTERS  (SatNOGS DB)");
    int n = 0;
    for (const Freq *f; (f = freq_nth(sat->catnum, n)); n++) {
        add("  %s", f->desc[0] ? f->desc : "(no description)");
        add_band("up", f->up_lo, f->up_hi);
        add_band("dn", f->down_lo, f->down_hi);
        char baud[24] = "";
        if (f->baud > 0)
            snprintf(baud, sizeof baud, "  %.0f baud", f->baud);
        add("    %s%s%s%s%s", f->mode, baud, f->invert ? "  inverting" : "",
            f->tone[0] ? "  CTCSS " : "", f->tone);
    }
    if (!n)
        add("  none listed");

    const Freq *f = freq_find(sat->catnum);
    if (!f)
        return;
    add("");
    add("DOPPLER, MAIN LINK");
    if (!up) {
        add("  below the horizon");
        return;
    }
    double shift = rate / LIGHT_KM_S;
    if (f->up_lo > 0) {
        double mid = f->up_hi > f->up_lo ? (f->up_lo + f->up_hi) / 2 : f->up_lo;
        add("  transmit on  %.4f MHz  (%+.1f kHz)", mid * (1 + shift) / 1e6,
            mid * shift / 1e3);
    }
    if (f->down_lo > 0) {
        double mid = f->down_hi > f->down_lo ? (f->down_lo + f->down_hi) / 2 : f->down_lo;
        add("  listen on    %.4f MHz  (%+.1f kHz)", mid * (1 - shift) / 1e6,
            -mid * shift / 1e3);
    }
}

/* compose writes the whole panel text for sat at time t, seen from lat, lon.
 * rank is its place in the nearest-first order, of total.
 */
static void compose(const Sat *sat, double t, double lat, double lon,
                    int rank, int total)
{
    nlines = 0;
    add("%s", sat->name);
    add("Catalog number  %d", sat->catnum);

    Pos p, later;
    double az = 0, el = -90, range = 0, rate = 0;
    add("");
    add("POSITION");
    if (sat_position(sat, t, &p)) {
        add("  cannot be computed (decayed?)");
    } else {
        look_angle(&p, lat, lon, &az, &el, &range);
        rate = range_rate(sat, t, lat, lon);
        double north = !sat_position(sat, t + 1, &later) && later.lat > p.lat;
        add("  Latitude      %.2f %c", fabs(p.lat), p.lat < 0 ? 'S' : 'N');
        add("  Longitude     %.2f %c", fabs(p.lon), p.lon < 0 ? 'W' : 'E');
        add("  Altitude      %.0f km", p.alt);
        add("  Speed         %.2f km/s, %s", orbit_speed(sat, t),
            north ? "northbound" : "southbound");
        add("  Sunlight      %s", in_sunlight(&p, t) ? "in sunlight" : "in eclipse");
        double half = acos(fmin(1, EARTH_R / (EARTH_R + p.alt)));
        add("  Footprint     %.0f km across", 2 * EARTH_R * half);

        add("");
        add("FROM YOU  (%.2f, %.2f)", lat, lon);
        add("  Azimuth       %.0f deg %s", az, compass(az));
        add("  Elevation     %.0f deg%s", el, el > 0 ? "  VISIBLE" : "");
        add("  Slant range   %.0f km", range);
        add("  Range rate    %+.2f km/s", rate);
        if (total)
            add("  Nearest       #%d of %d", rank, total);
    }

    add("");
    add("PASSES  (UTC, next %d)", PASSES);
    predict(sat, t, lat, lon);
    if (!cache.count)
        add(cache.always_up ? "  above the horizon for 48h+" : "  none in 48h");
    for (int i = 0; i < cache.count; i++) {
        const Pass *q = &cache.pass[i];
        char rise[24], set[24];
        int length = (int)(q->los - q->aos);
        stamp(rise, sizeof rise, q->aos);
        stamp(set, sizeof set, q->los);
        int now = i == 0 && q->aos <= t;
        if (now) /* count down instead of showing the pass length */
            length = (int)(q->los - t);
        add("  %s %s  max %.0f deg", now ? "Now up" : "AOS   ", now ? "" : rise,
            q->maxel);
        add("    LOS %s  %dm%02ds%s  %s > %s", set, length / 60, length % 60,
            now ? " left" : "", compass(q->az_aos), compass(q->az_los));
    }

    add_radio(sat, rate, el > 0);

    double a = sat->ao * SGP4_RE;
    char when[24];
    stamp(when, sizeof when, sat->epoch);
    add("");
    add("ORBIT");
    add("  Period        %.1f min", 2 * PI / sat->n);
    add("  Inclination   %.2f deg", sat->incl / DEG);
    add("  Eccentricity  %.7f", sat->ecc);
    add("  Apogee        %.0f km", a * (1 + sat->ecc) - SGP4_RE);
    add("  Perigee       %.0f km", a * (1 - sat->ecc) - SGP4_RE);
    add("  RA of node    %.2f deg", sat->node / DEG);
    add("  Arg. perigee  %.2f deg", sat->argp / DEG);
    add("  Mean anomaly  %.2f deg", sat->ma / DEG);
    add("  Drag (B*)     %.3g", sat->bstar);
    add("  Model         %s", sat->deep ? "J2 (approximate)" : "SGP4");
    add("  Elements      %s, %.1f days old", when, (t - sat->epoch) / 86400);
}

/* panel_draw draws the panel in white on black down the right-hand side of the
 * top height rows, or across the whole width of a narrow terminal. The last
 * row shows the keys and whether there is more text above or below.
 */
void panel_draw(Screen *s, int height, const Sat *sat, double t,
                double lat, double lon, int rank, int total)
{
    static int shown = -1;
    if (!visible || height < 3)
        return;
    if (sat->catnum != shown) { /* a new satellite starts at the top */
        shown = sat->catnum;
        scroll = 0;
    }
    compose(sat, t, lat, lon, rank, total);

    int width = s->w < WIDTH + 10 ? s->w : WIDTH;
    int left = s->w - width;
    page = height - 1;
    if (scroll > nlines - page)
        scroll = nlines - page;
    if (scroll < 0)
        scroll = 0;

    for (int y = 0; y < height; y++)
        for (int x = left; x < s->w; x++)
            screen_put(s, x, y, x == left ? 0x2502 : ' ', FG, BG);
    for (int y = 0; y < page && scroll + y < nlines; y++)
        screen_text(s, left + 2, y, lines[scroll + y], FG, BG);

    char help[96];
    snprintf(help, sizeof help, "Enter/Esc close  PgUp/PgDn scroll %s%s",
             scroll > 0 ? " \xe2\x86\x91" : "",
             scroll + page < nlines ? " \xe2\x86\x93 more" : "");
    screen_text(s, left + 2, height - 1, help, FG, BG);
}
