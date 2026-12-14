/* Runs the real host walk from this process and prints what it found, for
   tests/host-live.sh:
     host_probe            hosts: a,b / complete: yes|no / reason: ...
     host_probe --tmux PID asks the tmux reader for list-clients on the
                           server PID: result: ... or why: ..., then
                           elapsed_ms: N, and unreaped: yes|no (whether
                           a child of this probe is left to reap)
   Exits 77 when this process has no window server session to ask. */

#import <ApplicationServices/ApplicationServices.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../../src/mac/host_mac.h"

static long now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long)tv.tv_sec * 1000 + (long)(tv.tv_usec / 1000);
}

static int ask_tmux(int pid)
{
    const host_os *os = host_mac_os();
    const char *argv[] = {"list-clients", NULL};
    const char *why = "no reason given";
    long t0 = now_ms();
    char *out = os->tmux(os->ctx, pid, argv, &why);
    long dt = now_ms() - t0;
    if (out)
        printf("result: %s\n", out);
    else
        printf("why: %s\n", why);
    printf("elapsed_ms: %ld\n", dt);
    printf("unreaped: %s\n",
           waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD ? "no" : "yes");
    free(out);
    return 0;
}

/* Asks the same question twice: the second answer comes from the cache. */
static int ask_tmux_twice(int pid)
{
    const host_os *os = host_mac_os();
    const char *argv[] = {"list-clients", NULL};
    const char *why = "no reason given";
    char *first = os->tmux(os->ctx, pid, argv, &why), *second;
    long t0 = now_ms(), dt;
    second = os->tmux(os->ctx, pid, argv, &why);
    dt = now_ms() - t0;
    printf("same: %s\n", first && second && strcmp(first, second) == 0 ? "yes" : "no");
    printf("second_ms: %ld\n", dt);
    free(first);
    free(second);
    return 0;
}

int main(int argc, char **argv)
{
    CFDictionaryRef session = CGSessionCopyCurrentDictionary();
    host_found found;
    size_t i;

    if (!session) {
        fprintf(stderr, "host_probe: no window server session\n");
        return 77;
    }
    CFRelease(session);
    if (argc == 3 && strcmp(argv[1], "--tmux") == 0)
        return ask_tmux(atoi(argv[2]));
    if (argc == 3 && strcmp(argv[1], "--tmux-twice") == 0)
        return ask_tmux_twice(atoi(argv[2]));
    if (argc != 1) {
        fprintf(stderr, "usage: host_probe [--tmux PID | --tmux-twice PID]\n");
        return 2;
    }
    host_find(host_mac_os(), (int)getpid(), &found);
    printf("hosts: ");
    for (i = 0; i < found.n; i++)
        printf("%s%s", i ? "," : "", found.bundles[i]);
    printf("\ncomplete: %s\n", found.complete ? "yes" : "no");
    printf("reason: %s\n", found.reason ? found.reason : "");
    host_found_free(&found);
    return 0;
}
