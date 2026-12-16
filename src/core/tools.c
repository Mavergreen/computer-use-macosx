/* The tools: their descriptions and schemas for tools/list, the guards,
   and the tools that need no screen coordinates. */

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../backend.h"
#include "../sys.h"
#include "approval.h"
#include "args.h"
#include "grants.h"
#include "text.h"
#include "tools.h"

#define EM_DASH "\xe2\x80\x94"

/* ---- JSON as text inside a result ------------------------------------------
   request_access and list_granted_applications answer with JSON in their
   text, laid out as clients have always seen it: ", " and ": " between
   items, ASCII only, and floats in their shortest form ("1e+16"). */

void json_string(text *t, const char *s, size_t n)
{
    size_t i = 0;
    text_put(t, "\"", 1);
    while (i < n) {
        unsigned c = utf8_next(s, n, &i);
        switch (c) {
        case '"': text_puts(t, "\\\""); break;
        case '\\': text_puts(t, "\\\\"); break;
        case '\n': text_puts(t, "\\n"); break;
        case '\r': text_puts(t, "\\r"); break;
        case '\t': text_puts(t, "\\t"); break;
        case '\b': text_puts(t, "\\b"); break;
        case '\f': text_puts(t, "\\f"); break;
        default:
            if (c >= 0x20 && c < 0x7F) {
                char ch = (char)c;
                text_put(t, &ch, 1);
            } else if (c >= 0x10000) {
                c -= 0x10000;
                text_putf(t, "\\u%04x\\u%04x", 0xD800 + (c >> 10), 0xDC00 + (c & 0x3FF));
            } else {
                text_putf(t, "\\u%04x", c);
            }
        }
    }
    text_put(t, "\"", 1);
}

/* Values nested deeper than TEXT_MAX_DEPTH are refused rather than written,
   so that the recursion stays well inside the stack. */
bool json_value(text *t, yyjson_val *v, int depth)
{
    yyjson_val *item, *key;
    yyjson_arr_iter ai;
    yyjson_obj_iter oi;
    bool first = true;
    if (depth > TEXT_MAX_DEPTH) return false;
    switch (yyjson_get_type(v)) {
    case YYJSON_TYPE_NULL: text_puts(t, "null"); break;
    case YYJSON_TYPE_BOOL: text_puts(t, yyjson_get_bool(v) ? "true" : "false"); break;
    case YYJSON_TYPE_NUM:
        if (yyjson_is_uint(v)) text_putf(t, "%llu", (unsigned long long)yyjson_get_uint(v));
        else if (yyjson_is_sint(v)) text_putf(t, "%lld", (long long)yyjson_get_sint(v));
        else text_float(t, yyjson_get_real(v), 0, 16, "Infinity", "NaN");
        break;
    case YYJSON_TYPE_RAW:   /* an integer beyond 64 bits, or a float beyond a double */
        if (strpbrk(yyjson_get_raw(v), ".eEnNiI")) text_float(t, strtod(yyjson_get_raw(v), NULL), 0, 16, "Infinity", "NaN");
        else text_puts(t, yyjson_get_raw(v));
        break;
    case YYJSON_TYPE_STR: json_string(t, yyjson_get_str(v), yyjson_get_len(v)); break;
    case YYJSON_TYPE_ARR:
        text_put(t, "[", 1);
        yyjson_arr_iter_init(v, &ai);
        while ((item = yyjson_arr_iter_next(&ai)) != NULL) {
            if (!first) text_puts(t, ", ");
            first = false;
            if (!json_value(t, item, depth + 1)) return false;
        }
        text_put(t, "]", 1);
        break;
    case YYJSON_TYPE_OBJ:
        text_put(t, "{", 1);
        yyjson_obj_iter_init(v, &oi);
        while ((key = yyjson_obj_iter_next(&oi)) != NULL) {
            if (!first) text_puts(t, ", ");
            first = false;
            json_value(t, key, depth + 1);
            text_puts(t, ": ");
            if (!json_value(t, yyjson_obj_iter_get_val(key), depth + 1)) return false;
        }
        text_put(t, "}", 1);
        break;
    default: text_puts(t, "null"); break;
    }
    return true;
}

/* ---- Replies -------------------------------------------------------------- */

void out_text_n(tool_out *out, const char *s, size_t n)
{
    yyjson_mut_val *item = yyjson_mut_obj(out->doc);
    yyjson_mut_obj_add_str(out->doc, item, "type", "text");
    yyjson_mut_obj_add_strncpy(out->doc, item, "text", s, n);
    yyjson_mut_arr_append(out->content, item);
}

void out_text(tool_out *out, const char *s) { out_text_n(out, s, strlen(s)); }

void out_image(tool_out *out, const char *base64)
{
    yyjson_mut_val *item = yyjson_mut_obj(out->doc);
    yyjson_mut_obj_add_str(out->doc, item, "type", "image");
    yyjson_mut_obj_add_strcpy(out->doc, item, "data", base64);
    yyjson_mut_obj_add_str(out->doc, item, "mimeType", "image/jpeg");
    yyjson_mut_arr_append(out->content, item);
}

void out_error_n(tool_out *out, const char *s, size_t n)
{
    out_text_n(out, s, n);
    out->is_error = true;
}

void out_error(tool_out *out, const char *fmt, ...)
{
    text t = { NULL, 0, 0 };
    va_list ap;
    va_start(ap, fmt);
    text_vputf(&t, fmt, ap);
    va_end(ap);
    out_error_n(out, t.s ? t.s : "", t.n);
    free(t.s);
}

/* ---- The host terminal -----------------------------------------------------
   The core hides the hosts before acting, and refuses to act when one is in
   front or under the pointer (tools.h). */

bool hosts_refresh(cu_error *err)
{
    if (g_session.hosts_fresh) return true;
    if (!cu_hosts(&g_session.hosts, &g_session.nhosts, &g_session.host_reason, err)) return false;
    g_session.hosts_fresh = true;
    return true;
}

/* The hosts for a guard, asked for once per tool call. With none, the
   notice is due, unless a reply has given it. */
static bool guarded_hosts(size_t *n, cu_error *err)
{
    if (!hosts_refresh(err)) return false;
    g_session.guarded = true;
    *n = g_session.nhosts;
    if (!*n && g_session.host_reason && !g_session.notice_given) g_session.notice_due = true;
    return true;
}

char *host_notice(void)
{
    text t = { NULL, 0, 0 };
    if (g_session.nhosts || !g_session.host_reason) return NULL;
    if (grants_off())
        text_putf(&t, "No host app was found (%s), so nothing is hidden or guarded.", g_session.host_reason);
    else
        text_putf(&t, "No host app was found (%s), so the app running this session is not hidden or guarded.",
                  g_session.host_reason);
    return t.s;
}

/* The bundle ids joined as cu_host_display_name joins names. */
static char *joined_hosts(void)
{
    text t = { NULL, 0, 0 };
    size_t i, n = g_session.nhosts;
    text_put(&t, "", 0);
    for (i = 0; i < n; i++) {
        if (i) text_puts(&t, i + 1 == n ? " and " : ", ");
        text_puts(&t, g_session.hosts[i]);
    }
    return t.s;
}

bool host_name(char **name, cu_error *err)
{
    if (!cu_host_display_name(name, err)) return false;
    if (!**name) {
        free(*name);
        *name = joined_hosts();
    }
    return true;
}

/* The name for people of the running app with this bundle id, or the
   bundle id; malloc'd. */
static bool app_name(const char *bundle_id, char **name, cu_error *err)
{
    cu_app *apps;
    size_t n, i;
    const char *found = bundle_id;
    if (!cu_list_running_applications(&apps, &n, err)) return false;
    for (i = 0; i < n; i++)
        if (strcmp(apps[i].bundle_id, bundle_id) == 0 && *apps[i].localized_name) {
            found = apps[i].localized_name;
            break;
        }
    *name = malloc(strlen(found) + 1);
    if (!*name) abort();
    strcpy(*name, found);
    for (i = 0; i < n; i++) {
        free(apps[i].bundle_id);
        free(apps[i].localized_name);
    }
    free(apps);
    return true;
}

bool still_going(cu_error *err)
{
    if (!sys_stopping()) return true;
    cu_error_set(err, "a stop signal arrived");
    return false;
}

/* Whether bundle_id is one of the hosts cu_hosts last answered. */
static bool is_host(const char *bundle_id)
{
    size_t i;
    for (i = 0; i < g_session.nhosts; i++)
        if (strcmp(bundle_id, g_session.hosts[i]) == 0) return true;
    return false;
}

/* Whether the app's grant allows this kind of input; when not, *state and
   *tier say why. */
static bool grant_allows(const char *bundle_id, act_kind kind, grant_state *state, cu_tier *tier)
{
    *tier = CU_TIER_VIEW;
    *state = *bundle_id ? grants_get(bundle_id, tier) : GRANT_UNDECIDED;
    if (*state != GRANT_GRANTED) return false;
    return *tier == CU_TIER_FULL || (*tier == CU_TIER_CLICK && kind == ACT_POINTER);
}

/* The refusal for an app grant_allows turned down, naming it as name says
   (malloc'd, freed here): the spec's three sentences. A denial that lasts
   (the person's, or CU_MAVERICKS_DENY's) says so, since request_access
   will not ask again. When the app is in front (in_front), the refusal
   also says that a screenshot hides it, as it hides every app not
   granted. An app the server cannot identify is refused by the callers,
   with their own words. */
static void refuse_app(tool_out *out, char *name, const char *bundle_id, grant_state state, cu_tier tier,
                       bool in_front)
{
    const char *why = state == GRANT_DENIED ? grants_reason(bundle_id) : NULL;
    if (state == GRANT_DENIED)
        out_error(out, "%s was denied for this session%s%s.", name,
                  why && strcmp(why, GRANTS_DENY_LIST_REASON) == 0 ? " by CU_MAVERICKS_DENY" : "",
                  in_front ? " " EM_DASH " take a screenshot to hide it" : "");
    else if (state != GRANT_GRANTED)
        out_error(out, "%s is not granted for this session " EM_DASH " call request_access%s.", name,
                  in_front ? ", or take a screenshot to hide it" : "");
    else if (tier == CU_TIER_VIEW)
        out_error(out, "%s is granted view-only " EM_DASH " clicking and typing are refused.", name);
    else
        out_error(out, "%s is granted click-only " EM_DASH " typing and key presses are refused.", name);
    free(name);
}

/* "\"Name\"" for the running app with this bundle id; malloc'd. */
static bool quoted_app_name(const char *bundle_id, char **quoted, cu_error *err)
{
    char *name;
    text t = { NULL, 0, 0 };
    if (!app_name(bundle_id, &name, err)) return false;
    text_putf(&t, "\"%s\"", name);
    free(name);
    *quoted = t.s;
    return true;
}

bool app_focus_blocked(act_kind kind, tool_out *out, bool *blocked, cu_error *err)
{
    char *front, *name;
    size_t n;
    bool named;
    grant_state state;
    cu_tier tier;
    *blocked = false;
    if (!still_going(err)) return false;
    if (!guarded_hosts(&n, err)) return false;
    if (!n && grants_off()) return true;
    if (!cu_frontmost_bundle(&front, err)) return false;
    if (n && is_host(front)) {
        *blocked = true;
        /* With one host, its name is the hosts' name. */
        named = n == 1 ? host_name(&name, err) : app_name(front, &name, err);
        free(front);
        if (!named) return false;
        out_error(out, "\"%s\" is not in the allowed applications and is currently in front. "
                       "It is the terminal hosting this client session, so this input would be "
                       "delivered to the client session itself. Bring your target application to "
                       "the front first (e.g. with open_application), then retry.", name);
        free(name);
        return true;
    }
    /* An unknown frontmost app ("") is never granted: refused. */
    if (grants_off() || grant_allows(front, kind, &state, &tier)) {
        free(front);
        return true;
    }
    *blocked = true;
    if (!*front) {
        /* Nothing names it, so no one can approve it, and a hide, which
           goes by bundle id, cannot take it away. */
        free(front);
        out_error(out, "An app this server cannot identify is in front; it cannot be approved, so input is "
                       "refused. Bring a granted app to the front (e.g. with open_application), or turn "
                       "approvals off (CU_MAVERICKS_APPROVALS=off).");
        return true;
    }
    named = quoted_app_name(front, &name, err);
    if (named) refuse_app(out, name, front, state, tier, true);
    free(front);
    return named;
}

bool app_point_blocked(const char *action, double x, double y, tool_out *out, bool *blocked, cu_error *err)
{
    char *owner, *name;
    size_t n;
    bool named;
    grant_state state;
    cu_tier tier;
    *blocked = false;
    if (!still_going(err)) return false;
    if (!guarded_hosts(&n, err)) return false;
    if (!n && grants_off()) return true;
    if (!cu_owner_at_point(x, y, &owner, err)) return false;
    /* The hosts were hidden just before (app_guard_input), so one is here
       only when it came back in between: a backstop for that race, in
       Python's words. With approvals on, the grant check below is what
       keeps input off an app not granted, the hosts included. */
    if (n && is_host(owner)) {
        free(owner);
        *blocked = true;
        if (!host_name(&name, err)) return false;
        out_error(out, "%s at these coordinates would land on \"%s\", which is not in the allowed "
                       "applications " EM_DASH " it is the terminal hosting this client session, "
                       "auto-hidden in screenshots but still on screen at that location. To interact "
                       "with what the screenshot shows there, bring the target application forward "
                       "with open_application, take a fresh screenshot, and retry.", action, name);
        free(name);
        return true;
    }
    if (grants_off() || grant_allows(owner, ACT_POINTER, &state, &tier)) {
        free(owner);
        return true;
    }
    *blocked = true;
    if (!*owner) {
        /* Nothing that could be granted owns it: refused, never let
           through, and never approvable. */
        free(owner);
        out_error(out, "An unknown window is at these coordinates (screenshots cover it in gray); it cannot "
                       "be approved, so input is refused. Take a fresh screenshot and aim at a granted app, or "
                       "turn approvals off (CU_MAVERICKS_APPROVALS=off).");
        return true;
    }
    named = quoted_app_name(owner, &name, err);
    if (named) refuse_app(out, name, owner, state, tier, false);
    free(owner);
    return named;
}

/* Whether a window of the list is one this hide takes off the screen: a
   hideable window (the backend's rule, the one cu_hide_apps follows) of a
   host, or, with others, of any app not kept. Without others the list
   holds only the hosts' windows. *host_shown: a host's was among them. */
static bool hide_takes_off(const cu_window *w, size_t n, const char *const *keep, size_t nkeep, bool others,
                           bool *host_shown)
{
    size_t i, k;
    bool any = false;
    *host_shown = false;
    for (i = 0; i < n; i++) {
        bool kept = false;
        if (!w[i].hideable || !w[i].bundle_id) continue;
        if (!others || is_host(w[i].bundle_id)) {
            *host_shown = any = true;
            continue;
        }
        for (k = 0; k < nkeep && !kept; k++) kept = strcmp(w[i].bundle_id, keep[k]) == 0;
        if (!kept) any = true;
    }
    return any;
}

/* apps_hide; guard false leaves the call unguarded, as open_application
   is, so no no-host or approvals-off notice falls due. */
static bool hide_apps_for(bool guard, bool *appeared, size_t *others, cu_error *err)
{
    const char *const *keep;
    const cu_tier *tiers;
    cu_window *wins = NULL;
    size_t nhosts, nkeep, n = 0, i, count = 0;
    bool hide_others = !grants_off(), visible = false, host_shown = false, ok;
    cu_error ignored;
    if (appeared) *appeared = false;
    if (others) *others = 0;
    if (!still_going(err)) return false;
    if (guard ? !guarded_hosts(&nhosts, err) : !hosts_refresh(err)) return false;
    if (!guard) nhosts = g_session.nhosts;
    nkeep = grants_list(&keep, &tiers);
    /* With others, every window is asked for, and the list goes to the
       hide, which then need not ask again; without, only the hosts', and
       with neither nothing on screen is to go. */
    if (nhosts || hide_others) {
        if (cu_list_window_locations(hide_others ? NULL : g_session.hosts, hide_others ? 0 : nhosts, &wins, &n,
                                     &ignored)) {
            visible = hide_takes_off(wins, n, keep, nkeep, hide_others, &host_shown);
        } else {
            wins = NULL;
            n = 0;
            visible = true;   /* hiding twice is harmless */
            host_shown = nhosts > 0;
        }
    }
    ok = still_going(err) &&
         cu_hide_apps(keep, nkeep, hide_others, hide_others ? wins : NULL, hide_others ? n : 0, &count, err);
    for (i = 0; i < n; i++) {
        free(wins[i].bundle_id);
        free(wins[i].owner_name);
        free(wins[i].title);
    }
    free(wins);
    if (!ok) return false;
    if (count) g_session.we_hid = true;
    if (visible) sys_sleep(0.15);   /* let the window server redraw without them */
    if (appeared) *appeared = host_shown && count > 0;
    if (others) *others = count > nhosts ? count - nhosts : 0;
    return still_going(err);
}

bool apps_hide(bool *appeared, size_t *others, cu_error *err) { return hide_apps_for(true, appeared, others, err); }

bool apps_mask(cu_mask *mask)
{
    const char *const *granted;
    const char **keep;
    const cu_tier *tiers;
    size_t n, i;
    mask->keep = NULL;
    mask->nkeep = 0;
    mask->buttons = g_session.buttons;
    if (grants_off()) return false;
    n = grants_list(&granted, &tiers);
    keep = malloc((n + 1) * sizeof *keep);
    if (!keep) abort();
    /* the hosts are hidden even when granted, so a host still showing is covered too */
    for (i = 0; i < n; i++)
        if (!is_host(granted[i])) keep[mask->nkeep++] = granted[i];
    mask->keep = keep;
    return true;
}

bool app_guard_input(act_kind kind, tool_out *out, bool *blocked, cu_error *err)
{
    if (!app_focus_blocked(kind, out, blocked, err)) return false;
    if (*blocked) return true;
    return apps_hide(NULL, NULL, err);
}

bool release_held_button(cu_error *err)
{
    if (!g_session.mouse_held) return true;
    if (!still_going(err) || !cu_left_mouse_up(err)) return false;
    g_session.mouse_held = false;
    return true;
}

/* ---- The tools ------------------------------------------------------------ */

/* Answers from the grants, or asks the person (approval.h). */
static bool t_request_access(yyjson_val *args, tool_out *out, cu_error *err)
{
    return approval_request_access(args, out, err);
}

static void strip(const char **s, size_t *n);

/* A grant flag the tool needs and the session lacks (approvals off grant
   every flag): refused, naming the flag. */
static bool flag_missing(unsigned flag, const char *what, const char *name, tool_out *out)
{
    if (grants_off() || (grants_flags() & flag)) return false;
    out_error(out, "%s needs the %s grant " EM_DASH " call request_access with %s: true.", what, name, name);
    return true;
}

/* The system key combos, which need the systemKeyCombos flag: a key and the
   modifiers it must be pressed with, matched on the key's name and the
   cu_parse_modifiers mask, which may hold more modifiers than these. So on
   10.9 they cover:
     - cmd+q, quit; cmd+shift+q and cmd+alt+shift+q, log out; ctrl+cmd+q,
       lock the screen;
     - cmd+alt+escape, force quit (and cmd+alt+shift+escape);
     - cmd+tab and cmd+shift+tab, switch apps;
     - the power key with anything: alone, the shut-down dialog; with ctrl,
       ctrl+cmd, cmd+alt and ctrl+alt+cmd, the dialog, restart, sleep and
       shut down;
     - ctrl+eject, the shut-down dialog; ctrl+cmd+eject, restart;
       ctrl+alt+cmd+eject, shut down; ctrl+shift+eject, display sleep;
       cmd+alt+eject, sleep.
   The Mac backend names no power or eject key today, so those combos fail
   there anyway; they are listed so a later key table cannot open them. */
static const struct { const char *key; uint64_t mods; } SYSTEM_COMBOS[] = {
    { "q", CU_MOD_COMMAND },
    { "escape", CU_MOD_COMMAND | CU_MOD_ALT },
    { "esc", CU_MOD_COMMAND | CU_MOD_ALT },
    { "tab", CU_MOD_COMMAND },
    { "power", 0 },
    { "eject", CU_MOD_CONTROL },
    { "eject", CU_MOD_COMMAND | CU_MOD_ALT },
};

/* Whether the combo ("cmd+shift+q") is a system key combo. Its parts are
   split on "+" and stripped as the backend does, leaving out empty ones;
   the last is the key, lowercased, and what comes before it the modifiers,
   which cu_parse_modifiers reads only when the key is on the list. A combo
   the backend would refuse is not one: the press fails on its own. */
static bool system_combo(const char *combo, size_t len)
{
    const char *key = NULL, *part;
    size_t key_len = 0, key_at = 0, i = 0, j, k, part_len;
    char lower[8];
    uint64_t mods = 0;
    cu_error ignored;
    bool listed = false;
    while (i <= len) {
        for (j = i; j < len && combo[j] != '+'; j++)
            ;
        part = combo + i;
        part_len = j - i;
        strip(&part, &part_len);
        if (part_len) {
            key = part;
            key_len = part_len;
            key_at = i;
        }
        i = j + 1;
    }
    if (!key || key_len >= sizeof lower) return false;
    for (k = 0; k < key_len; k++)
        lower[k] = key[k] >= 'A' && key[k] <= 'Z' ? (char)(key[k] - 'A' + 'a') : key[k];
    lower[key_len] = 0;
    for (k = 0; k < sizeof SYSTEM_COMBOS / sizeof *SYSTEM_COMBOS; k++)
        if (strcmp(lower, SYSTEM_COMBOS[k].key) == 0) listed = true;
    if (!listed) return false;
    if (key_at && !cu_parse_modifiers(combo, key_at - 1, &mods, &ignored)) return false;
    for (k = 0; k < sizeof SYSTEM_COMBOS / sizeof *SYSTEM_COMBOS; k++)
        if (strcmp(lower, SYSTEM_COMBOS[k].key) == 0 && (mods & SYSTEM_COMBOS[k].mods) == SYSTEM_COMBOS[k].mods)
            return true;
    return false;
}

/* key and hold_key: the focus check, then the systemKeyCombos flag for a
   system combo, then the hide. */
static bool keys_guard(const char *combo, size_t len, tool_out *out, bool *blocked, cu_error *err)
{
    text t = { NULL, 0, 0 };
    if (!app_focus_blocked(ACT_KEYS, out, blocked, err)) return false;
    if (*blocked) return true;
    if (!grants_off() && !(grants_flags() & GRANT_FLAG_SYSTEM_KEYS) && system_combo(combo, len)) {
        text_puts(&t, "\"");
        text_put(&t, combo, len);
        text_puts(&t, "\" is a system key combination, which needs the systemKeyCombos grant " EM_DASH
                      " call request_access with systemKeyCombos: true.");
        out_error_n(out, t.s, t.n);
        free(t.s);
        *blocked = true;
        return true;
    }
    return apps_hide(NULL, NULL, err);
}

/* What type types: a string as it is. A list types its leading items that
   are each one character of the Basic Multilingual Plane, up to the first
   that is not, and an object types nothing; either counts as many
   characters as it has items. */
static bool t_type(yyjson_val *args, tool_out *out, cu_error *err)
{
    yyjson_val *v = arg_get(args, "text"), *item;
    yyjson_arr_iter it;
    text t = { NULL, 0, 0 };
    const char *s = NULL;
    size_t n = 0, count = 0, i;
    bool blocked = false, ok;
    char msg[64];
    if (yyjson_is_arr(v) || yyjson_is_obj(v)) {
        count = yyjson_is_arr(v) ? yyjson_arr_size(v) : yyjson_obj_size(v);
        text_put(&t, "", 0);
        if (yyjson_is_arr(v)) {
            yyjson_arr_iter_init(v, &it);
            while ((item = yyjson_arr_iter_next(&it)) != NULL) {
                if (!yyjson_is_str(item) || (n = yyjson_get_len(item)) == 0) break;
                i = 0;
                if (utf8_next(yyjson_get_str(item), n, &i) > 0xFFFF || i != n) break;
                text_put(&t, yyjson_get_str(item), n);
            }
        }
    } else if (arg_string(args, "text", &s, &n, err) == ARG_OK) {
        count = utf8_count(s, n);
        text_put(&t, s, n);
    } else {
        return false;
    }
    ok = app_guard_input(ACT_KEYS, out, &blocked, err) && (blocked || cu_type_text(t.s, t.n, err));
    free(t.s);
    if (!ok) return false;
    if (blocked) return true;
    snprintf(msg, sizeof msg, "Typed %lu grapheme(s).", (unsigned long)count);
    out_text(out, msg);
    return true;
}

#define MAX_REPEAT 1000

static bool t_key(yyjson_val *args, tool_out *out, cu_error *err)
{
    char *combo = NULL;
    size_t n = 0;
    int64_t repeat = 1;
    bool blocked = false, ok;
    /* The arguments are read in the order clients have always seen them
       named when both are wrong. */
    if (arg_int(args, "repeat", &repeat, err) == ARG_BAD) return false;
    if (arg_text(args, "text", &combo, &n, err) != ARG_OK) return false;
    if (repeat > MAX_REPEAT) {
        free(combo);
        cu_error_set(err, "repeat must be at most %d, not %lld", MAX_REPEAT, (long long)repeat);
        return false;
    }
    if (repeat < -2147483647) repeat = -2147483647;   /* anything below 1 presses once */
    ok = keys_guard(combo, n, out, &blocked, err) && (blocked || cu_key(combo, n, (int)repeat, err));
    free(combo);
    if (!ok) return false;
    if (!blocked) out_text(out, "Key pressed.");
    return true;
}

static bool t_hold_key(yyjson_val *args, tool_out *out, cu_error *err)
{
    char *combo = NULL;
    size_t n = 0;
    double seconds = 0;
    bool blocked = false, ok;
    if (arg_number(args, "duration", &seconds, err) != ARG_OK) return false;
    if (arg_text(args, "text", &combo, &n, err) != ARG_OK) return false;
    seconds = seconds > 0 ? seconds : 0;      /* and NaN is 0 */
    seconds = seconds < 100 ? seconds : 100;
    ok = keys_guard(combo, n, out, &blocked, err) && (blocked || cu_hold_key(combo, n, seconds, err));
    free(combo);
    if (!ok) return false;
    if (!blocked) out_text(out, "Key held.");
    return true;
}

static bool t_wait(yyjson_val *args, tool_out *out, cu_error *err)
{
    yyjson_val *v = arg_get(args, "duration");
    double seconds;
    char msg[64];
    if (!v) {
        cu_error_set(err, "duration is required");
        return false;
    }
    if (!value_to_number(v, &seconds) || isnan(seconds)) {
        out_error(out, "duration must be a number");
        return true;
    }
    if (seconds < 0) {
        out_error(out, "duration must be non-negative");
        return true;
    }
    if (seconds > 100) {
        out_error(out, "duration is too long. Duration is in seconds.");
        return true;
    }
    if (!cu_wait((int64_t)(seconds * 1000), err)) return false;
    snprintf(msg, sizeof msg, "Waited %gs.", seconds);
    out_text(out, msg);
    return true;
}

/* "Could not open "APP". ..." */
static void could_not_open(tool_out *out, const char *app, size_t n)
{
    text t = { NULL, 0, 0 };
    text_puts(&t, "Could not open \"");
    text_put(&t, app, n);
    text_puts(&t, "\". Check the name or bundle id " EM_DASH " installed apps are listed in the "
                  "request_access schema.");
    out_error_n(out, t.s, t.n);
    free(t.s);
}

static void matches_free(cu_app_match *m, size_t count)
{
    size_t i;
    for (i = 0; i < count; i++) {
        free(m[i].bundle_id);
        free(m[i].display_name);
    }
    free(m);
}

/* open_application opens only a granted app, at any tier: the name must
   mean one app (cu_resolve_app), granted and not a host. When it may go
   ahead, *launch is that app's bundle id (malloc'd), which is what gets
   launched, so that the backend cannot read the name as another app; NULL
   with approvals off, when the name goes to the backend as before. */
static bool open_blocked(const char *app, size_t n, tool_out *out, bool *blocked, char **launch, cu_error *err)
{
    cu_app_match *m;
    size_t count, i;
    grant_state state = GRANT_UNDECIDED;
    cu_tier tier = CU_TIER_VIEW;
    text t = { NULL, 0, 0 };
    *blocked = false;
    *launch = NULL;
    if (grants_off()) return true;
    if (!cu_resolve_app(app, n, &m, &count, err)) return false;
    if (count == 1 && !hosts_refresh(err)) {
        matches_free(m, count);
        return false;
    }
    if (count == 1) state = grants_get(m[0].bundle_id, &tier);
    *blocked = count != 1 || is_host(m[0].bundle_id) || state != GRANT_GRANTED;
    if (count == 0) {
        could_not_open(out, app, n);
    } else if (count > 1) {
        text_puts(&t, "\"");
        text_put(&t, app, n);
        text_puts(&t, "\" could be any of ");
        for (i = 0; i < count; i++) text_putf(&t, "%s%s (%s)", i ? ", " : "", m[i].display_name, m[i].bundle_id);
        text_puts(&t, "; name it by bundle id.");
        out_error_n(out, t.s, t.n);
        free(t.s);
    } else if (is_host(m[0].bundle_id)) {
        out_error(out, "\"%s\" is not granted for this session " EM_DASH " it is the terminal hosting "
                       "this client session.", m[0].display_name);
    } else if (*blocked) {
        text_putf(&t, "\"%s\"", m[0].display_name);
        refuse_app(out, t.s, m[0].bundle_id, state, tier, false);
    } else {
        *launch = m[0].bundle_id;
        m[0].bundle_id = NULL;
    }
    matches_free(m, count);
    return true;
}

static bool t_open_application(yyjson_val *args, tool_out *out, cu_error *err)
{
    char *app = NULL;
    size_t n = 0;
    cu_launch r;
    text t = { NULL, 0, 0 };
    bool blocked, opened;
    char *launch;
    if (arg_text(args, "app", &app, &n, err) != ARG_OK) return false;
    if (!open_blocked(app, n, out, &blocked, &launch, err) || blocked) {
        free(app);
        return blocked;
    }
    /* The hide shows the app again if the engine hid it before it was
       granted (cu_hide_apps). With approvals off nothing was hidden for
       want of a grant, and open_application hides nothing, as before
       approvals (ruling R22). */
    if (!grants_off() && !hide_apps_for(false, NULL, NULL, err)) {
        free(launch);
        free(app);
        return false;
    }
    opened = launch ? cu_open_application(launch, strlen(launch), &r, err) : cu_open_application(app, n, &r, err);
    free(launch);
    if (!opened) {
        free(app);
        return false;
    }
    if (!r.launched) {
        could_not_open(out, app, n);
    } else {
        text_puts(&t, "Opened \"");
        text_put(&t, app, n);
        text_puts(&t, "\".");
        if (!r.activated) {
            text_puts(&t, " ");
            text_puts(&t, r.note ? r.note : "Not yet confirmed frontmost; verify with a screenshot before typing.");
        }
        out_text_n(out, t.s, t.n);
    }
    free(t.s);
    free(app);
    free(r.note);
    return true;
}

/* Whitespace around a display name: Unicode 5.2's White_Space characters,
   and U+001C to U+001F. */
static bool strip_space(unsigned c)
{
    return (c >= 0x09 && c <= 0x0D) || (c >= 0x1C && c <= 0x20) || c == 0x85 || c == 0xA0 ||
           c == 0x1680 || c == 0x180E || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 ||
           c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

static void strip(const char **s, size_t *n)
{
    size_t i = 0, end = *n, k;
    while (i < *n) {
        k = i;
        if (!strip_space(utf8_next(*s, *n, &k))) break;
        i = k;
    }
    while (end > i) {
        k = end - 1;
        while (k > i && ((unsigned char)(*s)[k] & 0xC0) == 0x80) k--;
        {
            size_t j = k;
            if (!strip_space(utf8_next(*s, *n, &j))) break;
        }
        end = k;
    }
    *s += i;
    *n = end - i;
}

/* Whether text is s, ignoring case for the characters a display name can
   hold: ASCII letters, and U+0130, which lowers to "i". */
static bool same_nocase(const char *text, size_t n, const char *s)
{
    size_t i = 0;
    for (; *s; s++) {
        char c;
        if (i + 1 < n && (unsigned char)text[i] == 0xC4 && (unsigned char)text[i + 1] == 0xB0) {
            c = 'i';
            i += 2;
        } else if (i < n) {
            c = text[i++];
            if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        } else {
            return false;
        }
        if (c != *s) return false;
    }
    return i == n;
}

static bool t_switch_display(yyjson_val *args, tool_out *out, cu_error *err)
{
    const char *name;
    size_t n, count, i;
    cu_display *displays;
    char label[32], id[16];
    if (arg_string(args, "display", &name, &n, err) != ARG_OK) return false;
    strip(&name, &n);
    if (same_nocase(name, n, "auto")) {
        g_session.has_display = false;
        out_text(out, "Returned to automatic monitor selection. Call screenshot to continue.");
        return true;
    }
    if (!cu_list_displays(&displays, &count, err)) return false;
    for (i = 0; i < count; i++) {
        snprintf(label, sizeof label, "display %lu", (unsigned long)displays[i].id);
        snprintf(id, sizeof id, "%lu", (unsigned long)displays[i].id);
        if (same_nocase(name, n, label) || same_nocase(name, n, id)) {
            char msg[96];
            g_session.has_display = true;
            g_session.display = displays[i].id;
            snprintf(msg, sizeof msg, "Switched to monitor \"%s\". Call screenshot to see it.", label);
            out_text(out, msg);
            free(displays);
            return true;
        }
    }
    {
        text t = { NULL, 0, 0 };
        text_puts(&t, "No monitor named \"");
        text_put(&t, name, n);
        text_puts(&t, "\". Attached monitors: ");
        for (i = 0; i < count; i++) text_putf(&t, "%s\"display %lu\"", i ? ", " : "", (unsigned long)displays[i].id);
        text_puts(&t, ".");
        out_error_n(out, t.s, t.n);
        free(t.s);
    }
    free(displays);
    return true;
}

/* With approvals on, the grants (hosts left out, as request_access does),
   their flags and "screenshotFiltering": "hide". With them off, every
   running app at full, all the flags, and "none". */
static bool t_list_granted_applications(yyjson_val *args, tool_out *out, cu_error *err)
{
    cu_app *apps = NULL;
    const char *const *ids = NULL;
    const cu_tier *tiers = NULL;
    size_t n, i, listed = 0;
    bool off = grants_off();
    unsigned flags = grants_flags();
    text t = { NULL, 0, 0 };
    (void)args;
    if (off) {
        if (!cu_list_running_applications(&apps, &n, err)) return false;
    } else {
        n = grants_list(&ids, &tiers);
    }
    text_puts(&t, "{\n  \"note\": ");
    if (off) json_string(&t, APPROVALS_OFF_NOTICE, strlen(APPROVALS_OFF_NOTICE));
    else text_puts(&t, "\"Apps granted for this session. Every other app is hidden in screenshots.\"");
    text_putf(&t, ", \n  \"grantFlags\": {\n    \"systemKeyCombos\": %s, \n    \"clipboardWrite\": %s, \n"
              "    \"clipboardRead\": %s\n  }, \n  \"granted\": [",
              off || (flags & GRANT_FLAG_SYSTEM_KEYS) ? "true" : "false",
              off || (flags & GRANT_FLAG_CLIPBOARD_WRITE) ? "true" : "false",
              off || (flags & GRANT_FLAG_CLIPBOARD_READ) ? "true" : "false");
    for (i = 0; i < n; i++) {
        const char *id = off ? apps[i].bundle_id : ids[i];
        if (!off && is_host(id)) continue;
        text_puts(&t, listed++ ? ", \n    {\n" : "\n    {\n");
        text_putf(&t, "      \"tier\": \"%s\", \n      \"app\": ", off ? "full" : approval_tier_name(tiers[i]));
        json_string(&t, id, strlen(id));
        text_puts(&t, "\n    }");
    }
    if (off) {
        for (i = 0; i < n; i++) {
            free(apps[i].bundle_id);
            free(apps[i].localized_name);
        }
        free(apps);
    }
    text_puts(&t, listed ? "\n  ], \n" : "], \n");
    text_putf(&t, "  \"screenshotFiltering\": \"%s\", \n  \"coordinateMode\": \"pixels\"\n}", off ? "none" : "hide");
    out_text(out, t.s);
    free(t.s);
    return true;
}

static bool t_read_clipboard(yyjson_val *args, tool_out *out, cu_error *err)
{
    char *s = NULL;
    size_t n = 0;
    (void)args;
    if (flag_missing(GRANT_FLAG_CLIPBOARD_READ, "Reading the clipboard", "clipboardRead", out)) return true;
    if (!cu_read_clipboard(&s, &n, err)) return false;
    out_text_n(out, s, n);
    free(s);
    return true;
}

/* null empties the clipboard. */
static bool t_write_clipboard(yyjson_val *args, tool_out *out, cu_error *err)
{
    char *s = NULL;
    size_t n = 0;
    bool ok;
    if (flag_missing(GRANT_FLAG_CLIPBOARD_WRITE, "Writing the clipboard", "clipboardWrite", out)) return true;
    if (yyjson_is_null(arg_get(args, "text"))) {
        if (!cu_write_clipboard("", 0, err)) return false;
    } else {
        if (arg_text(args, "text", &s, &n, err) != ARG_OK) return false;
        ok = cu_write_clipboard(s, n, err);
        free(s);
        if (!ok) return false;
    }
    out_text(out, "Clipboard written.");
    return true;
}

static bool t_left_mouse_down(yyjson_val *args, tool_out *out, cu_error *err)
{
    cu_point p;
    bool blocked;
    (void)args;
    if (!app_focus_blocked(ACT_POINTER, out, &blocked, err)) return false;
    if (blocked) return true;
    if (g_session.mouse_held) {
        out_error(out, "The left mouse button is already held. Call left_mouse_up to release it first.");
        return true;
    }
    if (!apps_hide(NULL, NULL, err)) return false;
    if (!cu_cursor_position(&p, err)) return false;
    if (!app_point_blocked("Pressing the mouse button", p.x, p.y, out, &blocked, err)) return false;
    if (blocked) return true;
    if (!cu_left_mouse_down(err)) return false;
    g_session.mouse_held = true;
    out_text(out, "Mouse button pressed.");
    return true;
}

static bool t_left_mouse_up(yyjson_val *args, tool_out *out, cu_error *err)
{
    /* Never refused: a button left down is worse than a stray release. */
    (void)args;
    if (!cu_left_mouse_up(err)) return false;
    g_session.mouse_held = false;
    out_text(out, "Mouse button released.");
    return true;
}

/* ---- The table ------------------------------------------------------------ */

static const tool_def TOOLS[] = {
    {"request_access", t_request_access,
     "Request user permission to control a set of applications for this session. Must "
     "be called before any other tool in this server. Call this again mid-session to add "
     "more apps; previously granted apps remain granted. Returns the granted apps, denied "
     "apps, and screenshot filtering capability. The person is asked, in the client and on "
     "the desktop, and the first answer wins; an app that is denied, or not answered "
     "in time, is not granted. Each granted app has a tier that its kind sets: view "
     "(browsers: seen, never clicked or typed into), click (terminals and IDEs: clicks "
     "and scrolling, no typing) or full. (With CU_MAVERICKS_APPROVALS=off, every "
     "requested app is granted at full without asking.)",
     "{\"type\":\"object\",\"properties\":{\"apps\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"description\":\"Application "
     "display names (e.g. \\\"Slack\\\", \\\"Calendar\\\") or bundle identifiers (e.g. "
     "\\\"com.tinyspeck.slackmacgap\\\"). Display names are resolved case-insensitively "
     "against installed apps.\"},\"reason\":{\"type\":\"string\",\"description\":\"One-sentence "
     "explanation of why access is needed. Explain the task, not the mechanism.\"},\"clipboardRead\":{\"type\":\"boolean\",\"description\":\"Also "
     "request permission to read the user's clipboard.\"},\"clipboardWrite\":{\"type\":\"boolean\",\"description\":\"Also "
     "request permission to write the user's clipboard.\"},\"systemKeyCombos\":{\"type\":\"boolean\",\"description\":\"Also "
     "request permission to send system-level key combos (quit app, switch app, lock screen).\"}},\"required\":[\"apps\",\"reason\"]}", false},
    {"screenshot", t_screenshot,
     "Take a screenshot of the primary display. Every app not granted for this session, "
     "and the terminal hosting this client session, is hidden during capture and stays hidden "
     "while actions run, so the screen you act on matches this image; they reappear on "
     "their own when automation pauses. Input actions targeting apps not in the session "
     "allowlist, or beyond an app's tier, are rejected. The returned image is what "
     "subsequent click coordinates are relative to. (With CU_MAVERICKS_APPROVALS=off, "
     "only the host terminal is hidden.)",
     "{\"type\":\"object\",\"properties\":{\"save_to_disk\":{\"type\":\"boolean\",\"description\":\"Save "
     "the image to disk so it can be attached to a message for the user. Returns the saved "
     "path in the tool result. Only set this when you intend to share the image \\u2014 "
     "screenshots you're just looking at don't need saving.\"}},\"required\":[]}", true},
    {"zoom", t_zoom,
     "Take a higher-resolution screenshot of a specific region of the last full-screen "
     "screenshot. Use this liberally to inspect small text, button labels, or fine UI "
     "details that are hard to read in the downsampled full-screen image. IMPORTANT: Coordinates "
     "in subsequent click calls always refer to the full-screen screenshot, never the "
     "zoomed image. This tool is read-only for inspecting detail.",
     "{\"type\":\"object\",\"properties\":{\"save_to_disk\":{\"type\":\"boolean\",\"description\":\"Save "
     "the image to disk so it can be attached to a message for the user. Returns the saved "
     "path in the tool result. Only set this when you intend to share the image \\u2014 "
     "screenshots you're just looking at don't need saving.\"},\"region\":{\"type\":\"array\",\"items\":{\"type\":\"integer\"},\"minItems\":4,\"maxItems\":4,\"description\":\"(x0, "
     "y0, x1, y1): Rectangle to zoom into, in the coordinate space of the most recent "
     "full-screen screenshot. x0,y0 = top-left, x1,y1 = bottom-right.\"}},\"required\":[\"region\"]}", true},
    {"left_click", t_left_click,
     "Left-click at the given coordinates. The frontmost application must be in the "
     "session allowlist at a tier that allows clicking, and so must the app under the "
     "point, at the time of this call, or this tool returns an error and does nothing.",
     "{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\",\"description\":\"Modifier "
     "keys to hold during the click (e.g. \\\"shift\\\", \\\"ctrl+shift\\\"). Supports "
     "the same syntax as the key tool.\"},\"coordinate\":{\"type\":\"array\",\"items\":{\"type\":\"number\"},\"minItems\":2,\"maxItems\":2,\"description\":\"(x, "
     "y): Horizontal pixel position read directly from the most recent screenshot image, "
     "measured from the left edge. The server handles all scaling.\"}},\"required\":[\"coordinate\"]}", true},
    {"double_click", t_double_click,
     "Double-click at the given coordinates. Selects a word in most text editors. The "
     "frontmost application must be in the session allowlist at a tier that allows "
     "clicking, and so must the app under the point, at the time of this call, or this "
     "tool returns an error and does nothing.",
     "{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\",\"description\":\"Modifier "
     "keys to hold during the click (e.g. \\\"shift\\\", \\\"ctrl+shift\\\"). Supports "
     "the same syntax as the key tool.\"},\"coordinate\":{\"type\":\"array\",\"items\":{\"type\":\"number\"},\"minItems\":2,\"maxItems\":2,\"description\":\"(x, "
     "y): Horizontal pixel position read directly from the most recent screenshot image, "
     "measured from the left edge. The server handles all scaling.\"}},\"required\":[\"coordinate\"]}", true},
    {"triple_click", t_triple_click,
     "Triple-click at the given coordinates. Selects a line in most text editors. The "
     "frontmost application must be in the session allowlist at a tier that allows "
     "clicking, and so must the app under the point, at the time of this call, or this "
     "tool returns an error and does nothing.",
     "{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\",\"description\":\"Modifier "
     "keys to hold during the click (e.g. \\\"shift\\\", \\\"ctrl+shift\\\"). Supports "
     "the same syntax as the key tool.\"},\"coordinate\":{\"type\":\"array\",\"items\":{\"type\":\"number\"},\"minItems\":2,\"maxItems\":2,\"description\":\"(x, "
     "y): Horizontal pixel position read directly from the most recent screenshot image, "
     "measured from the left edge. The server handles all scaling.\"}},\"required\":[\"coordinate\"]}", true},
    {"right_click", t_right_click,
     "Right-click at the given coordinates. Opens a context menu in most applications. The "
     "frontmost application must be in the session allowlist at a tier that allows "
     "clicking, and so must the app under the point, at the time of this call, or this "
     "tool returns an error and does nothing.",
     "{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\",\"description\":\"Modifier "
     "keys to hold during the click (e.g. \\\"shift\\\", \\\"ctrl+shift\\\"). Supports "
     "the same syntax as the key tool.\"},\"coordinate\":{\"type\":\"array\",\"items\":{\"type\":\"number\"},\"minItems\":2,\"maxItems\":2,\"description\":\"(x, "
     "y): Horizontal pixel position read directly from the most recent screenshot image, "
     "measured from the left edge. The server handles all scaling.\"}},\"required\":[\"coordinate\"]}", true},
    {"middle_click", t_middle_click,
     "Middle-click (scroll-wheel click) at the given coordinates. The frontmost "
     "application must be in the session allowlist at a tier that allows clicking, and so "
     "must the app under the point, at the time of this call, or this tool returns an "
     "error and does nothing.",
     "{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\",\"description\":\"Modifier "
     "keys to hold during the click (e.g. \\\"shift\\\", \\\"ctrl+shift\\\"). Supports "
     "the same syntax as the key tool.\"},\"coordinate\":{\"type\":\"array\",\"items\":{\"type\":\"number\"},\"minItems\":2,\"maxItems\":2,\"description\":\"(x, "
     "y): Horizontal pixel position read directly from the most recent screenshot image, "
     "measured from the left edge. The server handles all scaling.\"}},\"required\":[\"coordinate\"]}", true},
    {"type", t_type,
     "Type text into whatever currently has keyboard focus. The frontmost application must "
     "be in the session allowlist at the full tier at the time of this call, or this tool "
     "returns an error and does nothing. Newlines are supported. For keyboard shortcuts "
     "use `key` instead.",
     "{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\",\"description\":\"Text "
     "to type.\"}},\"required\":[\"text\"]}", true},
    {"key", t_key,
     "Press a key or key combination (e.g. \"return\", \"escape\", \"cmd+a\", "
     "\"ctrl+shift+tab\"). The frontmost application must be in the session allowlist at "
     "the full tier at the time of this call, or this tool returns an error and does "
     "nothing. System key combos (quit app, switch app, lock screen) also need the "
     "systemKeyCombos flag.",
     "{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\",\"description\":\"Modifiers "
     "joined with \\\"+\\\", e.g. \\\"cmd+shift+a\\\".\"},\"repeat\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":100,\"description\":\"Number "
     "of times to repeat the key press. Default is 1.\"}},\"required\":[\"text\"]}", true},
    {"scroll", t_scroll,
     "Scroll at the given coordinates. The frontmost application must be in the session "
     "allowlist at a tier that allows clicking, and so must the app under the point, at "
     "the time of this call, or this tool returns an error and does nothing.",
     "{\"type\":\"object\",\"properties\":{\"coordinate\":{\"type\":\"array\",\"items\":{\"type\":\"number\"},\"minItems\":2,\"maxItems\":2,\"description\":\"(x, "
     "y): Horizontal pixel position read directly from the most recent screenshot image, "
     "measured from the left edge. The server handles all scaling.\"},\"scroll_direction\":{\"type\":\"string\",\"enum\":[\"up\",\"down\",\"left\",\"right\"],\"description\":\"Direction "
     "to scroll.\"},\"scroll_amount\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":100,\"description\":\"Number "
     "of scroll ticks.\"}},\"required\":[\"coordinate\",\"scroll_direction\",\"scroll_amount\"]}", true},
    {"left_click_drag", t_left_click_drag,
     "Press, move to target, and release. The frontmost application must be in the session "
     "allowlist at a tier that allows clicking, and so must the app under the point, at "
     "the time of this call, or this tool returns an error and does nothing.",
     "{\"type\":\"object\",\"properties\":{\"coordinate\":{\"type\":\"array\",\"items\":{\"type\":\"number\"},\"minItems\":2,\"maxItems\":2,\"description\":\"(x, "
     "y) end point: Horizontal pixel position read directly from the most recent screenshot "
     "image, measured from the left edge. The server handles all scaling.\"},\"start_coordinate\":{\"type\":\"array\",\"items\":{\"type\":\"number\"},\"minItems\":2,\"maxItems\":2,\"description\":\"(x, "
     "y) start point. If omitted, drags from the current cursor position. Horizontal pixel "
     "position read directly from the most recent screenshot image, measured from the "
     "left edge. The server handles all scaling.\"}},\"required\":[\"coordinate\"]}", true},
    {"mouse_move", t_mouse_move,
     "Move the mouse cursor without clicking. Useful for triggering hover states. The "
     "frontmost application must be in the session allowlist at a tier that allows "
     "clicking, and so must the app under the point, at the time of this call, or this "
     "tool returns an error and does nothing.",
     "{\"type\":\"object\",\"properties\":{\"coordinate\":{\"type\":\"array\",\"items\":{\"type\":\"number\"},\"minItems\":2,\"maxItems\":2,\"description\":\"(x, "
     "y): Horizontal pixel position read directly from the most recent screenshot image, "
     "measured from the left edge. The server handles all scaling.\"}},\"required\":[\"coordinate\"]}", true},
    {"open_application", t_open_application,
     "Bring an application to the front, launching it if necessary. The target application "
     "must already be in the session allowlist, at any tier \xe2\x80\x94 call request_access first.",
     "{\"type\":\"object\",\"properties\":{\"app\":{\"type\":\"string\",\"description\":\"Display "
     "name (e.g. \\\"Slack\\\") or bundle identifier (e.g. \\\"com.tinyspeck.slackmacgap\\\").\"}},\"required\":[\"app\"]}", true},
    {"switch_display", t_switch_display,
     "Switch which monitor subsequent screenshots capture. Use this when the application "
     "you need is on a different monitor than the one shown. The screenshot tool tells "
     "you which monitor it captured and lists other attached monitors by name \xe2\x80\x94 "
     "pass one of those names here. After switching, call screenshot to see the new monitor. "
     "Pass \"auto\" to return to automatic monitor selection.",
     "{\"type\":\"object\",\"properties\":{\"display\":{\"type\":\"string\",\"description\":\"Monitor "
     "name from the screenshot note (e.g. \\\"display 69731906\\\"), or \\\"auto\\\" to "
     "re-enable automatic selection.\"}},\"required\":[\"display\"]}", false},
    {"list_granted_applications", t_list_granted_applications,
     "List the applications currently in the session allowlist with their tiers, plus the "
     "active grant flags and coordinate mode. No side effects. (With CU_MAVERICKS_APPROVALS=off, "
     "every running application is listed.)",
     "{\"type\":\"object\",\"properties\":{},\"required\":[]}", false},
    {"read_clipboard", t_read_clipboard,
     "Read the current clipboard contents as text.",
     "{\"type\":\"object\",\"properties\":{},\"required\":[]}", false},
    {"write_clipboard", t_write_clipboard,
     "Write text to the clipboard.",
     "{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\"}},\"required\":[\"text\"]}", false},
    {"wait", t_wait,
     "Wait for a specified duration.",
     "{\"type\":\"object\",\"properties\":{\"duration\":{\"type\":\"number\",\"description\":\"Duration "
     "in seconds (0\\u2013100).\"}},\"required\":[\"duration\"]}", false},
    {"cursor_position", t_cursor_position,
     "Get the current mouse cursor position. Returns image-pixel coordinates relative "
     "to the most recent screenshot, or logical points if no screenshot has been taken.",
     "{\"type\":\"object\",\"properties\":{},\"required\":[]}", false},
    {"hold_key", t_hold_key,
     "Press and hold a key or key combination for the specified duration, then release. "
     "The frontmost application must be in the session allowlist at the full tier at the "
     "time of this call, or this tool returns an error and does nothing. System key combos "
     "also need the systemKeyCombos flag.",
     "{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\",\"description\":\"Key "
     "or chord to hold, e.g. \\\"space\\\", \\\"shift+down\\\".\"},\"duration\":{\"type\":\"number\",\"description\":\"Duration "
     "in seconds (0\\u2013100).\"}},\"required\":[\"text\",\"duration\"]}", true},
    {"left_mouse_down", t_left_mouse_down,
     "Press the left mouse button at the current cursor position and leave it held. The "
     "frontmost application must be in the session allowlist at a tier that allows "
     "clicking, and so must the app under the point, at the time of this call, or this "
     "tool returns an error and does nothing. Use mouse_move first to position the cursor. "
     "Call left_mouse_up to release. Errors if the button is already held.",
     "{\"type\":\"object\",\"properties\":{},\"required\":[]}", true},
    {"left_mouse_up", t_left_mouse_up,
     "Release the left mouse button at the current cursor position. Pairs with left_mouse_down. "
     "Safe to call even if the button is not currently held.",
     "{\"type\":\"object\",\"properties\":{},\"required\":[]}", true},
    {"computer_batch", t_computer_batch,
     "Execute a sequence of actions in ONE tool call. Each individual tool call requires "
     "a model\xe2\x86\x92" "API round trip (seconds); batching a predictable sequence "
     "eliminates all but one. Use this whenever you can predict the outcome of several "
     "actions ahead \xe2\x80\x94 e.g. click a field, type into it, press Return. Actions "
     "execute sequentially and stop on the first error. The frontmost application must "
     "be in the session allowlist at the time of this call, or this tool returns an error "
     "and does nothing. Each action needs a tier that allows it, as when called alone. The "
     "frontmost check runs before EACH action inside the batch \xe2\x80\x94 "
     "if an action opens a non-allowed app, the next action's gate fires and the batch "
     "stops there. Mid-batch screenshot actions are allowed for inspection but coordinates "
     "in subsequent clicks always refer to the PRE-BATCH full-screen screenshot.",
     "{\"type\":\"object\",\"properties\":{\"actions\":{\"type\":\"array\",\"items\":{\"type\":\"object\",\"properties\":{\"text\":{\"type\":\"string\",\"description\":\"For "
     "type: the text. For key/hold_key: the chord string. For click/scroll: modifier keys "
     "to hold.\"},\"coordinate\":{\"type\":\"array\",\"items\":{\"type\":\"number\"},\"minItems\":2,\"maxItems\":2,\"description\":\"(x, "
     "y) for click/mouse_move/scroll/left_click_drag end point.\"},\"scroll_direction\":{\"type\":\"string\",\"enum\":[\"up\",\"down\",\"left\",\"right\"]},\"scroll_amount\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":100},\"start_coordinate\":{\"type\":\"array\",\"items\":{\"type\":\"number\"},\"minItems\":2,\"maxItems\":2,\"description\":\"(x, "
     "y) drag start \\u2014 left_click_drag only. Omit to drag from current cursor.\"},\"duration\":{\"type\":\"number\",\"description\":\"For "
     "wait/hold_key: seconds.\"},\"action\":{\"type\":\"string\",\"enum\":[\"key\",\"type\",\"mouse_move\",\"left_click\",\"left_click_drag\",\"right_click\",\"middle_click\",\"double_click\",\"triple_click\",\"scroll\",\"hold_key\",\"screenshot\",\"cursor_position\",\"left_mouse_down\",\"left_mouse_up\",\"wait\"],\"description\":\"The "
     "action to perform.\"}},\"required\":[\"action\"]},\"minItems\":1,\"description\":\"List "
     "of actions. Example: [{\\\"action\\\":\\\"left_click\\\",\\\"coordinate\\\":[100,200]},{\\\"action\\\":\\\"type\\\",\\\"text\\\":\\\"hello\\\"},{\\\"action\\\":\\\"key\\\",\\\"text\\\":\\\"Return\\\"}]\"}},\"required\":[\"actions\"]}", true},
};

#define NTOOLS (sizeof TOOLS / sizeof *TOOLS)

static yyjson_mut_doc *g_tools;     /* the tools/list array */

/* The tools that change nothing outside the session, so a client may allow
   them freely or alone (MCP's readOnlyHint); every other tool says false. */
static const char *const READ_ONLY[] = {
    "screenshot", "zoom", "cursor_position", "list_granted_applications", "read_clipboard", "wait",
};

static bool read_only(const char *name)
{
    size_t k;
    for (k = 0; k < sizeof READ_ONLY / sizeof *READ_ONLY; k++)
        if (strcmp(name, READ_ONLY[k]) == 0) return true;
    return false;
}
static bool g_takes_args[NTOOLS];

void tools_init(void)
{
    char *suffix = apps_suffix();
    yyjson_mut_val *list, *tool, *schema, *apps, *desc;
    yyjson_doc *parsed;
    size_t i;
    yyjson_mut_doc_free(g_tools);
    g_tools = yyjson_mut_doc_new(NULL);
    list = yyjson_mut_arr(g_tools);
    yyjson_mut_doc_set_root(g_tools, list);
    for (i = 0; i < NTOOLS; i++) {
        parsed = yyjson_read(TOOLS[i].schema, strlen(TOOLS[i].schema), 0);
        if (!parsed) abort();
        g_takes_args[i] = yyjson_obj_size(yyjson_obj_get(yyjson_doc_get_root(parsed), "properties")) != 0;
        schema = yyjson_val_mut_copy(g_tools, yyjson_doc_get_root(parsed));
        yyjson_doc_free(parsed);
        if (strcmp(TOOLS[i].name, "request_access") == 0) {
            apps = yyjson_mut_obj_get(yyjson_mut_obj_get(schema, "properties"), "apps");
            desc = yyjson_mut_obj_get(apps, "description");
            {
                size_t n = yyjson_mut_get_len(desc), m = strlen(suffix);
                char *full = malloc(n + m + 1);
                if (!full) abort();
                memcpy(full, yyjson_mut_get_str(desc), n);
                memcpy(full + n, suffix, m + 1);
                yyjson_mut_obj_put(apps, yyjson_mut_str(g_tools, "description"),
                                   yyjson_mut_strncpy(g_tools, full, n + m));
                free(full);
            }
        }
        tool = yyjson_mut_obj(g_tools);
        yyjson_mut_obj_add_str(g_tools, tool, "name", TOOLS[i].name);
        yyjson_mut_obj_add_str(g_tools, tool, "description", TOOLS[i].description);
        yyjson_mut_obj_add_val(g_tools, tool, "inputSchema", schema);
        yyjson_mut_obj_add_bool(g_tools, yyjson_mut_obj_add_obj(g_tools, tool, "annotations"), "readOnlyHint",
                                read_only(TOOLS[i].name));
        yyjson_mut_arr_append(list, tool);
    }
    free(suffix);
}

const tool_def *tools_find(const char *name, size_t len)
{
    size_t i;
    for (i = 0; i < NTOOLS; i++)
        if (strlen(TOOLS[i].name) == len && memcmp(TOOLS[i].name, name, len) == 0) return &TOOLS[i];
    return NULL;
}

bool tools_takes_args(const tool_def *tool)
{
    return g_takes_args[tool - TOOLS];
}

yyjson_mut_val *tools_list(yyjson_mut_doc *doc)
{
    return yyjson_mut_val_mut_copy(doc, yyjson_mut_doc_get_root(g_tools));
}
