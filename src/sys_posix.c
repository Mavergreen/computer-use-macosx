/* The real sys.h for the native engine, in POSIX C: what mcp_server.py takes
   from the time, signal and errno modules and from its log file. The
   filesystem half of sys.h (sys_home, sys_listdir) is src/sys_files.c. */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "server.h"
#include "sys.h"
#include "sys_posix.h"

static volatile sig_atomic_t g_stop;
static FILE *g_log;

/* port: mcp_server._on_signal (the handler only records the signal) */
static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

/* port: mcp_server._on_signal */
void sys_exit_if_stopped(void)
{
    if (g_stop) {
        server_unhide_on_exit();
        _exit(0);
    }
}

/* port: mcp_server.main (signal.signal for SIGTERM, SIGHUP and SIGINT), and
   the module-level signal.signal(signal.SIGPIPE, signal.SIG_DFL) */
void sys_install_signals(void)
{
    static const int sigs[] = { SIGTERM, SIGHUP, SIGINT };
    struct sigaction sa;
    size_t i;
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = SIG_DFL;
    sigaction(SIGPIPE, &sa, NULL);
    sa.sa_handler = on_signal;
    sa.sa_flags = 0;   /* no SA_RESTART: select() and nanosleep() return EINTR */
    for (i = 0; i < sizeof sigs / sizeof sigs[0]; i++) sigaction(sigs[i], &sa, NULL);
}

/* port: mcp_server.time.time */
double sys_now(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec + (double)tv.tv_usec / 1e6;
}

/* port: mcp_server.time.sleep (a signal ends it through _on_signal) */
void sys_sleep(double seconds)
{
    struct timespec req, rem;
    sys_exit_if_stopped();
    if (!(seconds > 0)) return;
    req.tv_sec = (time_t)seconds;
    req.tv_nsec = (long)((seconds - (double)req.tv_sec) * 1e9);
    if (req.tv_nsec > 999999999L) req.tv_nsec = 999999999L;
    while (nanosleep(&req, &rem) != 0 && errno == EINTR) {
        sys_exit_if_stopped();
        req = rem;
    }
    sys_exit_if_stopped();
}

/* port: mcp_server._DEFAULT_LOG (os.makedirs of its directory; errors ignored) */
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

/* port: mcp_server.LOG_PATH (and _LOG, opened for appending, line-buffered) */
int sys_open_log(const char *home)
{
    const char *path = getenv("CU_MAVERICKS_LOG");
    const char *tail = "/.cache/claude-mavericks";
    char *dir = malloc(strlen(home) + strlen(tail) + sizeof "/cu.log");
    if (!dir) abort();
    strcpy(dir, strcmp(home, "/") == 0 ? "" : home);
    strcat(dir, tail);
    make_dirs(dir);
    strcat(dir, "/cu.log");
    g_log = fopen(path ? path : dir, "a");
    free(dir);
    if (!g_log) return 1;
    setvbuf(g_log, NULL, _IOLBF, 0);
    return 0;
}

/* port: mcp_server.log */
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

/* port: mcp_server.send (sys.stdout.write and flush, and its IOError handling) */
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
        if (errno == EINTR) {
            sys_exit_if_stopped();
            continue;
        }
        if (errno == EPIPE || errno == EBADF) {
            server_unhide_on_exit();   /* parent died; don't leave the terminal hidden */
            _exit(0);
        }
        sys_log("fatal: IOError: [Errno %d] %s", errno, strerror(errno));
        server_unhide_on_exit();       /* main's finally */
        _exit(1);
    }
    free(buf);
}
