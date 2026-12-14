/* The real host_os (host_mac.h), in Objective-C with manual reference
   counting (-fno-objc-arc); each entry point that sends runs inside its own
   autorelease pool. Written for the compat guard's strict Objective-C
   analyzer the way src/mac/backend.m is (its header says how): every object
   sent to is first checked with isKindOfClass: against a CLASS() literal,
   inside an OUT_OF_LINE helper that takes it as an argument. */

#import <AppKit/AppKit.h>

#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach/mach_time.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/proc_info.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/un.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <objc/runtime.h>

#include "host_mac.h"

extern char **environ;

#define CLASS(name) ((Class)objc_getClass(#name))
#define OUT_OF_LINE __attribute__((noinline))

#define TMUX_TIMEOUT_MS 1000
#define TMUX_MAX_OUTPUT (1024 * 1024)
#define READ_CHUNK 4096
/* How long a tmux answer is reused: every guarded call walks the hosts
   afresh, and under tmux that is two tmux runs on the main queue. */
#define TMUX_CACHE_MS 2000
#define TMUX_CACHE_SLOTS 4

/* Reads pid's kinfo_proc. False with *why NULL when the process is gone,
   or with *why "not permitted" when sysctl refused. */
static bool proc_of(int pid, struct kinfo_proc *kp, const char **why)
{
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, pid};
    size_t len = sizeof *kp;
    memset(kp, 0, sizeof *kp);
    if (sysctl(mib, 4, kp, &len, NULL, 0) != 0) {
        if (errno == EPERM || errno == EACCES)
            *why = "not permitted";
        return false;
    }
    return len == sizeof *kp && kp->kp_proc.p_pid == pid;
}

static bool mac_parent(void *ctx, int pid, int *ppid, const char **why)
{
    struct kinfo_proc kp;
    (void)ctx;
    if (!proc_of(pid, &kp, why))
        return false;
    *ppid = (int)kp.kp_eproc.e_ppid;
    return true;
}

static bool mac_name(void *ctx, int pid, char *buf, size_t n, const char **why)
{
    struct kinfo_proc kp;
    (void)ctx;
    if (n == 0 || !proc_of(pid, &kp, why) || !kp.kp_proc.p_comm[0])
        return false;
    snprintf(buf, n, "%.*s", (int)sizeof kp.kp_proc.p_comm, kp.kp_proc.p_comm);
    return true;
}

static bool mac_tty(void *ctx, int pid, char *buf, size_t n)
{
    struct kinfo_proc kp;
    const char *dn;
    const char *why = NULL;
    (void)ctx;
    if (n == 0 || !proc_of(pid, &kp, &why))
        return false;
    if (!(kp.kp_proc.p_flag & P_CONTROLT) || kp.kp_eproc.e_tdev == NODEV)
        return false;
    dn = devname(kp.kp_eproc.e_tdev, S_IFCHR);
    if (!dn || !dn[0] || dn[0] == '?' || dn[0] == '#')
        return false;
    return (size_t)snprintf(buf, n, "/dev/%s", dn) < n;
}

/* s's text as malloc'd UTF-8; NULL for nil, anything not a string, or "" */
OUT_OF_LINE static char *utf8_of(id s)
{
    CFIndex len, max;
    char *r;
    if (![s isKindOfClass:CLASS(NSString)])
        return NULL;
    len = CFStringGetLength((CFStringRef)s);
    if (len == 0)
        return NULL;
    max = CFStringGetMaximumSizeForEncoding(len, kCFStringEncodingUTF8) + 1;
    r = malloc((size_t)max);
    if (!r)
        return NULL;
    if (!CFStringGetCString((CFStringRef)s, r, max, kCFStringEncodingUTF8)) {
        free(r);
        return NULL;
    }
    return r;
}

/* a's bundle id when a is a running application with a regular activation
   policy, else NULL */
OUT_OF_LINE static char *regular_bundle(id a)
{
    if (![a isKindOfClass:CLASS(NSRunningApplication)])
        return NULL;
    if ([a activationPolicy] != NSApplicationActivationPolicyRegular)
        return NULL;
    return utf8_of([a bundleIdentifier]);
}

static char *mac_regular_app(void *ctx, int pid)
{
    (void)ctx;
    @autoreleasepool {
        NSRunningApplication *a =
            [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
        if (!a)
            return NULL;
        return regular_bundle(a);
    }
}

/* The path of the tmux server's listening unix-domain socket, into buf.
   Returns 0, or an errno (EPERM when libproc refuses, ENOENT when the
   server listens on no such socket). */
static int server_socket(int pid, char *buf, size_t n)
{
    struct proc_fdinfo *fds;
    int size, got, i, count, err = ENOENT;

    errno = 0;
    size = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, NULL, 0);
    if (size <= 0)
        return errno ? errno : ESRCH;
    size += 16 * (int)sizeof *fds;   /* room for a few opened meanwhile */
    fds = malloc((size_t)size);
    if (!fds)
        return ENOMEM;
    errno = 0;
    got = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, fds, size);
    if (got <= 0) {
        err = errno ? errno : ESRCH;
        free(fds);
        return err;
    }
    count = got / (int)sizeof *fds;
    for (i = 0; i < count; i++) {
        struct socket_fdinfo si;
        const char *path;
        if (fds[i].proc_fdtype != PROX_FDTYPE_SOCKET)
            continue;
        errno = 0;
        if (proc_pidfdinfo(pid, fds[i].proc_fd, PROC_PIDFDSOCKETINFO, &si,
                           sizeof si) != (int)sizeof si) {
            if (errno == EPERM)
                err = EPERM;
            continue;
        }
        if (si.psi.soi_family != AF_UNIX || si.psi.soi_kind != SOCKINFO_UN ||
            !(si.psi.soi_options & SO_ACCEPTCONN))
            continue;
        path = si.psi.soi_proto.pri_un.unsi_addr.ua_sun.sun_path;
        if (!path[0] || strnlen(path, sizeof
                si.psi.soi_proto.pri_un.unsi_addr.ua_sun.sun_path) >= n)
            continue;
        snprintf(buf, n, "%s", path);
        free(fds);
        return 0;
    }
    free(fds);
    return err;
}

/* $TMUX's first field (the socket of the server this process runs under) */
static bool env_socket(char *buf, size_t n)
{
    const char *t = getenv("TMUX"), *comma;
    size_t len;
    if (!t || !t[0])
        return false;
    comma = strchr(t, ',');
    len = comma ? (size_t)(comma - t) : strlen(t);
    if (len == 0 || len >= n)
        return false;
    memcpy(buf, t, len);
    buf[len] = '\0';
    return true;
}

static uint64_t now_ms(void)
{
    static mach_timebase_info_data_t tb;
    if (tb.denom == 0)
        mach_timebase_info(&tb);
    return mach_absolute_time() * tb.numer / tb.denom / 1000000u;
}

/* Kills child if it still runs, and reaps it. */
static void finish(pid_t child)
{
    int st;
    kill(child, SIGKILL);
    while (waitpid(child, &st, 0) == -1 && errno == EINTR)
        ;
}

/* "not permitted" when connecting to the socket at path is refused (a
   sandbox, or the socket's permissions), else NULL; any other failure is
   left for tmux itself to report. */
static const char *refused_socket(const char *path)
{
    struct sockaddr_un sa;
    int fd, rc;
    if (strlen(path) >= sizeof sa.sun_path)
        return NULL;
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return errno == EPERM || errno == EACCES ? "not permitted" : NULL;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path);
    do
        rc = connect(fd, (struct sockaddr *)&sa, (socklen_t)sizeof sa);
    while (rc != 0 && errno == EINTR);
    rc = rc == 0 ? 0 : errno;
    close(fd);
    return rc == EPERM || rc == EACCES ? "not permitted" : NULL;
}

/* Starts bin with args: stdin and stderr /dev/null, stdout a pipe whose
   read end goes to *outfd, signals at their defaults and none blocked.
   Returns 0, or nonzero with *why set. */
static int spawn_tmux(const char *bin, char **args, pid_t *child, int *outfd,
                      const char **why)
{
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    sigset_t none, all;
    int pipefd[2], rc;

    if (pipe(pipefd) != 0) {
        *why = "a pipe could not be made";
        return -1;
    }
    /* 10.9 has no pipe2, so another thread that forks between pipe() and
       these calls could still inherit the pipe; this narrows the window,
       it does not close it. The dup2 below gives tmux its own stdout
       without the flag. */
    if (fcntl(pipefd[0], F_SETFD, FD_CLOEXEC) == -1 ||
        fcntl(pipefd[1], F_SETFD, FD_CLOEXEC) == -1) {
        close(pipefd[0]);
        close(pipefd[1]);
        *why = "the pipe could not be set up";
        return -1;
    }
    if (posix_spawn_file_actions_init(&fa) != 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        *why = "tmux could not be set up to start";
        return -1;
    }
    if (posix_spawnattr_init(&attr) != 0) {
        posix_spawn_file_actions_destroy(&fa);
        close(pipefd[0]);
        close(pipefd[1]);
        *why = "tmux could not be set up to start";
        return -1;
    }
    sigemptyset(&none);
    sigfillset(&all);
    rc = posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    if (rc == 0)
        rc = posix_spawn_file_actions_adddup2(&fa, pipefd[1], 1);
    if (rc == 0)
        rc = posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    /* only 0, 1 and 2 reach tmux; SIGPIPE and the rest at their defaults,
       whatever this process ignores or blocks */
    if (rc == 0)
        rc = posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT |
                                      POSIX_SPAWN_SETSIGDEF |
                                      POSIX_SPAWN_SETSIGMASK);
    if (rc == 0)
        rc = posix_spawnattr_setsigdefault(&attr, &all);
    if (rc == 0)
        rc = posix_spawnattr_setsigmask(&attr, &none);
    if (rc != 0) {
        posix_spawnattr_destroy(&attr);
        posix_spawn_file_actions_destroy(&fa);
        close(pipefd[0]);
        close(pipefd[1]);
        *why = "tmux could not be set up to start";
        return -1;
    }
    rc = posix_spawn(child, bin, &fa, &attr, args, environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);
    close(pipefd[1]);
    if (rc != 0) {
        close(pipefd[0]);
        *why = rc == EPERM || rc == EACCES ? "not permitted"
               : "tmux could not be started";
        return -1;
    }
    *outfd = pipefd[0];
    return 0;
}

static char *mac_tmux(void *ctx, int server_pid, const char *const *argv,
                      const char **why)
{
    char sock[PATH_MAX], bin[PROC_PIDPATHINFO_MAXSIZE];
    char **args;
    char *out = NULL;
    size_t nargs = 0, i, len = 0, cap = 0;
    int outfd, rc, st, err;
    pid_t child;
    uint64_t deadline;
    bool eof = false, exited = false;
    const char *fail = NULL;

    (void)ctx;
    err = server_socket(server_pid, sock, sizeof sock);
    if (err != 0 && !env_socket(sock, sizeof sock)) {
        *why = err == EPERM ? "not permitted"
               : "the tmux server's socket was not found";
        return NULL;
    }
    errno = 0;
    if (proc_pidpath(server_pid, bin, sizeof bin) <= 0) {
        *why = errno == EPERM ? "not permitted"
               : "the tmux server's executable was not found";
        return NULL;
    }
    while (argv[nargs])
        nargs++;
    args = calloc(nargs + 4, sizeof *args);
    if (!args) {
        *why = "out of memory";
        return NULL;
    }
    args[0] = bin;
    args[1] = "-S";
    args[2] = sock;
    for (i = 0; i < nargs; i++)
        args[3 + i] = (char *)argv[i];
    fail = refused_socket(sock);
    if (fail) {
        free(args);
        *why = fail;
        return NULL;
    }
    rc = spawn_tmux(bin, args, &child, &outfd, why);
    free(args);
    if (rc != 0)
        return NULL;

    deadline = now_ms() + TMUX_TIMEOUT_MS;
    while (!fail && !eof) {
        struct pollfd p;
        uint64_t now = now_ms();
        ssize_t r;
        if (now >= deadline) {
            fail = "timed out";
            break;
        }
        p.fd = outfd;
        p.events = POLLIN;
        p.revents = 0;
        rc = poll(&p, 1, (int)(deadline - now));
        if (rc < 0 && errno == EINTR)
            continue;
        if (rc < 0) {
            fail = "tmux's output could not be read";
            break;
        }
        if (rc == 0)
            continue;   /* the deadline check above ends it */
        if (len + READ_CHUNK + 1 > cap) {
            size_t nc = cap ? cap * 2 : 2 * READ_CHUNK;
            char *nb;
            if (len > TMUX_MAX_OUTPUT) {
                fail = "tmux said too much";
                break;
            }
            nb = realloc(out, nc);
            if (!nb) {
                fail = "out of memory";
                break;
            }
            out = nb;
            cap = nc;
        }
        r = read(outfd, out + len, READ_CHUNK);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0)
            fail = "tmux's output could not be read";
        else if (r == 0)
            eof = true;
        else
            len += (size_t)r;
    }
    close(outfd);
    /* stdout closed; give tmux what is left of the second to exit */
    while (!fail && !exited) {
        pid_t w = waitpid(child, &st, WNOHANG);
        if (w == child) {
            exited = true;
        } else if (w == -1 && errno == ECHILD) {
            /* reaped already (SIGCHLD ignored): its status is lost */
            exited = true;
            st = 0;
        } else if (w == -1 && errno != EINTR) {
            fail = "tmux could not be waited for";
        } else if (now_ms() >= deadline) {
            fail = "timed out";
        } else {
            usleep(5000);
        }
    }
    if (fail) {
        finish(child);
        free(out);
        *why = fail;
        return NULL;
    }
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        free(out);
        *why = "tmux reported an error";
        return NULL;
    }
    if (!out) {
        out = malloc(1);
        if (!out) {
            *why = "out of memory";
            return NULL;
        }
    }
    out[len] = '\0';
    return out;
}

/* A successful tmux answer, kept TMUX_CACHE_MS for the same server and
   arguments; a failure is never kept, so the next call asks again. */
typedef struct {
    char *key;      /* the server's pid and the arguments, joined */
    char *out;
    uint64_t at;
} tmux_answer;

static tmux_answer g_tmux_cache[TMUX_CACHE_SLOTS];
static pthread_mutex_t g_tmux_lock = PTHREAD_MUTEX_INITIALIZER;

/* "PID\x1fARG\x1fARG..."; malloc'd, NULL when out of memory. */
static char *tmux_key(int server_pid, const char *const *argv)
{
    size_t n = 16, i;
    char *key;
    for (i = 0; argv[i]; i++)
        n += strlen(argv[i]) + 1;
    key = malloc(n);
    if (!key)
        return NULL;
    snprintf(key, n, "%d", server_pid);
    for (i = 0; argv[i]; i++) {
        strcat(key, "\x1f");
        strcat(key, argv[i]);
    }
    return key;
}

static char *copied(const char *s)
{
    char *c = malloc(strlen(s) + 1);
    if (c)
        strcpy(c, s);
    return c;
}

static char *mac_tmux_cached(void *ctx, int server_pid, const char *const *argv,
                             const char **why)
{
    char *key = tmux_key(server_pid, argv), *out = NULL;
    uint64_t now = now_ms();
    size_t i, slot = 0;
    if (!key)
        return mac_tmux(ctx, server_pid, argv, why);
    pthread_mutex_lock(&g_tmux_lock);
    for (i = 0; i < TMUX_CACHE_SLOTS && !out; i++)
        if (g_tmux_cache[i].key && strcmp(g_tmux_cache[i].key, key) == 0 &&
            now - g_tmux_cache[i].at < TMUX_CACHE_MS)
            out = copied(g_tmux_cache[i].out);
    pthread_mutex_unlock(&g_tmux_lock);
    if (out) {
        free(key);
        return out;
    }
    out = mac_tmux(ctx, server_pid, argv, why);
    if (!out) {
        free(key);
        return NULL;
    }
    pthread_mutex_lock(&g_tmux_lock);
    /* the same key's slot, else an empty one, else the oldest */
    for (i = 0; i < TMUX_CACHE_SLOTS; i++)
        if (!g_tmux_cache[i].key || g_tmux_cache[i].at < g_tmux_cache[slot].at)
            slot = i;
    for (i = 0; i < TMUX_CACHE_SLOTS; i++)
        if (g_tmux_cache[i].key && strcmp(g_tmux_cache[i].key, key) == 0)
            slot = i;
    free(g_tmux_cache[slot].key);
    free(g_tmux_cache[slot].out);
    g_tmux_cache[slot].out = copied(out);
    g_tmux_cache[slot].key = g_tmux_cache[slot].out ? key : NULL;
    if (!g_tmux_cache[slot].out)
        free(key);
    g_tmux_cache[slot].at = now_ms();
    pthread_mutex_unlock(&g_tmux_lock);
    return out;
}

static const host_os mac_os = {
    NULL, mac_parent, mac_name, mac_regular_app, mac_tty, mac_tmux_cached
};

const host_os *host_mac_os(void)
{
    return &mac_os;
}
