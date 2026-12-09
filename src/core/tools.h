#ifndef CU_CORE_TOOLS_H
#define CU_CORE_TOOLS_H

/* Inside the core: the tool table (tools.c), the installed-app list
   (apps.c) and the session state they share with core.c. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "yyjson.h"

#include "error.h"

/* What the session remembers between requests. */
typedef struct {
    double idle_unhide;         /* seconds without a request before the host reappears */
    double last_activity;       /* sys_now() at the last tools/call */
    bool we_hid;                /* the core hid the host and has not unhidden it */
    bool mouse_held;            /* left_mouse_down left the button down */
    bool has_display;           /* switch_display chose a display */
    uint32_t display;           /* ... this one */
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
} tool_def;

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
