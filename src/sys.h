#ifndef CU_SYS_H
#define CU_SYS_H

#include <stdbool.h>
#include <stddef.h>

/* What the engine takes from the operating system. The real version is
   src/sys_posix.c (with src/sys_posix.h for the log file) and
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
/* Takes the per-user desktop lock for this process, or finds it held: a
   flock on computer-use-macosx-UID.lock in the user's temporary directory
   (on the Mac confstr's _CS_DARWIN_USER_TEMP_DIR, elsewhere $TMPDIR or
   /tmp), opened without following a symlink and used only when it is a
   regular file this user owns.
   true: held by this process (taking it the first time, recording "pid
   PID, WHO" in it; held until the process exits). false: *holder is a
   malloc'd text: the holder's record, "pid PID, WHO"; or, when the lock
   file cannot be used for any other reason (not ours, a symlink, ...),
   "error: " and the reason, naming the path. WHO's control characters
   are written as spaces, so the record stays one line; a record that
   cannot be written is logged, and the lock is held all the same.
   A sandboxed process gets its container's temporary directory from
   confstr, so its lock file is its own and it does not see another
   session's lock (ruling R23: documented, not worked around, since a
   sandboxed server can neither post events nor read the screen).
   src/sys_files.h declares, for tests only, the lock on a path of the
   caller's choosing and the path this one uses. */
bool sys_desktop_lock(const char *who, char **holder);
const char *sys_home(void);              /* $HOME, or the password database's */
void sys_log(const char *fmt, ...);      /* a line in the log; never compared */
/* One reply line, without its newline, to stdout. */
void sys_write_stdout(const char *line, size_t n);

#endif
