/* Sample case from Spacetrack Report #3. */
#include "../src/sgp4.h"

#include <math.h>
#include <stdio.h>

/* main propagates the Spacetrack Report #3 sample satellite and fails if any
 * position differs from the published one by more than 1 km.
 */
int main(void)
{
    const char *l1 = "1 88888U          80275.98708465  .00073094  13844-3  66816-4 0    8";
    const char *l2 = "2 88888  72.8435 115.9689 0086731  52.6988 110.5714 16.05824518  105";
    const double want[][4] = {
        {0,    2328.97048951, -5995.22076416, 1719.97067261},
        {360,  2456.10705566, -6071.93853760, 1222.89727783},
        {720,  2567.56195068, -6112.50384522,  713.96397400},
        {1080, 2663.09078980, -6115.48229980,  196.39640427},
        {1440, 2742.55133057, -6079.67144775, -326.38095856},
    };
    Sat s;
    int fail = 0;

    /* the report's sample lines have short checksum fields */
    char a[80], b[80];
    for (int i = 0; i < 2; i++) {
        char *d = i ? b : a;
        int sum = 0;
        snprintf(d, 80, "%-68.68s", i ? l2 : l1);
        for (int k = 0; k < 68; k++)
            sum += d[k] >= '0' && d[k] <= '9' ? d[k] - '0' : d[k] == '-';
        d[68] = '0' + sum % 10;
        d[69] = 0;
    }
    if (sat_parse(&s, "TEST", a, b)) {
        puts("parse failed");
        return 1;
    }
    for (int i = 0; i < 5; i++) {
        double r[3];
        if (sat_propagate(&s, want[i][0], r)) {
            puts("propagate failed");
            return 1;
        }
        double err = hypot(hypot(r[0] - want[i][1], r[1] - want[i][2]), r[2] - want[i][3]);
        printf("t=%5.0f min  error %.4f km\n", want[i][0], err);
        fail |= err > 1.0;
    }
    puts(fail ? "FAIL" : "PASS");
    return fail;
}
