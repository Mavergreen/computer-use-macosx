/* A line-by-line port of mcp_server.py (tag 20261202.1). Each function names
   the Python function it ports. Python values are jv values, and every
   argument is read through the py_* helpers, so exceptions are raised where
   Python raises them. A handler returns a new result object, or NULL with the
   exception set. */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backend.h"
#include "json.h"
#include "py.h"
#include "server.h"
#include "sys.h"
#include "tools_json.h"

#define RAISED(e) ((e)->type[0] != 0)
#define EM_DASH "\xe2\x80\x94"

/* ---- Module state --------------------------------------------------------- */

static void (*g_write_line)(const char *, size_t);
static jv *g_tools;                 /* TOOLS */
static int g_apps_suffix_nonascii;  /* _APPS_SUFFIX holds non-ASCII bytes */
static double g_idle_unhide = 30.0; /* _IDLE_UNHIDE */
static int g_we_hid;                /* _we_hid */
static double g_last_activity;      /* _last_activity */
static int g_mouse_held;            /* _mouse_held */
/* Task 4 reads and writes these: */
static jv *g_last_shot;             /* _last_shot; NULL = None */
static jv *g_preferred_display;     /* _preferred_display; NULL = None */
static jv *g_prev_shot_display;     /* _prev_shot_display; NULL = None */

/* ---- Byte and UTF-16 string builders -------------------------------------- */

typedef struct { char *s; size_t n, cap; } sbuf;

/* port: mcp_server._call_tool (building the byte strings of str.format) */
static void sb_add(sbuf *b, const char *s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 64;
        while (cap < b->n + n + 1) cap *= 2;
        b->s = realloc(b->s, cap);
        if (!b->s) abort();
        b->cap = cap;
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}

/* port: mcp_server._call_tool (building the byte strings of str.format) */
static void sb_str(sbuf *b, const char *s) { sb_add(b, s, strlen(s)); }

/* port: mcp_server._call_tool (building the byte strings of str.format) */
static char *sb_done(sbuf *b)
{
    if (!b->s) sb_add(b, "", 0);
    return b->s;
}

typedef struct { uint16_t *u; size_t n, cap; } ubuf;

/* port: mcp_server._t_open_application (building the unicode of u'...'.format) */
static void ub_units(ubuf *b, const uint16_t *u, size_t n)
{
    if (b->n + n > b->cap) {
        size_t cap = b->cap ? b->cap : 64;
        while (cap < b->n + n) cap *= 2;
        b->u = realloc(b->u, cap * sizeof *b->u);
        if (!b->u) abort();
        b->cap = cap;
    }
    if (n) memcpy(b->u + b->n, u, n * sizeof *u);
    b->n += n;
}

/* port: mcp_server._t_open_application (building the unicode of u'...'.format) */
static void ub_jv(ubuf *b, const jv *str) { ub_units(b, jv_str_units(str), jv_str_len(str)); }

/* port: mcp_server._t_open_application (building the unicode of u'...'.format) */
static jv *S(const char *utf8)
{
    jv *v = jv_str_utf8(utf8);
    if (!v) abort();
    return v;
}

/* port: mcp_server._t_open_application (building the unicode of u'...'.format) */
static void ub_utf8(ubuf *b, const char *utf8)
{
    jv *v = S(utf8);
    ub_jv(b, v);
    jv_unref(v);
}

/* port: mcp_server._t_open_application (building the unicode of u'...'.format) */
static jv *ub_done(ubuf *b)
{
    jv *v = jv_str_u16(b->u, b->n);
    free(b->u);
    b->u = NULL;
    b->n = b->cap = 0;
    return v;
}

/* port: mcp_server._t_open_application (building the unicode of u'...'.format) */
static void ub_free(ubuf *b)
{
    free(b->u);
    b->u = NULL;
    b->n = b->cap = 0;
}

/* ---- Python builtins the handlers lean on --------------------------------- */

/* port: mcp_server._call_tool (repr() of a value, as "{0}".format shows a list or dict) */
static void repr_into(sbuf *b, const jv *v)
{
    char buf[32], *s;
    size_t i;
    switch (jv_kind_of(v)) {
    case JV_NULL: sb_str(b, "None"); break;
    case JV_BOOL: sb_str(b, jv_bool_val(v) ? "True" : "False"); break;
    case JV_INT: snprintf(buf, sizeof buf, "%lld", jv_int_val(v)); sb_str(b, buf); break;
    case JV_LONG: sb_str(b, jv_long_text(v)); sb_str(b, "L"); break;
    case JV_FLOAT: s = py_float_repr(jv_float_val(v)); sb_str(b, s); free(s); break;
    case JV_STR: s = py_repr_unicode(v); sb_str(b, s); free(s); break;
    case JV_ARR:
        sb_str(b, "[");
        for (i = 0; i < jv_arr_len(v); i++) {
            if (i) sb_str(b, ", ");
            repr_into(b, jv_arr_get(v, i));
        }
        sb_str(b, "]");
        break;
    case JV_OBJ:
        /* Python shows a dict in hash order; this is insertion order. */
        sb_str(b, "{");
        for (i = 0; i < jv_obj_len(v); i++) {
            if (i) sb_str(b, ", ");
            repr_into(b, jv_obj_key(v, i));
            sb_str(b, ": ");
            repr_into(b, jv_obj_val(v, i));
        }
        sb_str(b, "}");
        break;
    }
}

/* port: mcp_server._call_tool (str() of a non-string "{0}".format argument; ASCII) */
static void str_into(sbuf *b, const jv *v)
{
    char buf[40];
    double x;
    switch (jv_kind_of(v)) {
    case JV_LONG: sb_str(b, jv_long_text(v)); break;
    case JV_FLOAT:
        /* float.__str__: '%.12g', with '.0' added to integral results. */
        x = jv_float_val(v);
        if (isnan(x)) sb_str(b, "nan");
        else if (isinf(x)) sb_str(b, x > 0 ? "inf" : "-inf");
        else {
            snprintf(buf, sizeof buf, "%.12g", x);
            sb_str(b, buf);
            if (!strpbrk(buf, ".e")) sb_str(b, ".0");
        }
        break;
    default: repr_into(b, v); break;
    }
}

/* port: mcp_server._call_tool (one "{0}" field of str.format or unicode.format).
   A unicode argument to a byte-string format must be ASCII. */
static int fmt_arg(ubuf *u, const jv *v, int unicode_fmt, cu_exc *e)
{
    sbuf b = { NULL, 0, 0 };
    if (jv_kind_of(v) == JV_STR) {
        if (!unicode_fmt && !py_ascii_check(v, e)) return 0;
        ub_jv(u, v);
        return 1;
    }
    str_into(&b, v);
    ub_utf8(u, sb_done(&b));
    free(b.s);
    return 1;
}

/* port: mcp_server._t_type (len()) */
static int py_len(const jv *v, long long *out, cu_exc *e)
{
    switch (jv_kind_of(v)) {
    case JV_STR: *out = (long long)jv_str_len(v); return 1;
    case JV_ARR: *out = (long long)jv_arr_len(v); return 1;
    case JV_OBJ: *out = (long long)jv_obj_len(v); return 1;
    default:
        cu_raise(e, "TypeError", "object of type '%s' has no len()", py_type_name(v));
        return 0;
    }
}

/* port: mcp_server._t_request_access (iter(): the items a for loop would see) */
static jv *py_iter(const jv *v, cu_exc *e)
{
    jv *out;
    size_t i;
    switch (jv_kind_of(v)) {
    case JV_ARR:
        return jv_ref((jv *)v);
    case JV_STR:
        out = jv_arr();
        for (i = 0; i < jv_str_len(v); i++) jv_arr_push(out, jv_str_u16(jv_str_units(v) + i, 1));
        return out;
    case JV_OBJ:
        /* Python iterates a dict in hash order; this is insertion order. */
        out = jv_arr();
        for (i = 0; i < jv_obj_len(v); i++) jv_arr_push(out, jv_ref(jv_obj_key(v, i)));
        return out;
    default:
        cu_raise(e, "TypeError", "'%s' object is not iterable", py_type_name(v));
        return NULL;
    }
}

/* port: mcp_server._t_left_mouse_down (p["x"] as the number cu receives) */
static double num_val(const jv *v)
{
    switch (jv_kind_of(v)) {
    case JV_BOOL: case JV_INT: return (double)jv_int_val(v);
    case JV_LONG: return strtod(jv_long_text(v), NULL);
    case JV_FLOAT: return jv_float_val(v);
    default: return NAN;
    }
}

/* port: mcp_server._host_focus_block (front == cu.HOST_BUNDLE).
   Python 2 finds a unicode string unequal to a non-ASCII byte string. */
static int ustr_eq_bytes(const jv *v, const char *bytes)
{
    const char *p;
    for (p = bytes; *p; p++)
        if ((unsigned char)*p >= 0x80) return 0;
    return jv_str_eq(v, bytes);
}

/* port: mcp_server.text_result */
static jv *text_result(jv *text, int is_error)
{
    jv *item = jv_obj(), *content = jv_arr(), *r = jv_obj();
    jv_obj_set(item, "text", text);
    jv_obj_set(item, "type", S("text"));
    jv_arr_push(content, item);
    jv_obj_set(r, "content", content);
    jv_obj_set(r, "isError", jv_bool(is_error));
    return r;
}

/* port: mcp_server.text_result (of a byte-string literal) */
static jv *text_result_s(const char *utf8, int is_error) { return text_result(S(utf8), is_error); }

/* port: mcp_server.send */
static void send_obj(const jv *obj)
{
    size_t n;
    char *s = json_dump_send(obj, &n);
    if (g_write_line) g_write_line(s, n);
    sys_log("-> %.*s", (int)(n > 400 ? 400 : n), s);
    free(s);
}

/* port: mcp_server.send (has json.dumps a unicode chunk to join?) */
static int has_unicode(const jv *v)
{
    size_t i;
    switch (jv_kind_of(v)) {
    case JV_STR: return 1;
    case JV_ARR:
        for (i = 0; i < jv_arr_len(v); i++)
            if (has_unicode(jv_arr_get(v, i))) return 1;
        return 0;
    case JV_OBJ: return jv_obj_len(v) != 0;   /* JSON object keys are unicode */
    default: return 0;
    }
}

/* port: mcp_server.send, for a tools/call reply whose text is a byte string
   with non-ASCII bytes (an exception message such as float(u'\xe9')'s).
   json.dumps(ensure_ascii=False) keeps byte strings as they are, and ''.join
   decodes them as ASCII only when another chunk is unicode, which raises
   UnicodeDecodeError. Every key and literal in the reply is a byte string,
   so only a string inside the id can be such a chunk. Returns 1 if send
   raises. */
static int send_bytes_reply(const jv *mid, const char *text, size_t n)
{
    uint16_t *units;
    jv *reply, *result;
    char *s, *out;
    size_t len, i, k;
    if (has_unicode(mid)) {
        sys_log("fatal: UnicodeDecodeError: 'ascii' codec can't decode the reply");
        return 1;
    }
    units = malloc((n ? n : 1) * sizeof *units);
    if (!units) abort();
    for (i = 0; i < n; i++) units[i] = (unsigned char)text[i];
    result = text_result(jv_str_u16(units, n), 1);
    free(units);
    reply = jv_obj();
    jv_obj_set(reply, "jsonrpc", S("2.0"));
    jv_obj_set(reply, "id", jv_ref((jv *)mid));
    jv_obj_set(reply, "result", result);
    s = json_dump_send(reply, &len);
    jv_unref(reply);
    /* The dump is ASCII except for the text's bytes 0x80..0xFF, each now
       two bytes of UTF-8 (C2 or C3, then a continuation byte). Undo that. */
    out = malloc(len + 1);
    if (!out) abort();
    for (i = k = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c == 0xC2 || c == 0xC3) && i + 1 < len) {
            out[k++] = (char)(((c & 0x03) << 6) | ((unsigned char)s[i + 1] & 0x3F));
            i++;
        } else {
            out[k++] = (char)c;
        }
    }
    if (g_write_line) g_write_line(out, k);
    sys_log("-> %.*s", (int)(k > 400 ? 400 : k), out);
    free(out);
    free(s);
    return 0;
}

/* ---- Helpers used by dispatch --------------------------------------------- */

/* port: mcp_server._touch_activity */
static void touch_activity(void) { g_last_activity = sys_now(); }

/* port: mcp_server._host_focus_block ("cu.host_display_name() or
   cu.HOST_BUNDLE" as a unicode.format argument) */
static int host_name_into(ubuf *u, cu_exc *e)
{
    const char *host = cu_host_bundle();
    const char *p;
    jv *name = cu_host_display_name(e);
    int ok;
    if (!name) return 0;
    if (py_truthy(name)) {
        ok = fmt_arg(u, name, 1, e);
        jv_unref(name);
        return ok;
    }
    jv_unref(name);
    if (!host) {
        ub_utf8(u, "None");
        return 1;
    }
    for (p = host; *p; p++) {
        if ((unsigned char)*p >= 0x80) {
            cu_raise(e, "UnicodeDecodeError",
                     "'ascii' codec can't decode byte 0x%02x in position %d: ordinal not in range(128)",
                     (unsigned char)*p, (int)(p - host));
            return 0;
        }
    }
    ub_utf8(u, host);
    return 1;
}

/* port: mcp_server._ensure_host_hidden. Returns 1 or 0 as Python's True or
   False, or -1 with the exception set. */
static int ensure_host_hidden(cu_exc *e)
{
    const char *host = cu_host_bundle();
    const char *ids[1];
    cu_exc inner = { { 0 }, NULL };
    jv *wins, *items = NULL, *r, *hidden;
    int visible = 0, hid;
    size_t i;
    if (!host || !*host) return 0;
    ids[0] = host;
    /* try: visible = any(w["layer"] == 0 for w in ...) except Exception: True */
    wins = cu_list_window_locations(ids, 1, &inner);
    if (wins) items = py_iter(wins, &inner);
    if (!items) {
        visible = 1;
    } else {
        for (i = 0; i < jv_arr_len(items); i++) {
            jv *layer = py_getitem(jv_arr_get(items, i), "layer", &inner);
            if (!layer) {
                visible = 1;
                break;
            }
            switch (jv_kind_of(layer)) {
            case JV_BOOL: case JV_INT: visible = jv_int_val(layer) == 0; break;
            case JV_FLOAT: visible = jv_float_val(layer) == 0.0; break;
            default: visible = 0; break;
            }
            jv_unref(layer);
            if (visible) break;
        }
    }
    jv_unref(items);
    jv_unref(wins);
    cu_exc_clear(&inner);

    r = cu_hide_host(e);
    if (!r) return -1;
    hidden = py_get(r, "hidden", NULL, e);
    if (!hidden) {
        jv_unref(r);
        return -1;
    }
    if (py_truthy(hidden)) g_we_hid = 1;
    jv_unref(hidden);
    if (visible) sys_sleep(0.15);
    hid = 0;
    if (visible) {
        hidden = py_get(r, "hidden", NULL, e);
        hid = py_truthy(hidden);
        jv_unref(hidden);
    }
    jv_unref(r);
    return visible && hid;
}

/* port: mcp_server._idle_tick */
int server_idle_tick(void)
{
    cu_exc e = { { 0 }, NULL };
    jv *r;
    if (g_we_hid && sys_now() - g_last_activity > g_idle_unhide) {
        r = cu_unhide_host(&e);
        if (!r) {
            sys_log("fatal: %s: %s", e.type, e.msg ? e.msg : "");
            cu_exc_clear(&e);
            return 1;
        }
        jv_unref(r);
        g_we_hid = 0;
    }
    return 0;
}

/* port: mcp_server._unhide_on_exit */
void server_unhide_on_exit(void)
{
    cu_exc e = { { 0 }, NULL };
    if (g_we_hid) {
        jv_unref(cu_unhide_host(&e));
        cu_exc_clear(&e);
        g_we_hid = 0;
    }
}

/* port: mcp_server._host_focus_block. Returns 0 with the exception set, or 1
   with *blk the isError result or NULL (None). */
static int host_focus_block(const char *action, jv **blk, cu_exc *e)
{
    const char *host = cu_host_bundle();
    jv *front;
    ubuf u = { NULL, 0, 0 };
    (void)action;
    *blk = NULL;
    if (!host || !*host) return 1;
    front = cu_frontmost_bundle(e);
    if (!front) return 0;
    if (py_truthy(front) && ustr_eq_bytes(front, host)) {
        ub_utf8(&u, "\"");
        if (!host_name_into(&u, e)) {
            ub_free(&u);
            jv_unref(front);
            return 0;
        }
        ub_utf8(&u, "\" is not in the allowed applications and is currently in front. "
                    "It is the terminal hosting this client session, so this input would "
                    "be delivered to the client session itself. Bring your target "
                    "application to the front first (e.g. with open_application), then "
                    "retry.");
        *blk = text_result(ub_done(&u), 1);
    }
    jv_unref(front);
    return 1;
}

/* port: mcp_server._host_point_block. Returns as host_focus_block does. */
static int host_point_block(const char *action, double sx, double sy, jv **blk, cu_exc *e)
{
    const char *host = cu_host_bundle();
    ubuf u = { NULL, 0, 0 };
    int hit;
    *blk = NULL;
    if (!host || !*host) return 1;
    hit = cu_host_window_at_point(sx, sy, e);
    if (RAISED(e)) return 0;
    if (hit) {
        ub_utf8(&u, action);
        ub_utf8(&u, " at these coordinates would land on \"");
        if (!host_name_into(&u, e)) {
            ub_free(&u);
            return 0;
        }
        ub_utf8(&u, "\", which is not in the allowed applications " EM_DASH " it is the "
                    "terminal hosting this client session, auto-hidden in screenshots but "
                    "still on screen at that location. To interact with what the screenshot "
                    "shows there, bring the target application forward with open_application, "
                    "take a fresh screenshot, and retry.");
        *blk = text_result(ub_done(&u), 1);
    }
    return 1;
}

/* ---- Per-tool handlers ---------------------------------------------------- */

typedef jv *(*handler_fn)(const jv *args, cu_exc *e);

/* port: mcp_server._t_request_access (the {"app": a, "tier": "full"} list) */
static jv *granted_list(const jv *items, const char *key, cu_exc *e)
{
    jv *granted = jv_arr(), *g, *app;
    size_t i;
    for (i = 0; i < jv_arr_len(items); i++) {
        if (key) {
            app = py_getitem(jv_arr_get(items, i), key, e);
            if (!app) {
                jv_unref(granted);
                return NULL;
            }
        } else {
            app = jv_ref(jv_arr_get(items, i));
        }
        g = jv_obj();
        jv_obj_set(g, "tier", S("full"));
        jv_obj_set(g, "app", app);
        jv_arr_push(granted, g);
    }
    return granted;
}

/* port: mcp_server._t_request_access */
static jv *t_request_access(const jv *args, cu_exc *e)
{
    jv *apps, *items, *granted, *obj, *r;
    char *text;
    apps = py_get(args, "apps", NULL, e);
    if (!apps) return NULL;
    if (!py_truthy(apps)) {
        jv_unref(apps);
        apps = jv_arr();
    }
    items = py_iter(apps, e);
    jv_unref(apps);
    if (!items) return NULL;
    granted = granted_list(items, NULL, e);
    jv_unref(items);
    obj = jv_obj();
    jv_obj_set(obj, "note", S("Mavericks port: no per-app enforcement; all apps auto-granted."));
    jv_obj_set(obj, "granted", granted);
    jv_obj_set(obj, "screenshotFiltering", S("none"));
    jv_obj_set(obj, "denied", jv_arr());
    text = json_dump_py(obj, 0);
    jv_unref(obj);
    r = text_result_s(text, 0);
    free(text);
    return r;
}

/* port: mcp_server._t_type */
static jv *t_type(const jv *args, cu_exc *e)
{
    jv *blk, *text;
    long long n;
    char buf[64];
    int hidden;
    if (!host_focus_block("type", &blk, e)) return NULL;
    if (blk) return blk;
    hidden = ensure_host_hidden(e);
    if (hidden < 0) return NULL;
    text = py_getitem(args, "text", e);
    if (!text) return NULL;
    cu_type_text(text, e);
    if (RAISED(e) || !py_len(text, &n, e)) {
        jv_unref(text);
        return NULL;
    }
    jv_unref(text);
    snprintf(buf, sizeof buf, "Typed %lld grapheme(s).", n);
    return text_result_s(buf, 0);
}

/* port: mcp_server._t_key */
static jv *t_key(const jv *args, cu_exc *e)
{
    jv *blk, *rep, *text;
    long long repeat;
    int rc;
    if (!host_focus_block("key", &blk, e)) return NULL;
    if (blk) return blk;
    if (ensure_host_hidden(e) < 0) return NULL;
    rep = py_get(args, "repeat", jv_int(1), e);
    if (!rep) return NULL;
    /* rc 2: int() gave a long; cu.key receives it, clamped here to int64. */
    rc = py_int(rep, &repeat, e);
    jv_unref(rep);
    if (!rc) return NULL;
    text = py_getitem(args, "text", e);
    if (!text) return NULL;
    cu_key(text, repeat, e);
    jv_unref(text);
    if (RAISED(e)) return NULL;
    return text_result_s("Key pressed.", 0);
}

/* port: mcp_server._t_open_application */
static jv *t_open_application(const jv *args, cu_exc *e)
{
    jv *app, *r, *flag, *note;
    ubuf u = { NULL, 0, 0 };
    int ok;
    app = py_getitem(args, "app", e);
    if (!app) return NULL;
    r = cu_open_application(app, e);
    if (!r) goto fail;
    flag = py_get(r, "launched", NULL, e);
    if (!flag) goto fail;
    ok = py_truthy(flag);
    jv_unref(flag);
    if (!ok) {
        ub_utf8(&u, "Could not open \"");
        if (!fmt_arg(&u, app, 1, e)) goto fail;
        ub_utf8(&u, "\". Check the name or bundle id " EM_DASH " installed apps are listed in "
                    "the request_access schema.");
        jv_unref(r);
        jv_unref(app);
        return text_result(ub_done(&u), 1);
    }
    ub_utf8(&u, "Opened \"");
    if (!fmt_arg(&u, app, 1, e)) goto fail;
    ub_utf8(&u, "\".");
    flag = py_get(r, "activated", NULL, e);
    if (!flag) goto fail;
    ok = py_truthy(flag);
    jv_unref(flag);
    if (!ok) {
        note = py_get(r, "note", S("Not yet confirmed frontmost; verify with a screenshot before typing."), e);
        if (!note) goto fail;
        /* u" " + note */
        if (jv_kind_of(note) != JV_STR) {
            cu_raise(e, "TypeError", "coercing to Unicode: need string or buffer, %s found",
                     py_type_name(note));
            jv_unref(note);
            goto fail;
        }
        ub_utf8(&u, " ");
        ub_jv(&u, note);
        jv_unref(note);
    }
    jv_unref(r);
    jv_unref(app);
    return text_result(ub_done(&u), 0);
fail:
    ub_free(&u);
    jv_unref(r);
    jv_unref(app);
    return NULL;
}

/* port: mcp_server._t_list_granted_applications */
static jv *t_list_granted_applications(const jv *args, cu_exc *e)
{
    jv *running, *items, *granted, *flags, *obj, *r;
    char *text;
    (void)args;
    running = cu_list_running_applications(e);
    if (!running) return NULL;
    items = py_iter(running, e);
    jv_unref(running);
    if (!items) return NULL;
    granted = granted_list(items, "bundleId", e);
    jv_unref(items);
    if (!granted) return NULL;
    flags = jv_obj();
    jv_obj_set(flags, "systemKeyCombos", jv_bool(1));
    jv_obj_set(flags, "clipboardWrite", jv_bool(1));
    jv_obj_set(flags, "clipboardRead", jv_bool(1));
    obj = jv_obj();
    jv_obj_set(obj, "note", S("Mavericks port: every running app reported as granted."));
    jv_obj_set(obj, "grantFlags", flags);
    jv_obj_set(obj, "granted", granted);
    jv_obj_set(obj, "screenshotFiltering", S("none"));
    jv_obj_set(obj, "coordinateMode", S("pixels"));
    text = json_dump_py(obj, 2);
    jv_unref(obj);
    r = text_result_s(text, 0);
    free(text);
    return r;
}

/* port: mcp_server._t_read_clipboard */
static jv *t_read_clipboard(const jv *args, cu_exc *e)
{
    jv *text;
    (void)args;
    text = cu_read_clipboard(e);
    if (!text) return NULL;
    return text_result(text, 0);
}

/* port: mcp_server._t_write_clipboard */
static jv *t_write_clipboard(const jv *args, cu_exc *e)
{
    jv *text = py_getitem(args, "text", e);
    if (!text) return NULL;
    cu_write_clipboard(text, e);
    jv_unref(text);
    if (RAISED(e)) return NULL;
    return text_result_s("Clipboard written.", 0);
}

/* port: mcp_server._t_wait */
static jv *t_wait(const jv *args, cu_exc *e)
{
    jv *dur, *ms_f;
    double sec;
    long long ms;
    char buf[64], *g;
    int ok;
    dur = py_getitem(args, "duration", e);
    if (!dur) return NULL;
    ok = py_float(dur, &sec, e);
    jv_unref(dur);
    if (!ok) {
        /* except (TypeError, ValueError); UnicodeEncodeError is a ValueError */
        if (strcmp(e->type, "TypeError") == 0 || strcmp(e->type, "ValueError") == 0 ||
            strcmp(e->type, "UnicodeEncodeError") == 0) {
            cu_exc_clear(e);
            return text_result_s("duration must be a number", 1);
        }
        return NULL;
    }
    if (sec < 0) return text_result_s("duration must be non-negative", 1);
    if (sec > 100) return text_result_s("duration is too long. Duration is in seconds.", 1);
    ms_f = jv_float(sec * 1000);
    ok = py_int(ms_f, &ms, e);   /* NaN raises; 0..100000 is never a long */
    jv_unref(ms_f);
    if (!ok) return NULL;
    cu_wait(ms, e);
    if (RAISED(e)) return NULL;
    g = py_format_g(sec);
    snprintf(buf, sizeof buf, "Waited %ss.", g);
    free(g);
    return text_result_s(buf, 0);
}

/* port: mcp_server._t_hold_key */
static jv *t_hold_key(const jv *args, cu_exc *e)
{
    jv *blk, *dur, *text;
    double sec;
    int ok;
    if (!host_focus_block("hold_key", &blk, e)) return NULL;
    if (blk) return blk;
    if (ensure_host_hidden(e) < 0) return NULL;
    dur = py_getitem(args, "duration", e);
    if (!dur) return NULL;
    ok = py_float(dur, &sec, e);
    jv_unref(dur);
    if (!ok) return NULL;
    /* min(100, max(0, sec)): Python keeps the first argument unless the
       second compares strictly beyond it, so NaN gives 0. */
    sec = sec > 0 ? sec : 0;
    sec = sec < 100 ? sec : 100;
    text = py_getitem(args, "text", e);
    if (!text) return NULL;
    cu_hold_key(text, sec, e);
    jv_unref(text);
    if (RAISED(e)) return NULL;
    return text_result_s("Key held.", 0);
}

/* port: mcp_server._t_left_mouse_down */
static jv *t_left_mouse_down(const jv *args, cu_exc *e)
{
    jv *blk, *p, *x, *y;
    int ok;
    (void)args;
    if (!host_focus_block("left_mouse_down", &blk, e)) return NULL;
    if (blk) return blk;
    if (g_mouse_held)
        return text_result_s("The left mouse button is already held. Call left_mouse_up to release it first.", 1);
    if (ensure_host_hidden(e) < 0) return NULL;
    p = cu_cursor_position(e);
    if (!p) return NULL;
    x = py_getitem(p, "x", e);
    y = x ? py_getitem(p, "y", e) : NULL;
    ok = y && host_point_block("Pressing the mouse button", num_val(x), num_val(y), &blk, e);
    jv_unref(x);
    jv_unref(y);
    jv_unref(p);
    if (!ok) return NULL;
    if (blk) return blk;
    cu_left_mouse_down(e);
    if (RAISED(e)) return NULL;
    g_mouse_held = 1;
    return text_result_s("Mouse button pressed.", 0);
}

/* port: mcp_server._t_left_mouse_up */
static jv *t_left_mouse_up(const jv *args, cu_exc *e)
{
    (void)args;
    cu_left_mouse_up(e);
    if (RAISED(e)) return NULL;
    g_mouse_held = 0;
    return text_result_s("Mouse button released.", 0);
}

/* port: mcp_server.HANDLERS. A NULL slot is a handler Task 4 ports:
   screenshot, zoom, the clicks, scroll, left_click_drag, mouse_move,
   switch_display, cursor_position and computer_batch. */
static const struct { const char *name; handler_fn fn; } HANDLERS[] = {
    { "request_access",            t_request_access },
    { "screenshot",                NULL },
    { "zoom",                      NULL },
    { "left_click",                NULL },
    { "right_click",               NULL },
    { "middle_click",              NULL },
    { "double_click",              NULL },
    { "triple_click",              NULL },
    { "type",                      t_type },
    { "key",                       t_key },
    { "scroll",                    NULL },
    { "left_click_drag",           NULL },
    { "mouse_move",                NULL },
    { "open_application",          t_open_application },
    { "switch_display",            NULL },
    { "list_granted_applications", t_list_granted_applications },
    { "read_clipboard",            t_read_clipboard },
    { "write_clipboard",           t_write_clipboard },
    { "wait",                      t_wait },
    { "cursor_position",           NULL },
    { "hold_key",                  t_hold_key },
    { "left_mouse_down",           t_left_mouse_down },
    { "left_mouse_up",             t_left_mouse_up },
    { "computer_batch",            NULL },
};

/* port: mcp_server._call_tool */
static jv *call_tool(const jv *name, const jv *args, cu_exc *e)
{
    size_t i, n = sizeof HANDLERS / sizeof HANDLERS[0];
    int found = -1;
    ubuf u = { NULL, 0, 0 };
    jv *empty, *r;
    /* HANDLERS.get(name) */
    if (jv_kind_of(name) == JV_ARR || jv_kind_of(name) == JV_OBJ) {
        cu_raise(e, "TypeError", "unhashable type: '%s'", py_type_name(name));
        return NULL;
    }
    for (i = 0; i < n && found < 0; i++)
        if (jv_str_eq(name, HANDLERS[i].name)) found = (int)i;
    if (found < 0) {
        ub_utf8(&u, "unknown tool: ");
        if (!fmt_arg(&u, name, 0, e)) {
            ub_free(&u);
            return NULL;
        }
        return text_result(ub_done(&u), 1);
    }
    if (!HANDLERS[found].fn) {
        cu_raise(e, "NotImplementedError", "%s is not ported yet (Task 4)", HANDLERS[found].name);
        return NULL;
    }
    if (py_truthy(args)) return HANDLERS[found].fn(args, e);
    empty = jv_obj();
    r = HANDLERS[found].fn(empty, e);
    jv_unref(empty);
    return r;
}

/* ---- main ----------------------------------------------------------------- */

/* port: mcp_server.main (the reply envelope) */
static jv *reply(const jv *mid, const char *key, jv *value)
{
    jv *r = jv_obj();
    jv_obj_set(r, "jsonrpc", S("2.0"));
    jv_obj_set(r, "id", jv_ref((jv *)mid));
    jv_obj_set(r, key, value);
    return r;
}

/* port: mcp_server.main (the "tools/call" branch). Returns 1 if an exception
   escapes it. */
static int tools_call(const jv *msg, const jv *mid, cu_exc *e)
{
    jv *p = NULL, *name = NULL, *args = NULL, *result, *out;
    cu_exc err = { { 0 }, NULL };
    sbuf text = { NULL, 0, 0 };
    int rc = 1, high = 0;
    size_t i;

    p = py_get(msg, "params", jv_obj(), e);
    if (!p) goto out;
    name = py_get(p, "name", NULL, e);
    if (!name) goto out;
    if (!py_truthy(name)) {
        jv_unref(name);
        name = S("");
    }
    args = py_get(p, "arguments", NULL, e);
    if (!args) goto out;
    if (!py_truthy(args)) {
        jv_unref(args);
        args = jv_obj();
    }
    touch_activity();
    result = call_tool(name, args, &err);
    if (!result) {
        /* log("tool error:", name, e, ...) runs str(name), which raises
           UnicodeEncodeError for non-ASCII unicode, inside the except. */
        if (jv_kind_of(name) == JV_STR && !py_ascii_check(name, e)) {
            sys_log("fatal: %s: %s", e->type, e->msg ? e->msg : "");
            goto out;
        }
        sys_log("tool error: %s: %s", err.type, err.msg ? err.msg : "");
        /* "{0}: {1}".format(type(e).__name__, e) is a byte string. */
        sb_str(&text, err.type);
        sb_str(&text, ": ");
        sb_str(&text, err.msg ? err.msg : "");
        for (i = 0; i < text.n; i++)
            if ((unsigned char)text.s[i] >= 0x80) high = 1;
        if (high) {
            touch_activity();
            rc = send_bytes_reply(mid, text.s, text.n);
            goto out;
        }
        result = text_result_s(text.s, 1);
    }
    touch_activity();
    out = reply(mid, "result", result);
    send_obj(out);
    jv_unref(out);
    rc = 0;
out:
    free(text.s);
    cu_exc_clear(&err);
    jv_unref(args);
    jv_unref(name);
    jv_unref(p);
    return rc;
}

/* port: mcp_server.main (one message of the loop). Returns 1 if an exception
   escapes the loop. */
static int dispatch(const jv *msg)
{
    cu_exc e = { { 0 }, NULL };
    jv *mid = NULL, *method = NULL, *p_in = NULL, *pv = NULL, *res, *info, *caps, *out, *err;
    ubuf u = { NULL, 0, 0 };
    int rc = 1;

    mid = py_get(msg, "id", NULL, &e);
    if (!mid) goto out;
    method = py_get(msg, "method", NULL, &e);
    if (!method) goto out;

    if (jv_str_eq(method, "initialize")) {
        p_in = py_get(msg, "params", NULL, &e);
        if (!p_in) goto out;
        if (!py_truthy(p_in)) {
            jv_unref(p_in);
            p_in = jv_obj();
        }
        pv = py_get(p_in, "protocolVersion", NULL, &e);
        if (!pv) goto out;
        if (!py_truthy(pv)) {
            jv_unref(pv);
            pv = S("2024-11-05");
        }
        info = jv_obj();
        jv_obj_set(info, "version", S("0.5.0"));
        jv_obj_set(info, "name", S("computer-use-macosx"));
        caps = jv_obj();
        jv_obj_set(caps, "tools", jv_obj());
        res = jv_obj();
        jv_obj_set(res, "serverInfo", info);
        jv_obj_set(res, "capabilities", caps);
        jv_obj_set(res, "protocolVersion", jv_ref(pv));
        out = reply(mid, "result", res);
        send_obj(out);
        jv_unref(out);
    } else if (jv_str_eq(method, "notifications/initialized")) {
        sys_log("initialized");
    } else if (jv_str_eq(method, "tools/list")) {
        if (g_apps_suffix_nonascii) {
            /* json.dumps joins the byte-string _APPS_SUFFIX with unicode. */
            sys_log("fatal: UnicodeDecodeError: 'ascii' codec can't decode the apps suffix");
            goto out;
        }
        res = jv_obj();
        jv_obj_set(res, "tools", jv_ref(g_tools));
        out = reply(mid, "result", res);
        send_obj(out);
        jv_unref(out);
    } else if (jv_str_eq(method, "tools/call")) {
        if (tools_call(msg, mid, &e)) goto out;
    } else if (jv_str_eq(method, "ping")) {
        out = reply(mid, "result", jv_obj());
        send_obj(out);
        jv_unref(out);
    } else if (jv_kind_of(mid) != JV_NULL) {
        ub_utf8(&u, "method not found: ");
        if (!fmt_arg(&u, method, 0, &e)) goto out;
        err = jv_obj();
        jv_obj_set(err, "message", ub_done(&u));
        jv_obj_set(err, "code", jv_int(-32601));
        out = reply(mid, "error", err);
        send_obj(out);
        jv_unref(out);
    }
    rc = 0;
out:
    if (rc && RAISED(&e)) sys_log("fatal: %s: %s", e.type, e.msg ? e.msg : "");
    ub_free(&u);
    cu_exc_clear(&e);
    jv_unref(pv);
    jv_unref(p_in);
    jv_unref(method);
    jv_unref(mid);
    return rc;
}

/* port: mcp_server.main (line = line.strip(); if not line: continue; json.loads) */
int server_handle_line(const char *bytes, size_t n)
{
    jv *msg;
    int rc;
    while (n && strchr(" \t\n\r\v\f", bytes[0]) && bytes[0]) {
        bytes++;
        n--;
    }
    while (n && strchr(" \t\n\r\v\f", bytes[n - 1]) && bytes[n - 1]) n--;
    if (!n) return 0;
    sys_log("<- %.*s", (int)(n > 400 ? 400 : n), bytes);
    msg = json_parse(bytes, n);
    if (!msg) {
        sys_log("parse error: line: %.*s", (int)(n > 200 ? 200 : n), bytes);
        return 0;
    }
    rc = dispatch(msg);
    jv_unref(msg);
    return rc;
}

/* port: mcp_server.send (sys.stdout) */
void server_set_output(void (*write_line)(const char *, size_t)) { g_write_line = write_line; }

/* ---- Import-time state ---------------------------------------------------- */

/* port: mcp_server._installed_apps (sorted() of byte strings) */
static int cmp_bytes(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* port: mcp_server._installed_apps. Returns the names; *count is at most 80. */
static char **installed_apps(size_t *count)
{
    const char *home = sys_home();
    char *user_dir, **seen = NULL, **entries;
    const char *dirs[3];
    size_t nseen = 0, d, i, k, len, ne;
    jv *names;
    user_dir = malloc(strlen(home) + sizeof "/Applications");
    if (!user_dir) abort();
    strcpy(user_dir, home);
    strcat(user_dir, "/Applications");
    dirs[0] = "/Applications";
    dirs[1] = "/Applications/Utilities";
    dirs[2] = user_dir;
    for (d = 0; d < 3; d++) {
        names = sys_listdir(dirs[d]);
        if (!names) continue;   /* except OSError: continue */
        ne = jv_arr_len(names);
        entries = malloc((ne ? ne : 1) * sizeof *entries);
        if (!entries) abort();
        for (i = 0; i < ne; i++) entries[i] = jv_str_to_utf8(jv_arr_get(names, i));
        jv_unref(names);
        qsort(entries, ne, sizeof *entries, cmp_bytes);
        for (i = 0; i < ne; i++) {
            len = strlen(entries[i]);
            if (len >= 4 && strcmp(entries[i] + len - 4, ".app") == 0) {
                entries[i][len - 4] = 0;
                for (k = 0; k < nseen; k++)
                    if (strcmp(seen[k], entries[i]) == 0) break;
                if (k == nseen) {
                    seen = realloc(seen, (nseen + 1) * sizeof *seen);
                    if (!seen) abort();
                    seen[nseen++] = entries[i];
                    continue;
                }
            }
            free(entries[i]);
        }
        free(entries);
    }
    free(user_dir);
    for (i = 80; i < nseen; i++) free(seen[i]);
    *count = nseen > 80 ? 80 : nseen;
    return seen;
}

/* port: mcp_server.TOOLS (with _APPS_AVAILABLE and _APPS_SUFFIX) */
static void init_tools(void)
{
    static const char marker[] = "@@APPS_SUFFIX@@";
    sbuf suffix = { NULL, 0, 0 }, json = { NULL, 0, 0 };
    char **apps, esc[8];
    size_t napps, i;
    const char *at;
    apps = installed_apps(&napps);
    if (napps) {
        sb_str(&suffix, " Available applications on this machine: ");
        for (i = 0; i < napps; i++) {
            if (i) sb_str(&suffix, ", ");
            sb_str(&suffix, apps[i]);
        }
        sb_str(&suffix, ".");
    }
    for (i = 0; i < napps; i++) free(apps[i]);
    free(apps);
    sb_done(&suffix);
    g_apps_suffix_nonascii = 0;
    for (i = 0; i < suffix.n; i++)
        if ((unsigned char)suffix.s[i] >= 0x80) g_apps_suffix_nonascii = 1;
    /* Splice the suffix into the JSON string literal that holds it. */
    at = strstr(TOOLS_JSON, marker);
    if (!at) abort();
    sb_add(&json, TOOLS_JSON, (size_t)(at - TOOLS_JSON));
    for (i = 0; i < suffix.n; i++) {
        unsigned char c = (unsigned char)suffix.s[i];
        if (c == '"' || c == '\\') {
            esc[0] = '\\';
            esc[1] = (char)c;
            sb_add(&json, esc, 2);
        } else if (c < 0x20) {
            snprintf(esc, sizeof esc, "\\u%04x", c);
            sb_str(&json, esc);
        } else {
            sb_add(&json, (const char *)&suffix.s[i], 1);
        }
    }
    sb_str(&json, at + sizeof marker - 1);
    jv_unref(g_tools);
    g_tools = json_parse(json.s, json.n);
    if (!g_tools) abort();
    free(json.s);
    free(suffix.s);
}

/* port: mcp_server._IDLE_UNHIDE (and the rest of the module level, in import order) */
int server_init(void)
{
    cu_exc e = { { 0 }, NULL };
    const char *idle;
    cu_backend_init();
    g_last_shot = NULL;
    g_preferred_display = NULL;
    g_prev_shot_display = NULL;
    g_mouse_held = 0;
    init_tools();
    idle = getenv("CU_MAVERICKS_UNHIDE_IDLE");
    if (!py_float_bytes(idle ? idle : "30", &g_idle_unhide, &e)) {
        sys_log("fatal: %s: %s", e.type, e.msg ? e.msg : "");
        cu_exc_clear(&e);
        return 1;
    }
    g_we_hid = 0;
    g_last_activity = sys_now();
    return 0;
}
