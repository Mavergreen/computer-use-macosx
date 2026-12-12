/* The core's main loop on the Mac (loop.h), in plain GCD and CF C calls:
   the main thread runs AppKit's event loop (cu_run_main_loop), which also
   drains the main queue, and all the work below runs on the main queue, so
   the core runs on the main thread as AppKit expects, and the approval
   panel gets its events while the core waits for the person.

   - Input on fd 0 is handed to core_handle_line line by line, and the
     session ends at end of input. A pipe, socket or terminal is watched by
     a read source. Anything else (a regular file) is drained by reads on
     main-queue callbacks instead, because kqueue reports no end of file
     for it.
   - A timer, re-armed from core_deadline after each read and each
     firing, runs core_timer_fire: the idle unhide, and an approval's
     timeout while the loop waits for the person.
   - A stop signal (SIGTERM, SIGHUP or SIGINT) ends the session when the
     main queue is free.

   A tool runs on the main queue, so nothing here can run during one. The
   flag-setting handler from loop_shared.c is what a stop does then: it
   makes sys_stopping() true and cuts sys_sleep short, so the core abandons
   the request in hand, and the input callback then ends the session. The
   handler also writes a byte to a pipe that a read source watches, so a
   signal that lands before the sources are registered still ends an idle
   session, as in loop_posix. Signal sources fire beside the handler as
   well, because kqueue observes a signal however it is handled. */

#include <CoreFoundation/CoreFoundation.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../backend.h"
#include "../core/core.h"
#include "../loop.h"
#include "../sys.h"

#define MAX_WAIT (7 * 24 * 3600.0)   /* longer waits are re-armed */
#define TIMER_LEEWAY (10 * NSEC_PER_MSEC)

static loop_lines g_lines;
static dispatch_source_t g_input, g_wake, g_timer, g_signals[3];

static void finish(int status)
{
    loop_lines_free(&g_lines);
    core_shutdown();
    exit(status);
}

/* The timer, set for core_deadline or for good. */
static void arm_timer(void)
{
    double deadline = core_deadline(), wait;
    if (!(deadline > 0)) {
        dispatch_source_set_timer(g_timer, DISPATCH_TIME_FOREVER, DISPATCH_TIME_FOREVER, TIMER_LEEWAY);
        return;
    }
    wait = deadline - sys_now() + 0.001;   /* a little past it, so it has passed */
    if (!(wait > 0)) wait = 0;
    if (wait > MAX_WAIT) wait = MAX_WAIT;
    dispatch_source_set_timer(g_timer, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(wait * NSEC_PER_SEC)),
                              DISPATCH_TIME_FOREVER, TIMER_LEEWAY);
}

static void on_timer(void *unused)
{
    (void)unused;
    core_timer_fire();
    arm_timer();
}

/* One read of fd 0, and the lines it completes. */
static void read_input(void)
{
    const char *line;
    char *space;
    size_t n, room;
    ssize_t got;
    if (loop_stopping()) finish(0);
    space = loop_lines_space(&g_lines, &room);
    got = read(0, space, room);
    if (got < 0) {
        if (errno == EINTR || errno == EAGAIN) return;
        sys_log("reading input failed: %s", strerror(errno));
        finish(1);
    }
    if (got == 0) {
        if (loop_lines_rest(&g_lines, &line, &n)) core_handle_line(line, n);
        finish(0);
    }
    loop_lines_added(&g_lines, (size_t)got);
    while (!loop_stopping() && loop_lines_next(&g_lines, &line, &n)) core_handle_line(line, n);
    if (loop_stopping()) finish(0);
    arm_timer();
}

static void on_input(void *unused)
{
    (void)unused;
    read_input();
}

/* Input kqueue cannot watch: one read per main-queue callback, so the
   timer and the stop signals still get their turn, until end of input. */
static void drain_input(void *unused)
{
    (void)unused;
    read_input();
    dispatch_async_f(dispatch_get_main_queue(), NULL, drain_input);
}

/* Whether kqueue reports fd 0's data and its end: true for a pipe, a
   socket or a character device (a terminal, /dev/null). */
static bool input_watchable(void)
{
    struct stat st;
    if (fstat(0, &st) != 0) return false;   /* the read reports the error */
    return S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode) || S_ISCHR(st.st_mode);
}

static void on_signal(void *unused)
{
    (void)unused;
    finish(0);
}

int loop_gcd_run(void)
{
    static const int sigs[] = { SIGTERM, SIGHUP, SIGINT };
    dispatch_queue_t main_q = dispatch_get_main_queue();
    size_t i;

    int wake[2];

    if (pipe(wake) == 0) {
        for (i = 0; i < 2; i++) {
            fcntl(wake[i], F_SETFL, fcntl(wake[i], F_GETFL) | O_NONBLOCK);
            fcntl(wake[i], F_SETFD, FD_CLOEXEC);
        }
        loop_catch_signals(wake[1]);
        g_wake = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t)wake[0], 0, main_q);
        dispatch_source_set_event_handler_f(g_wake, on_signal);
        dispatch_resume(g_wake);
    } else {
        loop_catch_signals(-1);
    }
    for (i = 0; i < sizeof sigs / sizeof *sigs; i++) {
        g_signals[i] = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, (uintptr_t)sigs[i], 0, main_q);
        dispatch_source_set_event_handler_f(g_signals[i], on_signal);
        dispatch_resume(g_signals[i]);
    }
    g_timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, main_q);
    dispatch_source_set_event_handler_f(g_timer, on_timer);
    arm_timer();
    dispatch_resume(g_timer);
    if (input_watchable()) {
        g_input = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, 0, 0, main_q);
        dispatch_source_set_event_handler_f(g_input, on_input);
        dispatch_resume(g_input);
    } else {
        dispatch_async_f(main_q, NULL, drain_input);
    }
    cu_run_main_loop();
    /* Nothing stops the event loop: every way out goes through finish. */
    finish(1);
    return 1;
}
