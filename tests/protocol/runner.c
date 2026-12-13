/* runner [--tools-list] SCENARIO EXPECTED
   runner --emit SCENARIO
   runner --input-lines SCENARIO
   runner --check-stdout EXPECTED FILE [STATUS]
   runner --check-calls EXPECTED FILE
   runner --self-test-mentions
   runner-live --live SCENARIO

   Replays a scenario through the core (src/core) and the fake backend, as
   record.py replays it through mcp_server.py, and compares the result with
   the recording (tests/PARITY.md, "How fixtures compare"):
     - stdout lines parsed, number kinds exact, object key order ignored,
       strings byte for byte, except that a failure's wording is compared by
       the mentions an annotated entry lists (see below);
     - calls by name, parameter names and numeric value, kind ignored;
     - the exit code exactly.
   Exit status: 0 match, 1 mismatch, 2 usage or I/O error.

   An {"idle": N} entry logs ["idle", {"seconds": N}], then advances the
   virtual clock one second at a time, calling core_timer_fire after each
   second, as record.py ticks mcp_server's idle check.
   A {"panel": [true, false, ...]} entry answers the fake panel as the
   person would, each app and then each flag allowed or not, and
   {"panel": "deny"} presses its "Deny" (fake_panel_answer). Neither logs
   anything, and with no panel open, as after the elicitation won, nothing
   happens. A {"panel_late": ...} entry, the same answers, reaches the
   panel that closed last, after its close (fake_panel_late), as a click
   AppKit had queued could: the core must ignore it. Server-to-client messages (elicitation/create,
   notifications/cancelled) are stdout lines like replies.
   A {"host_bundles": [...], "host_reason": "..."} entry changes the hosts
   the fake backend answers with from there on (fake_set_hosts), and logs
   nothing.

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
   Where a judged recorded text has several lines (a batch summary), the
   reply's text has as many, each the recorded line byte for byte or else
   holding every mention.

   An annotated entry has no other keys, no empty list of mentions and no
   empty mention, and the reply must differ from its line (or the
   annotation is not needed); and no reply's error text names a Python
   exception class (anything matching [A-Z][A-Za-z]*(Error|Exception)\b).
   Any of these fails the check.

   An expected file may also hold "recorded": what Python recorded, where
   the engine now differs on purpose (tests/PARITY.md). The runner ignores
   it; tests/protocol-record-test.sh compares it with a fresh recording.
   Any other key fails the check.

   For a tool call that failed, the reply's text also begins "<tool>: ", as
   core.c words it, so the failed tool is named whatever the mentions pin.

   --self-test-mentions checks that rule against built-in cases.

   --tools-list compares only the tools/list replies.

   --emit replays SCENARIO as above and writes to stdout an expected file of
   what the engine did: {"stdout": [...], "calls": [...], "exit": N}, one
   entry per line, every stdout entry a plain string. It compares nothing.
   reexpect.sh turns that into a new expected file.

   --input-lines writes the scenario's input lines as stdin bytes, each
   followed by a newline; {"idle": N}, host and panel entries are left out.

   --check-stdout compares the lines of FILE (stdout captured from a live
   run) with the recorded stdout, by the same rules, and STATUS, if given,
   with the recorded exit code. --check-calls compares a live run's call log
   (one JSON call per line) with the recorded calls, leaving out the
   recording's virtual sleeps and idle markers.

   --live is built into runner-live (CU_RUNNER_LIVE), which links
   src/loop_posix.c, src/loop_shared.c and the real clock below instead of
   fake_clock.c. It runs the core under loop_posix_run on fd 0 and the real
   clock, over the scenario's fake backend, writing replies to stdout and
   each backend call to stderr as it is made. The scenario's env is set over the inherited
   environment. Its log lines go to the file named by CU_RUNNER_LOG, when
   that is set; the replay's log (fake_clock.c) is dropped.

   The scenario files spell a raw input byte 0x80..0xFF as U+DC80..U+DCFF,
   and other text as UTF-16, so they hold lone surrogates, which JSON
   parsers refuse. The runner reads each lone surrogate as its three-byte
   encoding (WTF-8), and an input line goes to the core as record.py sends
   it: U+DC80..U+DCFF as the raw byte, and each other UTF-16 unit as UTF-8 on
   its own, so a pair becomes two three-byte sequences.

   defaults.json is $CU_FAKE_DEFAULTS, or SCENARIO's ../defaults.json. */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "yyjson.h"

#include "../../src/backend.h"
#include "../../src/core/core.h"
#include "../../src/core/tools.h"
#include "../../src/loop.h"
#include "../../src/sys.h"
#include "fake_backend.h"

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

#ifndef CU_RUNNER_LIVE
/* sys.h's stdout, for the core's replies. */
void sys_write_stdout(const char *s, size_t n) { collect(s, n); }
#else
/* The real sys.h, but for the files (fake_backend.c): replies go to fd 1,
   and a closed stdout ends the session as end of input does. */
void sys_write_stdout(const char *s, size_t n)
{
    char *buf = malloc(n + 1);
    size_t done = 0;
    ssize_t w;
    if (!buf) abort();
    memcpy(buf, s, n);
    buf[n] = '\n';
    while (done < n + 1) {
        w = write(1, buf + done, n + 1 - done);
        if (w >= 0) {
            done += (size_t)w;
        } else if (errno != EINTR) {
            core_shutdown();
            _exit(errno == EPIPE || errno == EBADF ? 0 : 1);
        }
    }
    free(buf);
}

double sys_now(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (double)tv.tv_sec + (double)tv.tv_usec / 1e6;
}

bool sys_stopping(void) { return loop_stopping(); }

/* A stop signal ends the sleep early. */
void sys_sleep(double seconds)
{
    struct timespec req, rem;
    if (!(seconds > 0) || sys_stopping()) return;
    req.tv_sec = (time_t)seconds;
    req.tv_nsec = (long)((seconds - (double)req.tv_sec) * 1e9);
    while (nanosleep(&req, &rem) != 0 && errno == EINTR && !sys_stopping()) req = rem;
}

/* Each log line goes to the file CU_RUNNER_LOG names, when it is set, so
   protocol-test.sh can check what the core logged; otherwise nowhere. */
void sys_log(const char *fmt, ...)
{
    const char *path = getenv("CU_RUNNER_LOG");
    FILE *f;
    va_list ap;
    if (!path || !*path || (f = fopen(path, "a")) == NULL) return;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}
#endif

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

/* ---- Reading JSON with lone surrogates ------------------------------------ */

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

/* JSON text, each escaped lone surrogate as its three bytes. */
static char *wtf8(const char *s, size_t n, size_t *out_n)
{
    char *out = malloc(n + 1);
    size_t i = 0, k = 0;
    int v, w;
    if (!out) abort();
    while (i < n) {
        if (s[i] == '\\' && i + 1 < n && s[i + 1] == 'u' && (v = hex4(s + i + 2, n - i - 2)) >= 0) {
            bool pair = v >= 0xD800 && v <= 0xDBFF && i + 11 < n && s[i + 6] == '\\' && s[i + 7] == 'u' &&
                        (w = hex4(s + i + 8, n - i - 8)) >= 0xDC00 && w <= 0xDFFF;
            if (pair) {
                memcpy(out + k, s + i, 12);
                k += 12;
                i += 12;
            } else if (v >= 0xD800 && v <= 0xDFFF) {
                out[k++] = (char)0xED;
                out[k++] = (char)(0x80 | ((v >> 6) & 0x3F));
                out[k++] = (char)(0x80 | (v & 0x3F));
                i += 6;
            } else {
                memcpy(out + k, s + i, 6);
                k += 6;
                i += 6;
            }
        } else if (s[i] == '\\' && i + 1 < n) {
            out[k++] = s[i++];
            out[k++] = s[i++];
        } else {
            out[k++] = s[i++];
        }
    }
    out[k] = 0;
    *out_n = k;
    return out;
}

static yyjson_doc *parse(const char *s, size_t n)
{
    size_t m;
    char *text = wtf8(s, n, &m);
    yyjson_doc *doc = yyjson_read(text, m, YYJSON_READ_ALLOW_INVALID_UNICODE | YYJSON_READ_BIGNUM_AS_RAW |
                                               YYJSON_READ_ALLOW_INF_AND_NAN);
    free(text);
    return doc;
}

static yyjson_doc *load_json(const char *path)
{
    size_t n;
    char *text = read_file(path, &n);
    yyjson_doc *doc;
    if (!text) {
        fprintf(stderr, "runner: cannot read %s\n", path);
        exit(2);
    }
    doc = parse(text, n);
    free(text);
    if (!doc) {
        fprintf(stderr, "runner: %s is not JSON\n", path);
        exit(2);
    }
    return doc;
}

/* An input line's bytes, as record._line_bytes writes them. */
static char *line_bytes(yyjson_val *s, size_t *n)
{
    size_t len, i, k = 0;
    char *raw = fake_raw_bytes(yyjson_get_str(s), yyjson_get_len(s), &len);
    const unsigned char *u = (const unsigned char *)raw;
    char *out = malloc(len * 2 + 1);
    if (!out) abort();
    for (i = 0; i < len;) {
        if (u[i] >= 0xF0 && u[i] <= 0xF4 && i + 3 < len) {
            unsigned c = ((unsigned)(u[i] & 0x07) << 18) | ((unsigned)(u[i + 1] & 0x3F) << 12) |
                         ((unsigned)(u[i + 2] & 0x3F) << 6) | (u[i + 3] & 0x3F);
            unsigned hi = 0xD800 + ((c - 0x10000) >> 10), lo = 0xDC00 + ((c - 0x10000) & 0x3FF);
            out[k++] = (char)0xED;
            out[k++] = (char)(0x80 | ((hi >> 6) & 0x3F));
            out[k++] = (char)(0x80 | (hi & 0x3F));
            out[k++] = (char)0xED;
            out[k++] = (char)(0x80 | ((lo >> 6) & 0x3F));
            out[k++] = (char)(0x80 | (lo & 0x3F));
            i += 4;
        } else {
            if (raw[i] == '\n') {
                fprintf(stderr, "runner: input lines must not contain a newline\n");
                exit(2);
            }
            out[k++] = raw[i++];
        }
    }
    out[k] = 0;
    *n = k;
    free(raw);
    return out;
}

/* ---- Comparing ------------------------------------------------------------ */

static yyjson_val *obj_get_n(yyjson_val *o, const char *key, size_t n)
{
    yyjson_obj_iter it;
    yyjson_val *k;
    yyjson_obj_iter_init(o, &it);
    while ((k = yyjson_obj_iter_next(&it)) != NULL)
        if (yyjson_get_len(k) == n && memcmp(yyjson_get_str(k), key, n) == 0) return yyjson_obj_iter_get_val(k);
    return NULL;
}

static bool str_is(yyjson_val *v, const char *s)
{
    return yyjson_is_str(v) && yyjson_get_len(v) == strlen(s) && memcmp(yyjson_get_str(v), s, strlen(s)) == 0;
}

/* Strings of the reply being compared that the mentions rule has already
   judged: deep_eq treats them as equal to whatever the recording holds. */
static yyjson_val **g_skip;
static size_t g_nskip;

static bool is_skipped(yyjson_val *v)
{
    size_t i;
    for (i = 0; i < g_nskip; i++)
        if (g_skip[i] == v) return true;
    return false;
}

static bool num_eq(yyjson_val *a, yyjson_val *b, bool loose)
{
    if (yyjson_is_raw(a) || yyjson_is_raw(b))
        return yyjson_is_raw(a) && yyjson_is_raw(b) && strcmp(yyjson_get_raw(a), yyjson_get_raw(b)) == 0;
    if (yyjson_is_int(a) && yyjson_is_int(b)) {
        bool an = yyjson_is_sint(a) && yyjson_get_sint(a) < 0, bn = yyjson_is_sint(b) && yyjson_get_sint(b) < 0;
        return an == bn && yyjson_get_uint(a) == yyjson_get_uint(b);
    }
    if (!loose && yyjson_is_real(a) != yyjson_is_real(b)) return false;
    {
        double x = yyjson_get_num(a), y = yyjson_get_num(b);
        if (isnan(x) || isnan(y)) return isnan(x) && isnan(y);
        return x == y && (loose || signbit(x) == signbit(y));
    }
}

static bool is_number(yyjson_val *v) { return yyjson_is_num(v) || yyjson_is_raw(v); }

/* loose: numbers compare by value whatever their kind (the calls rule). */
static bool deep_eq(yyjson_val *a, yyjson_val *b, bool loose)
{
    yyjson_arr_iter ai, bi;
    yyjson_obj_iter oi;
    yyjson_val *x, *y, *k;
    if (is_number(a) && is_number(b)) return num_eq(a, b, loose);
    if (yyjson_get_type(a) != yyjson_get_type(b)) return false;
    switch (yyjson_get_type(a)) {
    case YYJSON_TYPE_NULL: return true;
    case YYJSON_TYPE_BOOL: return yyjson_get_bool(a) == yyjson_get_bool(b);
    case YYJSON_TYPE_STR:
        if (is_skipped(a)) return true;
        return yyjson_get_len(a) == yyjson_get_len(b) &&
               memcmp(yyjson_get_str(a), yyjson_get_str(b), yyjson_get_len(a)) == 0;
    case YYJSON_TYPE_ARR:
        if (yyjson_arr_size(a) != yyjson_arr_size(b)) return false;
        yyjson_arr_iter_init(a, &ai);
        yyjson_arr_iter_init(b, &bi);
        while ((x = yyjson_arr_iter_next(&ai)) != NULL) {
            y = yyjson_arr_iter_next(&bi);
            if (!deep_eq(x, y, loose)) return false;
        }
        return true;
    case YYJSON_TYPE_OBJ:
        if (yyjson_obj_size(a) != yyjson_obj_size(b)) return false;
        yyjson_obj_iter_init(a, &oi);
        while ((k = yyjson_obj_iter_next(&oi)) != NULL) {
            y = obj_get_n(b, yyjson_get_str(k), yyjson_get_len(k));
            if (!y || !deep_eq(yyjson_obj_iter_get_val(k), y, loose)) return false;
        }
        return true;
    default: return false;
    }
}

/* A recorded stdout entry's line: the entry, or an annotated entry's "line". */
static yyjson_val *entry_line(yyjson_val *entry)
{
    yyjson_val *s = yyjson_is_obj(entry) ? yyjson_obj_get(entry, "line") : entry;
    if (!yyjson_is_str(s)) {
        fprintf(stderr, "runner: a recorded stdout entry has no line string\n");
        exit(2);
    }
    return s;
}

static bool contains(const char *hay, size_t n, const char *needle, size_t m)
{
    size_t i;
    for (i = 0; i + m <= n; i++)
        if (memcmp(hay + i, needle, m) == 0) return true;
    return false;
}

/* Does the text hold every mention? */
static bool mentions_ok(yyjson_val *text, yyjson_val *mentions)
{
    yyjson_arr_iter it;
    yyjson_val *want;
    yyjson_arr_iter_init(mentions, &it);
    while ((want = yyjson_arr_iter_next(&it)) != NULL) {
        if (!yyjson_is_str(want)) {
            fprintf(stderr, "runner: a mention is not a string\n");
            exit(2);
        }
        if (!contains(yyjson_get_str(text), yyjson_get_len(text), yyjson_get_str(want), yyjson_get_len(want)))
            return false;
    }
    return true;
}

static yyjson_val *text_of(yyjson_val *item)
{
    yyjson_val *text;
    if (!yyjson_is_obj(item) || !str_is(yyjson_obj_get(item, "type"), "text")) return NULL;
    text = yyjson_obj_get(item, "text");
    return yyjson_is_str(text) ? text : NULL;
}

static yyjson_val *content_of(yyjson_val *msg)
{
    yyjson_val *result = yyjson_obj_get(msg, "result");
    yyjson_val *content = yyjson_is_obj(result) ? yyjson_obj_get(result, "content") : NULL;
    return yyjson_is_arr(content) ? content : NULL;
}

static size_t count_lines(const char *s, size_t n)
{
    size_t i, k = 1;
    for (i = 0; i < n; i++) k += s[i] == '\n';
    return k;
}

/* The next line of s (n bytes) from *at, without its newline. */
static const char *next_line(const char *s, size_t n, size_t *at, size_t *len)
{
    const char *start = s + *at, *nl = memchr(start, '\n', n - *at);
    *len = nl ? (size_t)(nl - start) : n - *at;
    *at += *len + (nl ? 1 : 0);
    return start;
}

/* Does every mention occur in this line? */
static bool line_holds(const char *l, size_t n, yyjson_val *mentions)
{
    yyjson_arr_iter it;
    yyjson_val *want;
    yyjson_arr_iter_init(mentions, &it);
    while ((want = yyjson_arr_iter_next(&it)) != NULL)
        if (!contains(l, n, yyjson_get_str(want), yyjson_get_len(want))) return false;
    return true;
}

/* A recorded text of several lines (a batch summary) keeps its lines: the
   reply's text has as many, each the same but for those that differ, and
   each of those holds every mention. A one-line text holds them anywhere. */
static bool lines_ok(yyjson_val *got_text, yyjson_val *want_text, yyjson_val *mentions)
{
    const char *g = yyjson_get_str(got_text), *w = yyjson_get_str(want_text), *gl, *wl;
    size_t gn = yyjson_get_len(got_text), wn = yyjson_get_len(want_text), gi = 0, wi = 0, glen, wlen, k, lines;
    lines = count_lines(w, wn);
    if (lines == 1) return mentions_ok(got_text, mentions);
    if (count_lines(g, gn) != lines) return false;
    for (k = 0; k < lines; k++) {
        gl = next_line(g, gn, &gi, &glen);
        wl = next_line(w, wn, &wi, &wlen);
        if (!(glen == wlen && memcmp(gl, wl, glen) == 0) && !line_holds(gl, glen, mentions)) return false;
    }
    return true;
}

/* One text of the reply whose wording is judged by mentions, against the
   recorded text want_text. */
static bool judge(yyjson_val *got_text, yyjson_val *want_text, yyjson_val *mentions)
{
    if (!got_text || !want_text || !lines_ok(got_text, want_text, mentions)) return false;
    g_skip = realloc(g_skip, (g_nskip + 1) * sizeof *g_skip);
    if (!g_skip) abort();
    g_skip[g_nskip++] = got_text;
    return true;
}

/* Does the text begin "<tool>: " for a tool the core has? That is how core.c
   words any tool's failure, so the failed tool is named whatever else the
   mentions pin. "unknown tool: ..." names no tool. A stopped batch's summary is computer_batch's own report,
   not a failure worded by core.c, and names its steps instead. wait's
   "duration must be a number" is Python's own wording, kept byte for byte
   where the recording has it, and the engine says it for the cases where
   Python raised. */
static bool tool_prefixed(yyjson_val *text)
{
    const char *s, *colon;
    if (!yyjson_is_str(text)) return false;
    s = yyjson_get_str(text);
    if (strncmp(s, "unknown tool: ", 14) == 0) return true;
    if (contains(s, yyjson_get_len(text), "Batch stopped", 13)) return true;
    if (yyjson_get_len(text) == 25 && memcmp(s, "duration must be a number", 25) == 0) return true;
    colon = memchr(s, ':', yyjson_get_len(text));
    return colon && colon[1] == ' ' && tools_find(s, (size_t)(colon - s)) != NULL;
}

/* An annotated entry: the reply must match the recorded line except for the
   wording of the failure, which must hold the mentions. */
static bool annotated_eq(yyjson_val *got, yyjson_val *want, yyjson_val *entry)
{
    yyjson_val *mentions = yyjson_obj_get(entry, "mentions");
    yyjson_val *item_mentions = yyjson_obj_get(entry, "item_mentions");
    yyjson_val *werr = yyjson_obj_get(want, "error"), *wres = yyjson_obj_get(want, "result");
    yyjson_val *wcontent = content_of(want), *gcontent = content_of(got);
    yyjson_val *iserr = yyjson_is_obj(wres) ? yyjson_obj_get(wres, "isError") : NULL;
    bool failure = werr || yyjson_is_true(iserr);
    bool ok = true;
    size_t i;
    if (mentions && !yyjson_is_arr(mentions)) {
        fprintf(stderr, "runner: mentions is not an array\n");
        exit(2);
    }
    if (mentions && !failure) {
        fprintf(stderr, "runner: mentions on a line that is not a failure; use item_mentions\n");
        exit(2);
    }
    g_nskip = 0;
    if (mentions && werr) {
        yyjson_val *gerr = yyjson_obj_get(got, "error");
        yyjson_val *gmsg = yyjson_is_obj(gerr) ? yyjson_obj_get(gerr, "message") : NULL;
        if (!yyjson_is_obj(werr) || !yyjson_is_str(yyjson_obj_get(werr, "message"))) {
            fprintf(stderr, "runner: the recorded error has no message\n");
            exit(2);
        }
        ok = yyjson_is_str(gmsg) && judge(gmsg, yyjson_obj_get(werr, "message"), mentions);
    } else if (mentions) {
        for (i = 0; ok && wcontent && i < yyjson_arr_size(wcontent); i++) {
            if (!text_of(yyjson_arr_get(wcontent, i))) continue;
            ok = gcontent && i < yyjson_arr_size(gcontent) &&
                 tool_prefixed(text_of(yyjson_arr_get(gcontent, i))) &&
                 judge(text_of(yyjson_arr_get(gcontent, i)), text_of(yyjson_arr_get(wcontent, i)), mentions);
        }
    }
    if (ok && item_mentions) {
        yyjson_obj_iter it;
        yyjson_val *k;
        if (!yyjson_is_obj(item_mentions)) {
            fprintf(stderr, "runner: item_mentions is not an object\n");
            exit(2);
        }
        yyjson_obj_iter_init(item_mentions, &it);
        while (ok && (k = yyjson_obj_iter_next(&it)) != NULL) {
            char *end;
            unsigned long idx = strtoul(yyjson_get_str(k), &end, 10);
            if (!*yyjson_get_str(k) || *end || !wcontent || idx >= yyjson_arr_size(wcontent) ||
                !text_of(yyjson_arr_get(wcontent, idx))) {
                fprintf(stderr, "runner: item_mentions names no recorded text item: %s\n", yyjson_get_str(k));
                exit(2);
            }
            ok = gcontent && idx < yyjson_arr_size(gcontent) &&
                 judge(text_of(yyjson_arr_get(gcontent, idx)), text_of(yyjson_arr_get(wcontent, idx)),
                       yyjson_obj_iter_get_val(k));
        }
    }
    ok = ok && deep_eq(got, want, false);
    g_nskip = 0;
    return ok;
}

/* A list of mentions names something: an empty list, or an empty
   mention, would let any wording pass. */
static bool list_ok(yyjson_val *list, const char *what)
{
    yyjson_arr_iter it;
    yyjson_val *m;
    if (!yyjson_is_arr(list)) return true;   /* annotated_eq reports it */
    if (yyjson_arr_size(list) == 0) {
        fprintf(stderr, "  an annotated entry has empty %s\n", what);
        return false;
    }
    yyjson_arr_iter_init(list, &it);
    while ((m = yyjson_arr_iter_next(&it)) != NULL) {
        if (!yyjson_is_str(m) || yyjson_get_len(m) == 0) {
            fprintf(stderr, "  an annotated entry has an empty mention in %s\n", what);
            return false;
        }
    }
    return true;
}

/* An annotated entry holds only "line", "mentions" and "item_mentions",
   and every list of mentions names something. */
static bool entry_ok(yyjson_val *entry)
{
    yyjson_obj_iter it;
    yyjson_val *k, *v, *ik;
    yyjson_obj_iter_init(entry, &it);
    while ((k = yyjson_obj_iter_next(&it)) != NULL) {
        v = yyjson_obj_iter_get_val(k);
        if (str_is(k, "line")) continue;
        if (str_is(k, "mentions")) {
            if (!list_ok(v, "mentions")) return false;
        } else if (str_is(k, "item_mentions")) {
            yyjson_obj_iter ii;
            yyjson_obj_iter_init(v, &ii);
            while ((ik = yyjson_obj_iter_next(&ii)) != NULL) {
                if (!list_ok(yyjson_obj_iter_get_val(ik), "item_mentions")) return false;
            }
        } else {
            fprintf(stderr, "  an annotated entry has an unknown key: %s\n", yyjson_get_str(k));
            return false;
        }
    }
    return true;
}

/* Failure wording is free, but it is plain English: it never names a
   Python exception class, that is, nothing matches
   [A-Z][A-Za-z]*(Error|Exception)\b. */
static bool is_alpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }
static bool is_word(char c) { return is_alpha(c) || (c >= '0' && c <= '9') || c == '_'; }

static bool plain(yyjson_val *text)
{
    static const char *const ends[] = { "Error", "Exception" };
    const char *s;
    size_t n, i, e, m, j, k;
    if (!yyjson_is_str(text)) return true;
    s = yyjson_get_str(text);
    n = yyjson_get_len(text);
    for (e = 0; e < 2; e++) {
        m = strlen(ends[e]);
        for (i = 1; i + m <= n; i++) {
            if (memcmp(s + i, ends[e], m) != 0 || (i + m < n && is_word(s[i + m]))) continue;
            for (j = i; j > 0 && is_alpha(s[j - 1]); j--) continue;
            for (k = j; k < i; k++) {
                if (s[k] >= 'A' && s[k] <= 'Z') {
                    fprintf(stderr, "  an error text names a Python class: %.*s\n", (int)(i + m - j), s + j);
                    return false;
                }
            }
        }
    }
    return true;
}

/* The reply's error texts: a JSON-RPC error's message, and every text item
   of a result with isError true or of a batch summary. */
static bool error_texts_plain(yyjson_val *msg)
{
    yyjson_val *error = yyjson_obj_get(msg, "error"), *result = yyjson_obj_get(msg, "result");
    yyjson_val *content = content_of(msg), *item;
    yyjson_arr_iter it;
    if (yyjson_is_obj(error)) return plain(yyjson_obj_get(error, "message"));
    if (!content) return true;
    yyjson_arr_iter_init(content, &it);
    while ((item = yyjson_arr_iter_next(&it)) != NULL) {
        yyjson_val *text = text_of(item);
        bool step_failed = text && contains(yyjson_get_str(text), yyjson_get_len(text), "Batch stopped", 13);
        if ((yyjson_is_true(yyjson_obj_get(result, "isError")) || step_failed) && !plain(text)) return false;
    }
    return true;
}

static bool stdout_line_eq(const line *got, yyjson_val *entry)
{
    yyjson_val *w = entry_line(entry);
    yyjson_doc *a = parse(got->s, got->n), *b = parse(yyjson_get_str(w), yyjson_get_len(w));
    yyjson_val *ra = yyjson_doc_get_root(a), *rb = yyjson_doc_get_root(b);
    bool eq;
    if (yyjson_is_obj(entry) && a && b && deep_eq(ra, rb, false)) {
        fprintf(stderr, "  annotation not needed: the reply matches the recorded line exactly\n");
        eq = false;
    } else if (yyjson_is_obj(entry))
        eq = a && b && yyjson_is_obj(rb) && entry_ok(entry) && annotated_eq(ra, rb, entry);
    else
        eq = a && b && deep_eq(ra, rb, false);
    eq = eq && error_texts_plain(ra);
    yyjson_doc_free(a);
    yyjson_doc_free(b);
    return eq;
}

static void show_stdout(const char *tag, size_t i, const line *got, yyjson_val *want)
{
    yyjson_val *w = want ? entry_line(want) : NULL;
    fprintf(stderr, "  %s stdout[%lu]\n", tag, (unsigned long)i);
    if (w) fprintf(stderr, "    want: %.*s\n", (int)yyjson_get_len(w), yyjson_get_str(w));
    if (got) fprintf(stderr, "    got:  %.*s\n", (int)got->n, got->s);
}

static void show_call(const char *tag, size_t i, yyjson_val *got, yyjson_val *want)
{
    char *g = got ? yyjson_val_write(got, YYJSON_WRITE_ALLOW_INF_AND_NAN | YYJSON_WRITE_ALLOW_INVALID_UNICODE, NULL) : NULL;
    char *w = want ? yyjson_val_write(want, YYJSON_WRITE_ALLOW_INF_AND_NAN | YYJSON_WRITE_ALLOW_INVALID_UNICODE, NULL) : NULL;
    fprintf(stderr, "  %s calls[%lu]\n", tag, (unsigned long)i);
    if (w) fprintf(stderr, "    want: %s\n", w);
    if (g) fprintf(stderr, "    got:  %s\n", g);
    free(g);
    free(w);
}

/* The collected stdout against the recording's. */
static bool compare_stdout(yyjson_val *want)
{
    yyjson_val *ws = yyjson_obj_get(want, "stdout");
    size_t i, nws = yyjson_arr_size(ws);
    for (i = 0; i < g_nout || i < nws; i++) {
        if (i >= g_nout) {
            show_stdout("missing", i, NULL, yyjson_arr_get(ws, i));
            return false;
        }
        if (i >= nws) {
            show_stdout("extra", i, &g_out[i], NULL);
            return false;
        }
        if (!stdout_line_eq(&g_out[i], yyjson_arr_get(ws, i))) {
            show_stdout("differs:", i, &g_out[i], yyjson_arr_get(ws, i));
            return false;
        }
    }
    return true;
}

static bool compare_calls(yyjson_val *wc, yyjson_val *calls)
{
    size_t i, nwc = yyjson_arr_size(wc), ngc = yyjson_arr_size(calls);
    for (i = 0; i < ngc || i < nwc; i++) {
        if (i >= ngc) {
            show_call("missing", i, NULL, yyjson_arr_get(wc, i));
            return false;
        }
        if (i >= nwc) {
            show_call("extra", i, yyjson_arr_get(calls, i), NULL);
            return false;
        }
        if (!deep_eq(yyjson_arr_get(calls, i), yyjson_arr_get(wc, i), true)) {
            show_call("differs:", i, yyjson_arr_get(calls, i), yyjson_arr_get(wc, i));
            return false;
        }
    }
    return true;
}

static int64_t want_exit(yyjson_val *want)
{
    yyjson_val *e = yyjson_obj_get(want, "exit");
    return yyjson_is_int(e) ? yyjson_get_sint(e) : -1;
}

/* An expected file holds "stdout", "calls" and "exit", and may hold
   "recorded"; nothing else. */
static bool expected_keys_ok(yyjson_val *want)
{
    yyjson_obj_iter it;
    yyjson_val *k;
    yyjson_obj_iter_init(want, &it);
    while ((k = yyjson_obj_iter_next(&it)) != NULL) {
        if (str_is(k, "stdout") || str_is(k, "calls") || str_is(k, "exit") || str_is(k, "recorded")) continue;
        fprintf(stderr, "  the expected file has an unknown key: %s\n", yyjson_get_str(k));
        return false;
    }
    return true;
}

/* The run against the recording: stdout, calls and exit. */
static bool compare(yyjson_val *want, int status)
{
    yyjson_doc *calls = yyjson_mut_doc_imut_copy(fake_calls_doc(), NULL);
    bool ok = expected_keys_ok(want) && compare_stdout(want);
    ok = compare_calls(yyjson_obj_get(want, "calls"), yyjson_doc_get_root(calls)) && ok;
    yyjson_doc_free(calls);
    if (status != want_exit(want)) {
        fprintf(stderr, "  exit: want %lld, got %d\n", (long long)want_exit(want), status);
        ok = false;
    }
    return ok;
}

/* A stdout line that is a tools/list reply, parsed, or NULL. */
static yyjson_doc *tools_reply(const char *s, size_t n)
{
    yyjson_doc *msg = parse(s, n);
    yyjson_val *result = yyjson_obj_get(yyjson_doc_get_root(msg), "result");
    if (yyjson_is_obj(result) && yyjson_obj_get(result, "tools")) return msg;
    yyjson_doc_free(msg);
    return NULL;
}

static bool compare_tools_list(yyjson_val *want)
{
    yyjson_val *ws = yyjson_obj_get(want, "stdout"), *w;
    size_t i, k = 0, matched = 0, bytes_same = 0;
    for (i = 0; i < yyjson_arr_size(ws); i++) {
        yyjson_doc *wr, *gr = NULL;
        w = entry_line(yyjson_arr_get(ws, i));
        wr = tools_reply(yyjson_get_str(w), yyjson_get_len(w));
        if (!wr) continue;
        while (k < g_nout && !(gr = tools_reply(g_out[k].s, g_out[k].n))) k++;
        if (!gr || !deep_eq(yyjson_doc_get_root(gr), yyjson_doc_get_root(wr), false)) {
            fprintf(stderr, "  tools/list reply %lu differs\n", (unsigned long)matched);
            if (k < g_nout) fprintf(stderr, "    got:  %.*s\n", (int)g_out[k].n, g_out[k].s);
            fprintf(stderr, "    want: %s\n", yyjson_get_str(w));
            yyjson_doc_free(gr);
            yyjson_doc_free(wr);
            return false;
        }
        if (g_out[k].n == yyjson_get_len(w) && memcmp(g_out[k].s, yyjson_get_str(w), g_out[k].n) == 0)
            bytes_same++;
        matched++;
        k++;
        yyjson_doc_free(gr);
        yyjson_doc_free(wr);
    }
    if (!matched) {
        fprintf(stderr, "  no tools/list reply recorded\n");
        return false;
    }
    printf("tools/list: %lu repl%s match%s\n", (unsigned long)matched, matched == 1 ? "y" : "ies",
           bytes_same == matched ? ", byte for byte" : "");
    return true;
}

/* ---- --self-test-mentions -------------------------------------------------- */

typedef struct {
    const char *name;
    const char *want;   /* the recorded reply */
    const char *extra;  /* what follows "line" in the entry; NULL: a bare string */
    const char *got;
    bool pass;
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

static bool run_mention_case(const mention_case *c)
{
    line got;
    char *text = case_entry(c);
    yyjson_doc *entry = parse(text, strlen(text));
    bool eq;
    if (!entry) {
        fprintf(stderr, "self-test: bad entry in case %s\n", c->name);
        exit(2);
    }
    got.s = (char *)c->got;
    got.n = strlen(c->got);
    eq = stdout_line_eq(&got, yyjson_doc_get_root(entry));
    yyjson_doc_free(entry);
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
#define STOP(first, fault, count) \
    RES("6", TXT("action 0 (type): " first "\\naction 1 (key): error - " fault "\\nBatch stopped: " count " action(s) completed."), ISERR)
#define STOP_WANT STOP("Typed 1 grapheme(s).", "KeyError: 'text'", "1 of 3")
#define STOP_EXTRA "\"mentions\":[\"key\",\"text\"]"
    static const mention_case cases[] = {
        {"the same reply, reworded, passes", TOOL_WANT, TOOL_EXTRA, TOOLERR("3", "scroll: scroll_amount is required", "image/jpeg", ISERR), true},
        {"text lacking the tool's prefix fails", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("3", "scroll_amount is required", "image/jpeg", ISERR), false},
        {"a prefix that is not a tool fails", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("3", "scrol: scroll_amount is required", "image/jpeg", ISERR), false},
        {"reworded text holding the mention passes", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("3", "scroll: scroll_amount is required", "image/jpeg", ISERR), true},
        {"text lacking the mention fails", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("3", "something went wrong", "image/jpeg", ISERR), false},
        {"mentions are case-sensitive", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("3", "SCROLL_AMOUNT is required", "image/jpeg", ISERR), false},
        {"a different id fails", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("4", "scroll: scroll_amount is required", "image/jpeg", ISERR), false},
        {"a different id type fails", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("\"3\"", "scroll: scroll_amount is required", "image/jpeg", ISERR), false},
        {"isError false fails", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("3", "scroll: scroll_amount is required", "image/jpeg", NOERR), false},
        {"isError missing fails", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("3", "scroll: scroll_amount is required", "image/jpeg", ""), false},
        {"a non-text field differing fails", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("3", "scroll: scroll_amount is required", "image/png", ISERR), false},
        {"a different item count fails", TOOL_WANT, TOOL_EXTRA,
         RES("3", TXT("scroll: scroll_amount is required"), ISERR), false},
        {"a different item type fails", TOOL_WANT, TOOL_EXTRA,
         RES("3", IMG("image/jpeg") "," TXT("scroll: scroll_amount is required"), ISERR), false},
        {"a JSON-RPC error with a reworded message passes", RPC_WANT, RPC_EXTRA,
         RPC("\"a\"", "-32601", "No such method: resources/list."), true},
        {"a JSON-RPC message lacking the mention fails", RPC_WANT, RPC_EXTRA,
         RPC("\"a\"", "-32601", "no such method"), false},
        {"a different error.code fails", RPC_WANT, RPC_EXTRA,
         RPC("\"a\"", "-32602", "method not found: resources/list"), false},
        {"a different JSON-RPC id fails", RPC_WANT, RPC_EXTRA,
         RPC("\"b\"", "-32601", "method not found: resources/list"), false},
        {"a result where an error was recorded fails", RPC_WANT, RPC_EXTRA,
         RES("\"a\"", TXT("resources/list"), ""), false},
        {"a failed step reworded passes", BATCH_WANT, BATCH_EXTRA,
         RES("7", TXT("action 0 (key): Key pressed.") "," TXT("step 1 (key) lacks text"), NOERR), true},
        {"a failed step lacking a mention fails", BATCH_WANT, BATCH_EXTRA,
         RES("7", TXT("action 0 (key): Key pressed.") "," TXT("step 1 failed"), NOERR), false},
        {"another item of a batch differing fails", BATCH_WANT, BATCH_EXTRA,
         RES("7", TXT("action 0 (key): Pressed.") "," TXT("step 1 (key) lacks text"), NOERR), false},
        {"a bare string compares byte for byte", RES("3", TXT("Moved."), ""), NULL,
         RES("3", TXT("Moved."), ""), true},
        {"a bare string with other wording fails", RES("3", TXT("Moved."), ""), NULL,
         RES("3", TXT("Moved it."), ""), false},
        {"an int where a float was recorded fails", RES("3", TXT("x"), ",\"n\":1.0"), NULL,
         RES("3", TXT("x"), ",\"n\":1"), false},
        {"an id beyond 64 bits compares by its digits", RES("100000000000000000000", TXT("x"), ""), NULL,
         RES("100000000000000000000", TXT("x"), ""), true},
        {"empty mentions fail", TOOL_WANT, "\"mentions\":[]",
         TOOLERR("3", "scroll: scroll_amount is required", "image/jpeg", ISERR), false},
        {"empty item_mentions fail", BATCH_WANT, "\"item_mentions\":{\"1\":[]}",
         RES("7", TXT("action 0 (key): Key pressed.") "," TXT("step 1 (key) lacks text"), NOERR), false},
        {"an unknown key in an annotated entry fails", TOOL_WANT, TOOL_EXTRA ",\"mention\":[\"x\"]",
         TOOLERR("3", "scroll: scroll_amount is required", "image/jpeg", ISERR), false},
        {"a Python class name in an error text fails", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("3", "KeyError: 'scroll_amount' is missing", "image/jpeg", ISERR), false},
        {"a Python class name in a JSON-RPC error fails", RPC_WANT, RPC_EXTRA,
         RPC("\"a\"", "-32601", "TypeError: resources/list"), false},
        {"a Python class name in a stopped batch fails", BATCH_WANT, BATCH_EXTRA,
         RES("7", TXT("action 0 (key): Key pressed.") "," TXT("action 1 (key): error - KeyError: text\\nBatch stopped: 1 of 2"), NOERR), false},
        {"an annotation on a reply that matches exactly fails", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("3", "KeyError: 'scroll_amount'", "image/jpeg", ISERR), false},
        {"an empty mention fails", TOOL_WANT, "\"mentions\":[\"scroll_amount\",\"\"]",
         TOOLERR("3", "scroll: scroll_amount is required", "image/jpeg", ISERR), false},
        {"any Python-style class name fails", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("3", "scroll_amount: ZeroDivisionError", "image/jpeg", ISERR), false},
        {"an Exception class name fails", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("3", "scroll_amount: NSInvalidArgumentException raised", "image/jpeg", ISERR), false},
        {"the word error is not a class name", TOOL_WANT, TOOL_EXTRA,
         TOOLERR("3", "scroll: scroll_amount: Error, an error, ErrorCount", "image/jpeg", ISERR), true},
        {"a stopped batch reworded on its failed line passes", STOP_WANT, STOP_EXTRA,
         STOP("Typed 1 grapheme(s).", "key: text is required", "1 of 3"), true},
        {"a stopped batch with a changed success line fails", STOP_WANT, STOP_EXTRA,
         STOP("Typed 2 grapheme(s).", "key: text is required", "1 of 3"), false},
        {"a stopped batch with a changed count fails", STOP_WANT, STOP_EXTRA,
         STOP("Typed 1 grapheme(s).", "key: text is required", "2 of 3"), false},
        {"a stopped batch with another line count fails", STOP_WANT, STOP_EXTRA,
         RES("6", TXT("action 1 (key): error - key: text is required\\nBatch stopped: 1 of 3 action(s) completed."), ISERR), false},
        {"an id beyond 64 bits with other digits fails", RES("100000000000000000000", TXT("x"), ""), NULL,
         RES("100000000000000000001", TXT("x"), ""), false},
    };
    size_t i, bad = 0;
    for (i = 0; i < sizeof cases / sizeof *cases; i++) {
        bool got = run_mention_case(&cases[i]);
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

/* ---- The modes ------------------------------------------------------------ */

/* clear: first remove every inherited CU_MAVERICKS_* variable, as
   record.py does. */
static void set_env(yyjson_val *env, bool clear)
{
    char **names = NULL;
    size_t n = 0, i, len;
    yyjson_obj_iter it;
    yyjson_val *k;
    for (i = 0; clear && environ[i]; i++) {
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
    yyjson_obj_iter_init(env, &it);
    while ((k = yyjson_obj_iter_next(&it)) != NULL)
        if (yyjson_is_str(yyjson_obj_iter_get_val(k)))
            setenv(yyjson_get_str(k), yyjson_get_str(yyjson_obj_iter_get_val(k)), 1);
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

static yyjson_doc *load_defaults(const char *scenario_path)
{
    const char *defaults_env = getenv("CU_FAKE_DEFAULTS"), *slash;
    char *path;
    size_t dir;
    yyjson_doc *v;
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
    yyjson_doc *scenario = load_json(scenario_path);
    yyjson_val *input = yyjson_obj_get(yyjson_doc_get_root(scenario), "input"), *item;
    yyjson_arr_iter it;
    size_t n;
    yyjson_arr_iter_init(input, &it);
    while ((item = yyjson_arr_iter_next(&it)) != NULL) {
        char *bytes;
        if (!yyjson_is_str(item)) continue;
        bytes = line_bytes(item, &n);
        fwrite(bytes, 1, n, stdout);
        fputc('\n', stdout);
        free(bytes);
    }
    yyjson_doc_free(scenario);
    return fflush(stdout) == 0 ? 0 : 2;
}

/* --check-stdout: FILE's lines against the recorded stdout, and the exit
   status too when one is given. */
static int check_stdout(const char *expected_path, const char *file, const char *status)
{
    yyjson_doc *want = load_json(expected_path);
    size_t n, start = 0, i;
    char *text = read_file(file, &n), name[256];
    bool ok;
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
    ok = compare_stdout(yyjson_doc_get_root(want));
    if (status && atoi(status) != want_exit(yyjson_doc_get_root(want))) {
        fprintf(stderr, "  exit: want %lld, got %s\n", (long long)want_exit(yyjson_doc_get_root(want)), status);
        ok = false;
    }
    yyjson_doc_free(want);
    printf("%s %s (live stdout, %lu lines)\n", ok ? "PASS" : "FAIL",
           base_name(expected_path, name, sizeof name), (unsigned long)g_nout);
    return ok ? 0 : 1;
}

/* --check-calls: FILE's call log (one JSON call per line) against the
   recorded calls, leaving out the recording's virtual sleeps and idle
   markers, which a live run does not log. */
static int check_calls(const char *expected_path, const char *file)
{
    yyjson_doc *want = load_json(expected_path), *v;
    yyjson_val *wc = yyjson_obj_get(yyjson_doc_get_root(want), "calls"), *c;
    yyjson_doc **got = NULL;
    size_t n, start = 0, i, k = 0, ngot = 0;
    char *text = read_file(file, &n), name[256];
    bool ok = true;
    if (!text) {
        fprintf(stderr, "runner: cannot read %s\n", file);
        return 2;
    }
    for (i = 0; i <= n; i++) {
        if (i == n || text[i] == '\n') {
            v = i > start ? parse(text + start, i - start) : NULL;
            if (v && yyjson_is_arr(yyjson_doc_get_root(v))) {
                got = realloc(got, (ngot + 1) * sizeof *got);
                if (!got) abort();
                got[ngot++] = v;
            } else {
                yyjson_doc_free(v);
            }
            start = i + 1;
        }
    }
    free(text);
    for (i = 0; ok && i < yyjson_arr_size(wc); i++) {
        yyjson_val *cname;
        c = yyjson_arr_get(wc, i);
        cname = yyjson_arr_get(c, 0);
        if (str_is(cname, "sleep") || str_is(cname, "idle")) continue;
        if (k >= ngot) {
            show_call("missing", k, NULL, c);
            ok = false;
        } else if (!deep_eq(yyjson_doc_get_root(got[k]), c, true)) {
            show_call("differs:", k, yyjson_doc_get_root(got[k]), c);
            ok = false;
        }
        k++;
    }
    if (ok && k < ngot) {
        show_call("extra", k, yyjson_doc_get_root(got[k]), NULL);
        ok = false;
    }
    printf("%s %s (live calls, %lu)\n", ok ? "PASS" : "FAIL", base_name(expected_path, name, sizeof name),
           (unsigned long)ngot);
    for (i = 0; i < ngot; i++) yyjson_doc_free(got[i]);
    free(got);
    yyjson_doc_free(want);
    return ok ? 0 : 1;
}

/* {"idle": N}: N quiet seconds on the virtual clock. */
static void idle(yyjson_val *marker)
{
    yyjson_val *n = yyjson_obj_get(marker, "idle");
    yyjson_mut_val *p = yyjson_mut_obj(fake_calls_doc());
    uint64_t i;
    if (!yyjson_is_uint(n)) {
        fprintf(stderr, "runner: idle must be a non-negative integer\n");
        exit(2);
    }
    yyjson_mut_obj_add_uint(fake_calls_doc(), p, "seconds", yyjson_get_uint(n));
    fake_append_call("idle", p);
    for (i = 0; i < yyjson_get_uint(n); i++) {
        fake_advance(1.0);
        core_timer_fire();
    }
}

/* --emit: the run as an expected file, each stdout line a string and each
   call an array, one per line. */
static void emit(int status)
{
    const yyjson_write_flag flags = YYJSON_WRITE_ALLOW_INF_AND_NAN | YYJSON_WRITE_ALLOW_INVALID_UNICODE |
                                    YYJSON_WRITE_ESCAPE_UNICODE;
    yyjson_mut_doc *calls = fake_calls_doc();
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *c;
    yyjson_mut_arr_iter it;
    size_t i;
    char *text;
    if (!d) abort();
    fputs("{\n\"stdout\": ", stdout);
    if (g_nout == 0) fputs("[]", stdout);
    for (i = 0; i < g_nout; i++) {
        yyjson_mut_val *v = yyjson_mut_strncpy(d, g_out[i].s, g_out[i].n);
        text = yyjson_mut_val_write(v, flags, NULL);
        if (!text) abort();
        printf("%s%s%s", i ? ",\n" : "[\n", text, i + 1 == g_nout ? "\n]" : "");
        free(text);
    }
    fputs(",\n\"calls\": ", stdout);
    i = 0;
    yyjson_mut_arr_iter_init(yyjson_mut_doc_get_root(calls), &it);
    while ((c = yyjson_mut_arr_iter_next(&it)) != NULL) {
        text = yyjson_mut_val_write(c, flags, NULL);
        if (!text) abort();
        printf("%s%s", i++ ? ",\n" : "[\n", text);
        free(text);
    }
    fputs(i ? "\n]" : "[]", stdout);
    printf(",\n\"exit\": %d\n}\n", status);
    yyjson_mut_doc_free(d);
}

/* Replay: the scenario through core_handle_line on the virtual clock. */
static int replay(int argc, char **argv)
{
    bool tools_only = false, emitting = false, ok;
    const char *scenario_path, *expected_path;
    char name[256];
    yyjson_doc *scenario, *want, *defaults;
    yyjson_val *input, *item;
    yyjson_arr_iter it;
    core_env env;
    cu_error err;
    int status = 0;

    if (argc > 1 && strcmp(argv[1], "--tools-list") == 0) {
        tools_only = true;
        argc--;
        argv++;
    }
    else if (argc > 1 && strcmp(argv[1], "--emit") == 0) {
        emitting = true;
        argc--;
        argv++;
    }
    if (argc != (emitting ? 2 : 3)) {
        fprintf(stderr, "usage: runner [--tools-list] SCENARIO EXPECTED\n"
                        "       runner --emit SCENARIO\n"
                        "       runner --input-lines SCENARIO\n"
                        "       runner --check-stdout EXPECTED FILE [STATUS]\n"
                        "       runner --check-calls EXPECTED FILE\n"
                        "       runner --self-test-mentions\n");
        return 2;
    }
    scenario_path = argv[1];
    expected_path = emitting ? "" : argv[2];
    base_name(scenario_path, name, sizeof name);
    scenario = load_json(scenario_path);
    want = emitting ? NULL : load_json(expected_path);
    defaults = load_defaults(scenario_path);

    if (!fake_configure(yyjson_doc_get_root(scenario), yyjson_doc_get_root(defaults), &err)) {
        fprintf(stderr, "runner: %s: %s\n", name, err.text);
        return 2;
    }
    set_env(yyjson_obj_get(yyjson_doc_get_root(scenario), "env"), true);
    if (!core_env_read(&env, &err)) {
        status = 1;   /* the engine stops before reading stdin */
    } else {
        cu_backend_init();
        core_init(&env);
        input = yyjson_obj_get(yyjson_doc_get_root(scenario), "input");
        yyjson_arr_iter_init(input, &it);
        while ((item = yyjson_arr_iter_next(&it)) != NULL) {
            size_t n;
            char *bytes;
            if (yyjson_is_obj(item) && yyjson_obj_get(item, "host_bundles")) {
                if (!fake_set_hosts(item, &err)) {
                    fprintf(stderr, "runner: %s: %s\n", name, err.text);
                    return 2;
                }
                continue;
            }
            if (yyjson_is_obj(item) && (yyjson_obj_get(item, "panel") || yyjson_obj_get(item, "panel_late"))) {
                if (yyjson_obj_get(item, "panel") ? !fake_panel_answer(yyjson_obj_get(item, "panel"), &err)
                                                  : !fake_panel_late(yyjson_obj_get(item, "panel_late"), &err)) {
                    fprintf(stderr, "runner: %s: %s\n", name, err.text);
                    return 2;
                }
                continue;
            }
            if (!yyjson_is_str(item)) {
                idle(item);
                continue;
            }
            bytes = line_bytes(item, &n);
            core_handle_line(bytes, n);
            free(bytes);
        }
        core_shutdown();
    }

    if (emitting) {
        emit(status);
        return 0;
    }
    if (tools_only) {
        ok = compare_tools_list(yyjson_doc_get_root(want));
        printf("%s %s (tools/list)\n", ok ? "PASS" : "FAIL", name);
        return ok ? 0 : 1;
    }
    ok = compare(yyjson_doc_get_root(want), status);
    printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    return ok ? 0 : 1;
}

#ifdef CU_RUNNER_LIVE
/* --live: loop_posix_run on fd 0, over the scenario's fake backend. */
static int live(const char *scenario_path)
{
    yyjson_doc *scenario = load_json(scenario_path), *defaults = load_defaults(scenario_path);
    core_env env;
    cu_error err;
    if (!fake_configure(yyjson_doc_get_root(scenario), yyjson_doc_get_root(defaults), &err)) {
        fprintf(stderr, "runner-live: %s\n", err.text);
        return 2;
    }
    fake_stream_calls(stderr);
    set_env(yyjson_obj_get(yyjson_doc_get_root(scenario), "env"), false);
    if (!core_env_read(&env, &err)) {
        fprintf(stderr, "runner-live: %s\n", err.text);
        return 1;
    }
    cu_backend_init();
    core_init(&env);
    return loop_posix_run(0);
}

#endif

int main(int argc, char **argv)
{
#ifdef CU_RUNNER_LIVE
    if (argc == 3 && strcmp(argv[1], "--live") == 0) return live(argv[2]);
#endif
    if (argc == 2 && strcmp(argv[1], "--self-test-mentions") == 0) return self_test_mentions();
    if (argc == 3 && strcmp(argv[1], "--input-lines") == 0) return input_lines(argv[2]);
    if ((argc == 4 || argc == 5) && strcmp(argv[1], "--check-stdout") == 0)
        return check_stdout(argv[2], argv[3], argc == 5 ? argv[4] : NULL);
    if (argc == 4 && strcmp(argv[1], "--check-calls") == 0) return check_calls(argv[2], argv[3]);
    return replay(argc, argv);
}
