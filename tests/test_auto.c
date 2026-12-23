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

    double t = sats[0].epoch, speed = 1, last = t;
    assert(auto_select == OFF);
    const char modes[] = "CE";
    for (const char *m = modes; *m; m++) {
        handle_key(*m, &speed, &t, &last);
        update_selection(t);
        assert(sel == -1);
        handle_key(*m, &speed, &t, &last);
        assert(auto_select == OFF);
    }

    nsats = 2;
    Pos p;
    assert(!sat_position(sats, t, &p));
    qth_lat = p.lat;
    qth_lon = p.lon;
    handle_key('E', &speed, &t, &last);
    assert(auto_select == ELEVATION);
    update_selection(t);
    assert(sel == 0);
    update_selection(t + 180);
    assert(sel == 1);
    update_selection(t + 900);
    assert(rise.idx >= 0 && sel == rise.idx && rise.until > t + 900);
    double first = rise.until;
    update_selection(t + 901);
    assert(rise.from == t + 900);
    update_selection(t + 899);
    assert(rise.from == t + 899 && fabs(rise.until - first) < 2);
    handle_key('C', &speed, &t, &last);
    assert(auto_select == CLOSEST);
    update_selection(t);
    assert(sel == 0);
    update_selection(t + 180);
    assert(sel == 1);

    /* A higher orbit can put the farther satellite higher in the sky. */
    const char *high = "2 25544  51.6400 100.0000 0005000  45.0000  40.0000  2.00000000123454";
    assert(!sat_parse(&sats[1], "B", l1, high));
    t += 30;
    update_selection(t);
    assert(sel == 0);
    handle_key('E', &speed, &t, &last);
    assert(auto_select == ELEVATION);
    update_selection(t);
    assert(sel == 1);
    handle_key('c', &speed, &t, &last);
    assert(auto_select == OFF && sel == 0);

    const int manual[] = {'c', 'n', 'p', '\t', KEY_RIGHT, KEY_DOWN, KEY_LEFT, KEY_UP, '/'};
    for (const char *m = modes; *m; m++) {
        for (size_t i = 0; i < sizeof manual / sizeof *manual; i++) {
            handle_key(*m, &speed, &t, &last);
            handle_key(manual[i], &speed, &t, &last);
            assert(auto_select == OFF);
            if (search.active)
                search_key(KEY_ESC, t);
        }
    }
    puts("AUTO selection OK");
    return 0;
}
