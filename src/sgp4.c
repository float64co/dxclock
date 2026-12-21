/* Near-earth SGP4 (Spacetrack Report #3, as revised by Vallado et al.),
 * WGS-72 constants. Deep-space objects get a J2 secular Kepler orbit, which
 * is plenty for plotting on a map but not for pointing a dish. */
#include "sgp4.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* PI and TAU are a half and a whole turn in radians. RE (Earth radius, km),
 * MU (gravitational parameter, km^3/s^2) and J2 to J4 (zonal harmonics) are
 * the WGS-72 values that element sets are fitted with.
 */
#define PI 3.14159265358979323846
#define TAU (2 * PI)
#define RE 6378.135
#define MU 398600.8
#define J2 0.001082616
#define J3 (-0.00000253881)
#define J4 (-0.00000165597)

/* xke returns the square root of the Earth's gravitational parameter in
 * SGP4's units of Earth radii and minutes.
 */
static double xke(void) { return 60.0 / sqrt(RE * RE * RE / MU); }

/* field reads the number in the fixed-width column of an element line
 * starting at col.
 */
static double field(const char *line, int col, int len)
{
    char buf[24];
    memcpy(buf, line + col, len);
    buf[len] = 0;
    return atof(buf);
}

/* expfield reads the TLE's compact exponent notation, with its implied
 * decimal point: "-11606-4" means -0.11606e-4.
 */
static double expfield(const char *p)
{
    char buf[16];
    snprintf(buf, sizeof buf, "%c.%.5se%.2s", p[0] == '-' ? '-' : '+', p + 1, p + 6);
    return atof(buf);
}

/* checksum_ok verifies an element line's length and its final digit: the sum
 * of all digits, counting each minus sign as 1, modulo 10.
 */
static int checksum_ok(const char *l)
{
    int sum = 0;
    if (strlen(l) < 69)
        return 0;
    for (int i = 0; i < 68; i++) {
        if (l[i] >= '0' && l[i] <= '9')
            sum += l[i] - '0';
        else if (l[i] == '-')
            sum++;
    }
    return l[68] - '0' == sum % 10;
}

/* catalog_number reads the five-character catalog number. Numbers above 99999
 * use the Alpha-5 form, where a leading letter stands for 10 to 33 (I and O
 * are skipped).
 */
static int catalog_number(const char *p)
{
    int head = 0;
    if (p[0] >= 'A' && p[0] <= 'Z')
        head = 10 + p[0] - 'A' - (p[0] > 'I') - (p[0] > 'O');
    else if (p[0] >= '0' && p[0] <= '9')
        head = p[0] - '0';
    return head * 10000 + (int)field(p, 1, 4);
}

/* year_start returns the Unix time of 1 January of year y, 00:00 UTC. */
static double year_start(int y)
{
    long days = 365L * (y - 1970) + (y - 1969) / 4 - (y - 1901) / 100 + (y - 1601) / 400;
    return days * 86400.0;
}

/* sat_init derives everything sat_propagate needs that does not depend on
 * time: the secular rates caused by the Earth's oblateness and the
 * atmospheric drag coefficients.
 *
 * The names follow Vallado's published code, to make comparison with it easy.
 */
static void sat_init(Sat *s)
{
    double ke = xke(), j3oj2 = J3 / J2;
    double e = s->ecc, eccsq = e * e, omeosq = 1 - eccsq, rteosq = sqrt(omeosq);
    double cosio = cos(s->incl), sinio = sin(s->incl), cosio2 = cosio * cosio;

    /* recover the un-Kozai'd mean motion */
    double ak = pow(ke / s->n, 2.0 / 3);
    double d1 = 0.75 * J2 * (3 * cosio2 - 1) / (rteosq * omeosq);
    double del = d1 / (ak * ak);
    double adel = ak * (1 - del * del - del * (1.0 / 3 + 134 * del * del / 81));
    del = d1 / (adel * adel);
    s->n /= 1 + del;

    double no = s->n, ao = pow(ke / no, 2.0 / 3), po = ao * omeosq;
    double con42 = 1 - 5 * cosio2;
    double rp = ao * (1 - e);

    s->ao = ao;
    s->cosio = cosio;
    s->sinio = sinio;
    s->con41 = 3 * cosio2 - 1;
    s->x1mth2 = 1 - cosio2;
    s->x7thm1 = 7 * cosio2 - 1;
    s->deep = TAU / no >= 225;
    s->simple = s->deep || rp < 220 / RE + 1;

    double sfour = 78 / RE + 1, qz = pow(42 / RE, 4);
    double perigee = (rp - 1) * RE;
    if (perigee < 156) {
        double h = perigee < 98 ? 20 : perigee - 78;
        qz = pow((120 - h) / RE, 4);
        sfour = h / RE + 1;
    }

    double pinvsq = 1 / (po * po);
    double tsi = 1 / (ao - sfour);
    double eta = ao * e * tsi, etasq = eta * eta, eeta = e * eta;
    double psisq = fabs(1 - etasq);
    double coef = qz * pow(tsi, 4), coef1 = coef / pow(psisq, 3.5);
    double cc2 = coef1 * no * (ao * (1 + 1.5 * etasq + eeta * (4 + etasq)) +
        0.375 * J2 * tsi / psisq * s->con41 * (8 + 3 * etasq * (8 + etasq)));
    double cc1 = s->bstar * cc2;
    double cc3 = e > 1e-4 ? -2 * coef * tsi * j3oj2 * no * sinio / e : 0;

    s->eta = eta;
    s->cc1 = cc1;
    s->cc4 = 2 * no * coef1 * ao * omeosq *
        (eta * (2 + 0.5 * etasq) + e * (0.5 + 2 * etasq) -
         J2 * tsi / (ao * psisq) *
         (-3 * s->con41 * (1 - 2 * eeta + etasq * (1.5 - 0.5 * eeta)) +
          0.75 * s->x1mth2 * (2 * etasq - eeta * (1 + etasq)) * cos(2 * s->argp)));
    s->cc5 = 2 * coef1 * ao * omeosq * (1 + 2.75 * (etasq + eeta) + eeta * etasq);

    double cosio4 = cosio2 * cosio2;
    double t1 = 1.5 * J2 * pinvsq * no;
    double t2 = 0.5 * t1 * J2 * pinvsq;
    double t3 = -0.46875 * J4 * pinvsq * pinvsq * no;
    s->mdot = no + 0.5 * t1 * rteosq * s->con41 +
        0.0625 * t2 * rteosq * (13 - 78 * cosio2 + 137 * cosio4);
    s->argpdot = -0.5 * t1 * con42 + 0.0625 * t2 * (7 - 114 * cosio2 + 395 * cosio4) +
        t3 * (3 - 36 * cosio2 + 49 * cosio4);
    double xhdot1 = -t1 * cosio;
    s->nodedot = xhdot1 + (0.5 * t2 * (4 - 19 * cosio2) + 2 * t3 * (3 - 7 * cosio2)) * cosio;

    s->omgcof = s->bstar * cc3 * cos(s->argp);
    s->xmcof = e > 1e-4 ? -2.0 / 3 * coef * s->bstar / eeta : 0;
    s->nodecf = 3.5 * omeosq * xhdot1 * cc1;
    s->t2cof = 1.5 * cc1;
    double den = fabs(cosio + 1) > 1.5e-12 ? 1 + cosio : 1.5e-12;
    s->xlcof = -0.25 * j3oj2 * sinio * (3 + 5 * cosio) / den;
    s->aycof = -0.5 * j3oj2 * sinio;
    s->delmo = pow(1 + eta * cos(s->ma), 3);
    s->sinmao = sin(s->ma);

    if (!s->simple) {
        double cc1sq = cc1 * cc1;
        s->d2 = 4 * ao * tsi * cc1sq;
        double tmp = s->d2 * tsi * cc1 / 3;
        s->d3 = (17 * ao + sfour) * tmp;
        s->d4 = 0.5 * tmp * ao * tsi * (221 * ao + 31 * sfour) * cc1;
        s->t3cof = s->d2 + 2 * cc1sq;
        s->t4cof = 0.25 * (3 * s->d3 + cc1 * (12 * s->d2 + 10 * cc1sq));
        s->t5cof = 0.2 * (3 * s->d4 + 12 * cc1 * s->d3 + 6 * s->d2 * s->d2 +
                          15 * cc1sq * (2 * s->d2 + cc1sq));
    }
}

/* sat_parse fills s from a name line and the two lines of an element set. It
 * returns -1 if either line is damaged or the orbit is impossible.
 */
int sat_parse(Sat *s, const char *name, const char *l1, const char *l2)
{
    if (l1[0] != '1' || l2[0] != '2' || !checksum_ok(l1) || !checksum_ok(l2))
        return -1;
    memset(s, 0, sizeof *s);

    int len = 0;
    for (; *name && len < (int)sizeof s->name - 1; name++)
        if (*name >= ' ' && *name <= '~')
            s->name[len++] = *name;
    while (len && s->name[len - 1] == ' ')
        s->name[--len] = 0;

    int yy = (int)field(l1, 18, 2);
    int year = yy < 57 ? 2000 + yy : 1900 + yy;
    s->epoch = year_start(year) + (field(l1, 20, 12) - 1) * 86400.0;
    s->catnum = catalog_number(l1 + 2);
    s->bstar = expfield(l1 + 53);

    double rad = PI / 180;
    s->incl = field(l2, 8, 8) * rad;
    s->node = field(l2, 17, 8) * rad;
    s->ecc = field(l2, 26, 7) * 1e-7;
    s->argp = field(l2, 34, 8) * rad;
    s->ma = field(l2, 43, 8) * rad;
    s->n = field(l2, 52, 11) * TAU / 1440;
    if (s->n <= 0 || s->ecc >= 1)
        return -1;
    sat_init(s);
    return 0;
}

/* sat_propagate computes the position of s, tsince minutes after its epoch,
 * in kilometres in the TEME inertial frame. It returns -1 if the orbit has
 * decayed or the elements no longer make sense at that time.
 *
 * It applies the secular effects of oblateness and drag, then the long-period
 * terms, solves Kepler's equation and adds the short-period terms. Deep-space
 * objects get only the secular J2 motion.
 */
int sat_propagate(const Sat *s, double t, double r[3])
{
    double xmdf = s->ma + s->mdot * t;
    double argpm = s->argp + s->argpdot * t;
    double mm = xmdf, t2 = t * t;
    double nodem = s->node + s->nodedot * t;
    double am = s->ao, em = s->ecc;

    if (!s->deep) {
        double tempa = 1 - s->cc1 * t;
        double tempe = s->bstar * s->cc4 * t;
        double templ = s->t2cof * t2;
        nodem += s->nodecf * t2;
        if (!s->simple) {
            double tmp = s->omgcof * t +
                s->xmcof * (pow(1 + s->eta * cos(xmdf), 3) - s->delmo);
            mm += tmp;
            argpm -= tmp;
            double t3 = t2 * t, t4 = t3 * t;
            tempa -= s->d2 * t2 + s->d3 * t3 + s->d4 * t4;
            tempe += s->bstar * s->cc5 * (sin(mm) - s->sinmao);
            templ += s->t3cof * t3 + t4 * (s->t4cof + t * s->t5cof);
        }
        am *= tempa * tempa;
        em -= tempe;
        mm += s->n * templ;
    }
    if (em >= 1 || em < -0.001 || am < 0.95)
        return -1;
    if (em < 1e-6)
        em = 1e-6;

    /* long period periodics */
    double aycof = s->deep ? 0 : s->aycof, xlcof = s->deep ? 0 : s->xlcof;
    double axnl = em * cos(argpm);
    double tmp = 1 / (am * (1 - em * em));
    double aynl = em * sin(argpm) + tmp * aycof;
    double u = fmod(mm + argpm + tmp * xlcof * axnl, TAU);

    /* Kepler's equation */
    double eo = u, se = 0, ce = 1;
    for (int i = 0; i < 20; i++) {
        se = sin(eo);
        ce = cos(eo);
        double d = (u - aynl * ce + axnl * se - eo) / (1 - ce * axnl - se * aynl);
        if (fabs(d) > 0.95)
            d = d > 0 ? 0.95 : -0.95;
        eo += d;
        if (fabs(d) < 1e-12)
            break;
    }

    double ecose = axnl * ce + aynl * se;
    double esine = axnl * se - aynl * ce;
    double el2 = axnl * axnl + aynl * aynl;
    double pl = am * (1 - el2);
    if (pl < 0)
        return -1;
    double rl = am * (1 - ecose);
    double betal = sqrt(1 - el2);
    double q = esine / (1 + betal);
    double sinu = am / rl * (se - aynl - axnl * q);
    double cosu = am / rl * (ce - axnl + aynl * q);
    double su = atan2(sinu, cosu);
    double sin2u = 2 * cosu * sinu, cos2u = 1 - 2 * sinu * sinu;

    /* short period periodics */
    double k1 = s->deep ? 0 : 0.5 * J2 / pl;
    double k2 = k1 / pl;
    double mrt = rl * (1 - 1.5 * k2 * betal * s->con41) + 0.5 * k1 * s->x1mth2 * cos2u;
    su -= 0.25 * k2 * s->x7thm1 * sin2u;
    double xnode = nodem + 1.5 * k2 * s->cosio * sin2u;
    double xinc = s->incl + 1.5 * k2 * s->cosio * s->sinio * cos2u;
    if (mrt < 1)
        return -1; /* decayed */

    double si = sin(xinc), ci = cos(xinc), sn = sin(xnode), cn = cos(xnode);
    double ss = sin(su), cs = cos(su);
    r[0] = mrt * RE * (-sn * ci * ss + cn * cs);
    r[1] = mrt * RE * (cn * ci * ss + sn * cs);
    r[2] = mrt * RE * (si * ss);
    return 0;
}
