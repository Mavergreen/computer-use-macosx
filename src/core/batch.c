/* computer_batch: several actions in one call, paced, stopping at the first
   that fails, with one line of summary per action. */

#include <stdlib.h>
#include <string.h>

#include "../sys.h"
#include "args.h"
#include "text.h"
#include "tools.h"

/* Focus changes (a click bringing an app forward) take effect a moment
   later; without a pause, typing right after a click would reach the app
   that had focus before it. */
#define PACING 0.2

static const char *const BATCHABLE[] = {
    "key", "type", "mouse_move", "left_click", "left_click_drag", "right_click", "middle_click",
    "double_click", "triple_click", "scroll", "hold_key", "screenshot", "cursor_position",
    "left_mouse_down", "left_mouse_up", "wait",
};

static bool batchable(yyjson_val *name)
{
    size_t i;
    if (!yyjson_is_str(name)) return false;
    for (i = 0; i < sizeof BATCHABLE / sizeof *BATCHABLE; i++)
        if (strlen(BATCHABLE[i]) == yyjson_get_len(name) &&
            memcmp(BATCHABLE[i], yyjson_get_str(name), yyjson_get_len(name)) == 0)
            return true;
    return false;
}

/* "action 3 (key): ", the tool named as given: a string as it is,
   anything else as JSON. */
static void line_start(text *t, size_t idx, yyjson_val *name)
{
    text_putf(t, "action %lu (", (unsigned long)idx);
    if (yyjson_is_str(name)) {
        text_put(t, yyjson_get_str(name), yyjson_get_len(name));
    } else {
        size_t n;
        char *s = yyjson_val_write(name, YYJSON_WRITE_ALLOW_INF_AND_NAN, &n);
        if (s) text_put(t, s, n);
        free(s);
    }
    text_puts(t, "): ");
}

/* Images the actions returned, in order, for the end of the reply. */
typedef struct {
    yyjson_mut_val **item;
    size_t n;
} image_list;

/* An action's result as one line: its text items joined by spaces, or
   "ok" when it has none. Its images move to images. */
static void take_result(text *t, tool_out *step, image_list *images)
{
    yyjson_mut_val *item;
    yyjson_mut_arr_iter it;
    bool any = false;
    yyjson_mut_arr_iter_init(step->content, &it);
    while ((item = yyjson_mut_arr_iter_next(&it)) != NULL) {
        yyjson_mut_val *type = yyjson_mut_obj_get(item, "type");
        if (yyjson_mut_equals_str(type, "text")) {
            yyjson_mut_val *s = yyjson_mut_obj_get(item, "text");
            if (any) text_puts(t, " ");
            text_put(t, yyjson_mut_get_str(s), yyjson_mut_get_len(s));
            any = true;
        } else if (yyjson_mut_equals_str(type, "image")) {
            images->item = realloc(images->item, (images->n + 1) * sizeof *images->item);
            if (!images->item) abort();
            images->item[images->n++] = item;
        }
    }
    if (!any) text_puts(t, "ok");
    yyjson_mut_arr_clear(step->content);   /* the images may now join another array */
}

/* actions is a list of objects, each naming a batchable tool in "action"
   beside that tool's arguments. An empty string or object is an empty
   list. Coordinates throughout refer to the screenshot taken before the
   batch: one taken inside it is only for looking at. */
bool t_computer_batch(yyjson_val *args, tool_out *out, cu_error *err)
{
    yyjson_val *actions = arg_get(args, "actions"), *act;
    image_list images = { NULL, 0 };
    yyjson_arr_iter it;
    text t = { NULL, 0, 0 };
    size_t total, idx = 0, done = 0;
    bool had_shot = g_session.has_shot, stopped = false;
    shot_frame before = g_session.shot;
    if (!actions) {
        cu_error_set(err, "actions is required");
        return false;
    }
    if ((yyjson_is_str(actions) && yyjson_get_len(actions) == 0) ||
        (yyjson_is_obj(actions) && yyjson_obj_size(actions) == 0)) {
        total = 0;
    } else if (yyjson_is_arr(actions)) {
        total = yyjson_arr_size(actions);
    } else {
        cu_error_set(err, "actions must be a list of actions");
        return false;
    }
    if (total) yyjson_arr_iter_init(actions, &it);
    for (idx = 0; idx < total && (act = yyjson_arr_iter_next(&it)) != NULL; idx++) {
        yyjson_val *name = yyjson_is_obj(act) ? arg_get(act, "action") : NULL;
        tool_out step;
        cu_error step_err;
        const tool_def *tool;
        if (!still_going(err)) {
            /* No reply goes out, so the summary so far is dropped. */
            free(t.s);
            free(images.item);
            return false;
        }
        if (idx) text_puts(&t, "\n");
        if (!yyjson_is_obj(act)) {
            text_putf(&t, "action %lu: error - each action must be an object, with the tool's name in \"action\"",
                      (unsigned long)idx);
            stopped = true;
            break;
        }
        if (!name) {
            text_putf(&t, "action %lu: error - action is required", (unsigned long)idx);
            stopped = true;
            break;
        }
        line_start(&t, idx, name);
        if (!batchable(name)) {
            text_puts(&t, "error - not a batchable action");
            stopped = true;
            break;
        }
        tool = tools_find(yyjson_get_str(name), yyjson_get_len(name));
        step.doc = out->doc;
        step.content = yyjson_mut_arr(out->doc);
        step.is_error = false;
        step_err.text[0] = 0;
        if (!tool->run(act, &step, &step_err)) {
            text_putf(&t, "error - %s: %s", tool->name, step_err.text);
            stopped = true;
            break;
        }
        if (tool->run == t_screenshot) {
            g_session.has_shot = had_shot;
            g_session.shot = before;
        }
        take_result(&t, &step, &images);
        if (step.is_error) {
            stopped = true;
            break;
        }
        done++;
        if (idx + 1 < total) sys_sleep(PACING);
    }
    if (total) text_puts(&t, "\n");
    text_putf(&t, "Batch %s: %lu of %lu action(s) completed.", stopped ? "stopped" : "finished",
              (unsigned long)done, (unsigned long)total);
    out_text_n(out, t.s, t.n);
    free(t.s);
    for (idx = 0; idx < images.n; idx++) yyjson_mut_arr_append(out->content, images.item[idx]);
    free(images.item);
    out->is_error = stopped;
    return true;
}
