/* dxclock: world clock, day/night map and amateur satellite tracker. */
#include "geo.h"
#include "land.h"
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
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define VERSION "0.0.1"
#define TLE_URL "https://www.amsat.org/tle/current/nasabare.txt"
#define MAX_SATS 256
#define MAX_CITIES 16
#define REFRESH_SEC (12 * 3600)
#define PANEL_ROWS 4        /* satellite info, rule, city names, times */
#define BAR_BG 0x0b1018

typedef struct {
    const char *label, *tz;
} City;

static City cities[MAX_CITIES] = {
    {"Honolulu", "Pacific/Honolulu"},   {"Los Angeles", "America/Los_Angeles"},
    {"Chicago", "America/Chicago"},     {"New York", "America/New_York"},
    {"UTC", "UTC"},                     {"London", "Europe/London"},
    {"Berlin", "Europe/Berlin"},        {"Delhi", "Asia/Kolkata"},
    {"Tokyo", "Asia/Tokyo"},            {"Sydney", "Australia/Sydney"},
};
static int ncities = 10, custom_cities;

/* labelled on the map even when not selected */
static const char *favorites[] = {"ISS", "SO-50", "AO-91", "RS-44", "AO-07", "PO-101"};

static Sat sats[MAX_SATS];
static int nsats, sel = -1;
static int show_tracks, show_labels = 1;
static int braille = 1;
static double qth_lat = 53.4808, qth_lon = -2.2426; /* Manchester, UK */
static char tle_path[512];
static const char *filter;
static volatile sig_atomic_t quit, resized;

/* cached pass prediction for the selected satellite */
static struct {
    int sat, ok;
    double computed, aos, los, maxel;
} pass = {.sat = -1};

static void on_quit(int sig) { (void)sig; quit = 1; }
static void on_resize(int sig) { (void)sig; resized = 1; }

static double now(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec + tv.tv_usec / 1e6;
}

/* Satellites move, so the order is a snapshot: it holds still while you step
 * through it and is retaken after a pause. */
#define RANK_HOLD 30.0

typedef struct {
    int idx;
    double km;
} Ranked;

static Ranked order[MAX_SATS];
static int ranked;          /* entries in order[], 0 when stale */
static double ranked_used;  /* wall clock of the last step */

/* ---- element sets ---------------------------------------------------- */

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

static int load_tles(const char *path)
{
    static Sat fresh[MAX_SATS];
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    char line[3][128] = {"", "", ""};
    int n = 0;
    while (n < MAX_SATS && fgets(line[2], sizeof line[2], f)) {
        line[2][strcspn(line[2], "\r\n")] = 0;
        if (line[1][0] == '1' && line[2][0] == '2' &&
            !sat_parse(&fresh[n], line[0], line[1], line[2]) && wanted(fresh[n].name))
            n++;
        memcpy(line[0], line[1], sizeof line[0]);
        memcpy(line[1], line[2], sizeof line[1]);
    }
    fclose(f);
    if (!n)
        return -1;

    int keep = sel >= 0 ? sats[sel].catnum : 0;
    memcpy(sats, fresh, n * sizeof *fresh);
    nsats = n;
    sel = -1;
    ranked = 0;
    for (int i = 0; i < n; i++)
        if (sats[i].catnum == keep)
            sel = i;
    pass.sat = -1;
    return 0;
}

static void cache_path(void)
{
    const char *x = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
    char dir[480];
    if (x && *x)
        snprintf(dir, sizeof dir, "%s", x);
    else
        snprintf(dir, sizeof dir, "%s/.cache", home ? home : ".");
    mkdir(dir, 0755);
    strncat(dir, "/dxclock", sizeof dir - strlen(dir) - 1);
    mkdir(dir, 0755);
    snprintf(tle_path, sizeof tle_path, "%s/amsat.tle", dir);
}

static pid_t fetch_pid;

static void fetch_start(void)
{
    if (fetch_pid > 0)
        return;
    char tmp[540];
    snprintf(tmp, sizeof tmp, "%s.new", tle_path);
    fflush(stdout);
    fetch_pid = fork();
    if (fetch_pid == 0) {
        if (!freopen("/dev/null", "w", stderr))
            _exit(127);
        execlp("curl", "curl", "-sSfL", "--max-time", "30", "-o", tmp, TLE_URL,
               (char *)NULL);
        _exit(127);
    }
}

/* returns 1 when a fetch has just finished, setting *ok */
static int fetch_poll(int block, int *ok)
{
    int status;
    if (fetch_pid <= 0 || waitpid(fetch_pid, &status, block ? 0 : WNOHANG) != fetch_pid)
        return 0;
    fetch_pid = 0;
    char tmp[540];
    snprintf(tmp, sizeof tmp, "%s.new", tle_path);
    /* only replace the cache with something that parses */
    *ok = WIFEXITED(status) && !WEXITSTATUS(status) && !load_tles(tmp) &&
          !rename(tmp, tle_path);
    if (!*ok)
        unlink(tmp);
    return 1;
}

/* ---- nearest first --------------------------------------------------- */

static double ground_km(double lat, double lon)
{
    double c = sin(lat * DEG) * sin(qth_lat * DEG) +
               cos(lat * DEG) * cos(qth_lat * DEG) * cos((lon - qth_lon) * DEG);
    return EARTH_R * acos(c > 1 ? 1 : c < -1 ? -1 : c);
}

static int by_distance(const void *a, const void *b)
{
    double x = ((const Ranked *)a)->km, y = ((const Ranked *)b)->km;
    return (x > y) - (x < y);
}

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

static int rank_of(int sat)
{
    for (int i = 0; i < ranked; i++)
        if (order[i].idx == sat)
            return i;
    return 0;
}

/* dir +1 is farther, -1 nearer, 0 jumps to the closest */
static void step_selection(double t, int dir)
{
    if (!nsats)
        return;
    double real = now();
    if (!ranked || !dir || real - ranked_used > RANK_HOLD)
        rank(t);
    ranked_used = real;
    sel = order[dir ? (rank_of(sel) + dir + ranked) % ranked : 0].idx;
}

/* ---- map ------------------------------------------------------------- */

static uint32_t mix(uint32_t a, uint32_t b, double t)
{
    uint32_t out = 0;
    for (int s = 16; s >= 0; s -= 8) {
        double x = (a >> s & 255) * (1 - t) + (b >> s & 255) * t;
        out |= (uint32_t)(x + 0.5) << s;
    }
    return out;
}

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

/* colour of the map at pixel (x, y) of a w by h equirectangular image */
static uint32_t map_color(int x, int y, int w, int h, double slat, double slon,
                          int low)
{
    double lat = 90 - (y + 0.5) * 180 / h, lon = -180 + (x + 0.5) * 360 / w;
    double cz = sin(lat * DEG) * sin(slat * DEG) +
                cos(lat * DEG) * cos(slat * DEG) * cos((lon - slon) * DEG);
    double el = asin(cz > 1 ? 1 : cz < -1 ? -1 : cz) / DEG;
    double f = land_fraction(x, y, w, h);
    uint32_t day = mix(0x1d5f96, 0x5c9a4b, f);
    /* the 256-colour palette would turn the usual night shades grey */
    uint32_t night = low ? mix(0x00005f, 0x4e4e4e, f) : mix(0x102a50, 0x46584a, f);
    /* civil twilight fades day into night */
    double t = (el + 6) / 9;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    uint32_t c = mix(night, day, t);
    double grey = 1 - fabs(el + 1.5) / 4.5; /* the grey line */
    return grey > 0 ? mix(c, 0xc0703c, grey * 0.35) : c;
}

static void to_cell(double lat, double lon, int w, int h, int *x, int *y)
{
    *x = (int)((wrap180(lon) + 180) / 360 * w);
    *y = (int)((90 - lat) / 180 * h);
    *x = *x < 0 ? 0 : *x >= w ? w - 1 : *x;
    *y = *y < 0 ? 0 : *y >= h ? h - 1 : *y;
}

/* plot one braille dot; the grid is 2x4 dots per cell */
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
                !selected ? 0xb0a060 : d < 0 ? 0x8a8a8a : 0xffe14d);
}

/* circle on the ground from which the satellite is above the horizon */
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

static int is_favorite(const char *name)
{
    for (size_t i = 0; i < sizeof favorites / sizeof *favorites; i++)
        if (!strncasecmp(name, favorites[i], strlen(favorites[i])))
            return 1;
    return 0;
}

/* place a label beside a marker unless it would cover another one */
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

static void fill_row(Screen *s, int y, uint32_t ch, uint32_t fg)
{
    for (int x = 0; x < s->w; x++)
        screen_put(s, x, y, ch, fg, BAR_BG);
}

static void duration(char *out, size_t n, double sec)
{
    int v = sec < 0 ? 0 : (int)sec;
    if (v >= 3600)
        snprintf(out, n, "%dh%02dm", v / 3600, v / 60 % 60);
    else
        snprintf(out, n, "%dm%02ds", v / 60, v % 60);
}

static void draw_info(Screen *s, int y, double t, double speed, const char *status)
{
    char line[512];
    int n = 0;
    fill_row(s, y, ' ', 0);
    Pos p;
    if (sel >= 0 && !sat_position(&sats[sel], t, &p)) {
        const Sat *sat = &sats[sel];
        n = snprintf(line, sizeof line, " %s  %.1f%c %.1f%c  %.0f km", sat->name,
                     fabs(p.lat), p.lat < 0 ? 'S' : 'N',
                     fabs(p.lon), p.lon < 0 ? 'W' : 'E', p.alt);
        double age = (t - sat->epoch) / 86400;
        double az, el, rg;
        look_angle(&p, qth_lat, qth_lon, &az, &el, &rg);
        if (ranked)
            n += snprintf(line + n, sizeof line - n, "  #%d/%d", rank_of(sel) + 1, ranked);
        n += snprintf(line + n, sizeof line - n, "  %.0f km away  az %.0f el %.0f",
                      ground_km(p.lat, p.lon), az, el);
        if (pass.sat != sel || t < pass.computed || (pass.ok && t > pass.los) ||
            (!pass.ok && t > pass.computed + 3600)) {
            pass.sat = sel;
            pass.computed = t;
            pass.ok = !next_pass(sat, t, qth_lat, qth_lon,
                                 &pass.aos, &pass.los, &pass.maxel);
        }
        char d[32];
        if (pass.ok) {
            int up = t >= pass.aos;
            duration(d, sizeof d, (up ? pass.los : pass.aos) - t);
            n += snprintf(line + n, sizeof line - n, "  %s %s max %.0f",
                          up ? "LOS in" : "AOS in", d, pass.maxel);
        } else {
            n += snprintf(line + n, sizeof line - n, "  no pass in 48h");
        }
        if (fabs(age) > 14)
            snprintf(line + n, sizeof line - n, "  [elements %.0f days old]", age);
        screen_text(s, 0, y, line, 0xffe14d, BAR_BG);
    } else {
        screen_text(s, 0, y, " no satellite data (press f to fetch)", 0xff8080, BAR_BG);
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

static void set_tz(const char *tz)
{
    setenv("TZ", tz, 1);
    tzset();
}

/* In winter London reads the same as UTC, so the default list gives the UTC
 * slot to another capital. */
static int london_is_utc(time_t tt)
{
    struct tm tm;
    set_tz("Europe/London");
    localtime_r(&tt, &tm);
    set_tz("UTC");
    return !tm.tm_isdst;
}

static void draw_clocks(Screen *s, int y, double t)
{
    const int cw = 13;
    fill_row(s, y, 0x2500, 0x34445c);
    fill_row(s, y + 1, ' ', 0);
    fill_row(s, y + 2, ' ', 0);
    screen_text(s, 2, y, " q quit  n/p sat  c closest  t tracks  l labels  [ ] warp  0 now  f fetch ",
                0x708090, BAR_BG);

    time_t tt = (time_t)floor(t);
    struct tm utc, loc;
    gmtime_r(&tt, &utc);
    int merged = !custom_cities && london_is_utc(tt);
    int fit = s->w / cw;
    if (fit > ncities)
        fit = ncities;
    if (fit < 1)
        return;

    /* too narrow for every city: keep an evenly spread subset */
    for (int i = 0; i < fit; i++) {
        const City *c = &cities[fit == ncities ? i : i * ncities / fit];
        static const City brasilia = {"Brasilia", "America/Sao_Paulo"};
        if (merged && !strcmp(c->tz, "UTC"))
            c = &brasilia;
        set_tz(c->tz);
        localtime_r(&tt, &loc);
        int x = i * s->w / fit + (s->w / fit - cw) / 2;
        int day = loc.tm_year != utc.tm_year ? (loc.tm_year > utc.tm_year ? 1 : -1)
                : (loc.tm_yday > utc.tm_yday) - (loc.tm_yday < utc.tm_yday);
        /* highlight whichever clock is showing UTC */
        int is_utc = !strcmp(c->tz, "UTC") || (merged && !strcmp(c->tz, "Europe/London"));
        uint32_t fg = is_utc ? 0xffe14d
                    : loc.tm_hour >= 7 && loc.tm_hour < 19 ? 0xffffff : 0x7d93c0;
        char buf[32], date[8] = "";
        snprintf(buf, sizeof buf, "%.12s", c->label);
        screen_text(s, x + (cw - (int)strlen(buf)) / 2, y + 1, buf, 0x8aa0b8, BAR_BG);
        if (day)
            snprintf(date, sizeof date, " %+d", day);
        snprintf(buf, sizeof buf, "%02d:%02d:%02d%s", loc.tm_hour, loc.tm_min, loc.tm_sec, date);
        screen_text(s, x + (cw - 8) / 2, y + 2, buf, fg, BAR_BG);
    }
    set_tz("UTC");
}

static void draw(Screen *s, double t, double speed, const char *status)
{
    int maph = s->h - PANEL_ROWS;
    if (sel < 0)
        step_selection(t, 0);
    draw_map(s, maph, t);
    draw_info(s, maph, t, speed, status);
    draw_clocks(s, maph + 1, t);
}

/* ---- main ------------------------------------------------------------ */

/* GNU screen mangles 24-bit colour unless specially configured, so use it only
 * where the terminal is known to cope. */
static int truecolor(void)
{
    const char *c = getenv("COLORTERM");
    if (getenv("STY"))
        return 0;
    return (c && (!strcmp(c, "truecolor") || !strcmp(c, "24bit"))) ||
           getenv("WT_SESSION");
}

/* The classic Windows console (wsl started from cmd or PowerShell) has fonts
 * without braille. Windows Terminal and editors identify themselves. */
static int legacy_console(void)
{
    return getenv("WSL_DISTRO_NAME") && !getenv("WT_SESSION") &&
           !getenv("TERM_PROGRAM") && !getenv("TMUX") && !getenv("STY");
}

static void usage(FILE *f)
{
    fputs("usage: dxclock [options]\n"
          "  --lat DEG      your latitude, north positive (default 53.4808)\n"
          "  --lon DEG      your longitude, east positive (default -2.2426)\n"
          "  -g GRID        or a Maidenhead locator (e.g. IO83 or IO83vl)\n"
          "  -s LIST        only satellites whose names start with these (ISS,SO-50)\n"
          "  -f FILE        read elements from FILE instead of fetching\n"
          "  -c LABEL=ZONE  clock city (repeatable; replaces the default list)\n"
          "  -a             plain dots for tracks (fonts without braille)\n"
          "  -b             braille tracks, even on the classic Windows console\n"
          "  -2             256 colours (automatic under GNU screen)\n"
          "  -T             force 24-bit colour\n"
          "  -1             print one frame and exit\n"
          "  -h, --help     this help\n"
          "  --version      print the version and exit\n"
          "\n"
          "dxclock " VERSION " by Luke Brooks. MIT License.\n", f);
}

static int parse_degrees(const char *str, double limit, double *out)
{
    char *end;
    double v = strtod(str, &end);
    if (end == str || *end || !(fabs(v) <= limit))
        return -1;
    *out = v;
    return 0;
}

int main(int argc, char **argv)
{
    Screen scr = {0};
    const char *file = NULL;
    int once = 0, opt;
    braille = !legacy_console();
    scr.color256 = !truecolor();

    static const struct option longopts[] = {
        {"lat", required_argument, NULL, 'y'},
        {"lon", required_argument, NULL, 'x'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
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
            if (!custom_cities++)
                ncities = 0;
            *eq = 0;
            if (ncities < MAX_CITIES)
                cities[ncities++] = (City){optarg, eq + 1};
            break;
        }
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

    set_tz("UTC");
    const char *status = "";
    time_t fetched = 0;
    int ok = 0;
    if (file) {
        if (load_tles(file)) {
            fprintf(stderr, "dxclock: no usable elements in %s\n", file);
            return 1;
        }
    } else {
        cache_path();
        struct stat st;
        if (!stat(tle_path, &st))
            fetched = st.st_mtime;
        load_tles(tle_path);
        if (time(NULL) - fetched > REFRESH_SEC) {
            fetch_start();
            status = "fetching elements";
            if (once && fetch_poll(1, &ok) && !ok)
                status = "fetch failed";
            fetched = time(NULL);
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
        if (w < 20 || h < 10 || screen_resize(&scr, w, h))
            return 1;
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
    term_init();
    atexit(term_restore);
    resized = 1;

    double speed = 1, sim = now(), last = sim;
    while (!quit) {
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

        if (fetch_poll(0, &ok))
            status = ok ? "elements updated" : "fetch failed";
        if (!file && real - fetched > REFRESH_SEC) {
            fetch_start();
            fetched = real;
        }

        if (scr.w >= 40 && scr.h >= 12) {
            draw(&scr, sim, speed, status);
            screen_flush(&scr);
        } else {
            fputs("\033[H\033[0mterminal too small", stdout);
            fflush(stdout);
        }

        struct pollfd pfd = {STDIN_FILENO, POLLIN, 0};
        int wait = speed == 1 ? 1000 - (int)(fmod(now(), 1.0) * 1000) : 100;
        if (poll(&pfd, 1, wait < 10 ? 10 : wait) <= 0)
            continue;
        char key;
        if (read(STDIN_FILENO, &key, 1) != 1)
            break;
        switch (key) {
        case 'q': quit = 1; break;
        case 'n': case '\t': step_selection(sim, 1); break;
        case 'p': step_selection(sim, -1); break;
        case 'c': step_selection(sim, 0); break;
        case 't': show_tracks = !show_tracks; break;
        case 'l': show_labels = !show_labels; break;
        case ']': speed = speed >= 3600 ? 3600 : speed == 1 ? 60 : speed * 60; break;
        case '[': speed = speed <= 60 ? 1 : speed / 60; break;
        case '0': speed = 1; sim = last = now(); break;
        case 'f':
            if (!file) {
                fetch_start();
                fetched = now();
                status = "fetching elements";
            }
            break;
        }
    }
    term_restore();
    screen_free(&scr);
    return 0;
}
