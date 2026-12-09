/* The filesystem half of the real sys.h: the home directory and the names
   in a directory. sys_listdir_jv is os.listdir for src/server.c, until Task
   5 removes it. tests/protocol's runner-live links the fake backend's
   versions instead of this file. */

#define _POSIX_C_SOURCE 200809L

#include <dirent.h>
#include <pwd.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#include "json.h"
#include "sys.h"

static char *g_home;

/* port: mcp_server._installed_apps (os.path.expanduser("~"): $HOME if set,
   else the password database; trailing slashes dropped; "" becomes "/") */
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

/* helper: the length of a valid UTF-8 sequence at s (strict: no overlong
   forms, no surrogates, nothing past U+10FFFF), or 0; *cp gets its code point */
static size_t utf8_seq(const unsigned char *s, size_t n, uint32_t *cp)
{
    size_t len, i;
    uint32_t c, min;
    if (s[0] < 0x80) {
        *cp = s[0];
        return 1;
    }
    if (s[0] >= 0xC2 && s[0] <= 0xDF) { len = 2; c = s[0] & 0x1F; min = 0x80; }
    else if (s[0] >= 0xE0 && s[0] <= 0xEF) { len = 3; c = s[0] & 0x0F; min = 0x800; }
    else if (s[0] >= 0xF0 && s[0] <= 0xF4) { len = 4; c = s[0] & 0x07; min = 0x10000; }
    else return 0;
    if (len > n) return 0;
    for (i = 1; i < len; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;
        c = (c << 6) | (s[i] & 0x3F);
    }
    if (c < min || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) return 0;
    *cp = c;
    return len;
}

/* helper: a file name's bytes as a JV_STR: UTF-8 decoded, and each byte
   that is not part of valid UTF-8 as U+DC80..U+DCFF (the raw-byte
   convention), so the server gets back the exact bytes Python's listdir
   gives */
static jv *name_str(const char *name)
{
    const unsigned char *s = (const unsigned char *)name;
    size_t n = strlen(name), i = 0, k = 0, len;
    uint16_t *u = malloc((n ? n : 1) * 2 * sizeof *u);
    uint32_t cp;
    jv *v;
    if (!u) abort();
    while (i < n) {
        len = utf8_seq(s + i, n - i, &cp);
        if (!len) {
            u[k++] = (uint16_t)(0xDC00 + s[i]);
            i++;
            continue;
        }
        if (cp >= 0x10000) {
            cp -= 0x10000;
            u[k++] = (uint16_t)(0xD800 + (cp >> 10));
            u[k++] = (uint16_t)(0xDC00 + (cp & 0x3FF));
        } else {
            u[k++] = (uint16_t)cp;
        }
        i += len;
    }
    v = jv_str_u16(u, k);
    free(u);
    return v;
}

/* port: mcp_server._installed_apps (os.listdir), for src/server.c */
jv *sys_listdir_jv(const char *path);
jv *sys_listdir_jv(const char *path)
{
    DIR *d = opendir(path);
    struct dirent *ent;
    jv *names;
    if (!d) return NULL;
    names = jv_arr();
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        jv_arr_push(names, name_str(ent->d_name));
    }
    closedir(d);
    return names;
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
