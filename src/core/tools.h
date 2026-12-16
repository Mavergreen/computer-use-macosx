#ifndef CU_CORE_TOOLS_H
#define CU_CORE_TOOLS_H

/* Inside the core: the tool table and the simple tools (tools.c), the
   tools that take screen coordinates (coords.c), the captures (capture.c),
   the batch (batch.c), the installed-app list (apps.c), and the session
   state they share with core.c. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "yyjson.h"

#include "../backend.h"
#include "args.h"
#include "error.h"
#include "text.h"

/* The last full screenshot, which coordinates in requests refer to. */
typedef struct {
    int64_t width, height;                  /* of the image */
    uint32_t display_id;
    int64_t origin_x, origin_y;             /* of the display, in points */
    int64_t display_width, display_height;  /* of the display */
} shot_frame;

/* What the session remembers between requests. */
typedef struct {
    double idle_unhide;         /* seconds without a request before the host reappears */
    double last_activity;       /* sys_now() at the last tools/call */
    bool buttons;               /* request button labels with masked captures */
    bool we_hid;                /* the core hid apps and has not unhidden them */
    bool idle_pending;          /* a tools/call came, and the idle check has not run since */
    bool mouse_held;            /* left_mouse_down left the button down */
    bool has_display;           /* switch_display chose a display */
    uint32_t display;           /* ... this one */
    bool has_shot;              /* a screenshot was taken */
    shot_frame shot;            /* ... and this was its frame */
    bool has_shot_display;      /* a screenshot named its display in a note */
    uint32_t shot_display;      /* ... this one */
    bool hosts_fresh;           /* cu_hosts was asked during this tool call */
    const char *const *hosts;   /* ... and answered these (the backend's) */
    size_t nhosts;
    const char *host_reason;    /* ... and, with none, this (or NULL) */
    bool notice_due;            /* a guard found no host during this call */
    bool notice_given;          /* a reply has said so */
    bool guarded;               /* a host guard ran during this call */
    bool off_notice_given;      /* a guarded call's reply has said approvals are off */
    char *client_name;          /* clientInfo.name at initialize, or "unknown client" (malloc'd) */
    bool client_elicits;        /* initialize announced capabilities.elicitation */
} core_session;

extern core_session g_session;

/* A tool's reply as it is built: content items in order, and whether the
   call failed. */
typedef struct {
    yyjson_mut_doc *doc;
    yyjson_mut_val *content;
    bool is_error;
} tool_out;

/* One text item, copied; the _n forms take text that may hold NULs. */
void out_text(tool_out *out, const char *text);
void out_text_n(tool_out *out, const char *text, size_t n);
/* A failure the tool reports itself, as one text item, never shortened. */
void out_error(tool_out *out, const char *fmt, ...) CU_PRINTF(2, 3);
void out_error_n(tool_out *out, const char *text, size_t n);

/* A tool reads its arguments (args may be NULL: none) and does its work.
   It returns false with err set when it cannot; the core then replies with
   a tool error naming the tool. */
typedef bool (*tool_fn)(yyjson_val *args, tool_out *out, cu_error *err);

typedef struct {
    const char *name;
    tool_fn run;
    const char *description;    /* UTF-8 */
    const char *schema;         /* the inputSchema, as JSON */
    bool desktop;               /* drives the desktop: needs the desktop lock */
} tool_def;

/* An image item: base64 JPEG data. */
void out_image(tool_out *out, const char *base64);

/* JSON inside a text result, as request_access and list_granted_applications
   lay it out: ", " and ": " between items, ASCII only. json_value is false
   when v is nested more than TEXT_MAX_DEPTH levels deep. */
void json_string(text *t, const char *s, size_t n);
bool json_value(text *t, yyjson_val *v, int depth);

/* ---- The guards (tools.c) -------------------------------------------------
   The apps hosting the client session (backend.h's cu_hosts) must never
   receive the model's input, and the rest only as their grants allow
   (grants.h): the frontmost app must be granted at a tier that allows the
   input, and for pointer input so must the app owning what is at the
   point. The host check comes first, keeping its wording, and with
   approvals off it is the only one. Each guard returns false with err set
   when the backend fails, and sets *blocked, with an isError item in out,
   when the input must not go ahead. The hosts are asked for once per tool
   call: core.c clears g_session.hosts_fresh before each. */

/* Asks the backend for the hosts into g_session, unless it was asked during
   this tool call. */
bool hosts_refresh(cu_error *err);
/* With no host, "No host app was found (REASON), so the app running this
   session is not hidden or guarded." (other apps still are), or with
   approvals off "..., so nothing is hidden or guarded."; malloc'd. NULL
   when there is a host, or nothing to say. */
char *host_notice(void);

/* What the input needs: the click tier for the pointer, full for keys. */
typedef enum { ACT_POINTER, ACT_KEYS } act_kind;

/* The frontmost app is a host, or not granted for this kind of input. */
bool app_focus_blocked(act_kind kind, tool_out *out, bool *blocked, cu_error *err);
/* What is at the point, in global points, is a host's window, or belongs
   to an app not granted for the pointer. action names the input for the
   message ("Click"). */
bool app_point_blocked(const char *action, double x, double y, tool_out *out, bool *blocked, cu_error *err);
/* Hides the hosts and, unless approvals are off, every app not granted
   (cu_hide_apps). *appeared, if wanted: a host was on screen and this
   call hid it. *others, if wanted: how many apps other than the hosts are
   hidden now. */
bool apps_hide(bool *appeared, size_t *others, cu_error *err);
/* The windows a capture covers (cu_mask): with approvals on, true, and
   keep is the granted apps less the hosts (free mask->keep, not its
   strings: they are the grants' and the hosts', valid until either
   changes); with them off, false, and nothing is covered. */
bool apps_mask(cu_mask *mask);
/* The hosts' names for people, or their bundle ids; malloc'd. */
bool host_name(char **name, cu_error *err);
/* The focus check, then the hide: what every input tool does first. */
bool app_guard_input(act_kind kind, tool_out *out, bool *blocked, cu_error *err);
/* left_mouse_down left the button held: release it before a click or drag. */
bool release_held_button(cu_error *err);

/* Before a backend call or after a sleep: false, with err set, once a stop
   signal has arrived (sys_stopping). The tool then fails at once, and the
   core writes no reply for it; core_shutdown unhides the host. */
bool still_going(cu_error *err);

/* ---- Coordinates (coords.c) ------------------------------------------------ */

/* A point in the last screenshot's pixels, as a point on screen: scaled to
   the display and rounded half away from zero, then moved by the display's
   origin. With no screenshot yet, the numbers are already screen points.
   False when the point is not finite or lies beyond 64-bit integers. */
bool to_screen(double x, double y, double *sx, double *sy);
/* Reads a coordinate argument, [x, y] in the last screenshot's pixels, and
   maps it to the screen. Two numbers may also come as a two-character
   string ("12" is [1, 2]) or a two-key object, read in order. */
arg_result arg_screen_point(yyjson_val *args, const char *name, double *sx, double *sy, cu_error *err);

/* ---- The tools that are not in tools.c ------------------------------------- */

bool t_left_click(yyjson_val *args, tool_out *out, cu_error *err);
bool t_right_click(yyjson_val *args, tool_out *out, cu_error *err);
bool t_middle_click(yyjson_val *args, tool_out *out, cu_error *err);
bool t_double_click(yyjson_val *args, tool_out *out, cu_error *err);
bool t_triple_click(yyjson_val *args, tool_out *out, cu_error *err);
bool t_scroll(yyjson_val *args, tool_out *out, cu_error *err);
bool t_left_click_drag(yyjson_val *args, tool_out *out, cu_error *err);
bool t_mouse_move(yyjson_val *args, tool_out *out, cu_error *err);
bool t_cursor_position(yyjson_val *args, tool_out *out, cu_error *err);
bool t_screenshot(yyjson_val *args, tool_out *out, cu_error *err);      /* capture.c */
bool t_zoom(yyjson_val *args, tool_out *out, cu_error *err);            /* capture.c */
bool t_computer_batch(yyjson_val *args, tool_out *out, cu_error *err);  /* batch.c */

/* Builds the tools/list reply's tools, with the installed apps. */
void tools_init(void);
const tool_def *tools_find(const char *name, size_t len);
/* Whether the tool's schema has any properties. */
bool tools_takes_args(const tool_def *tool);
/* The tools, copied into doc. */
yyjson_mut_val *tools_list(yyjson_mut_doc *doc);

/* apps.c: " Available applications on this machine: A, B." for the apps in
   /Applications, /Applications/Utilities and ~/Applications, or "" when
   there are none. malloc'd. */
char *apps_suffix(void);

#endif
