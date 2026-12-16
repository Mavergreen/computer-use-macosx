#ifndef CU_BACKEND_H
#define CU_BACKEND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core/error.h"

/* What the core asks of the desktop. Every call returns true on success, or
   false with err set to why. Text is UTF-8. Text from the client comes with
   its length, because it may hold NUL characters. A string or array a call
   hands back is the caller's, allocated with malloc: free each string field
   and then the array. tests/protocol/fake_backend.c answers from recordings; the
   Mac backend talks to Quartz and AppKit. */

typedef struct {
    uint32_t id;
    bool is_main;
    int64_t origin_x, origin_y;     /* points, in global display space */
    int64_t width, height;          /* points */
    int64_t pixels_wide, pixels_high;
} cu_display;

/* Optional hints, never authority to act. Coordinates are image pixels. */
#define CU_BUTTON_LIMIT 8
typedef struct {
    int64_t x, y;
    char title[128];
} cu_shot_button;

/* A capture of a whole display, already scaled to fit max_dim. */
typedef struct {
    char *base64;                   /* JPEG */
    int64_t width, height;          /* of the image */
    uint32_t display_id;
    int64_t origin_x, origin_y;     /* of the display, in points */
    int64_t display_width, display_height;  /* of the display, in pixels */
    size_t masked;                  /* windows covered in gray (cu_mask) */
    size_t nbuttons;
    cu_shot_button buttons[CU_BUTTON_LIMIT];
} cu_shot;

/* Which windows a capture may show, with approvals on: a window still on
   screen after the hide is covered in flat gray when it is one
   cu_hide_apps would take off (cu_window's hideable rule) but its app is
   not in keep, or when no app owns it (no bundle id), unless the window
   server does. keep holds the granted apps less the hosts. */
typedef struct {
    const char *const *keep;
    size_t nkeep;
    bool buttons;                   /* collect button hints for full screenshots */
} cu_mask;

/* A capture of part of a display. */
typedef struct {
    char *base64;                   /* JPEG */
    int64_t width, height;
} cu_image;

typedef struct { double x, y; } cu_point;

typedef struct {
    char *bundle_id;                /* never NULL: apps without one are left out */
    char *localized_name;
    int64_t pid;
    bool is_active;
} cu_app;

typedef struct {
    char *bundle_id;
    char *owner_name;
    char *title;
    bool has_display;               /* false when no display is active */
    uint32_t display_id;            /* the display holding its center (or the first); 0 without one */
    int64_t x, y, width, height;    /* bounds, in points */
    int64_t number;
    int64_t layer;                  /* 0 is the normal application layer */
    /* One cu_hide_apps takes off the screen when its app is neither kept
       nor already hidden: visible, below the menu bar's level (normal,
       floating, modal and utility windows, layers 0 to 23), and owned by
       an app with a bundle id that is not this process or the system's
       furniture (the Dock, SystemUIServer, Spotlight, Notification
       Center). The same rule picks the apps cu_hide_apps hides. */
    bool hideable;
} cu_window;

/* What open_application found: whether it launched, and whether the app
   came to the front within the wait. note says why not, or is NULL. */
typedef struct {
    bool launched;
    bool activated;
    char *note;
} cu_launch;

typedef enum { CU_BUTTON_LEFT, CU_BUTTON_RIGHT, CU_BUTTON_MIDDLE } cu_button;
typedef enum { CU_SCROLL_UP, CU_SCROLL_DOWN, CU_SCROLL_LEFT, CU_SCROLL_RIGHT } cu_scroll_dir;

/* Run once, before anything else. */
void cu_backend_init(void);
/* Runs the main thread's event loop for good: the main queue's work, and
   the approval panel's events. Never returns. */
void cu_run_main_loop(void);
/* Refreshes and returns the hosts (sticky; see the spec). *reason is set,
   and owned by the backend, when *n == 0.

   The hosts are the GUI apps this session runs in: found by walking the
   process tree (src/host_walk.h), through tmux to its attached clients, or
   named by CU_MAVERICKS_HOST. The set is sticky: a detection in which every
   query succeeded replaces it, and one in which any failed only adds to it.
   *bundles and *reason stay valid until the next call. A NULL *reason with
   no hosts means there is nothing to tell the client: only the protocol
   tests' fake backend answers so, for recordings made before the notice. */
bool cu_hosts(const char *const **bundles, size_t *n, const char **reason, cu_error *err);

bool cu_list_displays(cu_display **out, size_t *count, cu_error *err);
/* display_id NULL: the main display. mask NULL: every window shows. */
bool cu_screenshot(const uint32_t *display_id, double jpeg_quality, int max_dim, const cu_mask *mask,
                   cu_shot *out, cu_error *err);
/* The region is in global points. mask as for cu_screenshot. */
bool cu_zoom_region(uint32_t display_id, double x, double y, double width, double height, const cu_mask *mask,
                    cu_image *out, cu_error *err);
bool cu_write_jpeg_to_disk(const char *base64, char **path, cu_error *err);

bool cu_cursor_position(cu_point *out, cu_error *err);
bool cu_mouse_move(double x, double y, cu_error *err);
/* clicks: 1, 2 or 3; mods: a cu_parse_modifiers mask. */
bool cu_click(cu_button button, int clicks, double x, double y, uint64_t mods, cu_error *err);
bool cu_left_mouse_down(cu_error *err);
bool cu_left_mouse_up(cu_error *err);
/* start NULL: from where the cursor is. */
bool cu_left_click_drag(double end_x, double end_y, const cu_point *start, cu_error *err);
bool cu_scroll(double x, double y, cu_scroll_dir dir, int64_t amount, cu_error *err);

/* A combo is keys joined by "+", the last one pressed and the rest held
   ("cmd+shift+a"). repeat below 1 presses once. */
bool cu_key(const char *combo, size_t len, int repeat, cu_error *err);
bool cu_hold_key(const char *combo, size_t len, double seconds, cu_error *err);
bool cu_type_text(const char *text, size_t len, cu_error *err);
/* Modifier names joined by "+" ("ctrl+shift"); "" is no modifiers. The
   mask holds these bits, Quartz's event flags. */
enum {
    CU_MOD_SHIFT = 0x20000,
    CU_MOD_CONTROL = 0x40000,
    CU_MOD_ALT = 0x80000,
    CU_MOD_COMMAND = 0x100000,
    CU_MOD_FN = 0x800000
};
bool cu_parse_modifiers(const char *text, size_t len, uint64_t *mods, cu_error *err);

/* app: a display name or a bundle id. */
bool cu_open_application(const char *app, size_t len, cu_launch *out, cu_error *err);
/* Hides the hosts (every host cu_hosts last returned, even one in keep),
   and when others is true every app with a hideable on-screen window
   (cu_window's rule; regular or LSUIElement) that is not in keep: every
   running instance of each. Never hides, or later unhides, an instance
   the user had hidden; one the engine hid and the user showed again is
   hidden again. shown, when not NULL, is the nshown windows
   cu_list_window_locations(NULL, 0) gave the caller just now: the backend
   takes the apps to hide from it instead of asking the window server
   again; NULL makes it ask. *count: how many apps are hidden now, the
   hosts each counted (hidden by either, or not running) and then every
   other app the engine has hidden that still runs and is still hidden
   (or was hidden by this call), each once, so that *count less the number
   of hosts is the other apps hidden. */
bool cu_hide_apps(const char *const *keep, size_t nkeep, bool others, const cu_window *shown, size_t nshown,
                  size_t *count, cu_error *err);
/* Unhides every app instance the engine hid, whether or not it is still a
   host or still ungranted. */
bool cu_unhide_apps(cu_error *err);
/* The hosts' names for people, joined ("Terminal", "Terminal and iTerm2",
   "A, B and C"), or "" when none has one. */
bool cu_host_display_name(char **name, cu_error *err);
/* The bundle id of the app with keyboard focus, or "" when unknown. */
bool cu_frontmost_bundle(char **bundle_id, cu_error *err);
/* The bundle id of the app owning what is at the point, in global points:
   the topmost window there, except that the menu bar and open menus count
   as the frontmost app's, and the desktop, the Dock, menu-bar status
   items, Spotlight and Notification Center count as com.apple.finder's.
   "" when unknown. malloc'd. */
bool cu_owner_at_point(double x, double y, char **bundle_id, cu_error *err);
/* The on-screen windows of those apps, front to back. */
bool cu_list_window_locations(const char *const *bundle_ids, size_t n,
                              cu_window **out, size_t *count, cu_error *err);
bool cu_list_running_applications(cu_app **out, size_t *count, cu_error *err);

/* What a granted app may be sent: view, no input; click, the pointer;
   full, the keyboard too. */
typedef enum { CU_TIER_VIEW, CU_TIER_CLICK, CU_TIER_FULL } cu_tier;
/* Why a person should think twice about granting an app: it can run
   commands, touch any file, or change system settings. */
enum { CU_WARN_COMMANDS = 1, CU_WARN_FILES = 2, CU_WARN_SETTINGS = 4 };
typedef struct { char *bundle_id; char *display_name; } cu_app_match;
/* Every app the name could mean: an exact bundle id match alone if there is
   one, else case-insensitive display-name matches among running and
   installed apps. *count 0: no such app. */
bool cu_resolve_app(const char *name, size_t len, cu_app_match **out, size_t *count, cu_error *err);
/* The app's category: its tier (the most it may ever be granted) and its
   warnings, a mask of CU_WARN_*. */
bool cu_app_tier(const char *bundle_id, cu_tier *tier, unsigned *warnings, cu_error *err);

/* Asking the person on the desktop. The panel lists the apps, each with its
   tier and warnings, the flags, the client and its reason, and how many
   other apps will be hidden, with "Allow for this session" and "Deny". It
   belongs to this process and never activates another app. */
typedef struct { const char *bundle_id, *name; cu_tier tier; unsigned warnings; } cu_ask_app;
typedef struct {
    const char *client;                 /* g_session.client_name */
    const char *reason;                 /* request_access's reason, or "" */
    const cu_ask_app *apps; size_t napps;
    const char *const *flags; size_t nflags;   /* "clipboardRead", "clipboardWrite", "systemKeyCombos" */
    const char *const *flag_titles;     /* each flag's title for people ("Read the clipboard") */
    size_t hide_count;                  /* apps that will be hidden */
} cu_ask;
/* allow: napps then nflags answers, true for each one allowed; NULL when
   the person chose "Deny". Called once, on the main queue and never from
   inside cu_panel_open, unless cu_panel_close came first. */
typedef void (*cu_panel_done)(const bool *allow, void *ctx);
/* Shows the panel; ask need not outlive the call. False, with err set, when
   it cannot be shown (no window server session). One panel at a time:
   while one is open, another cu_panel_open is refused (false, err set) and
   the open one is left as it is, its done still to come. The apps are in
   a scrolling list when there are too many to fit the screen, so the
   buttons always show. */
bool cu_panel_open(const cu_ask *ask, cu_panel_done done, void *ctx, cu_error *err);
/* Withdraws the panel, if one is open, without calling its done. */
void cu_panel_close(void);

bool cu_read_clipboard(char **text, size_t *len, cu_error *err);
bool cu_write_clipboard(const char *text, size_t len, cu_error *err);
bool cu_wait(int64_t ms, cu_error *err);

#endif
