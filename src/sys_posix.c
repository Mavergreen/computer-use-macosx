/* The real sys.h for the native engine, in POSIX C: the clock, sleeps that
   a stop signal ends, the log file and stdout. The stop signal itself is
   src/loop_shared.c's; the filesystem half of sys.h (sys_home, sys_listdir)
   is src/sys_files.c. */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "core/core.h"
#include "loop.h"
#include "sys.h"
#include "sys_posix.h"

/* A sleep wakes this often to look for a stop signal, in case the signal
   arrived just before nanosleep began and so did not interrupt it. */
#define SLEEP_SLICE 0.05

static FILE *g_log;

double sys_now(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec + (double)tv.tv_usec / 1e6;
}

bool sys_stopping(void) { return loop_stopping(); }

/* The time left is counted down from what each nanosleep slept, not read
   from the wall clock, so a clock step neither stretches nor cuts it. */
void sys_sleep(double seconds)
{
    double left = seconds, slice;
    struct timespec req, rem;
    if (!(seconds > 0)) return;
    while (!sys_stopping() && left > 0) {
        slice = left < SLEEP_SLICE ? left : SLEEP_SLICE;
        req.tv_sec = (time_t)slice;
        req.tv_nsec = (long)((slice - (double)req.tv_sec) * 1e9);
        /* a signal ends it early (no SA_RESTART), and rem says how early */
        if (nanosleep(&req, &rem) != 0 && errno == EINTR)
            slice -= (double)rem.tv_sec + (double)rem.tv_nsec / 1e9;
        left -= slice;
    }
}

/* mkdir -p, ignoring errors: the open that follows reports them. */
static void make_dirs(const char *path)
{
    char *p = malloc(strlen(path) + 1), *s;
    if (!p) abort();
    strcpy(p, path);
    for (s = p + 1; *s; s++) {
        if (*s == '/') {
            *s = 0;
            mkdir(p, 0777);
            *s = '/';
        }
    }
    mkdir(p, 0777);
    free(p);
}

bool sys_open_log(const char *home)
{
    const char *path = getenv("CU_MAVERICKS_LOG");
    const char *tail = "/.cache/claude-mavericks";
    char *dir = malloc(strlen(home) + strlen(tail) + sizeof "/cu.log");
    int saved;
    if (!dir) abort();
    strcpy(dir, strcmp(home, "/") == 0 ? "" : home);
    strcat(dir, tail);
    make_dirs(dir);
    strcat(dir, "/cu.log");
    g_log = fopen(path ? path : dir, "a");
    saved = errno;
    free(dir);
    errno = saved;
    if (!g_log) return false;
    setvbuf(g_log, NULL, _IOLBF, 0);
    return true;
}

void sys_log(const char *fmt, ...)
{
    char stamp[32];
    time_t now;
    struct tm tm;
    va_list ap;
    if (!g_log) return;
    now = time(NULL);
    localtime_r(&now, &tm);
    strftime(stamp, sizeof stamp, "%Y-%m-%d %H:%M:%S ", &tm);
    fputs(stamp, g_log);
    va_start(ap, fmt);
    vfprintf(g_log, fmt, ap);
    va_end(ap);
    fputc('\n', g_log);
}

/* One reply and its newline, to fd 1. The main loops ignore SIGPIPE
   (loop_catch_signals), so a write to a closed pipe fails with EPIPE. The
   EPIPE and EBADF branch ends the session with the hidden apps shown again
   and exit 0. Any other write error is logged, the apps shown again, and
   the exit is 1. core_shutdown writes last, so a write of its own that
   fails comes back here only to exit. */
void sys_write_stdout(const char *line, size_t n)
{
    char *buf = malloc(n + 1);
    size_t done = 0;
    ssize_t w;
    if (!buf) abort();
    memcpy(buf, line, n);
    buf[n] = '\n';
    while (done < n + 1) {
        w = write(1, buf + done, n + 1 - done);
        if (w >= 0) {
            done += (size_t)w;
            continue;
        }
        if (errno == EINTR) continue;
        if (errno == EPIPE || errno == EBADF) {
            core_shutdown();
            _exit(0);
        }
        sys_log("writing a reply failed: %s", strerror(errno));
        core_shutdown();
        _exit(1);
    }
    free(buf);
}
