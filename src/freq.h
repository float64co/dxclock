/* freq.h declares the satellite frequency table. The functions are described
 * fully in freq.c.
 */
#ifndef FREQ_H
#define FREQ_H

#include <stddef.h>

/* Freq is one radio link of a satellite. Frequencies are in Hz,
 * 0 if absent; a high value above the low one gives a passband. */
typedef struct {
    int catnum, score, invert;
    double up_lo, up_hi, down_lo, down_hi, baud;
    char mode[12], tone[8], desc[72];
} Freq;

/* freq_load reads SatNOGS transmitter JSON; 0 on success. */
int freq_load(const char *path);
/* freq_find returns a satellite's most useful link, or NULL. */
const Freq *freq_find(int catnum);
/* freq_nth returns each of a satellite's links in turn. */
const Freq *freq_nth(int catnum, int n);
/* freq_format describes a link in a few words. */
void freq_format(const Freq *f, char *out, size_t n);

#endif
