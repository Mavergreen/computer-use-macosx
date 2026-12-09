/* runner [--tools-list] SCENARIO EXPECTED
   runner --input-lines SCENARIO
   runner --check-stdout EXPECTED FILE [STATUS]
   runner --check-calls EXPECTED FILE
   runner --self-test-mentions
   runner-live --live SCENARIO

   Replays a Task 1 scenario through the C server and the fake backend, as
   record.py replays it through mcp_server.py, and compares the result with
   the recording (tests/PARITY.md, "How fixtures compare"):
     - stdout lines parsed, number kinds exact, object key order ignored,
       strings unit for unit, except that a failure's wording is compared by
       the mentions an annotated entry lists (see below);
     - calls by name, parameter names and numeric value, kind ignored;
     - the exit code exactly.
   Exit status: 0 match, 1 mismatch, 2 usage or I/O error.

   A recorded stdout entry is a string, compared as above, or an object
     {"line": "<the recorded line>", "mentions": ["scroll_amount"]}
     {"line": "<the recorded line>", "item_mentions": {"1": ["key"]}}
   For such an entry the reply must still match the line in everything but
   the wording of the failure: the JSON-RPC kind, id, error.code, isError,
   the number and type of the content items and every non-text field. The
   wording is checked by "mentions", which applies to a JSON-RPC error's
   error.message and to every text item of a result with isError true: each
   mention must occur in the text, case-sensitively. "item_mentions" does the
   same for the listed content items of a result that is not an error (a
   batch summary with a failed step); its other items compare exactly.

   --self-test-mentions checks that rule against built-in cases.

   --tools-list compares only the tools/list replies.

   --input-lines writes the scenario's input lines as stdin bytes, each
   followed by a newline; {"idle": N} entries are left out.

   --check-stdout compares the lines of FILE (stdout captured from a live
   run) with the recorded stdout, by the same rules, and STATUS, if given,
   with the recorded exit code. --check-calls compares
   a live run's call log (its stderr) with the recorded calls, leaving out
   the recording's virtual sleeps and idle markers.

   --live is built into runner-live (CU_RUNNER_LIVE), which links
   src/sys_posix.c and src/stdin_loop.c, but not src/sys_files.c, whose
   sys_home and sys_listdir the fake backend replaces: real time, real
   signals, and the
   real stdin loop on fd 0, writing replies to fd 1. The fake backend still
   answers from the scenario's canned results and listdir, and every backend
   call is written to stderr as one JSON line when it happens. Inherited
   CU_MAVERICKS_* variables are kept, under the scenario's env;
   CU_MAVERICKS_LOG defaults to /dev/null, and the log directory is made
   under $HOME.

   defaults.json is $CU_FAKE_DEFAULTS, or SCENARIO's ../defaults.json. */

#define _POSIX_C_SOURCE 200809L

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/json.h"
#include "../../src/py.h"
#include "../../src/server.h"
#include "fake_backend.h"
#ifdef CU_RUNNER_LIVE
#include "../../src/stdin_loop.h"
#include "../../src/sys_posix.h"
#endif

extern char **environ;

typedef struct { char *s; size_t n; } line;
static line *g_out;
static size_t g_nout;

static void collect(const char *s, size_t n)
{
    g_out = realloc(g_out, (g_nout + 1) * sizeof *g_out);
    if (!g_out) abort();
    g_out[g_nout].s = malloc(n ? n : 1);
    if (!g_out[g_nout].s) abort();
    memcpy(g_out[g_nout].s, s, n);
    g_out[g_nout].n = n;
    g_nout++;
}

static char *read_file(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    char *buf = NULL;
    size_t cap = 0, got;
    if (!f) return NULL;
    *n = 0;
    for (;;) {
        if (*n + 4096 > cap) {
            cap = cap ? cap * 2 : 65536;
            buf = realloc(buf, cap);
            if (!buf) abort();
        }
        got = fread(buf + *n, 1, cap - *n, f);
        *n += got;
        if (got == 0) break;
    }
    fclose(f);
    return buf;
}

static jv *load_json(const char *path)
{
    size_t n;
    char *text = read_file(path, &n);
    jv *v;
    if (!text) {
        fprintf(stderr, "runner: cannot read %s\n", path);
        exit(2);
    }
    v = json_parse(text, n);
    free(text);
    if (!v) {
        fprintf(stderr, "runner: %s is not JSON\n", path);
        exit(2);
    }
    return v;
}

/* record._line_bytes: each UTF-16 unit on its own as UTF-8 (so a lone or
   paired surrogate is 3 bytes), except U+DC80..U+DCFF, which stand for the
   raw bytes 0x80..0xFF. */
static char *line_bytes(const jv *s, size_t *n)
{
    const uint16_t *u = jv_str_units(s);
    size_t len = jv_str_len(s), i, k = 0;
    char *out = malloc(len * 3 + 1);
    if (!out) abort();
    for (i = 0; i < len; i++) {
        unsigned c = u[i];
        if (c >= 0xDC80 && c <= 0xDCFF) {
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
        if (out[k - 1] == '\n') {
            fprintf(stderr, "runner: input lines must not contain a newline\n");
            exit(2);
        }
    }
    *n = k;
    return out;
}

static const jv *obj_get_units(const jv *o, const jv *key)
{
    size_t i;
    for (i = 0; i < jv_obj_len(o); i++) {
        const jv *k = jv_obj_key(o, i);
        if (jv_str_len(k) == jv_str_len(key) &&
            memcmp(jv_str_units(k), jv_str_units(key), jv_str_len(key) * 2) == 0)
            return jv_obj_val(o, i);
    }
    return NULL;
}

static int is_number(jv_kind k) { return k == JV_INT || k == JV_LONG || k == JV_FLOAT; }

static double number(const jv *v)
{
    switch (jv_kind_of(v)) {
    case JV_INT: return (double)jv_int_val(v);
    case JV_LONG: return strtod(jv_long_text(v), NULL);
    default: return jv_float_val(v);
    }
}

/* Strings of the reply being compared that the mentions rule has already
   judged: deep_eq treats them as equal to whatever the recording holds. */
static const jv **g_skip;
static size_t g_nskip;

static int is_skipped(const jv *v)
{
    size_t i;
    for (i = 0; i < g_nskip; i++)
        if (g_skip[i] == v) return 1;
    return 0;
}

/* loose: numbers compare by value whatever their kind (the calls rule). */
static int deep_eq(const jv *a, const jv *b, int loose)
{
    jv_kind ka = jv_kind_of(a), kb = jv_kind_of(b);
    size_t i;
    if (loose && is_number(ka) && is_number(kb)) {
        double x = number(a), y = number(b);
        if (ka == JV_LONG && kb == JV_LONG) return strcmp(jv_long_text(a), jv_long_text(b)) == 0;
        if (ka == JV_LONG || kb == JV_LONG) return 0;
        return x == y || (isnan(x) && isnan(y));
    }
    if (ka != kb) return 0;
    switch (ka) {
    case JV_NULL: return 1;
    case JV_BOOL: return jv_bool_val(a) == jv_bool_val(b);
    case JV_INT: return jv_int_val(a) == jv_int_val(b);
    case JV_LONG: return strcmp(jv_long_text(a), jv_long_text(b)) == 0;
    case JV_FLOAT: {
        double x = jv_float_val(a), y = jv_float_val(b);
        if (isnan(x) || isnan(y)) return isnan(x) && isnan(y);
        return x == y && signbit(x) == signbit(y);
    }
    case JV_STR:
        if (is_skipped(a)) return 1;
        return jv_str_len(a) == jv_str_len(b) &&
               memcmp(jv_str_units(a), jv_str_units(b), jv_str_len(a) * 2) == 0;
    case JV_ARR:
        if (jv_arr_len(a) != jv_arr_len(b)) return 0;
        for (i = 0; i < jv_arr_len(a); i++)
            if (!deep_eq(jv_arr_get(a, i), jv_arr_get(b, i), loose)) return 0;
        return 1;
    case JV_OBJ:
        if (jv_obj_len(a) != jv_obj_len(b)) return 0;
        for (i = 0; i < jv_obj_len(a); i++) {
            const jv *other = obj_get_units(b, jv_obj_key(a, i));
            if (!other || !deep_eq(jv_obj_val(a, i), other, loose)) return 0;
        }
        return 1;
    }
    return 0;
}

/* A recorded stdout entry, back to the bytes Python wrote. An annotated
   entry is an object holding the recorded line. */
static const jv *entry_line(const jv *entry)
{
    return jv_kind_of(entry) == JV_OBJ ? jv_obj_get(entry, "line") : entry;
}

static char *expected_line(const jv *entry, size_t *n)
{
    const jv *s = entry_line(entry);
    if (!s || jv_kind_of(s) != JV_STR) {
        fprintf(stderr, "runner: a recorded stdout entry has no line string\n");
        exit(2);
    }
    return jv_str_to_utf8_n(s, n);
}

static int contains(const char *hay, size_t n, const char *needle, size_t m)
{
    size_t i;
    for (i = 0; i + m <= n; i++)
        if (memcmp(hay + i, needle, m) == 0) return 1;
    return 0;
}

/* Does the text hold every mention? */
static int mentions_ok(const jv *text, const jv *mentions)
{
    size_t i, n, m;
    char *t = jv_str_to_utf8_n(text, &n);
    int ok = 1;
    for (i = 0; ok && i < jv_arr_len(mentions); i++) {
        const jv *want = jv_arr_get(mentions, i);
        char *w;
        if (jv_kind_of(want) != JV_STR) {
            fprintf(stderr, "runner: a mention is not a string\n");
            exit(2);
        }
        w = jv_str_to_utf8_n(want, &m);
        ok = contains(t, n, w, m);
        free(w);
    }
    free(t);
    return ok;
}

static const jv *text_of(const jv *item)
{
    const jv *type, *text;
    if (!item || jv_kind_of(item) != JV_OBJ) return NULL;
    type = jv_obj_get(item, "type");
    text = jv_obj_get(item, "text");
    if (!type || jv_kind_of(type) != JV_STR || !jv_str_eq(type, "text")) return NULL;
    return text && jv_kind_of(text) == JV_STR ? text : NULL;
}

static const jv *content_of(const jv *msg)
{
    const jv *result = msg ? jv_obj_get(msg, "result") : NULL;
    const jv *content = result && jv_kind_of(result) == JV_OBJ ? jv_obj_get(result, "content") : NULL;
    return content && jv_kind_of(content) == JV_ARR ? content : NULL;
}

/* One text of the reply whose wording is judged by mentions. */
static int judge(const jv *got_text, const jv *mentions)
{
    if (!got_text || !mentions_ok(got_text, mentions)) return 0;
    g_skip = realloc(g_skip, (g_nskip + 1) * sizeof *g_skip);
    if (!g_skip) abort();
    g_skip[g_nskip++] = got_text;
    return 1;
}

/* An annotated entry: the reply must match the recorded line except for the
   wording of the failure, which must hold the mentions. */
static int annotated_eq(const jv *got, const jv *want, const jv *entry)
{
    const jv *mentions = jv_obj_get(entry, "mentions");
    const jv *item_mentions = jv_obj_get(entry, "item_mentions");
    const jv *werr = jv_obj_get(want, "error"), *wres = jv_obj_get(want, "result");
    const jv *wcontent = content_of(want), *gcontent = content_of(got);
    const jv *iserr = wres && jv_kind_of(wres) == JV_OBJ ? jv_obj_get(wres, "isError") : NULL;
    int failure = werr || (iserr && jv_kind_of(iserr) == JV_BOOL && jv_bool_val(iserr));
    size_t i;
    int ok = 1;
    if (mentions && jv_kind_of(mentions) != JV_ARR) {
        fprintf(stderr, "runner: mentions is not an array\n");
        exit(2);
    }
    if (mentions && !failure) {
        fprintf(stderr, "runner: mentions on a line that is not a failure; use item_mentions\n");
        exit(2);
    }
    g_nskip = 0;
    if (mentions && werr) {
        const jv *gerr = jv_obj_get(got, "error");
        const jv *gmsg = gerr && jv_kind_of(gerr) == JV_OBJ ? jv_obj_get(gerr, "message") : NULL;
        const jv *wmsg = jv_kind_of(werr) == JV_OBJ ? jv_obj_get(werr, "message") : NULL;
        if (!wmsg || jv_kind_of(wmsg) != JV_STR) {
            fprintf(stderr, "runner: the recorded error has no message\n");
            exit(2);
        }
        ok = gmsg && jv_kind_of(gmsg) == JV_STR && judge(gmsg, mentions);
    } else if (mentions) {
        for (i = 0; ok && wcontent && i < jv_arr_len(wcontent); i++) {
            if (!text_of(jv_arr_get(wcontent, i))) continue;
            ok = gcontent && i < jv_arr_len(gcontent) &&
                 judge(text_of(jv_arr_get(gcontent, i)), mentions);
        }
    }
    if (ok && item_mentions) {
        if (jv_kind_of(item_mentions) != JV_OBJ) {
            fprintf(stderr, "runner: item_mentions is not an object\n");
            exit(2);
        }
        for (i = 0; ok && i < jv_obj_len(item_mentions); i++) {
            char *k = jv_str_to_utf8(jv_obj_key(item_mentions, i)), *end;
            unsigned long idx = strtoul(k, &end, 10);
            if (!*k || *end || !wcontent || idx >= jv_arr_len(wcontent) ||
                !text_of(jv_arr_get(wcontent, idx))) {
                fprintf(stderr, "runner: item_mentions names no recorded text item: %s\n", k);
                exit(2);
            }
            free(k);
            ok = gcontent && idx < jv_arr_len(gcontent) &&
                 judge(text_of(jv_arr_get(gcontent, idx)), jv_obj_val(item_mentions, i));
        }
    }
    ok = ok && deep_eq(got, want, 0);
    g_nskip = 0;
    return ok;
}

static int stdout_line_eq(const line *got, const jv *entry)
{
    size_t n;
    char *w = expected_line(entry, &n);
    jv *a = json_parse(got->s, got->n), *b = json_parse(w, n);
    int eq;
    if (jv_kind_of(entry) == JV_OBJ)
        eq = a && b && jv_kind_of(b) == JV_OBJ && annotated_eq(a, b, entry);
    else
        eq = a && b && deep_eq(a, b, 0);
    jv_unref(a);
    jv_unref(b);
    free(w);
    return eq;
}

static void show_stdout(const char *tag, size_t i, const line *got, const jv *want)
{
    size_t n;
    char *w = want ? expected_line(want, &n) : NULL;
    fprintf(stderr, "  %s stdout[%lu]\n", tag, (unsigned long)i);
    if (w) fprintf(stderr, "    want: %.*s\n", (int)n, w);
    if (got) fprintf(stderr, "    got:  %.*s\n", (int)got->n, got->s);
    free(w);
}

static void show_call(const char *tag, size_t i, const jv *got, const jv *want)
{
    char *g = got ? json_dump_py(got, 0) : NULL, *w = want ? json_dump_py(want, 0) : NULL;
    fprintf(stderr, "  %s calls[%lu]\n", tag, (unsigned long)i);
    if (w) fprintf(stderr, "    want: %s\n", w);
    if (g) fprintf(stderr, "    got:  %s\n", g);
    free(g);
    free(w);
}

/* Compare the collected stdout with the recording's. */
static int compare_stdout(const jv *want)
{
    const jv *ws = jv_obj_get(want, "stdout");
    size_t i, nws = jv_arr_len(ws);
    for (i = 0; i < g_nout || i < nws; i++) {
        if (i >= g_nout) {
            show_stdout("missing", i, NULL, jv_arr_get(ws, i));
            return 0;
        }
        if (i >= nws) {
            show_stdout("extra", i, &g_out[i], NULL);
            return 0;
        }
        if (!stdout_line_eq(&g_out[i], jv_arr_get(ws, i))) {
            show_stdout("differs:", i, &g_out[i], jv_arr_get(ws, i));
            return 0;
        }
    }
    return 1;
}

#ifndef CU_RUNNER_LIVE
/* Compare the run with the recording: stdout, calls and exit. */
static int compare(const jv *want, int status)
{
    const jv *wc = jv_obj_get(want, "calls");
    const jv *calls = fake_calls();
    size_t i, nwc = jv_arr_len(wc), ngc = jv_arr_len(calls);
    int ok = compare_stdout(want);
    for (i = 0; i < ngc || i < nwc; i++) {
        if (i >= ngc) {
            show_call("missing", i, NULL, jv_arr_get(wc, i));
            ok = 0;
            break;
        }
        if (i >= nwc) {
            show_call("extra", i, jv_arr_get(calls, i), NULL);
            ok = 0;
            break;
        }
        if (!deep_eq(jv_arr_get(calls, i), jv_arr_get(wc, i), 1)) {
            show_call("differs:", i, jv_arr_get(calls, i), jv_arr_get(wc, i));
            ok = 0;
            break;
        }
    }
    if (status != jv_int_val(jv_obj_get(want, "exit"))) {
        fprintf(stderr, "  exit: want %lld, got %d\n", jv_int_val(jv_obj_get(want, "exit")), status);
        ok = 0;
    }
    return ok;
}

/* Is this stdout line a tools/list reply? Returns its parsed form. */
static jv *tools_reply(const char *s, size_t n)
{
    jv *msg = json_parse(s, n);
    const jv *result = msg ? jv_obj_get(msg, "result") : NULL;
    if (result && jv_obj_get(result, "tools")) return msg;
    jv_unref(msg);
    return NULL;
}

static int compare_tools_list(const jv *want)
{
    const jv *ws = jv_obj_get(want, "stdout");
    size_t i, k = 0, n, matched = 0, bytes_same = 0;
    for (i = 0; i < jv_arr_len(ws); i++) {
        char *w = expected_line(jv_arr_get(ws, i), &n);
        jv *wr = tools_reply(w, n), *gr = NULL;
        if (!wr) {
            free(w);
            continue;
        }
        while (k < g_nout && !(gr = tools_reply(g_out[k].s, g_out[k].n))) k++;
        if (!gr || !deep_eq(gr, wr, 0)) {
            fprintf(stderr, "  tools/list reply %lu differs\n", (unsigned long)matched);
            jv_unref(gr);
            jv_unref(wr);
            free(w);
            return 0;
        }
        if (g_out[k].n == n && memcmp(g_out[k].s, w, n) == 0) bytes_same++;
        matched++;
        k++;
        jv_unref(gr);
        jv_unref(wr);
        free(w);
    }
    if (!matched) {
        fprintf(stderr, "  no tools/list reply recorded\n");
        return 0;
    }
    printf("tools/list: %lu repl%s match%s\n", (unsigned long)matched, matched == 1 ? "y" : "ies",
           bytes_same == matched ? ", byte for byte" : "");
    return 1;
}

#endif

#ifndef CU_RUNNER_LIVE
/* --self-test-mentions: the mentions rule on built-in cases. */
typedef struct {
    const char *name;
    const char *want;   /* the recorded reply, or "" for the entry alone */
    const char *extra;  /* what follows "line" in the entry; NULL: a bare string */
    const char *got;
    int pass;
} mention_case;

#define RPC(id, code, msg) \
    "{\"jsonrpc\":\"2.0\",\"id\":" id ",\"error\":{\"code\":" code ",\"message\":\"" msg "\"}}"
#define RES(id, content, err) \
    "{\"jsonrpc\":\"2.0\",\"id\":" id ",\"result\":{\"content\":[" content "]" err "}}"
#define TXT(t) "{\"type\":\"text\",\"text\":\"" t "\"}"
#define IMG(m) "{\"type\":\"image\",\"mimeType\":\"" m "\",\"data\":\"SU1H\"}"
#define ISERR ",\"isError\":true"
#define NOERR ",\"isError\":false"
#define TOOLERR(id, text, img, err) RES(id, TXT(text) "," IMG(img), err)

/* The entry for a case: the recorded reply as a JSON string, then extra. */
static char *case_entry(const mention_case *c)
{
    size_t n = strlen(c->want), i, k = 0;
    char *out = malloc(n * 2 + strlen(c->extra ? c->extra : "") + 32);
    if (!out) abort();
    if (c->extra) k += (size_t)sprintf(out + k, "{\"line\":");
    out[k++] = '"';
    for (i = 0; i < n; i++) {
        if (c->want[i] == '"' || c->want[i] == '\\') out[k++] = '\\';
        out[k++] = c->want[i];
    }
    out[k++] = '"';
    if (c->extra) k += (size_t)sprintf(out + k, ",%s}", c->extra);
    out[k] = 0;
    return out;
}

static int run_mention_case(const mention_case *c)
{
    line got;
    char *text = case_entry(c);
    jv *entry = json_parse(text, strlen(text));
    int eq;
    if (!entry) {
        fprintf(stderr, "self-test: bad entry in case %s\n", c->name);
        exit(2);
    }
    got.s = (char *)c->got;
    got.n = strlen(c->got);
    eq = stdout_line_eq(&got, entry);
    jv_unref(entry);
    free(text);
    return eq;
}

static int self_test_mentions(void)
{
#define TOOL_WANT TOOLERR("3", "KeyError: 'scroll_amount'", "image/jpeg", ISERR)
#define TOOL_EXTRA "\"mentions\":[\"scroll_amount\"]"
#define RPC_WANT RPC("\"a\"", "-32601", "method not found: resources/list")
#define RPC_EXTRA "\"mentions\":[\"resources/list\"]"
#define BATCH_WANT RES("7", TXT("action 0 (key): Key pressed.") "," TXT("action 1 (key): error - KeyError: 'text'"), NOERR)
#define BATCH_EXTRA "\"item_mentions\":{\"1\":[\"key\",\"text\"]}"
    static const mention_case cases[] = {
        {"identical reply passes", TOOL_WANT, TOOL_EXTRA, TOOLERR("3", "KeyError: 'scroll_amount'", "image/jpeg", ISERR), 1},
        {"reworded text holding the mention passes", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("3", "scroll: scroll_amount is required", "image/jpeg", ISERR), 1},
        {"text lacking the mention fails", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("3", "something went wrong", "image/jpeg", ISERR), 0},
        {"mentions are case-sensitive", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("3", "SCROLL_AMOUNT is required", "image/jpeg", ISERR), 0},
        {"a different id fails", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("4", "scroll_amount is required", "image/jpeg", ISERR), 0},
        {"a different id type fails", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("\"3\"", "scroll_amount is required", "image/jpeg", ISERR), 0},
        {"isError false fails", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("3", "scroll_amount is required", "image/jpeg", NOERR), 0},
        {"isError missing fails", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("3", "scroll_amount is required", "image/jpeg", ""), 0},
        {"a non-text field differing fails", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("3", "scroll_amount is required", "image/png", ISERR), 0},
        {"a different item count fails", TOOL_WANT, TOOL_EXTRA,
         RES("3", TXT("scroll_amount is required"), ISERR), 0},
        {"a different item type fails", TOOL_WANT, TOOL_EXTRA,
         RES("3", IMG("image/jpeg") "," TXT("scroll_amount is required"), ISERR), 0},
        {"a JSON-RPC error with a reworded message passes", RPC_WANT, RPC_EXTRA,
         RPC("\"a\"", "-32601", "No such method: resources/list."), 1},
        {"a JSON-RPC message lacking the mention fails", RPC_WANT, RPC_EXTRA,
         RPC("\"a\"", "-32601", "no such method"), 0},
        {"a different error.code fails", RPC_WANT, RPC_EXTRA,
         RPC("\"a\"", "-32602", "method not found: resources/list"), 0},
        {"a different JSON-RPC id fails", RPC_WANT, RPC_EXTRA,
         RPC("\"b\"", "-32601", "method not found: resources/list"), 0},
        {"a result where an error was recorded fails", RPC_WANT, RPC_EXTRA,
         RES("\"a\"", TXT("resources/list"), ""), 0},
        {"a failed step reworded passes", BATCH_WANT, BATCH_EXTRA,
         RES("7", TXT("action 0 (key): Key pressed.") "," TXT("step 1 (key) lacks text"), NOERR), 1},
        {"a failed step lacking a mention fails", BATCH_WANT, BATCH_EXTRA,
         RES("7", TXT("action 0 (key): Key pressed.") "," TXT("step 1 failed"), NOERR), 0},
        {"another item of a batch differing fails", BATCH_WANT, BATCH_EXTRA,
         RES("7", TXT("action 0 (key): Pressed.") "," TXT("step 1 (key) lacks text"), NOERR), 0},
        {"a bare string compares byte for byte", RES("3", TXT("Moved."), ""), NULL,
         RES("3", TXT("Moved."), ""), 1},
        {"a bare string with other wording fails", RES("3", TXT("Moved."), ""), NULL,
         RES("3", TXT("Moved it."), ""), 0},
    };
    size_t i, bad = 0;
    for (i = 0; i < sizeof cases / sizeof *cases; i++) {
        int got = run_mention_case(&cases[i]);
        if (got != cases[i].pass) {
            fprintf(stderr, "self-test: %s: want %s, got %s\n", cases[i].name,
                    cases[i].pass ? "PASS" : "FAIL", got ? "PASS" : "FAIL");
            bad++;
        }
    }
    printf("%s mentions self-test (%lu cases)\n", bad ? "FAIL" : "PASS",
           (unsigned long)(sizeof cases / sizeof *cases));
    return bad ? 1 : 0;
}
#endif

static void set_env(const jv *env, int strip)
{
    char **names = NULL;
    size_t n = 0, i, len;
    /* record.py removes every inherited CU_MAVERICKS_* variable. */
    for (i = 0; strip && environ[i]; i++) {
        if (strncmp(environ[i], "CU_MAVERICKS_", 13) != 0) continue;
        len = strcspn(environ[i], "=");
        names = realloc(names, (n + 1) * sizeof *names);
        if (!names) abort();
        names[n] = malloc(len + 1);
        if (!names[n]) abort();
        memcpy(names[n], environ[i], len);
        names[n][len] = 0;
        n++;
    }
    for (i = 0; i < n; i++) {
        unsetenv(names[i]);
        free(names[i]);
    }
    free(names);
    for (i = 0; env && i < jv_obj_len(env); i++) {
        char *k = jv_str_to_utf8(jv_obj_key(env, i)), *v = jv_str_to_utf8(jv_obj_val(env, i));
        setenv(k, v, 1);
        free(k);
        free(v);
    }
}

static const char *base_name(const char *path, char *buf, size_t n)
{
    const char *slash = strrchr(path, '/'), *b = slash ? slash + 1 : path;
    size_t len = strlen(b);
    if (len > 5 && strcmp(b + len - 5, ".json") == 0) len -= 5;
    if (len >= n) len = n - 1;
    memcpy(buf, b, len);
    buf[len] = 0;
    return buf;
}

static jv *load_defaults(const char *scenario_path)
{
    const char *defaults_env = getenv("CU_FAKE_DEFAULTS"), *slash;
    char *path;
    size_t dir;
    jv *v;
    if (defaults_env) return load_json(defaults_env);
    slash = strrchr(scenario_path, '/');
    dir = slash ? (size_t)(slash - scenario_path) + 1 : 0;
    path = malloc(dir + sizeof "../defaults.json");
    if (!path) abort();
    memcpy(path, scenario_path, dir);
    strcpy(path + dir, "../defaults.json");
    v = load_json(path);
    free(path);
    return v;
}

/* --input-lines: the scenario's lines, as the bytes a client would send. */
static int input_lines(const char *scenario_path)
{
    jv *scenario = load_json(scenario_path);
    const jv *input = jv_obj_get(scenario, "input");
    size_t i, n;
    for (i = 0; input && i < jv_arr_len(input); i++) {
        const jv *item = jv_arr_get(input, i);
        char *bytes;
        if (jv_kind_of(item) != JV_STR) continue;
        bytes = line_bytes(item, &n);
        fwrite(bytes, 1, n, stdout);
        fputc('\n', stdout);
        free(bytes);
    }
    jv_unref(scenario);
    return fflush(stdout) == 0 ? 0 : 2;
}

/* --check-stdout: FILE's lines against the recorded stdout, and the exit
   status too when one is given. */
static int check_stdout(const char *expected_path, const char *file, const char *status)
{
    jv *want = load_json(expected_path);
    size_t n, start = 0, i;
    char *text = read_file(file, &n), name[256];
    int ok;
    if (!text) {
        fprintf(stderr, "runner: cannot read %s\n", file);
        return 2;
    }
    for (i = 0; i < n; i++) {
        if (text[i] == '\n') {
            collect(text + start, i - start);
            start = i + 1;
        }
    }
    if (start < n) collect(text + start, n - start);
    free(text);
    ok = compare_stdout(want);
    if (status && atoi(status) != jv_int_val(jv_obj_get(want, "exit"))) {
        fprintf(stderr, "  exit: want %lld, got %s\n", jv_int_val(jv_obj_get(want, "exit")), status);
        ok = 0;
    }
    jv_unref(want);
    printf("%s %s (live stdout, %lu lines)\n", ok ? "PASS" : "FAIL",
           base_name(expected_path, name, sizeof name), (unsigned long)g_nout);
    return ok ? 0 : 1;
}

/* --check-calls: FILE's call log (runner-live's stderr, one JSON call per
   line) against the recorded calls, leaving out the recording's virtual
   sleeps and idle markers, which a live run does not log. */
static int check_calls(const char *expected_path, const char *file)
{
    jv *want = load_json(expected_path), *got = jv_arr(), *v;
    const jv *wc = jv_obj_get(want, "calls");
    size_t n, start = 0, i, k = 0;
    char *text = read_file(file, &n), name[256];
    int ok = 1;
    if (!text) {
        fprintf(stderr, "runner: cannot read %s\n", file);
        return 2;
    }
    for (i = 0; i <= n; i++) {
        if (i == n || text[i] == '\n') {
            v = i > start ? json_parse(text + start, i - start) : NULL;
            if (v && jv_kind_of(v) == JV_ARR) jv_arr_push(got, v);
            else jv_unref(v);
            start = i + 1;
        }
    }
    free(text);
    for (i = 0; ok && i < jv_arr_len(wc); i++) {
        const jv *c = jv_arr_get(wc, i), *cname = jv_arr_get(c, 0);
        if (jv_str_eq(cname, "sleep") || jv_str_eq(cname, "idle")) continue;
        if (k >= jv_arr_len(got)) {
            show_call("missing", k, NULL, c);
            ok = 0;
        } else if (!deep_eq(jv_arr_get(got, k), c, 1)) {
            show_call("differs:", k, jv_arr_get(got, k), c);
            ok = 0;
        }
        k++;
    }
    if (ok && k < jv_arr_len(got)) {
        show_call("extra", k, jv_arr_get(got, k), NULL);
        ok = 0;
    }
    printf("%s %s (live calls, %lu)\n", ok ? "PASS" : "FAIL",
           base_name(expected_path, name, sizeof name), (unsigned long)jv_arr_len(got));
    jv_unref(got);
    jv_unref(want);
    return ok ? 0 : 1;
}

#ifdef CU_RUNNER_LIVE
/* --live: the real stdin loop on fd 0, over the scenario's fake backend. */
static int live(const char *scenario_path)
{
    jv *scenario = load_json(scenario_path), *defaults = load_defaults(scenario_path);
    fake_configure(scenario, defaults);
    fake_stream_calls(stderr);
    set_env(jv_obj_get(scenario, "env"), 0);
    if (!getenv("CU_MAVERICKS_LOG")) setenv("CU_MAVERICKS_LOG", "/dev/null", 1);
    sys_install_signals();
    /* The fake's sys_home() is "~"; the log directory goes under $HOME. */
    if (!getenv("HOME")) {
        fprintf(stderr, "runner-live: HOME is not set\n");
        return 2;
    }
    if (sys_open_log(getenv("HOME"))) return 1;
    server_set_output(sys_write_stdout);
    if (server_init()) return 1;
    return stdin_loop_run(0);
}
#endif

#ifndef CU_RUNNER_LIVE
/* Replay: the scenario through server_handle_line on the virtual clock. */
static int replay(int argc, char **argv)
{
    int tools_only = 0, fatal = 0, status, ok;
    const char *scenario_path, *expected_path;
    char name[256];
    jv *scenario, *want, *defaults, *input;
    size_t i;

    if (argc > 1 && strcmp(argv[1], "--tools-list") == 0) {
        tools_only = 1;
        argc--;
        argv++;
    }
    if (argc != 3) {
        fprintf(stderr, "usage: runner [--tools-list] SCENARIO EXPECTED\n"
                        "       runner --input-lines SCENARIO\n"
                        "       runner --check-stdout EXPECTED FILE [STATUS]\n"
                        "       runner --check-calls EXPECTED FILE\n");
        return 2;
    }
    scenario_path = argv[1];
    expected_path = argv[2];
    base_name(scenario_path, name, sizeof name);
    scenario = load_json(scenario_path);
    want = load_json(expected_path);
    defaults = load_defaults(scenario_path);

    fake_configure(scenario, defaults);
    set_env(jv_obj_get(scenario, "env"), 1);
    server_set_output(collect);
    if (server_init()) {
        fatal = 1;
    } else {
        input = jv_obj_get(scenario, "input");
        for (i = 0; input && i < jv_arr_len(input) && !fatal; i++) {
            const jv *item = jv_arr_get(input, i);
            if (jv_kind_of(item) == JV_OBJ) {
                long long n = jv_int_val(jv_obj_get(item, "idle")), s;
                jv *marker = jv_obj();
                jv_obj_set(marker, "seconds", jv_int(n));
                fake_append_call("idle", marker);
                for (s = 0; s < n && !fatal; s++) {
                    fake_advance(1.0);
                    fatal = server_idle_tick();
                }
            } else {
                size_t n;
                char *bytes = line_bytes(item, &n);
                fatal = server_handle_line(bytes, n);
                free(bytes);
            }
        }
    }
    server_unhide_on_exit();   /* main's finally */
    status = fatal ? 1 : 0;

    if (tools_only) {
        ok = compare_tools_list(want);
        printf("%s %s (tools/list)\n", ok ? "PASS" : "FAIL", name);
        return ok ? 0 : 1;
    }
    ok = compare(want, status);
    printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    return ok ? 0 : 1;
}
#endif

int main(int argc, char **argv)
{
#ifndef CU_RUNNER_LIVE
    if (argc == 2 && strcmp(argv[1], "--self-test-mentions") == 0) return self_test_mentions();
#endif
    if (argc == 3 && strcmp(argv[1], "--input-lines") == 0) return input_lines(argv[2]);
    if ((argc == 4 || argc == 5) && strcmp(argv[1], "--check-stdout") == 0)
        return check_stdout(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if (argc == 4 && strcmp(argv[1], "--check-calls") == 0) return check_calls(argv[2], argv[3]);
#ifdef CU_RUNNER_LIVE
    if (argc == 3 && strcmp(argv[1], "--live") == 0) return live(argv[2]);
    fprintf(stderr, "usage: runner-live --live SCENARIO\n");
    return 2;
#else
    return replay(argc, argv);
#endif
}
