/* The port of mcp_server._stdin_lines and the loop and finally of
   mcp_server.main. Reads with select() and read() rather than stdio, so the
   idle unhide can run while the client is quiet. */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#include "server.h"
#include "stdin_loop.h"
#include "sys.h"
#include "sys_posix.h"

/* port: mcp_server._stdin_lines (with main's loop over it, and its finally) */
int stdin_loop_run(int fd)
{
    static char chunk[65536];
    char *buf = NULL, *nl;
    size_t start = 0, len = 0, cap = 0, n;
    ssize_t got;
    fd_set rd;
    struct timeval tv;
    int ready, rc = 0;

    for (;;) {
        nl = len > start ? memchr(buf + start, '\n', len - start) : NULL;
        if (nl) {
            n = (size_t)(nl - (buf + start));
            if (server_handle_line(buf + start, n)) {
                rc = 1;
                break;
            }
            start += n + 1;
            sys_exit_if_stopped();
            continue;
        }
        sys_exit_if_stopped();
        FD_ZERO(&rd);
        FD_SET(fd, &rd);
        tv.tv_sec = 1;
        tv.tv_usec = 0;
        ready = select(fd + 1, &rd, NULL, NULL, &tv);
        if (ready < 0) {
            if (errno == EINTR) continue;
            sys_log("fatal: select.error: (%d, '%s')", errno, strerror(errno));
            rc = 1;
            break;
        }
        if (ready == 0) {
            if (server_idle_tick()) {
                rc = 1;
                break;
            }
            continue;
        }
        got = read(fd, chunk, sizeof chunk);
        if (got < 0) {
            if (errno == EINTR) continue;
            sys_log("fatal: OSError: [Errno %d] %s", errno, strerror(errno));
            rc = 1;
            break;
        }
        if (got == 0) {
            if (len > start && server_handle_line(buf + start, len - start)) rc = 1;
            break;
        }
        if (start) {
            memmove(buf, buf + start, len - start);
            len -= start;
            start = 0;
        }
        if (len + (size_t)got > cap) {
            cap = cap ? cap : 65536;
            while (cap < len + (size_t)got) cap *= 2;
            buf = realloc(buf, cap);
            if (!buf) abort();
        }
        memcpy(buf + len, chunk, (size_t)got);
        len += (size_t)got;
    }
    free(buf);
    server_unhide_on_exit();   /* main's finally */
    return rc;
}
