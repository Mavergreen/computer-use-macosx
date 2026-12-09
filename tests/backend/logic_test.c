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
     must contain each mention. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    yyjson_doc_free(doc);
    if (failures) {
        fprintf(stderr, "backend-logic: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("backend-logic: %d checks passed\n", checks);
    return 0;
}
