/* The real host_os for the walk in host_walk.h: sysctl for the process
   tree, NSRunningApplication for apps, libproc and the server's own tmux
   binary for tmux. Reads process state only: no events, no screen. */

#ifndef CU_HOST_MAC_H
#define CU_HOST_MAC_H

#include "../host_walk.h"

const host_os *host_mac_os(void);

#endif
