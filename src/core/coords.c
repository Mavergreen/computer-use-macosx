/* Coordinates: points in the last screenshot's pixels mapped to the screen,
   and the tools that take them. */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "../backend.h"
#include "args.h"
#include "text.h"
#include "tools.h"

#define INT64_LIMIT 9223372036854775808.0   /* 2^63 */

/* Rounded half away from zero, and false when the result is not finite or
   lies beyond 64-bit integers. */
static bool whole(double d, double *out)
{
    d = round(d);
    if (!(d > -INT64_LIMIT && d < INT64_LIMIT)) return false;
    *out = d;
    return true;
}

bool to_screen(double x, double y, double *sx, double *sy)
{
    const shot_frame *f = &g_session.shot;
    if (!g_session.has_shot) return whole(x, sx) && whole(y, sy);
    if (f->width <= 0 || f->height <= 0 || (f->width == f->display_width && f->height == f->display_height)) {
        if (!whole(x, sx) || !whole(y, sy)) return false;
    } else {
        if (!whole(x * (double)f->display_width / (double)f->width, sx) ||
            !whole(y * (double)f->display_height / (double)f->height, sy))
            return false;
    }
    *sx += (double)f->origin_x;
    *sy += (double)f->origin_y;
    return true;
}

/* The two numbers of a coordinate: an array of two, a string of two
   characters, or an object of two keys. */
static bool pair(yyjson_val *v, double xy[2])
{
    if (yyjson_is_arr(v)) {
        return yyjson_arr_size(v) == 2 && value_to_number(yyjson_arr_get(v, 0), &xy[0]) &&
               value_to_number(yyjson_arr_get(v, 1), &xy[1]);
    }
    if (yyjson_is_str(v)) {
        const char *s = yyjson_get_str(v);
        size_t n = yyjson_get_len(v), i = 0, mid;
        if (utf8_count(s, n) != 2) return false;
        utf8_next(s, n, &i);
        mid = i;
        return text_to_number(s, mid, &xy[0]) && text_to_number(s + mid, n - mid, &xy[1]);
    }
    if (yyjson_is_obj(v)) {
        yyjson_obj_iter it;
        yyjson_val *k;
        int i = 0;
        if (yyjson_obj_size(v) != 2) return false;
        yyjson_obj_iter_init(v, &it);
        while ((k = yyjson_obj_iter_next(&it)) != NULL)
            if (!text_to_number(yyjson_get_str(k), yyjson_get_len(k), &xy[i++])) return false;
        return true;
    }
    return false;
}

arg_result arg_screen_point(yyjson_val *args, const char *name, double *sx, double *sy, cu_error *err)
{
    yyjson_val *v = arg_get(args, name);
    double xy[2];
    if (!v) {
        cu_error_set(err, "%s is required", name);
        return ARG_ABSENT;
    }
    if (!pair(v, xy)) {
        cu_error_set(err, "%s must be [x, y], two numbers", name);
        return ARG_BAD;
    }
    if (!isfinite(xy[0]) || !isfinite(xy[1])) {
        cu_error_set(err, "%s must be two finite numbers", name);
        return ARG_BAD;
    }
    if (!to_screen(xy[0], xy[1], sx, sy)) {
        cu_error_set(err, "%s is too far off screen", name);
        return ARG_BAD;
    }
    return ARG_OK;
}

/* ---- The tools ------------------------------------------------------------ */

/* The modifier keys a click holds: none when "text" is absent or empty
   (or null, false, 0, [] or {}). malloc'd. */
static bool click_modifiers(yyjson_val *args, char **text, size_t *n, cu_error *err)
{
    yyjson_val *v = arg_get(args, "text");
    if (v && value_truthy(v)) return arg_text(args, "text", text, n, err) == ARG_OK;
    *text = malloc(1);
    if (!*text) abort();
    **text = 0;
    *n = 0;
    return true;
}

static bool click(cu_button button, int clicks, yyjson_val *args, tool_out *out, cu_error *err)
{
    double x, y;
    char *mods_text;
    size_t n;
    uint64_t mods = 0;
    bool blocked = false, ok;
    if (arg_screen_point(args, "coordinate", &x, &y, err) != ARG_OK) return false;
    if (!click_modifiers(args, &mods_text, &n, err)) return false;
    ok = app_guard_input(ACT_POINTER, out, &blocked, err) &&
         (blocked || app_point_blocked("Click", x, y, out, &blocked, err)) &&
         (blocked || (release_held_button(err) && cu_parse_modifiers(mods_text, n, &mods, err) &&
                      cu_click(button, clicks, x, y, mods, err)));
    free(mods_text);
    if (!ok) return false;
    if (!blocked) out_text(out, "Clicked.");
    return true;
}

bool t_left_click(yyjson_val *args, tool_out *out, cu_error *err) { return click(CU_BUTTON_LEFT, 1, args, out, err); }
bool t_right_click(yyjson_val *args, tool_out *out, cu_error *err) { return click(CU_BUTTON_RIGHT, 1, args, out, err); }
bool t_middle_click(yyjson_val *args, tool_out *out, cu_error *err) { return click(CU_BUTTON_MIDDLE, 1, args, out, err); }
bool t_double_click(yyjson_val *args, tool_out *out, cu_error *err) { return click(CU_BUTTON_LEFT, 2, args, out, err); }
bool t_triple_click(yyjson_val *args, tool_out *out, cu_error *err) { return click(CU_BUTTON_LEFT, 3, args, out, err); }

bool t_scroll(yyjson_val *args, tool_out *out, cu_error *err)
{
    static const char *const names[] = { "up", "down", "left", "right" };
    static const cu_scroll_dir dirs[] = { CU_SCROLL_UP, CU_SCROLL_DOWN, CU_SCROLL_LEFT, CU_SCROLL_RIGHT };
    double x, y;
    const char *dir;
    size_t n, i;
    int64_t amount;
    bool blocked = false;
    if (arg_screen_point(args, "coordinate", &x, &y, err) != ARG_OK) return false;
    if (arg_string(args, "scroll_direction", &dir, &n, err) != ARG_OK) return false;
    for (i = 0; i < 4; i++)
        if (strlen(names[i]) == n && memcmp(dir, names[i], n) == 0) break;
    if (i == 4) {
        cu_error_set(err, "scroll_direction must be up, down, left or right");
        return false;
    }
    if (arg_int(args, "scroll_amount", &amount, err) != ARG_OK) return false;
    if (!app_guard_input(ACT_POINTER, out, &blocked, err)) return false;
    if (blocked) return true;
    if (!app_point_blocked("Scroll", x, y, out, &blocked, err)) return false;
    if (blocked) return true;
    if (!cu_scroll(x, y, dirs[i], amount, err)) return false;
    out_text(out, "Scrolled.");
    return true;
}

/* From start_coordinate when it is given, else from the cursor. */
bool t_left_click_drag(yyjson_val *args, tool_out *out, cu_error *err)
{
    double ex, ey;
    cu_point start;
    bool has_start = arg_get(args, "start_coordinate") != NULL, blocked = false;
    if (arg_screen_point(args, "coordinate", &ex, &ey, err) != ARG_OK) return false;
    if (has_start && arg_screen_point(args, "start_coordinate", &start.x, &start.y, err) != ARG_OK) return false;
    if (!app_guard_input(ACT_POINTER, out, &blocked, err)) return false;
    if (blocked) return true;
    if (!app_point_blocked("Drag ending", ex, ey, out, &blocked, err)) return false;
    if (blocked) return true;
    if (!has_start) {
        cu_point at;
        if (!cu_cursor_position(&at, err)) return false;
        if (!app_point_blocked("Drag starting", at.x, at.y, out, &blocked, err)) return false;
    } else if (!app_point_blocked("Drag starting", start.x, start.y, out, &blocked, err)) {
        return false;
    }
    if (blocked) return true;
    if (!release_held_button(err)) return false;
    if (!cu_left_click_drag(ex, ey, has_start ? &start : NULL, err)) return false;
    out_text(out, "Dragged.");
    return true;
}

bool t_mouse_move(yyjson_val *args, tool_out *out, cu_error *err)
{
    double x, y;
    bool blocked = false;
    if (arg_screen_point(args, "coordinate", &x, &y, err) != ARG_OK) return false;
    if (!app_guard_input(ACT_POINTER, out, &blocked, err)) return false;
    if (blocked) return true;
    /* A move is checked like a click: with the button held it drags onto
       what is there. */
    if (!app_point_blocked("Moving the pointer", x, y, out, &blocked, err)) return false;
    if (blocked) return true;
    if (!cu_mouse_move(x, y, err)) return false;
    out_text(out, "Moved.");
    return true;
}

/* A number in a JSON text: whole numbers as integers. */
static void json_number(text *t, double d)
{
    if (d == trunc(d) && d > -INT64_LIMIT && d < INT64_LIMIT) text_putf(t, "%lld", (long long)d);
    else text_float(t, d, 0, 16, "Infinity", "NaN");
}

static void point_json(text *t, double x, double y, const char *space, const char *note)
{
    text_puts(t, "{\"y\": ");
    json_number(t, y);
    text_puts(t, ", \"x\": ");
    json_number(t, x);
    if (note) {
        text_puts(t, ", \"note\": \"");
        text_puts(t, note);
        text_puts(t, "\"");
    }
    text_puts(t, ", \"coordinateSpace\": \"");
    text_puts(t, space);
    text_puts(t, "\"}");
}

/* In the last screenshot's pixels when the cursor is on its display, else
   in screen points with a note. */
bool t_cursor_position(yyjson_val *args, tool_out *out, cu_error *err)
{
    const shot_frame *f = &g_session.shot;
    text t = { NULL, 0, 0 };
    cu_point p;
    (void)args;
    if (!cu_cursor_position(&p, err)) return false;
    if (!g_session.has_shot) {
        point_json(&t, p.x, p.y, "logical_points", NULL);
    } else {
        double ox = p.x - (double)f->origin_x, oy = p.y - (double)f->origin_y, x, y;
        if (ox < 0 || ox > (double)f->display_width || oy < 0 || oy > (double)f->display_height) {
            point_json(&t, p.x, p.y, "logical_points",
                       "cursor is on a different monitor than your last screenshot; take a fresh screenshot");
        } else if (f->display_width == 0 || f->display_height == 0) {
            cu_error_set(err, "the last screenshot's display reported no size; take a fresh screenshot");
            return false;
        } else if (!whole(ox * (double)f->width / (double)f->display_width, &x) ||
                   !whole(oy * (double)f->height / (double)f->display_height, &y)) {
            cu_error_set(err, "the cursor is too far off screen");
            return false;
        } else {
            point_json(&t, x, y, "image_pixels", NULL);
        }
    }
    out_text_n(out, t.s, t.n);
    free(t.s);
    return true;
}
