#ifndef CU_SYS_POSIX_H
#define CU_SYS_POSIX_H

#include <stdbool.h>

/* What src/sys_posix.c adds to sys.h for src/main.c. */

/* Makes HOME/.cache/claude-mavericks, then opens $CU_MAVERICKS_LOG
   (default HOME/.cache/claude-mavericks/cu.log) for appending,
   line-buffered. False, with errno set, when the log cannot be opened. */
bool sys_open_log(const char *home);

#endif
