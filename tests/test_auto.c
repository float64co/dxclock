/* Exercise selection at fixed simulated times without fetching elements. */
#define main dxclock_main
#include "../src/main.c"
#undef main
#include <assert.h>

int main(void)
{
    const char *l1 = "1 25544U 98067A   24001.50000000  .00012345  00000-0  22345-3 0  9996";
    const char *l2 = "2 25544  51.6400 100.0000 0005000  45.0000  30.0000 15.50000000123452";
    assert(!sat_parse(&sats[0], "A", l1, l2));
    sats[1] = sats[0];
    sats[1].epoch += 180;
    nsats = 2;
    double t = sats[0].epoch, speed = 1, last = t;
    Pos p;
    assert(!sat_position(sats, t, &p));
    qth_lat = p.lat;
    qth_lon = p.lon;
    handle_key('C', &speed, &t, &last);
    assert(auto_select);
    follow_sky(t);
    assert(sel == 0);
    follow_sky(t + 180);
    assert(sel == 1);
    follow_sky(t + 900);
    assert(rise.idx >= 0 && sel == rise.idx && rise.until > t + 900);
    double first = rise.until;
    follow_sky(t + 901);
    assert(rise.from == t + 900);
    follow_sky(t + 899);
    assert(rise.from == t + 899 && fabs(rise.until - first) < 2);
    handle_key('C', &speed, &t, &last);
    assert(!auto_select);
    for (const char *k = "cnp/"; *k; k++) {
        handle_key('C', &speed, &t, &last);
        handle_key(*k, &speed, &t, &last);
        assert(!auto_select);
    }
    puts("AUTO selection OK");
    return 0;
}
