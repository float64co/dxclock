/* dxclock: world clock, day/night map and amateur satellite tracker.
 *
 * Copyright (c) 2026 Luke Brooks
 * SPDX-License-Identifier: MIT
 *
 * Released under the MIT License; see the LICENSE file for the full text.
 */
#include "clocks.h"
#include "fetch.h"
#include "freq.h"
#include "geo.h"
#include "land.h"
#include "panel.h"
#include "screen.h"

#include <ctype.h>
#include <getopt.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

/* VERSION is reported by --version. TLE_URL and FREQ_URL are where elements
 * and frequencies come from, and MAX_SATS bounds the list.
 */
#define VERSION "0.0.5"
#define TLE_URL "https://www.amsat.org/tle/current/nasabare.txt"
#define MAX_SATS 256
#define FREQ_URL "https://db.satnogs.org/api/transmitters/?format=json"
#define STATUS_SEC 10.0     /* how long a fetch result stays on screen */
#define PANEL_ROWS 4        /* satellite info, rule, city names, times */

/* favorites are labelled on the map even when not selected. */
static const char *favorites[] = {"ISS", "SO-50", "AO-91", "RS-44", "AO-07", "PO-101"};

/* sats is the loaded satellite list, nsats long. sel is the index of the
 * selected one, or -1 before one has been chosen.
 */
static Sat sats[MAX_SATS];
static int nsats, sel = -1;
static enum { OFF, CLOSEST, ELEVATION } auto_select;
static struct {
    double from, until;
    int idx;
} rise;
/* show_tracks and show_labels are toggled by the t and l keys. braille is
 * cleared for fonts without braille characters.
 */
static int show_tracks, show_labels = 1;
static int braille = 1;
static int greyscale;       /* map theme: m toggles it, --grey starts in it */
static double qth_lat = 53.4808, qth_lon = -2.2426; /* Manchester, UK */
static const char *filter;
/* quit, resized and suspend are set by signal handlers and acted on by the
 * main loop.
 */
static volatile sig_atomic_t quit, resized, suspend;

/* pass caches the pass prediction for the selected satellite. */
static struct {
    int sat, result; /* what next_pass() returned */
    double computed, aos, los, maxel;
} pass = {.sat = -1};

/* on_quit handles SIGINT, SIGTERM and SIGHUP. It only sets a flag, so that
 * the main loop can restore the terminal from ordinary code.
 */
static void on_quit(int sig) { (void)sig; quit = 1; }

/* on_resize handles SIGWINCH by asking the main loop to reallocate the
 * screen.
 */
static void on_resize(int sig) { (void)sig; resized = 1; }

/* on_suspend handles SIGTSTP (Ctrl-Z). The main loop restores the terminal
 * before actually stopping.
 */
static void on_suspend(int sig) { (void)sig; suspend = 1; }

/* now returns the wall clock as Unix time in seconds, with a fraction. */
static double now(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec + tv.tv_usec / 1e6;
}

/* RANK_HOLD is how many seconds the nearest-first order is kept. Satellites
 * move, so the order is a snapshot: it holds still while you step through it
 * and is retaken after a pause.
 */
#define RANK_HOLD 30.0

/* Ranked is one entry of the nearest-first order: a satellite index and its
 * distance.
 */
typedef struct {
    int idx;
    double km;
} Ranked;

/* order is the current snapshot of that order. */
static Ranked order[MAX_SATS];
static int ranked;          /* entries in order[], 0 when stale */
static double ranked_used;  /* wall clock of the last step */

/* feeds are the two downloads. Elements come first: they are what the display
 * cannot do without.
 */
static Feed feeds[2];
/* ELEMENTS and FREQS name the two entries of feeds. */
#define ELEMENTS (&feeds[0])
#define FREQS (&feeds[1])

/* ---- element sets ---------------------------------------------------- */

/* wanted reports whether a satellite passes the -s filter: a comma-separated
 * list of name prefixes, compared without regard to case. With no filter,
 * every satellite is wanted.
 */
static int wanted(const char *name)
{
    if (!filter)
        return 1;
    char list[512];
    snprintf(list, sizeof list, "%s", filter);
    for (char *t = strtok(list, ","); t; t = strtok(NULL, ","))
        if (!strncasecmp(name, t, strlen(t)))
            return 1;
    return 0;
}

/* load_tles replaces the satellite list with the elements in the file at
 * path, which holds name lines each followed by the two element lines.
 * Entries that fail to parse are skipped.
 *
 * It returns -1 and leaves the current list alone if the file cannot be read
 * or holds no valid element set at all, so a truncated or bogus download
 * never wipes good data. A valid file in which nothing matches -s is a
 * success that leaves an empty list.
 *
 * The selected satellite stays selected across a reload, matched by catalog
 * number. If it has gone, sel becomes -1 and the next frame picks the closest
 * one.
 */
static int load_tles(const char *path)
{
    static Sat fresh[MAX_SATS];
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    char line[3][128] = {"", "", ""};
    int n = 0, parsed = 0;
    while (n < MAX_SATS && fgets(line[2], sizeof line[2], f)) {
        line[2][strcspn(line[2], "\r\n")] = 0;
        if (line[1][0] == '1' && line[2][0] == '2' &&
            !sat_parse(&fresh[n], line[0], line[1], line[2])) {
            parsed++;
            if (wanted(fresh[n].name))
                n++;
        }
        memcpy(line[0], line[1], sizeof line[0]);
        memcpy(line[1], line[2], sizeof line[1]);
    }
    fclose(f);
    if (!parsed)
        return -1;

    int keep = sel >= 0 ? sats[sel].catnum : -1;
    memcpy(sats, fresh, n * sizeof *fresh);
    nsats = n;
    sel = -1;
    ranked = 0;
    for (int i = 0; i < n; i++)
        if (sats[i].catnum == keep)
            sel = i;
    pass.sat = -1;
    rise.until = rise.from;
    return 0;
}

/* init_feeds describes the two downloads: elements twice a day and
 * frequencies, which change slowly and are much larger, once a week.
 */
static void init_feeds(void)
{
    *ELEMENTS = (Feed){.url = TLE_URL, .file = "amsat.tle",
                       .max_age = 12 * 3600, .load = load_tles};
    *FREQS = (Feed){.url = FREQ_URL, .file = "satnogs.json",
                    .max_age = 7 * 86400, .load = freq_load};
}

/* ---- nearest first --------------------------------------------------- */

/* ground_km returns the great-circle distance from the observer to the point
 * at lat, lon, in kilometres.
 */
static double ground_km(double lat, double lon)
{
    double c = sin(lat * DEG) * sin(qth_lat * DEG) +
               cos(lat * DEG) * cos(qth_lat * DEG) * cos((lon - qth_lon) * DEG);
    return EARTH_R * acos(c > 1 ? 1 : c < -1 ? -1 : c);
}

/* by_distance is the qsort comparison for Ranked entries, nearest first. */
static int by_distance(const void *a, const void *b)
{
    double x = ((const Ranked *)a)->km, y = ((const Ranked *)b)->km;
    return (x > y) - (x < y);
}

/* rank takes a new snapshot of all satellites ordered by the distance from
 * the observer to the ground point under each at time t. Satellites with no
 * computable position sort last.
 */
static void rank(double t)
{
    Pos p;
    for (int i = 0; i < nsats; i++) {
        order[i].idx = i;
        order[i].km = sat_position(&sats[i], t, &p) ? 1e12 : ground_km(p.lat, p.lon);
    }
    qsort(order, nsats, sizeof *order, by_distance);
    ranked = nsats;
}

/* rank_of returns the place of satellite index sat in the snapshot, counting
 * from 0, or 0 if it is not there.
 */
static int rank_of(int sat)
{
    for (int i = 0; i < ranked; i++)
        if (order[i].idx == sat)
            return i;
    return 0;
}

/* refresh_rank retakes the snapshot if there is none, or if the user has not
 * stepped through it for RANK_HOLD seconds. This keeps the rank on screen
 * honest while leaving the order still during browsing.
 */
static void refresh_rank(double t)
{
    if (!ranked || now() - ranked_used > RANK_HOLD)
        rank(t);
}

/* step_selection moves the selection through the nearest-first order. A dir
 * of +1 selects the next farther satellite, -1 the next nearer, wrapping at
 * either end, and 0 jumps to the closest.
 *
 * Ordering by live distance on every key press would not work: satellites
 * overtake one another, so stepping could skip some and revisit others. Hence
 * the snapshot.
 */
static void step_selection(double t, int dir)
{
    if (!nsats)
        return;
    if (!dir)
        rank(t);
    else
        refresh_rank(t);
    ranked_used = now();
    sel = order[dir ? (rank_of(sel) + dir + ranked) % ranked : 0].idx;
}

/* ---- search ---------------------------------------------------------- */

/* search is the state of the / prompt. */
static struct {
    int active, found, skip;  /* skip: matches passed over with Tab */
    int before;               /* catalog number selected before the search */
    char text[24];
} search;

/* search_update selects the best match for the text typed so far. Names that
 * start with it come before names that merely contain it, and within each
 * group the closest comes first. With no match the selection stays put.
 */
static void search_update(double t)
{
    char want[24], name[32];
    int hits[MAX_SATS], n = 0;
    squash(want, sizeof want, search.text);
    search.found = 0;
    if (!*want || !nsats)
        return;
    refresh_rank(t);
    for (int prefix = 1; prefix >= 0; prefix--)
        for (int i = 0; i < ranked; i++) {
            squash(name, sizeof name, sats[order[i].idx].name);
            const char *at = strstr(name, want);
            if (at && (at == name) == prefix)
                hits[n++] = order[i].idx;
        }
    if (n) {
        sel = hits[search.skip % n];
        search.found = 1;
        ranked_used = now();
    }
}

/* search_key handles a key while the search prompt is open: Enter keeps the
 * selection, Esc goes back to the satellite selected before, Tab moves to the
 * next match and Backspace edits.
 */
static void search_key(int key, double t)
{
    size_t len = strlen(search.text);
    if (key == '\r' || key == '\n') {
        search.active = 0;
        return;
    }
    if (key == '\033') {
        search.active = 0;
        for (int i = 0; i < nsats; i++)
            if (sats[i].catnum == search.before)
                sel = i;
        return;
    }
    if (key == '\t') {
        search.skip++;
    } else if (key == 127 || key == '\b') {
        if (len)
            search.text[len - 1] = 0;
        search.skip = 0;
    } else if (key >= ' ' && key <= '~' && len + 1 < sizeof search.text) {
        search.text[len] = (char)key;
        search.text[len + 1] = 0;
        search.skip = 0;
    }
    search_update(t);
}

/* ---- map ------------------------------------------------------------- */

/* mix blends two 0xRRGGBB colours; t runs from 0 (all a) to 1 (all b). */
static uint32_t mix(uint32_t a, uint32_t b, double t)
{
    uint32_t out = 0;
    for (int s = 16; s >= 0; s -= 8) {
        double x = (a >> s & 255) * (1 - t) + (b >> s & 255) * t;
        out |= (uint32_t)(x + 0.5) << s;
    }
    return out;
}

/* land_fraction returns how much of pixel (x, y) in a w by h map is land,
 * from 0 to 1. It takes 3x3 samples of the land bitmap, which smooths the
 * coastlines.
 */
static double land_fraction(double x, double y, double w, double h)
{
    int hits = 0;
    for (int j = 0; j < 3; j++)
        for (int i = 0; i < 3; i++) {
            int u = (int)((x + (i + 0.5) / 3) / w * LAND_W);
            int v = (int)((y + (j + 0.5) / 3) / h * LAND_H);
            int k = v * LAND_W + u;
            hits += land_bits[k / 8] >> (k % 8) & 1;
        }
    return hits / 9.0;
}

/* map_color returns the colour of pixel (x, y) in a w by h equirectangular
 * map, given the subsolar point at slat, slon. Set low for the 256-colour
 * palette. In the grey theme the same shading is done in greys.
 *
 * The sun's elevation at the pixel decides between the day and night colours,
 * blending across twilight, and adds a warm tint along the grey line, where
 * HF propagation is often enhanced.
 */
static uint32_t map_color(int x, int y, int w, int h, double slat, double slon,
                          int low)
{
    double lat = 90 - (y + 0.5) * 180 / h, lon = -180 + (x + 0.5) * 360 / w;
    double cz = sin(lat * DEG) * sin(slat * DEG) +
                cos(lat * DEG) * cos(slat * DEG) * cos((lon - slon) * DEG);
    double el = asin(cz > 1 ? 1 : cz < -1 ? -1 : cz) / DEG;
    double f = land_fraction(x, y, w, h);
    uint32_t day = greyscale ? mix(0x4e4e4e, 0x8a8a8a, f) : mix(0x1d5f96, 0x5c9a4b, f);
    /* the 256-colour palette would turn the usual night shades grey */
    uint32_t night = low ? mix(0x00005f, 0x4e4e4e, f) : mix(0x102a50, 0x46584a, f);
    if (greyscale)
        night = mix(0x121212, 0x303030, f);
    /* civil twilight fades day into night */
    double t = (el + 6) / 9;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    uint32_t c = mix(night, day, t);
    double grey = 1 - fabs(el + 1.5) / 4.5; /* the grey line */
    uint32_t line = greyscale ? 0xbcbcbc : 0xc0703c;
    return grey > 0 ? mix(c, line, grey * 0.35) : c;
}

/* to_cell converts a latitude and longitude to a position on a w by h grid
 * covering the whole world, clamped to the grid. The grid may be of character
 * cells or of braille dots.
 */
static void to_cell(double lat, double lon, int w, int h, int *x, int *y)
{
    *x = (int)((wrap180(lon) + 180) / 360 * w);
    *y = (int)((90 - lat) / 180 * h);
    *x = *x < 0 ? 0 : *x >= w ? w - 1 : *x;
    *y = *y < 0 ? 0 : *y >= h ? h - 1 : *y;
}

/* dot plots one point of a track or footprint in colour fg on the top maph
 * rows of the screen.
 *
 * Braille characters give 2x4 dots per cell, and further dots in a cell are
 * combined with those already there. A cell has only one foreground colour,
 * so the last dot wins, and the two map pixels underneath are averaged into
 * the background. Without braille, a middle dot fills the whole cell.
 */
static void dot(Screen *s, int maph, double lat, double lon, uint32_t fg)
{
    static const int bits[4][2] = {{0x01, 0x08}, {0x02, 0x10}, {0x04, 0x20}, {0x40, 0x80}};
    int x, y;
    if (!braille) {
        to_cell(lat, lon, s->w, maph, &x, &y);
        Cell *c = &s->cur[y * s->w + x];
        if (c->ch == 0x2580)
            c->bg = mix(c->fg, c->bg, 0.5);
        c->ch = 0xB7; /* middle dot: in every console font */
        c->fg = fg;
        return;
    }
    to_cell(lat, lon, s->w * 2, maph * 4, &x, &y);
    Cell *c = &s->cur[(y / 4) * s->w + x / 2];
    if (c->ch < 0x2800 || c->ch > 0x28ff) {
        c->bg = mix(c->fg, c->bg, 0.5);
        c->ch = 0x2800;
    }
    c->ch |= bits[y % 4][x % 2];
    c->fg = fg;
}

/* track draws the ground track of sat around time t. The selected satellite
 * gets a quarter orbit of past track in grey and a full orbit ahead in
 * yellow; the others get a quarter orbit ahead.
 */
static void track(Screen *s, int maph, const Sat *sat, double t, int selected)
{
    double period = 2 * PI / sat->n * 60;
    double from = selected ? -0.25 * period : 0;
    double to = selected ? period : 0.25 * period;
    double step = period / (s->w * 3);
    Pos p;
    for (double d = from; d <= to; d += step)
        if (!sat_position(sat, t + d, &p))
            dot(s, maph, p.lat, p.lon,
                !selected ? 0xb0a060 : d >= 0 ? 0xffe14d
                : greyscale ? 0xc6c6c6 : 0x8a8a8a); /* past: visible on land */
}

/* footprint draws the circle on the ground inside which the satellite at p is
 * above the horizon. Two stations within it can, in principle, work each
 * other through the satellite.
 */
static void footprint(Screen *s, int maph, const Pos *p)
{
    double rho = acos(EARTH_R / (EARTH_R + p->alt));
    double la = p->lat * DEG;
    for (int i = 0; i < 360; i++) {
        double b = i * DEG;
        double lat = asin(sin(la) * cos(rho) + cos(la) * sin(rho) * cos(b));
        double dlon = atan2(sin(b) * sin(rho) * cos(la),
                            cos(rho) - sin(la) * sin(lat));
        dot(s, maph, lat / DEG, p->lon + dlon / DEG, 0x6ff0ff);
    }
}

/* is_favorite reports whether a satellite is one of those labelled on the map
 * even when not selected.
 */
static int is_favorite(const char *name)
{
    for (size_t i = 0; i < sizeof favorites / sizeof *favorites; i++)
        if (!strncasecmp(name, favorites[i], strlen(favorites[i])))
            return 1;
    return 0;
}

/* label writes a name beside the marker at (x, y), to the right if it fits
 * and otherwise to the left. used marks the cells already holding markers or
 * text; the label is dropped if it would cover one, unless force is set.
 */
static void label(Screen *s, int maph, char *used, int x, int y,
                  const char *text, uint32_t fg, int force)
{
    int len = (int)strlen(text);
    int lx = x + 2 + len <= s->w ? x + 2 : x - 1 - len;
    if (y >= maph || lx < 0)
        return;
    if (!force)
        for (int i = lx - 1; i <= lx + len; i++)
            if (i >= 0 && i < s->w && used[y * s->w + i])
                return;
    for (int i = 0; i < len; i++)
        used[y * s->w + lx + i] = 1;
    screen_text(s, lx, y, text, fg, -1);
}

/* draw_map paints the top maph rows: the day and night map, then tracks, then
 * markers and labels. Each cell is a half block, giving two map pixels per
 * character cell. Later layers cover earlier ones, so the selected satellite
 * is always visible.
 */
static void draw_map(Screen *s, int maph, double t)
{
    double slat, slon;
    subsolar(t, &slat, &slon);
    for (int y = 0; y < maph; y++)
        for (int x = 0; x < s->w; x++)
            screen_put(s, x, y, 0x2580, map_color(x, y * 2, s->w, maph * 2, slat, slon, s->color256),
                       map_color(x, y * 2 + 1, s->w, maph * 2, slat, slon,
                                 s->color256));

    if (show_tracks)
        for (int i = 0; i < nsats; i++)
            if (i != sel)
                track(s, maph, &sats[i], t, 0);
    Pos sp;
    int have = sel >= 0 && !sat_position(&sats[sel], t, &sp);
    if (have) {
        footprint(s, maph, &sp);
        track(s, maph, &sats[sel], t, 1);
    }

    char *used = calloc((size_t)s->w * maph, 1);
    if (!used)
        return;
    int x, y;
    /* sun, home station, then satellites with the selected one on top */
    to_cell(slat, slon, s->w, maph, &x, &y);
    screen_text(s, x, y, "O", 0xffd000, -1);
    used[y * s->w + x] = 1;
    to_cell(qth_lat, qth_lon, s->w, maph, &x, &y);
    screen_text(s, x, y, "+", 0xff5050, -1);
    used[y * s->w + x] = 1;
    Pos p;
    for (int i = 0; i < nsats; i++) {
        if (i == sel || sat_position(&sats[i], t, &p))
            continue;
        to_cell(p.lat, p.lon, s->w, maph, &x, &y);
        screen_text(s, x, y, "*", 0xffffff, -1);
        used[y * s->w + x] = 1;
    }
    if (have) {
        to_cell(sp.lat, sp.lon, s->w, maph, &x, &y);
        screen_text(s, x, y, "@", 0x000000, 0xffe14d);
        used[y * s->w + x] = 1;
        label(s, maph, used, x, y, sats[sel].name, 0xffe14d, 1);
    }
    if (show_labels)
        for (int i = 0; i < nsats; i++) {
            if (i == sel || !is_favorite(sats[i].name) || sat_position(&sats[i], t, &p))
                continue;
            to_cell(p.lat, p.lon, s->w, maph, &x, &y);
            label(s, maph, used, x, y, sats[i].name, 0xd8d8d8, 0);
        }
    free(used);
}

/* ---- panel ----------------------------------------------------------- */

/* duration formats a number of seconds as "2h05m" or "4m09s" into out.
 * Negative values count as zero.
 */
static void duration(char *out, size_t n, double sec)
{
    int v = sec < 0 ? 0 : (int)sec;
    if (v >= 3600)
        snprintf(out, n, "%dh%02dm", v / 3600, v / 60 % 60);
    else
        snprintf(out, n, "%dm%02ds", v / 60, v % 60);
}

/* draw_info writes the line under the map about the selected satellite: its
 * position and altitude, its rank, distance and direction from the observer,
 * and its current or next pass.
 *
 * The right-hand end shows the status message, or a warning while the clock
 * is warped or offset from the present.
 *
 * Pass prediction is costly, so the result is cached until the pass ends or
 * another satellite is selected. During a pass, max is the highest elevation
 * from the time of the prediction onwards.
 */
static void draw_info(Screen *s, int y, double t, double speed, const char *status)
{
    char line[512];
    int n = 0;
    screen_fill_row(s, y, ' ', 0, BAR_BG);
    Pos p;
    if (search.active) {
        snprintf(line, sizeof line, " /%s_  %s%s   (Enter keep, Tab next, Esc cancel)",
                 search.text, search.found && sel >= 0 ? sats[sel].name : "",
                 !search.found && *search.text ? "no match" : "");
        screen_text(s, 0, y, line, 0xffffff, BAR_BG);
        return;
    }
    if (sel >= 0 && !sat_position(&sats[sel], t, &p)) {
        const Sat *sat = &sats[sel];
        char where[64], radio[80] = "";
        const Freq *f = freq_find(sat->catnum);
        if (f)
            freq_format(f, radio, sizeof radio);
        snprintf(where, sizeof where, "  %.1f%c %.1f%c  %.0f km",
                 fabs(p.lat), p.lat < 0 ? 'S' : 'N',
                 fabs(p.lon), p.lon < 0 ? 'W' : 'E', p.alt);
        const char *mode = auto_select == CLOSEST ? "AUTO-C " :
                           auto_select == ELEVATION ? "AUTO-E " : "";
        n = snprintf(line, sizeof line, " %s%s%s%s", mode, sat->name,
                     *radio ? "  " : "", radio);
        int head = n; /* where the position goes, if it fits */
        double age = (t - sat->epoch) / 86400;
        double az, el, rg;
        look_angle(&p, qth_lat, qth_lon, &az, &el, &rg);
        if (ranked)
            n += snprintf(line + n, sizeof line - n, "  #%d/%d", rank_of(sel) + 1, ranked);
        n += snprintf(line + n, sizeof line - n, "  %.0f km away  az %.0f el %.0f",
                      ground_km(p.lat, p.lon), az, el);
        if (pass.sat != sel || t < pass.computed || (!pass.result && t > pass.los) ||
            (pass.result && t > pass.computed + 3600)) {
            pass.sat = sel;
            pass.computed = t;
            pass.result = next_pass(sat, t, qth_lat, qth_lon,
                                 &pass.aos, &pass.los, &pass.maxel);
        }
        char d[32];
        if (!pass.result) {
            int up = t >= pass.aos;
            duration(d, sizeof d, (up ? pass.los : pass.aos) - t);
            n += snprintf(line + n, sizeof line - n, "  %s %s max %.0f",
                          up ? "LOS in" : "AOS in", d, pass.maxel);
        } else {
            n += snprintf(line + n, sizeof line - n, pass.result > 0
                          ? "  above horizon for 48h+" : "  no pass in 48h");
        }
        if (fabs(age) > 14)
            n += snprintf(line + n, sizeof line - n, "  [elements %.0f days old]", age);
        size_t w = strlen(where);
        if (n + (int)w < s->w && n + w < sizeof line) {
            memmove(line + head + w, line + head, n - head + 1);
            memcpy(line + head, where, w);
        }
        screen_text(s, 0, y, line, 0xffe14d, BAR_BG);
    } else {
        const char *why = nsats ? " no position for this satellite (decayed?)"
                        : filter ? " no satellites match -s"
                        : " no satellite data (press f to fetch)";
        screen_text(s, 0, y, why, 0xff8080, BAR_BG);
    }

    double off = t - now();
    if (speed != 1 || fabs(off) > 2) {
        char d[32];
        duration(d, sizeof d, fabs(off));
        snprintf(line, sizeof line, " SIMULATED %c%s  x%.0f ", off < 0 ? '-' : '+', d, speed);
    } else {
        snprintf(line, sizeof line, " %s ", status);
    }
    if (strlen(line) > 2)
        screen_text(s, s->w - (int)strlen(line), y, line, 0x90c0ff, BAR_BG);
}

/* Follow the highest satellite above the horizon. When the sky is empty,
 * cache the earliest rise until then, a time rewind or a catalog change.
 */
static void follow_sky(double t)
{
    double highest = 0;
    int best = -1;
    for (int i = 0; i < nsats; i++) {
        Pos p;
        double az, el, range;
        if (sat_position(&sats[i], t, &p))
            continue;
        look_angle(&p, qth_lat, qth_lon, &az, &el, &range);
        if (el > highest) {
            highest = el;
            best = i;
        }
    }
    if (best >= 0) {
        sel = best;
        return;
    }
    if (t < rise.from || t >= rise.until) {
        rise.from = t;
        rise.until = t + 48 * 3600;
        rise.idx = -1;
        for (int i = 0; i < nsats; i++) {
            double aos, los, maxel;
            if (!next_pass(&sats[i], t, qth_lat, qth_lon, &aos, &los, &maxel)
                && aos > t && aos < rise.until) {
                rise.idx = i;
                rise.until = aos;
            }
        }
        if (rise.idx < 0)
            rise.until = t + 3600; /* retry an empty forecast hourly */
    }
    if (rise.idx >= 0)
        sel = rise.idx;
}

/* update_selection keeps the distance order current and follows the chosen
 * mode. With no selection yet, start with the closest satellite.
 */
static void update_selection(double t)
{
    if (sel < 0 || auto_select == CLOSEST)
        step_selection(t, 0);
    else
        refresh_rank(t);
    if (auto_select == ELEVATION && nsats)
        follow_sky(t);
}

/* draw composes a whole frame for simulated time t. */
static void draw(Screen *s, double t, double speed, const char *status)
{
    if (clocks_picking()) {
        clocks_draw_picker(s, t);
        return;
    }
    int maph = s->h - PANEL_ROWS;
    update_selection(t);
    draw_map(s, maph, t);
    draw_info(s, maph, t, speed, status);
    if (sel >= 0)
        panel_draw(s, maph, &sats[sel], t, qth_lat, qth_lon,
                   rank_of(sel) + 1, ranked);
    clocks_draw(s, maph + 1, t);
}

/* ---- main ------------------------------------------------------------ */

/* truecolor reports whether the terminal is known to handle 24-bit colour.
 * GNU screen mangles it unless specially configured, so it gets 256 colours.
 */
static int truecolor(void)
{
    const char *c = getenv("COLORTERM");
    if (getenv("STY"))
        return 0;
    return (c && (!strcmp(c, "truecolor") || !strcmp(c, "24bit"))) ||
           getenv("WT_SESSION");
}

/* legacy_console guesses whether this is the classic Windows console (wsl
 * started from cmd or PowerShell), whose fonts lack braille. Windows Terminal
 * and editors identify themselves in the environment.
 */
static int legacy_console(void)
{
    return getenv("WSL_DISTRO_NAME") && !getenv("WT_SESSION") &&
           !getenv("TERM_PROGRAM") && !getenv("TMUX") && !getenv("STY");
}

/* usage prints the command line help to f. */
static void usage(FILE *f)
{
    fputs("usage: dxclock [options]\n"
          "  --lat DEG      your latitude, north positive (default 53.4808)\n"
          "  --lon DEG      your longitude, east positive (default -2.2426)\n"
          "  -g GRID        or a Maidenhead locator (e.g. IO83 or IO83vl)\n"
          "  -s LIST        only satellites whose names start with these (ISS,SO-50)\n"
          "  -f FILE        read elements from FILE instead of fetching\n"
          "  -c LABEL=ZONE  clock city (repeatable; replaces the saved row)\n"
          "  -a             plain dots for tracks (fonts without braille)\n"
          "  -b             braille tracks, even on the classic Windows console\n"
          "  -2             256 colours (automatic under GNU screen)\n"
          "  -T             force 24-bit colour\n"
          "  --auto-closest    follow the closest satellite (C toggles)\n"
          "  --auto-elevation  follow the highest satellite or next rise (E toggles)\n"
          "  --grey         start with a greyscale world map (m toggles)\n"
          "  -1             print one frame and exit\n"
          "  -h, --help     this help\n"
          "  --version      print the version and exit\n"
          "\n"
          "dxclock " VERSION " by Luke Brooks. MIT License.\n", f);
}

/* parse_degrees reads an angle in decimal degrees into *out. It returns -1
 * unless the whole string is a number from -limit to limit.
 */
static int parse_degrees(const char *str, double limit, double *out)
{
    char *end;
    double v = strtod(str, &end);
    if (end == str || *end || !(fabs(v) <= limit))
        return -1;
    *out = v;
    return 0;
}

/* handle_key acts on one key press. speed is the time warp factor, sim the
 * simulated time and last the wall clock at the previous frame.
 */
static void handle_key(int key, double *speed, double *sim, double *last)
{
    switch (key) {
    case 'q': quit = 1; break;
    case 'n': case '\t': case KEY_RIGHT: case KEY_DOWN:
        auto_select = OFF;
        step_selection(*sim, 1);
        break;
    case 'p': case KEY_LEFT: case KEY_UP:
        auto_select = OFF;
        step_selection(*sim, -1);
        break;
    case 'c':
        auto_select = OFF;
        step_selection(*sim, 0);
        break;
    case 'C': auto_select = auto_select == CLOSEST ? OFF : CLOSEST; break;
    case 'E': auto_select = auto_select == ELEVATION ? OFF : ELEVATION; break;
    case 't': show_tracks = !show_tracks; break;
    case 'l': show_labels = !show_labels; break;
    case 'm': greyscale = !greyscale; break;
    case ']': *speed = *speed >= 3600 ? 3600 : *speed == 1 ? 60 : *speed * 60; break;
    case '[': *speed = *speed <= 60 ? 1 : *speed / 60; break;
    case '0': *speed = 1; *sim = *last = now(); break;
    case 'f': /* not reached with -f, which stays offline */
        for (int i = 0; i < 2; i++)
            feed_start(&feeds[i], now());
        break;
    case '/':
        auto_select = OFF;
        search.active = 1;
        search.found = search.skip = 0;
        search.text[0] = 0;
        search.before = sel >= 0 ? sats[sel].catnum : -1;
        break;
    }
}

/* main parses the options, loads the elements and runs the display loop,
 * redrawing once a second on the second, or ten times a second while time is
 * warped.
 *
 * The exit status is 0 on success, 1 on a run-time failure and 2 for a bad
 * command line.
 */
int main(int argc, char **argv)
{
    Screen scr = {0};
    const char *file = NULL;
    int once = 0, opt, custom_clocks = 0;
    braille = !legacy_console();
    scr.color256 = !truecolor();

    static const struct option longopts[] = {
        {"lat", required_argument, NULL, 'y'},
        {"lon", required_argument, NULL, 'x'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {"auto-closest", no_argument, NULL, 'C'},
        {"auto-elevation", no_argument, NULL, 'E'},
        {"grey", no_argument, NULL, 'G'},
        {"gray", no_argument, NULL, 'G'},
        {0},
    };
    while ((opt = getopt_long(argc, argv, "g:s:f:c:abT21h", longopts, NULL)) != -1) {
        switch (opt) {
        case 'g':
            if (grid_to_latlon(optarg, &qth_lat, &qth_lon)) {
                fprintf(stderr, "dxclock: bad grid locator '%s'\n", optarg);
                return 2;
            }
            break;
        case 'y':
            if (parse_degrees(optarg, 90, &qth_lat)) {
                fprintf(stderr, "dxclock: bad latitude '%s'\n", optarg);
                return 2;
            }
            break;
        case 'x':
            if (parse_degrees(optarg, 180, &qth_lon)) {
                fprintf(stderr, "dxclock: bad longitude '%s'\n", optarg);
                return 2;
            }
            break;
        case 's': filter = optarg; break;
        case 'f': file = optarg; break;
        case 'c': {
            char *eq = strchr(optarg, '=');
            if (!eq) {
                fprintf(stderr, "dxclock: -c wants LABEL=ZONE\n");
                return 2;
            }
            *eq = 0;
            if (!clocks_zone_exists(eq + 1)) {
                fprintf(stderr, "dxclock: unknown time zone '%s'\n", eq + 1);
                return 2;
            }
            if (clocks_add(optarg, eq + 1)) {
                fprintf(stderr, "dxclock: too many clocks\n");
                return 2;
            }
            custom_clocks = 1;
            break;
        }
        case 'C': auto_select = CLOSEST; break;
        case 'E': auto_select = ELEVATION; break;
        case 'G': greyscale = 1; break;
        case 'a': braille = 0; break;
        case 'b': braille = 1; break;
        case '2': scr.color256 = 1; break;
        case 'T': scr.color256 = 0; break;
        case '1': once = 1; break;
        case 'h': usage(stdout); return 0;
        case 'V': puts("dxclock " VERSION); return 0;
        default: usage(stderr); return 2;
        }
    }

    if (optind < argc) {
        fprintf(stderr, "dxclock: unexpected argument '%s'\n", argv[optind]);
        return 2;
    }

    set_tz("UTC");
    const char *status = "";
    double status_at = 0;
    if (!custom_clocks)
        clocks_load();
    init_feeds();
    if (file) { /* offline: no downloads, though cached frequencies are used */
        ELEMENTS->url = NULL;
        if (load_tles(file)) {
            fprintf(stderr, "dxclock: no usable elements in %s\n", file);
            return 1;
        }
        feed_open(FREQS);
    } else {
        for (int i = 0; i < 2; i++) {
            feed_open(&feeds[i]);
            if (!feed_stale(&feeds[i], now()))
                continue;
            feed_start(&feeds[i], now());
            status = "fetching data";
            if (once && feed_poll(&feeds[i], now(), 1) < 0)
                status = "fetch failed";
        }
    }

    int w, h;
    term_size(&w, &h);
    const char *env;
    if (once) {
        if ((env = getenv("COLUMNS")) && atoi(env) > 0)
            w = atoi(env);
        if ((env = getenv("LINES")) && atoi(env) > 0)
            h = atoi(env);
    }
    if (once) {
        if (w < 20 || h < 10 || screen_resize(&scr, w, h)) {
            fputs("dxclock: need at least 20x10\n", stderr);
            return 1;
        }
        draw(&scr, now(), 1, "");
        screen_dump(&scr);
        screen_free(&scr);
        return 0;
    }
    if (!isatty(STDOUT_FILENO) || !isatty(STDIN_FILENO)) {
        fputs("dxclock: needs a terminal (or use -1)\n", stderr);
        return 1;
    }

    static char outbuf[1 << 16];
    setvbuf(stdout, outbuf, _IOFBF, sizeof outbuf);
    signal(SIGINT, on_quit);
    signal(SIGTERM, on_quit);
    signal(SIGHUP, on_quit);
    signal(SIGWINCH, on_resize);
    signal(SIGTSTP, on_suspend);
    term_init();
    atexit(term_restore);
    resized = 1;

    double speed = 1, sim = now(), last = sim;
    while (!quit) {
        if (suspend) { /* Ctrl-Z: hand back a sane terminal, then stop */
            suspend = 0;
            term_restore();
            raise(SIGSTOP);
            term_init();
            resized = 1;
        }
        if (resized) {
            resized = 0;
            term_size(&w, &h);
            if (screen_resize(&scr, w, h))
                break;
            fputs("\033[0m\033[2J", stdout);
        }
        double real = now();
        sim = speed == 1 && fabs(sim - last) < 2 ? real : sim + (real - last) * speed;
        last = real;

        for (int i = 0; i < 2; i++) {
            int got = feed_poll(&feeds[i], real, 0);
            if (got) {
                status = got > 0 ? (i ? "frequencies updated" : "elements updated")
                                 : "fetch failed";
                status_at = real;
            }
            if (!file && feed_stale(&feeds[i], real)) {
                feed_start(&feeds[i], real);
                status = "fetching data";
                status_at = 0;
            }
        }
        if (status_at && real - status_at > STATUS_SEC) {
            status = "";
            status_at = 0;
        }

        if (scr.w >= 40 && scr.h >= 12) {
            draw(&scr, sim, speed, status);
            screen_flush(&scr);
        } else {
            fputs("\033[0m\033[2J\033[Hterminal too small", stdout);
            fflush(stdout);
        }

        struct pollfd pfd = {STDIN_FILENO, POLLIN, 0};
        int wait = speed == 1 ? 1000 - (int)(fmod(now(), 1.0) * 1000) : 100;
        if (poll(&pfd, 1, wait < 10 ? 10 : wait) <= 0)
            continue;
        char keys[512]; /* room for a burst of key repeat */
        ssize_t got = read(STDIN_FILENO, keys, sizeof keys);
        if (got <= 0)
            break;
        for (int i = 0; i < got;) {
            int key = term_key(keys, (int)got, &i);
            if (clocks_editing()) {
                clocks_key(key, scr.w, sim);
            } else if (search.active) {
                search_key(key, sim);
            } else if (panel_key(key)) {
                continue;
            } else if (key == '\r' || key == '\n') {
                panel_open();
            } else if (key == 'e') {
                clocks_edit_start(scr.w, sim);
            } else if (key != 'f' || !file) {
                if (key == 'f') {
                    status = "fetching data";
                    status_at = 0;
                }
                handle_key(key, &speed, &sim, &last);
            }
        }
    }
    for (int i = 0; i < 2; i++)
        feed_cancel(&feeds[i]);
    term_restore();
    screen_free(&scr);
    return 0;
}
