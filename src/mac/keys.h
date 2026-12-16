#ifndef CU_MAC_KEYS_H
#define CU_MAC_KEYS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../backend.h"

/* The keyboard and scroll rules of src/mac/backend.m that post no events,
   exposed so that tests/backend-logic-test.sh can check them against the
   tables in tests/backend/logic-expected.json. cu_parse_modifiers, the
   other one, is in backend.h. Text is UTF-8 with a length. */

/* The most times key presses one combo. */
#define KEYS_MAX_REPEAT 1000

/* A combo is keys joined by "+". Each part is stripped of white space and
   lowercased, and empty parts are left out. All but the last part must be
   modifiers, whose mask goes in *mods. The last is a key: *code gets its
   Mac virtual keycode, or -1 when it is a single character of the Basic
   Multilingual Plane that no key is named for, which *fallback then gets
   (malloc'd, *fallback_len bytes) for typing. */
bool keys_parse_combo(const char *combo, size_t len, uint64_t *mods, int *code,
                      char **fallback, size_t *fallback_len, cu_error *err);

/* The key, and the modifiers (shift or none), that type the character ch
   on a US layout. False when no key does. */
bool keys_char_to_key(uint32_t ch, int *code, uint64_t *mods);

/* How many times key presses a combo: once for a repeat below 1, and an
   error past KEYS_MAX_REPEAT. */
bool keys_repeat_count(int repeat, int *count, cu_error *err);

/* A scroll wheel event's vertical and horizontal line deltas: up and left
   are positive. The event holds 32-bit deltas, so a larger amount is an
   error. */
bool keys_scroll_deltas(cu_scroll_dir dir, int64_t amount, int32_t *dy, int32_t *dx, cu_error *err);

/* What cu_owner_at_point counts the topmost window at the point as. */
typedef enum { OWNER_APP, OWNER_FRONTMOST, OWNER_FINDER, OWNER_UNKNOWN } keys_owner;

typedef struct { double x, y, width, height; } keys_rect;

/* Compute a button center in image pixels and its corresponding global hit point. */
bool keys_button_center(const cu_shot *shot, keys_rect frame, cu_shot_button *b, cu_point *hit);

/* The rule, for a window at layer:
   - the window server's own (window_server: owned by the WindowServer
     process itself): at the menu bar's level and above (the menu bar, open
     menus) the frontmost app, below the normal level (the desktop) the
     Finder, and otherwise unknown;
   - another process that is not an app (owner_bundle NULL): unknown;
   - the Dock, SystemUIServer, Spotlight and Notification Center: the
     Finder;
   - a window at the status-item level that lies within a menu bar
     (in_menu_bar; a menu extra): the Finder;
   - otherwise its owner app (OWNER_APP), whose bundle id may be "". */
keys_owner keys_window_owner(int64_t layer, bool window_server, const char *owner_bundle, bool in_menu_bar);

/* Whether a window is one cu_hide_apps takes off the screen (cu_window's
   hideable): at a layer from the normal level up to below the menu bar's,
   visible (alpha above 0.01), and owned by an app with a bundle id
   (owner_bundle NULL or "": none) that is not this process (own) and not
   the system's furniture. */
bool keys_window_hideable(int64_t layer, double alpha, bool own, const char *owner_bundle);

/* Whether a capture covers the window in gray (cu_mask): visible, at a
   layer from the normal level up to below the menu bar's, not this
   process's (own), not the window server's own (window_server), not the
   system's furniture, and owned by no app (owner_bundle NULL or "") or by
   one that is not among the nkeep in keep. */
bool keys_window_masked(int64_t layer, double alpha, bool own, bool window_server, const char *owner_bundle,
                        const char *const *keep, size_t nkeep);

/* Whether the window lies within the menu bar of one of the displays: the
   top thickness points of its bounds, in global points. */
bool keys_in_menu_bar(const keys_rect *window, const keys_rect *displays, size_t n, double thickness);

#endif
