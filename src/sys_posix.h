#ifndef CU_SYS_POSIX_H
#define CU_SYS_POSIX_H

#include <stddef.h>

/* What src/sys_posix.c adds to sys.h: the process-level parts of
   mcp_server.py that only the real engine has. */

/* SIGPIPE back to SIG_DFL (mcp_server's import), and SIGTERM, SIGHUP and
   SIGINT to a handler that only sets a flag (main's signal.signal calls). */
void sys_install_signals(void);
/* If one of those signals arrived: _on_signal's _unhide_on_exit() and
   os._exit(0). stdin_loop_run and sys_sleep call it. */
void sys_exit_if_stopped(void);
/* mcp_server's import-time log setup: make HOME/.cache/claude-mavericks,
   then open $CU_MAVERICKS_LOG (default HOME/.cache/claude-mavericks/cu.log)
   for appending, line-buffered. home is os.path.expanduser("~"), which is
   sys_home() in the engine. Returns 1 when the open fails, as the import
   would raise. */
int sys_open_log(const char *home);
/* send()'s write of one reply line and its newline to fd 1. EPIPE or EBADF:
   _unhide_on_exit() and _exit(0). Any other error escapes main(): unhide
   and exit 1. */
void sys_write_stdout(const char *line, size_t n);

#endif
