/* The computer-use-macosx executable: the Mac backend and the core
   (src/core), on src/mac/loop_gcd.m's main loop over stdin. */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "backend.h"
#include "core/core.h"
#include "loop.h"
#include "sys.h"
#include "sys_posix.h"

#ifdef CU_AX_DIAGNOSTIC
#include <ApplicationServices/ApplicationServices.h>
#include <inttypes.h>

static int ax_diagnostic(void)
{
    CFDictionaryRef session = CGSessionCopyCurrentDictionary();
    CFTypeRef value;
    bool locked;
    cu_error err;
    cu_display *displays;
    size_t count, i;
    int status = 1;

    if (!session) return 1;
    value = CFDictionaryGetValue(session, CFSTR("CGSSessionScreenIsLocked"));
    if (value && CFGetTypeID(value) != CFBooleanGetTypeID()) {
        CFRelease(session);
        return 1;
    }
    locked = value && CFBooleanGetValue((CFBooleanRef)value);
    CFRelease(session);

    if (!cu_list_displays(&displays, &count, &err)) return 1;
    for (i = 0; i < count; i++) {
        const cu_display *d = &displays[i];
        if (!d->is_main) continue;
        if (d->width <= 0 || d->height <= 0 || d->pixels_wide <= 0 || d->pixels_high <= 0) break;
        printf("{\"trusted\":%s,\"locked\":%s,\"display_count\":%zu,"
               "\"width_points\":%" PRId64 ",\"height_points\":%" PRId64 ","
               "\"width_pixels\":%" PRId64 ",\"height_pixels\":%" PRId64 "}\n",
               AXIsProcessTrusted() ? "true" : "false", locked ? "true" : "false",
               count, d->width, d->height, d->pixels_wide, d->pixels_high);
        status = 0;
        break;
    }
    free(displays);
    return status;
}
#endif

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
#ifdef CU_AX_DIAGNOSTIC
    if (argc == 2 && !strcmp(argv[1], "--ax-diagnostic")) return ax_diagnostic();
#endif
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
    return loop_gcd_run();
}
