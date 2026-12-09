#ifndef CU_SERVER_H
#define CU_SERVER_H

#include <stddef.h>

/* The port of mcp_server.py. A return value of 1 means an exception escaped
   main()'s loop: the caller runs server_unhide_on_exit() (main's finally)
   and exits 1. */

/* Module-level state: _APPS_AVAILABLE, TOOLS, _IDLE_UNHIDE, _last_activity.
   The caller runs cu_backend_init() first: cu_actions is imported before the
   log opens. Returns 1
   when importing mcp_server would raise (CU_MAVERICKS_UNHIDE_IDLE is not a
   float). */
int server_init(void);
/* One line of stdin, as _stdin_lines yields it. It is stripped and skipped
   when blank, as main() does, so an already stripped line is fine too. */
int server_handle_line(const char *bytes, size_t n);
int server_idle_tick(void);              /* _idle_tick; 1 if unhide_host raised */
void server_unhide_on_exit(void);        /* _unhide_on_exit */
/* send() writes each message through write_line, without the newline. */
void server_set_output(void (*write_line)(const char *, size_t));

#endif
