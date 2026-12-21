/* fetch.h declares cached background downloads. The functions are described
 * fully in fetch.c.
 */
#ifndef FETCH_H
#define FETCH_H

#include <sys/types.h>

/* Feed is a file downloaded from url, cached on disk and kept fresh. */
typedef struct {
    const char *url, *file;         /* source, and name within the cache */
    double max_age;                 /* seconds before it is fetched again */
    int (*load)(const char *path);  /* reads the file; 0 if it is usable */
    char path[512];
    double fetched;                 /* Unix time of the copy we have */
    pid_t pid;                      /* running download, or 0 */
} Feed;

/* feed_open loads the cached copy of a feed. */
void feed_open(Feed *f);
/* feed_start downloads the feed in the background. */
void feed_start(Feed *f, double now);
/* feed_stale reports whether the feed is due to be fetched. */
int feed_stale(const Feed *f, double now);
/* feed_poll collects a download: 1 loaded, -1 failed, 0 nothing yet. */
int feed_poll(Feed *f, double now, int block);
/* feed_cancel stops a download. */
void feed_cancel(Feed *f);

#endif
