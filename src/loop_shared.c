/* What the main loops share (loop.h): the stop signal and the line
   splitter, in POSIX C. */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "loop.h"

#define CHUNK 65536

static volatile sig_atomic_t g_stopping;
/* The fd the handler writes to, or -1. A file descriptor fits in
   sig_atomic_t on every POSIX system. */
static volatile sig_atomic_t g_wake = -1;

static void on_signal(int sig)
{
    int saved = errno, fd = (int)g_wake;
    (void)sig;
    g_stopping = 1;
    if (fd >= 0 && write(fd, "", 1) < 0) {
        /* the pipe is full: a wake-up is already waiting */
    }
    errno = saved;
}

void loop_catch_signals(int wake_fd)
{
    static const int sigs[] = { SIGTERM, SIGHUP, SIGINT };
    struct sigaction sa;
    size_t i;
    g_wake = wake_fd;
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = on_signal;
    sa.sa_flags = 0;   /* no SA_RESTART: select() and sleeps return early */
    for (i = 0; i < sizeof sigs / sizeof *sigs; i++) sigaction(sigs[i], &sa, NULL);
    /* A client that closes its end of stdout makes the next write fail
       with EPIPE, which ends the session through core_shutdown, so the
       apps the engine hid are shown again; the default SIGPIPE would kill
       the process with them still hidden. */
    sa.sa_handler = SIG_IGN;
    sigaction(SIGPIPE, &sa, NULL);
}

bool loop_stopping(void) { return g_stopping != 0; }

char *loop_lines_space(loop_lines *b, size_t *room)
{
    if (b->start) {
        memmove(b->buf, b->buf + b->start, b->len - b->start);
        b->len -= b->start;
        b->start = 0;
    }
    if (b->cap - b->len < CHUNK) {
        b->cap = b->cap ? b->cap * 2 : 2 * CHUNK;
        b->buf = realloc(b->buf, b->cap);
        if (!b->buf) abort();
    }
    *room = CHUNK;
    return b->buf + b->len;
}

void loop_lines_added(loop_lines *b, size_t n) { b->len += n; }

bool loop_lines_next(loop_lines *b, const char **line, size_t *n)
{
    char *nl = b->len > b->start ? memchr(b->buf + b->start, '\n', b->len - b->start) : NULL;
    if (!nl) return false;
    *line = b->buf + b->start;
    *n = (size_t)(nl - *line);
    b->start += *n + 1;
    return true;
}

bool loop_lines_rest(loop_lines *b, const char **line, size_t *n)
{
    if (!(b->len > b->start)) return false;
    *line = b->buf + b->start;
    *n = b->len - b->start;
    b->start = b->len;
    return true;
}

void loop_lines_free(loop_lines *b)
{
    free(b->buf);
    b->buf = NULL;
    b->start = b->len = b->cap = 0;
}
