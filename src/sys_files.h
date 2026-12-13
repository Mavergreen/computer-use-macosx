#ifndef CU_SYS_FILES_H
#define CU_SYS_FILES_H

#include <stdbool.h>

/* For tests only: what src/sys_files.c exposes beyond sys.h, so that
   tests/protocol/sys_files_unit.c can lock a file of its own choosing
   and check the path the engine would use. The engine calls neither. */

/* sys_desktop_lock on the file at path. */
bool sys_desktop_lock_at(const char *path, const char *who, char **holder);
/* The lock file sys_desktop_lock uses, malloc'd. */
char *sys_desktop_lock_path(void);

#endif
