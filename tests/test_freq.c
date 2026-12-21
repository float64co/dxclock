/* Frequency parsing and selection, on a small hand-made sample. The
 * frequencies are test values, not reference data. */
#include "../src/freq.h"

#include <stdio.h>
#include <string.h>

/* ENTRY builds the JSON for one transmitter, with a nested object to be
 * skipped.
 */
#define ENTRY(id, up, down, desc, alive) \
    "{\"norad_cat_id\":" id ",\"uplink_low\":" up ",\"downlink_low\":" down \
    ",\"mode\":\"FM\",\"description\":\"" desc "\",\"alive\":" alive \
    ",\"status\":\"active\",\"type\":\"Transceiver\",\"x\":{\"urls\":[]}}"

/* load writes text to a scratch file and loads it. */
static int load(const char *text)
{
    const char *path = "tests/freq.tmp";
    FILE *f = fopen(path, "w");
    if (!f)
        return -1;
    fputs(text, f);
    fclose(f);
    int r = freq_load(path);
    remove(path);
    return r;
}

/* main checks that a voice link beats a beacon, dead links are ignored and
 * damaged files are rejected without losing what was loaded before.
 */
int main(void)
{
    const char *good = "[" ENTRY("7", "null", "145800000", "beacon \\\"x\\\"", "true") ","
        ENTRY("7", "145850000", "436795000", "FM Voice CTCSS 67.0 Hz", "true") ","
        ENTRY("8", "1000000", "2000000", "dead", "false") "]";
    char out[80] = "";
    int fail = load(good) != 0;
    const Freq *f = freq_find(7);
    if (f)
        freq_format(f, out, sizeof out);
    fail |= strcmp(out, "up 145.850 dn 436.795 FM PL 67.0") != 0;
    fail |= freq_find(8) != NULL;
    fail |= !freq_nth(7, 1) || freq_nth(7, 2) != NULL;
    fail |= load("[{\"norad_cat_id\":9,") != -1;
    fail |= load("<html>error</html>") != -1;
    fail |= freq_find(7) == NULL;
    printf("freq: %s\n", fail ? "FAIL" : "PASS");
    return fail;
}
