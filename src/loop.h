#ifndef CU_LOOP_H
#define CU_LOOP_H

#include <stdbool.h>
#include <stddef.h>

/* The core's main loops (src/core/core.h). Each reads lines from its input,
   calls core_timer_fire when core_deadline passes, and stops on end of
   input or on SIGTERM, SIGHUP or SIGINT. Either way it calls core_shutdown
   and ends with status 0; a read error ends it with 1. Call core_init
   first. */

/* In POSIX C, on fd, with select(): it returns the status. The protocol
   tests run the core on it. */
int loop_posix_run(int fd);

/* On the Mac, on fd 0, with GCD sources on the main queue under
   AppKit's event loop (cu_run_main_loop): it exits with the status and
   does not return. */
int loop_gcd_run(void);

/* What the loops share (src/loop_shared.c, POSIX C). */

/* Installs a handler for SIGTERM, SIGHUP and SIGINT that only records the
   signal, without SA_RESTART, so a sleep it interrupts returns early. When
   wake_fd is not -1 the handler also writes a byte to it. Call again with
   -1 before closing that fd. */
void loop_catch_signals(int wake_fd);

/* One of those signals arrived. This backs sys.h's sys_stopping, so the
   core abandons the request in hand. */
bool loop_stopping(void);

/* Input split into lines at "\n", the way both loops frame it. A line is
   handed over without its "\n"; the core deals with a "\r" before it. */
typedef struct {
    char *buf;
    size_t start, len, cap;   /* unread bytes are buf[start, len) */
} loop_lines;

/* Room for the next read, of at least 64 KiB: *room bytes at the result.
   It may move the buffer, so lines handed over before are gone. */
char *loop_lines_space(loop_lines *lines, size_t *room);
/* n bytes were read into that room. */
void loop_lines_added(loop_lines *lines, size_t n);
/* The next whole line, if there is one. */
bool loop_lines_next(loop_lines *lines, const char **line, size_t *n);
/* At end of input: what is left after the last "\n", if anything. */
bool loop_lines_rest(loop_lines *lines, const char **line, size_t *n);
void loop_lines_free(loop_lines *lines);

#endif
