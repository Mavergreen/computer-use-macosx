/* The fake sys.h's clock half: sys_now is the virtual clock, sys_sleep is
   logged as a "sleep" call and advances it, and the log is dropped. */

#include "../../src/sys.h"
#include "fake_backend.h"

double sys_now(void) { return fake_now(); }

void sys_sleep(double seconds)
{
    yyjson_mut_val *p = yyjson_mut_obj(fake_calls_doc());
    yyjson_mut_obj_add_real(fake_calls_doc(), p, "seconds", seconds);
    fake_append_call("sleep", p);
    fake_advance(seconds);
}

bool sys_stopping(void) { return false; }   /* a replay has no signals */

void sys_log(const char *fmt, ...) { (void)fmt; }
