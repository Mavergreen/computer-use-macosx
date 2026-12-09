/* The computer-use-macosx executable: the Mac backend and the core
   (src/core), on src/loop_posix.c's main loop over stdin. */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "backend.h"
#include "core/core.h"
#include "loop.h"
#include "sys.h"
#include "sys_posix.h"

/* The arguments, each in double quotes, for the "started" log line. */
static char *args_text(int argc, char **argv)
{
    size_t cap = 1;
    char *out;
    int i;
    for (i = 0; i < argc; i++) cap += strlen(argv[i]) + 3;
    out = malloc(cap);
    if (!out) abort();
    out[0] = 0;
    for (i = 0; i < argc; i++) {
        if (i) strcat(out, " ");
        strcat(out, "\"");
        strcat(out, argv[i]);
        strcat(out, "\"");
    }
    return out;
}

int main(int argc, char **argv)
{
    core_env env;
    cu_error err;
    char *args;
    /* A client that closes its end of stdout ends the process. */
    signal(SIGPIPE, SIG_DFL);
    cu_backend_init();
    if (!sys_open_log(sys_home())) {
        fprintf(stderr, "computer-use-macosx: cannot open the log: %s\n", strerror(errno));
        return 1;
    }
    if (!core_env_read(&env, &err)) {
        fprintf(stderr, "computer-use-macosx: %s\n", err.text);
        return 1;
    }
    args = args_text(argc, argv);
    sys_log("started pid=%d argv=%s", (int)getpid(), args);
    free(args);
    core_init(&env);
    return loop_posix_run(0);
}
