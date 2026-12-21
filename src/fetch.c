/* Cached downloads, using curl in a child process. */
#include "fetch.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define RETRY_SEC (15 * 60) /* wait after a failed download */

/* tmp_path names the file a download is written to. It includes our process
 * ID so that two running copies cannot write over each other.
 */
static void tmp_path(const Feed *f, char *out, size_t n)
{
    snprintf(out, n, "%s.%ld.new", f->path, (long)getpid());
}

/* feed_open works out where a feed is cached, under $XDG_CACHE_HOME or
 * ~/.cache, creating the directories as needed, and loads what is there. A
 * missing or unusable copy counts as infinitely old.
 */
void feed_open(Feed *f)
{
    const char *x = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");
    char dir[440];
    if (x && *x)
        snprintf(dir, sizeof dir, "%s", x);
    else
        snprintf(dir, sizeof dir, "%s/.cache", home ? home : ".");
    mkdir(dir, 0755);
    strncat(dir, "/dxclock", sizeof dir - strlen(dir) - 1);
    mkdir(dir, 0755);
    snprintf(f->path, sizeof f->path, "%s/%s", dir, f->file);

    struct stat st;
    if (!stat(f->path, &st) && !f->load(f->path))
        f->fetched = st.st_mtime;
}

/* feed_start downloads a feed in a child process running curl, so the display
 * keeps updating while the network is slow. It does nothing if a download is
 * already under way. feed_poll collects the result.
 */
void feed_start(Feed *f, double now)
{
    if (f->pid > 0)
        return;
    f->fetched = now;
    char tmp[540];
    tmp_path(f, tmp, sizeof tmp);
    fflush(stdout);
    f->pid = fork();
    if (f->pid == 0) {
        if (!freopen("/dev/null", "w", stderr))
            _exit(127);
        execlp("curl", "curl", "-sSfL", "--compressed", "--max-time", "60",
               "-o", tmp, f->url, (char *)NULL);
        _exit(127);
    }
    if (f->pid < 0) {
        f->pid = 0;
        f->fetched = now - f->max_age + RETRY_SEC;
    }
}

/* feed_stale reports whether the copy is older than the feed allows and no
 * download is running.
 */
int feed_stale(const Feed *f, double now)
{
    return f->pid <= 0 && now - f->fetched > f->max_age;
}

/* feed_poll checks on a download, waiting for it if block is set. It returns 1
 * when new data has been loaded and cached, -1 when the download has failed or
 * was unusable, and 0 if there is nothing to report.
 *
 * The cache is only replaced by a file that the feed's load function accepts.
 * After a failure the feed becomes stale again in RETRY_SEC.
 */
int feed_poll(Feed *f, double now, int block)
{
    int status;
    if (f->pid <= 0 || waitpid(f->pid, &status, block ? 0 : WNOHANG) != f->pid)
        return 0;
    f->pid = 0;
    char tmp[540];
    tmp_path(f, tmp, sizeof tmp);
    if (WIFEXITED(status) && !WEXITSTATUS(status) && !f->load(tmp) &&
        !rename(tmp, f->path))
        return 1;
    unlink(tmp);
    f->fetched = now - f->max_age + RETRY_SEC;
    return -1;
}

/* feed_cancel stops any download still running and removes its partial file,
 * so that quitting leaves nothing behind.
 */
void feed_cancel(Feed *f)
{
    if (f->pid <= 0)
        return;
    kill(f->pid, SIGTERM);
    waitpid(f->pid, NULL, 0);
    f->pid = 0;
    char tmp[540];
    tmp_path(f, tmp, sizeof tmp);
    unlink(tmp);
}
