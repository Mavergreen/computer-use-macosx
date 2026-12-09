/* runner [--tools-list] SCENARIO EXPECTED

   Replays a Task 1 scenario through the C server and the fake backend, as
   record.py replays it through mcp_server.py, and compares the result with
   the recording (tests/PARITY.md, "How fixtures compare"):
     - stdout lines parsed, number kinds exact, object key order ignored,
       strings unit for unit;
     - calls by name, parameter names and numeric value, kind ignored;
     - the exit code exactly.
   Exit status: 0 match, 1 mismatch, 2 usage or I/O error, 77 skipped.

   --tools-list compares only the tools/list replies.

   defaults.json is $CU_FAKE_DEFAULTS, or SCENARIO's ../defaults.json. */

#define _POSIX_C_SOURCE 200112L

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/json.h"
#include "../../src/py.h"
#include "../../src/server.h"
#include "fake_backend.h"

extern char **environ;

/* Task 4 ports these tools. A scenario listed in TASK4_PENDING runs only up
   to its first call of one, and that prefix must match the recording; the
   scenario then reports SKIP (task 4). Task 4 deletes both lists. */
static const char *const TASK4_TOOLS[] = {
    "screenshot", "zoom", "left_click", "right_click", "middle_click", "double_click",
    "triple_click", "scroll", "left_click_drag", "mouse_move", "switch_display",
    "cursor_position", "computer_batch",
};
static const char *const TASK4_PENDING[] = {
    "batch", "displays", "eof-unhide", "fatal-params-null", "handshake", "host-guard",
    "idle", "idle-env", "malformed", "tools-basic", "unicode",
};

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

static int in_list(const jv *str, const char *const *list, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (jv_str_eq(str, list[i])) return 1;
    return 0;
}

/* Is this input line a tools/call of a tool Task 4 ports? */
static int is_task4_call(const char *bytes, size_t n)
{
    jv *msg = json_parse(bytes, n);
    const jv *params, *name;
    int hit = 0;
    if (!msg) return 0;
    params = jv_obj_get(msg, "params");
    name = params ? jv_obj_get(params, "name") : NULL;
    if (jv_str_eq(jv_obj_get(msg, "method"), "tools/call") && name)
        hit = in_list(name, TASK4_TOOLS, sizeof TASK4_TOOLS / sizeof TASK4_TOOLS[0]);
    jv_unref(msg);
    return hit;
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

/* A recorded stdout entry, back to the bytes Python wrote. */
static char *expected_line(const jv *s, size_t *n) { return jv_str_to_utf8_n(s, n); }

static int stdout_line_eq(const line *got, const jv *want)
{
    size_t n;
    char *w = expected_line(want, &n);
    jv *a = json_parse(got->s, got->n), *b = json_parse(w, n);
    int eq = a && b && deep_eq(a, b, 0);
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

/* Compare the run with the recording. In prefix mode the run may stop
   early: each line and call it has must match, and exit is not compared. */
static int compare(const jv *want, int status, int prefix)
{
    const jv *ws = jv_obj_get(want, "stdout"), *wc = jv_obj_get(want, "calls");
    const jv *calls = fake_calls();
    size_t i, nws = jv_arr_len(ws), nwc = jv_arr_len(wc), ngc = jv_arr_len(calls);
    int ok = 1;
    for (i = 0; i < g_nout || i < nws; i++) {
        if (i >= g_nout) {
            if (prefix) break;
            show_stdout("missing", i, NULL, jv_arr_get(ws, i));
            ok = 0;
            break;
        }
        if (i >= nws) {
            show_stdout("extra", i, &g_out[i], NULL);
            ok = 0;
            break;
        }
        if (!stdout_line_eq(&g_out[i], jv_arr_get(ws, i))) {
            show_stdout("differs:", i, &g_out[i], jv_arr_get(ws, i));
            ok = 0;
            break;
        }
    }
    for (i = 0; i < ngc || i < nwc; i++) {
        if (i >= ngc) {
            if (prefix) break;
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
    if (!prefix && status != jv_int_val(jv_obj_get(want, "exit"))) {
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

static void set_env(const jv *env)
{
    char **names = NULL;
    size_t n = 0, i, len;
    /* record.py removes every inherited CU_MAVERICKS_* variable. */
    for (i = 0; environ[i]; i++) {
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

int main(int argc, char **argv)
{
    int tools_only = 0, pending = 0, fatal = 0, cut = 0, status, ok;
    const char *scenario_path, *expected_path, *defaults_env;
    char name[256], *defaults_path;
    jv *scenario, *want, *defaults, *input, *namev;
    size_t i;

    if (argc > 1 && strcmp(argv[1], "--tools-list") == 0) {
        tools_only = 1;
        argc--;
        argv++;
    }
    if (argc != 3) {
        fprintf(stderr, "usage: runner [--tools-list] SCENARIO EXPECTED\n");
        return 2;
    }
    scenario_path = argv[1];
    expected_path = argv[2];
    base_name(scenario_path, name, sizeof name);
    namev = jv_str_utf8(name);
    pending = namev && in_list(namev, TASK4_PENDING, sizeof TASK4_PENDING / sizeof TASK4_PENDING[0]);
    jv_unref(namev);

    defaults_env = getenv("CU_FAKE_DEFAULTS");
    if (defaults_env) {
        defaults_path = malloc(strlen(defaults_env) + 1);
        if (!defaults_path) abort();
        strcpy(defaults_path, defaults_env);
    } else {
        const char *slash = strrchr(scenario_path, '/');
        size_t dir = slash ? (size_t)(slash - scenario_path) + 1 : 0;
        defaults_path = malloc(dir + sizeof "../defaults.json");
        if (!defaults_path) abort();
        memcpy(defaults_path, scenario_path, dir);
        strcpy(defaults_path + dir, "../defaults.json");
    }
    scenario = load_json(scenario_path);
    want = load_json(expected_path);
    defaults = load_json(defaults_path);
    free(defaults_path);

    fake_configure(scenario, defaults);
    set_env(jv_obj_get(scenario, "env"));
    server_set_output(collect);
    if (server_init()) {
        fatal = 1;
    } else {
        input = jv_obj_get(scenario, "input");
        for (i = 0; input && i < jv_arr_len(input) && !fatal && !cut; i++) {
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
                if (pending && is_task4_call(bytes, n)) cut = 1;
                else fatal = server_handle_line(bytes, n);
                free(bytes);
            }
        }
    }
    if (!cut) server_unhide_on_exit();   /* main's finally */
    status = fatal ? 1 : 0;

    if (tools_only) {
        ok = compare_tools_list(want);
        printf("%s %s (tools/list)\n", ok ? "PASS" : "FAIL", name);
        return ok ? 0 : 1;
    }
    ok = compare(want, status, cut);
    if (!ok) {
        printf("FAIL %s\n", name);
        return 1;
    }
    if (cut) {
        printf("SKIP (task 4) %s: the prefix before its first Task 4 tool matches "
               "(%lu of %lu stdout lines, %lu of %lu calls)\n", name,
               (unsigned long)g_nout, (unsigned long)jv_arr_len(jv_obj_get(want, "stdout")),
               (unsigned long)jv_arr_len(fake_calls()),
               (unsigned long)jv_arr_len(jv_obj_get(want, "calls")));
        return 77;
    }
    printf("PASS %s\n", name);
    return 0;
}
