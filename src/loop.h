#ifndef CU_LOOP_H
#define CU_LOOP_H

#include <stdbool.h>

/* A main loop for the core (src/core/core.h), in POSIX C: it reads lines
   from fd, runs the idle unhide when core_idle_deadline passes, and stops
   on end of input or on SIGTERM, SIGHUP or SIGINT. Either way it calls
   core_shutdown and returns 0; a read error returns 1. Call core_init
   first. */
int loop_posix_run(int fd);

/* One of those signals arrived. The handler only records it, without
   SA_RESTART, so a sleep it interrupts returns early. This backs sys.h's
   sys_stopping: the sys_stopping and sys_sleep built beside this loop
   answer from it, so the core abandons the request in hand. */
bool loop_posix_stopping(void);

#endif
