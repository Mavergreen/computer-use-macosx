#ifndef CU_SYS_H
#define CU_SYS_H

#include "json.h"

/* What mcp_server takes from the os, time and log modules. The real version
   is src/sys_posix.c (Task 4); tests/protocol/fake_backend.c has a virtual
   clock. */

double sys_now(void);                    /* time.time() */
void sys_sleep(double seconds);          /* time.sleep() */
/* os.listdir(path): an array of JV_STR names, decoded from UTF-8, in any
   order; NULL when Python would raise OSError. */
jv *sys_listdir(const char *path);
const char *sys_home(void);              /* os.path.expanduser("~") */
void sys_log(const char *fmt, ...);      /* log(); the text is never compared */

#endif
