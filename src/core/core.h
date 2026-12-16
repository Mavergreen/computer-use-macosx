#ifndef CU_CORE_H
#define CU_CORE_H

#include <stdbool.h>
#include <stddef.h>

#include "error.h"

/* The MCP server: newline-delimited JSON-RPC 2.0 on stdin and stdout. It
   owns no I/O loop. A loop feeds it lines and calls core_timer_fire when
   core_deadline passes; replies, and the server's own requests and
   notifications to the client, go out through sys.h's sys_write_stdout,
   one line each, without the newline. A tools/call may stay unanswered
   while the loop goes on feeding lines: request_access waits for the
   person (src/core/approval.h). */

/* The environment overrides the core reads. */
typedef struct core_env {
    double idle_unhide;     /* CU_MAVERICKS_UNHIDE_IDLE: seconds without a request before the host reappears */
    /* The comma-separated lists, as malloc'd copies, or NULL when unset. */
    char *apps;             /* CU_MAVERICKS_APPS: apps granted without asking */
    char *deny;             /* CU_MAVERICKS_DENY: apps refused without asking */
    char *grants;           /* CU_MAVERICKS_GRANTS: flags granted without asking */
    bool buttons;           /* CU_MAVERICKS_BUTTONS=on: request screenshot button labels */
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
/* When the core next has something to do without input, in seconds since
   the epoch (sys_now's clock): the earlier of the idle check (the idle
   threshold after the last tools/call) and a pending approval's timeout,
   or 0 when nothing is waiting. */
double core_deadline(void);
/* Runs whichever is due; before then it does nothing, so a loop may call it
   early or often.
   - The idle check logs itself and unhides the host if the core hid it;
     its deadline is then 0 until the next tools/call. If the unhide fails,
     shutdown tries again.
   - A pending approval that has had no answer within the approval timeout
     is withdrawn and its call answered with the apps denied. */
void core_timer_fire(void);
/* The session is ending (end of input, a stop signal, or a reply that
   cannot be written): take a pending approval's panel down, show again
   the apps the core hid, and only then cancel the elicitation, without
   answering its call. Safe to call again: later calls do nothing. */
void core_shutdown(void);

#endif
