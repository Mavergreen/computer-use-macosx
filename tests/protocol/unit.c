#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/b64.h"
#include "../../src/json.h"
#include "../../src/py.h"

static int failures;
static int checks;

#define CHECK(cond) do { checks++; if (!(cond)) { failures++; \
    fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); } } while (0)

static jv *P(const char *s) { return json_parse(s, strlen(s)); }

static int streq_free(char *got, const char *want, int line)
{
    int ok = got && strcmp(got, want) == 0;
    if (!ok)
        fprintf(stderr, "unit.c:%d: got [%s] want [%s]\n", line, got ? got : "(null)", want);
    free(got);
    return ok;
}
#define CHECK_STR(expr, want) CHECK(streq_free((expr), (want), __LINE__))

static char *send_of(const char *json)
{
    jv *v = P(json);
    size_t n;
    char *s;
    if (!v) return NULL;
    s = json_dump_send(v, &n);
    if (s && strlen(s) != n) { free(s); s = NULL; }
    jv_unref(v);
    return s;
}

static char *py_of(const char *json, int indent)
{
    jv *v = P(json);
    char *s;
    if (!v) return NULL;
    s = json_dump_py(v, indent);
    jv_unref(v);
    return s;
}

static int exc_is(cu_exc *e, const char *type, const char *msg, int line)
{
    int ok = strcmp(e->type, type) == 0 && e->msg && strcmp(e->msg, msg) == 0;
    if (!ok)
        fprintf(stderr, "unit.c:%d: exception [%s: %s] want [%s: %s]\n", line,
                e->type, e->msg ? e->msg : "(null)", type, msg);
    cu_exc_clear(e);
    return ok;
}
#define CHECK_EXC(e, type, msg) CHECK(exc_is((e), (type), (msg), __LINE__))

static void test_parse(void)
{
    static const char *bad[] = {
        "1 2", "\xff", "\"\xff\"", "\"\xc0\x80\"", "\"\xf4\x90\x80\x80\"", "\"\xe9\"",
        "\"\xe0\x80\x80\"", "\"\xf0\x80\x80\x80\"", "\"\xf8\x88\x80\x80\x80\"",
        "-NaN", "nan", "01", "1.", ".5", "-", "\"a\tb\"", "\"\x1f\"", "[1,]",
        "{\"a\":1,}", "\"\\x\"", "\"\\u12\"", "\xef\xbb\xbf" "1", "tru", "\x0b" "1",
        "\"", "", "[", "1e5.5", "1.5e", "-Infinityx", "Infinity1", "{1:2}",
        "   ", "[1 2]", "{\"a\" 1}", "{\"a\":}", "\"\\ud83d\\u", "+1", "1e", "-01",
    };
    size_t i;
    jv *v;
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        v = P(bad[i]);
        if (v) fprintf(stderr, "unit.c: parsed bad input #%u\n", (unsigned)i);
        CHECK(v == NULL);
        jv_unref(v);
    }
    CHECK(json_parse("1\0", 2) == NULL);
    CHECK(json_parse("\"\0\"", 3) == NULL);

    v = P("NaN");
    CHECK(v && jv_kind_of(v) == JV_FLOAT && isnan(jv_float_val(v)));
    jv_unref(v);
    v = P("-Infinity");
    CHECK(v && jv_kind_of(v) == JV_FLOAT && isinf(jv_float_val(v)) && jv_float_val(v) < 0);
    jv_unref(v);
    v = P("1e400");
    CHECK(v && jv_kind_of(v) == JV_FLOAT && isinf(jv_float_val(v)));
    jv_unref(v);
    v = P("1e-400");
    CHECK(v && jv_kind_of(v) == JV_FLOAT && jv_float_val(v) == 0.0);
    jv_unref(v);
    v = P("-0.0");
    CHECK(v && jv_kind_of(v) == JV_FLOAT && jv_float_val(v) == 0.0 && signbit(jv_float_val(v)));
    jv_unref(v);
    v = P("-0");
    CHECK(v && jv_kind_of(v) == JV_INT && jv_int_val(v) == 0);
    jv_unref(v);
    v = P("1E5");
    CHECK(v && jv_kind_of(v) == JV_FLOAT && jv_float_val(v) == 100000.0);
    jv_unref(v);

    v = P("9223372036854775807");
    CHECK(v && jv_kind_of(v) == JV_INT && jv_int_val(v) == 9223372036854775807LL);
    jv_unref(v);
    v = P("-9223372036854775808");
    CHECK(v && jv_kind_of(v) == JV_INT && jv_int_val(v) == -9223372036854775807LL - 1);
    jv_unref(v);
    v = P("9223372036854775808");
    CHECK(v && jv_kind_of(v) == JV_LONG && strcmp(jv_long_text(v), "9223372036854775808") == 0);
    jv_unref(v);
    v = P("-9223372036854775809");
    CHECK(v && jv_kind_of(v) == JV_LONG && strcmp(jv_long_text(v), "-9223372036854775809") == 0);
    jv_unref(v);

    v = P(" [ true , false,null ] ");
    CHECK(v && jv_kind_of(v) == JV_ARR && jv_arr_len(v) == 3
          && jv_kind_of(jv_arr_get(v, 0)) == JV_BOOL && jv_bool_val(jv_arr_get(v, 0)) == 1
          && jv_bool_val(jv_arr_get(v, 1)) == 0 && jv_kind_of(jv_arr_get(v, 2)) == JV_NULL);
    jv_unref(v);

    v = P("{\"a\":1,\"b\":2,\"a\":3}");
    CHECK(v && jv_obj_len(v) == 2 && jv_int_val(jv_obj_get(v, "a")) == 3
          && jv_str_eq(jv_obj_key(v, 0), "a") && jv_str_eq(jv_obj_key(v, 1), "b"));
    CHECK(v && jv_obj_get(v, "c") == NULL);
    jv_unref(v);

    v = P("\"\xf0\x9f\x98\x80\"");
    CHECK(v && jv_kind_of(v) == JV_STR && jv_str_len(v) == 2
          && jv_str_units(v)[0] == 0xd83d && jv_str_units(v)[1] == 0xde00);
    CHECK_STR(v ? jv_str_to_utf8(v) : NULL, "\xf0\x9f\x98\x80");
    jv_unref(v);
    v = P("\"\\ud83d\\ude00\"");
    CHECK(v && jv_str_len(v) == 2 && jv_str_units(v)[0] == 0xd83d);
    jv_unref(v);
    v = P("\"\xed\xa0\xbd\xed\xb8\x80\"");
    CHECK(v && jv_str_len(v) == 2 && jv_str_units(v)[1] == 0xde00);
    jv_unref(v);
    v = P("\"\\ud800\"");
    CHECK_STR(v ? jv_str_to_utf8(v) : NULL, "\xed\xa0\x80");
    jv_unref(v);
    v = P("\"\xed\xa0\x80\"");
    CHECK(v && jv_str_len(v) == 1 && jv_str_units(v)[0] == 0xd800);
    jv_unref(v);
    v = P("\"\xed\xbf\xbf\xef\xbf\xbf\\u00E9\\/\x7f\"");
    CHECK(v && jv_str_len(v) == 5 && jv_str_units(v)[0] == 0xdfff && jv_str_units(v)[1] == 0xffff
          && jv_str_units(v)[2] == 0xe9 && jv_str_units(v)[3] == '/' && jv_str_units(v)[4] == 0x7f);
    jv_unref(v);
    v = P("\"a\\u0000b\"");
    {
        size_t n = 0;
        char *s = v ? jv_str_to_utf8_n(v, &n) : NULL;
        CHECK(s && n == 3 && memcmp(s, "a\0b", 3) == 0);
        free(s);
    }
    jv_unref(v);

    {
        char deep[2 * 513 + 1];
        memset(deep, '[', 512);
        memset(deep + 512, ']', 512);
        deep[1024] = 0;
        v = P(deep);
        CHECK(v != NULL);
        jv_unref(v);
        memset(deep, '[', 513);
        memset(deep + 513, ']', 513);
        deep[1026] = 0;
        CHECK(P(deep) == NULL);
    }
}

static void test_dump(void)
{
    CHECK_STR(send_of("{\"a\":\"\xc3\xa9\\n\"}"), "{\"a\":\"\xc3\xa9\\n\"}");
    CHECK_STR(send_of("\"\\u007f\\u001f\\u0000\\b\\f\\u2028\\ud83d\\ude00\\\"\\\\/\\t\\r\""),
              "\"\x7f\\u001f\\u0000\\b\\f\xe2\x80\xa8\xf0\x9f\x98\x80\\\"\\\\/\\t\\r\"");
    CHECK_STR(send_of("[true, false, null, 100000000000000000000, -5, 1.5, NaN, -Infinity, 1e400, {}, []]"),
              "[true,false,null,100000000000000000000,-5,1.5,NaN,-Infinity,Infinity,{},[]]");
    CHECK_STR(send_of("\"a\\ud800b\\udc00\""), "\"a\xed\xa0\x80" "b\xed\xb0\x80\"");

    CHECK_STR(py_of("{\"x\":5,\"y\":\"\xc3\xa9\"}", 0), "{\"x\": 5, \"y\": \"\\u00e9\"}");
    CHECK_STR(py_of("\"\\u007f\\u001f\\u0000\\b\\f\\u2028\\ud83d\\ude00\\\"\\\\/\\t\"", 0),
              "\"\\u007f\\u001f\\u0000\\b\\f\\u2028\\ud83d\\ude00\\\"\\\\/\\t\"");
    CHECK_STR(py_of("[true, false, null, 100000000000000000000, -5, 1.5, NaN, -Infinity]", 0),
              "[true, false, null, 100000000000000000000, -5, 1.5, NaN, -Infinity]");
    CHECK_STR(py_of("{\"g\":[1]}", 2), "{\n  \"g\": [\n    1\n  ]\n}");
    CHECK_STR(py_of("{\"g\":[1,2]}", 2), "{\n  \"g\": [\n    1, \n    2\n  ]\n}");
    CHECK_STR(py_of("{\"i\":[],\"h\":{},\"j\":{\"k\":null},\"g\":[1,2]}", 2),
              "{\n  \"i\": [], \n  \"h\": {}, \n  \"j\": {\n    \"k\": null\n  }, \n  \"g\": [\n    1, \n    2\n  ]\n}");
    CHECK_STR(py_of("[]", 2), "[]");
    CHECK_STR(py_of("{\"a\":[{}]}", 0), "{\"a\": [{}]}");

    {
        jv *o = jv_obj(), *a = jv_arr();
        jv_obj_set(o, "note", jv_str_utf8("n"));
        jv_obj_set(o, "granted", a);
        jv_arr_push(a, jv_float(0.1));
        jv_arr_push(a, jv_int(-3));
        jv_obj_set(o, "x", jv_bool(1));
        CHECK_STR(json_dump_py(o, 0), "{\"note\": \"n\", \"granted\": [0.1, -3], \"x\": true}");
        jv_obj_set(o, "note", jv_null());
        CHECK_STR(json_dump_py(o, 0), "{\"note\": null, \"granted\": [0.1, -3], \"x\": true}");
        jv_unref(o);
    }
    {
        jv *s = jv_str_utf8("h\xc3\xa9llo \xe6\x97\xa5\xe6\x9c\xac \xf0\x9f\x98\x80");
        CHECK(s && jv_str_len(s) == 11);
        CHECK_STR(s ? jv_str_to_utf8(s) : NULL, "h\xc3\xa9llo \xe6\x97\xa5\xe6\x9c\xac \xf0\x9f\x98\x80");
        jv_unref(s);
        CHECK(jv_str_utf8("\xff") == NULL);
    }
}

static void test_float_format(void)
{
    static const struct { double v; const char *repr, *g; } t[] = {
        { 1.0, "1.0", "1" }, { 0.1, "0.1", "0.1" }, { 1e16, "1e+16", "1e+16" },
        { 1e-05, "1e-05", "1e-05" }, { 1e15, "1000000000000000.0", "1e+15" },
        { 0.0001, "0.0001", "0.0001" }, { 123456789012345678.0, "1.2345678901234568e+17", "1.23457e+17" },
        { 1.5e300, "1.5e+300", "1.5e+300" }, { 5e-324, "5e-324", "4.94066e-324" },
        { -0.0, "-0.0", "-0" }, { 0.0, "0.0", "0" }, { 2.5, "2.5", "2.5" },
        { 1 / 3.0, "0.3333333333333333", "0.333333" }, { 1e22, "1e+22", "1e+22" },
        { 9007199254740992.0, "9007199254740992.0", "9.0072e+15" },
        { 1.7976931348623157e308, "1.7976931348623157e+308", "1.79769e+308" },
        { 12345.678, "12345.678", "12345.7" }, { 0.00012, "0.00012", "0.00012" },
        { 1.2345e-7, "1.2345e-07", "1.2345e-07" }, { 100.0, "100.0", "100" },
        { 123456789.0, "123456789.0", "1.23457e+08" }, { -1.5, "-1.5", "-1.5" },
    };
    size_t i;
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        CHECK_STR(py_float_repr(t[i].v), t[i].repr);
        CHECK_STR(py_format_g(t[i].v), t[i].g);
    }
    CHECK_STR(py_float_repr(ldexp(1.0, -1017)), "7.120236347223045e-307");
    CHECK_STR(py_float_repr(ldexp(1.0, -1000)), "9.332636185032189e-302");
    CHECK_STR(py_float_repr(ldexp(1.0, 1023)), "8.98846567431158e+307");
    CHECK_STR(py_float_repr(9.999999999999999e22), "1e+23");
    CHECK_STR(py_float_repr(HUGE_VAL), "inf");
    CHECK_STR(py_float_repr(-HUGE_VAL), "-inf");
    CHECK_STR(py_float_repr(NAN), "nan");
    CHECK_STR(py_format_g(HUGE_VAL), "inf");
    CHECK_STR(py_format_g(-HUGE_VAL), "-inf");
    CHECK_STR(py_format_g(NAN), "nan");
    CHECK_STR(py_format_g(-NAN), "nan");
}

static char *repr_of(const char *json)
{
    jv *v = P(json);
    char *s;
    if (!v) return NULL;
    s = py_repr_unicode(v);
    jv_unref(v);
    return s;
}

static void test_repr(void)
{
    CHECK_STR(repr_of("\"it's\""), "u\"it's\"");
    CHECK_STR(repr_of("\"\xc3\xa9\""), "u'\\xe9'");
    CHECK_STR(repr_of("\"a\\\"b\""), "u'a\"b'");
    CHECK_STR(repr_of("\"a'b\\\"c\""), "u'a\\'b\"c'");
    CHECK_STR(repr_of("\"\\\\\""), "u'\\\\'");
    CHECK_STR(repr_of("\"\\t\\n\\r\\u0000\\u007f\\u0080\\u00ff\\u0100\\uffff\""),
              "u'\\t\\n\\r\\x00\\x7f\\x80\\xff\\u0100\\uffff'");
    CHECK_STR(repr_of("\"\\ud83d\\ude00\""), "u'\\U0001f600'");
    CHECK_STR(repr_of("\"\\ud800\""), "u'\\ud800'");
    CHECK_STR(repr_of("\"\\udc00\\ud800\""), "u'\\udc00\\ud800'");
    CHECK_STR(repr_of("\"\\ud800x\""), "u'\\ud800x'");
    CHECK_STR(repr_of("\"\""), "u''");
    CHECK_STR(repr_of("\"\\u001b\""), "u'\\x1b'");
    CHECK_STR(repr_of("\"\\u65e5\\u672c\""), "u'\\u65e5\\u672c'");
    CHECK_STR(repr_of("\"hyper\""), "u'hyper'");

    CHECK_STR(py_repr_bytes("k", 1), "'k'");
    CHECK_STR(py_repr_bytes("it's", 4), "\"it's\"");
    CHECK_STR(py_repr_bytes("a\"b", 3), "'a\"b'");
    CHECK_STR(py_repr_bytes("a'\"\\\t\x01\x7f\xe9", 8), "'a\\'\"\\\\\\t\\x01\\x7f\\xe9'");
}

static jv *J(const char *s)
{
    jv *v = P(s);
    if (!v) { fprintf(stderr, "unit.c: fixture does not parse: %s\n", s); exit(2); }
    return v;
}

static void test_types(void)
{
    static const struct { const char *json; const char *name; int truthy; } t[] = {
        { "null", "NoneType", 0 }, { "true", "bool", 1 }, { "false", "bool", 0 },
        { "0", "int", 0 }, { "-3", "int", 1 }, { "100000000000000000000", "long", 1 },
        { "0.0", "float", 0 }, { "-0.0", "float", 0 }, { "NaN", "float", 1 }, { "0.5", "float", 1 },
        { "\"\"", "unicode", 0 }, { "\"a\"", "unicode", 1 }, { "[]", "list", 0 },
        { "[0]", "list", 1 }, { "{}", "dict", 0 }, { "{\"a\":0}", "dict", 1 },
    };
    size_t i;
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        jv *v = J(t[i].json);
        CHECK(strcmp(py_type_name(v), t[i].name) == 0);
        CHECK(py_truthy(v) == t[i].truthy);
        jv_unref(v);
    }
}

static void test_access(void)
{
    static const struct { const char *json, *get, *getitem; } t[] = {
        { "null", "'NoneType' object has no attribute 'get'", "'NoneType' object has no attribute '__getitem__'" },
        { "true", "'bool' object has no attribute 'get'", "'bool' object has no attribute '__getitem__'" },
        { "5", "'int' object has no attribute 'get'", "'int' object has no attribute '__getitem__'" },
        { "100000000000000000000", "'long' object has no attribute 'get'", "'long' object has no attribute '__getitem__'" },
        { "1.5", "'float' object has no attribute 'get'", "'float' object has no attribute '__getitem__'" },
        { "\"abc\"", "'unicode' object has no attribute 'get'", NULL },
        { "[1]", "'list' object has no attribute 'get'", NULL },
    };
    cu_exc e = { "", NULL };
    jv *v, *r;
    size_t i;
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        v = J(t[i].json);
        CHECK(py_get(v, "k", NULL, &e) == NULL);
        CHECK_EXC(&e, "AttributeError", t[i].get);
        CHECK(py_get(v, "k", jv_int(1), &e) == NULL);
        CHECK_EXC(&e, "AttributeError", t[i].get);
        if (t[i].getitem) {
            CHECK(py_getitem(v, "k", &e) == NULL);
            CHECK_EXC(&e, "TypeError", t[i].getitem);
        }
        jv_unref(v);
    }
    v = J("[1]");
    CHECK(py_getitem(v, "k", &e) == NULL);
    CHECK_EXC(&e, "TypeError", "list indices must be integers, not str");
    jv_unref(v);
    v = J("\"abc\"");
    CHECK(py_getitem(v, "k", &e) == NULL);
    CHECK_EXC(&e, "TypeError", "string indices must be integers");
    jv_unref(v);
    v = J("{}");
    CHECK(py_getitem(v, "k", &e) == NULL);
    CHECK_EXC(&e, "KeyError", "'k'");
    CHECK(py_getitem(v, "duration", &e) == NULL);
    CHECK_EXC(&e, "KeyError", "'duration'");
    CHECK(py_getitem(v, "it's", &e) == NULL);
    CHECK_EXC(&e, "KeyError", "\"it's\"");
    r = py_get(v, "k", NULL, &e);
    CHECK(r && jv_kind_of(r) == JV_NULL && e.type[0] == 0);
    jv_unref(r);
    r = py_get(v, "k", jv_int(7), &e);
    CHECK(r && jv_kind_of(r) == JV_INT && jv_int_val(r) == 7);
    jv_unref(r);
    jv_unref(v);
    v = J("{\"k\":\"x\",\"n\":null}");
    r = py_get(v, "k", jv_int(7), &e);
    CHECK(r && jv_str_eq(r, "x"));
    jv_unref(r);
    r = py_get(v, "n", jv_int(7), &e);
    CHECK(r && jv_kind_of(r) == JV_NULL);
    jv_unref(r);
    r = py_getitem(v, "k", &e);
    CHECK(r && jv_str_eq(r, "x") && e.type[0] == 0);
    jv_unref(r);
    jv_unref(v);
}

static void test_unpack(void)
{
    static const struct { const char *json, *type2, *msg2, *type4, *msg4; } t[] = {
        { "null", "TypeError", "'NoneType' object is not iterable", "TypeError", "'NoneType' object is not iterable" },
        { "true", "TypeError", "'bool' object is not iterable", "TypeError", "'bool' object is not iterable" },
        { "5", "TypeError", "'int' object is not iterable", "TypeError", "'int' object is not iterable" },
        { "100000000000000000000", "TypeError", "'long' object is not iterable", "TypeError", "'long' object is not iterable" },
        { "1.5", "TypeError", "'float' object is not iterable", "TypeError", "'float' object is not iterable" },
        { "[]", "ValueError", "need more than 0 values to unpack", "ValueError", "need more than 0 values to unpack" },
        { "{}", "ValueError", "need more than 0 values to unpack", "ValueError", "need more than 0 values to unpack" },
        { "[1]", "ValueError", "need more than 1 value to unpack", "ValueError", "need more than 1 value to unpack" },
        { "[1,2]", NULL, NULL, "ValueError", "need more than 2 values to unpack" },
        { "[1,2,3]", "ValueError", "too many values to unpack", "ValueError", "need more than 3 values to unpack" },
        { "[1,2,3,4]", "ValueError", "too many values to unpack", NULL, NULL },
        { "[1,2,3,4,5]", "ValueError", "too many values to unpack", "ValueError", "too many values to unpack" },
        { "\"\"", "ValueError", "need more than 0 values to unpack", "ValueError", "need more than 0 values to unpack" },
        { "\"a\"", "ValueError", "need more than 1 value to unpack", "ValueError", "need more than 1 value to unpack" },
        { "\"abc\"", "ValueError", "too many values to unpack", "ValueError", "need more than 3 values to unpack" },
    };
    cu_exc e = { "", NULL };
    jv *a = NULL, *b = NULL, *o[4];
    size_t i;
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        jv *v = J(t[i].json);
        if (t[i].type2) {
            CHECK(py_unpack2(v, &a, &b, &e) == 0);
            CHECK_EXC(&e, t[i].type2, t[i].msg2);
        }
        if (t[i].type4) {
            CHECK(py_unpack4(v, o, &e) == 0);
            CHECK_EXC(&e, t[i].type4, t[i].msg4);
        }
        jv_unref(v);
    }
    {
        jv *v = J("[1,\"x\"]");
        CHECK(py_unpack2(v, &a, &b, &e) == 1);
        CHECK(jv_int_val(a) == 1 && jv_str_eq(b, "x"));
        jv_unref(a); jv_unref(b); jv_unref(v);
        v = J("\"\\u00e9b\"");
        CHECK(py_unpack2(v, &a, &b, &e) == 1);
        CHECK(jv_str_len(a) == 1 && jv_str_units(a)[0] == 0xe9 && jv_str_eq(b, "b"));
        jv_unref(a); jv_unref(b); jv_unref(v);
        v = J("{\"p\":1,\"q\":2}");
        CHECK(py_unpack2(v, &a, &b, &e) == 1);
        CHECK(jv_kind_of(a) == JV_STR && jv_kind_of(b) == JV_STR);
        jv_unref(a); jv_unref(b); jv_unref(v);
        v = J("[1,2,3.5,null]");
        CHECK(py_unpack4(v, o, &e) == 1);
        CHECK(jv_int_val(o[1]) == 2 && jv_float_val(o[2]) == 3.5 && jv_kind_of(o[3]) == JV_NULL);
        for (i = 0; i < 4; i++) jv_unref(o[i]);
        jv_unref(v);
    }
}

static void test_float_conv(void)
{
    static const struct { const char *json; double want; const char *type, *msg; } t[] = {
        { "true", 1.0, NULL, NULL }, { "false", 0.0, NULL, NULL }, { "5", 5.0, NULL, NULL },
        { "1.5", 1.5, NULL, NULL }, { "100000000000000000000", 1e20, NULL, NULL },
        { "null", 0, "TypeError", "float() argument must be a string or a number" },
        { "[1]", 0, "TypeError", "float() argument must be a string or a number" },
        { "{}", 0, "TypeError", "float() argument must be a string or a number" },
        { "\"abc\"", 0, "ValueError", "could not convert string to float: abc" },
        { "\"\"", 0, "ValueError", "could not convert string to float: " },
        { "\" \"", 0, "ValueError", "could not convert string to float: " },
        { "\"  1.5  \"", 1.5, NULL, NULL }, { "\"\\t2\\n\"", 2.0, NULL, NULL },
        { "\"1e5\"", 1e5, NULL, NULL }, { "\".5\"", 0.5, NULL, NULL }, { "\"5.\"", 5.0, NULL, NULL },
        { "\"+.5e-3\"", 0.0005, NULL, NULL }, { "\"-Infinity\"", -HUGE_VAL, NULL, NULL },
        { "\"iNfInItY\"", HUGE_VAL, NULL, NULL }, { "\"INF\"", HUGE_VAL, NULL, NULL },
        { "\"1E+05\"", 1e5, NULL, NULL }, { "\"1e-400\"", 0.0, NULL, NULL }, { "\"1e400\"", HUGE_VAL, NULL, NULL },
        { "\"infinit\"", 0, "ValueError", "invalid literal for float(): infinit" },
        { "\"0x10\"", 0, "ValueError", "invalid literal for float(): 0x10" },
        { "\"1_0\"", 0, "ValueError", "invalid literal for float(): 1_0" },
        { "\"1 2\"", 0, "ValueError", "invalid literal for float(): 1 2" },
        { "\"1e\"", 0, "ValueError", "invalid literal for float(): 1e" },
        { "\"1.5.5\"", 0, "ValueError", "invalid literal for float(): 1.5.5" },
        { "\"1d5\"", 0, "ValueError", "invalid literal for float(): 1d5" },
        { "\"nan(1)\"", 0, "ValueError", "invalid literal for float(): nan(1)" },
        { "\"abc \"", 0, "ValueError", "could not convert string to float: abc " },
        { "\"  abc  \"", 0, "ValueError", "could not convert string to float: abc  " },
        { "\"+\"", 0, "ValueError", "could not convert string to float: +" },
        { "\"-\"", 0, "ValueError", "could not convert string to float: -" },
        { "\"e5\"", 0, "ValueError", "could not convert string to float: e5" },
        { "\"++1\"", 0, "ValueError", "could not convert string to float: ++1" },
        { "\"\\u0661\\u0662\"", 12.0, NULL, NULL }, { "\"\\u00a0 1 \\u00a0\"", 1.0, NULL, NULL },
        { "\"\\u3000 1\"", 1.0, NULL, NULL }, { "\"\\u0085 1\"", 1.0, NULL, NULL },
        { "\"\\uff11\"", 1.0, NULL, NULL }, { "\"\\u001c1\"", 1.0, NULL, NULL },
        { "\"1\\u001f\"", 1.0, NULL, NULL }, { "\"\\u000b1\\u000c\"", 1.0, NULL, NULL },
        { "\"\\u19da\"", 1.0, NULL, NULL },
        { "\"\"", 0, "ValueError", "could not convert string to float: " },
        { "\"\\u2028\"", 0, "ValueError", "could not convert string to float: " },
        { "\"\\u00e9\"", 0, "ValueError", "could not convert string to float: \xe9" },
        { "\"\\u0000\"", 0, "UnicodeEncodeError", "'decimal' codec can't encode character u'\\x00' in position 0: invalid decimal Unicode string" },
        { "\"1\\u0000\"", 0, "UnicodeEncodeError", "'decimal' codec can't encode character u'\\x00' in position 1: invalid decimal Unicode string" },
        { "\"\\ud800\"", 0, "UnicodeEncodeError", "'decimal' codec can't encode character u'\\ud800' in position 0: invalid decimal Unicode string" },
        { "\"1\\u4e00\"", 0, "UnicodeEncodeError", "'decimal' codec can't encode character u'\\u4e00' in position 1: invalid decimal Unicode string" },
        { "\"\\u0000\\u0000\"", 0, "UnicodeEncodeError", "'decimal' codec can't encode characters in position 0-1: invalid decimal Unicode string" },
        { "\"\\u0100\\u0000\"", 0, "UnicodeEncodeError", "'decimal' codec can't encode characters in position 0-1: invalid decimal Unicode string" },
        { "\"a\\u00e9\\u0100\"", 0, "UnicodeEncodeError", "'decimal' codec can't encode character u'\\u0100' in position 2: invalid decimal Unicode string" },
        { "\"1.5 x \"", 0, "ValueError", "invalid literal for float(): 1.5 x " },
        { "\"\\ud835\\udfce\"", 0, "UnicodeEncodeError", "'decimal' codec can't encode characters in position 0-1: invalid decimal Unicode string" },
    };
    cu_exc e = { "", NULL };
    size_t i;
    double d;
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        jv *v = J(t[i].json);
        d = -12345.0;
        if (t[i].type) {
            CHECK(py_float(v, &d, &e) == 0);
            CHECK_EXC(&e, t[i].type, t[i].msg);
        } else {
            CHECK(py_float(v, &d, &e) == 1 && e.type[0] == 0);
            if (d != t[i].want) fprintf(stderr, "unit.c: float(%s) = %.17g\n", t[i].json, d);
            CHECK(d == t[i].want);
        }
        jv_unref(v);
    }
    {
        jv *v = J("\"nan\"");
        CHECK(py_float(v, &d, &e) == 1 && isnan(d));
        jv_unref(v);
        v = J("\"-nan\"");
        CHECK(py_float(v, &d, &e) == 1 && isnan(d));
        jv_unref(v);
        v = J("NaN");
        CHECK(py_float(v, &d, &e) == 1 && isnan(d));
        jv_unref(v);
    }
    {
        char big[402];
        jv *v;
        big[0] = '1';
        memset(big + 1, '0', 400);
        big[401] = 0;
        v = J(big);
        CHECK(jv_kind_of(v) == JV_LONG);
        CHECK(py_float(v, &d, &e) == 0);
        CHECK_EXC(&e, "OverflowError", "long int too large to convert to float");
        jv_unref(v);
        v = jv_long("-179769313486231580793728971405303415079934132710037826936173778980444968292764750946649017977587207096330286416692887910946555547851940402630657488671505820681908902000708383676273854845817711531764475730270069855571366959622842914819860834936475292719074168444365510704342711559699508093042880177904174497792");
        CHECK(py_float(v, &d, &e) == 0);
        CHECK_EXC(&e, "OverflowError", "long int too large to convert to float");
        jv_unref(v);
    }
    CHECK(py_float_bytes("30", &d, &e) == 1 && d == 30.0);
    CHECK(py_float_bytes(" \t2.5\n", &d, &e) == 1 && d == 2.5);
    CHECK(py_float_bytes("\xc2\xa0" "1", &d, &e) == 0);
    CHECK_EXC(&e, "ValueError", "could not convert string to float: \xc2\xa0" "1");
    CHECK(py_float_bytes("abc", &d, &e) == 0);
    CHECK_EXC(&e, "ValueError", "could not convert string to float: abc");
}

static void test_int_conv(void)
{
    static const struct { const char *json; long long want; int rc; const char *type, *msg; } t[] = {
        { "true", 1, 1, NULL, NULL }, { "false", 0, 1, NULL, NULL }, { "5", 5, 1, NULL, NULL },
        { "-5", -5, 1, NULL, NULL }, { "2.9", 2, 1, NULL, NULL }, { "-2.9", -2, 1, NULL, NULL },
        { "9.2e18", 9200000000000000000LL, 1, NULL, NULL },
        { "-9223372036854775808.0", -9223372036854775807LL - 1, 1, NULL, NULL },
        { "9223372036854775808.0", 9223372036854775807LL, 2, NULL, NULL },
        { "1e19", 9223372036854775807LL, 2, NULL, NULL }, { "-1e19", -9223372036854775807LL - 1, 2, NULL, NULL },
        { "100000000000000000000", 9223372036854775807LL, 2, NULL, NULL },
        { "-100000000000000000000", -9223372036854775807LL - 1, 2, NULL, NULL },
        { "NaN", 0, 0, "ValueError", "cannot convert float NaN to integer" },
        { "Infinity", 0, 0, "OverflowError", "cannot convert float infinity to integer" },
        { "-Infinity", 0, 0, "OverflowError", "cannot convert float infinity to integer" },
        { "null", 0, 0, "TypeError", "int() argument must be a string or a number, not 'NoneType'" },
        { "[1]", 0, 0, "TypeError", "int() argument must be a string or a number, not 'list'" },
        { "{}", 0, 0, "TypeError", "int() argument must be a string or a number, not 'dict'" },
        { "\"abc\"", 0, 0, "ValueError", "invalid literal for int() with base 10: 'abc'" },
        { "\"\"", 0, 0, "ValueError", "invalid literal for int() with base 10: ''" },
        { "\" \"", 0, 0, "ValueError", "invalid literal for int() with base 10: ''" },
        { "\"  1.5  \"", 0, 0, "ValueError", "invalid literal for int() with base 10: '1.5  '" },
        { "\"\\t2\\n\"", 2, 1, NULL, NULL }, { "\"+5\"", 5, 1, NULL, NULL }, { "\"-5\"", -5, 1, NULL, NULL },
        { "\" 0010 \"", 10, 1, NULL, NULL }, { "\"- 5\"", -5, 1, NULL, NULL }, { "\"+ 5\"", 5, 1, NULL, NULL },
        { "\"07\"", 7, 1, NULL, NULL }, { "\"-0\"", 0, 1, NULL, NULL }, { "\"00\"", 0, 1, NULL, NULL },
        { "\"\\u0665\"", 5, 1, NULL, NULL }, { "\"\\u0661\\u0662\"", 12, 1, NULL, NULL },
        { "\"\\u00a0 1 \\u00a0\"", 1, 1, NULL, NULL }, { "\"\\u001c1\"", 1, 1, NULL, NULL },
        { "\"9223372036854775807\"", 9223372036854775807LL, 1, NULL, NULL },
        { "\"-9223372036854775808\"", -9223372036854775807LL - 1, 1, NULL, NULL },
        { "\"9223372036854775808\"", 9223372036854775807LL, 2, NULL, NULL },
        { "\"-9223372036854775809\"", -9223372036854775807LL - 1, 2, NULL, NULL },
        { "\"5L\"", 0, 0, "ValueError", "invalid literal for int() with base 10: '5L'" },
        { "\"0b1\"", 0, 0, "ValueError", "invalid literal for int() with base 10: '0b1'" },
        { "\"0x10\"", 0, 0, "ValueError", "invalid literal for int() with base 10: '0x10'" },
        { "\"1e5\"", 0, 0, "ValueError", "invalid literal for int() with base 10: '1e5'" },
        { "\"1 2\"", 0, 0, "ValueError", "invalid literal for int() with base 10: '1 2'" },
        { "\"+\"", 0, 0, "ValueError", "invalid literal for int() with base 10: '+'" },
        { "\"-\"", 0, 0, "ValueError", "invalid literal for int() with base 10: '-'" },
        { "\"++1\"", 0, 0, "ValueError", "invalid literal for int() with base 10: '++1'" },
        { "\"\\u00e9\"", 0, 0, "ValueError", "invalid literal for int() with base 10: '\\xe9'" },
        { "\"\\u00e9\\u00e9\\u00e9x\"", 0, 0, "ValueError", "invalid literal for int() with base 10: '\\xe9\\xe9\\xe9x'" },
        { "\"it's\"", 0, 0, "ValueError", "invalid literal for int() with base 10: \"it's\"" },
        { "\"\\u2028\"", 0, 0, "ValueError", "invalid literal for int() with base 10: ''" },
        { "\"\\u0000\"", 0, 0, "UnicodeEncodeError", "'decimal' codec can't encode character u'\\x00' in position 0: invalid decimal Unicode string" },
        { "\"\\u4e00\\u4e01x\"", 0, 0, "UnicodeEncodeError", "'decimal' codec can't encode characters in position 0-1: invalid decimal Unicode string" },
    };
    cu_exc e = { "", NULL };
    size_t i;
    long long n;
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        jv *v = J(t[i].json);
        n = -12345;
        if (t[i].type) {
            CHECK(py_int(v, &n, &e) == 0);
            CHECK_EXC(&e, t[i].type, t[i].msg);
        } else {
            int rc = py_int(v, &n, &e);
            if (rc != t[i].rc || n != t[i].want)
                fprintf(stderr, "unit.c: int(%s) = %d, %lld\n", t[i].json, rc, n);
            CHECK(rc == t[i].rc && n == t[i].want && e.type[0] == 0);
        }
        jv_unref(v);
    }
    {
        char longest[260], want[300];
        jv *v;
        longest[0] = '"';
        memset(longest + 1, 'a', 250);
        strcpy(longest + 251, "\"");
        v = J(longest);
        strcpy(want, "invalid literal for int() with base 10: '");
        memset(want + strlen(want), 'a', 200);
        strcpy(want + 41 + 200, "'");
        CHECK(py_int(v, &n, &e) == 0);
        CHECK_EXC(&e, "ValueError", want);
        jv_unref(v);
    }
}

static void test_ascii(void)
{
    static const struct { const char *json, *msg; } t[] = {
        { "\"\\u00ff\"", "'ascii' codec can't encode character u'\\xff' in position 0: ordinal not in range(128)" },
        { "\"a\\u00ffb\"", "'ascii' codec can't encode character u'\\xff' in position 1: ordinal not in range(128)" },
        { "\"a\\u00ff\\u00e9b\"", "'ascii' codec can't encode characters in position 1-2: ordinal not in range(128)" },
        { "\"\\ud83d\\ude00\"", "'ascii' codec can't encode characters in position 0-1: ordinal not in range(128)" },
        { "\"x\\ud800\"", "'ascii' codec can't encode character u'\\ud800' in position 1: ordinal not in range(128)" },
        { "\"\\u65e5\\u672c\"", "'ascii' codec can't encode characters in position 0-1: ordinal not in range(128)" },
        { "\"ab\\u00e9\\u00e9\\u00e9cd\\u00e9\"", "'ascii' codec can't encode characters in position 2-4: ordinal not in range(128)" },
        { "\"\\u0080\"", "'ascii' codec can't encode character u'\\x80' in position 0: ordinal not in range(128)" },
    };
    cu_exc e = { "", NULL };
    size_t i;
    jv *v;
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        v = J(t[i].json);
        CHECK(py_ascii_check(v, &e) == 0);
        CHECK_EXC(&e, "UnicodeEncodeError", t[i].msg);
        jv_unref(v);
    }
    v = J("\"plain \\u007f ascii\"");
    CHECK(py_ascii_check(v, &e) == 1 && e.type[0] == 0);
    jv_unref(v);
}

static void test_raise(void)
{
    cu_exc e = { "", NULL };
    cu_raise(&e, "ValueError", "empty %s", "combo");
    CHECK_EXC(&e, "ValueError", "empty combo");
    CHECK(e.type[0] == 0 && e.msg == NULL);
    cu_raise(&e, "A", "1");
    cu_raise(&e, "B", "%d", 2);
    CHECK_EXC(&e, "B", "2");
}

/* Recorded from /usr/bin/python2.7: base64.b64encode and base64.b64decode. */
static int b64_decode_is(const char *in, const char *want)
{
    size_t n = 0;
    unsigned char *got = b64_decode(in, strlen(in), &n);
    int ok = want ? got && n == strlen(want) && memcmp(got, want, n) == 0 : got == NULL;
    if (!ok) fprintf(stderr, "unit.c: b64_decode(\"%s\") is wrong\n", in);
    free(got);
    return ok;
}

static void test_b64(void)
{
    static const unsigned char bin[] = { 0xff, 0xd8, 0x00, 0x10, 0xfb, 0xef };
    CHECK_STR(b64_encode((const unsigned char *)"", 0), "");
    CHECK_STR(b64_encode((const unsigned char *)"f", 1), "Zg==");
    CHECK_STR(b64_encode((const unsigned char *)"fo", 2), "Zm8=");
    CHECK_STR(b64_encode((const unsigned char *)"foo", 3), "Zm9v");
    CHECK_STR(b64_encode((const unsigned char *)"foobar", 6), "Zm9vYmFy");
    CHECK_STR(b64_encode(bin, 6), "/9gAEPvv");
    CHECK_STR(b64_encode(bin, 5), "/9gAEPs=");
    CHECK(b64_decode_is("", ""));
    CHECK(b64_decode_is("Zg==", "f"));
    CHECK(b64_decode_is("Zg", NULL));
    CHECK(b64_decode_is("Zm8=", "fo"));
    CHECK(b64_decode_is("Zm9v", "foo"));
    CHECK(b64_decode_is("Zm9vYg==", "foob"));
    CHECK(b64_decode_is("Zm9v\nYmFy", "foobar"));
    CHECK(b64_decode_is("Z!m9v", "foo"));
    CHECK(b64_decode_is("Zg=", NULL));
    CHECK(b64_decode_is("Zg=x=", "f\x0c"));
    CHECK(b64_decode_is("Zm=9v", "foo"));
    CHECK(b64_decode_is("Z===", NULL));
    CHECK(b64_decode_is("Zm9vY", NULL));
    CHECK(b64_decode_is("Zm9vYmE=extra", "fooba"));
    CHECK(b64_decode_is("Zg==Zg==", "f"));
    CHECK(b64_decode_is("=Zg==", "f"));
    CHECK(b64_decode_is("Zh==", "f"));
    CHECK(b64_decode_is("\xffZg==", "f"));
}

int main(void)
{
    test_parse();
    test_dump();
    test_float_format();
    test_repr();
    test_types();
    test_access();
    test_unpack();
    test_float_conv();
    test_int_conv();
    test_ascii();
    test_raise();
    test_b64();
    if (failures) {
        fprintf(stderr, "unit: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("unit: %d checks passed\n", checks);
    return 0;
}
