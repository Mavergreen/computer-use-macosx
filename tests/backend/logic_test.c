/* Checks src/mac/cu_actions.m's pure helpers against logic-expected.json,
   which tests/backend/record-logic.py recorded from the real cu_actions.py:
   parse_modifiers, _parse_combo, _CHAR_TO_KEY, scroll_directional's
   direction check and PyObjC's int32 check of its deltas, and key()'s
   range() of the repeat. Nothing here posts an
   event. */

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/backend.h"
#include "../../src/json.h"
#include "../../src/mac/cu_logic.h"
#include "../../src/py.h"

static int failures, checks;

/* sys_posix.c's stop path calls this; nothing is ever hidden here. */
void server_unhide_on_exit(void) {}

static void fail(const char *what, const jv *input, const char *got, const char *want)
{
    char *in = json_dump_py(input, 0);
    failures++;
    fprintf(stderr, "backend-logic: %s(%s): got %s, want %s\n", what, in, got, want);
    free(in);
}

/* The outcome as the recording spells it: {"raise": [type, msg]} or {"ok": value}. */
static char *raised(const cu_exc *e)
{
    jv *o = jv_obj(), *pair = jv_arr();
    char *s;
    jv_arr_push(pair, jv_str_utf8(e->type));
    jv_arr_push(pair, jv_str_utf8(e->msg ? e->msg : ""));
    jv_obj_set(o, "raise", pair);
    s = json_dump_py(o, 0);
    jv_unref(o);
    return s;
}

static char *ok_of(jv *value)
{
    jv *o = jv_obj();
    char *s;
    jv_obj_set(o, "ok", value);
    s = json_dump_py(o, 0);
    jv_unref(o);
    return s;
}

static void compare(const char *what, const jv *input, char *got, const jv *want)
{
    char *w = json_dump_py(want, 0);
    checks++;
    if (strcmp(got, w) != 0) fail(what, input, got, w);
    free(got);
    free(w);
}

static void check_parse_modifiers(const jv *cases)
{
    size_t i;
    for (i = 0; i < jv_arr_len(cases); i++) {
        const jv *c = jv_arr_get(cases, i), *in = jv_arr_get(c, 0);
        cu_exc e = { { 0 }, NULL };
        unsigned long long flags = cu_parse_modifiers(in, &e);
        compare("parse_modifiers", in, e.type[0] ? raised(&e) : ok_of(jv_int((long long)flags)), jv_arr_get(c, 1));
        cu_exc_clear(&e);
    }
}

static void check_parse_combo(const jv *cases)
{
    size_t i;
    for (i = 0; i < jv_arr_len(cases); i++) {
        const jv *c = jv_arr_get(cases, i), *in = jv_arr_get(c, 0);
        cu_exc e = { { 0 }, NULL };
        unsigned long long mods = 0;
        int code = 0;
        jv *fallback = NULL;
        if (cu_logic_parse_combo(in, &mods, &code, &fallback, &e)) {
            jv *r = jv_arr();
            jv_arr_push(r, jv_int((long long)mods));
            jv_arr_push(r, code < 0 ? jv_null() : jv_int(code));
            jv_arr_push(r, fallback ? fallback : jv_null());
            compare("_parse_combo", in, ok_of(r), jv_arr_get(c, 1));
        } else {
            compare("_parse_combo", in, raised(&e), jv_arr_get(c, 1));
        }
        cu_exc_clear(&e);
    }
}

static void check_char_to_key(const jv *table)
{
    static int want_kc[0x10000];
    static long long want_mods[0x10000];
    size_t i;
    unsigned u;
    for (u = 0; u < 0x10000; u++) want_kc[u] = -1;
    for (i = 0; i < jv_arr_len(table); i++) {
        const jv *row = jv_arr_get(table, i), *ch = jv_arr_get(row, 0), *v = jv_arr_get(row, 1);
        u = jv_str_units(ch)[0];
        want_kc[u] = (int)jv_int_val(jv_arr_get(v, 0));
        want_mods[u] = jv_int_val(jv_arr_get(v, 1));
    }
    for (u = 0; u < 0x10000; u++) {
        int kc = -1;
        unsigned long long mods = 0;
        int found = cu_logic_char_to_key(u, &kc, &mods);
        checks++;
        if (found != (want_kc[u] >= 0) || (found && (kc != want_kc[u] || (long long)mods != want_mods[u]))) {
            failures++;
            fprintf(stderr, "backend-logic: _CHAR_TO_KEY[U+%04X]: got %d %d %llu, want %d %lld\n", u, found, kc, mods,
                    want_kc[u], want_mods[u]);
        }
    }
}

static void check_scroll(const jv *cases)
{
    size_t i;
    for (i = 0; i < jv_arr_len(cases); i++) {
        const jv *c = jv_arr_get(cases, i), *in = jv_arr_get(c, 0);
        cu_exc e = { { 0 }, NULL };
        int dy = 0, dx = 0;
        if (cu_logic_scroll_deltas(in, 3, &dy, &dx, &e)) compare("scroll_directional", in, ok_of(jv_null()), jv_arr_get(c, 1));
        else compare("scroll_directional", in, raised(&e), jv_arr_get(c, 1));
        cu_exc_clear(&e);
    }
}

static void check_scroll_amount(const jv *cases)
{
    size_t i;
    for (i = 0; i < jv_arr_len(cases); i++) {
        const jv *c = jv_arr_get(cases, i), *in = jv_arr_get(c, 0), *amount = jv_arr_get(in, 1);
        cu_exc e = { { 0 }, NULL };
        int dy = 0, dx = 0;
        /* A long beyond int64 reaches the backend clamped to an int64 end,
           which reads as that int (PARITY.md); only int amounts are checked. */
        if (jv_kind_of(amount) != JV_INT) continue;
        if (cu_logic_scroll_deltas(jv_arr_get(in, 0), jv_int_val(amount), &dy, &dx, &e))
            compare("scroll_directional", in, ok_of(jv_null()), jv_arr_get(c, 1));
        else
            compare("scroll_directional", in, raised(&e), jv_arr_get(c, 1));
        cu_exc_clear(&e);
    }
}

static void check_repeat(const jv *cases)
{
    size_t i;
    for (i = 0; i < jv_arr_len(cases); i++) {
        const jv *c = jv_arr_get(cases, i), *in = jv_arr_get(c, 0);
        cu_exc e = { { 0 }, NULL };
        unsigned long long n = 0;
        long long repeat;
        /* The server hands key() int(repeat) as int64, and a long beyond it as
           LLONG_MAX; 2**63-1 itself is that same value, so it is not checked
           (PARITY.md). */
        if (jv_kind_of(in) == JV_LONG) repeat = jv_long_text(in)[0] == '-' ? LLONG_MIN : LLONG_MAX;
        else if (jv_int_val(in) == LLONG_MAX) continue;
        else repeat = jv_int_val(in);
        if (cu_logic_repeat_count(repeat, &n, &e)) compare("range", in, ok_of(jv_int((long long)n)), jv_arr_get(c, 1));
        else compare("range", in, raised(&e), jv_arr_get(c, 1));
        cu_exc_clear(&e);
    }
}

int main(int argc, char **argv)
{
    FILE *f;
    char *buf;
    long n;
    jv *want;
    if (argc != 2) {
        fprintf(stderr, "usage: logic_test logic-expected.json\n");
        return 2;
    }
    f = fopen(argv[1], "rb");
    if (!f || fseek(f, 0, SEEK_END) || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET)) {
        perror(argv[1]);
        return 2;
    }
    buf = malloc((size_t)n + 1);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) {
        perror(argv[1]);
        return 2;
    }
    fclose(f);
    want = json_parse(buf, (size_t)n);
    free(buf);
    if (!want) {
        fprintf(stderr, "backend-logic: %s does not parse\n", argv[1]);
        return 2;
    }
    check_parse_modifiers(jv_obj_get(want, "parse_modifiers"));
    check_parse_combo(jv_obj_get(want, "parse_combo"));
    check_char_to_key(jv_obj_get(want, "char_to_key"));
    check_scroll(jv_obj_get(want, "scroll_directional"));
    check_scroll_amount(jv_obj_get(want, "scroll_amount"));
    check_repeat(jv_obj_get(want, "repeat"));
    jv_unref(want);
    if (failures) {
        fprintf(stderr, "backend-logic: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("backend-logic: %d checks passed\n", checks);
    return 0;
}
