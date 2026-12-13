/* The filesystem half of the real sys.h: the home directory, the names
   in a directory and the desktop lock. tests/protocol's runners link the
   fake backend's versions instead of this file. */

#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE    /* flock on OS X */
#define _DEFAULT_SOURCE     /* and on glibc */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "sys.h"
#include "sys_files.h"

static char *g_home;

/* $HOME if it is set, else the password database's; trailing slashes are
   dropped, and "" becomes "/". */
const char *sys_home(void)
{
    const char *h = getenv("HOME");
    size_t n;
    if (g_home) return g_home;
    if (!h) {
        struct passwd *pw = getpwuid(getuid());
        h = pw && pw->pw_dir ? pw->pw_dir : "";
    }
    n = strlen(h);
    while (n && h[n - 1] == '/') n--;
    g_home = malloc(n + 2);
    if (!g_home) abort();
    memcpy(g_home, h, n);
    g_home[n] = 0;
    if (!n) strcpy(g_home, "/");
    return g_home;
}

char **sys_listdir(const char *path, size_t *count)
{
    DIR *d = opendir(path);
    struct dirent *ent;
    char **names = NULL;
    size_t n = 0, cap = 0;
    if (!d) return NULL;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 16;
            names = realloc(names, cap * sizeof *names);
            if (!names) abort();
        }
        names[n] = malloc(strlen(ent->d_name) + 1);
        if (!names[n]) abort();
        strcpy(names[n], ent->d_name);
        n++;
    }
    closedir(d);
    if (!names) {
        names = malloc(sizeof *names);
        if (!names) abort();
    }
    *count = n;
    return names;
}

/* ---- The desktop lock ------------------------------------------------------ */

static bool g_lock_held;    /* this process took the lock; the open file keeps it */

static char *dup_text(const char *s)
{
    char *p = malloc(strlen(s) + 1);
    if (!p) abort();
    strcpy(p, s);
    return p;
}

static bool lock_error(const char *path, const char *why, char **holder)
{
    char buf[1400];
    snprintf(buf, sizeof buf, "error: the desktop lock file %s cannot be used: %s", path, why);
    *holder = dup_text(buf);
    return false;
}

/* "pid PID, WHO", with each control character of WHO (a newline, a tab,
   DEL) a space, so the record stays one line whoever names the client. */
static void lock_record(const char *who, char *text, size_t cap)
{
    size_t i, start;
    snprintf(text, cap, "pid %ld, ", (long)getpid());
    start = strlen(text);
    snprintf(text + start, cap - start, "%s", who);
    for (i = start; text[i]; i++)
        if ((unsigned char)text[i] < 0x20 || (unsigned char)text[i] == 0x7f) text[i] = ' ';
}

/* sys_desktop_lock on a file of the caller's choosing (the unit test's);
   sys_desktop_lock itself uses sys_desktop_lock_path's. */
bool sys_desktop_lock_at(const char *path, const char *who, char **holder)
{
    struct stat st;
    char rec[400], text[512];
    ssize_t n;
    size_t len;
    int fd;
    if (g_lock_held) return true;
    fd = open(path, O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return lock_error(path, strerror(errno), holder);
    if (fstat(fd, &st) != 0 || st.st_uid != getuid() || !S_ISREG(st.st_mode)) {
        close(fd);
        return lock_error(path, "it is not a regular file owned by this user", holder);
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        int busy = errno == EWOULDBLOCK;
        int e = errno;
        n = busy ? pread(fd, rec, sizeof rec - 1, 0) : -1;
        close(fd);
        if (!busy) return lock_error(path, strerror(e), holder);
        if (n < 0) n = 0;
        rec[n] = 0;
        while (n && (rec[n - 1] == '\n' || rec[n - 1] == '\r')) rec[--n] = 0;
        *holder = dup_text(n ? rec : "pid unknown, unknown client");
        return false;
    }
    lock_record(who, text, sizeof text);
    len = strlen(text);
    /* A record that cannot be written leaves the lock held all the same:
       another session is still refused, only without the holder named. */
    if (ftruncate(fd, 0) != 0)
        sys_log("the desktop lock %s is held, but its record cannot be cleared: %s", path, strerror(errno));
    else if ((n = pwrite(fd, text, len, 0)) < 0 || (size_t)n != len)
        sys_log("the desktop lock %s is held, but its record cannot be written: %s", path,
                n < 0 ? strerror(errno) : "a short write");
    g_lock_held = true;     /* fd stays open: closing it would drop the lock */
    return true;
}

/* The lock file, malloc'd: computer-use-macosx-UID.lock in the user's
   temporary directory, which on the Mac is the per-user one confstr names
   (/var/folders/.../T, which no other user can write), and elsewhere
   $TMPDIR, or /tmp without it. The uid stays in the name, for the shared
   /tmp. */
char *sys_desktop_lock_path(void)
{
    const char *d = NULL;
    char *path;
    size_t n, cap;
#ifdef _CS_DARWIN_USER_TEMP_DIR
    char dir[1024];
    size_t got = confstr(_CS_DARWIN_USER_TEMP_DIR, dir, sizeof dir);
    if (got > 1 && got <= sizeof dir) d = dir;
#endif
    if (!d) d = getenv("TMPDIR");
    if (!d || !*d) d = "/tmp";
    n = strlen(d);
    while (n > 1 && d[n - 1] == '/') n--;
    cap = n + sizeof "/computer-use-macosx-.lock" + 24;
    path = malloc(cap);
    if (!path) abort();
    snprintf(path, cap, "%.*s/computer-use-macosx-%lu.lock", (int)n, d, (unsigned long)getuid());
    return path;
}

bool sys_desktop_lock(const char *who, char **holder)
{
    char *path = sys_desktop_lock_path();
    bool held = sys_desktop_lock_at(path, who, holder);
    free(path);
    return held;
}
