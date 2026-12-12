/* Unit checks for src/sys_files.c on a real temporary directory: sys_listdir
   returns every entry's bytes as the file system gives them, including a
   name that is not UTF-8. That check is skipped only when the filesystem
   refuses such a name (EILSEQ) or stores it renamed (HFS+ stores x\xff as
   x%FF), which is asked of the filesystem itself. */

#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE    /* confstr's _CS_DARWIN_USER_TEMP_DIR, as in src/sys_files.c */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../../src/sys.h"

/* sys_files.c's lock on a path of the test's choosing, and the path
   sys_desktop_lock uses. */
bool sys_desktop_lock_at(const char *path, const char *who, char **holder);
char *sys_desktop_lock_path(void);

static int failures, checks;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) {
        failures++;
        fprintf(stderr, "sys_files: FAIL %s\n", what);
    }
}

static int touch(const char *dir, const char *name)
{
    char path[1024];
    int fd;
    snprintf(path, sizeof path, "%s/%s", dir, name);
    fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return 0;
    close(fd);
    return 1;
}

static void rm(const char *dir, const char *name)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    unlink(path);
}

static int has_bytes(char **names, size_t n, const char *bytes)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (strcmp(names[i], bytes) == 0) return 1;
    return 0;
}

/* Whether the file system stored x\xff.app under another name: HFS+
   escapes the byte as x%FF.app. Asked of the file system, not of
   sys_listdir, so that a listing that mangles the name still fails. */
static int renamed(const char *dir)
{
    char path[1100];
    struct stat st;
    snprintf(path, sizeof path, "%s/x%%FF.app", dir);
    return lstat(path, &st) == 0;
}

/* The lock is in the user's temporary directory (the spec's "One driver
   at a time"): on the Mac the per-user one confstr names, whatever
   $TMPDIR says; elsewhere $TMPDIR, then /tmp. */
static void check_desktop_lock_path(void)
{
    char want[1200], *got;
    const char *saved = getenv("TMPDIR");
    char *keep = saved ? strdup(saved) : NULL;
#ifdef _CS_DARWIN_USER_TEMP_DIR
    char dir[1024];
    size_t n = confstr(_CS_DARWIN_USER_TEMP_DIR, dir, sizeof dir);
    check(n > 1 && n <= sizeof dir, "confstr names the user's temporary directory");
    n = strlen(dir);
    while (n > 1 && dir[n - 1] == '/') dir[--n] = 0;
    snprintf(want, sizeof want, "%s/computer-use-macosx-%lu.lock", dir, (unsigned long)getuid());
    setenv("TMPDIR", "/tmp/cu-elsewhere/", 1);
    got = sys_desktop_lock_path();
    check(strcmp(got, want) == 0, "the lock is in confstr's per-user temporary directory, not $TMPDIR");
    free(got);
#else
    setenv("TMPDIR", "/tmp/cu-elsewhere/", 1);
    snprintf(want, sizeof want, "/tmp/cu-elsewhere/computer-use-macosx-%lu.lock", (unsigned long)getuid());
    got = sys_desktop_lock_path();
    check(strcmp(got, want) == 0, "the lock is in $TMPDIR");
    free(got);
    unsetenv("TMPDIR");
    snprintf(want, sizeof want, "/tmp/computer-use-macosx-%lu.lock", (unsigned long)getuid());
    got = sys_desktop_lock_path();
    check(strcmp(got, want) == 0, "the lock is in /tmp without $TMPDIR");
    free(got);
#endif
    if (keep) setenv("TMPDIR", keep, 1);
    else unsetenv("TMPDIR");
    free(keep);
}

/* The desktop lock: a forked child takes it and waits on a pipe (and an
   alarm, so a failure cannot hang), the parent finds it held with the
   child's record, then takes it once the child is gone; a symlink at the
   path is refused. */
static void check_desktop_lock(const char *dir)
{
    char path[1100], link[1100], want[64], *holder = NULL;
    int up[2], down[2], status = 0;
    pid_t kid;
    char c = 0;
    snprintf(path, sizeof path, "%s/lock", dir);
    snprintf(link, sizeof link, "%s/lock-link", dir);
    if (pipe(up) != 0 || pipe(down) != 0) {
        check(0, "pipes for the lock child");
        return;
    }
    kid = fork();
    if (kid == 0) {
        char *h = NULL;
        alarm(20);
        close(up[0]);
        close(down[1]);
        c = sys_desktop_lock_at(path, "child", &h) ? 'y' : 'n';
        if (write(up[1], &c, 1) != 1) _exit(3);
        if (read(down[0], &c, 1) < 0) _exit(3);
        _exit(0);
    }
    close(up[1]);
    close(down[0]);
    alarm(30);
    check(kid > 0 && read(up[0], &c, 1) == 1 && c == 'y', "the child takes the lock");
    check(!sys_desktop_lock_at(path, "parent", &holder), "the parent finds the lock held");
    snprintf(want, sizeof want, "pid %ld, child", (long)kid);
    check(holder && strcmp(holder, want) == 0, "the holder is the child's pid and name");
    free(holder);
    holder = NULL;
    check(write(down[1], "x", 1) == 1, "release the child");
    check(waitpid(kid, &status, 0) == kid && WIFEXITED(status) && WEXITSTATUS(status) == 0, "the child exits");
    check(sys_desktop_lock_at(path, "parent", &holder), "the parent takes the lock once the child is gone");
    check(sys_desktop_lock_at(path, "parent", &holder), "taking it again is still true");
    free(holder);
    alarm(0);
    close(up[0]);
    close(down[1]);
    unlink(path);
}

static void check_desktop_lock_symlink(const char *dir)
{
    char target[1100], link[1100], *holder = NULL;
    int fork_ok;
    pid_t kid;
    int status = 0;
    /* In a child, since the parent's lock is held for the process's life. */
    snprintf(target, sizeof target, "%s/target", dir);
    snprintf(link, sizeof link, "%s/lock-link", dir);
    check(touch(dir, "target"), "create a symlink's target");
    check(symlink(target, link) == 0, "create the symlink");
    kid = fork();
    fork_ok = kid >= 0;
    if (kid == 0) {
        int ok = !sys_desktop_lock_at(link, "x", &holder) && holder && strncmp(holder, "error: ", 7) == 0 &&
                 strstr(holder, link) != NULL;
        _exit(ok ? 0 : 1);
    }
    check(fork_ok && waitpid(kid, &status, 0) == kid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "a symlink at the path is refused, naming the path");
    unlink(link);
    unlink(target);
}

int main(void)
{
    const char *tmpdir = getenv("TMPDIR");
    char dir[1024], gone[1100];
    int raw_made;
    size_t i, n;
    char **raw_names;

    snprintf(dir, sizeof dir, "%s/cu-sys-files.%ld", tmpdir && *tmpdir ? tmpdir : "/tmp", (long)getpid());
    if (mkdir(dir, 0700) != 0) {
        perror("sys_files: mkdir");
        return 2;
    }
    check(touch(dir, "Safari.app"), "create Safari.app");
    check(touch(dir, "Caf\xc3\xa9.app"), "create Caf\xc3\xa9.app");
    check(touch(dir, "\xf0\x9f\x98\x80.app"), "create an emoji name");
    errno = 0;
    raw_made = touch(dir, "x\xff.app");
    if (!raw_made && errno != EILSEQ) check(0, "create x\\xff.app");

    raw_names = sys_listdir(dir, &n);
    check(raw_names != NULL, "sys_listdir returns a list");
    if (raw_names) {
        check(n == (size_t)(3 + raw_made), "every entry's bytes, without . and ..");
        check(has_bytes(raw_names, n, "Safari.app"), "an ASCII name's bytes");
        check(has_bytes(raw_names, n, "Caf\xc3\xa9.app") || has_bytes(raw_names, n, "Cafe\xcc\x81.app"),
              "a UTF-8 name's bytes");
        check(has_bytes(raw_names, n, "\xf0\x9f\x98\x80.app"), "a name outside the BMP, as UTF-8");
        if (raw_made && !renamed(dir))
            check(has_bytes(raw_names, n, "x\xff.app"), "a non-UTF-8 name's bytes");
        else
            printf("sys_files: SKIP the non-UTF-8 name check (the filesystem %s it)\n",
                   raw_made ? "renamed" : "refused");
        for (i = 0; i < n; i++) free(raw_names[i]);
        free(raw_names);
    }

    rm(dir, "Safari.app");
    rm(dir, "Caf\xc3\xa9.app");
    rm(dir, "\xf0\x9f\x98\x80.app");
    if (raw_made) rm(dir, "x\xff.app");
    check_desktop_lock_path();
    check_desktop_lock_symlink(dir);
    check_desktop_lock(dir);
    check(rmdir(dir) == 0, "the directory was left as found");
    snprintf(gone, sizeof gone, "%s/absent", dir);
    check(sys_listdir(gone, &n) == NULL, "a missing directory gives NULL");

    setenv("HOME", "/tmp/cu-home//", 1);
    check(strcmp(sys_home(), "/tmp/cu-home") == 0, "sys_home strips trailing slashes");

    if (failures) return 1;
    printf("sys_files: %d checks passed\n", checks);
    return 0;
}
