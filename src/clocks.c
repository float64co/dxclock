/* The row of city clocks: layout, drawing, the editor with its searchable city
 * list, and the saved configuration. */
#include "clocks.h"
#include "geo.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* MAX_CITIES and MAX_ZONES bound the row and the city list, CELL_W is the
 * width of one clock in columns, ZONEINFO is the system time zone database
 * and EDIT_BG is the editor's highlight colour.
 */
#define MAX_CITIES 16
#define MAX_ZONES 600
#define CELL_W 13
#define ZONEINFO "/usr/share/zoneinfo"
#define EDIT_BG 0x005fd7

/* City is one clock: the name shown and its time zone. */
typedef struct {
    char label[32], tz[48];
} City;

/* cities is the clock row, initially the default one, and ncities its
 * length.
 */
static City cities[MAX_CITIES] = {
    {"Honolulu", "Pacific/Honolulu"},   {"Los Angeles", "America/Los_Angeles"},
    {"Chicago", "America/Chicago"},     {"New York", "America/New_York"},
    {"UTC", "UTC"},                     {"London", "Europe/London"},
    {"Berlin", "Europe/Berlin"},        {"Delhi", "Asia/Kolkata"},
    {"Tokyo", "Asia/Tokyo"},            {"Sydney", "Australia/Sydney"},
};
static int ncities = 10;
static int fixed;       /* the user chose the row: show it exactly as it is */
static int from_args;   /* the row came from -c, so edits are not saved */

/* CLOSED, ROW and LIST are the editor's states: not editing, choosing a
 * clock, and choosing a city for it. mode holds the current one.
 */
enum { CLOSED, ROW, LIST };
static int mode = CLOSED;
static int chosen;      /* index into cities[] of the highlighted clock */
static const char *notice = "";

/* Zone is one entry of the city list. */
typedef struct {
    char label[32], tz[48], country[48];
    long offset;    /* seconds ahead of UTC when the list was opened */
} Zone;

/* zones is the city list, loaded on first use. matches holds the indices of
 * those that fit the search box.
 */
static Zone zones[MAX_ZONES];
static int nzones;
static int matches[MAX_ZONES], nmatches;
static int cursor, top, page = 10; /* list position and scrolling */
static char query[32];

/* extra lists cities that have no time zone of their own, with the zone each
 * keeps and where it is, along with UTC.
 */
static const struct {
    const char *label, *tz, *country;
    double lat, lon;
} extra[] = {
    {"UTC", "UTC", "", 0, 0},
    {"Abu Dhabi", "Asia/Dubai", "United Arab Emirates", 24.45, 54.38},
    {"Abuja", "Africa/Lagos", "Nigeria", 9.06, 7.5},
    {"Ankara", "Europe/Istanbul", "Turkey", 39.93, 32.86},
    {"Astana", "Asia/Almaty", "Kazakhstan", 51.17, 71.45},
    {"Bern", "Europe/Zurich", "Switzerland", 46.95, 7.45},
    {"Cape Town", "Africa/Johannesburg", "South Africa", -33.92, 18.42},
    {"Dodoma", "Africa/Dar_es_Salaam", "Tanzania", -6.17, 35.74},
    {"Hanoi", "Asia/Ho_Chi_Minh", "Vietnam", 21.03, 105.85},
    {"Naypyidaw", "Asia/Yangon", "Myanmar", 19.76, 96.08},
    {"Quito", "America/Guayaquil", "Ecuador", -0.18, -78.47},
    {"Rabat", "Africa/Casablanca", "Morocco", 34.02, -6.84},
    {"Sucre", "America/La_Paz", "Bolivia", -19.04, -65.26},
    {"Yaounde", "Africa/Douala", "Cameroon", 3.87, 11.52},
    {"Beijing", "Asia/Shanghai", "China", 39.9, 116.41},
    {"Brasilia", "America/Sao_Paulo", "Brazil", -15.79, -47.88},
    {"Canberra", "Australia/Sydney", "Australia", -35.28, 149.13},
    {"Delhi", "Asia/Kolkata", "India", 28.61, 77.21},
    {"Islamabad", "Asia/Karachi", "Pakistan", 33.69, 73.06},
    {"Manchester", "Europe/London", "Britain (UK)", 53.48, -2.24},
    {"Ottawa", "America/Toronto", "Canada", 45.42, -75.7},
    {"Pretoria", "Africa/Johannesburg", "South Africa", -25.75, 28.19},
    {"Washington DC", "America/New_York", "United States", 38.91, -77.04},
    {"Wellington", "Pacific/Auckland", "New Zealand", -41.29, 174.78},
};

/* set_tz makes tz the time zone used by localtime_r. It changes the process
 * environment, so callers set it back to UTC when done.
 */
void set_tz(const char *tz)
{
    setenv("TZ", tz, 1);
    tzset();
}

/* squash copies text in lower case without spaces or punctuation, so that a
 * search for "so50" finds "SO-50" and "newyork" finds "New York".
 */
void squash(char *out, size_t n, const char *text)
{
    size_t len = 0;
    for (; *text && len + 1 < n; text++)
        if (isalnum((unsigned char)*text))
            out[len++] = tolower((unsigned char)*text);
    out[len] = 0;
}

/* clocks_zone_exists reports whether tz names an installed time zone, or looks
 * like a POSIX TZ rule (which contains digits). Without this check a misspelt
 * zone would silently show UTC.
 */
int clocks_zone_exists(const char *tz)
{
    char path[300];
    snprintf(path, sizeof path, ZONEINFO "/%s", tz);
    struct stat st;
    if (!stat(path, &st)) /* "America" is a directory, not a zone */
        return *tz && S_ISREG(st.st_mode);
    return strpbrk(tz, "0123456789") != NULL;
}

/* set_city fills in one entry of the row, truncating over-long text. */
static void set_city(City *c, const char *label, const char *tz)
{
    snprintf(c->label, sizeof c->label, "%s", label);
    snprintf(c->tz, sizeof c->tz, "%s", tz);
}

/* clocks_add appends a clock from the command line. The first one replaces the
 * whole row. It returns -1 if the row is full.
 */
int clocks_add(const char *label, const char *tz)
{
    if (!from_args) {
        from_args = fixed = 1;
        ncities = 0;
    }
    if (ncities >= MAX_CITIES)
        return -1;
    set_city(&cities[ncities++], label, tz);
    return 0;
}

/* config_path writes the name of the saved layout into out, under
 * $XDG_CONFIG_HOME or ~/.config, creating the directories if make is set.
 */
static void config_path(char *out, size_t n, int make)
{
    const char *x = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
    char dir[440];
    if (x && *x)
        snprintf(dir, sizeof dir, "%s", x);
    else
        snprintf(dir, sizeof dir, "%s/.config", home ? home : ".");
    if (make)
        mkdir(dir, 0755);
    strncat(dir, "/dxclock", sizeof dir - strlen(dir) - 1);
    if (make)
        mkdir(dir, 0755);
    snprintf(out, n, "%s/clocks", dir);
}

/* clocks_load replaces the default row with the saved one, if there is one.
 * The file holds a "Label=Area/City" line per clock; blank lines, comments and
 * unknown zones are skipped. A file with no usable line changes nothing.
 */
void clocks_load(void)
{
    char path[480], line[128];
    config_path(path, sizeof path, 0);
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    City saved[MAX_CITIES];
    int n = 0;
    while (n < MAX_CITIES && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *eq = strrchr(line, '=');
        if (line[0] == '#' || !eq)
            continue;
        *eq = 0;
        if (clocks_zone_exists(eq + 1))
            set_city(&saved[n++], line, eq + 1);
    }
    fclose(f);
    if (n) {
        memcpy(cities, saved, n * sizeof *saved);
        ncities = n;
        fixed = 1;
    }
}

/* save writes the row to the configuration file, by way of a temporary file so
 * that a failure cannot leave half a layout behind. It returns -1 on failure.
 */
static int save(void)
{
    char path[480], tmp[500];
    config_path(path, sizeof path, 1);
    snprintf(tmp, sizeof tmp, "%s.%ld.new", path, (long)getpid());
    FILE *f = fopen(tmp, "w");
    if (!f)
        return -1;
    fputs("# dxclock clock row: Label=Area/City, west to east\n", f);
    for (int i = 0; i < ncities; i++)
        fprintf(f, "%s=%s\n", cities[i].label, cities[i].tz);
    if (fclose(f) || rename(tmp, path)) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

/* london_is_gmt reports whether London is on GMT rather than British Summer
 * Time at time tt.
 */
static int london_is_gmt(time_t tt)
{
    struct tm tm;
    set_tz("Europe/London");
    localtime_r(&tt, &tm);
    set_tz("UTC");
    return !tm.tm_isdst;
}

/* read_angle parses one half of an ISO 6709 position, such as "+404251" or
 * "-0740023": a sign, degrees in the given number of digits, minutes and
 * perhaps seconds. It returns the position after it.
 */
static const char *read_angle(const char *p, int digits, double *out)
{
    int sign = *p++ == '-' ? -1 : 1;
    double v = 0, unit = 1;
    for (int width = digits; isdigit((unsigned char)*p); width = 2, unit /= 60) {
        int part = 0;
        for (int i = 0; i < width && isdigit((unsigned char)*p); i++)
            part = part * 10 + *p++ - '0';
        v += part * unit;
    }
    *out = sign * v;
    return p;
}

/* zone_position looks up the coordinates of a zone's city in the system time
 * zone table. It returns 0 if the zone is not listed.
 */
static int zone_position(const char *name, double *lat, double *lon)
{
    FILE *f = fopen(ZONEINFO "/zone.tab", "r");
    if (!f)
        return 0;
    char line[256];
    int found = 0;
    while (!found && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *coords = strchr(line, '\t');
        char *tz = coords ? strchr(coords + 1, '\t') : NULL;
        if (line[0] == '#' || !tz)
            continue;
        tz++;
        tz[strcspn(tz, "\t")] = 0;
        if (!strcmp(tz, name)) {
            read_angle(read_angle(coords + 1, 2, lat), 3, lon);
            found = 1;
        }
    }
    fclose(f);
    return found;
}

/* find_place looks up where a clock's city is: among the extra cities if both
 * its name and zone match, and otherwise by zone in the system table, following
 * a link such as Europe/Belfast to the zone it stands for. It
 * returns 0 if the place is unknown, as for UTC or a POSIX TZ rule.
 */
static int find_place(const City *c, double *lat, double *lon)
{
    for (size_t i = 0; i < sizeof extra / sizeof *extra; i++)
        if (!strcmp(c->label, extra[i].label) && !strcmp(c->tz, extra[i].tz)) {
            *lat = extra[i].lat;
            *lon = extra[i].lon;
            return strcmp(c->tz, "UTC") != 0;
        }
    if (zone_position(c->tz, lat, lon))
        return 1;
    char path[300];
    snprintf(path, sizeof path, ZONEINFO "/%s", c->tz);
    char *real = realpath(path, NULL);
    size_t skip = strlen(ZONEINFO "/");
    int found = real && !strncmp(real, ZONEINFO "/", skip) &&
                zone_position(real + skip, lat, lon);
    free(real);
    return found;
}

/* place is find_place with the answers remembered, as the row is redrawn every
 * second.
 */
static int place(const City *c, double *lat, double *lon)
{
    static struct {
        City city;
        double lat, lon;
        int found;
    } seen[MAX_CITIES * 2];
    static int count, next;
    for (int i = 0; i < count; i++)
        if (!strcmp(seen[i].city.label, c->label) && !strcmp(seen[i].city.tz, c->tz)) {
            *lat = seen[i].lat;
            *lon = seen[i].lon;
            return seen[i].found;
        }
    int i = next++ % (MAX_CITIES * 2);
    if (count < MAX_CITIES * 2)
        count++;
    seen[i].city = *c;
    seen[i].lat = seen[i].lon = 0;
    seen[i].found = find_place(c, &seen[i].lat, &seen[i].lon);
    *lat = seen[i].lat;
    *lon = seen[i].lon;
    return seen[i].found;
}

/* sun_color returns the colour for a clock: white while the sun is up, orange
 * in civil twilight and blue at night, matching the map. If the city's
 * position is unknown it guesses day from 07:00 to 19:00 local time.
 */
static uint32_t sun_color(const City *c, double t, int hour)
{
    double lat, lon, slat, slon;
    if (!place(c, &lat, &lon))
        return hour >= 7 && hour < 19 ? 0xffffff : 0x7d93c0;
    subsolar(t, &slat, &slon);
    double up = sin(lat * DEG) * sin(slat * DEG) +
                cos(lat * DEG) * cos(slat * DEG) * cos((lon - slon) * DEG);
    double el = asin(fmax(-1, fmin(1, up))) / DEG;
    /* sunrise and sunset are at -0.83, allowing for refraction */
    return el > -0.83 ? 0xffffff : el > -6 ? 0xe89050 : 0x7d93c0;
}

/* layout decides which clocks fit across width columns at time tt. It fills
 * shown with what each slot displays and index with the entry of cities[] that
 * the slot stands for, and returns the number of slots.
 *
 * A narrow terminal gets an evenly spread subset. While London is on GMT, the
 * untouched default row shows Brasilia in place of the separate UTC clock, or
 * London itself there if it was squeezed out.
 */
static int layout(int width, time_t tt, const City **shown, int *index)
{
    static const City brasilia = {"Brasilia", "America/Sao_Paulo"};
    static const City gmt = {"London", "Europe/London"};
    int fit = width / CELL_W, london = 0;
    if (fit > ncities)
        fit = ncities;
    for (int i = 0; i < fit; i++) {
        index[i] = fit == ncities ? i : i * ncities / fit;
        shown[i] = &cities[index[i]];
        london |= !strcmp(shown[i]->tz, "Europe/London");
    }
    if (!fixed && london_is_gmt(tt))
        for (int i = 0; i < fit; i++)
            if (!strcmp(shown[i]->tz, "UTC"))
                shown[i] = london ? &brasilia : &gmt;
    return fit;
}

/* slot_of returns the slot standing for cities[] entry k, or -1. */
static int slot_of(const int *index, int fit, int k)
{
    for (int i = 0; i < fit; i++)
        if (index[i] == k)
            return i;
    return -1;
}

/* middle_slot returns the slot to highlight first: the London or UTC clock
 * nearest the centre of the row, or failing that the central one.
 */
static int middle_slot(const City **shown, int fit)
{
    int best = fit / 2, distance = fit + 1;
    for (int i = 0; i < fit; i++)
        if (!strcmp(shown[i]->tz, "UTC") || !strcmp(shown[i]->tz, "Europe/London")) {
            int d = abs(2 * i - (fit - 1));
            if (d < distance) {
                best = i;
                distance = d;
            }
        }
    return best;
}

/* clip copies at most max characters of UTF-8 text into out without splitting
 * a character, and returns how many it copied.
 */
static int clip(char *out, size_t n, const char *text, int max)
{
    int chars = 0;
    size_t len = 0;
    for (; text[len] && len + 1 < n; len++) {
        if ((text[len] & 0xc0) != 0x80) { /* starts a character */
            if (chars == max)
                break;
            chars++;
        }
        out[len] = text[len];
    }
    out[len] = 0;
    return chars;
}

/* day_offset returns +1 or -1 if the date of loc is after or before that of
 * utc, and 0 if they are the same day.
 */
static int day_offset(const struct tm *loc, const struct tm *utc)
{
    if (loc->tm_year != utc->tm_year)
        return loc->tm_year > utc->tm_year ? 1 : -1;
    return (loc->tm_yday > utc->tm_yday) - (loc->tm_yday < utc->tm_yday);
}

/* clocks_draw draws the key help at row y and the clocks on the two rows
 * below. Clocks are coloured by the sun over each city (see sun_color), except
 * the UTC reference, which is yellow; and +1 or -1 marks a date differing from the UTC date. In the editor
 * the highlighted clock is shown on blue.
 */
void clocks_draw(Screen *s, int y, double t)
{
    screen_fill_row(s, y, 0x2500, 0x34445c, BAR_BG);
    screen_fill_row(s, y + 1, ' ', 0, BAR_BG);
    screen_fill_row(s, y + 2, ' ', 0, BAR_BG);
    if (mode == CLOSED)
        screen_text(s, 2, y, " q quit  arrows sat  enter info  c closest  / search  t tracks  l labels  m theme"
                    "  [ ] warp  0 now  f fetch  e clocks ", 0x708090, BAR_BG);
    else
        screen_text(s, 2, y, " EDIT CLOCKS  \xe2\x86\x90/\xe2\x86\x92 choose  Enter change"
                    "  q/Esc/Backspace done ", 0xffffff, EDIT_BG);
    if (*notice)
        screen_text(s, s->w - (int)strlen(notice) - 2, y, notice, 0xff8080, BAR_BG);

    time_t tt = (time_t)floor(t);
    struct tm utc, loc;
    gmtime_r(&tt, &utc);
    const City *shown[MAX_CITIES];
    int index[MAX_CITIES];
    int fit = layout(s->w, tt, shown, index);
    if (fit < 1)
        return;
    /* a resize can hide the highlighted clock */
    if (mode != CLOSED && slot_of(index, fit, chosen) < 0)
        chosen = index[middle_slot(shown, fit)];
    int gmt = london_is_gmt(tt);

    for (int i = 0; i < fit; i++) {
        const City *c = shown[i];
        set_tz(c->tz);
        localtime_r(&tt, &loc);
        int x = i * s->w / fit + (s->w / fit - CELL_W) / 2;
        int day = day_offset(&loc, &utc);
        int is_utc = !strcmp(c->tz, "UTC") || (gmt && !strcmp(c->tz, "Europe/London"));
        uint32_t fg = is_utc ? 0xffe14d : sun_color(c, t, loc.tm_hour);
        uint32_t name_fg = 0x8aa0b8, bg = BAR_BG;
        if (mode != CLOSED && index[i] == chosen) {
            fg = name_fg = 0xffffff;
            bg = EDIT_BG;
            for (int dx = 0; dx < CELL_W; dx++) {
                screen_put(s, x + dx, y + 1, ' ', fg, bg);
                screen_put(s, x + dx, y + 2, ' ', fg, bg);
            }
        }
        char buf[64], date[8] = "";
        int chars = clip(buf, sizeof buf, c->label, CELL_W - 1);
        screen_text(s, x + (CELL_W - chars) / 2, y + 1, buf, name_fg, bg);
        if (day)
            snprintf(date, sizeof date, " %+d", day);
        snprintf(buf, sizeof buf, "%02d:%02d:%02d%s", loc.tm_hour, loc.tm_min,
                 loc.tm_sec, date);
        screen_text(s, x + (CELL_W - 8) / 2, y + 2, buf, fg, bg);
    }
    set_tz("UTC");
}

/* clocks_edit_start opens the editor with the middle clock highlighted. */
void clocks_edit_start(int width, double t)
{
    const City *shown[MAX_CITIES];
    int index[MAX_CITIES];
    int fit = layout(width, (time_t)floor(t), shown, index);
    if (fit < 1)
        return;
    chosen = index[middle_slot(shown, fit)];
    mode = ROW;
    notice = "";
}

/* clocks_editing reports whether the editor is open, in either view. */
int clocks_editing(void)
{
    return mode != CLOSED;
}

/* clocks_picking reports whether the city list is showing. */
int clocks_picking(void)
{
    return mode == LIST;
}

/* add_zone appends a city to the list. An empty label is made from the last
 * part of the zone name, so that "America/New_York" reads "New York".
 */
static void add_zone(const char *label, const char *tz, const char *country)
{
    if (nzones >= MAX_ZONES || !clocks_zone_exists(tz))
        return;
    Zone *z = &zones[nzones++];
    const char *slash = strrchr(tz, '/');
    snprintf(z->label, sizeof z->label, "%s",
             *label ? label : slash ? slash + 1 : tz);
    for (char *p = z->label; *p; p++)
        if (*p == '_')
            *p = ' ';
    snprintf(z->tz, sizeof z->tz, "%s", tz);
    snprintf(z->country, sizeof z->country, "%s", country);
}

/* country_name looks up a two-letter code in the system's country table. */
static void country_name(const char *code, char *out, size_t n)
{
    char line[128];
    out[0] = 0;
    FILE *f = fopen(ZONEINFO "/iso3166.tab", "r");
    if (!f)
        return;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, code, 2) && line[2] == '\t') {
            line[strcspn(line, "\r\n")] = 0;
            snprintf(out, n, "%.47s", line + 3);
            break;
        }
    fclose(f);
}

/* by_time is the qsort comparison for the city list: furthest behind UTC
 * first, and by name among cities that keep the same time.
 */
static int by_time(const void *a, const void *b)
{
    const Zone *x = a, *y = b;
    if (x->offset != y->offset)
        return x->offset < y->offset ? -1 : 1;
    return strcmp(x->label, y->label);
}

/* sort_zones puts the city list in order of the time each shows at tt. It is
 * redone each time the list opens, as daylight saving moves cities around.
 */
static void sort_zones(time_t tt)
{
    for (int i = 0; i < nzones; i++) {
        struct tm tm;
        set_tz(zones[i].tz);
        localtime_r(&tt, &tm);
        zones[i].offset = tm.tm_gmtoff;
    }
    set_tz("UTC");
    qsort(zones, nzones, sizeof *zones, by_time);
}

/* load_zones builds the city list, once, from the system time zone table. A
 * cities in extra are added first.
 */
static void load_zones(void)
{
    if (nzones)
        return;
    for (size_t i = 0; i < sizeof extra / sizeof *extra; i++)
        add_zone(extra[i].label, extra[i].tz, extra[i].country);

    char line[256], country[48];
    FILE *f = fopen(ZONEINFO "/zone.tab", "r");
    if (f) {
        while (fgets(line, sizeof line, f)) {
            line[strcspn(line, "\r\n")] = 0;
            if (line[0] == '#')
                continue;
            /* code, coordinates, zone, optional comment */
            char *coords = strchr(line, '\t');
            char *tz = coords ? strchr(coords + 1, '\t') : NULL;
            if (!tz)
                continue;
            tz++;
            tz[strcspn(tz, "\t")] = 0;
            country_name(line, country, sizeof country);
            add_zone("", tz, country);
        }
        fclose(f);
    }
}

/* filter rebuilds the list of matches for the search box, looking in the city,
 * country and zone names. Cities whose name starts with the text come first;
 * otherwise the list keeps its time order.
 */
static void filter(void)
{
    char want[32], hay[160], label[32];
    squash(want, sizeof want, query);
    nmatches = 0;
    for (int prefix = 1; prefix >= 0; prefix--)
        for (int i = 0; i < nzones; i++) {
            char all[140];
            squash(label, sizeof label, zones[i].label);
            snprintf(all, sizeof all, "%.31s %.47s %.47s", zones[i].label,
                     zones[i].country, zones[i].tz);
            squash(hay, sizeof hay, all);
            int starts = *want && !strncmp(label, want, strlen(want));
            if (starts == prefix && strstr(hay, want))
                matches[nmatches++] = i;
        }
    cursor = top = 0;
}

/* open_list shows the city list, starting at the highlighted clock's city. */
static void open_list(double t)
{
    load_zones();
    sort_zones((time_t)floor(t));
    query[0] = 0;
    filter();
    for (int i = 0; i < nmatches; i++)
        if (!strcmp(zones[matches[i]].tz, cities[chosen].tz)) {
            cursor = i;
            if (!strcmp(zones[matches[i]].label, cities[chosen].label))
                break;
        }
    mode = LIST;
}

/* pick puts the city under the cursor into the highlighted slot and saves the
 * row. The first choice pins the row as it looks on a wide screen, so that the
 * seasonal Brasilia swap no longer changes it.
 */
static void pick(double t)
{
    const Zone *z = &zones[matches[cursor]];
    if (!fixed && london_is_gmt((time_t)floor(t)))
        for (int i = 0; i < ncities; i++)
            if (!strcmp(cities[i].tz, "UTC"))
                set_city(&cities[i], "Brasilia", "America/Sao_Paulo");
    fixed = 1;
    set_city(&cities[chosen], z->label, z->tz);
    if (from_args)
        notice = "not saved: -c is in use";
    else
        notice = save() ? "could not save the layout" : "";
}

/* list_key handles a key in the city list. Typing edits the search box; Esc,
 * or Backspace on an empty box, returns to the row without changing anything.
 */
static void list_key(int key, double t)
{
    size_t len = strlen(query);
    int move = 0;
    switch (key) {
    case KEY_ESC:
        mode = ROW;
        return;
    case '\r': case '\n':
        if (nmatches) {
            pick(t);
            mode = ROW;
        }
        return;
    case KEY_UP:        move = -1; break;
    case KEY_DOWN:      move = 1; break;
    case KEY_PAGE_UP:   move = -page; break;
    case KEY_PAGE_DOWN: move = page; break;
    case KEY_HOME:      move = -MAX_ZONES; break;
    case KEY_END:       move = MAX_ZONES; break;
    case 127: case '\b':
        if (!len) {
            mode = ROW;
            return;
        }
        query[len - 1] = 0;
        filter();
        return;
    default:
        if (key >= ' ' && key <= '~' && len + 1 < sizeof query) {
            query[len] = (char)key;
            query[len + 1] = 0;
            filter();
        }
        return;
    }
    cursor += move;
    if (cursor >= nmatches)
        cursor = nmatches - 1;
    if (cursor < 0)
        cursor = 0;
}

/* clocks_key handles a key while the editor is open. On the row, the arrows
 * move the highlight, Enter opens the city list, and q, Esc or Backspace leave
 * the editor. width is the screen width, which decides what is visible.
 */
void clocks_key(int key, int width, double t)
{
    if (mode == LIST) {
        list_key(key, t);
        return;
    }
    const City *shown[MAX_CITIES];
    int index[MAX_CITIES];
    int fit = layout(width, (time_t)floor(t), shown, index);
    int slot = slot_of(index, fit, chosen);
    switch (key) {
    case 'q': case KEY_ESC: case 127: case '\b':
        mode = CLOSED;
        notice = "";
        break;
    case KEY_LEFT:
        if (fit)
            chosen = index[(slot + fit - 1) % fit];
        break;
    case KEY_RIGHT:
        if (fit)
            chosen = index[(slot + 1) % fit];
        break;
    case '\r': case '\n':
        open_list(t);
        break;
    }
}

/* clocks_draw_picker fills the screen with the search box and the city list,
 * each city with its current time.
 */
void clocks_draw_picker(Screen *s, double t)
{
    for (int y = 0; y < s->h; y++)
        screen_fill_row(s, y, ' ', 0, BAR_BG);
    char line[256];
    snprintf(line, sizeof line, " Replace %s", cities[chosen].label);
    screen_text(s, 1, 0, line, 0xffffff, BAR_BG);
    snprintf(line, sizeof line, " Search: %s_ ", query);
    screen_text(s, 1, 1, line, 0xffffff, EDIT_BG);
    screen_text(s, 1, s->h - 1, "\xe2\x86\x91/\xe2\x86\x93 PgUp PgDn move   Enter"
                " choose   Esc back", 0x708090, BAR_BG);

    page = s->h - 4;
    if (cursor < top)
        top = cursor;
    if (cursor >= top + page)
        top = cursor - page + 1;
    if (!nmatches)
        screen_text(s, 2, 3, "no match", 0xff8080, BAR_BG);

    time_t tt = (time_t)floor(t);
    struct tm utc;
    gmtime_r(&tt, &utc);
    for (int row = 0; row < page && top + row < nmatches; row++) {
        const Zone *z = &zones[matches[top + row]];
        struct tm tm;
        set_tz(z->tz);
        localtime_r(&tt, &tm);
        int day = day_offset(&tm, &utc);
        snprintf(line, sizeof line, " %02d:%02d %-2s  %-22.22s %-30.30s %s ",
                 tm.tm_hour, tm.tm_min, day > 0 ? "+1" : day < 0 ? "-1" : "",
                 z->label, z->country, z->tz);
        int here = top + row == cursor;
        screen_text(s, 1, 3 + row, line, here ? 0xffffff : 0xb8c4d4,
                    here ? EDIT_BG : BAR_BG);
    }
    set_tz("UTC");
}
