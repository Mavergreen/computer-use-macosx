/* The MCP server's framing, dispatch and replies. */

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../backend.h"
#include "../sys.h"
#include "approval.h"
#include "args.h"
#include "core.h"
#include "grants.h"
#include "text.h"
#include "tools.h"

/* The package version, from CMake (COMPUTER_USE_VERSION); the protocol
   tests pass upstream's 0.5.0, which their recordings hold. */
#ifndef CU_VERSION
#error "define CU_VERSION as the package version"
#endif

#define DEFAULT_PROTOCOL "2024-11-05"

core_session g_session;

/* A malloc'd, NUL-terminated copy of n bytes. */
static char *copy_of(const char *s, size_t n)
{
    char *c = malloc(n + 1);
    if (!c) abort();
    memcpy(c, s, n);
    c[n] = 0;
    return c;
}

/* A malloc'd copy of the variable, or NULL when it is unset. */
static char *env_copy(const char *name)
{
    const char *v = getenv(name);
    return v ? copy_of(v, strlen(v)) : NULL;
}

bool core_env_read(core_env *env, cu_error *err)
{
    const char *idle = getenv("CU_MAVERICKS_UNHIDE_IDLE");
    const char *timeout = getenv("CU_MAVERICKS_APPROVAL_TIMEOUT");
    const char *buttons = getenv("CU_MAVERICKS_BUTTONS");
    const char *approvals = getenv("CU_MAVERICKS_APPROVALS");
    if (!idle) idle = "30";
    if (!text_to_number(idle, strlen(idle), &env->idle_unhide)) {
        cu_error_set(err, "CU_MAVERICKS_UNHIDE_IDLE must be a number of seconds, not \"%s\"", idle);
        return false;
    }
    if (!timeout) timeout = "55";
    if (!text_to_number(timeout, strlen(timeout), &env->approval_timeout) || !isfinite(env->approval_timeout) ||
        !(env->approval_timeout > 0)) {
        cu_error_set(err, "CU_MAVERICKS_APPROVAL_TIMEOUT must be a positive number of seconds, not \"%s\"",
                     timeout);
        return false;
    }
    if (approvals && *approvals && strcmp(approvals, "off") != 0) {
        cu_error_set(err, "CU_MAVERICKS_APPROVALS must be \"off\" or unset, not \"%s\"", approvals);
        return false;
    }
    env->buttons = buttons && strcmp(buttons, "on") == 0;
    env->approvals_off = approvals && strcmp(approvals, "off") == 0;
    env->apps = env_copy("CU_MAVERICKS_APPS");
    env->deny = env_copy("CU_MAVERICKS_DENY");
    env->grants = env_copy("CU_MAVERICKS_GRANTS");
    return true;
}

static bool g_shutting_down;    /* core_shutdown has begun */

void core_init(const core_env *env)
{
    cu_error err;
    g_shutting_down = false;
    free(g_session.client_name);
    memset(&g_session, 0, sizeof g_session);
    g_session.buttons = env->buttons;
    g_session.idle_unhide = env->idle_unhide;
    g_session.last_activity = sys_now();
    g_session.client_name = copy_of("unknown client", strlen("unknown client"));
    /* The hosts are found at startup too; the backend logs what it found. */
    if (!hosts_refresh(&err)) sys_log("finding the host apps failed: %s", err.text);
    grants_init(env);
    approval_init(env->approval_timeout);
    tools_init();
}

/* ---- Input ----------------------------------------------------------------
   Clients send UTF-8, but some send a character outside the Basic
   Multilingual Plane as two encoded surrogates (CESU-8), or a surrogate on
   its own, raw or escaped. A pair becomes the character it stands for, and a
   lone surrogate becomes U+FFFD; any other invalid UTF-8 leaves the line
   unreadable. */

static int hex4(const char *s, size_t left)
{
    int v = 0, i;
    if (left < 4) return -1;
    for (i = 0; i < 4; i++) {
        char c = s[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= c - '0';
        else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
        else return -1;
    }
    return v;
}

/* The surrogate encoded at s (ED A0..BF 80..BF), or 0. */
static unsigned raw_surrogate(const unsigned char *s, size_t left)
{
    if (left < 3 || s[0] != 0xED || s[1] < 0xA0 || s[1] > 0xBF || (s[2] & 0xC0) != 0x80) return 0;
    return 0xD000u | ((unsigned)(s[1] & 0x3F) << 6) | (s[2] & 0x3F);
}

static char *sanitize(const char *line, size_t len, size_t *out_len)
{
    const unsigned char *s = (const unsigned char *)line;
    char *out = malloc(len + 1);
    size_t i = 0, k = 0;
    unsigned hi, lo, c;
    int v, w;
    if (!out) abort();
    while (i < len) {
        if (s[i] == '\\' && i + 1 < len && s[i + 1] == 'u' && (v = hex4(line + i + 2, len - i - 2)) >= 0) {
            if (v >= 0xD800 && v <= 0xDBFF && i + 11 < len && s[i + 6] == '\\' && s[i + 7] == 'u' &&
                (w = hex4(line + i + 8, len - i - 8)) >= 0xDC00 && w <= 0xDFFF) {
                memcpy(out + k, line + i, 12);
                k += 12;
                i += 12;
            } else if (v >= 0xD800 && v <= 0xDFFF) {
                memcpy(out + k, "\\uFFFD", 6);
                k += 6;
                i += 6;
            } else {
                memcpy(out + k, line + i, 6);
                k += 6;
                i += 6;
            }
        } else if (s[i] == '\\' && i + 1 < len) {
            out[k++] = line[i++];
            out[k++] = line[i++];
        } else if ((hi = raw_surrogate(s + i, len - i)) != 0) {
            lo = raw_surrogate(s + i + 3, len - i - 3);
            if (hi <= 0xDBFF && lo >= 0xDC00) {
                c = 0x10000 + ((hi - 0xD800) << 10) + (lo - 0xDC00);
                out[k++] = (char)(0xF0 | (c >> 18));
                out[k++] = (char)(0x80 | ((c >> 12) & 0x3F));
                out[k++] = (char)(0x80 | ((c >> 6) & 0x3F));
                out[k++] = (char)(0x80 | (c & 0x3F));
                i += 6;
            } else {
                memcpy(out + k, "\xef\xbf\xbd", 3);
                k += 3;
                i += 3;
            }
        } else {
            out[k++] = line[i++];
        }
    }
    out[k] = 0;
    *out_len = k;
    return out;
}

static bool is_ascii_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static bool is_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

static bool word_is(const char *s, size_t n, const char *w) { return strlen(w) == n && memcmp(s, w, n) == 0; }

/* Outside strings, a request may spell only true, false, null, NaN,
   Infinity and -Infinity, in exactly that case. yyjson would also read
   inf, nan and infinity in any case and with a sign; such a line is
   unreadable. */
static bool words_ok(const char *s, size_t n)
{
    size_t i = 0, start;
    bool in_string = false;
    while (i < n) {
        if (in_string) {
            if (s[i] == '\\') i++;
            else if (s[i] == '"') in_string = false;
            i++;
        } else if (s[i] == '"') {
            in_string = true;
            i++;
        } else if (is_letter(s[i])) {
            start = i;
            while (i < n && is_letter(s[i])) i++;
            if (start > 0 && ((s[start - 1] >= '0' && s[start - 1] <= '9') || s[start - 1] == '.'))
                continue;   /* the exponent of a number */
            if (start > 0 && s[start - 1] == '-') {
                if (!word_is(s + start, i - start, "Infinity")) return false;
            } else if (!word_is(s + start, i - start, "true") && !word_is(s + start, i - start, "false") &&
                       !word_is(s + start, i - start, "null") && !word_is(s + start, i - start, "NaN") &&
                       !word_is(s + start, i - start, "Infinity")) {
                return false;
            }
        } else {
            i++;
        }
    }
    return true;
}

/* ---- Replies -------------------------------------------------------------- */

/* Numbers in a value echoed back (an id, a protocol version) are written
   as clients have always seen them: a fraction with as many digits as it
   takes to read back, in exponent form from 1e+16 up and below 1e-04
   ("1e+20", "1.5"), and a number beyond a double as Infinity or
   -Infinity. */
static void echo_number(yyjson_mut_doc *doc, yyjson_mut_val *v)
{
    text t = { NULL, 0, 0 };
    yyjson_mut_val *raw;
    double d;
    if (yyjson_mut_is_real(v)) d = yyjson_mut_get_real(v);
    else if (yyjson_mut_is_raw(v) && strpbrk(yyjson_mut_get_raw(v), ".eEnNiI")) d = strtod(yyjson_mut_get_raw(v), NULL);
    else return;
    text_float(&t, d, 0, 16, "Infinity", "NaN");
    raw = yyjson_mut_rawncpy(doc, t.s, t.n);
    free(t.s);
    if (!raw) abort();
    yyjson_mut_set_raw(v, yyjson_mut_get_raw(raw), yyjson_mut_get_len(raw));
}

static yyjson_mut_val *echo(yyjson_mut_doc *doc, yyjson_val *v)
{
    yyjson_mut_val *copy = yyjson_val_mut_copy(doc, v), **stack = NULL;
    size_t depth = 0, cap = 0;
    if (!copy) abort();
    echo_number(doc, copy);
    if (yyjson_mut_is_ctn(copy)) {
        stack = malloc(sizeof *stack * (cap = 16));
        if (!stack) abort();
        stack[depth++] = copy;
    }
    while (depth) {
        yyjson_mut_val *ctn = stack[--depth], *item, *key;
        yyjson_mut_arr_iter ai;
        yyjson_mut_obj_iter oi;
        bool is_arr = yyjson_mut_is_arr(ctn);
        memset(&ai, 0, sizeof ai);
        memset(&oi, 0, sizeof oi);
        if (is_arr) yyjson_mut_arr_iter_init(ctn, &ai);
        else yyjson_mut_obj_iter_init(ctn, &oi);
        while (is_arr ? (item = yyjson_mut_arr_iter_next(&ai)) != NULL
                      : (key = yyjson_mut_obj_iter_next(&oi)) != NULL && (item = yyjson_mut_obj_iter_get_val(key)) != NULL) {
            if (yyjson_mut_is_ctn(item)) {
                if (depth == cap) {
                    stack = realloc(stack, sizeof *stack * (cap *= 2));
                    if (!stack) abort();
                }
                stack[depth++] = item;
            } else {
                echo_number(doc, item);
            }
        }
    }
    free(stack);
    return copy;
}

/* A string in doc that is not UTF-8 (text from the backend: the core reads
   only valid UTF-8, and cuts text only at character boundaries) is made
   valid by utf8_clean, so the reply still goes out. */
static void clean_string(yyjson_mut_doc *doc, yyjson_mut_val *v)
{
    text t = { NULL, 0, 0 };
    yyjson_mut_val *copy;
    if (!yyjson_mut_is_str(v) || utf8_valid(yyjson_mut_get_str(v), yyjson_mut_get_len(v))) return;
    utf8_clean(&t, yyjson_mut_get_str(v), yyjson_mut_get_len(v));
    copy = yyjson_mut_strncpy(doc, t.s, t.n);
    if (copy) yyjson_mut_set_strn(v, yyjson_mut_get_str(copy), yyjson_mut_get_len(copy));
    free(t.s);
}

static void clean_strings(yyjson_mut_doc *doc)
{
    yyjson_mut_val **stack = NULL, *v, *k;
    size_t n = 0, cap = 0;
    yyjson_mut_arr_iter ai;
    yyjson_mut_obj_iter oi;
#define PUSH(x)                                                   \
    do {                                                          \
        if (n == cap) {                                           \
            cap = cap ? cap * 2 : 16;                             \
            stack = realloc(stack, cap * sizeof *stack);          \
            if (!stack) abort();                                  \
        }                                                         \
        stack[n++] = (x);                                         \
    } while (0)
    if (yyjson_mut_doc_get_root(doc)) PUSH(yyjson_mut_doc_get_root(doc));
    while (n) {
        v = stack[--n];
        if (yyjson_mut_is_arr(v)) {
            yyjson_mut_arr_iter_init(v, &ai);
            while ((k = yyjson_mut_arr_iter_next(&ai)) != NULL) PUSH(k);
        } else if (yyjson_mut_is_obj(v)) {
            yyjson_mut_obj_iter_init(v, &oi);
            while ((k = yyjson_mut_obj_iter_next(&oi)) != NULL) {
                clean_string(doc, k);
                PUSH(yyjson_mut_obj_iter_get_val(k));
            }
        } else {
            clean_string(doc, v);
        }
    }
#undef PUSH
    free(stack);
}

/* The reply in doc, as one line, unless the request was abandoned (sys.h's
   sys_stopping). Text that is not UTF-8 is cleaned first (clean_strings).
   If the reply still cannot be written, which only running out of memory
   can cause, the request gets an internal error instead, and if even that
   fails, nothing. */
static void send(yyjson_mut_doc *doc, yyjson_val *id)
{
    size_t n = 0;
    char *text;
    yyjson_mut_doc *fallback;
    yyjson_mut_val *msg, *error;
    if (sys_stopping()) return;
    text = yyjson_mut_write(doc, YYJSON_WRITE_ALLOW_INF_AND_NAN, &n);
    if (!text) {
        clean_strings(doc);
        text = yyjson_mut_write(doc, YYJSON_WRITE_ALLOW_INF_AND_NAN, &n);
    }
    if (!text && (fallback = yyjson_mut_doc_new(NULL)) != NULL) {
        msg = yyjson_mut_obj(fallback);
        yyjson_mut_doc_set_root(fallback, msg);
        yyjson_mut_obj_add_str(fallback, msg, "jsonrpc", "2.0");
        yyjson_mut_obj_add_val(fallback, msg, "id", id ? echo(fallback, id) : yyjson_mut_null(fallback));
        error = yyjson_mut_obj_add_obj(fallback, msg, "error");
        yyjson_mut_obj_add_int(fallback, error, "code", -32603);
        yyjson_mut_obj_add_str(fallback, error, "message", "internal error: the reply could not be written");
        text = yyjson_mut_write(fallback, YYJSON_WRITE_ALLOW_INF_AND_NAN, &n);
        yyjson_mut_doc_free(fallback);
    }
    if (!text) {
        sys_log("a reply could not be written");
        return;
    }
    sys_write_stdout(text, n);
    free(text);
}

/* A reply to the request with this id, holding result or error. */
static yyjson_mut_val *reply(yyjson_mut_doc *doc, yyjson_val *id)
{
    yyjson_mut_val *msg = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, msg);
    yyjson_mut_obj_add_str(doc, msg, "jsonrpc", "2.0");
    yyjson_mut_obj_add_val(doc, msg, "id", id ? echo(doc, id) : yyjson_mut_null(doc));
    return msg;
}

static bool is(yyjson_val *v, const char *s)
{
    return yyjson_is_str(v) && yyjson_get_len(v) == strlen(s) && memcmp(yyjson_get_str(v), s, strlen(s)) == 0;
}

/* A value for a message: a string as it is, anything else as JSON. */
static char *shown(yyjson_val *v)
{
    char *s;
    size_t n;
    if (yyjson_is_str(v)) {
        n = yyjson_get_len(v);
        s = malloc(n + 1);
        if (!s) abort();
        memcpy(s, yyjson_get_str(v), n + 1);
        return s;
    }
    s = v ? yyjson_val_write(v, YYJSON_WRITE_ALLOW_INF_AND_NAN, NULL) : NULL;
    if (!s) {
        s = malloc(5);
        if (!s) abort();
        strcpy(s, "null");
    }
    return s;
}

/* Who the client is and what it can do, from initialize: kept for later
   (the desktop lock names the client; approvals ask through elicitation
   when it is announced), and logged as
   "client NAME VERSION capabilities JSON". */
static void note_client(yyjson_val *params)
{
    yyjson_val *info = arg_get(params, "clientInfo"), *name = arg_get(info, "name"),
               *version = arg_get(info, "version"), *caps = arg_get(params, "capabilities");
    const char *n = "unknown client", *v = "unknown";
    size_t nlen = strlen(n), vlen = strlen(v);
    char *caps_text = caps ? yyjson_val_write(caps, YYJSON_WRITE_ALLOW_INF_AND_NAN, NULL) : NULL;
    if (yyjson_is_str(name)) {
        n = yyjson_get_str(name);
        nlen = yyjson_get_len(name);
    }
    if (yyjson_is_str(version)) {
        v = yyjson_get_str(version);
        vlen = yyjson_get_len(version);
    }
    free(g_session.client_name);
    g_session.client_name = copy_of(n, nlen);
    g_session.client_elicits = yyjson_is_obj(arg_get(caps, "elicitation"));
    sys_log("client %.*s %.*s capabilities %s", (int)nlen, n, (int)vlen, v, caps_text ? caps_text : "{}");
    free(caps_text);
}

static void initialize(yyjson_mut_doc *doc, yyjson_mut_val *msg, yyjson_val *params)
{
    yyjson_val *pv = arg_get(params, "protocolVersion");
    yyjson_mut_val *result = yyjson_mut_obj_add_obj(doc, msg, "result");
    yyjson_mut_val *info;
    yyjson_mut_obj_add_val(doc, result, "protocolVersion",
                           pv && value_truthy(pv) ? echo(doc, pv)
                                                  : yyjson_mut_str(doc, DEFAULT_PROTOCOL));
    yyjson_mut_obj_add_obj(doc, yyjson_mut_obj_add_obj(doc, result, "capabilities"), "tools");
    info = yyjson_mut_obj_add_obj(doc, result, "serverInfo");
    yyjson_mut_obj_add_str(doc, info, "name", "computer-use-macosx");
    yyjson_mut_obj_add_str(doc, info, "version", CU_VERSION);
}

/* A message the server sends on its own (approval.h). */
void core_write(yyjson_mut_doc *doc) { send(doc, NULL); }

void core_answer(yyjson_val *id, const char *text, size_t n)
{
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *result, *item;
    if (!doc) abort();
    result = yyjson_mut_obj_add_obj(doc, reply(doc, id), "result");
    item = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_str(doc, item, "type", "text");
    yyjson_mut_obj_add_strncpy(doc, item, "text", text, n);
    yyjson_mut_arr_append(yyjson_mut_obj_add_arr(doc, result, "content"), item);
    yyjson_mut_obj_add_bool(doc, result, "isError", false);
    g_session.last_activity = sys_now();
    send(doc, id);
    yyjson_mut_doc_free(doc);
}

/* Takes the desktop lock, once a process: later calls skip the syscall.
   False, with the refusal in out, when another session has it or the lock
   file cannot be used. */
static bool desktop_lock_taken(tool_out *out, const tool_def *tool)
{
    static bool held;
    char *holder = NULL;
    if (held) return true;
    if (sys_desktop_lock(g_session.client_name ? g_session.client_name : "unknown client", &holder)) {
        held = true;
        return true;
    }
    if (holder && strncmp(holder, "error: ", 7) == 0) {
        sys_log("%s: %s", tool->name, holder + 7);
        out_error(out, "%s: %s", tool->name, holder + 7);
    } else {
        sys_log("%s: the desktop is held by %s", tool->name, holder ? holder : "another session");
        out_error(out, "%s: The desktop is in use by another computer-use session (%s); try again when it ends.",
                  tool->name, holder ? holder : "unknown");
    }
    free(holder);
    return false;
}

/* Runs the tool into msg's result. False when the call is not to be
   answered now: it started an approval, which answers it later. */
static bool call_tool(yyjson_mut_doc *doc, yyjson_mut_val *msg, yyjson_val *id, yyjson_val *params)
{
    yyjson_val *name = arg_get(params, "name"), *args = arg_get(params, "arguments");
    const tool_def *tool = NULL;
    tool_out out;
    cu_error err;
    yyjson_mut_val *result = yyjson_mut_obj_add_obj(doc, msg, "result");
    out.doc = doc;
    out.content = yyjson_mut_obj_add_arr(doc, result, "content");
    out.is_error = false;
    if (args && !value_truthy(args)) args = NULL;
    if (yyjson_is_str(name)) tool = tools_find(yyjson_get_str(name), yyjson_get_len(name));
    g_session.last_activity = sys_now();
    g_session.idle_pending = true;
    g_session.hosts_fresh = false;
    g_session.notice_due = false;
    g_session.guarded = false;
    err.text[0] = 0;
    if (!tool) {
        char *s = name && value_truthy(name) ? shown(name) : NULL;
        out_error(&out, "unknown tool: %s", s ? s : "");
        free(s);
    } else if (approval_pending()) {
        out_error(&out, "%s: waiting for the person to approve apps", tool->name);
    } else if (tool->desktop && !desktop_lock_taken(&out, tool)) {
        /* Refused: the reply is built. */
    } else if (args && !yyjson_is_obj(args) && tools_takes_args(tool)) {
        out_error(&out, "%s: arguments must be an object", tool->name);
    } else if (!still_going(&err) || !tool->run(yyjson_is_obj(args) ? args : NULL, &out, &err)) {
        /* What the tool did before it failed is not shown. */
        yyjson_mut_arr_clear(out.content);
        out_error(&out, "%s: %s", tool->name, err.text);
    }
    if (approval_adopt(id)) return false;
    /* The first guarded call says that approvals are off, and the first
       that finds no host says so, each once a session. */
    if (g_session.guarded && grants_off() && !g_session.off_notice_given && !sys_stopping()) {
        out_text(&out, APPROVALS_OFF_NOTICE);
        g_session.off_notice_given = true;
    }
    if (g_session.notice_due && !sys_stopping()) {
        char *notice = host_notice();
        if (notice) out_text(&out, notice);
        free(notice);
        g_session.notice_given = true;
    }
    g_session.last_activity = sys_now();
    yyjson_mut_obj_add_bool(doc, result, "isError", out.is_error);
    return true;
}

void core_handle_line(const char *line, size_t len)
{
    yyjson_doc *in;
    yyjson_val *root, *id, *method, *params;
    yyjson_mut_doc *doc;
    yyjson_mut_val *msg, *error;
    char *clean, *text;
    size_t n;
    while (len && is_ascii_space(line[0])) line++, len--;
    while (len && is_ascii_space(line[len - 1])) len--;
    if (!len) return;
    clean = sanitize(line, len, &n);
    in = words_ok(clean, n) ? yyjson_read(clean, n, YYJSON_READ_BIGNUM_AS_RAW | YYJSON_READ_ALLOW_INF_AND_NAN) : NULL;
    free(clean);
    if (!in) return;
    root = yyjson_doc_get_root(in);
    if (!yyjson_is_obj(root)) {
        yyjson_doc_free(in);
        return;
    }
    id = arg_get(root, "id");
    method = arg_get(root, "method");
    params = arg_get(root, "params");
    if (!yyjson_is_obj(params)) params = NULL;
    doc = yyjson_mut_doc_new(NULL);
    if (!doc) abort();
    if (!method && id && (yyjson_obj_get(root, "result") || yyjson_obj_get(root, "error"))) {
        /* A response to a request of ours: only an elicitation is ever sent. */
        approval_response(root);
    } else if (is(method, "notifications/cancelled")) {
        approval_cancelled(params);
    } else if (is(method, "initialize")) {
        note_client(params);
        initialize(doc, reply(doc, id), params);
        send(doc, id);
    } else if (is(method, "notifications/initialized")) {
        sys_log("initialized");
    } else if (is(method, "tools/list")) {
        msg = reply(doc, id);
        yyjson_mut_obj_add_val(doc, yyjson_mut_obj_add_obj(doc, msg, "result"), "tools", tools_list(doc));
        send(doc, id);
    } else if (is(method, "tools/call")) {
        if (call_tool(doc, reply(doc, id), id, params)) send(doc, id);
    } else if (is(method, "ping")) {
        yyjson_mut_obj_add_obj(doc, reply(doc, id), "result");
        send(doc, id);
    } else if (id && !yyjson_is_null(id)) {
        msg = reply(doc, id);
        error = yyjson_mut_obj_add_obj(doc, msg, "error");
        yyjson_mut_obj_add_int(doc, error, "code", -32601);
        text = shown(method);
        {
            size_t m = strlen(text);
            char *full = malloc(m + sizeof "method not found: ");
            if (!full) abort();
            strcpy(full, "method not found: ");
            strcat(full, text);
            yyjson_mut_obj_add_strcpy(doc, error, "message", full);
            free(full);
        }
        free(text);
        send(doc, id);
    }
    yyjson_mut_doc_free(doc);
    yyjson_doc_free(in);
}

/* ---- Idle and exit -------------------------------------------------------- */

static double idle_deadline(void)
{
    double deadline;
    if (!g_session.idle_pending) return 0;
    deadline = g_session.last_activity + g_session.idle_unhide;
    return isfinite(deadline) ? deadline : 0;
}

double core_deadline(void)
{
    double idle = idle_deadline(), approval = approval_deadline();
    if (!(idle > 0)) return approval;
    if (!(approval > 0)) return idle;
    return approval < idle ? approval : idle;
}

static void idle_fire(void)
{
    cu_error err;
    if (!g_session.idle_pending) return;
    if (!(sys_now() - g_session.last_activity > g_session.idle_unhide)) return;
    g_session.idle_pending = false;
    /* This runs while an approval is pending too, on purpose (ruling R21):
       the person deciding should see their desktop, and nothing can act
       on it meanwhile, since every tools/call gets the busy reply. The
       next guarded call after the answer hides again
       (approval-idle-unhide). */
    if (!g_session.we_hid) {
        sys_log("idle for %gs: nothing is hidden", g_session.idle_unhide);
    } else if (cu_unhide_apps(&err)) {
        sys_log("idle for %gs: unhid the hidden apps", g_session.idle_unhide);
        g_session.we_hid = false;
    } else {
        /* Left for shutdown to try again. */
        sys_log("idle for %gs: unhiding the hidden apps failed: %s", g_session.idle_unhide, err.text);
    }
}

void core_timer_fire(void)
{
    idle_fire();
    approval_fire();
}

/* Nothing is written until the panel is down and the hidden apps are
   shown again: a client that has gone makes the write fail, and the failed
   write ends the process (sys_write_stdout), which must not leave the
   person's apps hidden. That failure calls core_shutdown again, which then
   does nothing. */
void core_shutdown(void)
{
    cu_error err;
    if (g_shutting_down) return;
    g_shutting_down = true;
    approval_close_panel();
    if (g_session.we_hid) {
        if (!cu_unhide_apps(&err)) sys_log("unhide at exit failed: %s", err.text);
        g_session.we_hid = false;
    }
    approval_withdraw();
}
