/* Satellite frequencies from the SatNOGS DB transmitter list, a JSON array of
 * flat objects. Only as much JSON is understood as that needs. */
#include "freq.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* MAX_FREQS bounds the links kept, MAX_DEPTH the JSON nesting followed and
 * MAX_BYTES the size of file accepted.
 */
#define MAX_FREQS 8192
#define MAX_DEPTH 8
#define MAX_BYTES (32L << 20)

/* table holds every active link from the last good load, count of them. */
static Freq table[MAX_FREQS];
static int count;

/* skip_space advances past JSON white space. */
static const char *skip_space(const char *p)
{
    while (*p && isspace((unsigned char)*p))
        p++;
    return p;
}

/* read_escape decodes the four hex digits of a \u escape at p into out as
 * UTF-8 and returns the number of bytes written. Surrogate pairs are not
 * combined.
 */
static size_t read_escape(const char *p, char *out)
{
    unsigned c = 0;
    if (sscanf(p, "%4x", &c) != 1 || (c >= 0xd800 && c < 0xe000))
        c = '?';
    if (c < 0x80) {
        out[0] = (char)c;
        return 1;
    }
    if (c < 0x800) {
        out[0] = (char)(0xc0 | c >> 6);
        out[1] = (char)(0x80 | (c & 63));
        return 2;
    }
    out[0] = (char)(0xe0 | c >> 12);
    out[1] = (char)(0x80 | (c >> 6 & 63));
    out[2] = (char)(0x80 | (c & 63));
    return 3;
}

/* read_string copies the JSON string at p into out, truncating it to fit, and
 * returns the position after it, or NULL if it is unterminated. \u escapes
 * are decoded; other escapes give the character after the backslash, or a
 * space for a line break or tab.
 */
static const char *read_string(const char *p, char *out, size_t n)
{
    size_t len = 0;
    if (*p++ != '"')
        return NULL;
    for (; *p && *p != '"'; p++) {
        char c = *p;
        if (c == '\\') {
            if (!(c = *++p))
                return NULL;
            if (c == 'u' && strspn(p + 1, "0123456789abcdefABCDEF") >= 4) {
                char utf[3];
                size_t bytes = read_escape(p + 1, utf);
                if (len + bytes < n) {
                    memcpy(out + len, utf, bytes);
                    len += bytes;
                }
                p += 4;
                continue;
            }
            if (c == 'n' || c == 'r' || c == 't')
                c = ' ';
        }
        if (len + 1 < n)
            out[len++] = c;
    }
    if (n)
        out[len] = 0;
    return *p ? p + 1 : NULL;
}

/* skip_value returns the position after the JSON value at p, whatever its
 * type, or NULL if it is malformed or nested too deeply.
 */
static const char *skip_value(const char *p, int depth)
{
    char none[1];
    p = skip_space(p);
    if (*p == '"')
        return read_string(p, none, 0);
    if (*p != '{' && *p != '[') {
        const char *start = p;
        while (*p && !strchr(",]} \t\r\n", *p))
            p++;
        return p > start ? p : NULL;
    }
    if (depth >= MAX_DEPTH)
        return NULL;
    char close = *p == '{' ? '}' : ']';
    p = skip_space(p + 1);
    while (p && *p != close) {
        if (close == '}') {
            p = read_string(p, none, 0);
            if (!p || *(p = skip_space(p)) != ':')
                return NULL;
            p++;
        }
        p = skip_value(p, depth + 1);
        if (!p)
            return NULL;
        p = skip_space(p);
        if (*p == ',')
            p = skip_space(p + 1);
        else if (*p != close)
            return NULL;
    }
    return p ? p + 1 : NULL;
}

/* contains reports whether text includes word, ignoring case. */
static int contains(const char *text, const char *word)
{
    size_t n = strlen(word);
    for (; *text; text++) {
        size_t i = 0;
        while (i < n && tolower((unsigned char)text[i]) == word[i])
            i++;
        if (i == n)
            return 1;
    }
    return 0;
}

/* rate scores how interesting a link is to a radio amateur, so that one can be
 * chosen per satellite: transponders first, then anything with an uplink, FM
 * voice above data, and the 2 m and 70 cm bands above others.
 */
static int rate(const Freq *f, const char *type, const char *desc)
{
    int score = 0;
    if (f->up_lo > 0)
        score += !strcmp(type, "Transponder") ? 40 : 30;
    if (!strcmp(f->mode, "FM"))
        score += 10;
    if (contains(desc, "voice") || contains(desc, "repeater"))
        score += 5;
    if (contains(desc, "aprs") || contains(desc, "digipeat"))
        score -= 8;
    if ((f->down_lo >= 144e6 && f->down_lo < 148e6) ||
        (f->down_lo >= 430e6 && f->down_lo < 440e6))
        score += 3;
    return score;
}

/* keep appends a link to the table, while there is room. */
static void keep(Freq *t, int *n, const Freq *f)
{
    if (*n < MAX_FREQS)
        t[(*n)++] = *f;
}

/* trim_partial removes an incomplete UTF-8 character from the end of text,
 * as left by truncating it.
 */
static void trim_partial(char *text)
{
    size_t len = strlen(text), lead = len;
    while (lead && (text[lead - 1] & 0xc0) == 0x80)
        lead--;
    if (!lead || !(text[lead - 1] & 0x80))
        return;
    unsigned char c = text[--lead];
    size_t need = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : 2;
    if (len - lead < need)
        text[lead] = 0;
}

/* read_entry parses one transmitter object at p and, if it is alive and has a
 * frequency, offers it to keep. It returns the position after the object, or
 * NULL if it is malformed.
 */
static const char *read_entry(const char *p, Freq *t, int *n)
{
    Freq f = {0};
    char key[24], val[160], type[16] = "", desc[160] = "", status[12] = "";
    int alive = 0;

    if (*p != '{')
        return NULL;
    p = skip_space(p + 1);
    while (*p != '}') {
        p = read_string(p, key, sizeof key);
        if (!p || *(p = skip_space(p)) != ':')
            return NULL;
        p = skip_space(p + 1);
        const char *end = skip_value(p, 1);
        if (!end)
            return NULL;
        val[0] = 0;
        if (*p == '"')
            read_string(p, val, sizeof val);
        else if (*p != '{' && *p != '[')
            snprintf(val, sizeof val, "%.*s", (int)(end - p), p);

        if (!strcmp(key, "norad_cat_id"))
            f.catnum = atoi(val);
        else if (!strcmp(key, "uplink_low"))
            f.up_lo = atof(val);
        else if (!strcmp(key, "uplink_high"))
            f.up_hi = atof(val);
        else if (!strcmp(key, "downlink_low"))
            f.down_lo = atof(val);
        else if (!strcmp(key, "downlink_high"))
            f.down_hi = atof(val);
        else if (!strcmp(key, "mode") && strcmp(val, "null"))
            snprintf(f.mode, sizeof f.mode, "%.11s", val);
        else if (!strcmp(key, "baud"))
            f.baud = atof(val);
        else if (!strcmp(key, "invert"))
            f.invert = !strcmp(val, "true");
        else if (!strcmp(key, "alive"))
            alive = !strcmp(val, "true");
        else if (!strcmp(key, "status"))
            snprintf(status, sizeof status, "%.11s", val);
        else if (!strcmp(key, "type"))
            snprintf(type, sizeof type, "%.15s", val);
        else if (!strcmp(key, "description"))
            snprintf(desc, sizeof desc, "%s", val);

        p = skip_space(end);
        if (*p == ',')
            p = skip_space(p + 1);
        else if (*p != '}')
            return NULL;
    }

    /* the access tone is only given in the free text */
    const char *tone = strstr(desc, "CTCSS ");
    if (tone && isdigit((unsigned char)tone[6]))
        snprintf(f.tone, sizeof f.tone, "%.*s",
                 (int)strspn(tone + 6, "0123456789."), tone + 6);

    if (alive && !strcmp(status, "active") && f.catnum > 0 &&
        (f.up_lo > 0 || f.down_lo > 0)) {
        f.score = rate(&f, type, desc);
        snprintf(f.desc, sizeof f.desc, "%.*s", (int)sizeof f.desc - 1, desc);
        trim_partial(f.desc);
        keep(t, n, &f);
    }
    return p + 1;
}

/* parse reads the whole array into t. It returns -1 unless the text is a
 * complete array, so that a truncated download is rejected.
 */
static int parse(const char *p, Freq *t, int *n)
{
    p = skip_space(p);
    if (*p != '[')
        return -1;
    p = skip_space(p + 1);
    while (*p != ']') {
        p = read_entry(p, t, n);
        if (!p)
            return -1;
        p = skip_space(p);
        if (*p == ',')
            p = skip_space(p + 1);
        else if (*p != ']')
            return -1;
    }
    return 0;
}

/* freq_load replaces the frequency table with the links in the file at path.
 * It returns -1 and keeps the old table if the file cannot be read, is not
 * complete JSON, or holds nothing usable.
 */
int freq_load(const char *path)
{
    static Freq fresh[MAX_FREQS];
    FILE *file = fopen(path, "rb");
    if (!file)
        return -1;
    long size = fseek(file, 0, SEEK_END) ? -1 : ftell(file);
    char *text = size > 0 && size < MAX_BYTES ? malloc(size + 1) : NULL;
    int n = 0, result = -1;
    if (text) {
        rewind(file);
        if (fread(text, 1, size, file) == (size_t)size) {
            text[size] = 0;
            result = parse(text, fresh, &n);
        }
    }
    free(text);
    fclose(file);
    if (result || !n)
        return -1;
    memcpy(table, fresh, n * sizeof *table);
    count = n;
    return 0;
}

/* freq_find returns the highest-rated link for a catalog number, the first of
 * equals, or NULL.
 */
const Freq *freq_find(int catnum)
{
    const Freq *best = NULL;
    for (int i = 0; i < count; i++)
        if (table[i].catnum == catnum && (!best || table[i].score > best->score))
            best = &table[i];
    return best;
}

/* freq_nth returns the nth link listed for a catalog number, counting from 0,
 * or NULL if there are not that many.
 */
const Freq *freq_nth(int catnum, int n)
{
    for (int i = 0; i < count; i++)
        if (table[i].catnum == catnum && !n--)
            return &table[i];
    return NULL;
}

/* band writes a frequency, or a passband, in MHz. */
static int band(char *out, size_t n, const char *label, double lo, double hi)
{
    if (lo <= 0)
        return 0;
    if (hi > lo)
        return snprintf(out, n, "%s %.3f-%.3f ", label, lo / 1e6, hi / 1e6);
    return snprintf(out, n, "%s %.3f ", label, lo / 1e6);
}

/* freq_format writes something like "up 145.850 dn 436.795 FM PL 67.0" into
 * out, which should hold 80 bytes. "inv" marks an inverting transponder.
 * These are the published frequencies, without Doppler correction.
 */
void freq_format(const Freq *f, char *out, size_t n)
{
    char up[32] = "", down[32] = "";
    band(up, sizeof up, "up", f->up_lo, f->up_hi);
    band(down, sizeof down, "dn", f->down_lo, f->down_hi);
    snprintf(out, n, "%s%s%s%s%s%s", up, down, f->mode,
             f->invert ? " inv" : "", f->tone[0] ? " PL " : "", f->tone);
}
