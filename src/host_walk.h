/* Finding the host GUI app(s) of this engine by walking the process tree,
   and the tmux clients when the walk passes through a tmux server. Pure
   C99 with no OS calls: everything it learns comes through host_os, so the
   tests can run it over a fake process table. */

#ifndef CU_HOST_WALK_H
#define CU_HOST_WALK_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    void *ctx;
    /* false when the process is gone (*why left NULL) or the read was
       refused (*why set to a static string, e.g. "not permitted") */
    bool (*parent)(void *ctx, int pid, int *ppid, const char **why);
    /* the executable's basename, e.g. "tmux"; false when unknown (*why
       left NULL) or the read was refused (*why set, as for parent) */
    bool (*name)(void *ctx, int pid, char *buf, size_t n, const char **why);
    /* malloc'd bundle id when pid is a running app with a regular
       activation policy, else NULL */
    char *(*regular_app)(void *ctx, int pid);
    /* the controlling tty path ("/dev/ttys003"); false when none */
    bool (*tty)(void *ctx, int pid, char *buf, size_t n);
    /* runs the tmux server's own binary with argv on its socket, ~1 s
       timeout; malloc'd stdout, or NULL with *why set (static string).
       argv is the arguments after the binary (no "-S socket"), ending in
       NULL, e.g. {"list-clients", "-t", "claudes", "-F", "#{client_pid}",
       NULL}. */
    char *(*tmux)(void *ctx, int server_pid, const char *const *argv,
                  const char **why);
} host_os;

typedef struct {
    char **bundles;   /* distinct, in discovery order */
    size_t n;
    bool complete;    /* every query along the way succeeded */
    char *reason;     /* malloc'd, set when n == 0 */
} host_found;

void host_find(const host_os *os, int self_pid, host_found *out);
/* env: the CU_MAVERICKS_HOST value. Returns false when env is NULL or
   empty (walk instead). "none": empty, complete, reason
   "turned off by CU_MAVERICKS_HOST=none". */
bool host_from_override(const char *env, host_found *out);
/* complete fresh replaces known; incomplete fresh adds its bundles to
   known. known->reason follows fresh when known ends empty. */
void host_merge(host_found *known, const host_found *fresh);
void host_found_free(host_found *f);

#endif
