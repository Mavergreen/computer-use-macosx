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

/* src/sys_files.c: os.listdir as jv strings, for this file until Task 5. */
jv *sys_listdir_jv(const char *path);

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
static jv *g_last_shot;             /* _last_shot; NULL = None */
static jv *g_preferred_display;     /* _preferred_display; NULL = None */
static jv *g_prev_shot_display;     /* _prev_shot_display; NULL = None */
/* Set when a handler's result text is a byte string holding bytes
   0x80..0xFF, stored one unit per byte; send() then writes those bytes. */
static int g_raw_text;

/* ---- Byte and UTF-16 string builders -------------------------------------- */

typedef struct { char *s; size_t n, cap; } sbuf;

/* helper: byte-buffer append for mcp_server._call_tool (building the byte strings of str.format) */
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

/* helper: byte-buffer append of a C string for mcp_server._call_tool (building the byte strings of str.format) */
static void sb_str(sbuf *b, const char *s) { sb_add(b, s, strlen(s)); }

/* helper: byte-buffer finish for mcp_server._call_tool (building the byte strings of str.format) */
static char *sb_done(sbuf *b)
{
    if (!b->s) sb_add(b, "", 0);
    return b->s;
}

typedef struct { uint16_t *u; size_t n, cap; } ubuf;

/* helper: unicode-buffer append of UTF-16 units for mcp_server._t_open_application (building the unicode of u'...'.format) */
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

/* helper: unicode-buffer append of a JSON string for mcp_server._t_open_application (building the unicode of u'...'.format) */
static void ub_jv(ubuf *b, const jv *str) { ub_units(b, jv_str_units(str), jv_str_len(str)); }

/* helper: JSON string from UTF-8 for mcp_server._t_open_application (building the unicode of u'...'.format) */
static jv *S(const char *utf8)
{
    jv *v = jv_str_utf8(utf8);
    if (!v) abort();
    return v;
}

/* helper: unicode-buffer append of UTF-8 for mcp_server._t_open_application (building the unicode of u'...'.format) */
static void ub_utf8(ubuf *b, const char *utf8)
{
    jv *v = S(utf8);
    ub_jv(b, v);
    jv_unref(v);
}

/* helper: unicode-buffer finish for mcp_server._t_open_application (building the unicode of u'...'.format) */
static jv *ub_done(ubuf *b)
{
    jv *v = jv_str_u16(b->u, b->n);
    free(b->u);
    b->u = NULL;
    b->n = b->cap = 0;
    return v;
}

/* helper: unicode-buffer free for mcp_server._t_open_application (building the unicode of u'...'.format) */
static void ub_free(ubuf *b)
{
    free(b->u);
    b->u = NULL;
    b->n = b->cap = 0;
}

/* ---- Python builtins the handlers lean on --------------------------------- */

/* helper: repr() into a byte buffer for mcp_server._call_tool (repr() of a value, as "{0}".format shows a list or dict) */
static void repr_into(sbuf *b, const jv *v)
{
    char *s = py_repr(v);
    sb_str(b, s);
    free(s);
}

/* helper: str() into a byte buffer for mcp_server._call_tool (str() of a non-string "{0}".format argument; ASCII) */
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

/* helper: one format field into a unicode buffer for mcp_server._call_tool (one "{0}" field of str.format or unicode.format).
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

/* helper: len() for mcp_server._t_type (len()) */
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

/* helper: iter() for mcp_server._t_request_access (iter(): the items a for loop would see) */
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

/* helper: a JSON number as a double for mcp_server._t_left_mouse_down (p["x"] as the number cu receives) */
static double num_val(const jv *v)
{
    switch (jv_kind_of(v)) {
    case JV_BOOL: case JV_INT: return (double)jv_int_val(v);
    case JV_LONG: return strtod(jv_long_text(v), NULL);
    case JV_FLOAT: return jv_float_val(v);
    default: return NAN;
    }
}

/* helper: unicode == byte-string comparison for mcp_server._host_focus_block (front == cu.HOST_BUNDLE).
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

/* helper: text_result of a literal for mcp_server.text_result (of a byte-string literal) */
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

/* helper: unicode-chunk check for mcp_server.send (has json.dumps a unicode chunk to join?) */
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

/* helper: image-block check for mcp_server.send (does the reply hold an image block? Its base64
   data is unicode, as cu_actions returns it) */
static int has_image(const jv *result)
{
    const jv *content = jv_obj_get(result, "content");
    size_t i;
    for (i = 0; i < jv_arr_len(content); i++)
        if (jv_str_eq(jv_obj_get(jv_arr_get(content, i), "type"), "image")) return 1;
    return 0;
}

/* helper: byte-string reply sender for mcp_server.send, for a tools/call reply whose text is a byte string
   with non-ASCII bytes (an exception message such as float(u'\xe9')'s, or
   a computer_batch summary quoting one), stored one unit per byte.
   json.dumps(ensure_ascii=False) keeps byte strings as they are, and
   ''.join decodes them as ASCII only when another chunk is unicode, which
   raises UnicodeDecodeError. Every key and literal in the reply is a byte
   string, so only a string inside the id, or an image's base64 data, can be
   such a chunk. Takes result. Returns 1 if send raises. */
static int send_raw_reply(const jv *mid, jv *result)
{
    jv *reply;
    char *s, *out;
    size_t len, i, k;
    if (has_unicode(mid) || has_image(result)) {
        jv_unref(result);
        sys_log("fatal: UnicodeDecodeError: 'ascii' codec can't decode the reply");
        return 1;
    }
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

/* helper: byte-string reply sender for mcp_server.send (the "{Type}: {msg}" result of an exception whose
   message has non-ASCII bytes) */
static int send_bytes_reply(const jv *mid, const char *text, size_t n)
{
    uint16_t *units = malloc((n ? n : 1) * sizeof *units);
    size_t i;
    jv *result;
    if (!units) abort();
    for (i = 0; i < n; i++) units[i] = (unsigned char)text[i];
    result = text_result(jv_str_u16(units, n), 1);
    free(units);
    return send_raw_reply(mid, result);
}

/* ---- Helpers used by dispatch --------------------------------------------- */

/* port: mcp_server._touch_activity */
static void touch_activity(void) { g_last_activity = sys_now(); }

/* helper: host name into a unicode buffer for mcp_server._host_focus_block ("cu.host_display_name() or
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

/* helper: granted-apps list for mcp_server._t_request_access (the {"app": a, "tier": "full"} list) */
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

/* ---- Coordinates ---------------------------------------------------------- */

/* helper: is v a Python number (bool, int, long or float)? */
static int is_num(const jv *v)
{
    jv_kind k = jv_kind_of(v);
    return k == JV_BOOL || k == JV_INT || k == JV_LONG || k == JV_FLOAT;
}

/* helper: a field of _last_shot as a number (they are always numbers in
   cu.screenshot's result) */
static const jv *shot_field(const jv *shot, const char *key) { return jv_obj_get(shot, key); }

/* helper: int(round(d)) for mcp_server._flat (int(round(d)) of a number already computed) */
static int flat_d(double d, double *out, cu_exc *e)
{
    if (isnan(d)) {
        cu_raise(e, "ValueError", "cannot convert float NaN to integer");
        return 0;
    }
    if (isinf(d)) {
        cu_raise(e, "OverflowError", "cannot convert float infinity to integer");
        return 0;
    }
    *out = round(d);   /* half away from zero, as Python 2's round() */
    return 1;
}

/* port: mcp_server._flat */
static int flat(const jv *x, double *out, cu_exc *e)
{
    double d;
    if (!py_float(x, &d, e)) return 0;
    return flat_d(d, out, e);
}

/* helper: an int result of _flat as a jv (int, or long past int64) */
static jv *int_jv(double d)
{
    char buf[400];
    if (d >= -9223372036854775808.0 && d < 9223372036854775808.0) return jv_int((long long)d);
    snprintf(buf, sizeof buf, "%.0f", d);
    return jv_long(buf);
}

/* helper: true division a / b, where a_float says whether a was a float */
static int true_div(double a, int a_float, const jv *b, double *out, cu_exc *e)
{
    double d = num_val(b);
    if (d == 0) {
        cu_raise(e, "ZeroDivisionError", "%s",
                 a_float || jv_kind_of(b) == JV_FLOAT ? "float division by zero" : "division by zero");
        return 0;
    }
    *out = a / d;
    return 1;
}

/* helper: x * dw / sw scaling for mcp_server._to_screen (x * dw / sw, with Python's TypeErrors) */
static int scale(const jv *x, const jv *num, const jv *den, double *out, cu_exc *e)
{
    jv_kind k = jv_kind_of(x);
    if (!is_num(x)) {
        if ((k == JV_STR || k == JV_ARR) && jv_kind_of(num) == JV_FLOAT)
            cu_raise(e, "TypeError", "can't multiply sequence by non-int of type 'float'");
        else if (k == JV_STR || k == JV_ARR)
            cu_raise(e, "TypeError", "unsupported operand type(s) for /: '%s' and '%s'",
                     py_type_name(x), py_type_name(den));
        else
            cu_raise(e, "TypeError", "unsupported operand type(s) for *: '%s' and '%s'",
                     py_type_name(x), py_type_name(num));
        return 0;
    }
    return true_div(num_val(x) * num_val(num), k == JV_FLOAT || jv_kind_of(num) == JV_FLOAT, den, out, e);
}

/* port: mcp_server._to_screen */
static int to_screen(const jv *x, const jv *y, double *sx, double *sy, cu_exc *e)
{
    const jv *s = g_last_shot;
    double sw, sh, dw, dh, ox, oy, fx, fy;
    if (!s) return flat(x, sx, e) && flat(y, sy, e);
    sw = num_val(shot_field(s, "width"));
    sh = num_val(shot_field(s, "height"));
    dw = num_val(shot_field(s, "displayWidth"));
    dh = num_val(shot_field(s, "displayHeight"));
    ox = num_val(shot_field(s, "originX"));
    oy = num_val(shot_field(s, "originY"));
    if (sw <= 0 || sh <= 0 || (sw == dw && sh == dh)) {
        if (!flat(x, &fx, e)) return 0;
        if (!flat(y, &fy, e)) return 0;
    } else {
        if (!scale(x, shot_field(s, "displayWidth"), shot_field(s, "width"), &fx, e) ||
            !flat_d(fx, &fx, e))
            return 0;
        if (!scale(y, shot_field(s, "displayHeight"), shot_field(s, "height"), &fy, e) ||
            !flat_d(fy, &fy, e))
            return 0;
    }
    *sx = fx + ox;
    *sy = fy + oy;
    return 1;
}

/* port: mcp_server._from_screen. mcp_server.py defines it but never calls
   it; it is kept for parity of the module. */
static int from_screen(double x, double y, double *ix, double *iy, cu_exc *e)
{
    const jv *s = g_last_shot;
    double sw, sh, dw, dh, ox, oy;
    if (!s) return flat_d(x, ix, e) && flat_d(y, iy, e);
    sw = num_val(shot_field(s, "width"));
    sh = num_val(shot_field(s, "height"));
    dw = num_val(shot_field(s, "displayWidth"));
    dh = num_val(shot_field(s, "displayHeight"));
    ox = num_val(shot_field(s, "originX"));
    oy = num_val(shot_field(s, "originY"));
    if (sw <= 0 || sh <= 0 || (sw == dw && sh == dh)) {
        if (!flat_d(x, ix, e) || !flat_d(y, iy, e)) return 0;
        *ix -= ox;
        *iy -= oy;
        return 1;
    }
    if (!true_div((x - ox) * sw, 1, shot_field(s, "displayWidth"), ix, e) || !flat_d(*ix, ix, e)) return 0;
    return true_div((y - oy) * sh, 1, shot_field(s, "displayHeight"), iy, e) && flat_d(*iy, iy, e);
}

/* ---- Python equality, str() and unicode methods --------------------------- */

/* helper: Python == between JSON values for mcp_server._display_note (Python's == between two JSON values) */
static int py_eq(const jv *a, const jv *b)
{
    jv_kind ka = jv_kind_of(a), kb = jv_kind_of(b);
    size_t i;
    if (is_num(a) && is_num(b)) {
        if (ka == JV_LONG && kb == JV_LONG) return strcmp(jv_long_text(a), jv_long_text(b)) == 0;
        return num_val(a) == num_val(b);
    }
    if (ka != kb) return 0;
    switch (ka) {
    case JV_NULL: return 1;
    case JV_STR:
        return jv_str_len(a) == jv_str_len(b) &&
               memcmp(jv_str_units(a), jv_str_units(b), jv_str_len(a) * sizeof(uint16_t)) == 0;
    case JV_ARR:
        if (jv_arr_len(a) != jv_arr_len(b)) return 0;
        for (i = 0; i < jv_arr_len(a); i++)
            if (!py_eq(jv_arr_get(a, i), jv_arr_get(b, i))) return 0;
        return 1;
    case JV_OBJ:
        if (jv_obj_len(a) != jv_obj_len(b)) return 0;
        for (i = 0; i < jv_obj_len(a); i++) {
            size_t k;
            int found = 0;
            for (k = 0; k < jv_obj_len(b) && !found; k++) {
                if (py_eq(jv_obj_key(a, i), jv_obj_key(b, k))) {
                    if (!py_eq(jv_obj_val(a, i), jv_obj_val(b, k))) return 0;
                    found = 1;
                }
            }
            if (!found) return 0;
        }
        return 1;
    default: return 0;
    }
}

/* helper: str() for mcp_server._t_switch_display (str(d["displayId"]), as UTF-16) */
static jv *py_str(const jv *v, cu_exc *e)
{
    sbuf b = { NULL, 0, 0 };
    jv *r;
    if (jv_kind_of(v) == JV_STR) {
        if (!py_ascii_check(v, e)) return NULL;
        return jv_ref((jv *)v);
    }
    str_into(&b, v);
    r = S(sb_done(&b));
    free(b.s);
    return r;
}

/* helper: unicode.isspace for mcp_server._t_switch_display (unicode.isspace, Unicode 5.2) */
static int u_space(uint16_t c)
{
    return (c >= 0x09 && c <= 0x0D) || (c >= 0x1C && c <= 0x20) || c == 0x85 || c == 0xA0 ||
           c == 0x1680 || c == 0x180E || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 ||
           c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
}

/* helper: unicode.strip for mcp_server._t_switch_display (unicode.strip) */
static jv *u_strip(const jv *s)
{
    const uint16_t *u = jv_str_units(s);
    size_t a = 0, b = jv_str_len(s);
    while (a < b && u_space(u[a])) a++;
    while (b > a && u_space(u[b - 1])) b--;
    return jv_str_u16(u + a, b - a);
}

/* helper: unicode.lower for mcp_server._t_switch_display (unicode.lower). ASCII and Latin-1
   exactly, and U+0130, the one other character Python 2.7 lowers to ASCII;
   other letters are left as they are (tests/PARITY.md, Unicode lowercasing). */
static jv *u_lower(const jv *s)
{
    size_t n = jv_str_len(s), i;
    uint16_t *u = malloc((n ? n : 1) * sizeof *u);
    jv *r;
    if (!u) abort();
    for (i = 0; i < n; i++) {
        uint16_t c = jv_str_units(s)[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7)) c = (uint16_t)(c + 0x20);
        else if (c == 0x130) c = 'i';
        u[i] = c;
    }
    r = jv_str_u16(u, n);
    free(u);
    return r;
}

/* ---- Capture -------------------------------------------------------------- */

/* port: mcp_server._do_screenshot. Returns the cu.screenshot() result, or
   NULL with the exception set; *transitioned as Python's second value. */
static jv *do_screenshot(int *transitioned, cu_exc *e)
{
    static const char *const keys[] = {
        "width", "height", "displayId", "displayWidth", "displayHeight", "originX", "originY",
    };
    jv *shot, *last, *v;
    size_t i;
    int t = ensure_host_hidden(e);
    if (t < 0) return NULL;
    *transitioned = t;
    shot = cu_screenshot(g_preferred_display, 0.65, 1600, e);
    if (!shot) return NULL;
    last = jv_obj();
    for (i = 0; i < sizeof keys / sizeof keys[0]; i++) {
        v = py_getitem(shot, keys[i], e);
        if (!v) {
            jv_unref(last);
            jv_unref(shot);
            return NULL;
        }
        jv_obj_set(last, keys[i], v);
    }
    jv_unref(g_last_shot);
    g_last_shot = last;
    return shot;
}

/* helper: display name into a unicode buffer for mcp_server._display_name */
static int display_name_into(ubuf *u, const jv *did, cu_exc *e)
{
    ub_utf8(u, "display ");
    return fmt_arg(u, did, 1, e);
}

/* port: mcp_server._display_name */
static jv *display_name(const jv *did, cu_exc *e)
{
    ubuf u = { NULL, 0, 0 };
    if (!display_name_into(&u, did, e)) {
        ub_free(&u);
        return NULL;
    }
    return ub_done(&u);
}

/* helper: is this value Python's None (or our NULL for it)? */
static int is_none(const jv *v) { return !v || jv_kind_of(v) == JV_NULL; }

/* port: mcp_server._display_note. Returns 1 with *note the text or NULL
   (None), or 0 with the exception set. */
static int display_note(const jv *did, jv **note, cu_exc *e)
{
    jv *disps, *items = NULL, *dd;
    ubuf tail = { NULL, 0, 0 }, u = { NULL, 0, 0 };
    long long n;
    size_t i, nothers = 0;
    int ok = 0;
    *note = NULL;
    disps = cu_list_displays(e);
    if (!disps) return 0;
    if (!py_len(disps, &n, e)) goto out;
    if (n < 2) {
        ok = 1;
        goto out;
    }
    if (!(items = py_iter(disps, e))) goto out;
    for (i = 0; i < jv_arr_len(items); i++) {
        if (!(dd = py_getitem(jv_arr_get(items, i), "displayId", e))) goto out;
        if (!py_eq(dd, did)) {
            ub_utf8(&tail, nothers ? ", \"" : "\"");
            if (!display_name_into(&tail, dd, e)) {
                jv_unref(dd);
                goto out;
            }
            ub_utf8(&tail, "\"");
            nothers++;
        }
        jv_unref(dd);
    }
    if (is_none(g_prev_shot_display)) {
        ub_utf8(&u, "This screenshot was taken on monitor \"");
        if (!display_name_into(&u, did, e)) goto out;
        ub_utf8(&u, "\".");
    } else if (!py_eq(g_prev_shot_display, did)) {
        ub_utf8(&u, "This screenshot was taken on monitor \"");
        if (!display_name_into(&u, did, e)) goto out;
        ub_utf8(&u, "\", which is different from your previous screenshot (taken on \"");
        if (!display_name_into(&u, g_prev_shot_display, e)) goto out;
        ub_utf8(&u, "\").");
    } else {
        ok = 1;
        goto out;
    }
    if (nothers) {
        ub_utf8(&u, " Other attached monitors: ");
        ub_units(&u, tail.u, tail.n);
        ub_utf8(&u, ". Use switch_display to capture a different monitor.");
    }
    *note = ub_done(&u);
    ok = 1;
out:
    ub_free(&u);
    ub_free(&tail);
    jv_unref(items);
    jv_unref(disps);
    return ok;
}

/* port: mcp_server._host_hidden_note. Returns as display_note does. */
static int host_hidden_note(int transitioned, int had_prev_shot, jv **note, cu_exc *e)
{
    ubuf u = { NULL, 0, 0 };
    *note = NULL;
    if (!(transitioned && had_prev_shot)) return 1;
    ub_utf8(&u, "\"");
    if (!host_name_into(&u, e)) {
        ub_free(&u);
        return 0;
    }
    ub_utf8(&u, "\" was open and got hidden before this screenshot (it hosts this client "
                "session and is not in the session allowlist). It stays hidden while actions "
                "run and reappears when automation pauses.");
    *note = ub_done(&u);
    return 1;
}

/* helper: a {"type": "text", "text": text} content block; takes text */
static jv *text_block(jv *text)
{
    jv *c = jv_obj();
    jv_obj_set(c, "text", text);
    jv_obj_set(c, "type", S("text"));
    return c;
}

/* helper: an image content block for base64 data; takes data */
static jv *image_block(jv *data)
{
    jv *c = jv_obj();
    jv_obj_set(c, "mimeType", S("image/jpeg"));
    jv_obj_set(c, "data", data);
    jv_obj_set(c, "type", S("image"));
    return c;
}

/* helper: the save_to_disk branch shared by two handlers for mcp_server._t_screenshot and _t_zoom (the save_to_disk branch).
   Pushes the "... saved to {path}." note onto content. */
static int save_to_disk(const jv *args, const jv *img, const char *what, jv *content, cu_exc *e)
{
    jv *flag, *b64, *path;
    char *s;
    ubuf u = { NULL, 0, 0 };
    int on;
    if (!(flag = py_get(args, "save_to_disk", NULL, e))) return 0;
    on = py_truthy(flag);
    jv_unref(flag);
    if (!on) return 1;
    if (!(b64 = py_getitem(img, "base64", e))) return 0;
    if (jv_kind_of(b64) != JV_STR) {
        cu_raise(e, "TypeError", "must be string or buffer, not %s", py_type_name(b64));
        jv_unref(b64);
        return 0;
    }
    s = jv_str_to_utf8(b64);
    jv_unref(b64);
    path = cu_write_jpeg_to_disk(s, e);
    free(s);
    if (!path) return 0;
    ub_utf8(&u, what);
    if (!fmt_arg(&u, path, 1, e)) {
        ub_free(&u);
        jv_unref(path);
        return 0;
    }
    jv_unref(path);
    ub_utf8(&u, ".");
    jv_arr_push(content, text_block(ub_done(&u)));
    return 1;
}

/* helper: {"content": content, "isError": is_error}; takes content */
static jv *content_result(jv *content, int is_error)
{
    jv *r = jv_obj();
    jv_obj_set(r, "content", content);
    jv_obj_set(r, "isError", jv_bool(is_error));
    return r;
}

/* port: mcp_server._t_screenshot */
static jv *t_screenshot(const jv *args, cu_exc *e)
{
    int had_prev_shot = g_last_shot != NULL, transitioned;
    jv *shot, *did = NULL, *note, *content = NULL, *data;
    shot = do_screenshot(&transitioned, e);
    if (!shot) return NULL;
    content = jv_arr();
    if (!(did = py_getitem(shot, "displayId", e))) goto fail;
    if (!display_note(did, &note, e)) goto fail;
    if (note) jv_arr_push(content, text_block(note));
    jv_unref(g_prev_shot_display);
    g_prev_shot_display = jv_ref(did);
    if (!host_hidden_note(transitioned, had_prev_shot, &note, e)) goto fail;
    if (note) jv_arr_push(content, text_block(note));
    if (!save_to_disk(args, shot, "Screenshot saved to ", content, e)) goto fail;
    if (!(data = py_getitem(shot, "base64", e))) goto fail;
    jv_arr_push(content, image_block(data));
    jv_unref(did);
    jv_unref(shot);
    return content_result(content, 0);
fail:
    jv_unref(content);
    jv_unref(did);
    jv_unref(shot);
    return NULL;
}

/* helper: zoom value check for mcp_server._t_zoom (isinstance(v, (int, float)) and v >= 0) */
static int zoom_value_ok(const jv *v)
{
    jv_kind k = jv_kind_of(v);
    return (k == JV_BOOL || k == JV_INT || k == JV_FLOAT) && num_val(v) >= 0;
}

/* port: mcp_server._t_zoom */
static jv *t_zoom(const jv *args, cu_exc *e)
{
    jv *region, *z, *content, *data;
    const jv *x0, *y0, *x1, *y1, *w, *h;
    ubuf u = { NULL, 0, 0 };
    double sx0, sy0, sx1, sy1;
    size_t i;
    if (!(region = py_get(args, "region", NULL, e))) return NULL;
    if (!(jv_kind_of(region) == JV_ARR && jv_arr_len(region) == 4)) {
        jv_unref(region);
        return text_result_s("region must be an array of length 4: [x0, y0, x1, y1]", 1);
    }
    for (i = 0; i < 4; i++) {
        if (!zoom_value_ok(jv_arr_get(region, i))) {
            jv_unref(region);
            return text_result_s("region values must be non-negative numbers", 1);
        }
    }
    x0 = jv_arr_get(region, 0);
    y0 = jv_arr_get(region, 1);
    x1 = jv_arr_get(region, 2);
    y1 = jv_arr_get(region, 3);
    if (num_val(x1) <= num_val(x0)) {
        jv_unref(region);
        return text_result_s("region x1 must be greater than x0", 1);
    }
    if (num_val(y1) <= num_val(y0)) {
        jv_unref(region);
        return text_result_s("region y1 must be greater than y0", 1);
    }
    if (!g_last_shot) {
        jv_unref(region);
        return text_result_s("take a screenshot before zooming (region coords are relative to it)", 1);
    }
    w = shot_field(g_last_shot, "width");
    h = shot_field(g_last_shot, "height");
    if (num_val(x1) > num_val(w) || num_val(y1) > num_val(h)) {
        jv_unref(region);
        ub_utf8(&u, "region exceeds screenshot bounds (");
        if (!fmt_arg(&u, w, 1, e)) goto fail_u;
        ub_utf8(&u, "\xc3\x97");   /* U+00D7 MULTIPLICATION SIGN */
        if (!fmt_arg(&u, h, 1, e)) goto fail_u;
        ub_utf8(&u, ")");
        return text_result(ub_done(&u), 1);
    }
    if (!to_screen(x0, y0, &sx0, &sy0, e) || !to_screen(x1, y1, &sx1, &sy1, e)) {
        jv_unref(region);
        return NULL;
    }
    jv_unref(region);
    if (ensure_host_hidden(e) < 0) return NULL;
    z = cu_zoom_region(shot_field(g_last_shot, "displayId"), sx0, sy0, sx1 - sx0, sy1 - sy0, e);
    if (!z) return NULL;
    content = jv_arr();
    if (!save_to_disk(args, z, "Zoom image saved to ", content, e) ||
        !(data = py_getitem(z, "base64", e))) {
        jv_unref(content);
        jv_unref(z);
        return NULL;
    }
    jv_arr_push(content, image_block(data));
    jv_unref(z);
    return content_result(content, 0);
fail_u:
    ub_free(&u);
    return NULL;
}

/* ---- Pointer tools -------------------------------------------------------- */

/* port: mcp_server._release_if_held */
static int release_if_held(cu_exc *e)
{
    if (g_mouse_held) {
        cu_left_mouse_up(e);
        if (RAISED(e)) return 0;
        g_mouse_held = 0;
    }
    return 1;
}

/* helper: coordinate argument reader for mcp_server._t_left_click_drag (cx, cy = args[key]; then _to_screen) */
static int coordinate(const jv *args, const char *key, double *sx, double *sy, cu_exc *e)
{
    jv *c, *cx, *cy;
    int ok;
    if (!(c = py_getitem(args, key, e))) return 0;
    ok = py_unpack2(c, &cx, &cy, e);
    jv_unref(c);
    if (!ok) return 0;
    ok = to_screen(cx, cy, sx, sy, e);
    jv_unref(cx);
    jv_unref(cy);
    return ok;
}

typedef void (*click_fn)(double, double, unsigned long long, cu_exc *);

/* port: mcp_server._click_handler */
static jv *click_handler(const char *tool_name, click_fn fn, const jv *args, cu_exc *e)
{
    jv *blk, *text;
    double sx, sy;
    unsigned long long flags;
    if (!host_focus_block(tool_name, &blk, e)) return NULL;
    if (blk) return blk;
    if (ensure_host_hidden(e) < 0) return NULL;
    if (!coordinate(args, "coordinate", &sx, &sy, e)) return NULL;
    if (!host_point_block("Click", sx, sy, &blk, e)) return NULL;
    if (blk) return blk;
    if (!release_if_held(e)) return NULL;
    if (!(text = py_get(args, "text", S(""), e))) return NULL;
    flags = cu_parse_modifiers(text, e);
    jv_unref(text);
    if (RAISED(e)) return NULL;
    fn(sx, sy, flags, e);
    if (RAISED(e)) return NULL;
    return text_result_s("Clicked.", 0);
}

/* port: mcp_server._click_handler("left_click") */
static jv *t_left_click(const jv *a, cu_exc *e) { return click_handler("left_click", cu_left_click, a, e); }
/* port: mcp_server._click_handler("right_click") */
static jv *t_right_click(const jv *a, cu_exc *e) { return click_handler("right_click", cu_right_click, a, e); }
/* port: mcp_server._click_handler("middle_click") */
static jv *t_middle_click(const jv *a, cu_exc *e) { return click_handler("middle_click", cu_middle_click, a, e); }
/* port: mcp_server._click_handler("double_click") */
static jv *t_double_click(const jv *a, cu_exc *e) { return click_handler("double_click", cu_double_click, a, e); }
/* port: mcp_server._click_handler("triple_click") */
static jv *t_triple_click(const jv *a, cu_exc *e) { return click_handler("triple_click", cu_triple_click, a, e); }

/* port: mcp_server._t_scroll */
static jv *t_scroll(const jv *args, cu_exc *e)
{
    jv *blk, *dir, *amt;
    double sx, sy;
    long long amount;
    int ok;
    if (!host_focus_block("scroll", &blk, e)) return NULL;
    if (blk) return blk;
    if (ensure_host_hidden(e) < 0) return NULL;
    if (!coordinate(args, "coordinate", &sx, &sy, e)) return NULL;
    if (!host_point_block("Scroll", sx, sy, &blk, e)) return NULL;
    if (blk) return blk;
    if (!(dir = py_getitem(args, "scroll_direction", e))) return NULL;
    if (!(amt = py_getitem(args, "scroll_amount", e))) {
        jv_unref(dir);
        return NULL;
    }
    ok = py_int(amt, &amount, e);   /* 2: a long, clamped to int64 */
    jv_unref(amt);
    if (ok) cu_scroll_directional(sx, sy, dir, amount, e);
    jv_unref(dir);
    if (!ok || RAISED(e)) return NULL;
    return text_result_s("Scrolled.", 0);
}

/* port: mcp_server._t_left_click_drag */
static jv *t_left_click_drag(const jv *args, cu_exc *e)
{
    jv *blk, *p, *x, *y;
    double ex, ey, start[2];
    int ok;
    if (!host_focus_block("left_click_drag", &blk, e)) return NULL;
    if (blk) return blk;
    if (ensure_host_hidden(e) < 0) return NULL;
    if (!coordinate(args, "coordinate", &ex, &ey, e)) return NULL;
    if (!host_point_block("Drag ending", ex, ey, &blk, e)) return NULL;
    if (blk) return blk;
    if (jv_obj_get(args, "start_coordinate")) {
        if (!coordinate(args, "start_coordinate", &start[0], &start[1], e)) return NULL;
        if (!host_point_block("Drag starting", start[0], start[1], &blk, e)) return NULL;
        if (blk) return blk;
        if (!release_if_held(e)) return NULL;
        cu_left_click_drag(ex, ey, start, e);
        if (RAISED(e)) return NULL;
        return text_result_s("Dragged.", 0);
    }
    if (!(p = cu_cursor_position(e))) return NULL;
    x = py_getitem(p, "x", e);
    y = x ? py_getitem(p, "y", e) : NULL;
    ok = y && host_point_block("Drag starting", num_val(x), num_val(y), &blk, e);
    jv_unref(x);
    jv_unref(y);
    jv_unref(p);
    if (!ok) return NULL;
    if (blk) return blk;
    if (!release_if_held(e)) return NULL;
    cu_left_click_drag(ex, ey, NULL, e);
    if (RAISED(e)) return NULL;
    return text_result_s("Dragged.", 0);
}

/* port: mcp_server._t_mouse_move */
static jv *t_mouse_move(const jv *args, cu_exc *e)
{
    jv *blk;
    double sx, sy;
    if (!host_focus_block("mouse_move", &blk, e)) return NULL;
    if (blk) return blk;
    if (ensure_host_hidden(e) < 0) return NULL;
    if (!coordinate(args, "coordinate", &sx, &sy, e)) return NULL;
    cu_mouse_move(sx, sy, e);
    if (RAISED(e)) return NULL;
    return text_result_s("Moved.", 0);
}

/* helper: do UTF-16 string a and ASCII string b hold the same text? */
static int units_eq(const jv *a, const jv *b)
{
    return jv_str_len(a) == jv_str_len(b) &&
           memcmp(jv_str_units(a), jv_str_units(b), jv_str_len(a) * sizeof(uint16_t)) == 0;
}

/* helper: monitor list text for mcp_server._t_switch_display (the error text's list of monitors) */
static int attached_monitors_into(ubuf *u, cu_exc *e)
{
    jv *disps = cu_list_displays(e), *items, *did;
    size_t i;
    if (!disps) return 0;
    items = py_iter(disps, e);
    jv_unref(disps);
    if (!items) return 0;
    for (i = 0; i < jv_arr_len(items); i++) {
        if (!(did = py_getitem(jv_arr_get(items, i), "displayId", e))) {
            jv_unref(items);
            return 0;
        }
        ub_utf8(u, i ? ", \"" : "\"");
        if (!display_name_into(u, did, e)) {
            jv_unref(did);
            jv_unref(items);
            return 0;
        }
        jv_unref(did);
        ub_utf8(u, "\"");
    }
    jv_unref(items);
    return 1;
}

/* port: mcp_server._t_switch_display */
static jv *t_switch_display(const jv *args, cu_exc *e)
{
    jv *disp, *name = NULL, *low = NULL, *disps = NULL, *items = NULL, *did, *dn, *dnl, *ds, *r = NULL;
    ubuf u = { NULL, 0, 0 };
    size_t i;
    int hit;
    if (!(disp = py_getitem(args, "display", e))) return NULL;
    if (jv_kind_of(disp) != JV_STR) {
        cu_raise(e, "AttributeError", "'%s' object has no attribute 'strip'", py_type_name(disp));
        jv_unref(disp);
        return NULL;
    }
    name = u_strip(disp);
    jv_unref(disp);
    low = u_lower(name);
    if (jv_str_eq(low, "auto")) {
        jv_unref(g_preferred_display);
        g_preferred_display = NULL;
        r = text_result_s("Returned to automatic monitor selection. Call screenshot to continue.", 0);
        goto out;
    }
    if (!(disps = cu_list_displays(e))) goto out;
    if (!(items = py_iter(disps, e))) goto out;
    for (i = 0; i < jv_arr_len(items); i++) {
        const jv *d = jv_arr_get(items, i);
        if (!(did = py_getitem(d, "displayId", e))) goto out;
        dn = display_name(did, e);
        dnl = dn ? u_lower(dn) : NULL;
        ds = dnl ? py_str(did, e) : NULL;
        hit = ds && (units_eq(low, dnl) || units_eq(low, ds));
        jv_unref(dn);
        jv_unref(dnl);
        jv_unref(ds);
        if (RAISED(e)) {
            jv_unref(did);
            goto out;
        }
        if (hit) {
            jv_unref(g_preferred_display);
            g_preferred_display = did;
            ub_utf8(&u, "Switched to monitor \"");
            if (!display_name_into(&u, did, e)) goto out;
            ub_utf8(&u, "\". Call screenshot to see it.");
            r = text_result(ub_done(&u), 0);
            goto out;
        }
        jv_unref(did);
    }
    ub_utf8(&u, "No monitor named \"");
    ub_jv(&u, name);
    ub_utf8(&u, "\". Attached monitors: ");
    if (!attached_monitors_into(&u, e)) goto out;
    ub_utf8(&u, ".");
    r = text_result(ub_done(&u), 1);
out:
    ub_free(&u);
    jv_unref(items);
    jv_unref(disps);
    jv_unref(low);
    jv_unref(name);
    return r;
}

/* helper: a - b for the numbers of _t_cursor_position, with Python's TypeError */
static int py_sub(const jv *a, const jv *b, double *out, int *is_float, cu_exc *e)
{
    if (!is_num(a) || !is_num(b)) {
        cu_raise(e, "TypeError", "unsupported operand type(s) for -: '%s' and '%s'",
                 py_type_name(a), py_type_name(b));
        return 0;
    }
    *out = num_val(a) - num_val(b);
    *is_float = jv_kind_of(a) == JV_FLOAT || jv_kind_of(b) == JV_FLOAT;
    return 1;
}

/* helper: cursor_position JSON text for mcp_server._t_cursor_position (the json.dumps text; keys in CPython's order) */
static jv *point_text(jv *x, jv *y, const char *space, const char *note)
{
    jv *obj = jv_obj(), *r;
    char *text;
    jv_obj_set(obj, "y", y);
    jv_obj_set(obj, "x", x);
    if (note) jv_obj_set(obj, "note", S(note));
    jv_obj_set(obj, "coordinateSpace", S(space));
    text = json_dump_py(obj, 0);
    jv_unref(obj);
    r = text_result_s(text, 0);
    free(text);
    return r;
}

/* port: mcp_server._t_cursor_position */
static jv *t_cursor_position(const jv *args, cu_exc *e)
{
    const jv *s = g_last_shot;
    jv *p, *px = NULL, *py = NULL, *r = NULL;
    double ox, oy, sx, sy;
    int oxf, oyf;
    (void)args;
    if (!(p = cu_cursor_position(e))) return NULL;
    if (s) {
        if (!(px = py_getitem(p, "x", e)) || !py_sub(px, shot_field(s, "originX"), &ox, &oxf, e)) goto out;
        if (!(py = py_getitem(p, "y", e)) || !py_sub(py, shot_field(s, "originY"), &oy, &oyf, e)) goto out;
        if (ox < 0 || ox > num_val(shot_field(s, "displayWidth")) ||
            oy < 0 || oy > num_val(shot_field(s, "displayHeight"))) {
            r = point_text(jv_ref(px), jv_ref(py), "logical_points",
                           "cursor is on a different monitor than your last screenshot; take a fresh screenshot");
            goto out;
        }
        if (!true_div(ox * num_val(shot_field(s, "width")),
                      oxf || jv_kind_of(shot_field(s, "width")) == JV_FLOAT,
                      shot_field(s, "displayWidth"), &sx, e) || !flat_d(sx, &sx, e))
            goto out;
        if (!true_div(oy * num_val(shot_field(s, "height")),
                      oyf || jv_kind_of(shot_field(s, "height")) == JV_FLOAT,
                      shot_field(s, "displayHeight"), &sy, e) || !flat_d(sy, &sy, e))
            goto out;
        r = point_text(int_jv(sx), int_jv(sy), "image_pixels", NULL);
        goto out;
    }
    if (!(px = py_getitem(p, "x", e)) || !(py = py_getitem(p, "y", e))) goto out;
    r = point_text(jv_ref(px), jv_ref(py), "logical_points", NULL);
out:
    jv_unref(px);
    jv_unref(py);
    jv_unref(p);
    return r;
}

/* ---- computer_batch ------------------------------------------------------- */

static handler_fn find_handler(const jv *name);

/* port: mcp_server._BATCHABLE */
static const char *const BATCHABLE[] = {
    "key", "type", "mouse_move", "left_click", "left_click_drag", "right_click",
    "middle_click", "double_click", "triple_click", "scroll", "hold_key",
    "screenshot", "cursor_position", "left_mouse_down", "left_mouse_up", "wait",
};

/* helper: batchable-name check for mcp_server._t_computer_batch (name in _BATCHABLE) */
static int batchable(const jv *name, int *yes, cu_exc *e)
{
    size_t i;
    *yes = 0;
    if (jv_kind_of(name) == JV_ARR || jv_kind_of(name) == JV_OBJ) {
        cu_raise(e, "TypeError", "unhashable type: '%s'", py_type_name(name));
        return 0;
    }
    for (i = 0; i < sizeof BATCHABLE / sizeof BATCHABLE[0]; i++)
        if (jv_str_eq(name, BATCHABLE[i])) *yes = 1;
    return 1;
}

/* helper: byte-string format field for mcp_server._t_computer_batch ("{0}" of a byte-string format, as bytes) */
static int fmt_bytes(sbuf *b, const jv *v, cu_exc *e)
{
    ubuf u = { NULL, 0, 0 };
    jv *s;
    char *utf8;
    if (!fmt_arg(&u, v, 0, e)) {
        ub_free(&u);
        return 0;
    }
    s = ub_done(&u);
    utf8 = jv_str_to_utf8(s);   /* ASCII: fmt_arg refused anything else */
    sb_str(b, utf8);
    free(utf8);
    jv_unref(s);
    return 1;
}

/* helper: batch line heading for mcp_server._t_computer_batch ("action {0} ({1}): " of each line) */
static int line_head(sbuf *b, size_t idx, const jv *name, cu_exc *e)
{
    char buf[48];
    if (b->n) sb_str(b, "\n");
    snprintf(buf, sizeof buf, "action %lu (", (unsigned long)idx);
    sb_str(b, buf);
    if (!fmt_bytes(b, name, e)) return 0;
    sb_str(b, "): ");
    return 1;
}

/* port: mcp_server._t_computer_batch */
static jv *t_computer_batch(const jv *args, cu_exc *e)
{
    jv *actions, *items = NULL, *pre_shot, *images = NULL, *name = NULL, *sub = NULL, *r = NULL;
    jv *content, *texts, *joined, *result = NULL;
    sbuf lines = { NULL, 0, 0 };
    cu_exc he = { { 0 }, NULL };
    long long nactions = 0;
    size_t idx = 0, nlines = 0, i, k;
    int ok = 1, yes, high = 0;
    char buf[96];
    handler_fn fn;

    if (!(actions = py_getitem(args, "actions", e))) return NULL;
    pre_shot = g_last_shot ? jv_ref(g_last_shot) : NULL;
    if (!(items = py_iter(actions, e))) goto out;
    if (!py_len(actions, &nactions, e)) goto out;
    images = jv_arr();
    for (idx = 0; idx < jv_arr_len(items); idx++) {
        const jv *act = jv_arr_get(items, idx);
        if (!(name = py_get(act, "action", NULL, e))) goto out;
        sub = jv_obj();
        for (k = 0; k < jv_obj_len(act); k++)
            if (!jv_str_eq(jv_obj_key(act, k), "action"))
                jv_obj_set_jv(sub, jv_ref(jv_obj_key(act, k)), jv_ref(jv_obj_val(act, k)));
        if (!batchable(name, &yes, e)) goto out;
        if (!yes) {
            if (!line_head(&lines, idx, name, e)) goto out;
            sb_str(&lines, "error - not a batchable action");
            nlines++;
            ok = 0;
            break;
        }
        fn = find_handler(name);
        r = fn(sub, &he);
        if (!r) {
            if (!line_head(&lines, idx, name, e)) goto out;
            sb_str(&lines, "error - ");
            sb_str(&lines, he.type);
            sb_str(&lines, ": ");
            sb_str(&lines, he.msg ? he.msg : "");
            cu_exc_clear(&he);
            nlines++;
            ok = 0;
            break;
        }
        if (jv_str_eq(name, "screenshot")) {
            jv_unref(g_last_shot);
            g_last_shot = pre_shot ? jv_ref(pre_shot) : NULL;
        }
        content = (jv *)jv_obj_get(r, "content");
        texts = jv_arr();
        for (i = 0; i < jv_arr_len(content); i++) {
            const jv *c = jv_arr_get(content, i);
            if (jv_str_eq(jv_obj_get(c, "type"), "text")) jv_arr_push(texts, jv_ref(jv_obj_get(c, "text")));
            if (jv_str_eq(jv_obj_get(c, "type"), "image")) jv_arr_push(images, jv_ref((jv *)c));
        }
        if (!line_head(&lines, idx, name, e)) {
            jv_unref(texts);
            goto out;
        }
        if (jv_arr_len(texts)) {
            ubuf u = { NULL, 0, 0 };
            for (i = 0; i < jv_arr_len(texts); i++) {
                if (i) ub_utf8(&u, " ");
                ub_jv(&u, jv_arr_get(texts, i));
            }
            joined = ub_done(&u);
            k = fmt_bytes(&lines, joined, e);
            jv_unref(joined);
            if (!k) {
                jv_unref(texts);
                goto out;
            }
        } else {
            sb_str(&lines, "ok");
        }
        jv_unref(texts);
        nlines++;
        if (py_truthy(jv_obj_get(r, "isError"))) {
            ok = 0;
            break;
        }
        if ((long long)idx < nactions - 1) sys_sleep(0.2);
        jv_unref(r);
        r = NULL;
        jv_unref(sub);
        sub = NULL;
        jv_unref(name);
        name = NULL;
    }
    if (lines.n) sb_str(&lines, "\n");
    snprintf(buf, sizeof buf, "Batch %s: %lu of %lld action(s) completed.", ok ? "finished" : "stopped",
             (unsigned long)(ok ? nlines : nlines - 1), nactions);
    sb_str(&lines, buf);
    for (i = 0; i < lines.n; i++)
        if ((unsigned char)lines.s[i] >= 0x80) high = 1;
    if (high) {
        uint16_t *units = malloc(lines.n * sizeof *units);
        if (!units) abort();
        for (i = 0; i < lines.n; i++) units[i] = (unsigned char)lines.s[i];
        joined = jv_str_u16(units, lines.n);
        free(units);
        g_raw_text = 1;
    } else {
        joined = S(lines.s);
    }
    content = jv_arr();
    jv_arr_push(content, text_block(joined));
    for (i = 0; i < jv_arr_len(images); i++) jv_arr_push(content, jv_ref(jv_arr_get(images, i)));
    result = content_result(content, !ok);
out:
    free(lines.s);
    cu_exc_clear(&he);
    jv_unref(r);
    jv_unref(sub);
    jv_unref(name);
    jv_unref(images);
    jv_unref(items);
    jv_unref(pre_shot);
    jv_unref(actions);
    return result;
}

/* port: mcp_server.HANDLERS */
static const struct { const char *name; handler_fn fn; } HANDLERS[] = {
    { "request_access",            t_request_access },
    { "screenshot",                t_screenshot },
    { "zoom",                      t_zoom },
    { "left_click",                t_left_click },
    { "right_click",               t_right_click },
    { "middle_click",              t_middle_click },
    { "double_click",              t_double_click },
    { "triple_click",              t_triple_click },
    { "type",                      t_type },
    { "key",                       t_key },
    { "scroll",                    t_scroll },
    { "left_click_drag",           t_left_click_drag },
    { "mouse_move",                t_mouse_move },
    { "open_application",          t_open_application },
    { "switch_display",            t_switch_display },
    { "list_granted_applications", t_list_granted_applications },
    { "read_clipboard",            t_read_clipboard },
    { "write_clipboard",           t_write_clipboard },
    { "wait",                      t_wait },
    { "cursor_position",           t_cursor_position },
    { "hold_key",                  t_hold_key },
    { "left_mouse_down",           t_left_mouse_down },
    { "left_mouse_up",             t_left_mouse_up },
    { "computer_batch",            t_computer_batch },
};

/* helper: HANDLERS.get for mcp_server.HANDLERS (HANDLERS.get of a string name; NULL if absent) */
static handler_fn find_handler(const jv *name)
{
    size_t i;
    for (i = 0; i < sizeof HANDLERS / sizeof HANDLERS[0]; i++)
        if (jv_str_eq(name, HANDLERS[i].name)) return HANDLERS[i].fn;
    return NULL;
}

/* port: mcp_server._call_tool */
static jv *call_tool(const jv *name, const jv *args, cu_exc *e)
{
    ubuf u = { NULL, 0, 0 };
    handler_fn fn;
    jv *empty, *r;
    /* HANDLERS.get(name) */
    if (jv_kind_of(name) == JV_ARR || jv_kind_of(name) == JV_OBJ) {
        cu_raise(e, "TypeError", "unhashable type: '%s'", py_type_name(name));
        return NULL;
    }
    fn = find_handler(name);
    if (!fn) {
        ub_utf8(&u, "unknown tool: ");
        if (!fmt_arg(&u, name, 0, e)) {
            ub_free(&u);
            return NULL;
        }
        return text_result(ub_done(&u), 1);
    }
    if (py_truthy(args)) return fn(args, e);
    empty = jv_obj();
    r = fn(empty, e);
    jv_unref(empty);
    return r;
}

/* ---- main ----------------------------------------------------------------- */

/* helper: reply envelope for mcp_server.main (the reply envelope) */
static jv *reply(const jv *mid, const char *key, jv *value)
{
    jv *r = jv_obj();
    jv_obj_set(r, "jsonrpc", S("2.0"));
    jv_obj_set(r, "id", jv_ref((jv *)mid));
    jv_obj_set(r, key, value);
    return r;
}

/* helper: tools/call branch for mcp_server.main (the "tools/call" branch). Returns 1 if an exception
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
    g_raw_text = 0;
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
    if (g_raw_text) {
        rc = send_raw_reply(mid, result);
        goto out;
    }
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

/* helper: one message of the loop for mcp_server.main (one message of the loop). Returns 1 if an exception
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

/* helper: output hook for mcp_server.send (sys.stdout) */
void server_set_output(void (*write_line)(const char *, size_t)) { g_write_line = write_line; }

/* ---- Import-time state ---------------------------------------------------- */

/* helper: sorted() comparison for mcp_server._installed_apps (sorted() of byte strings) */
static int cmp_bytes(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* helper: os.listdir name as bytes for mcp_server._installed_apps (an os.listdir name as the byte string
   Python has: UTF-8, except that U+DC80..U+DCFF are the raw bytes 0x80..0xFF
   that sys_listdir_jv could not decode) */
static char *name_bytes(const jv *s)
{
    const uint16_t *u = jv_str_units(s);
    size_t n = jv_str_len(s), i, k = 0;
    char *out = malloc(n * 4 + 1);
    uint32_t c;
    if (!out) abort();
    for (i = 0; i < n; i++) {
        c = u[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < n && u[i + 1] >= 0xDC00 && u[i + 1] <= 0xDFFF) {
            c = 0x10000 + ((c - 0xD800) << 10) + (u[i + 1] - 0xDC00);
            i++;
            out[k++] = (char)(0xF0 | (c >> 18));
            out[k++] = (char)(0x80 | ((c >> 12) & 0x3F));
            out[k++] = (char)(0x80 | ((c >> 6) & 0x3F));
            out[k++] = (char)(0x80 | (c & 0x3F));
        } else if (c >= 0xDC80 && c <= 0xDCFF) {
            out[k++] = (char)(c - 0xDC00);
        } else if (c < 0x80) {
            out[k++] = (char)c;
        } else if (c < 0x800) {
            out[k++] = (char)(0xC0 | (c >> 6));
            out[k++] = (char)(0x80 | (c & 0x3F));
        } else {
            out[k++] = (char)(0xE0 | (c >> 12));
            out[k++] = (char)(0x80 | ((c >> 6) & 0x3F));
            out[k++] = (char)(0x80 | (c & 0x3F));
        }
    }
    out[k] = 0;
    return out;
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
        names = sys_listdir_jv(dirs[d]);
        if (!names) continue;   /* except OSError: continue */
        ne = jv_arr_len(names);
        entries = malloc((ne ? ne : 1) * sizeof *entries);
        if (!entries) abort();
        for (i = 0; i < ne; i++) entries[i] = name_bytes(jv_arr_get(names, i));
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
        } else if (c < 0x20 || c >= 0x80) {
            /* A suffix with bytes 0x80..0xFF, which may not be UTF-8, makes
               tools/list fatal, so TOOLS is never sent; any spelling of
               those bytes that parses will do. */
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
    jv_unref(g_last_shot);
    jv_unref(g_preferred_display);
    jv_unref(g_prev_shot_display);
    g_last_shot = NULL;
    g_preferred_display = NULL;
    g_prev_shot_display = NULL;
    g_mouse_held = 0;
    g_raw_text = 0;
    (void)from_screen;   /* defined in mcp_server.py, never called */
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
