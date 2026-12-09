/* The native computer-use-macosx executable: mcp_server.py's module-level
   code in import order, then main(). */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "backend.h"
#include "py.h"
#include "server.h"
#include "stdin_loop.h"
#include "sys.h"
#include "sys_posix.h"

/* helper: repr(sys.argv), for the "started" log line */
static char *argv_repr(int argc, char **argv)
{
    size_t cap = 3, n = 0;
    char *out, *r;
    int i;
    for (i = 0; i < argc; i++) {
        r = py_repr_bytes(argv[i], strlen(argv[i]));
        cap += strlen(r) + 2;
        free(r);
    }
    out = malloc(cap);
    if (!out) abort();
    out[n++] = '[';
    for (i = 0; i < argc; i++) {
        r = py_repr_bytes(argv[i], strlen(argv[i]));
        if (i) {
            memcpy(out + n, ", ", 2);
            n += 2;
        }
        memcpy(out + n, r, strlen(r));
        n += strlen(r);
        free(r);
    }
    out[n++] = ']';
    out[n] = 0;
    return out;
}

/* port: mcp_server (module level, in import order) and mcp_server.main */
int main(int argc, char **argv)
{
    char *args;
    /* signal.signal(signal.SIGPIPE, signal.SIG_DFL) */
    signal(SIGPIPE, SIG_DFL);
    /* import cu_actions */
    cu_backend_init();
    /* _LOG = open(LOG_PATH, "a", 1): a failure ends the import */
    if (sys_open_log(sys_home())) {
        int err = errno;
        fprintf(stderr, "computer-use-macosx: IOError: [Errno %d] %s: cannot open the log\n", err, strerror(err));
        return 1;
    }
    server_set_output(sys_write_stdout);
    /* _APPS_AVAILABLE, TOOLS, _IDLE_UNHIDE (a bad float ends the import) */
    if (server_init()) {
        fprintf(stderr, "computer-use-macosx: ValueError: could not convert CU_MAVERICKS_UNHIDE_IDLE to float\n");
        return 1;
    }
    args = argv_repr(argc, argv);
    sys_log("started pid=%d argv=%s", (int)getpid(), args);
    free(args);
    sys_install_signals();
    return stdin_loop_run(0);
}
