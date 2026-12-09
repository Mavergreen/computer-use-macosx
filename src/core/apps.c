/* The installed applications that request_access's description lists. */

#include <stdlib.h>
#include <string.h>

#include "../sys.h"
#include "text.h"
#include "tools.h"

#define MAX_APPS 80

/* A file name as UTF-8, each byte that is not part of valid UTF-8 as U+FFFD
   (text.c's utf8_clean would merge a bad sequence into one). */
static void put_name(text *t, const char *name, size_t n)
{
    unsigned char c;
    size_t i = 0, len;
    while (i < n) {
        c = (unsigned char)name[i];
        len = c < 0x80 ? 1 : c >= 0xC2 && c <= 0xDF ? 2 : c >= 0xE0 && c <= 0xEF ? 3
            : c >= 0xF0 && c <= 0xF4 ? 4 : 0;
        if (len && len <= n - i && utf8_valid(name + i, len)) {
            text_put(t, name + i, len);
            i += len;
        } else {
            text_put(t, "\xef\xbf\xbd", 3);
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
    text out = { NULL, 0, 0 };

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

    text_put(&out, "", 0);
    if (napps) text_puts(&out, " Available applications on this machine: ");
    for (i = 0; i < napps; i++) {
        if (i) text_puts(&out, ", ");
        put_name(&out, apps[i], strlen(apps[i]));
        free(apps[i]);
    }
    if (napps) text_puts(&out, ".");
    return out.s;
}
