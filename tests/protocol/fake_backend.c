/* backend.h over canned results, and the files half of sys.h. Every call
   appends [name, {param: value}] to the call log, with fake_cu.py's names
   and parameters, then takes the next canned result for that call, or the
   default from defaults.json when there are none left. A scenario's
   engine_canned queue for a call takes the place of its canned one: it
   scripts calls the engines make a different number of times, and
   record.py leaves it out. A canned
   {"raise": [Type, message]} makes the call fail with the message. Canned
   results are JSON; each converts to the call's typed result, and one that
   cannot is a load error. read_clipboard with nothing canned returns the
   last text written, and wait and hold_key advance the virtual clock.
   resolve_app's default, null, is a rule rather than a result: see
   conv_matches. panel_open keeps its done for fake_panel_answer, and
   the last closed panel's for fake_panel_late; it refuses while a panel
   is open, as backend.h says, and panel_close is logged only while a
   panel is open. hide_apps's count,
   when its result leaves it out, is the number of hosts, as when only
   they are hidden. hide_host and unhide_host are Python's calls, which
   hide_apps and unhide_apps replaced: still canned for its recordings.

   The clock half of sys.h is fake_clock.c. */

#include <stdlib.h>
#include <string.h>

#include "../../src/backend.h"
#include "../../src/sys.h"
#include "fake_backend.h"

/* ---- Text ----------------------------------------------------------------- */

static char *dup_n(const char *s, size_t n)
{
    char *d = malloc(n + 1);
    if (!d) abort();
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

static char *dup(const char *s) { return dup_n(s, strlen(s)); }

char *fake_raw_bytes(const char *s, size_t len, size_t *out_len)
{
    const unsigned char *u = (const unsigned char *)s;
    char *out = malloc(len + 1);
    size_t i = 0, k = 0;
    if (!out) abort();
    while (i < len) {
        if (i + 2 < len && u[i] == 0xED && (u[i + 1] == 0xB2 || u[i + 1] == 0xB3) && (u[i + 2] & 0xC0) == 0x80) {
            unsigned cp = 0xD000u | ((unsigned)(u[i + 1] & 0x3F) << 6) | (u[i + 2] & 0x3F);
            out[k++] = (char)(cp - 0xDC00);
            i += 3;
        } else {
            out[k++] = s[i++];
        }
    }
    out[k] = 0;
    if (out_len) *out_len = k;
    return out;
}

/* ---- Converting canned JSON ----------------------------------------------- */

/* Every key of o is one of the names, NULL-terminated. */
static bool only_keys(yyjson_val *o, const char *const *names, const char *what, cu_error *err)
{
    yyjson_obj_iter it;
    yyjson_val *key;
    size_t i;
    if (!yyjson_is_obj(o)) {
        cu_error_set(err, "%s must be an object", what);
        return false;
    }
    yyjson_obj_iter_init(o, &it);
    while ((key = yyjson_obj_iter_next(&it)) != NULL) {
        for (i = 0; names[i] && strcmp(names[i], yyjson_get_str(key)) != 0; i++)
            ;
        if (!names[i]) {
            cu_error_set(err, "%s has a key the backend does not return: %s", what, yyjson_get_str(key));
            return false;
        }
    }
    return true;
}

static yyjson_val *field(yyjson_val *o, const char *key, const char *what, cu_error *err)
{
    yyjson_val *v = yyjson_obj_get(o, key);
    if (!v) cu_error_set(err, "%s lacks %s", what, key);
    return v;
}

static bool get_int(yyjson_val *o, const char *key, int64_t *out, const char *what, cu_error *err)
{
    yyjson_val *v = field(o, key, what, err);
    if (!v) return false;
    if (yyjson_is_sint(v)) *out = yyjson_get_sint(v);
    else if (yyjson_is_uint(v) && yyjson_get_uint(v) <= (uint64_t)INT64_MAX) *out = (int64_t)yyjson_get_uint(v);
    else {
        cu_error_set(err, "%s's %s must be a 64-bit integer", what, key);
        return false;
    }
    return true;
}

static bool get_u32(yyjson_val *o, const char *key, uint32_t *out, const char *what, cu_error *err)
{
    yyjson_val *v = field(o, key, what, err);
    if (!v) return false;
    if (!yyjson_is_uint(v) || yyjson_get_uint(v) > 0xFFFFFFFFu) {
        cu_error_set(err, "%s's %s must be a display id (an unsigned 32-bit integer)", what, key);
        return false;
    }
    *out = (uint32_t)yyjson_get_uint(v);
    return true;
}

static bool get_num(yyjson_val *o, const char *key, double *out, const char *what, cu_error *err)
{
    yyjson_val *v = field(o, key, what, err);
    if (!v) return false;
    if (!yyjson_is_num(v)) {
        cu_error_set(err, "%s's %s must be a number", what, key);
        return false;
    }
    *out = yyjson_get_num(v);
    return true;
}

static bool get_bool(yyjson_val *o, const char *key, bool *out, const char *what, cu_error *err)
{
    yyjson_val *v = field(o, key, what, err);
    if (!v) return false;
    if (!yyjson_is_bool(v)) {
        cu_error_set(err, "%s's %s must be true or false", what, key);
        return false;
    }
    *out = yyjson_get_bool(v);
    return true;
}

static bool is_string(yyjson_val *v, const char *what, cu_error *err)
{
    if (yyjson_is_str(v)) return true;
    cu_error_set(err, "%s must be a string", what);
    return false;
}

static bool get_str(yyjson_val *o, const char *key, char **out, const char *what, cu_error *err)
{
    yyjson_val *v = field(o, key, what, err);
    char name[160];
    if (!v) return false;
    snprintf(name, sizeof name, "%s's %s", what, key);
    if (!is_string(v, name, err)) return false;
    *out = dup_n(yyjson_get_str(v), yyjson_get_len(v));
    return true;
}

/* An informational string the core does not read, when present. */
static bool opt_str(yyjson_val *o, const char *key, const char *what, cu_error *err)
{
    yyjson_val *v = yyjson_obj_get(o, key);
    char name[160];
    snprintf(name, sizeof name, "%s's %s", what, key);
    return !v || is_string(v, name, err);
}

static bool conv_void(yyjson_val *v, cu_error *err)
{
    if (yyjson_is_null(v) || yyjson_is_true(v)) return true;
    cu_error_set(err, "the result must be null or true");
    return false;
}

static bool conv_unhide(yyjson_val *v, cu_error *err)
{
    static const char *const keys[] = { "unhidden", "bundleId", "reason", NULL };
    bool unhidden;
    if (!yyjson_is_obj(v)) return conv_void(v, err);
    return only_keys(v, keys, "the result", err) && get_bool(v, "unhidden", &unhidden, "the result", err) &&
           opt_str(v, "bundleId", "the result", err) && opt_str(v, "reason", "the result", err);
}

static bool conv_hide(yyjson_val *v, bool *hidden, cu_error *err)
{
    static const char *const keys[] = { "hidden", "bundleId", "reason", NULL };
    return only_keys(v, keys, "the result", err) && get_bool(v, "hidden", hidden, "the result", err) &&
           opt_str(v, "bundleId", "the result", err) && opt_str(v, "reason", "the result", err);
}

/* {"count": N}, or {} for the number of hosts. */
static bool conv_hide_apps(yyjson_val *v, size_t nhosts, size_t *count, cu_error *err)
{
    static const char *const keys[] = { "count", NULL };
    yyjson_val *c = yyjson_obj_get(v, "count");
    if (!yyjson_is_obj(v)) {
        cu_error_set(err, "the result must be an object");
        return false;
    }
    if (!only_keys(v, keys, "the result", err)) return false;
    if (c && !yyjson_is_uint(c)) {
        cu_error_set(err, "the result's count must be a whole number, at least 0");
        return false;
    }
    *count = c ? (size_t)yyjson_get_uint(c) : nhosts;
    return true;
}

static bool conv_string(yyjson_val *v, char **out, cu_error *err)
{
    if (!is_string(v, "the result", err)) return false;
    *out = dup_n(yyjson_get_str(v), yyjson_get_len(v));
    return true;
}

static bool conv_bool(yyjson_val *v, bool *out, cu_error *err)
{
    if (!yyjson_is_bool(v)) {
        cu_error_set(err, "the result must be true or false");
        return false;
    }
    *out = yyjson_get_bool(v);
    return true;
}

static bool conv_point(yyjson_val *v, cu_point *out, cu_error *err)
{
    static const char *const keys[] = { "x", "y", NULL };
    return only_keys(v, keys, "the result", err) && get_num(v, "x", &out->x, "the result", err) &&
           get_num(v, "y", &out->y, "the result", err);
}

static bool conv_mods(yyjson_val *v, uint64_t *out, cu_error *err)
{
    if (!yyjson_is_uint(v)) {
        cu_error_set(err, "the result must be a modifier mask (an unsigned integer)");
        return false;
    }
    *out = yyjson_get_uint(v);
    return true;
}

static bool conv_launch(yyjson_val *v, cu_launch *out, cu_error *err)
{
    static const char *const keys[] = { "launched", "activated", "note", "app", NULL };
    out->note = NULL;
    out->activated = false;
    if (!only_keys(v, keys, "the result", err) || !get_bool(v, "launched", &out->launched, "the result", err) ||
        !opt_str(v, "app", "the result", err))
        return false;
    if (out->launched && !get_bool(v, "activated", &out->activated, "the result", err)) return false;
    if (yyjson_obj_get(v, "note") && !get_str(v, "note", &out->note, "the result", err)) return false;
    return true;
}

static bool conv_display(yyjson_val *v, cu_display *d, const char *what, cu_error *err)
{
    static const char *const keys[] = { "displayId", "isMain", "originX", "originY", "width",
                                        "height", "pixelsWide", "pixelsHigh", NULL };
    return only_keys(v, keys, what, err) && get_u32(v, "displayId", &d->id, what, err) &&
           get_bool(v, "isMain", &d->is_main, what, err) &&
           get_int(v, "originX", &d->origin_x, what, err) && get_int(v, "originY", &d->origin_y, what, err) &&
           get_int(v, "width", &d->width, what, err) && get_int(v, "height", &d->height, what, err) &&
           get_int(v, "pixelsWide", &d->pixels_wide, what, err) &&
           get_int(v, "pixelsHigh", &d->pixels_high, what, err);
}

static bool conv_app(yyjson_val *v, cu_app *a, const char *what, cu_error *err)
{
    static const char *const keys[] = { "bundleId", "localizedName", "pid", "isActive", NULL };
    a->bundle_id = a->localized_name = NULL;
    if (only_keys(v, keys, what, err) && get_str(v, "bundleId", &a->bundle_id, what, err) &&
        get_str(v, "localizedName", &a->localized_name, what, err) && get_int(v, "pid", &a->pid, what, err) &&
        get_bool(v, "isActive", &a->is_active, what, err))
        return true;
    free(a->bundle_id);
    free(a->localized_name);
    return false;
}

/* A window's displayId: null when no display is active. */
static bool get_display(yyjson_val *v, bool *has, uint32_t *id, const char *what, cu_error *err)
{
    *has = !yyjson_is_null(yyjson_obj_get(v, "displayId"));
    *id = 0;
    return !*has || get_u32(v, "displayId", id, what, err);
}

static bool conv_window(yyjson_val *v, cu_window *w, const char *what, cu_error *err)
{
    static const char *const keys[] = { "bundleId", "ownerName", "windowTitle", "displayId",
                                        "bounds", "windowNumber", "layer", "hideable", NULL };
    static const char *const bounds_keys[] = { "x", "y", "width", "height", NULL };
    yyjson_val *b, *h;
    char bw[96];
    w->bundle_id = w->owner_name = w->title = NULL;
    snprintf(bw, sizeof bw, "%s's bounds", what);
    if (only_keys(v, keys, what, err) && get_str(v, "bundleId", &w->bundle_id, what, err) &&
        get_str(v, "ownerName", &w->owner_name, what, err) &&
        get_str(v, "windowTitle", &w->title, what, err) && get_display(v, &w->has_display, &w->display_id, what, err) &&
        (b = field(v, "bounds", what, err)) != NULL && only_keys(b, bounds_keys, bw, err) &&
        get_int(b, "x", &w->x, bw, err) && get_int(b, "y", &w->y, bw, err) &&
        get_int(b, "width", &w->width, bw, err) && get_int(b, "height", &w->height, bw, err) &&
        get_int(v, "windowNumber", &w->number, what, err) && get_int(v, "layer", &w->layer, what, err)) {
        /* "hideable" (engine-only scenarios) overrides the rule's default:
           a layer below the menu bar's and a bundle id. The fake has no
           furniture and no window of its own. */
        h = yyjson_obj_get(v, "hideable");
        if (h && !yyjson_is_bool(h)) {
            cu_error_set(err, "%s's hideable must be true or false", what);
        } else {
            w->hideable = h ? yyjson_get_bool(h) : w->layer >= 0 && w->layer < 24 && w->bundle_id && *w->bundle_id;
            return true;
        }
    }
    free(w->bundle_id);
    free(w->owner_name);
    free(w->title);
    return false;
}

/* An array of records, each converted by conv into a malloc'd array. */
#define CONV_LIST(fn, type, conv, item_free)                                    \
    static bool fn(yyjson_val *v, type **out, size_t *count, cu_error *err)    \
    {                                                                          \
        size_t i, n;                                                           \
        char what[32];                                                         \
        if (!yyjson_is_arr(v)) {                                               \
            cu_error_set(err, "the result must be a list");                    \
            return false;                                                      \
        }                                                                      \
        n = yyjson_arr_size(v);                                                \
        *out = malloc((n ? n : 1) * sizeof **out);                             \
        if (!*out) abort();                                                    \
        for (i = 0; i < n; i++) {                                              \
            snprintf(what, sizeof what, "item %lu", (unsigned long)i);         \
            if (!conv(yyjson_arr_get(v, i), &(*out)[i], what, err)) {          \
                while (i--) item_free(&(*out)[i]);                             \
                free(*out);                                                    \
                return false;                                                  \
            }                                                                  \
        }                                                                      \
        *count = n;                                                            \
        return true;                                                           \
    }

static void display_free(cu_display *d) { (void)d; }
static void app_free(cu_app *a)
{
    free(a->bundle_id);
    free(a->localized_name);
}
static void window_free(cu_window *w)
{
    free(w->bundle_id);
    free(w->owner_name);
    free(w->title);
}

CONV_LIST(conv_displays, cu_display, conv_display, display_free)
CONV_LIST(conv_apps, cu_app, conv_app, app_free)
CONV_LIST(conv_windows, cu_window, conv_window, window_free)

static bool conv_shot(yyjson_val *v, cu_shot *s, cu_error *err)
{
    static const char *const keys[] = { "base64", "width", "height", "displayId", "originX",
                                        "originY", "displayWidth", "displayHeight", "masked", "buttons", NULL };
    const char *w = "the result";
    int64_t masked = 0;
    yyjson_val *buttons = yyjson_obj_get(v, "buttons");
    size_t i;
    s->nbuttons = yyjson_arr_size(buttons);
    if ((buttons && !yyjson_is_arr(buttons)) || s->nbuttons > CU_BUTTON_LIMIT) {
        cu_error_set(err, "invalid screenshot buttons");
        return false;
    }
    for (i = 0; i < s->nbuttons; i++) {
        yyjson_val *button = yyjson_arr_get(buttons, i), *title = yyjson_obj_get(button, "title");
        cu_shot_button *b = &s->buttons[i];
        if (!yyjson_is_str(title) || yyjson_get_len(title) >= sizeof b->title) {
            cu_error_set(err, "invalid button title");
            return false;
        }
        if (!get_int(button, "x", &b->x, "button", err) || !get_int(button, "y", &b->y, "button", err))
            return false;
        memcpy(b->title, yyjson_get_str(title), yyjson_get_len(title) + 1);
    }
    s->base64 = NULL;
    /* "masked", the engine's alone, is optional: Python's recordings lack it */
    if (yyjson_obj_get(v, "masked") && (!get_int(v, "masked", &masked, w, err) || masked < 0)) {
        if (masked < 0) cu_error_set(err, "the result's masked must be at least 0");
        return false;
    }
    s->masked = (size_t)masked;
    if (only_keys(v, keys, w, err) && get_int(v, "width", &s->width, w, err) &&
        get_int(v, "height", &s->height, w, err) && get_u32(v, "displayId", &s->display_id, w, err) &&
        get_int(v, "originX", &s->origin_x, w, err) && get_int(v, "originY", &s->origin_y, w, err) &&
        get_int(v, "displayWidth", &s->display_width, w, err) &&
        get_int(v, "displayHeight", &s->display_height, w, err) && get_str(v, "base64", &s->base64, w, err))
        return true;
    return false;
}

static bool conv_image(yyjson_val *v, cu_image *im, cu_error *err)
{
    static const char *const keys[] = { "base64", "width", "height", "displayId", "regionScreen", NULL };
    const char *w = "the result";
    im->base64 = NULL;
    return only_keys(v, keys, w, err) && get_int(v, "width", &im->width, w, err) &&
           get_int(v, "height", &im->height, w, err) && get_str(v, "base64", &im->base64, w, err);
}

/* resolve_app's result: a list of {"bundleId", "displayName"}, or null for
   the rule of a scenario that scripts nothing (ruling R1): a name with a
   dot is its own bundle id, and any other name is com.apple.NAME. */
static bool conv_match(yyjson_val *v, cu_app_match *m, const char *what, cu_error *err)
{
    static const char *const keys[] = { "bundleId", "displayName", NULL };
    m->bundle_id = m->display_name = NULL;
    if (only_keys(v, keys, what, err) && get_str(v, "bundleId", &m->bundle_id, what, err) &&
        get_str(v, "displayName", &m->display_name, what, err))
        return true;
    free(m->bundle_id);
    free(m->display_name);
    return false;
}

static void match_free(cu_app_match *m)
{
    free(m->bundle_id);
    free(m->display_name);
}

CONV_LIST(conv_match_list, cu_app_match, conv_match, match_free)

static bool conv_matches(yyjson_val *v, const char *name, size_t len, cu_app_match **out, size_t *count,
                         cu_error *err)
{
    static const char prefix[] = "com.apple.";
    if (!yyjson_is_null(v)) return conv_match_list(v, out, count, err);
    if (!name) return true;    /* checking a result: null is the rule */
    *out = malloc(sizeof **out);
    if (!*out) abort();
    if (memchr(name, '.', len)) {
        (*out)->bundle_id = dup_n(name, len);
    } else {
        (*out)->bundle_id = malloc(sizeof prefix + len);
        if (!(*out)->bundle_id) abort();
        memcpy((*out)->bundle_id, prefix, sizeof prefix - 1);
        memcpy((*out)->bundle_id + sizeof prefix - 1, name, len);
        (*out)->bundle_id[sizeof prefix - 1 + len] = 0;
    }
    (*out)->display_name = dup_n(name, len);
    *count = 1;
    return true;
}

/* app_tier's result: {"tier": "view" | "click" | "full", "warnings":
   ["commands" | "files" | "settings", ...]}; warnings may be left out. */
static bool conv_tier(yyjson_val *v, cu_tier *tier, unsigned *warnings, cu_error *err)
{
    static const char *const keys[] = { "tier", "warnings", NULL };
    static const char *const tiers[] = { "view", "click", "full" };
    static const struct { const char *name; unsigned bit; } warns[] = {
        { "commands", CU_WARN_COMMANDS }, { "files", CU_WARN_FILES }, { "settings", CU_WARN_SETTINGS }
    };
    yyjson_val *t, *w, *item;
    yyjson_arr_iter it;
    size_t i;
    if (!only_keys(v, keys, "the result", err) || (t = field(v, "tier", "the result", err)) == NULL) return false;
    for (i = 0; i < 3 && !(yyjson_is_str(t) && strcmp(yyjson_get_str(t), tiers[i]) == 0); i++)
        ;
    if (i == 3) {
        cu_error_set(err, "the result's tier must be \"view\", \"click\" or \"full\"");
        return false;
    }
    *tier = (cu_tier)i;
    *warnings = 0;
    w = yyjson_obj_get(v, "warnings");
    if (w && !yyjson_is_arr(w)) {
        cu_error_set(err, "the result's warnings must be a list");
        return false;
    }
    yyjson_arr_iter_init(w, &it);
    while ((item = yyjson_arr_iter_next(&it)) != NULL) {
        for (i = 0; i < 3 && !(yyjson_is_str(item) && strcmp(yyjson_get_str(item), warns[i].name) == 0); i++)
            ;
        if (i == 3) {
            cu_error_set(err, "the result's warnings must each be \"commands\", \"files\" or \"settings\"");
            return false;
        }
        *warnings |= warns[i].bit;
    }
    return true;
}

/* ---- Checking a whole scenario at load ------------------------------------ */

static bool check(const char *name, yyjson_val *v, cu_error *err)
{
    bool b;
    char *s;
    cu_point p;
    uint64_t m;
    cu_launch l;
    cu_shot shot;
    cu_image im;
    size_t n, i;
    cu_display *d;
    cu_app *a;
    cu_window *w;
    static const char *const voids[] = { "double_click", "left_click", "middle_click", "right_click",
                                         "triple_click", "hold_key", "key", "left_click_drag",
                                         "left_mouse_down", "left_mouse_up", "mouse_move",
                                         "scroll_directional", "type_text", "wait", "write_clipboard",
                                         "panel_open", "panel_close", NULL };
    static const char *const strings[] = { "frontmost_bundle", "host_display_name", "read_clipboard",
                                           "write_jpeg_to_disk", "owner_at_point", NULL };
    for (i = 0; voids[i]; i++)
        if (strcmp(name, voids[i]) == 0) return conv_void(v, err);
    for (i = 0; strings[i]; i++)
        if (strcmp(name, strings[i]) == 0) {
            if (!conv_string(v, &s, err)) return false;
            free(s);
            return true;
        }
    if (strcmp(name, "unhide_host") == 0) return conv_unhide(v, err);
    if (strcmp(name, "hide_host") == 0) return conv_hide(v, &b, err);
    if (strcmp(name, "unhide_apps") == 0) return conv_void(v, err);
    if (strcmp(name, "hide_apps") == 0) return conv_hide_apps(v, 0, &n, err);
    /* Python's call, which cu_owner_at_point replaced: still canned for its
       recordings. */
    if (strcmp(name, "host_window_at_point") == 0) return conv_bool(v, &b, err);
    if (strcmp(name, "cursor_position") == 0) return conv_point(v, &p, err);
    if (strcmp(name, "parse_modifiers") == 0) return conv_mods(v, &m, err);
    if (strcmp(name, "open_application") == 0) {
        if (!conv_launch(v, &l, err)) return false;
        free(l.note);
        return true;
    }
    if (strcmp(name, "screenshot") == 0) {
        if (!conv_shot(v, &shot, err)) return false;
        free(shot.base64);
        return true;
    }
    if (strcmp(name, "zoom_region") == 0) {
        if (!conv_image(v, &im, err)) return false;
        free(im.base64);
        return true;
    }
    if (strcmp(name, "list_displays") == 0) {
        if (!conv_displays(v, &d, &n, err)) return false;
        free(d);
        return true;
    }
    if (strcmp(name, "list_running_applications") == 0) {
        if (!conv_apps(v, &a, &n, err)) return false;
        for (i = 0; i < n; i++) app_free(&a[i]);
        free(a);
        return true;
    }
    if (strcmp(name, "list_window_locations") == 0) {
        if (!conv_windows(v, &w, &n, err)) return false;
        for (i = 0; i < n; i++) window_free(&w[i]);
        free(w);
        return true;
    }
    if (strcmp(name, "resolve_app") == 0) {
        cu_app_match *mm = NULL;
        n = 0;
        if (!conv_matches(v, NULL, 0, &mm, &n, err)) return false;
        for (i = 0; i < n; i++) match_free(&mm[i]);
        free(mm);
        return true;
    }
    if (strcmp(name, "app_tier") == 0) {
        cu_tier tier;
        unsigned warnings;
        return conv_tier(v, &tier, &warnings, err);
    }
    cu_error_set(err, "no such backend call");
    return false;
}

static bool is_raise(yyjson_val *v)
{
    return yyjson_is_obj(v) && yyjson_obj_size(v) == 1 && yyjson_obj_get(v, "raise");
}

static bool check_raise(yyjson_val *v, cu_error *err)
{
    yyjson_val *spec = yyjson_obj_get(v, "raise");
    if (yyjson_is_arr(spec) && yyjson_arr_size(spec) == 2 && yyjson_is_str(yyjson_arr_get(spec, 0)) &&
        yyjson_is_str(yyjson_arr_get(spec, 1)))
        return true;
    cu_error_set(err, "raise must be [type, message]");
    return false;
}

/* ---- State ---------------------------------------------------------------- */

static yyjson_mut_doc *g_doc;
static yyjson_mut_val *g_calls;
/* engine_canned: results only this fake takes, in place of canned's queue
   for the same call, where the engines make the call a different number of
   times (record.py ignores it). */
static yyjson_val *g_defaults, *g_canned, *g_engine_canned, *g_listdir;
static char *g_lock_holder;   /* the scenario's lock_holder: the desktop lock is held by it, or NULL */
static size_t g_used[64];
static char **g_hosts;    /* the host set cu_hosts answers with */
static size_t g_nhosts;
static char *g_host_reason;
static char *g_clipboard;
static size_t g_clipboard_len;
static double g_clock = 1000.0;
/* The open panel: its done and ctx, and how many answers it takes. */
static bool g_panel_open;
static cu_panel_done g_panel_done;
static void *g_panel_ctx;
static size_t g_panel_answers;
/* The panel that closed last (answered or withdrawn), for
   fake_panel_late; g_late_done NULL when none has. */
static cu_panel_done g_late_done;
static void *g_late_ctx;
static size_t g_late_answers;

/* The scenario's "log_mask": the captures log their mask (the keep list,
   or null without one). Off, they log as Python's recordings do. */
static bool g_log_mask;

static void hosts_free(void)
{
    size_t i;
    for (i = 0; i < g_nhosts; i++) free(g_hosts[i]);
    free(g_hosts);
    free(g_host_reason);
    g_hosts = NULL;
    g_nhosts = 0;
    g_host_reason = NULL;
}

bool fake_set_hosts(yyjson_val *o, cu_error *err)
{
    yyjson_val *one = yyjson_obj_get(o, "host_bundle"), *set = yyjson_obj_get(o, "host_bundles"),
               *reason = yyjson_obj_get(o, "host_reason"), *item;
    yyjson_arr_iter it;
    if (one && set) {
        cu_error_set(err, "host_bundle and host_bundles are both given");
        return false;
    }
    if (one && !yyjson_is_str(one) && !yyjson_is_null(one)) {
        cu_error_set(err, "host_bundle must be a string or null");
        return false;
    }
    if (set && !yyjson_is_arr(set)) {
        cu_error_set(err, "host_bundles must be a list");
        return false;
    }
    yyjson_arr_iter_init(set, &it);
    while ((item = yyjson_arr_iter_next(&it)) != NULL)
        if (!yyjson_is_str(item)) {
            cu_error_set(err, "host_bundles must be a list of strings");
            return false;
        }
    if (reason && !yyjson_is_str(reason)) {
        cu_error_set(err, "host_reason must be a string");
        return false;
    }
    hosts_free();
    g_hosts = malloc(sizeof *g_hosts * (set ? yyjson_arr_size(set) + 1 : 2));
    if (!g_hosts) abort();
    if (yyjson_is_str(one)) g_hosts[g_nhosts++] = dup(yyjson_get_str(one));
    yyjson_arr_iter_init(set, &it);
    while ((item = yyjson_arr_iter_next(&it)) != NULL) g_hosts[g_nhosts++] = dup(yyjson_get_str(item));
    g_host_reason = reason ? dup(yyjson_get_str(reason)) : NULL;
    return true;
}

/* canned or engine_canned (what): absent, or an object of known calls'
   queues, each result one the call can take. */
static bool check_canned(yyjson_val *canned, const char *what, cu_error *err)
{
    yyjson_val *key, *queue, *item;
    yyjson_obj_iter it;
    yyjson_arr_iter ai;
    cu_error why;
    size_t i;
    if (canned && !yyjson_is_obj(canned)) {
        cu_error_set(err, "%s must be an object", what);
        return false;
    }
    yyjson_obj_iter_init(canned, &it);
    while ((key = yyjson_obj_iter_next(&it)) != NULL) {
        queue = yyjson_obj_iter_get_val(key);
        if (!yyjson_obj_get(g_defaults, yyjson_get_str(key))) {
            cu_error_set(err, "%s results for an unknown backend call: %s", what, yyjson_get_str(key));
            return false;
        }
        if (!yyjson_is_arr(queue)) {
            cu_error_set(err, "%s %s must be a list", what, yyjson_get_str(key));
            return false;
        }
        i = 0;
        yyjson_arr_iter_init(queue, &ai);
        while ((item = yyjson_arr_iter_next(&ai)) != NULL) {
            if (is_raise(item) ? !check_raise(item, &why) : !check(yyjson_get_str(key), item, &why)) {
                cu_error_set(err, "%s %s[%lu]: %s", what, yyjson_get_str(key), (unsigned long)i, why.text);
                return false;
            }
            i++;
        }
    }
    return true;
}

bool fake_configure(yyjson_val *scenario, yyjson_val *defaults, cu_error *err)
{
    yyjson_val *key;
    yyjson_obj_iter it;
    cu_error why;
    g_defaults = defaults;
    g_canned = yyjson_obj_get(scenario, "canned");
    g_engine_canned = yyjson_obj_get(scenario, "engine_canned");
    g_listdir = yyjson_obj_get(scenario, "listdir");
    g_log_mask = yyjson_get_bool(yyjson_obj_get(scenario, "log_mask"));
    {
        yyjson_val *holder = yyjson_obj_get(scenario, "lock_holder");
        free(g_lock_holder);
        g_lock_holder = yyjson_is_str(holder) ? dup(yyjson_get_str(holder)) : NULL;
    }
    if (!fake_set_hosts(scenario, err)) return false;
    yyjson_mut_doc_free(g_doc);
    g_doc = yyjson_mut_doc_new(NULL);
    g_calls = yyjson_mut_arr(g_doc);
    yyjson_mut_doc_set_root(g_doc, g_calls);
    memset(g_used, 0, sizeof g_used);
    g_clock = 1000.0;
    g_panel_open = false;
    g_late_done = NULL;

    yyjson_obj_iter_init(defaults, &it);
    while ((key = yyjson_obj_iter_next(&it)) != NULL) {
        if (!check(yyjson_get_str(key), yyjson_obj_iter_get_val(key), &why)) {
            cu_error_set(err, "defaults.json: %s: %s", yyjson_get_str(key), why.text);
            return false;
        }
    }
    if (!check_canned(g_canned, "canned", err) || !check_canned(g_engine_canned, "engine_canned", err)) return false;
    if (yyjson_obj_size(g_canned) + yyjson_obj_size(g_engine_canned) > sizeof g_used / sizeof *g_used) {
        cu_error_set(err, "too many canned calls");
        return false;
    }
    free(g_clipboard);
    g_clipboard = dup(yyjson_get_str(yyjson_obj_get(defaults, "read_clipboard")));
    g_clipboard_len = strlen(g_clipboard);
    return true;
}

static FILE *g_stream;   /* where each call is also written, as it is made */

yyjson_mut_doc *fake_calls_doc(void) { return g_doc; }
yyjson_mut_val *fake_calls(void) { return g_calls; }

void fake_append_call(const char *name, yyjson_mut_val *params)
{
    yyjson_mut_val *call = yyjson_mut_arr(g_doc);
    yyjson_mut_arr_add_strcpy(g_doc, call, name);
    yyjson_mut_arr_append(call, params);
    yyjson_mut_arr_append(g_calls, call);
    if (g_stream) {
        size_t n;
        char *text = yyjson_mut_val_write(call, YYJSON_WRITE_ALLOW_INF_AND_NAN | YYJSON_WRITE_ALLOW_INVALID_UNICODE, &n);
        if (text) {
            fwrite(text, 1, n, g_stream);
            fputc('\n', g_stream);
            fflush(g_stream);
            free(text);
        }
    }
}

void fake_stream_calls(FILE *f) { g_stream = f; }

void fake_advance(double seconds) { g_clock += seconds; }
double fake_now(void) { return g_clock; }

/* ---- Calls ---------------------------------------------------------------- */

static yyjson_mut_val *params(void) { return yyjson_mut_obj(g_doc); }

static void p_num(yyjson_mut_val *p, const char *k, double v) { yyjson_mut_obj_add_real(g_doc, p, k, v); }
static void p_int(yyjson_mut_val *p, const char *k, int64_t v) { yyjson_mut_obj_add_int(g_doc, p, k, v); }
static void p_null(yyjson_mut_val *p, const char *k) { yyjson_mut_obj_add_null(g_doc, p, k); }
static void p_str(yyjson_mut_val *p, const char *k, const char *v) { yyjson_mut_obj_add_strcpy(g_doc, p, k, v); }
static void p_strn(yyjson_mut_val *p, const char *k, const char *v, size_t n)
{
    yyjson_mut_obj_add_strncpy(g_doc, p, k, v, n);
}

static yyjson_mut_val *xy(double x, double y)
{
    yyjson_mut_val *p = params();
    p_num(p, "x", x);
    p_num(p, "y", y);
    return p;
}

/* Log the call and take its result: the next canned one, or the default.
   False, with err set, when the canned result raises. */
static bool take(const char *name, yyjson_mut_val *p, yyjson_val **out, bool *canned, cu_error *err)
{
    yyjson_val *from = yyjson_obj_get(g_engine_canned, name) ? g_engine_canned : g_canned;
    yyjson_val *queue = yyjson_obj_get(from, name), *key, *v;
    yyjson_obj_iter it;
    /* canned's queues have the first slots, engine_canned's the rest. */
    size_t slot = from == g_engine_canned ? yyjson_obj_size(g_canned) : 0;
    fake_append_call(name, p);
    *canned = false;
    *out = yyjson_obj_get(g_defaults, name);
    if (!queue) return true;
    yyjson_obj_iter_init(from, &it);
    while ((key = yyjson_obj_iter_next(&it)) != NULL && strcmp(yyjson_get_str(key), name) != 0) slot++;
    if (g_used[slot] >= yyjson_arr_size(queue)) return true;
    v = yyjson_arr_get(queue, g_used[slot]++);
    if (is_raise(v)) {
        cu_error_set(err, "%s", yyjson_get_str(yyjson_arr_get(yyjson_obj_get(v, "raise"), 1)));
        return false;
    }
    *out = v;
    *canned = true;
    return true;
}

static bool call_void(const char *name, yyjson_mut_val *p, cu_error *err)
{
    yyjson_val *v;
    bool canned;
    return take(name, p, &v, &canned, err) && conv_void(v, err);
}

void cu_backend_init(void) {}

/* Never called: the runner feeds the core itself. */
void cu_run_main_loop(void) { abort(); }

/* Not logged: the recordings have no such call (Python read its one host
   from a variable). */
bool cu_hosts(const char *const **bundles, size_t *n, const char **reason, cu_error *err)
{
    (void)err;
    *bundles = (const char *const *)g_hosts;
    *n = g_nhosts;
    *reason = g_nhosts ? NULL : g_host_reason;
    return true;
}

bool cu_list_displays(cu_display **out, size_t *count, cu_error *err)
{
    yyjson_val *v;
    bool canned;
    return take("list_displays", params(), &v, &canned, err) && conv_displays(v, out, count, err);
}

static void p_mask(yyjson_mut_val *p, const cu_mask *mask)
{
    yyjson_mut_val *keep;
    size_t i;
    if (!g_log_mask) return;
    if (!mask) {
        p_null(p, "mask");
        return;
    }
    keep = yyjson_mut_obj_add_arr(g_doc, p, "mask");
    for (i = 0; i < mask->nkeep; i++) yyjson_mut_arr_add_strcpy(g_doc, keep, mask->keep[i]);
}

bool cu_screenshot(const uint32_t *display_id, double jpeg_quality, int max_dim, const cu_mask *mask,
                   cu_shot *out, cu_error *err)
{
    yyjson_mut_val *p = params();
    yyjson_val *v;
    bool canned;
    if (display_id) p_int(p, "display_id", *display_id);
    else p_null(p, "display_id");
    p_num(p, "jpeg_quality", jpeg_quality);
    p_int(p, "max_dim", max_dim);
    p_mask(p, mask);
    return take("screenshot", p, &v, &canned, err) && conv_shot(v, out, err);
}

bool cu_zoom_region(uint32_t display_id, double x, double y, double width, double height, const cu_mask *mask,
                    cu_image *out, cu_error *err)
{
    yyjson_mut_val *p = params(), *region = yyjson_mut_arr(g_doc);
    yyjson_val *v;
    bool canned;
    yyjson_mut_arr_add_real(g_doc, region, x);
    yyjson_mut_arr_add_real(g_doc, region, y);
    yyjson_mut_arr_add_real(g_doc, region, width);
    yyjson_mut_arr_add_real(g_doc, region, height);
    p_int(p, "display_id", display_id);
    yyjson_mut_obj_add_val(g_doc, p, "region_screen", region);
    p_num(p, "jpeg_quality", 0.85);
    p_mask(p, mask);
    return take("zoom_region", p, &v, &canned, err) && conv_image(v, out, err);
}

bool cu_write_jpeg_to_disk(const char *base64, char **path, cu_error *err)
{
    yyjson_mut_val *p = params();
    yyjson_val *v;
    bool canned;
    p_str(p, "b64", base64);
    return take("write_jpeg_to_disk", p, &v, &canned, err) && conv_string(v, path, err);
}

bool cu_cursor_position(cu_point *out, cu_error *err)
{
    yyjson_val *v;
    bool canned;
    return take("cursor_position", params(), &v, &canned, err) && conv_point(v, out, err);
}

bool cu_mouse_move(double x, double y, cu_error *err) { return call_void("mouse_move", xy(x, y), err); }

bool cu_click(cu_button button, int clicks, double x, double y, uint64_t mods, cu_error *err)
{
    static const char *const left[] = { "left_click", "double_click", "triple_click" };
    const char *name = button == CU_BUTTON_RIGHT ? "right_click"
                       : button == CU_BUTTON_MIDDLE ? "middle_click"
                       : left[clicks >= 3 ? 2 : clicks == 2 ? 1 : 0];
    yyjson_mut_val *p = xy(x, y);
    yyjson_mut_obj_add_uint(g_doc, p, "flags", mods);
    return call_void(name, p, err);
}

static yyjson_mut_val *xy_none(void)
{
    yyjson_mut_val *p = params();
    p_null(p, "x");
    p_null(p, "y");
    return p;
}

bool cu_left_mouse_down(cu_error *err) { return call_void("left_mouse_down", xy_none(), err); }
bool cu_left_mouse_up(cu_error *err) { return call_void("left_mouse_up", xy_none(), err); }

bool cu_left_click_drag(double end_x, double end_y, const cu_point *start, cu_error *err)
{
    yyjson_mut_val *p = params();
    p_num(p, "end_x", end_x);
    p_num(p, "end_y", end_y);
    if (start) {
        p_num(p, "start_x", start->x);
        p_num(p, "start_y", start->y);
    } else {
        p_null(p, "start_x");
        p_null(p, "start_y");
    }
    p_int(p, "steps", 20);
    p_num(p, "dwell", 0.01);
    return call_void("left_click_drag", p, err);
}

bool cu_scroll(double x, double y, cu_scroll_dir dir, int64_t amount, cu_error *err)
{
    static const char *const names[] = { "up", "down", "left", "right" };
    yyjson_mut_val *p = xy(x, y);
    p_str(p, "direction", names[dir]);
    p_int(p, "amount", amount);
    return call_void("scroll_directional", p, err);
}

bool cu_key(const char *combo, size_t len, int repeat, cu_error *err)
{
    yyjson_mut_val *p = params();
    p_strn(p, "combo", combo, len);
    p_int(p, "repeat", repeat);
    return call_void("key", p, err);
}

bool cu_hold_key(const char *combo, size_t len, double seconds, cu_error *err)
{
    yyjson_mut_val *p = params();
    p_strn(p, "combo", combo, len);
    p_num(p, "duration", seconds);
    if (!call_void("hold_key", p, err)) return false;
    fake_advance(seconds > 0 ? seconds : 0);
    return true;
}

bool cu_type_text(const char *text, size_t len, cu_error *err)
{
    yyjson_mut_val *p = params();
    p_strn(p, "text", text, len);
    p_num(p, "per_char_delay", 0.0);
    return call_void("type_text", p, err);
}

bool cu_parse_modifiers(const char *text, size_t len, uint64_t *mods, cu_error *err)
{
    yyjson_mut_val *p = params();
    yyjson_val *v;
    bool canned;
    p_strn(p, "text", text, len);
    return take("parse_modifiers", p, &v, &canned, err) && conv_mods(v, mods, err);
}

bool cu_open_application(const char *app, size_t len, cu_launch *out, cu_error *err)
{
    yyjson_mut_val *p = params();
    yyjson_val *v;
    bool canned;
    p_strn(p, "app", app, len);
    p_num(p, "wait_seconds", 3.0);
    return take("open_application", p, &v, &canned, err) && conv_launch(v, out, err);
}

/* The windows the core hands over are not logged: Python had no such
   parameter, and the core's list_window_locations call shows them. */
bool cu_hide_apps(const char *const *keep, size_t nkeep, bool others, const cu_window *shown, size_t nshown,
                  size_t *count, cu_error *err)
{
    yyjson_mut_val *p = params(), *ids = yyjson_mut_arr(g_doc);
    yyjson_val *v;
    bool canned;
    size_t i;
    (void)shown;
    (void)nshown;
    for (i = 0; i < nkeep; i++) yyjson_mut_arr_add_strcpy(g_doc, ids, keep[i]);
    yyjson_mut_obj_add_val(g_doc, p, "keep", ids);
    yyjson_mut_obj_add_bool(g_doc, p, "others", others);
    return take("hide_apps", p, &v, &canned, err) && conv_hide_apps(v, g_nhosts, count, err);
}

bool cu_unhide_apps(cu_error *err)
{
    return call_void("unhide_apps", params(), err);
}

bool cu_host_display_name(char **name, cu_error *err)
{
    yyjson_val *v;
    bool canned;
    return take("host_display_name", params(), &v, &canned, err) && conv_string(v, name, err);
}

bool cu_frontmost_bundle(char **bundle_id, cu_error *err)
{
    yyjson_val *v;
    bool canned;
    return take("frontmost_bundle", params(), &v, &canned, err) && conv_string(v, bundle_id, err);
}

bool cu_owner_at_point(double x, double y, char **bundle_id, cu_error *err)
{
    yyjson_val *v;
    bool canned;
    return take("owner_at_point", xy(x, y), &v, &canned, err) && conv_string(v, bundle_id, err);
}

bool cu_list_window_locations(const char *const *bundle_ids, size_t n, cu_window **out, size_t *count,
                              cu_error *err)
{
    yyjson_mut_val *p = params(), *ids = yyjson_mut_arr(g_doc);
    yyjson_val *v;
    bool canned;
    size_t i;
    for (i = 0; i < n; i++) yyjson_mut_arr_add_strcpy(g_doc, ids, bundle_ids[i]);
    yyjson_mut_obj_add_val(g_doc, p, "bundle_ids", ids);
    return take("list_window_locations", p, &v, &canned, err) && conv_windows(v, out, count, err);
}

bool cu_list_running_applications(cu_app **out, size_t *count, cu_error *err)
{
    yyjson_val *v;
    bool canned;
    return take("list_running_applications", params(), &v, &canned, err) && conv_apps(v, out, count, err);
}

bool cu_resolve_app(const char *name, size_t len, cu_app_match **out, size_t *count, cu_error *err)
{
    yyjson_mut_val *p = params();
    yyjson_val *v;
    bool canned;
    p_strn(p, "name", name, len);
    *out = NULL;
    *count = 0;
    return take("resolve_app", p, &v, &canned, err) && conv_matches(v, name, len, out, count, err);
}

bool cu_app_tier(const char *bundle_id, cu_tier *tier, unsigned *warnings, cu_error *err)
{
    yyjson_mut_val *p = params();
    yyjson_val *v;
    bool canned;
    p_str(p, "bundle_id", bundle_id);
    return take("app_tier", p, &v, &canned, err) && conv_tier(v, tier, warnings, err);
}

bool cu_read_clipboard(char **text, size_t *len, cu_error *err)
{
    yyjson_val *v;
    bool canned;
    if (!take("read_clipboard", params(), &v, &canned, err)) return false;
    if (!canned) {
        *text = dup_n(g_clipboard, g_clipboard_len);
        *len = g_clipboard_len;
        return true;
    }
    if (!conv_string(v, text, err)) return false;
    *len = yyjson_get_len(v);
    return true;
}

bool cu_write_clipboard(const char *text, size_t len, cu_error *err)
{
    yyjson_mut_val *p = params();
    p_strn(p, "text", text, len);
    if (!call_void("write_clipboard", p, err)) return false;
    free(g_clipboard);
    g_clipboard = dup_n(text, len);
    g_clipboard_len = len;
    return true;
}

bool cu_wait(int64_t ms, cu_error *err)
{
    yyjson_mut_val *p = params();
    p_int(p, "ms", ms);
    if (!call_void("wait", p, err)) return false;
    fake_advance((ms > 0 ? (double)ms : 0.0) / 1000.0);
    return true;
}

/* The open panel is gone; its done stays reachable by fake_panel_late. */
static void panel_closed(void)
{
    g_panel_open = false;
    g_late_done = g_panel_done;
    g_late_ctx = g_panel_ctx;
    g_late_answers = g_panel_answers;
}

bool cu_panel_open(const cu_ask *ask, cu_panel_done done, void *ctx, cu_error *err)
{
    yyjson_mut_val *p = params(), *apps = yyjson_mut_arr(g_doc), *flags = yyjson_mut_arr(g_doc);
    yyjson_val *v;
    bool canned;
    size_t i;
    for (i = 0; i < ask->napps; i++) yyjson_mut_arr_add_strcpy(g_doc, apps, ask->apps[i].bundle_id);
    for (i = 0; i < ask->nflags; i++) yyjson_mut_arr_add_strcpy(g_doc, flags, ask->flags[i]);
    yyjson_mut_obj_add_val(g_doc, p, "apps", apps);
    yyjson_mut_obj_add_val(g_doc, p, "flags", flags);
    yyjson_mut_obj_add_uint(g_doc, p, "hide_count", ask->hide_count);
    if (!take("panel_open", p, &v, &canned, err) || !conv_void(v, err)) return false;
    /* One panel at a time, as backend.h says: the open one stays. */
    if (g_panel_open) {
        cu_error_set(err, "a panel is already open");
        return false;
    }
    g_panel_open = true;
    g_panel_done = done;
    g_panel_ctx = ctx;
    g_panel_answers = ask->napps + ask->nflags;
    return true;
}

void cu_panel_close(void)
{
    yyjson_val *v;
    bool canned;
    cu_error ignored;
    if (!g_panel_open) return;
    panel_closed();
    take("panel_close", params(), &v, &canned, &ignored);
}

/* A panel answer as the done takes it: *allow NULL for "deny", else a
   malloc'd list of *n booleans. */
static bool panel_parse(yyjson_val *v, bool **allow, size_t *n, cu_error *err)
{
    yyjson_val *item;
    yyjson_arr_iter it;
    *allow = NULL;
    *n = 0;
    if (yyjson_is_str(v) && strcmp(yyjson_get_str(v), "deny") == 0) return true;
    if (yyjson_is_arr(v)) {
        *allow = malloc((yyjson_arr_size(v) + 1) * sizeof **allow);
        if (!*allow) abort();
        yyjson_arr_iter_init(v, &it);
        while ((item = yyjson_arr_iter_next(&it)) != NULL) {
            if (!yyjson_is_bool(item)) break;
            (*allow)[(*n)++] = yyjson_get_bool(item);
        }
        if (!item) return true;
        free(*allow);
        *allow = NULL;
    }
    cu_error_set(err, "a panel answer must be a list of true and false, or \"deny\"");
    return false;
}

/* Runs done with the answer, once its length is the panel's. */
static bool panel_deliver(cu_panel_done done, void *ctx, size_t answers, const bool *allow, size_t n, cu_error *err)
{
    if (allow && n != answers) {
        cu_error_set(err, "the panel asks %lu question(s), but the answer has %lu", (unsigned long)answers,
                     (unsigned long)n);
        return false;
    }
    done(allow, ctx);
    return true;
}

bool fake_panel_answer(yyjson_val *v, cu_error *err)
{
    bool *allow, ok;
    size_t n;
    if (!panel_parse(v, &allow, &n, err)) return false;
    if (!g_panel_open) {
        free(allow);
        return true;
    }
    /* A wrong length is refused before the panel closes. */
    ok = !(allow && n != g_panel_answers);
    if (ok) panel_closed();
    ok = panel_deliver(g_panel_done, g_panel_ctx, g_panel_answers, allow, n, err);
    free(allow);
    return ok;
}

bool fake_panel_late(yyjson_val *v, cu_error *err)
{
    bool *allow, ok;
    size_t n;
    if (!panel_parse(v, &allow, &n, err)) return false;
    if (!g_late_done) {
        free(allow);
        cu_error_set(err, "no panel has closed for a late answer to reach");
        return false;
    }
    ok = panel_deliver(g_late_done, g_late_ctx, g_late_answers, allow, n, err);
    free(allow);
    return ok;
}

/* ---- sys.h: the files half ------------------------------------------------ */

char **sys_listdir(const char *path, size_t *count)
{
    yyjson_val *names = yyjson_obj_get(g_listdir, path), *item;
    yyjson_arr_iter it;
    char **out;
    size_t i = 0;
    if (!yyjson_is_arr(names)) return NULL;
    out = malloc((yyjson_arr_size(names) + 1) * sizeof *out);
    if (!out) abort();
    yyjson_arr_iter_init(names, &it);
    while ((item = yyjson_arr_iter_next(&it)) != NULL)
        if (yyjson_is_str(item)) out[i++] = fake_raw_bytes(yyjson_get_str(item), yyjson_get_len(item), NULL);
    *count = i;
    return out;
}

const char *sys_home(void) { return "~"; }

/* Free unless the scenario's lock_holder says another session has it. Not
   logged: it is sys.h's, not the backend's. */
bool sys_desktop_lock(const char *who, char **holder)
{
    (void)who;
    if (!g_lock_holder) return true;
    *holder = dup(g_lock_holder);
    return false;
}
