/* request_access and the pending approval (approval.h). */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../backend.h"
#include "../sys.h"
#include "approval.h"
#include "args.h"
#include "grants.h"
#include "text.h"

static const struct {
    const char *name;
    unsigned bit;
    const char *title;          /* for people: the prompt's and the panel's */
} FLAGS[] = {
    { "clipboardRead", GRANT_FLAG_CLIPBOARD_READ, "Read the clipboard" },
    { "clipboardWrite", GRANT_FLAG_CLIPBOARD_WRITE, "Write the clipboard" },
    { "systemKeyCombos", GRANT_FLAG_SYSTEM_KEYS,
      "System key combinations such as \xe2\x8c\x98Q and \xe2\x8c\x98Tab" },
};
#define NFLAGS (sizeof FLAGS / sizeof *FLAGS)

/* An app asked about. */
typedef struct {
    char *bundle_id, *name;
    cu_tier tier;
    unsigned warnings;
} asked_app;

/* One of this call's denials: an app (as JSON: the name asked for, the
   bundle id it resolved to, or a value that is no name) or a flag. */
typedef struct {
    char *app_json;
    const char *flag;
    char *reason;
} denial;

/* Which asker settled it. */
typedef enum { BY_ELICITATION, BY_PANEL, BY_TIMEOUT, BY_NEITHER } settler;

/* The call in hand: built by request_access, and kept while it waits. */
static struct {
    bool asking;                /* an approval is pending */
    bool adopted;               /* ... and the core has handed over its call's id */
    yyjson_doc *id;             /* that id, copied (its root NULL: none) */
    asked_app *apps;
    size_t napps;
    size_t flags[NFLAGS];       /* indexes into FLAGS */
    size_t nflags;
    denial *denied;
    size_t ndenied, cap;
    bool panel_open;            /* cu_panel_open succeeded and has not answered */
    bool eliciting;             /* an elicitation/create awaits its answer */
    char elicit_id[32];
    double deadline;
    double started;             /* when the call began waiting */
    double elicit_sent;         /* when the elicitation went out */
} g;

static unsigned g_generation;   /* tells a panel's done which approval it answers */
static unsigned g_elicit_count;
static double g_timeout = 55;

static char *copy_of(const char *s, size_t n)
{
    char *c = malloc(n + 1);
    if (!c) abort();
    memcpy(c, s, n);
    c[n] = 0;
    return c;
}

static char *copy(const char *s) { return copy_of(s, strlen(s)); }

static void call_reset(void)
{
    size_t i;
    for (i = 0; i < g.napps; i++) {
        free(g.apps[i].bundle_id);
        free(g.apps[i].name);
    }
    free(g.apps);
    for (i = 0; i < g.ndenied; i++) {
        free(g.denied[i].app_json);
        free(g.denied[i].reason);
    }
    free(g.denied);
    yyjson_doc_free(g.id);
    memset(&g, 0, sizeof g);
}

void approval_init(double timeout)
{
    call_reset();
    g_elicit_count = 0;
    g_timeout = timeout;
}

bool approval_pending(void) { return g.asking; }

/* ---- Denials -------------------------------------------------------------- */

static void deny_json(char *app_json, const char *flag, const char *reason)
{
    if (g.ndenied == g.cap) {
        g.cap = g.cap ? g.cap * 2 : 8;
        g.denied = realloc(g.denied, g.cap * sizeof *g.denied);
        if (!g.denied) abort();
    }
    g.denied[g.ndenied].app_json = app_json;
    g.denied[g.ndenied].flag = flag;
    g.denied[g.ndenied++].reason = copy(reason);
}

static void deny_app(const char *app, size_t n, const char *reason)
{
    text t = { NULL, 0, 0 };
    json_string(&t, app, n);
    deny_json(t.s, NULL, reason);
}

/* Every app and flag still pending, denied for this call alone, or, when
   lasting, for the session. */
static void deny_pending(const char *reason, bool lasting)
{
    size_t i;
    for (i = 0; i < g.napps; i++) {
        if (lasting) grants_set(g.apps[i].bundle_id, GRANT_DENIED, CU_TIER_VIEW, reason);
        deny_app(g.apps[i].bundle_id, strlen(g.apps[i].bundle_id), reason);
    }
    for (i = 0; i < g.nflags; i++) deny_json(NULL, FLAGS[g.flags[i]].name, reason);
}

/* The answers, napps then nflags: each allowed one granted, and each other
   one denied with the reason, an app for the session. An item the answer
   left out (left_out may be NULL: none) was not answered, so it is denied
   for this call alone. */
static void apply(const bool *allow, const bool *left_out, const char *reason)
{
    size_t i;
    for (i = 0; i < g.napps; i++) {
        if (left_out && left_out[i]) {
            deny_app(g.apps[i].bundle_id, strlen(g.apps[i].bundle_id), "the client's answer left it out");
        } else if (allow[i]) {
            grants_set(g.apps[i].bundle_id, GRANT_GRANTED, g.apps[i].tier, NULL);
        } else {
            grants_set(g.apps[i].bundle_id, GRANT_DENIED, CU_TIER_VIEW, reason);
            deny_app(g.apps[i].bundle_id, strlen(g.apps[i].bundle_id), reason);
        }
    }
    for (i = 0; i < g.nflags; i++) {
        if (left_out && left_out[g.napps + i]) deny_json(NULL, FLAGS[g.flags[i]].name, "the client's answer left it out");
        else if (allow[g.napps + i]) grants_add_flags(FLAGS[g.flags[i]].bit);
        else deny_json(NULL, FLAGS[g.flags[i]].name, reason);
    }
}

/* ---- The reply ------------------------------------------------------------ */

const char *approval_tier_name(cu_tier tier)
{
    return tier == CU_TIER_VIEW ? "view" : tier == CU_TIER_CLICK ? "click" : "full";
}

static bool is_host(const char *bundle_id);

/* {"note": ..., "granted": [every grant so far], "screenshotFiltering":
   ..., "denied": [this call's denials]}, laid out as request_access has
   always written it. A host is never listed as granted, even when
   CU_MAVERICKS_APPS names it: nothing may act on it. */
static char *reply_text(size_t *n)
{
    text t = { NULL, 0, 0 }, note = { NULL, 0, 0 };
    const char *const *ids;
    const cu_tier *tiers;
    size_t count = grants_list(&ids, &tiers), i;
    bool first = true;
    char *notice = host_notice();
    text_put(&note, "", 0);
    if (grants_off()) text_puts(&note, APPROVALS_OFF_NOTICE);
    if (notice) text_putf(&note, "%s%s", note.n ? " " : "", notice);
    free(notice);
    text_puts(&t, "{\"note\": ");
    json_string(&t, note.s, note.n);
    free(note.s);
    text_puts(&t, ", \"granted\": [");
    for (i = 0; i < count; i++) {
        if (is_host(ids[i])) continue;
        text_putf(&t, "%s{\"tier\": \"%s\", \"app\": ", first ? "" : ", ", approval_tier_name(tiers[i]));
        first = false;
        json_string(&t, ids[i], strlen(ids[i]));
        text_puts(&t, "}");
    }
    text_putf(&t, "], \"screenshotFiltering\": \"%s\", \"denied\": [", grants_off() ? "none" : "hide");
    for (i = 0; i < g.ndenied; i++) {
        if (g.denied[i].flag) text_putf(&t, "%s{\"flag\": \"%s\", \"reason\": ", i ? ", " : "", g.denied[i].flag);
        else text_putf(&t, "%s{\"app\": %s, \"reason\": ", i ? ", " : "", g.denied[i].app_json);
        json_string(&t, g.denied[i].reason, strlen(g.denied[i].reason));
        text_puts(&t, "}");
    }
    text_puts(&t, "]}");
    *n = t.n;
    return t.s;
}

/* ---- The askers ----------------------------------------------------------- */

static void send_cancelled(const char *reason)
{
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *msg, *params;
    if (!doc) abort();
    msg = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, msg);
    yyjson_mut_obj_add_str(doc, msg, "jsonrpc", "2.0");
    yyjson_mut_obj_add_str(doc, msg, "method", "notifications/cancelled");
    params = yyjson_mut_obj_add_obj(doc, msg, "params");
    yyjson_mut_obj_add_strcpy(doc, params, "requestId", g.elicit_id);
    yyjson_mut_obj_add_strcpy(doc, params, "reason", reason);
    core_write(doc);
    yyjson_mut_doc_free(doc);
}

/* Withdraws whichever asker did not settle it; reason goes with the
   elicitation's cancellation. Each is marked withdrawn before it is acted
   on: a write that fails ends the session, and core_shutdown comes back
   here, which must then find nothing left to withdraw. */
static void withdraw(settler by, const char *reason)
{
    bool close = by != BY_PANEL && g.panel_open, cancel = by != BY_ELICITATION && g.eliciting;
    g.panel_open = false;
    g.eliciting = false;
    if (close) cu_panel_close();
    if (cancel) send_cancelled(reason);
}

/* The call is settled: the other asker is withdrawn and the call gets its
   reply. */
static void finish(settler by, const char *reason)
{
    size_t n;
    char *reply;
    withdraw(by, reason);
    reply = reply_text(&n);
    core_answer(g.id ? yyjson_doc_get_root(g.id) : NULL, reply, n);
    free(reply);
    call_reset();
}

static void on_panel(const bool *allow, void *ctx)
{
    if (!g.asking || !g.panel_open || (uintptr_t)ctx != g_generation) return;
    g.panel_open = false;
    sys_log("request_access: answered on the desktop panel (%s) after %.1f s", allow ? "allow" : "deny",
            sys_now() - g.started);
    if (allow) apply(allow, NULL, "not allowed on the desktop");
    else deny_pending("denied on the desktop", true);
    finish(BY_PANEL, "answered on the desktop");
}

static const char *const WARNINGS[] = {
    "it can run commands on your computer",
    "it can open, change, or delete any file, and run apps and scripts",
    "it can change system settings",
};

static void put_warnings(text *t, unsigned warnings)
{
    size_t i;
    for (i = 0; i < 3; i++)
        if (warnings & (1u << i)) text_putf(t, "; warning: %s", WARNINGS[i]);
}

static void send_elicitation(const cu_ask *ask)
{
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *msg, *params, *schema, *props, *prop;
    text m = { NULL, 0, 0 }, title = { NULL, 0, 0 };
    size_t i;
    if (!doc) abort();
    if (ask->napps) text_putf(&m, "%s asks to use %s on this Mac for this session:", ask->client,
                              ask->napps == 1 ? "this app" : "these apps");
    else text_putf(&m, "%s asks for more on this Mac for this session:", ask->client);
    for (i = 0; i < ask->napps; i++) {
        text_putf(&m, "\n- %s (%s): %s", ask->apps[i].name, ask->apps[i].bundle_id,
                  ask->apps[i].tier == CU_TIER_VIEW    ? "view only, seen in screenshots, no input"
                  : ask->apps[i].tier == CU_TIER_CLICK ? "click only, clicks and scrolling, no typing"
                                                        : "full control");
        put_warnings(&m, ask->apps[i].warnings);
    }
    for (i = 0; i < ask->nflags; i++) text_putf(&m, "\n- %s", ask->flag_titles[i]);
    if (*ask->reason) text_putf(&m, "\nWhy: %s", ask->reason);
    text_putf(&m, "\nWhile it works, %lu other app%s will be hidden.", (unsigned long)ask->hide_count,
              ask->hide_count == 1 ? "" : "s");
    text_puts(&m, "\nThe same question is on the Mac's screen; the first answer counts.");

    snprintf(g.elicit_id, sizeof g.elicit_id, "cu-elicit-%u", ++g_elicit_count);
    msg = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, msg);
    yyjson_mut_obj_add_str(doc, msg, "jsonrpc", "2.0");
    yyjson_mut_obj_add_strcpy(doc, msg, "id", g.elicit_id);
    yyjson_mut_obj_add_str(doc, msg, "method", "elicitation/create");
    params = yyjson_mut_obj_add_obj(doc, msg, "params");
    yyjson_mut_obj_add_strncpy(doc, params, "message", m.s, m.n);
    schema = yyjson_mut_obj_add_obj(doc, params, "requestedSchema");
    yyjson_mut_obj_add_str(doc, schema, "type", "object");
    props = yyjson_mut_obj_add_obj(doc, schema, "properties");
    for (i = 0; i < ask->napps + ask->nflags; i++) {
        prop = yyjson_mut_obj(doc);
        yyjson_mut_obj_add_str(doc, prop, "type", "boolean");
        title.n = 0;
        if (i < ask->napps) text_putf(&title, "Allow %s (%s)", ask->apps[i].name, approval_tier_name(ask->apps[i].tier));
        else text_puts(&title, ask->flag_titles[i - ask->napps]);
        yyjson_mut_obj_add_strncpy(doc, prop, "title", title.s, title.n);
        yyjson_mut_obj_add_false(doc, prop, "default");
        yyjson_mut_obj_put(props,
                           yyjson_mut_strcpy(doc, i < ask->napps ? ask->apps[i].bundle_id
                                                                 : ask->flags[i - ask->napps]),
                           prop);
    }
    free(m.s);
    free(title.s);
    core_write(doc);
    yyjson_mut_doc_free(doc);
    g.eliciting = true;
    g.elicit_sent = sys_now();
}

static bool is_host(const char *bundle_id)
{
    size_t i;
    for (i = 0; i < g_session.nhosts; i++)
        if (strcmp(g_session.hosts[i], bundle_id) == 0) return true;
    return false;
}

static bool is_asked(const char *bundle_id)
{
    size_t i;
    for (i = 0; i < g.napps; i++)
        if (strcmp(g.apps[i].bundle_id, bundle_id) == 0) return true;
    return false;
}

/* How many apps the next hide takes off the screen besides the hosts
   (always hidden, and not counted): those with a hideable window on
   screen (cu_window's rule, which cu_hide_apps follows) that are neither
   granted nor asked about, each once. An app the person hid shows no
   window, so it is not counted. */
static size_t hide_count(void)
{
    cu_window *w;
    size_t n, i, k, count = 0;
    cu_error err;
    bool seen;
    if (!cu_list_window_locations(NULL, 0, &w, &n, &err)) {
        sys_log("request_access: counting the apps to hide failed: %s", err.text);
        return 0;
    }
    for (i = 0; i < n; i++) {
        if (!w[i].hideable || !w[i].bundle_id || grants_get(w[i].bundle_id, NULL) == GRANT_GRANTED ||
            is_asked(w[i].bundle_id) || is_host(w[i].bundle_id))
            continue;
        seen = false;
        for (k = 0; k < i && !seen; k++) seen = w[k].hideable && w[k].bundle_id && strcmp(w[k].bundle_id, w[i].bundle_id) == 0;
        if (!seen) count++;
    }
    for (i = 0; i < n; i++) {
        free(w[i].bundle_id);
        free(w[i].owner_name);
        free(w[i].title);
    }
    free(w);
    return count;
}

/* Starts both askers; false when neither could start (the panel's failure
   in err). */
static bool ask(const char *reason, cu_error *err)
{
    cu_ask_app *apps = malloc((g.napps ? g.napps : 1) * sizeof *apps);
    const char *flags[NFLAGS], *titles[NFLAGS];
    cu_ask a;
    size_t i;
    if (!apps) abort();
    for (i = 0; i < g.napps; i++) {
        apps[i].bundle_id = g.apps[i].bundle_id;
        apps[i].name = g.apps[i].name;
        apps[i].tier = g.apps[i].tier;
        apps[i].warnings = g.apps[i].warnings;
    }
    for (i = 0; i < g.nflags; i++) {
        flags[i] = FLAGS[g.flags[i]].name;
        titles[i] = FLAGS[g.flags[i]].title;
    }
    a.client = g_session.client_name;
    a.reason = reason;
    a.apps = apps;
    a.napps = g.napps;
    a.flags = flags;
    a.flag_titles = titles;
    a.nflags = g.nflags;
    a.hide_count = hide_count();
    g_generation++;
    g.panel_open = cu_panel_open(&a, on_panel, (void *)(uintptr_t)g_generation, err);
    if (!g.panel_open) sys_log("request_access: the desktop panel cannot be shown: %s", err->text);
    if (g_session.client_elicits) send_elicitation(&a);
    free(apps);
    return g.panel_open || g.eliciting;
}

/* ---- request_access ------------------------------------------------------- */

/* One requested name: denied, already granted, or to be asked about. */
static bool consider(const char *name, size_t len, cu_error *err)
{
    cu_app_match *m = NULL;
    size_t count = 0, i;
    text why = { NULL, 0, 0 };
    const char *id, *reason;
    cu_tier tier;
    unsigned warnings;
    bool ok = true;
    if (!cu_resolve_app(name, len, &m, &count, err)) return false;
    if (grants_off()) {
        /* Every app named is granted at full, by its bundle id when the
           name means one app and as given when not; only a host is
           refused, the host guard being on still. */
        char *as_given = count == 1 ? NULL : copy_of(name, len);
        id = as_given ? as_given : m[0].bundle_id;
        if (is_host(id)) deny_app(id, strlen(id), "it runs this session");
        else grants_set(id, GRANT_GRANTED, CU_TIER_FULL, NULL);
        free(as_given);
    } else if (count == 0) {
        deny_app(name, len, "no such app");
    } else if (count > 1) {
        text_puts(&why, "it could be any of ");
        for (i = 0; i < count; i++)
            text_putf(&why, "%s%s (%s)", i == 0 ? "" : i + 1 == count ? " and " : ", ", m[i].display_name,
                      m[i].bundle_id);
        text_puts(&why, "; ask again by bundle id");
        deny_app(name, len, why.s);
        free(why.s);
    } else if (is_host((id = m[0].bundle_id))) {
        deny_app(id, strlen(id), "it runs this session");
    } else if (grants_get(id, NULL) == GRANT_GRANTED || is_asked(id)) {
        /* nothing to do: the reply lists it, or the answer will */
    } else if (grants_get(id, NULL) == GRANT_DENIED) {
        reason = grants_reason(id);
        deny_app(id, strlen(id), reason ? reason : "denied");
    } else if ((ok = cu_app_tier(id, &tier, &warnings, err)) == true) {
        g.apps = realloc(g.apps, (g.napps + 1) * sizeof *g.apps);
        if (!g.apps) abort();
        g.apps[g.napps].bundle_id = copy(id);
        g.apps[g.napps].name = copy(*m[0].display_name ? m[0].display_name : id);
        g.apps[g.napps].tier = tier;
        g.apps[g.napps++].warnings = warnings;
    }
    for (i = 0; i < count; i++) {
        free(m[i].bundle_id);
        free(m[i].display_name);
    }
    free(m);
    return ok;
}

bool approval_request_access(yyjson_val *args, tool_out *out, cu_error *err)
{
    yyjson_val *apps = arg_get(args, "apps"), *reason = arg_get(args, "reason"), *item;
    yyjson_arr_iter it;
    text t = { NULL, 0, 0 };
    cu_error why;
    char *reply;
    size_t i, n;
    call_reset();
    if (!hosts_refresh(err)) return false;
    if (apps && value_truthy(apps)) {
        if (yyjson_is_str(apps)) {
            if (!consider(yyjson_get_str(apps), yyjson_get_len(apps), err)) goto fail;
        } else if (yyjson_is_arr(apps)) {
            yyjson_arr_iter_init(apps, &it);
            while ((item = yyjson_arr_iter_next(&it)) != NULL) {
                if (yyjson_is_str(item)) {
                    if (consider(yyjson_get_str(item), yyjson_get_len(item), err)) continue;
                    free(t.s);
                    goto fail;
                }
                t.n = 0;
                if (!json_value(&t, item, 1)) {
                    free(t.s);
                    cu_error_set(err, "apps is nested more than %d levels deep", TEXT_MAX_DEPTH);
                    goto fail;
                }
                deny_json(copy_of(t.s, t.n), NULL, "it is not an app name");
            }
            free(t.s);
        } else {
            cu_error_set(err, "apps must be a list of application names");
            goto fail;
        }
    }
    for (i = 0; i < NFLAGS; i++) {
        if (!value_truthy(arg_get(args, FLAGS[i].name)) || (grants_flags() & FLAGS[i].bit)) continue;
        if (grants_off()) grants_add_flags(FLAGS[i].bit);
        else g.flags[g.nflags++] = i;
    }
    if ((g.napps || g.nflags) && !ask(yyjson_is_str(reason) ? yyjson_get_str(reason) : "", &why)) {
        t.s = NULL;
        t.n = t.cap = 0;
        text_putf(&t, "no way to ask: %s", why.text);
        deny_pending(t.s, false);
        free(t.s);
    } else if (g.napps || g.nflags) {
        g.asking = true;
        g.started = sys_now();
        g.deadline = g.started + g_timeout;
        return true;
    }
    reply = reply_text(&n);
    out_text_n(out, reply, n);
    free(reply);
    call_reset();
    return true;
fail:
    call_reset();
    return false;
}

bool approval_adopt(yyjson_val *id)
{
    char *s;
    size_t n;
    if (!g.asking || g.adopted) return false;
    g.adopted = true;
    if (id) {
        s = yyjson_val_write(id, YYJSON_WRITE_ALLOW_INF_AND_NAN, &n);
        if (!s) abort();
        g.id = yyjson_read(s, n, YYJSON_READ_BIGNUM_AS_RAW | YYJSON_READ_ALLOW_INF_AND_NAN);
        free(s);
        if (!g.id) abort();
    }
    return true;
}

/* ---- Answers -------------------------------------------------------------- */

static bool str_is(yyjson_val *v, const char *s)
{
    return yyjson_is_str(v) && yyjson_get_len(v) == strlen(s) && memcmp(yyjson_get_str(v), s, strlen(s)) == 0;
}

/* The elicitation's answer: true with the answers in allow, or false with
   the fault in why. */
static bool read_content(yyjson_val *content, bool *allow, bool *left_out, text *why)
{
    yyjson_val *v;
    size_t i;
    const char *key;
    if (!yyjson_is_obj(content)) {
        text_puts(why, "the client's answer has no content object");
        return false;
    }
    for (i = 0; i < g.napps + g.nflags; i++) {
        key = i < g.napps ? g.apps[i].bundle_id : FLAGS[g.flags[i - g.napps]].name;
        v = yyjson_obj_get(content, key);
        if (v && !yyjson_is_bool(v)) {
            text_putf(why, "the client's answer for %s is not true or false", key);
            return false;
        }
        allow[i] = v && yyjson_get_bool(v);
        left_out[i] = !v;
    }
    return true;
}

void approval_response(yyjson_val *msg)
{
    yyjson_val *id = yyjson_obj_get(msg, "id"), *result = yyjson_obj_get(msg, "result"),
               *error = yyjson_obj_get(msg, "error"), *action, *text_v;
    text why = { NULL, 0, 0 }, lasting = { NULL, 0, 0 };
    bool *allow, *left_out;
    char *shown;
    if (!g.asking || !g.eliciting || !str_is(id, g.elicit_id)) {
        shown = id ? yyjson_val_write(id, YYJSON_WRITE_ALLOW_INF_AND_NAN, NULL) : NULL;
        sys_log("ignored a response to %s: no elicitation of that id is waiting", shown ? shown : "null");
        free(shown);
        return;
    }
    g.eliciting = false;
    action = yyjson_obj_get(result, "action");
    if (error) {
        text_v = yyjson_obj_get(error, "message");
        if (yyjson_is_str(text_v)) text_putf(&why, "the client's prompt failed: %s", yyjson_get_str(text_v));
        else text_puts(&why, "the client's prompt failed");
        /* An error is no answer: the panel, while it is up, still may get
           one, until the timeout. */
        if (g.panel_open) {
            sys_log("request_access: %s; waiting for the panel", why.s);
            free(why.s);
            return;
        }
        deny_pending(why.s, false);
    } else if (!yyjson_is_str(action)) {
        deny_pending("the client's answer has no action", false);
    } else if (str_is(action, "decline")) {
        deny_pending("declined", false);
    } else if (str_is(action, "cancel")) {
        /* A cancel at once means the client could not ask (it announced
           elicitation and showed nothing), not that the person refused:
           the panel still may get an answer, until the timeout. */
        if (g.panel_open && sys_now() - g.elicit_sent < 1.0) {
            sys_log("request_access: client cancelled at once; waiting for the desktop panel");
            free(why.s);
            return;
        }
        deny_pending("cancelled", false);
    } else if (!str_is(action, "accept")) {
        text_puts(&why, "the client's answer has an unknown action: ");
        json_string(&why, yyjson_get_str(action), yyjson_get_len(action));
        deny_pending(why.s, false);
    } else {
        allow = malloc((g.napps + g.nflags + 1) * sizeof *allow);
        left_out = malloc((g.napps + g.nflags + 1) * sizeof *left_out);
        if (!allow || !left_out) abort();
        if (read_content(yyjson_obj_get(result, "content"), allow, left_out, &why)) {
            text_putf(&lasting, "not allowed in %s", g_session.client_name);
            apply(allow, left_out, lasting.s);
            free(lasting.s);
        } else {
            deny_pending(why.s, false);
        }
        free(allow);
        free(left_out);
    }
    free(why.s);
    sys_log("request_access: answered in the client (%s) after %.1f s",
            yyjson_is_str(action) ? yyjson_get_str(action) : error ? "error" : "no action", sys_now() - g.started);
    finish(BY_ELICITATION, "");
}

void approval_cancelled(yyjson_val *params)
{
    yyjson_val *rid = yyjson_obj_get(params, "requestId"), *id;
    if (!g.asking || !g.adopted || !rid) return;
    id = g.id ? yyjson_doc_get_root(g.id) : NULL;
    if (!id || !yyjson_equals(rid, id)) return;
    sys_log("request_access was cancelled while waiting for the person");
    withdraw(BY_NEITHER, "the request was cancelled");
    call_reset();
}

double approval_deadline(void) { return g.asking ? g.deadline : 0; }

void approval_fire(void)
{
    text why = { NULL, 0, 0 };
    if (!g.asking || sys_now() < g.deadline) return;
    text_putf(&why, "no answer within %g s", g_timeout);
    sys_log("request_access: timed out after %.1f s with no answer", sys_now() - g.started);
    deny_pending(why.s, false);
    finish(BY_TIMEOUT, why.s);
    free(why.s);
}

void approval_close_panel(void)
{
    if (!g.panel_open) return;
    g.panel_open = false;
    cu_panel_close();
}

void approval_withdraw(void)
{
    if (!g.asking) return;
    /* After a stop signal core_write sends nothing, so only end of input
       tells the client. */
    withdraw(BY_NEITHER, "the session is ending");
    call_reset();
}
