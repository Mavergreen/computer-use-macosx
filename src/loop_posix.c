/* The core's main loop in POSIX C (loop.h). select() waits for input, for
   the idle deadline and for a stop signal at once: the signal handler
   writes a byte to a pipe that select() also watches. */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#include "core/core.h"
#include "loop.h"
#include "sys.h"

#define CHUNK 65536
#define MAX_WAIT (7 * 24 * 3600.0)   /* longer waits are re-armed */

static volatile sig_atomic_t g_stopping;
/* The pipe's write end, which the handler reads: -1 when there is none.
   A file descriptor fits in sig_atomic_t on every POSIX system. */
static volatile sig_atomic_t g_wake_w = -1;
static int g_wake_r = -1;

static void on_signal(int sig)
{
    int saved = errno, fd = (int)g_wake_w;
    (void)sig;
    g_stopping = 1;
    if (fd >= 0 && write(fd, "", 1) < 0) {
        /* the pipe is full: a wake-up is already waiting */
    }
    errno = saved;
}

bool loop_posix_stopping(void) { return g_stopping != 0; }

static void install(void)
{
    static const int sigs[] = { SIGTERM, SIGHUP, SIGINT };
    struct sigaction sa;
    size_t i;
    int fds[2];
    if (pipe(fds) == 0) {
        for (i = 0; i < 2; i++) {
            fcntl(fds[i], F_SETFL, fcntl(fds[i], F_GETFL) | O_NONBLOCK);
            fcntl(fds[i], F_SETFD, FD_CLOEXEC);
        }
        g_wake_r = fds[0];
        g_wake_w = fds[1];
    }
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = on_signal;
    sa.sa_flags = 0;   /* no SA_RESTART: select() and sleeps return early */
    for (i = 0; i < sizeof sigs / sizeof *sigs; i++) sigaction(sigs[i], &sa, NULL);
}

/* How long select() may wait: until the idle deadline, or for good. */
static struct timeval *timeout(struct timeval *tv)
{
    double deadline = core_idle_deadline(), wait;
    if (!(deadline > 0)) return NULL;
    wait = deadline - sys_now() + 0.001;   /* a little past it, so it has passed */
    if (!(wait > 0)) wait = 0;
    if (wait > MAX_WAIT) wait = MAX_WAIT;
    tv->tv_sec = (time_t)wait;
    tv->tv_usec = (suseconds_t)((wait - (double)tv->tv_sec) * 1e6);
    return tv;
}

/* The handler stays installed, so a late signal is only recorded; it
   stops using the pipe before the pipe is closed. */
static int finish(int status, char *buf)
{
    int w = (int)g_wake_w;
    free(buf);
    core_shutdown();
    g_wake_w = -1;
    if (w >= 0) close(w);
    if (g_wake_r >= 0) close(g_wake_r);
    g_wake_r = -1;
    return status;
}

int loop_posix_run(int fd)
{
    char *buf = NULL, *nl;
    size_t start = 0, len = 0, cap = 0, n;
    ssize_t got;
    fd_set rd;
    struct timeval tv;
    int ready, top;

    install();
    for (;;) {
        if (g_stopping) return finish(0, buf);
        nl = len > start ? memchr(buf + start, '\n', len - start) : NULL;
        if (nl) {
            n = (size_t)(nl - (buf + start));
            core_handle_line(buf + start, n);
            start += n + 1;
            continue;
        }
        FD_ZERO(&rd);
        FD_SET(fd, &rd);
        top = fd;
        if (g_wake_r >= 0) {
            FD_SET(g_wake_r, &rd);
            if (g_wake_r > top) top = g_wake_r;
        }
        ready = select(top + 1, &rd, NULL, NULL, timeout(&tv));
        if (ready < 0) {
            if (errno == EINTR) continue;
            sys_log("waiting for input failed: %s", strerror(errno));
            return finish(1, buf);
        }
        if (ready == 0) {
            core_idle_fire();
            continue;
        }
        if (!FD_ISSET(fd, &rd)) continue;   /* only the wake-up pipe */
        if (start) {
            memmove(buf, buf + start, len - start);
            len -= start;
            start = 0;
        }
        if (cap - len < CHUNK) {
            cap = cap ? cap * 2 : 2 * CHUNK;
            buf = realloc(buf, cap);
            if (!buf) abort();
        }
        got = read(fd, buf + len, CHUNK);
        if (got < 0) {
            if (errno == EINTR) continue;
            sys_log("reading input failed: %s", strerror(errno));
            return finish(1, buf);
        }
        if (got == 0) {
            if (len > start) core_handle_line(buf + start, len - start);
            return finish(0, buf);
        }
        len += (size_t)got;
    }
}
