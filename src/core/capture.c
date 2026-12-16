/* The captures: screenshot, which sets the frame later coordinates refer
   to, and zoom, which looks closer at part of it. */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../backend.h"
#include "args.h"
#include "text.h"
#include "tools.h"

#define MAX_DIM 1600
#define SHOT_QUALITY 0.65

/* Which monitor the screenshot shows, when more than one is attached: on
   the first screenshot, and when it differs from the previous one. */
static bool display_note(uint32_t id, text *note, cu_error *err)
{
    cu_display *displays;
    size_t count, i;
    bool first = true;
    if (!still_going(err) || !cu_list_displays(&displays, &count, err)) return false;
    if (count >= 2 && (!g_session.has_shot_display || g_session.shot_display != id)) {
        text_putf(note, "This screenshot was taken on monitor \"display %lu\"", (unsigned long)id);
        if (g_session.has_shot_display)
            text_putf(note, ", which is different from your previous screenshot (taken on \"display %lu\")",
                      (unsigned long)g_session.shot_display);
        text_puts(note, ".");
        for (i = 0; i < count; i++) {
            if (displays[i].id == id) continue;
            text_puts(note, first ? " Other attached monitors: " : ", ");
            text_putf(note, "\"display %lu\"", (unsigned long)displays[i].id);
            first = false;
        }
        if (!first) text_puts(note, ". Use switch_display to capture a different monitor.");
    }
    free(displays);
    return true;
}

/* Saves the image and says where. */
static bool save(const char *what, const char *base64, tool_out *out, cu_error *err)
{
    char *path;
    text t = { NULL, 0, 0 };
    if (!cu_write_jpeg_to_disk(base64, &path, err)) return false;
    text_putf(&t, "%s saved to %s.", what, path);
    out_text_n(out, t.s, t.n);
    free(t.s);
    free(path);
    return true;
}

static void button_note(tool_out *out, const cu_shot *shot)
{
    text t = { NULL, 0, 0 };
    size_t i;
    if (!shot->nbuttons || shot->masked) return;
    text_puts(&t, "Accessibility buttons (untrusted labels, centers in screenshot pixels):");
    for (i = 0; i < shot->nbuttons; i++) {
        const cu_shot_button *b = &shot->buttons[i];
        text_putf(&t, "\n[%lld,%lld] ", (long long)b->x, (long long)b->y);
        json_string(&t, b->title, strlen(b->title));
    }
    out_text_n(out, t.s, t.n);
    free(t.s);
}

/* Capture notices precede the image. Optional button labels follow it. */
bool t_screenshot(yyjson_val *args, tool_out *out, cu_error *err)
{
    yyjson_val *save_arg = arg_get(args, "save_to_disk");
    bool had_shot = g_session.has_shot, appeared, ok = false;
    size_t others;
    cu_shot shot;
    text note = { NULL, 0, 0 };
    char *name = NULL;
    cu_mask mask;
    bool masking;
    if (!apps_hide(&appeared, &others, err)) return false;
    masking = apps_mask(&mask);
    ok = cu_screenshot(g_session.has_display ? &g_session.display : NULL, SHOT_QUALITY, MAX_DIM,
                       masking ? &mask : NULL, &shot, err);
    free((void *)mask.keep);
    if (!ok) return false;
    ok = false;
    g_session.has_shot = true;
    g_session.shot.width = shot.width;
    g_session.shot.height = shot.height;
    g_session.shot.display_id = shot.display_id;
    g_session.shot.origin_x = shot.origin_x;
    g_session.shot.origin_y = shot.origin_y;
    g_session.shot.display_width = shot.display_width;
    g_session.shot.display_height = shot.display_height;
    if (!display_note(shot.display_id, &note, err)) goto done;
    if (note.n) out_text_n(out, note.s, note.n);
    g_session.has_shot_display = true;
    g_session.shot_display = shot.display_id;
    if (appeared && had_shot) {
        text hidden = { NULL, 0, 0 };
        if (!host_name(&name, err)) goto done;
        text_putf(&hidden, "\"%s\" was open and got hidden before this screenshot (it hosts this client "
                           "session and is not in the session allowlist). It stays hidden while actions "
                           "run and reappears when automation pauses.", name);
        out_text_n(out, hidden.s, hidden.n);
        free(hidden.s);
    }
    if (others == 1) {
        out_text(out, "1 other app not granted for this session is hidden.");
    } else if (others) {
        text hidden = { NULL, 0, 0 };
        text_putf(&hidden, "%lu other apps not granted for this session are hidden.", (unsigned long)others);
        out_text_n(out, hidden.s, hidden.n);
        free(hidden.s);
    }
    if (shot.masked) {
        text covered = { NULL, 0, 0 };
        if (shot.masked == 1)
            text_puts(&covered, "1 window of an app not granted for this session is covered in gray.");
        else
            text_putf(&covered, "%lu windows of apps not granted for this session are covered in gray.",
                      (unsigned long)shot.masked);
        out_text_n(out, covered.s, covered.n);
        free(covered.s);
    }
    if (save_arg && value_truthy(save_arg) && !save("Screenshot", shot.base64, out, err)) goto done;
    out_image(out, shot.base64);
    if (masking && mask.buttons && mask.nkeep) button_note(out, &shot);
    ok = true;
done:
    free(note.s);
    free(name);
    free(shot.base64);
    return ok;
}

/* A region value: a JSON number (or true or false), at least 0, that fits
   in 64 bits when it is an integer. */
static bool region_value(yyjson_val *v, double *out)
{
    if (yyjson_is_bool(v)) *out = yyjson_get_bool(v) ? 1 : 0;
    else if (yyjson_is_uint(v) && yyjson_get_uint(v) > (uint64_t)INT64_MAX) return false;
    else if (yyjson_is_num(v)) *out = yyjson_get_num(v);
    else return false;
    return *out >= 0;
}

/* The failures a client can correct are isError results naming the rule. */
bool t_zoom(yyjson_val *args, tool_out *out, cu_error *err)
{
    yyjson_val *region = arg_get(args, "region"), *save_arg = arg_get(args, "save_to_disk");
    const shot_frame *f = &g_session.shot;
    double r[4], x0, y0, x1, y1;
    size_t i;
    cu_image image;
    cu_mask mask;
    bool ok, masking;
    if (!yyjson_is_arr(region) || yyjson_arr_size(region) != 4) {
        out_error(out, "region must be an array of length 4: [x0, y0, x1, y1]");
        return true;
    }
    for (i = 0; i < 4; i++) {
        if (!region_value(yyjson_arr_get(region, i), &r[i])) {
            out_error(out, "region values must be non-negative numbers");
            return true;
        }
    }
    if (r[2] <= r[0]) {
        out_error(out, "region x1 must be greater than x0");
        return true;
    }
    if (r[3] <= r[1]) {
        out_error(out, "region y1 must be greater than y0");
        return true;
    }
    if (!g_session.has_shot) {
        out_error(out, "take a screenshot before zooming (region coords are relative to it)");
        return true;
    }
    if (r[2] > (double)f->width || r[3] > (double)f->height) {
        out_error(out, "region exceeds screenshot bounds (%lld\xc3\x97%lld)", (long long)f->width,
                  (long long)f->height);
        return true;
    }
    if (!to_screen(r[0], r[1], &x0, &y0) || !to_screen(r[2], r[3], &x1, &y1)) {
        cu_error_set(err, "region is too far off screen");
        return false;
    }
    if (!apps_hide(NULL, NULL, err)) return false;
    masking = apps_mask(&mask);
    ok = cu_zoom_region(f->display_id, x0, y0, x1 - x0, y1 - y0, masking ? &mask : NULL, &image, err);
    free((void *)mask.keep);
    if (!ok) return false;
    ok = !(save_arg && value_truthy(save_arg)) || save("Zoom image", image.base64, out, err);
    if (ok) out_image(out, image.base64);
    free(image.base64);
    return ok;
}
