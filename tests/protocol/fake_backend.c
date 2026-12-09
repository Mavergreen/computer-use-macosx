/* The C twin of tests/protocol/fake_cu.py, and the fake sys.h. Every backend
   call appends [name, {param: value}] to the call log, with fake_cu's
   parameter names and defaults, then pops that function's canned queue. A
   canned {"raise": [Type, msg]} raises; otherwise the entry is the result.
   An empty queue gives the entry in defaults.json, except that
   read_clipboard returns the last write_clipboard text, and wait and
   hold_key advance the virtual clock.

   The fake's sys.h is split: sys_listdir and sys_home are here, and the
   virtual clock's sys_now, sys_sleep and sys_log are in fake_clock.c, so
   runner-live can link src/sys_posix.c's real clock instead (and never
   links src/sys_files.c). */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/backend.h"
#include "../../src/sys.h"
#include "fake_backend.h"

static jv *g_calls;
static const jv *g_defaults;
static jv *g_canned;          /* name -> array */
static jv *g_canned_used;     /* name -> int index */
static const jv *g_listdir;
static char *g_host;
static jv *g_clipboard;
static double g_clock = 1000.0;
static FILE *g_stream;
static char no_result_tag;

static jv *dup_str(const char *utf8)
{
    jv *v = jv_str_utf8(utf8);
    if (!v) abort();
    return v;
}

void fake_configure(const jv *scenario, const jv *defaults)
{
    const jv *host = jv_obj_get(scenario, "host_bundle");
    const jv *canned = jv_obj_get(scenario, "canned");
    size_t i;
    g_defaults = defaults;
    g_listdir = jv_obj_get(scenario, "listdir");
    free(g_host);
    g_host = host && jv_kind_of(host) == JV_STR ? jv_str_to_utf8(host) : NULL;
    jv_unref(g_calls);
    g_calls = jv_arr();
    jv_unref(g_canned);
    g_canned = jv_obj();
    jv_unref(g_canned_used);
    g_canned_used = jv_obj();
    if (canned && jv_kind_of(canned) == JV_OBJ) {
        for (i = 0; i < jv_obj_len(canned); i++) {
            char *name = jv_str_to_utf8(jv_obj_key(canned, i));
            if (!jv_obj_get(defaults, name)) {
                fprintf(stderr, "fake: canned results for unknown cu function: %s\n", name);
                exit(2);
            }
            jv_obj_set(g_canned, name, jv_ref(jv_obj_val(canned, i)));
            jv_obj_set(g_canned_used, name, jv_int(0));
            free(name);
        }
    }
    jv_unref(g_clipboard);
    g_clipboard = jv_ref(jv_obj_get(defaults, "read_clipboard"));
    g_clock = 1000.0;
}

jv *fake_calls(void) { return g_calls; }

void fake_append_call(const char *name, jv *params)
{
    jv *call = jv_arr();
    jv_arr_push(call, dup_str(name));
    jv_arr_push(call, params);
    jv_arr_push(g_calls, call);
    if (g_stream) {
        char *text = json_dump_py(call, 0);
        fprintf(g_stream, "%s\n", text);
        fflush(g_stream);
        free(text);
    }
}

void fake_stream_calls(FILE *f) { g_stream = f; }

void fake_advance(double seconds) { g_clock += seconds; }

double fake_now(void) { return g_clock; }

/* fake_cu._call: log the call, then pop the queue. Returns the canned
   result (new reference), NULL with the exception set, or &NO_RESULT. */
#define NO_RESULT ((jv *)&no_result_tag)
static jv *call(const char *name, jv *params, cu_exc *e)
{
    const jv *queue = jv_obj_get(g_canned, name);
    jv *used, *r;
    long long k;
    fake_append_call(name, params);
    if (!queue || jv_kind_of(queue) != JV_ARR) return NO_RESULT;
    used = jv_obj_get(g_canned_used, name);
    k = jv_int_val(used);
    if ((size_t)k >= jv_arr_len(queue)) return NO_RESULT;
    jv_obj_set(g_canned_used, name, jv_int(k + 1));
    r = jv_arr_get(queue, (size_t)k);
    if (jv_kind_of(r) == JV_OBJ && jv_obj_len(r) == 1 && jv_obj_get(r, "raise")) {
        const jv *spec = jv_obj_get(r, "raise");
        char *type = jv_str_to_utf8(jv_arr_get(spec, 0));
        const jv *msg = jv_arr_get(spec, 1);
        char *text;
        /* str() of a KeyError is the repr of its argument. */
        text = strcmp(type, "KeyError") == 0 ? py_repr_unicode(msg) : jv_str_to_utf8(msg);
        cu_raise(e, type, "%s", text);
        free(type);
        free(text);
        return NULL;
    }
    return jv_ref(r);
}

/* fake_cu._default */
static jv *dflt(const char *name, jv *r)
{
    if (r != NO_RESULT) return r;
    return jv_ref(jv_obj_get(g_defaults, name));
}

static jv *ret(const char *name, jv *params, cu_exc *e)
{
    jv *r = call(name, params, e);
    if (!r) return NULL;
    return dflt(name, r);
}

static void ret_void(const char *name, jv *params, cu_exc *e) { jv_unref(ret(name, params, e)); }

static jv *xy(double x, double y)
{
    jv *p = jv_obj();
    jv_obj_set(p, "x", jv_float(x));
    jv_obj_set(p, "y", jv_float(y));
    return p;
}

/* ---- backend.h ---- */

void cu_backend_init(void) {}

const char *cu_host_bundle(void) { return g_host; }

jv *cu_list_displays(cu_exc *e) { return ret("list_displays", jv_obj(), e); }

jv *cu_screenshot(const jv *display_id, double jpeg_quality, int max_dim, cu_exc *e)
{
    jv *p = jv_obj();
    jv_obj_set(p, "display_id", display_id ? jv_ref((jv *)display_id) : jv_null());
    jv_obj_set(p, "jpeg_quality", jv_float(jpeg_quality));
    jv_obj_set(p, "max_dim", jv_int(max_dim));
    return ret("screenshot", p, e);
}

jv *cu_zoom_region(const jv *display_id, double x, double y, double w, double h, cu_exc *e)
{
    jv *p = jv_obj(), *region = jv_arr();
    jv_arr_push(region, jv_float(x));
    jv_arr_push(region, jv_float(y));
    jv_arr_push(region, jv_float(w));
    jv_arr_push(region, jv_float(h));
    jv_obj_set(p, "display_id", jv_ref((jv *)display_id));
    jv_obj_set(p, "region_screen", region);
    jv_obj_set(p, "jpeg_quality", jv_float(0.85));
    return ret("zoom_region", p, e);
}

jv *cu_write_jpeg_to_disk(const char *b64, cu_exc *e)
{
    jv *p = jv_obj();
    jv_obj_set(p, "b64", dup_str(b64));
    return ret("write_jpeg_to_disk", p, e);
}

jv *cu_cursor_position(cu_exc *e) { return ret("cursor_position", jv_obj(), e); }

void cu_mouse_move(double x, double y, cu_exc *e) { ret_void("mouse_move", xy(x, y), e); }

static void click(const char *name, double x, double y, unsigned long long flags, cu_exc *e)
{
    jv *p = xy(x, y);
    jv_obj_set(p, "flags", jv_int((long long)flags));
    ret_void(name, p, e);
}

void cu_left_click(double x, double y, unsigned long long f, cu_exc *e) { click("left_click", x, y, f, e); }
void cu_right_click(double x, double y, unsigned long long f, cu_exc *e) { click("right_click", x, y, f, e); }
void cu_middle_click(double x, double y, unsigned long long f, cu_exc *e) { click("middle_click", x, y, f, e); }
void cu_double_click(double x, double y, unsigned long long f, cu_exc *e) { click("double_click", x, y, f, e); }
void cu_triple_click(double x, double y, unsigned long long f, cu_exc *e) { click("triple_click", x, y, f, e); }

static jv *xy_none(void)
{
    jv *p = jv_obj();
    jv_obj_set(p, "x", jv_null());
    jv_obj_set(p, "y", jv_null());
    return p;
}

void cu_left_mouse_down(cu_exc *e) { ret_void("left_mouse_down", xy_none(), e); }
void cu_left_mouse_up(cu_exc *e) { ret_void("left_mouse_up", xy_none(), e); }

void cu_left_click_drag(double ex, double ey, const double *start_xy, cu_exc *e)
{
    jv *p = jv_obj();
    jv_obj_set(p, "end_x", jv_float(ex));
    jv_obj_set(p, "end_y", jv_float(ey));
    jv_obj_set(p, "start_x", start_xy ? jv_float(start_xy[0]) : jv_null());
    jv_obj_set(p, "start_y", start_xy ? jv_float(start_xy[1]) : jv_null());
    jv_obj_set(p, "steps", jv_int(20));
    jv_obj_set(p, "dwell", jv_float(0.01));
    ret_void("left_click_drag", p, e);
}

void cu_scroll_directional(double x, double y, const jv *direction, long long amount, cu_exc *e)
{
    jv *p = xy(x, y);
    jv_obj_set(p, "direction", jv_ref((jv *)direction));
    jv_obj_set(p, "amount", jv_int(amount));
    ret_void("scroll_directional", p, e);
}

void cu_key(const jv *combo, long long repeat, cu_exc *e)
{
    jv *p = jv_obj();
    jv_obj_set(p, "combo", jv_ref((jv *)combo));
    jv_obj_set(p, "repeat", jv_int(repeat));
    ret_void("key", p, e);
}

void cu_hold_key(const jv *combo, double duration, cu_exc *e)
{
    jv *p = jv_obj(), *r;
    jv_obj_set(p, "combo", jv_ref((jv *)combo));
    jv_obj_set(p, "duration", jv_float(duration));
    r = call("hold_key", p, e);
    if (!r) return;
    fake_advance(duration > 0.0 ? duration : 0.0);
    jv_unref(dflt("hold_key", r));
}

void cu_type_text(const jv *text, cu_exc *e)
{
    jv *p = jv_obj();
    jv_obj_set(p, "text", jv_ref((jv *)text));
    jv_obj_set(p, "per_char_delay", jv_float(0.0));
    ret_void("type_text", p, e);
}

unsigned long long cu_parse_modifiers(const jv *text, cu_exc *e)
{
    jv *p = jv_obj(), *r;
    unsigned long long flags = 0;
    jv_obj_set(p, "text", jv_ref((jv *)text));
    r = ret("parse_modifiers", p, e);
    if (!r) return 0;
    if (jv_kind_of(r) == JV_INT || jv_kind_of(r) == JV_BOOL) flags = (unsigned long long)jv_int_val(r);
    jv_unref(r);
    return flags;
}

jv *cu_open_application(const jv *app, cu_exc *e)
{
    jv *p = jv_obj();
    jv_obj_set(p, "app", jv_ref((jv *)app));
    jv_obj_set(p, "wait_seconds", jv_float(3.0));
    return ret("open_application", p, e);
}

static jv *bundle_none(void)
{
    jv *p = jv_obj();
    jv_obj_set(p, "bundle_id", jv_null());
    return p;
}

jv *cu_hide_host(cu_exc *e) { return ret("hide_host", bundle_none(), e); }
jv *cu_unhide_host(cu_exc *e) { return ret("unhide_host", bundle_none(), e); }
jv *cu_host_display_name(cu_exc *e) { return ret("host_display_name", jv_obj(), e); }
jv *cu_frontmost_bundle(cu_exc *e) { return ret("frontmost_bundle", jv_obj(), e); }

int cu_host_window_at_point(double x, double y, cu_exc *e)
{
    jv *r = ret("host_window_at_point", xy(x, y), e);
    int hit;
    if (!r) return 0;
    hit = py_truthy(r);
    jv_unref(r);
    return hit;
}

jv *cu_list_window_locations(const char *const *bundle_ids, int n, cu_exc *e)
{
    jv *p = jv_obj(), *ids = jv_arr();
    int i;
    for (i = 0; i < n; i++) jv_arr_push(ids, dup_str(bundle_ids[i]));
    jv_obj_set(p, "bundle_ids", ids);
    return ret("list_window_locations", p, e);
}

jv *cu_list_running_applications(cu_exc *e) { return ret("list_running_applications", jv_obj(), e); }

jv *cu_read_clipboard(cu_exc *e)
{
    jv *r = call("read_clipboard", jv_obj(), e);
    if (r == NO_RESULT) return jv_ref(g_clipboard);
    return r;
}

void cu_write_clipboard(const jv *text, cu_exc *e)
{
    jv *p = jv_obj(), *r;
    jv_obj_set(p, "text", jv_ref((jv *)text));
    r = call("write_clipboard", p, e);
    if (!r) return;
    jv_unref(g_clipboard);
    g_clipboard = jv_ref((jv *)text);
    jv_unref(dflt("write_clipboard", r));
}

void cu_wait(long long ms, cu_exc *e)
{
    jv *p = jv_obj(), *r;
    jv_obj_set(p, "ms", jv_int(ms));
    r = call("wait", p, e);
    if (!r) return;
    fake_advance((ms > 0 ? (double)ms : 0.0) / 1000.0);
    jv_unref(dflt("wait", r));
}

/* ---- sys.h: the files half (fake_clock.c has the clock half) ---- */

jv *sys_listdir(const char *path)
{
    const jv *names = g_listdir ? jv_obj_get(g_listdir, path) : NULL;
    if (!names || jv_kind_of(names) != JV_ARR) return NULL;
    return jv_ref((jv *)names);
}

const char *sys_home(void) { return "~"; }
