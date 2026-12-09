#ifndef CU_SYS_H
#define CU_SYS_H

#include "json.h"

/* What mcp_server takes from the os, time and log modules. The real version
   is src/sys_posix.c (with src/sys_posix.h for signals, the log file and
   stdout); the fake is tests/protocol/fake_backend.c (files) and
   tests/protocol/fake_clock.c (a virtual clock). */

double sys_now(void);                    /* time.time() */
void sys_sleep(double seconds);          /* time.sleep() */
/* os.listdir(path): an array of JV_STR names, decoded from UTF-8, with each
   byte that is not valid UTF-8 as U+DC80..U+DCFF (the raw-byte convention of
   tests/protocol's scenarios), in any
   order; NULL when Python would raise OSError. */
jv *sys_listdir(const char *path);
const char *sys_home(void);              /* os.path.expanduser("~") */
void sys_log(const char *fmt, ...);      /* log(); the text is never compared */

#endif
