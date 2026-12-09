/* Ask the window server whether the process PID is "not responding", as
   the Dock and Force Quit see it.

       unresponsive-probe PID

   Prints "unresponsive" and exits 1, or "responsive" and exits 0. A
   process the window server does not know as an application prints
   "not-registered" and exits 3: nothing about it could be tested. Exits 77
   when this macOS lacks the private CGS functions, and 2 on a usage error.

   CGSMainConnectionID and CGSEventIsAppUnresponsive are private
   CoreGraphics functions, declared here and found with dlsym, so a macOS
   without them skips rather than fails to link. */
#include <ApplicationServices/ApplicationServices.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

typedef int cgs_connection;
typedef cgs_connection (*main_connection_fn)(void);
typedef Boolean (*is_unresponsive_fn)(cgs_connection, const ProcessSerialNumber *);

int main(int argc, char **argv)
{
    main_connection_fn main_connection;
    is_unresponsive_fn is_unresponsive;
    ProcessSerialNumber psn;
    char *end;
    long pid;

    if (argc != 2) {
        fprintf(stderr, "usage: unresponsive-probe PID\n");
        return 2;
    }
    pid = strtol(argv[1], &end, 10);
    if (*argv[1] == '\0' || *end != '\0' || pid <= 0) {
        fprintf(stderr, "unresponsive-probe: not a pid: %s\n", argv[1]);
        return 2;
    }
    main_connection = (main_connection_fn)dlsym(RTLD_DEFAULT, "CGSMainConnectionID");
    is_unresponsive = (is_unresponsive_fn)dlsym(RTLD_DEFAULT, "CGSEventIsAppUnresponsive");
    if (!main_connection || !is_unresponsive) {
        fprintf(stderr, "unresponsive-probe: this macOS lacks CGSMainConnectionID or CGSEventIsAppUnresponsive\n");
        return 77;
    }
    if (GetProcessForPID((pid_t)pid, &psn) != noErr) {
        fprintf(stderr, "unresponsive-probe: pid %ld is not an application the window server knows\n", pid);
        printf("not-registered\n");
        return 3;
    }
    if (is_unresponsive(main_connection(), &psn)) {
        printf("unresponsive\n");
        return 1;
    }
    printf("responsive\n");
    return 0;
}
