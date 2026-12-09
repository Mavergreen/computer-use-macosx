#ifndef CU_STDIN_LOOP_H
#define CU_STDIN_LOOP_H

/* mcp_server._stdin_lines with main()'s loop and its finally: reads fd
   until EOF, hands each line to server_handle_line, ticks server_idle_tick
   after each quiet second, and runs server_unhide_on_exit at the end.
   Returns the process exit status: 0 at EOF, 1 when an exception escapes
   main(). A stop signal exits 0 from inside (sys_exit_if_stopped). */
int stdin_loop_run(int fd);

#endif
