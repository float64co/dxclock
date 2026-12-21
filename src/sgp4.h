/* sgp4.h declares orbit propagation from two-line element sets. The
 * functions are described fully in sgp4.c.
 */
#ifndef SGP4_H
#define SGP4_H

/* Sat is one satellite: its elements as parsed, followed by the constants
 * sat_init() derives from them.
 */
typedef struct {
    char name[25];
    int catnum;
    double epoch;               /* unix seconds */
    double bstar, incl, node, ecc, argp, ma, n; /* radians, rad/min */
    int deep;                   /* period >= 225 min: J2 Kepler, not SGP4 */

    /* derived by sat_init() */
    int simple;
    double ao, con41, x1mth2, x7thm1, cosio, sinio, eta, cc1, cc4, cc5;
    double mdot, argpdot, nodedot, omgcof, xmcof, nodecf, t2cof, t3cof;
    double t4cof, t5cof, xlcof, aycof, delmo, sinmao, d2, d3, d4;
} Sat;

/* sat_parse reads one element set; 0 on success. */
int sat_parse(Sat *s, const char *name, const char *l1, const char *l2);

/* sat_propagate gives the TEME position in km, tsince minutes after the
 * element epoch; 0 on success. */
int sat_propagate(const Sat *s, double tsince, double r[3]);

#endif
