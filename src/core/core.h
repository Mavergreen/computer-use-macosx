#ifndef CU_CORE_H
#define CU_CORE_H

#include <stdbool.h>
#include <stddef.h>

#include "error.h"

/* The MCP server: newline-delimited JSON-RPC 2.0 on stdin and stdout. It
   owns no I/O loop. A loop feeds it lines and runs the idle unhide when
   core_idle_deadline passes; replies go out through sys.h's
   sys_write_stdout, one line each, without the newline. */

/* The environment overrides the core reads. */
typedef struct core_env {
    double idle_unhide;     /* CU_MAVERICKS_UNHIDE_IDLE: seconds without a request before the host reappears */
    /* The comma-separated lists, as malloc'd copies, or NULL when unset. */
    char *apps;             /* CU_MAVERICKS_APPS: apps granted without asking */
    char *deny;             /* CU_MAVERICKS_DENY: apps refused without asking */
    char *grants;           /* CU_MAVERICKS_GRANTS: flags granted without asking */
    bool approvals_off;     /* CU_MAVERICKS_APPROVALS=off: every app granted, nothing asked */
    double approval_timeout;    /* CU_MAVERICKS_APPROVAL_TIMEOUT: seconds to wait for an answer */
} core_env;

/* Reads the overrides from the environment. False, with err set, when one
   cannot be used. */
bool core_env_read(core_env *env, cu_error *err);

/* Run once, after cu_backend_init and before the first line. */
void core_init(const core_env *env);
/* One line of input, without its newline. Blank lines and lines that are
   not a JSON-RPC message are ignored. */
void core_handle_line(const char *line, size_t len);
/* When the idle check is due, in seconds since the epoch (sys_now's
   clock): the idle threshold after the last tools/call, or 0 when nothing
   is waiting. */
double core_idle_deadline(void);
/* Once sys_now() is past the deadline, logs the idle check and unhides the
   host if the core hid it; before that, does nothing, so a loop may call it
   early or often. Either way the deadline is then 0 until the next
   tools/call. If the unhide fails, shutdown tries again. */
void core_idle_fire(void);
/* The session is ending: unhide the host if the core hid it. */
void core_shutdown(void);

#endif
