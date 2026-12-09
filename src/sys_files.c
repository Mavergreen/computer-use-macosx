/* The filesystem half of the real sys.h: the home directory and the names
   in a directory. tests/protocol's runners link the fake backend's versions
   instead of this file. */

#define _POSIX_C_SOURCE 200809L

#include <dirent.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#include "sys.h"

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
