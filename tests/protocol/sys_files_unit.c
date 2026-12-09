/* Unit checks for src/sys_files.c on a real temporary directory: sys_listdir
   returns every entry's bytes as the file system gives them, including a
   name that is not UTF-8. That check is skipped only when the filesystem
   refuses such a name (EILSEQ) or stores it renamed (HFS+ stores x\xff as
   x%FF), which is asked of the filesystem itself. */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../src/sys.h"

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
    check(rmdir(dir) == 0, "the directory was left as found");
    snprintf(gone, sizeof gone, "%s/absent", dir);
    check(sys_listdir(gone, &n) == NULL, "a missing directory gives NULL");

    setenv("HOME", "/tmp/cu-home//", 1);
    check(strcmp(sys_home(), "/tmp/cu-home") == 0, "sys_home strips trailing slashes");

    if (failures) return 1;
    printf("sys_files: %d checks passed\n", checks);
    return 0;
}
