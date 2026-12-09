/* The installed applications that request_access's description lists. */

#include <stdlib.h>
#include <string.h>

#include "../sys.h"
#include "tools.h"

#define MAX_APPS 80

typedef struct {
    char *s;
    size_t n, cap;
} buf;

static void put(buf *b, const char *s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->n + n + 1) * 2;
        b->s = realloc(b->s, b->cap);
        if (!b->s) abort();
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}

static void put_s(buf *b, const char *s) { put(b, s, strlen(s)); }

/* The length of the valid UTF-8 sequence at s, or 0. */
static size_t utf8_len(const unsigned char *s, size_t n)
{
    size_t len, i;
    unsigned c, min;
    if (s[0] < 0x80) return 1;
    if (s[0] >= 0xC2 && s[0] <= 0xDF) len = 2, c = s[0] & 0x1F, min = 0x80;
    else if (s[0] >= 0xE0 && s[0] <= 0xEF) len = 3, c = s[0] & 0x0F, min = 0x800;
    else if (s[0] >= 0xF0 && s[0] <= 0xF4) len = 4, c = s[0] & 0x07, min = 0x10000;
    else return 0;
    if (len > n) return 0;
    for (i = 1; i < len; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;
        c = (c << 6) | (s[i] & 0x3F);
    }
    if (c < min || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) return 0;
    return len;
}

/* A file name as UTF-8, each byte that is not part of valid UTF-8 as U+FFFD. */
static void put_name(buf *b, const char *name, size_t n)
{
    const unsigned char *s = (const unsigned char *)name;
    size_t i = 0, len;
    while (i < n) {
        len = utf8_len(s + i, n - i);
        if (len) {
            put(b, name + i, len);
            i += len;
        } else {
            put(b, "\xef\xbf\xbd", 3);
            i++;
        }
    }
}

static int by_bytes(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

char *apps_suffix(void)
{
    const char *home = sys_home();
    const char *dirs[3];
    char *user_dir, **names, *apps[MAX_APPS];
    size_t napps = 0, count, d, i, k, len;
    buf out = { NULL, 0, 0 };

    user_dir = malloc(strlen(home) + sizeof "/Applications");
    if (!user_dir) abort();
    strcpy(user_dir, home);
    strcat(user_dir, "/Applications");
    dirs[0] = "/Applications";
    dirs[1] = "/Applications/Utilities";
    dirs[2] = user_dir;
    for (d = 0; d < 3; d++) {
        names = sys_listdir(dirs[d], &count);
        if (!names) continue;
        qsort(names, count, sizeof *names, by_bytes);
        for (i = 0; i < count; i++) {
            len = strlen(names[i]);
            if (napps < MAX_APPS && len >= 4 && strcmp(names[i] + len - 4, ".app") == 0) {
                names[i][len - 4] = 0;
                for (k = 0; k < napps && strcmp(apps[k], names[i]) != 0; k++)
                    ;
                if (k == napps) {
                    apps[napps++] = names[i];
                    continue;
                }
            }
            free(names[i]);
        }
        free(names);
    }
    free(user_dir);

    put(&out, "", 0);
    if (napps) put_s(&out, " Available applications on this machine: ");
    for (i = 0; i < napps; i++) {
        if (i) put_s(&out, ", ");
        put_name(&out, apps[i], strlen(apps[i]));
        free(apps[i]);
    }
    if (napps) put_s(&out, ".");
    return out.s;
}
