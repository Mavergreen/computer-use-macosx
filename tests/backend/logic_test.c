/* Checks the keyboard and scroll rules of src/mac/backend.m (src/mac/keys.h,
   and cu_parse_modifiers) against logic-expected.json, which
   tests/backend/record-logic.py recorded from the reference's cu_actions.py
   and then restated under the engine's own rules. Nothing here posts an
   event.

   An outcome is {"ok": value}, {"raise": [...]} or {"error": [mentions]}:
   - ok: the call succeeds with exactly that value;
   - raise: the reference failed here, so the call must fail, with a
     message, in the engine's own words;
   - error: a rule of the engine's own; the call must fail, and its message
     must contain each mention.

   It also checks the events that key, type, hold_key and a click build,
   in order, with their types and flags. The backend is built with
   CU_BACKEND_RECORD_EVENTS, which hands each event to
   backend_record_event below in place of posting it, and asks
   backend_fake_instance, backend_fake_app, backend_fake_hide and
   backend_fake_shown below in place of the workspace and the window list, so that hiding the hosts and
   every app not granted is checked without touching a real app.

   And it checks cu_app_tier's tier and warnings for the family terminals,
   Xcode, Safari, TextEdit, Finder and System Preferences, which reads only
   LaunchServices, and the rule by which cu_owner_at_point counts a window
   as an app's (keys_window_owner, keys_in_menu_bar). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ApplicationServices/ApplicationServices.h>

#include "yyjson.h"

#include "../../src/backend.h"
#include "../../src/mac/keys.h"
#include "../../src/sys.h"

static int failures, checks;

/* backend.m sleeps and checks for a stop between events; none run here. */
double sys_now(void) { return 0; }
void sys_sleep(double seconds) { (void)seconds; }
bool sys_stopping(void) { return false; }
void sys_log(const char *fmt, ...) { (void)fmt; }

static void fail(const char *what, yyjson_val *input, const char *why)
{
    char *in = yyjson_val_write(input, YYJSON_WRITE_ALLOW_INVALID_UNICODE, NULL);
    failures++;
    fprintf(stderr, "backend-logic: %s(%s): %s\n", what, in ? in : "?", why);
    free(in);
}

/* Whether the outcome matches: ok is true when the call succeeded, and
   match_ok says whether its value is the one wanted. */
static void judge(const char *what, yyjson_val *input, yyjson_val *want, bool ok, bool match_ok,
                  const cu_error *err)
{
    yyjson_val *mentions = yyjson_obj_get(want, "error"), *m;
    yyjson_arr_iter it;
    checks++;
    if (yyjson_obj_get(want, "ok")) {
        if (!ok) {
            char why[640];
            snprintf(why, sizeof why, "failed (\"%s\"), but the table says it succeeds", err->text);
            fail(what, input, why);
        } else if (!match_ok) {
            fail(what, input, "succeeded with a value other than the table's");
        }
        return;
    }
    if (ok) {
        fail(what, input, "succeeded, but the table says it fails");
        return;
    }
    if (!err->text[0]) {
        fail(what, input, "failed without saying why");
        return;
    }
    if (!mentions) return;
    yyjson_arr_iter_init(mentions, &it);
    while ((m = yyjson_arr_iter_next(&it)) != NULL) {
        if (!strstr(err->text, yyjson_get_str(m))) {
            char why[700];
            snprintf(why, sizeof why, "failed with \"%s\", which does not mention \"%s\"", err->text,
                     yyjson_get_str(m));
            fail(what, input, why);
        }
    }
}

/* ---- The events the backend builds ---- */

#define MAX_EVENTS 32
/* The modifier bits of an event's flags: device-independent 0x00ff0000,
   device-dependent 0x20ff (IOLLEvent.h). */
#define MODIFIER_BITS ((CGEventFlags)0x00ff20ff)
#define CMD (kCGEventFlagMaskCommand | NX_DEVICELCMDKEYMASK)
#define SHIFT (kCGEventFlagMaskShift | NX_DEVICELSHIFTKEYMASK)
#define FC kCGEventFlagsChanged
#define KD kCGEventKeyDown
#define KU kCGEventKeyUp
#define MD kCGEventLeftMouseDown
#define MU kCGEventLeftMouseUp
#define COUNT(a) (sizeof (a) / sizeof (a)[0])

typedef struct {
    CGEventType type;
    int64_t code;       /* a keyboard event's keycode, or a mouse event's click state */
    CGEventFlags held;  /* the flags' modifier bits */
    UniChar unit;       /* a key event's first character, or 0 */
} event;

static event recorded[MAX_EVENTS];
static CGEventFlags recorded_other[MAX_EVENTS];   /* the flags' other bits */
static size_t n_recorded;

static bool is_mouse(CGEventType type) { return type == MD || type == MU; }

void backend_record_event(CGEventRef ev);
void backend_record_event(CGEventRef ev)
{
    event *e;
    CGEventFlags flags = CGEventGetFlags(ev);
    UniChar units[4];
    UniCharCount n = 0;
    if (n_recorded == MAX_EVENTS) return;
    e = &recorded[n_recorded];
    e->type = CGEventGetType(ev);
    e->held = flags & MODIFIER_BITS;
    e->unit = 0;
    recorded_other[n_recorded] = flags & ~MODIFIER_BITS;
    if (is_mouse(e->type)) {
        e->code = CGEventGetIntegerValueField(ev, kCGMouseEventClickState);
    } else {
        e->code = CGEventGetIntegerValueField(ev, kCGKeyboardEventKeycode);
        CGEventKeyboardGetUnicodeString(ev, 4, &n, units);
        if (n && e->type != FC) e->unit = units[0];
    }
    n_recorded++;
}

/* The flags CoreGraphics itself gives a new event from a private source:
   a mouse event of that type, or else a keyboard event on keycode code
   going down or up. The oracle for every bit the engine does not own. */
static CGEventFlags cg_flags(CGEventType type, CGKeyCode code, bool down)
{
    CGEventSourceRef src = CGEventSourceCreate(kCGEventSourceStatePrivate);
    CGEventRef ev = is_mouse(type) ? CGEventCreateMouseEvent(src, type, CGPointMake(10, 20), kCGMouseButtonLeft)
                                   : CGEventCreateKeyboardEvent(src, code, down);
    CGEventFlags f = CGEventGetFlags(ev);
    CFRelease(ev);
    CFRelease(src);
    return f;
}

static void events_fail(const char *what, size_t i, const char *why)
{
    failures++;
    fprintf(stderr, "backend-logic: %s, event %lu: %s\n", what, (unsigned long)i, why);
}

/* Whether the call succeeded and recorded exactly the events want: each
   one's type, keycode or click state, modifier bits and character, with
   the flags' other bits as CoreGraphics makes them. A modifier going down
   with nothing else held, or the last going up, must carry exactly the
   flags CoreGraphics gives that key's own event. */
static void judge_events(const char *what, bool ok, const cu_error *err, const event *want, size_t n)
{
    size_t i;
    char why[300];
    checks++;
    if (!ok) {
        snprintf(why, sizeof why, "the call failed (\"%s\")", err->text);
        events_fail(what, 0, why);
    }
    if (n_recorded != n) {
        snprintf(why, sizeof why, "%lu events, where %lu are wanted", (unsigned long)n_recorded,
                 (unsigned long)n);
        events_fail(what, n_recorded, why);
    }
    for (i = 0; i < n && i < n_recorded; i++) {
        const event *g = &recorded[i], *w = &want[i];
        CGEventFlags other = cg_flags(w->type, 0, true) & ~MODIFIER_BITS;
        if (g->type != w->type || g->code != w->code || g->held != w->held || g->unit != w->unit) {
            snprintf(why, sizeof why,
                     "type %d, %s %lld, modifier bits %#llx, character %#x; wanted %d, %lld, %#llx, %#x",
                     (int)g->type, is_mouse(w->type) ? "click state" : "keycode", (long long)g->code,
                     (unsigned long long)g->held, (unsigned)g->unit, (int)w->type, (long long)w->code,
                     (unsigned long long)w->held, (unsigned)w->unit);
            events_fail(what, i, why);
        }
        if (recorded_other[i] != other) {
            snprintf(why, sizeof why, "flags outside the modifier bits %#llx, not CoreGraphics' own %#llx",
                     (unsigned long long)recorded_other[i], (unsigned long long)other);
            events_fail(what, i, why);
        }
        if (w->type == FC) {
            CGEventFlags own = cg_flags(FC, (CGKeyCode)w->code, true);
            CGEventFlags lone = w->held == 0 ? cg_flags(FC, (CGKeyCode)w->code, false)
                                : w->held == (own & MODIFIER_BITS) ? own : 0;
            if (lone && (recorded_other[i] | g->held) != lone) {
                snprintf(why, sizeof why, "flags %#llx, where CoreGraphics' own event for keycode %lld has %#llx",
                         (unsigned long long)(recorded_other[i] | g->held), (long long)w->code,
                         (unsigned long long)lone);
                events_fail(what, i, why);
            }
        }
    }
}

/* key, type, hold_key and a click with Command: each modifier goes down
   before the key or click, in the order Command, Option, Control, Shift,
   Fn, the flags growing, and up after it in reverse, the flags shrinking;
   the key or click carries the modifiers held, each with its left-hand
   key's device bit. */
static void check_events(void)
{
    static const event cmd_a[] = { { FC, 55, CMD, 0 }, { KD, 0, CMD, 0 }, { KU, 0, CMD, 0 }, { FC, 55, 0, 0 } };
    static const event shift_a[] = { { FC, 56, SHIFT, 0 }, { KD, 0, SHIFT, 0 }, { KU, 0, SHIFT, 0 },
                                     { FC, 56, 0, 0 } };
    static const event shift_cmd_a[] = { { FC, 55, CMD, 0 }, { FC, 56, CMD | SHIFT, 0 }, { KD, 0, CMD | SHIFT, 0 },
                                         { KU, 0, CMD | SHIFT, 0 }, { FC, 56, CMD, 0 }, { FC, 55, 0, 0 } };
    static const event typed[] = { { KD, 0, 0, 'a' }, { KU, 0, 0, 'a' }, { FC, 56, SHIFT, 0 },
                                   { KD, 0, SHIFT, 'A' }, { KU, 0, SHIFT, 'A' }, { FC, 56, 0, 0 } };
    static const event hold_shift[] = { { FC, 56, SHIFT, 0 }, { FC, 56, 0, 0 } };
    static const event cmd_shift[] = { { FC, 55, CMD, 0 }, { FC, 56, CMD | SHIFT, 0 }, { FC, 56, CMD, 0 },
                                       { FC, 55, 0, 0 } };
    static const event cmd_click[] = { { FC, 55, CMD, 0 }, { MD, 1, CMD, 0 }, { MU, 1, CMD, 0 },
                                       { MD, 2, CMD, 0 }, { MU, 2, CMD, 0 }, { FC, 55, 0, 0 } };
    static const struct {
        const char *what;
        enum { KEY, TYPE, HOLD, CLICK } call;
        const char *text;
        const event *want;
        size_t n;
    } cases[] = {
        { "key cmd+a", KEY, "cmd+a", cmd_a, COUNT(cmd_a) },
        { "key shift+a", KEY, "shift+a", shift_a, COUNT(shift_a) },
        { "key shift+cmd+a", KEY, "shift+cmd+a", shift_cmd_a, COUNT(shift_cmd_a) },
        { "type aA", TYPE, "aA", typed, COUNT(typed) },
        { "hold_key shift", HOLD, "shift", hold_shift, COUNT(hold_shift) },
        { "hold_key cmd+shift", HOLD, "cmd+shift", cmd_shift, COUNT(cmd_shift) },
        { "key shift+shift", KEY, "shift+shift", hold_shift, COUNT(hold_shift) },
        { "double click with cmd", CLICK, NULL, cmd_click, COUNT(cmd_click) },
    };
    size_t i;
    for (i = 0; i < COUNT(cases); i++) {
        cu_error err = { { 0 } };
        const char *t = cases[i].text;
        bool ok = false;
        n_recorded = 0;
        switch (cases[i].call) {
        case KEY: ok = cu_key(t, strlen(t), 1, &err); break;
        case TYPE: ok = cu_type_text(t, strlen(t), &err); break;
        case HOLD: ok = cu_hold_key(t, strlen(t), 0.0, &err); break;
        case CLICK: ok = cu_click(CU_BUTTON_LEFT, 2, 10, 20, kCGEventFlagMaskCommand, &err); break;
        }
        judge_events(cases[i].what, ok, &err, cases[i].want, cases[i].n);
    }
}

/* The running apps, for cu_hide_apps and cu_unhide_apps: the backend asks
   backend_fake_instance, backend_fake_app, backend_fake_hide and
   backend_fake_shown in place of the workspace and the window list. Each
   entry is one running instance, its pid 100 more than its index; two
   share a bundle id (test.twin, as open -n makes). An app shows a window
   when it runs, is not hidden and is not windowless. One that refuses
   hides all the same but answers NO, as every app does on 10.9. With lazy_hide,
   a hide is taken but isHidden does not change yet, as
   NSRunningApplication's does not until the run loop next runs. */
static struct {
    const char *bundle;
    bool running, hidden, refuses, windowless;
    int hides, unhides;
} fake_apps[] = {
    { "test.engine-hid", true, false, false, false, 0, 0 },
    { "test.user-hid", true, true, false, false, 0, 0 },
    { "test.not-running", false, false, false, false, 0, 0 },
    { "test.other", true, false, false, false, 0, 0 },
    { "test.granted", true, false, false, false, 0, 0 },
    { "test.user-hid-other", true, true, false, false, 0, 0 },
    { "test.refuses", true, false, true, false, 0, 0 },
    { "test.twin", false, false, false, false, 0, 0 },
    { "test.twin", false, false, false, false, 0, 0 },
};
static bool lazy_hide;

bool backend_fake_instance(const char *bundle_id, size_t i, pid_t *pid);
bool backend_fake_app(pid_t pid, const char *bundle_id, bool *is_hidden);
bool backend_fake_hide(pid_t pid, const char *bundle_id, bool hide);
bool backend_fake_shown(size_t i, const char **bundle_id);
void backend_find_hosts(void);

/* The running entry with this pid and bundle id, or -1. */
static int fake_entry(pid_t pid, const char *bundle_id)
{
    size_t i = (size_t)(pid - 100);
    if (pid < 100 || i >= COUNT(fake_apps) || !fake_apps[i].running) return -1;
    return strcmp(fake_apps[i].bundle, bundle_id) == 0 ? (int)i : -1;
}

bool backend_fake_instance(const char *bundle_id, size_t i, pid_t *pid)
{
    size_t k;
    for (k = 0; k < COUNT(fake_apps); k++) {
        if (strcmp(fake_apps[k].bundle, bundle_id) != 0 || !fake_apps[k].running) continue;
        if (i-- == 0) {
            *pid = (pid_t)(100 + k);
            return true;
        }
    }
    return false;
}

bool backend_fake_app(pid_t pid, const char *bundle_id, bool *is_hidden)
{
    int i = fake_entry(pid, bundle_id);
    if (i < 0) return false;
    *is_hidden = fake_apps[i].hidden;
    return true;
}

bool backend_fake_hide(pid_t pid, const char *bundle_id, bool hide)
{
    int i = fake_entry(pid, bundle_id);
    if (i < 0) return false;
    if (!hide || !lazy_hide) fake_apps[i].hidden = hide;
    if (hide) fake_apps[i].hides++;
    else fake_apps[i].unhides++;
    return !(hide && fake_apps[i].refuses);
}

/* The i-th app with a window on screen, each bundle id once; false past
   the last. */
bool backend_fake_shown(size_t i, const char **bundle_id)
{
    size_t k, j;
    bool dup;
    for (k = 0; k < COUNT(fake_apps); k++) {
        if (!fake_apps[k].running || fake_apps[k].hidden || fake_apps[k].windowless) continue;
        dup = false;
        for (j = 0; j < k && !dup; j++)
            dup = strcmp(fake_apps[j].bundle, fake_apps[k].bundle) == 0 && fake_apps[j].running &&
                  !fake_apps[j].hidden && !fake_apps[j].windowless;
        if (dup) continue;
        if (i-- == 0) {
            *bundle_id = fake_apps[k].bundle;
            return true;
        }
    }
    return false;
}

static void hide_check(const char *what, bool ok, bool got, bool want)
{
    checks++;
    if (!ok || got != want) {
        failures++;
        fprintf(stderr, "FAIL hide: %s: got %s, want %s\n", what, ok ? (got ? "true" : "false") : "a failed call",
                want ? "true" : "false");
    }
}

/* The twins run only for check_hide_twins. */
static void fake_apps_reset(void)
{
    size_t i;
    for (i = 0; i < COUNT(fake_apps); i++) {
        fake_apps[i].hidden = strstr(fake_apps[i].bundle, "user-hid") != NULL;
        fake_apps[i].running = strcmp(fake_apps[i].bundle, "test.not-running") != 0 &&
                               strcmp(fake_apps[i].bundle, "test.twin") != 0;
        fake_apps[i].windowless = false;
        fake_apps[i].hides = fake_apps[i].unhides = 0;
    }
}

/* The engine hides a showing host and shows it again; one the user had
   hidden already is left hidden, through two rounds and the final unhide,
   and still counts as hidden. With others false nothing else is touched. */
static void check_hide(void)
{
    cu_error err = { { 0 } };
    size_t count = 0;
    bool ok;
    int round;
    fake_apps_reset();
    setenv("CU_MAVERICKS_HOST", "test.engine-hid,test.user-hid,test.not-running", 1);
    backend_find_hosts();
    for (round = 1; round <= 2; round++) {
        ok = cu_hide_apps(NULL, 0, false, NULL, 0, &count, &err);
        hide_check("cu_hide_apps counts the three hosts", ok, count == 3, true);
        hide_check("the showing host is hidden", ok, fake_apps[0].hidden, true);
        hide_check("the user's hidden host is still hidden", ok, fake_apps[1].hidden, true);
        hide_check("with others false, another app is left showing", ok, fake_apps[3].hidden, false);
        ok = cu_unhide_apps(&err);
        hide_check("the host the engine hid shows again", ok, fake_apps[0].hidden, false);
        hide_check("the user's hidden host stays hidden", ok, fake_apps[1].hidden, true);
    }
    hide_check("the engine hid the showing host once a round", true, fake_apps[0].hides == 2, true);
    hide_check("the engine showed it once a round", true, fake_apps[0].unhides == 2, true);
    hide_check("the engine never hid or showed the user's hidden host", true,
               fake_apps[1].hides == 0 && fake_apps[1].unhides == 0, true);
    hide_check("the engine never hid another app with others false", true, fake_apps[3].hides == 0, true);
    fake_apps[1].hidden = false;
    ok = cu_hide_apps(NULL, 0, false, NULL, 0, &count, &err);
    hide_check("the user's host, shown again, is hidden", ok, fake_apps[1].hidden, true);
    ok = cu_unhide_apps(&err);
    hide_check("and is shown again by the engine, which hid it", ok, fake_apps[1].hidden, false);
    unsetenv("CU_MAVERICKS_HOST");
}

/* With others true every showing app not kept is hidden, a host even when
   kept; an app the user hid is neither hidden nor shown; one the engine
   hid and the user showed by hand is hidden again at the next call; and
   cu_unhide_apps shows exactly the apps the engine hid. */
static void check_hide_others(void)
{
    static const char *const keep[] = { "test.granted", "test.engine-hid" };
    cu_error err = { { 0 } };
    size_t count = 0;
    bool ok;
    fake_apps_reset();
    setenv("CU_MAVERICKS_HOST", "test.engine-hid", 1);
    backend_find_hosts();
    ok = cu_hide_apps(keep, 2, true, NULL, 0, &count, &err);
    hide_check("the host is hidden though kept", ok, fake_apps[0].hidden, true);
    hide_check("an ungranted showing app is hidden", ok, fake_apps[3].hidden, true);
    hide_check("a kept app is left showing", ok, fake_apps[4].hidden, false);
    hide_check("the count is the host, the other app and the one whose hide said NO", ok, count == 3, true);
    fake_apps[3].hidden = false;   /* the user shows it by hand */
    ok = cu_hide_apps(keep, 2, true, NULL, 0, &count, &err);
    hide_check("the app the user showed again is hidden again", ok, fake_apps[3].hidden, true);
    hide_check("and counted once", ok, count == 3, true);
    ok = cu_unhide_apps(&err);
    hide_check("the host shows again", ok, fake_apps[0].hidden, false);
    hide_check("the other app shows again", ok, fake_apps[3].hidden, false);
    hide_check("the user's hidden apps stay hidden", ok, fake_apps[1].hidden && fake_apps[5].hidden, true);
    ok = cu_unhide_apps(&err);
    hide_check("the engine hid the other app twice and showed it once", ok,
               fake_apps[3].hides == 2 && fake_apps[3].unhides == 1, true);
    hide_check("the engine showed the host once", ok, fake_apps[0].unhides == 1, true);
    hide_check("the engine never touched the kept app", ok, fake_apps[4].hides == 0 && fake_apps[4].unhides == 0,
               true);
    hide_check("the engine never touched the user's hidden apps", ok,
               fake_apps[1].hides + fake_apps[1].unhides + fake_apps[5].hides + fake_apps[5].unhides == 0, true);
    /* 10.9's hide answers NO even when the app hides (observed on 10.9.5) */
    hide_check("an app whose hide answered NO was hidden, so is recorded and shown", ok,
               fake_apps[6].hides == 1 && fake_apps[6].unhides == 1 && !fake_apps[6].hidden, true);
    unsetenv("CU_MAVERICKS_HOST");
}

/* With no host, an app the engine hid is counted, and so shown again at
   idle, though isHidden still says it shows. */
static void check_hide_lazy(void)
{
    static const char *const keep[] = { "test.granted" };
    cu_error err = { { 0 } };
    size_t count = 0;
    bool ok;
    fake_apps_reset();
    setenv("CU_MAVERICKS_HOST", "none", 1);
    backend_find_hosts();
    lazy_hide = true;
    ok = cu_hide_apps(keep, 1, true, NULL, 0, &count, &err);
    lazy_hide = false;
    hide_check("the three apps the engine hid are counted before isHidden changes", ok, count == 3, true);
    hide_check("they were hidden", ok, fake_apps[0].hides == 1 && fake_apps[3].hides == 1, true);
    fake_apps[0].hidden = fake_apps[3].hidden = true;   /* the run loop ran */
    ok = cu_unhide_apps(&err);
    hide_check("and both are shown again", ok, fake_apps[0].unhides == 1 && fake_apps[3].unhides == 1, true);
    unsetenv("CU_MAVERICKS_HOST");
}

/* An app the engine hid and that is granted since is shown at the next
   cu_hide_apps, and is not the engine's to show again. */
static void check_show_granted(void)
{
    static const char *const before[] = { "test.granted" };
    static const char *const after[] = { "test.granted", "test.other" };
    cu_error err = { { 0 } };
    size_t count = 0;
    bool ok;
    fake_apps_reset();
    setenv("CU_MAVERICKS_HOST", "none", 1);
    backend_find_hosts();
    ok = cu_hide_apps(before, 1, true, NULL, 0, &count, &err);
    hide_check("the ungranted app is hidden", ok, fake_apps[3].hidden, true);
    ok = cu_hide_apps(after, 2, true, NULL, 0, &count, &err);
    hide_check("once granted it is shown at the next call", ok, !fake_apps[3].hidden && fake_apps[3].unhides == 1,
               true);
    hide_check("and no longer counted", ok, count == 2, true);
    ok = cu_unhide_apps(&err);
    hide_check("the unhide leaves it to the session", ok, fake_apps[3].unhides == 1, true);
    unsetenv("CU_MAVERICKS_HOST");
}

/* Two instances of one app (test.twin, pids 107 and 108) are both hidden,
   counted as one app, and both shown again; with one the user had hidden,
   only the other is the engine's. */
static void check_hide_twins(void)
{
    static const char *const keep[] = { "test.granted" };
    cu_error err = { { 0 } };
    size_t count = 0;
    bool ok;
    fake_apps_reset();
    setenv("CU_MAVERICKS_HOST", "none", 1);
    backend_find_hosts();
    fake_apps[7].running = fake_apps[8].running = true;
    ok = cu_hide_apps(keep, 1, true, NULL, 0, &count, &err);
    hide_check("both instances of one app are hidden", ok, fake_apps[7].hidden && fake_apps[8].hidden, true);
    hide_check("and counted as one app, beside the other two", ok, count == 4, true);
    ok = cu_unhide_apps(&err);
    hide_check("both instances are shown again", ok, fake_apps[7].unhides == 1 && fake_apps[8].unhides == 1, true);
    fake_apps_reset();
    fake_apps[7].running = fake_apps[8].running = true;
    fake_apps[8].hidden = true;   /* the user hid this one */
    ok = cu_hide_apps(keep, 1, true, NULL, 0, &count, &err);
    hide_check("the showing instance is hidden", ok, fake_apps[7].hidden && fake_apps[7].hides == 1, true);
    ok = cu_unhide_apps(&err);
    hide_check("the instance the user hid is never touched", ok,
               fake_apps[8].hidden && fake_apps[8].hides == 0 && fake_apps[8].unhides == 0, true);
    hide_check("the engine's instance shows again", ok, !fake_apps[7].hidden, true);
    unsetenv("CU_MAVERICKS_HOST");
}

/* The count is of apps still hidden: not one that quit since, nor one the
   person showed again that shows no window (so it is not hidden again);
   one that quit is forgotten, and not shown at the unhide. */
static void check_hide_count(void)
{
    static const char *const keep[] = { "test.granted" };
    cu_error err = { { 0 } };
    size_t count = 0;
    bool ok;
    fake_apps_reset();
    setenv("CU_MAVERICKS_HOST", "none", 1);
    backend_find_hosts();
    ok = cu_hide_apps(keep, 1, true, NULL, 0, &count, &err);
    hide_check("three apps hidden", ok, count == 3, true);
    ok = cu_hide_apps(keep, 1, true, NULL, 0, &count, &err);
    hide_check("still three at the next call", ok, count == 3, true);
    fake_apps[3].running = false;   /* test.other quits */
    fake_apps[0].hidden = false;    /* test.engine-hid is shown by hand, with no window */
    fake_apps[0].windowless = true;
    ok = cu_hide_apps(keep, 1, true, NULL, 0, &count, &err);
    hide_check("only the app whose hide said NO counts, not the app that quit nor the windowless shown one", ok, count == 1, true);
    fake_apps[3].running = true;    /* a new instance at the same pid */
    fake_apps[3].hidden = true;
    ok = cu_unhide_apps(&err);
    hide_check("the app that quit was forgotten, so its pid's new app is not shown", ok,
               fake_apps[3].hidden && fake_apps[3].unhides == 0, true);
    unsetenv("CU_MAVERICKS_HOST");
}

/* With a window list given (the core's), the hide takes the apps from it
   and not from the window server: only hideable windows with a bundle id
   count. */
static void check_hide_given(void)
{
    static const char *const keep[] = { "test.granted" };
    cu_window w[3];
    cu_error err = { { 0 } };
    size_t count = 0;
    bool ok;
    memset(w, 0, sizeof w);
    w[0].bundle_id = (char *)"test.other";
    w[0].hideable = true;
    w[1].bundle_id = (char *)"test.engine-hid";
    w[1].hideable = false;
    w[2].bundle_id = NULL;
    w[2].hideable = true;
    fake_apps_reset();
    setenv("CU_MAVERICKS_HOST", "none", 1);
    backend_find_hosts();
    ok = cu_hide_apps(keep, 1, true, w, 3, &count, &err);
    hide_check("the listed hideable app is hidden", ok, fake_apps[3].hidden, true);
    hide_check("an app whose window is not hideable is left", ok, !fake_apps[0].hidden && fake_apps[0].hides == 0,
               true);
    hide_check("the count is the one app", ok, count == 1, true);
    (void)cu_unhide_apps(&err);
    unsetenv("CU_MAVERICKS_HOST");
}

/* Each app's tier and warnings, as the spec's categories give them. */
static void check_tiers(void)
{
    static const struct {
        const char *bundle_id;
        cu_tier tier;
        unsigned warnings;
    } cases[] = {
        { "dev.mavergreen.iterm2.app", CU_TIER_CLICK, CU_WARN_COMMANDS },
        { "dev.mavergreen.wezterm", CU_TIER_CLICK, CU_WARN_COMMANDS },
        { "dev.mavergreen.alacritty", CU_TIER_CLICK, CU_WARN_COMMANDS },
        { "com.apple.Terminal", CU_TIER_CLICK, CU_WARN_COMMANDS },
        { "com.googlecode.iterm2", CU_TIER_CLICK, CU_WARN_COMMANDS },
        { "com.github.wez.wezterm", CU_TIER_CLICK, CU_WARN_COMMANDS },
        { "org.alacritty", CU_TIER_CLICK, CU_WARN_COMMANDS },
        { "com.apple.dt.Xcode", CU_TIER_CLICK, CU_WARN_COMMANDS },
        { "com.apple.Safari", CU_TIER_VIEW, 0 },
        { "com.apple.TextEdit", CU_TIER_FULL, 0 },
        { "com.apple.finder", CU_TIER_FULL, CU_WARN_FILES },
        { "com.apple.systempreferences", CU_TIER_FULL, CU_WARN_SETTINGS },
    };
    static const char *const names[] = { "view", "click", "full" };
    cu_error err = { { 0 } };
    cu_tier tier;
    unsigned warnings;
    size_t i;
    for (i = 0; i < sizeof cases / sizeof *cases; i++) {
        bool ok = cu_app_tier(cases[i].bundle_id, &tier, &warnings, &err);
        checks++;
        if (!ok) {
            failures++;
            fprintf(stderr, "FAIL tier: %s: the call failed: %s\n", cases[i].bundle_id, err.text);
        } else if (tier != cases[i].tier || warnings != cases[i].warnings) {
            failures++;
            fprintf(stderr, "FAIL tier: %s: got %s with warnings %u, want %s with warnings %u\n",
                    cases[i].bundle_id, names[tier], warnings, names[cases[i].tier], cases[i].warnings);
        }
    }
}

/* cu_owner_at_point's rule (keys_window_owner) and its menu-bar test. */
static void check_owner_rule(void)
{
    static const struct {
        int64_t layer;
        bool server;
        const char *bundle;
        bool in_bar;
        keys_owner want;
    } cases[] = {
        { 24, true, NULL, true, OWNER_FRONTMOST },              /* the menu bar */
        { 101, true, NULL, false, OWNER_FRONTMOST },            /* a menu the window server draws */
        { -2147483626, true, NULL, false, OWNER_FINDER },       /* the desktop */
        { 0, true, NULL, false, OWNER_UNKNOWN },
        { 24, false, NULL, true, OWNER_UNKNOWN },               /* not an app, not the window server */
        { -2147483626, false, NULL, false, OWNER_UNKNOWN },
        { 25, false, "com.apple.systemuiserver", true, OWNER_FINDER },
        { 19, false, "com.apple.dock", false, OWNER_FINDER },
        { 0, false, "com.apple.notificationcenterui", false, OWNER_FINDER },
        { 25, false, "com.example.Purser", true, OWNER_FINDER }, /* a menu extra */
        { 25, false, "com.example.Hud", false, OWNER_APP },     /* status level, off the menu bar */
        { 101, false, "com.apple.TextEdit", false, OWNER_APP }, /* the app's own menu */
        { 0, false, "com.apple.TextEdit", false, OWNER_APP },
        { 0, false, "", false, OWNER_APP },
    };
    static const keys_rect displays[] = { { 0, 0, 1440, 900 }, { 1440, -200, 1920, 1080 } };
    static const struct {
        keys_rect w;
        bool want;
    } bars[] = {
        { { 1300, 0, 24, 22 }, true },
        { { 1500, -200, 30, 22 }, true },      /* the second display's menu bar */
        { { 1300, 0, 24, 23 }, false },        /* taller than the bar */
        { { 1300, 1, 24, 22 }, false },
        { { 600, 300, 200, 100 }, false },
        { { 1430, 0, 24, 22 }, false },        /* across two displays */
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof *cases; i++) {
        keys_owner got = keys_window_owner(cases[i].layer, cases[i].server, cases[i].bundle, cases[i].in_bar);
        checks++;
        if (got != cases[i].want) {
            failures++;
            fprintf(stderr, "FAIL owner rule %lu: got %d, want %d\n", (unsigned long)i, (int)got, (int)cases[i].want);
        }
    }
    for (i = 0; i < sizeof bars / sizeof *bars; i++) {
        checks++;
        if (keys_in_menu_bar(&bars[i].w, displays, 2, 22) != bars[i].want) {
            failures++;
            fprintf(stderr, "FAIL in menu bar %lu: want %d\n", (unsigned long)i, (int)bars[i].want);
        }
    }
}

/* cu_hide_apps' window rule (keys_window_hideable), which cu_window's
   hideable and the approval prompt's hidden count share. */
static void check_hideable_rule(void)
{
    static const struct {
        int64_t layer;
        double alpha;
        bool own;
        const char *bundle;
        bool want;
    } cases[] = {
        { 0, 1.0, false, "com.apple.TextEdit", true },
        { 3, 1.0, false, "com.example.Palette", true },        /* a floating window */
        { 23, 1.0, false, "com.example.Hud", true },           /* just below the menu bar */
        { 24, 1.0, false, "com.example.Hud", false },          /* the menu bar's level */
        { 25, 1.0, false, "com.example.Purser", false },       /* a status item */
        { -1, 1.0, false, "com.example.Below", false },
        { 0, 0.0, false, "com.apple.TextEdit", false },        /* invisible */
        { 0, 1.0, true, "dev.mavergreen.computer-use", false },/* this process's panel */
        { 0, 1.0, false, NULL, false },                        /* not an app */
        { 0, 1.0, false, "", false },                          /* an app with no bundle id */
        { 20, 1.0, false, "com.apple.dock", false },
        { 0, 1.0, false, "com.apple.systemuiserver", false },
        { 0, 1.0, false, "com.apple.Spotlight", false },
        { 0, 1.0, false, "com.apple.notificationcenterui", false },
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof *cases; i++) {
        checks++;
        if (keys_window_hideable(cases[i].layer, cases[i].alpha, cases[i].own, cases[i].bundle) != cases[i].want) {
            failures++;
            fprintf(stderr, "FAIL hideable rule %lu: want %d\n", (unsigned long)i, (int)cases[i].want);
        }
    }
}

/* The screenshot's mask rule (keys_window_masked): the windows that
   survive a hide and belong to no kept app are covered in gray. */
static void check_masked_rule(void)
{
    static const char *const keep[] = { "com.apple.TextEdit", "com.apple.Stickies" };
    static const struct {
        int64_t layer;
        double alpha;
        bool own, window_server;
        const char *bundle;
        bool want;
    } cases[] = {
        { 0, 1.0, false, false, "com.apple.TextEdit", false },   /* kept */
        { 3, 1.0, false, false, "com.apple.Stickies", false },   /* kept, floating */
        { 0, 1.0, false, false, "com.apple.Safari", true },      /* not kept */
        { 23, 1.0, false, false, "com.example.Hud", true },      /* just below the menu bar */
        { 0, 1.0, false, false, NULL, true },                    /* not an app: a Tk or Java window */
        { 0, 1.0, false, false, "", true },                      /* an app with no bundle id */
        { 24, 1.0, false, false, "com.example.Hud", false },     /* the menu bar's level */
        { 25, 1.0, false, false, "com.example.Purser", false },  /* a status item */
        { -1, 1.0, false, false, "com.example.Below", false },   /* the desktop */
        { 0, 0.0, false, false, "com.apple.Safari", false },     /* invisible */
        { 0, 1.0, true, false, "dev.mavergreen.computer-use", false }, /* this process's panel */
        { 0, 1.0, false, true, NULL, false },                    /* the window server's own */
        { 20, 1.0, false, false, "com.apple.dock", false },
        { 0, 1.0, false, false, "com.apple.systemuiserver", false },
        { 0, 1.0, false, false, "com.apple.Spotlight", false },
        { 0, 1.0, false, false, "com.apple.notificationcenterui", false },
    };
    size_t i;
    for (i = 0; i < sizeof cases / sizeof *cases; i++) {
        checks++;
        if (keys_window_masked(cases[i].layer, cases[i].alpha, cases[i].own, cases[i].window_server,
                               cases[i].bundle, keep, 2) != cases[i].want) {
            failures++;
            fprintf(stderr, "FAIL masked rule %lu: want %d\n", (unsigned long)i, (int)cases[i].want);
        }
    }
}

static uint64_t want_uint(yyjson_val *want) { return yyjson_get_uint(yyjson_obj_get(want, "ok")); }

static void check_parse_modifiers(yyjson_val *cases)
{
    yyjson_arr_iter it;
    yyjson_val *c;
    yyjson_arr_iter_init(cases, &it);
    while ((c = yyjson_arr_iter_next(&it)) != NULL) {
        yyjson_val *in = yyjson_arr_get(c, 0), *want = yyjson_arr_get(c, 1);
        cu_error err = { { 0 } };
        uint64_t mods = 0;
        bool ok = cu_parse_modifiers(yyjson_get_str(in), yyjson_get_len(in), &mods, &err);
        judge("parse_modifiers", in, want, ok, ok && mods == want_uint(want), &err);
    }
}

static void check_parse_combo(yyjson_val *cases)
{
    yyjson_arr_iter it;
    yyjson_val *c;
    yyjson_arr_iter_init(cases, &it);
    while ((c = yyjson_arr_iter_next(&it)) != NULL) {
        yyjson_val *in = yyjson_arr_get(c, 0), *want = yyjson_arr_get(c, 1);
        yyjson_val *r = yyjson_obj_get(want, "ok");
        cu_error err = { { 0 } };
        uint64_t mods = 0;
        int code = 0;
        char *fallback = NULL;
        size_t fallback_len = 0;
        bool ok = keys_parse_combo(yyjson_get_str(in), yyjson_get_len(in), &mods, &code, &fallback,
                                   &fallback_len, &err);
        bool same = false;
        if (ok && r) {
            yyjson_val *wcode = yyjson_arr_get(r, 1), *wfall = yyjson_arr_get(r, 2);
            same = mods == yyjson_get_uint(yyjson_arr_get(r, 0)) &&
                   (yyjson_is_null(wcode) ? code == -1 : code == (int)yyjson_get_int(wcode)) &&
                   (yyjson_is_null(wfall)
                        ? fallback == NULL
                        : fallback && fallback_len == yyjson_get_len(wfall) &&
                              memcmp(fallback, yyjson_get_str(wfall), fallback_len) == 0);
        }
        judge("parse_combo", in, want, ok, same, &err);
        free(fallback);
    }
}

static size_t utf8_one(const char *s, uint32_t *cp)
{
    const unsigned char *u = (const unsigned char *)s;
    if (u[0] < 0x80) { *cp = u[0]; return 1; }
    if (u[0] < 0xE0) { *cp = ((uint32_t)(u[0] & 0x1F) << 6) | (u[1] & 0x3F); return 2; }
    if (u[0] < 0xF0) { *cp = ((uint32_t)(u[0] & 0x0F) << 12) | ((uint32_t)(u[1] & 0x3F) << 6) | (u[2] & 0x3F); return 3; }
    *cp = ((uint32_t)(u[0] & 0x07) << 18) | ((uint32_t)(u[1] & 0x3F) << 12) | ((uint32_t)(u[2] & 0x3F) << 6) |
          (u[3] & 0x3F);
    return 4;
}

static void check_char_to_key(yyjson_val *table)
{
    static int want_code[0x110000];
    static uint64_t want_mods[0x110000];
    yyjson_arr_iter it;
    yyjson_val *row;
    uint32_t u;
    for (u = 0; u < 0x110000; u++) want_code[u] = -1;
    yyjson_arr_iter_init(table, &it);
    while ((row = yyjson_arr_iter_next(&it)) != NULL) {
        yyjson_val *v = yyjson_arr_get(row, 1);
        utf8_one(yyjson_get_str(yyjson_arr_get(row, 0)), &u);
        want_code[u] = (int)yyjson_get_int(yyjson_arr_get(v, 0));
        want_mods[u] = yyjson_get_uint(yyjson_arr_get(v, 1));
    }
    for (u = 0; u < 0x110000; u++) {
        int code = -1;
        uint64_t mods = 0;
        bool found = keys_char_to_key(u, &code, &mods);
        checks++;
        if (found != (want_code[u] >= 0) || (found && (code != want_code[u] || mods != want_mods[u]))) {
            failures++;
            fprintf(stderr, "backend-logic: char_to_key(U+%04X): got %d %d %llu, want %d %llu\n", (unsigned)u,
                    found, code, (unsigned long long)mods, want_code[u], (unsigned long long)want_mods[u]);
        }
    }
}

static void check_scroll_amount(yyjson_val *cases)
{
    static const char *const names[] = { "up", "down", "left", "right" };
    static const cu_scroll_dir dirs[] = { CU_SCROLL_UP, CU_SCROLL_DOWN, CU_SCROLL_LEFT, CU_SCROLL_RIGHT };
    yyjson_arr_iter it;
    yyjson_val *c;
    yyjson_arr_iter_init(cases, &it);
    while ((c = yyjson_arr_iter_next(&it)) != NULL) {
        yyjson_val *in = yyjson_arr_get(c, 0), *want = yyjson_arr_get(c, 1);
        int64_t amount = yyjson_get_sint(yyjson_arr_get(in, 1));
        int64_t negated = amount == INT64_MIN ? 0 : -amount;   /* compared only when the call succeeds */
        cu_error err = { { 0 } };
        int32_t dy = 0, dx = 0, wy = 0, wx = 0;
        size_t i;
        bool ok;
        for (i = 0; i < 4; i++)
            if (strcmp(yyjson_get_str(yyjson_arr_get(in, 0)), names[i]) == 0) break;
        if (i == 4) {
            fail("scroll_deltas", in, "the table names no such direction");
            continue;
        }
        ok = keys_scroll_deltas(dirs[i], amount, &dy, &dx, &err);
        /* up and left scroll by the amount, down and right by its negation */
        if (i == 0) wy = (int32_t)amount;
        else if (i == 1) wy = (int32_t)negated;
        else if (i == 2) wx = (int32_t)amount;
        else wx = (int32_t)negated;
        judge("scroll_deltas", in, want, ok, ok && dy == wy && dx == wx, &err);
    }
}

static void check_repeat(yyjson_val *cases)
{
    yyjson_arr_iter it;
    yyjson_val *c;
    yyjson_arr_iter_init(cases, &it);
    while ((c = yyjson_arr_iter_next(&it)) != NULL) {
        yyjson_val *in = yyjson_arr_get(c, 0), *want = yyjson_arr_get(c, 1);
        cu_error err = { { 0 } };
        int count = 0;
        bool ok = keys_repeat_count((int)yyjson_get_sint(in), &count, &err);
        judge("repeat_count", in, want, ok, ok && (uint64_t)count == want_uint(want), &err);
    }
}

static void check_button_centers(void)
{
    cu_shot shot = { .width = 800, .height = 400, .display_width = 1600, .display_height = 800,
                     .origin_x = -1600, .origin_y = 100 };
    cu_shot_button button;
    cu_point hit;
    checks++;
    if (!keys_button_center(&shot, (keys_rect){ -900, 470, 200, 60 }, &button, &hit) ||
        button.x != 400 || button.y != 200 || hit.x != -800 || hit.y != 500 ||
        keys_button_center(&shot, (keys_rect){ -1, 100, 2, 30 }, &button, &hit) ||
        keys_button_center(&shot, (keys_rect){ -1599, 100, 1, 30 }, &button, &hit) ||
        keys_button_center(&shot, (keys_rect){ -500, 200, 0, 30 }, &button, &hit)) {
        fprintf(stderr, "backend-logic: button center failed to round-trip\n");
        failures++;
    }
}

int main(int argc, char **argv)
{
    yyjson_read_err rerr;
    yyjson_doc *doc;
    yyjson_val *want;
    static const char *const sections[] = { "parse_modifiers", "parse_combo", "char_to_key", "scroll_amount",
                                            "repeat" };
    size_t i;
    if (argc != 2) {
        fprintf(stderr, "usage: logic_test logic-expected.json\n");
        return 2;
    }
    doc = yyjson_read_file(argv[1], 0, NULL, &rerr);
    if (!doc) {
        fprintf(stderr, "backend-logic: %s does not parse: %s at %lu\n", argv[1], rerr.msg,
                (unsigned long)rerr.pos);
        return 2;
    }
    want = yyjson_doc_get_root(doc);
    for (i = 0; i < sizeof sections / sizeof *sections; i++) {
        if (!yyjson_is_arr(yyjson_obj_get(want, sections[i]))) {
            fprintf(stderr, "backend-logic: %s has no %s table\n", argv[1], sections[i]);
            return 2;
        }
    }
    if (yyjson_obj_size(want) != sizeof sections / sizeof *sections) {
        fprintf(stderr, "backend-logic: %s has a table this test does not check\n", argv[1]);
        return 2;
    }
    check_parse_modifiers(yyjson_obj_get(want, "parse_modifiers"));
    check_parse_combo(yyjson_obj_get(want, "parse_combo"));
    check_char_to_key(yyjson_obj_get(want, "char_to_key"));
    check_scroll_amount(yyjson_obj_get(want, "scroll_amount"));
    check_repeat(yyjson_obj_get(want, "repeat"));
    check_events();
    check_hide();
    check_hide_others();
    check_hide_lazy();
    check_show_granted();
    check_hide_twins();
    check_hide_count();
    check_hide_given();
    check_tiers();
    check_owner_rule();
    check_hideable_rule();
    check_masked_rule();
    check_button_centers();
    yyjson_doc_free(doc);
    if (failures) {
        fprintf(stderr, "backend-logic: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("backend-logic: %d checks passed\n", checks);
    return 0;
}
