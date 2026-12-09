/* The core's main loop in POSIX C (loop.h). select() waits for input, for
   the idle deadline and for a stop signal at once: the signal handler
   writes a byte to a pipe that select() also watches. */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#include "core/core.h"
#include "loop.h"
#include "sys.h"

#define MAX_WAIT (7 * 24 * 3600.0)   /* longer waits are re-armed */

static int g_wake_r = -1, g_wake_w = -1;

static void install(void)
{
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
    loop_catch_signals(g_wake_w);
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
static int finish(int status, loop_lines *lines)
{
    loop_lines_free(lines);
    core_shutdown();
    loop_catch_signals(-1);
    if (g_wake_w >= 0) close(g_wake_w);
    if (g_wake_r >= 0) close(g_wake_r);
    g_wake_r = g_wake_w = -1;
    return status;
}

int loop_posix_run(int fd)
{
    loop_lines lines = { NULL, 0, 0, 0 };
    const char *line;
    char *space;
    size_t n, room;
    ssize_t got;
    fd_set rd;
    struct timeval tv;
    int ready, top;

    install();
    for (;;) {
        if (loop_stopping()) return finish(0, &lines);
        if (loop_lines_next(&lines, &line, &n)) {
            core_handle_line(line, n);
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
            return finish(1, &lines);
        }
        if (ready == 0) {
            core_idle_fire();
            continue;
        }
        if (!FD_ISSET(fd, &rd)) continue;   /* only the wake-up pipe */
        space = loop_lines_space(&lines, &room);
        got = read(fd, space, room);
        if (got < 0) {
            if (errno == EINTR) continue;
            sys_log("reading input failed: %s", strerror(errno));
            return finish(1, &lines);
        }
        if (got == 0) {
            if (loop_lines_rest(&lines, &line, &n)) core_handle_line(line, n);
            return finish(0, &lines);
        }
        loop_lines_added(&lines, (size_t)got);
    }
}
