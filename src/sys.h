#ifndef CU_SYS_H
#define CU_SYS_H

#include <stdbool.h>
#include <stddef.h>

/* What the engine takes from the operating system. The real version is
   src/sys_posix.c (with src/sys_posix.h for signals and the log file) and
   src/sys_files.c; the fake is tests/protocol/fake_backend.c (files) and
   tests/protocol/fake_clock.c (a virtual clock). */

double sys_now(void);                    /* seconds since the epoch */
/* Sleeps, but returns early once sys_stopping() is true. */
void sys_sleep(double seconds);
/* True once a stop signal (SIGTERM, SIGHUP or SIGINT) has arrived. The
   core then abandons the request in hand: it makes no more backend calls
   and writes no reply, and the main loop's core_shutdown unhides the host.
   It must be safe to call at any time and cheap: a flag the signal
   handler sets. The fake replay clock answers false. */
bool sys_stopping(void);
/* The names in a directory, without "." and "..", as the bytes the file
   system gives (not always UTF-8), in any order: a malloc'd array of
   *count malloc'd strings. NULL when the directory cannot be read. */
char **sys_listdir(const char *path, size_t *count);
const char *sys_home(void);              /* $HOME, or the password database's */
void sys_log(const char *fmt, ...);      /* a line in the log; never compared */
/* One reply line, without its newline, to stdout. */
void sys_write_stdout(const char *line, size_t n);

#endif
