/* The fake sys.h's clock half, for replay: time.time is fake_cu's virtual
   clock, time.sleep is recorded and advances it, and the log is dropped.
   runner-live links src/sys_posix.c instead. */

#include "../../src/sys.h"
#include "fake_backend.h"

double sys_now(void) { return fake_now(); }

void sys_sleep(double seconds)
{
    jv *p = jv_obj();
    jv_obj_set(p, "seconds", jv_float(seconds));
    fake_append_call("sleep", p);
    fake_advance(seconds);
}

void sys_log(const char *fmt, ...) { (void)fmt; }
