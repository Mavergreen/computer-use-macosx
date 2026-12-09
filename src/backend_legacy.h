#ifndef CU_BACKEND_LEGACY_H
#define CU_BACKEND_LEGACY_H

#include "json.h"
#include "py.h"

/* The Python-shaped backend that src/server.c and src/mac/cu_actions.m
   still use until Task 5 retypes the Mac backend; src/backend.h includes it
   when CU_LEGACY_BACKEND is defined. One function per cu_actions function,
   same name with a cu_ prefix. Dict results are jv objects with Python's
   keys. A function that
   returns jv * returns a new reference, or NULL with the exception set; a
   void function signals an exception only through the cu_exc. The real Mac
   backend arrives in Task 5; tests/protocol/fake_backend.c replays recorded
   results. */

void cu_backend_init(void);                 /* cu_actions import side effects (Task 5); no-op in the fake */
const char *cu_host_bundle(void);           /* HOST_BUNDLE, a byte string; NULL if None */

jv *cu_list_displays(cu_exc *);
jv *cu_screenshot(const jv *display_id /* JV_NULL = main */, double jpeg_quality, int max_dim, cu_exc *);
/* display_id is _last_shot["displayId"] as it came from cu_screenshot; the
   region is screen points, which are floats when a display origin is. */
jv *cu_zoom_region(const jv *display_id, double x, double y, double w, double h, cu_exc *);
jv *cu_write_jpeg_to_disk(const char *b64, cu_exc *);   /* JV_STR path */
jv *cu_cursor_position(cu_exc *);
void cu_mouse_move(double x, double y, cu_exc *);
void cu_left_click(double x, double y, unsigned long long flags, cu_exc *);
void cu_right_click(double x, double y, unsigned long long flags, cu_exc *);
void cu_middle_click(double x, double y, unsigned long long flags, cu_exc *);
void cu_double_click(double x, double y, unsigned long long flags, cu_exc *);
void cu_triple_click(double x, double y, unsigned long long flags, cu_exc *);
void cu_left_mouse_down(cu_exc *);
void cu_left_mouse_up(cu_exc *);
void cu_left_click_drag(double ex, double ey, const double *start_xy /* NULL = cursor */, cu_exc *);
void cu_scroll_directional(double x, double y, const jv *direction, long long amount, cu_exc *);
/* repeat is int(args.get("repeat", 1)). Python passes a long when that
   overflows int64; the server then passes LLONG_MAX or LLONG_MIN. */
void cu_key(const jv *combo, long long repeat, cu_exc *);
void cu_hold_key(const jv *combo, double duration, cu_exc *);
void cu_type_text(const jv *text, cu_exc *);
unsigned long long cu_parse_modifiers(const jv *text, cu_exc *);
jv *cu_open_application(const jv *app, cu_exc *);
jv *cu_hide_host(cu_exc *);
jv *cu_unhide_host(cu_exc *);
jv *cu_host_display_name(cu_exc *);
jv *cu_frontmost_bundle(cu_exc *);
int cu_host_window_at_point(double x, double y, cu_exc *);
jv *cu_list_window_locations(const char *const *bundle_ids, int n, cu_exc *);
jv *cu_list_running_applications(cu_exc *);
jv *cu_read_clipboard(cu_exc *);
void cu_write_clipboard(const jv *text, cu_exc *);
void cu_wait(long long ms, cu_exc *);

#endif
