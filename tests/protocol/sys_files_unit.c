/* Unit checks for src/sys_files.c on a real temporary directory: sys_listdir
   returns every entry's bytes as the file system gives them, and
   sys_listdir_jv (src/server.c's, until Task 5) decodes UTF-8 names and keeps
   a name that is not UTF-8 with its bad bytes as U+DC80..U+DCFF. The
   non-UTF-8 checks are skipped
   when the filesystem refuses such a name (EILSEQ) or renames it (HFS+
   stores x\xff as x%FF). */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../../src/json.h"
#include "../../src/sys.h"

jv *sys_listdir_jv(const char *path);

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

static int has_units(const jv *names, const uint16_t *u, size_t n)
{
    size_t i;
    for (i = 0; i < jv_arr_len(names); i++) {
        const jv *s = jv_arr_get(names, i);
        if (jv_str_len(s) == n && memcmp(jv_str_units(s), u, n * sizeof *u) == 0) return 1;
    }
    return 0;
}

static int has_bytes(char **names, size_t n, const char *bytes)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (strcmp(names[i], bytes) == 0) return 1;
    return 0;
}

static int has_utf8(const jv *names, const char *utf8)
{
    size_t i;
    for (i = 0; i < jv_arr_len(names); i++)
        if (jv_str_eq(jv_arr_get(names, i), utf8)) return 1;
    return 0;
}

int main(void)
{
    static const uint16_t raw[] = { 'x', 0xDCFF, '.', 'a', 'p', 'p' };
    static const uint16_t emoji[] = { 0xD83D, 0xDE00, '.', 'a', 'p', 'p' };
    const char *tmpdir = getenv("TMPDIR");
    char dir[1024], gone[1100];
    int raw_made, raw_seen = 0;
    size_t i, n;
    jv *names;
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
        for (i = 0; i < n; i++) free(raw_names[i]);
        free(raw_names);
    }

    names = sys_listdir_jv(dir);
    check(names != NULL, "sys_listdir_jv returns a list");
    if (names) {
        check(jv_arr_len(names) == (size_t)(3 + raw_made), "every entry, without . and ..");
        check(has_utf8(names, "Safari.app"), "an ASCII name");
        /* HFS+ stores names decomposed (NFD). */
        check(has_utf8(names, "Caf\xc3\xa9.app") || has_utf8(names, "Cafe\xcc\x81.app"), "a UTF-8 name");
        check(has_units(names, emoji, 6), "a name outside the BMP, as a surrogate pair");
        for (i = 0; i < jv_arr_len(names); i++)
            if (jv_str_len(jv_arr_get(names, i)) == 6 && jv_str_units(jv_arr_get(names, i))[0] == 'x') raw_seen = 1;
        if (raw_made && raw_seen)
            check(has_units(names, raw, 6), "a non-UTF-8 name, its byte 0xFF as U+DCFF");
        else
            printf("sys_files: SKIP the non-UTF-8 name check (the filesystem %s it)\n",
                   raw_made ? "renamed" : "refused");
        jv_unref(names);
    }
    rm(dir, "Safari.app");
    rm(dir, "Caf\xc3\xa9.app");
    rm(dir, "\xf0\x9f\x98\x80.app");
    if (raw_made) rm(dir, "x\xff.app");
    check(rmdir(dir) == 0, "the directory was left as found");
    snprintf(gone, sizeof gone, "%s/absent", dir);
    check(sys_listdir(gone, &n) == NULL, "a missing directory gives NULL");
    check(sys_listdir_jv(gone) == NULL, "a missing directory gives NULL (OSError)");

    setenv("HOME", "/tmp/cu-home//", 1);
    check(strcmp(sys_home(), "/tmp/cu-home") == 0, "sys_home strips trailing slashes");

    if (failures) return 1;
    printf("sys_files: %d checks passed\n", checks);
    return 0;
}
