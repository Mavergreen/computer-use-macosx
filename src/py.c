#include "py.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { char *s; size_t n, cap; } sb;

static void sb_putn(sb *b, const char *s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        while (b->n + n + 1 > b->cap) b->cap = b->cap ? b->cap * 2 : 64;
        b->s = realloc(b->s, b->cap);
        if (!b->s) abort();
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}

static void sb_puts(sb *b, const char *s) { sb_putn(b, s, strlen(s)); }
static void sb_putc(sb *b, char c) { sb_putn(b, &c, 1); }

static char *sb_finish(sb *b)
{
    if (!b->s) sb_putn(b, "", 0);
    return b->s;
}

static char *dupstr(const char *s)
{
    sb b = { NULL, 0, 0 };
    sb_puts(&b, s);
    return sb_finish(&b);
}

void cu_exc_clear(cu_exc *e)
{
    free(e->msg);
    e->msg = NULL;
    e->type[0] = 0;
}

void cu_raise(cu_exc *e, const char *type, const char *fmt, ...)
{
    va_list ap;
    int n;
    char *msg;
    va_start(ap, fmt);
    n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) n = 0;
    msg = malloc((size_t)n + 1);
    if (!msg) abort();
    va_start(ap, fmt);
    vsnprintf(msg, (size_t)n + 1, fmt, ap);
    va_end(ap);
    cu_exc_clear(e);
    e->msg = msg;
    snprintf(e->type, sizeof e->type, "%s", type);
}

const char *py_type_name(const jv *v)
{
    switch (jv_kind_of(v)) {
    case JV_NULL: return "NoneType";
    case JV_BOOL: return "bool";
    case JV_INT: return "int";
    case JV_LONG: return "long";
    case JV_FLOAT: return "float";
    case JV_STR: return "unicode";
    case JV_ARR: return "list";
    case JV_OBJ: return "dict";
    }
    return "object";
}

int py_truthy(const jv *v)
{
    switch (jv_kind_of(v)) {
    case JV_NULL: return 0;
    case JV_BOOL: return jv_bool_val(v);
    case JV_INT: return jv_int_val(v) != 0;
    case JV_LONG: return 1;
    case JV_FLOAT: return jv_float_val(v) != 0.0;
    case JV_STR: return jv_str_len(v) != 0;
    case JV_ARR: return jv_arr_len(v) != 0;
    case JV_OBJ: return jv_obj_len(v) != 0;
    }
    return 1;
}

char *py_repr_unicode(const jv *str)
{
    const uint16_t *u = jv_str_units(str);
    size_t n = jv_str_len(str), i;
    int has_sq = 0, has_dq = 0;
    char quote, t[16];
    sb b = { NULL, 0, 0 };
    for (i = 0; i < n; i++) {
        if (u[i] == '\'') has_sq = 1;
        if (u[i] == '"') has_dq = 1;
    }
    quote = has_sq && !has_dq ? '"' : '\'';
    sb_putc(&b, 'u');
    sb_putc(&b, quote);
    for (i = 0; i < n; i++) {
        unsigned ch = u[i];
        if (ch == (unsigned)quote || ch == '\\') {
            sb_putc(&b, '\\');
            sb_putc(&b, (char)ch);
        } else if (ch >= 0xd800 && ch < 0xdc00 && i + 1 < n && u[i + 1] >= 0xdc00 && u[i + 1] <= 0xdfff) {
            unsigned long cp = ((unsigned long)(ch & 0x3ff) << 10 | (u[i + 1] & 0x3ffu)) + 0x10000;
            snprintf(t, sizeof t, "\\U%08lx", cp);
            sb_puts(&b, t);
            i++;
        } else if (ch >= 256) {
            snprintf(t, sizeof t, "\\u%04x", ch);
            sb_puts(&b, t);
        } else if (ch == '\t') {
            sb_puts(&b, "\\t");
        } else if (ch == '\n') {
            sb_puts(&b, "\\n");
        } else if (ch == '\r') {
            sb_puts(&b, "\\r");
        } else if (ch < ' ' || ch >= 0x7f) {
            snprintf(t, sizeof t, "\\x%02x", ch);
            sb_puts(&b, t);
        } else {
            sb_putc(&b, (char)ch);
        }
    }
    sb_putc(&b, quote);
    return sb_finish(&b);
}

char *py_repr_bytes(const char *s, size_t n)
{
    char quote = '\'', t[8];
    size_t i;
    sb b = { NULL, 0, 0 };
    if (memchr(s, '\'', n) && !memchr(s, '"', n)) quote = '"';
    sb_putc(&b, quote);
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == (unsigned char)quote || c == '\\') {
            sb_putc(&b, '\\');
            sb_putc(&b, (char)c);
        } else if (c == '\t') {
            sb_puts(&b, "\\t");
        } else if (c == '\n') {
            sb_puts(&b, "\\n");
        } else if (c == '\r') {
            sb_puts(&b, "\\r");
        } else if (c < ' ' || c >= 0x7f) {
            snprintf(t, sizeof t, "\\x%02x", c);
            sb_puts(&b, t);
        } else {
            sb_putc(&b, (char)c);
        }
    }
    sb_putc(&b, quote);
    return sb_finish(&b);
}

char *py_float_repr(double x) { return json_float_repr(x); }

static void repr_into(sb *b, const jv *v)
{
    char buf[32], *s;
    size_t i;
    switch (jv_kind_of(v)) {
    case JV_NULL: sb_puts(b, "None"); break;
    case JV_BOOL: sb_puts(b, jv_bool_val(v) ? "True" : "False"); break;
    case JV_INT: snprintf(buf, sizeof buf, "%lld", jv_int_val(v)); sb_puts(b, buf); break;
    case JV_LONG: sb_puts(b, jv_long_text(v)); sb_puts(b, "L"); break;
    case JV_FLOAT: s = py_float_repr(jv_float_val(v)); sb_puts(b, s); free(s); break;
    case JV_STR: s = py_repr_unicode(v); sb_puts(b, s); free(s); break;
    case JV_ARR:
        sb_puts(b, "[");
        for (i = 0; i < jv_arr_len(v); i++) {
            if (i) sb_puts(b, ", ");
            repr_into(b, jv_arr_get(v, i));
        }
        sb_puts(b, "]");
        break;
    case JV_OBJ:
        /* Python shows a dict in hash order; this is insertion order. */
        sb_puts(b, "{");
        for (i = 0; i < jv_obj_len(v); i++) {
            if (i) sb_puts(b, ", ");
            repr_into(b, jv_obj_key(v, i));
            sb_puts(b, ": ");
            repr_into(b, jv_obj_val(v, i));
        }
        sb_puts(b, "}");
        break;
    }
}

char *py_repr(const jv *v)
{
    sb b = { NULL, 0, 0 };
    repr_into(&b, v);
    return sb_finish(&b);
}

char *py_format_g(double x)
{
    char t[40];
    if (isnan(x)) return dupstr("nan");
    if (isinf(x)) return dupstr(x > 0 ? "inf" : "-inf");
    snprintf(t, sizeof t, "%g", x);
    return dupstr(t);
}

jv *py_get(const jv *obj, const char *key, jv *dflt, cu_exc *e)
{
    jv *v;
    if (jv_kind_of(obj) != JV_OBJ) {
        jv_unref(dflt);
        cu_raise(e, "AttributeError", "'%s' object has no attribute 'get'", py_type_name(obj));
        return NULL;
    }
    v = jv_obj_get(obj, key);
    if (v) {
        jv_unref(dflt);
        return jv_ref(v);
    }
    return dflt ? dflt : jv_null();
}

jv *py_getitem(const jv *obj, const char *key, cu_exc *e)
{
    jv *v;
    char *r;
    switch (jv_kind_of(obj)) {
    case JV_OBJ:
        if ((v = jv_obj_get(obj, key))) return jv_ref(v);
        r = py_repr_bytes(key, strlen(key));
        cu_raise(e, "KeyError", "%s", r);
        free(r);
        return NULL;
    case JV_ARR:
        cu_raise(e, "TypeError", "list indices must be integers, not str");
        return NULL;
    case JV_STR:
        cu_raise(e, "TypeError", "string indices must be integers");
        return NULL;
    default:
        cu_raise(e, "TypeError", "'%s' object has no attribute '__getitem__'", py_type_name(obj));
        return NULL;
    }
}

static int unpack(const jv *seq, jv **out, size_t want, cu_exc *e)
{
    size_t n, i;
    switch (jv_kind_of(seq)) {
    case JV_ARR: n = jv_arr_len(seq); break;
    case JV_STR: n = jv_str_len(seq); break;
    case JV_OBJ: n = jv_obj_len(seq); break;
    default:
        cu_raise(e, "TypeError", "'%s' object is not iterable", py_type_name(seq));
        return 0;
    }
    if (n < want) {
        cu_raise(e, "ValueError", "need more than %lu value%s to unpack",
                 (unsigned long)n, n == 1 ? "" : "s");
        return 0;
    }
    if (n > want) {
        cu_raise(e, "ValueError", "too many values to unpack");
        return 0;
    }
    for (i = 0; i < want; i++) {
        switch (jv_kind_of(seq)) {
        case JV_ARR: out[i] = jv_ref(jv_arr_get(seq, i)); break;
        case JV_STR: out[i] = jv_str_u16(jv_str_units(seq) + i, 1); break;
        default: out[i] = jv_ref(jv_obj_key(seq, i)); break;
        }
    }
    return 1;
}

int py_unpack2(const jv *seq, jv **a, jv **b, cu_exc *e)
{
    jv *out[2] = { NULL, NULL };
    if (!unpack(seq, out, 2, e)) return 0;
    *a = out[0];
    *b = out[1];
    return 1;
}

int py_unpack4(const jv *seq, jv *out[4], cu_exc *e)
{
    return unpack(seq, out, 4, e);
}

/* Unicode 5.2 whitespace (Py_UNICODE_ISSPACE) and decimal digits
   (Py_UNICODE_TODECIMAL), as Python 2.7's unicode.isspace() and int()
   report them for every BMP code unit. */
static int u_isspace(unsigned c)
{
    static const unsigned short sp[] = {
        0x0085, 0x00a0, 0x1680, 0x180e, 0x2028, 0x2029, 0x202f, 0x205f, 0x3000,
    };
    size_t i;
    if (c <= 0x20) return (c >= 0x09 && c <= 0x0d) || (c >= 0x1c && c <= 0x20);
    if (c >= 0x2000 && c <= 0x200a) return 1;
    for (i = 0; i < sizeof sp / sizeof sp[0]; i++)
        if (c == sp[i]) return 1;
    return 0;
}

static int u_todecimal(unsigned c)
{
    static const unsigned short zero[] = {
        0x0030, 0x0660, 0x06f0, 0x07c0, 0x0966, 0x09e6, 0x0a66, 0x0ae6, 0x0b66,
        0x0be6, 0x0c66, 0x0ce6, 0x0d66, 0x0e50, 0x0ed0, 0x0f20, 0x1040, 0x1090,
        0x17e0, 0x1810, 0x1946, 0x19d0, 0x1a80, 0x1a90, 0x1b50, 0x1bb0, 0x1c40,
        0x1c50, 0xa620, 0xa8d0, 0xa900, 0xa9d0, 0xaa50, 0xabf0, 0xff10,
    };
    size_t i;
    if (c == 0x19da) return 1;
    for (i = 0; i < sizeof zero / sizeof zero[0]; i++)
        if (c >= zero[i] && c <= zero[i] + 9u) return (int)(c - zero[i]);
    return -1;
}

static int decimal_encodable(unsigned c)
{
    return (c > 0 && c < 256) || u_isspace(c) || u_todecimal(c) >= 0;
}

static void raise_encode(cu_exc *e, const char *codec, const uint16_t *u, size_t start, size_t end,
                         const char *reason)
{
    if (end - start == 1) {
        char ch[16];
        if (u[start] <= 0xff) snprintf(ch, sizeof ch, "x%02x", (unsigned)u[start]);
        else snprintf(ch, sizeof ch, "u%04x", (unsigned)u[start]);
        cu_raise(e, "UnicodeEncodeError", "'%s' codec can't encode character u'\\%s' in position %lu: %s",
                 codec, ch, (unsigned long)start, reason);
    } else {
        cu_raise(e, "UnicodeEncodeError", "'%s' codec can't encode characters in position %lu-%lu: %s",
                 codec, (unsigned long)start, (unsigned long)(end - 1), reason);
    }
}

/* PyUnicode_EncodeDecimal, as float() and int() apply it to a unicode. */
static char *encode_decimal(const jv *str, cu_exc *e)
{
    const uint16_t *u = jv_str_units(str);
    size_t n = jv_str_len(str), i, end;
    char *out = malloc(n + 1);
    if (!out) abort();
    for (i = 0; i < n; i++) {
        unsigned c = u[i];
        int d;
        if (u_isspace(c)) {
            out[i] = ' ';
        } else if ((d = u_todecimal(c)) >= 0) {
            out[i] = (char)('0' + d);
        } else if (c > 0 && c < 256) {
            out[i] = (char)c;
        } else {
            for (end = i + 1; end < n && !decimal_encodable(u[end]); end++)
                ;
            raise_encode(e, "decimal", u, i, end, "invalid decimal Unicode string");
            free(out);
            return NULL;
        }
    }
    out[n] = 0;
    return out;
}

static int c_isspace(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

static int c_isdigit(char c) { return c >= '0' && c <= '9'; }

static int ci_prefix(const char *s, const char *word)
{
    for (; *word; s++, word++) {
        char c = *s;
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != *word) return 0;
    }
    return 1;
}

/* _PyOS_ascii_strtod: _Py_dg_strtod's grammar, then _Py_parse_inf_or_nan. */
static double ascii_strtod(const char *s, const char **end)
{
    const char *p = s;
    int digits = 0, neg = 0;
    char *text;
    double x;
    if (*p == '+' || *p == '-') p++;
    while (c_isdigit(*p)) { p++; digits++; }
    if (*p == '.') {
        p++;
        while (c_isdigit(*p)) { p++; digits++; }
    }
    if (digits) {
        if (*p == 'e' || *p == 'E') {
            const char *q = p + 1;
            if (*q == '+' || *q == '-') q++;
            if (c_isdigit(*q)) {
                while (c_isdigit(*q)) q++;
                p = q;
            }
        }
        text = malloc((size_t)(p - s) + 1);
        if (!text) abort();
        memcpy(text, s, (size_t)(p - s));
        text[p - s] = 0;
        x = strtod(text, NULL);
        free(text);
        *end = p;
        return x;
    }
    p = s;
    if (*p == '-') { neg = 1; p++; }
    else if (*p == '+') p++;
    if (ci_prefix(p, "inf")) {
        p += 3;
        if (ci_prefix(p, "inity")) p += 5;
        *end = p;
        return neg ? -HUGE_VAL : HUGE_VAL;
    }
    if (ci_prefix(p, "nan")) {
        *end = p + 3;
        return neg ? -NAN : NAN;
    }
    *end = s;
    return -1.0;
}

/* PyFloat_FromString on a NUL-terminated byte buffer. */
static int float_from_buffer(const char *buf, double *out, cu_exc *e)
{
    const char *s = buf, *last = buf + strlen(buf), *end;
    double x;
    while (s < last && c_isspace(*s)) s++;
    while (last - s > 1 && c_isspace(last[-1])) last--;
    x = ascii_strtod(s, &end);
    if (end == s) {
        cu_raise(e, "ValueError", "could not convert string to float: %.200s", s);
        return 0;
    }
    if (end != last) {
        cu_raise(e, "ValueError", "invalid literal for float(): %.200s", s);
        return 0;
    }
    *out = x;
    return 1;
}

int py_float_bytes(const char *s, double *out, cu_exc *e)
{
    return float_from_buffer(s, out, e);
}

int py_float(const jv *v, double *out, cu_exc *e)
{
    char *buf;
    int ok;
    double x;
    switch (jv_kind_of(v)) {
    case JV_BOOL:
    case JV_INT:
        *out = (double)jv_int_val(v);
        return 1;
    case JV_FLOAT:
        *out = jv_float_val(v);
        return 1;
    case JV_LONG:
        x = strtod(jv_long_text(v), NULL);
        if (isinf(x)) {
            cu_raise(e, "OverflowError", "long int too large to convert to float");
            return 0;
        }
        *out = x;
        return 1;
    case JV_STR:
        if (!(buf = encode_decimal(v, e))) return 0;
        ok = float_from_buffer(buf, out, e);
        free(buf);
        return ok;
    default:
        cu_raise(e, "TypeError", "float() argument must be a string or a number");
        return 0;
    }
}

static int c_isalnum(char c)
{
    return c_isdigit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

/* PyInt_FromString(s, NULL, 10), with PyOS_strtol's syntax. */
static int int_from_buffer(const char *buf, long long *out, cu_exc *e)
{
    const char *s = buf, *p;
    int neg = 0, overflow = 0;
    unsigned long long m = 0;
    while (*s && c_isspace(*s)) s++;
    p = s;
    if (*p == '+' || *p == '-') { neg = *p == '-'; p++; }
    while (*p && c_isspace(*p)) p++;
    while (c_isdigit(*p)) {
        unsigned d = (unsigned)(*p - '0');
        if (m > (18446744073709551615ULL - d) / 10) overflow = 1;
        else m = m * 10 + d;
        p++;
    }
    if (p == s || !c_isalnum(p[-1])) goto bad;
    while (*p && c_isspace(*p)) p++;
    if (*p) goto bad;
    if (!overflow && !neg && m <= 9223372036854775807ULL) {
        *out = (long long)m;
        return 1;
    }
    if (!overflow && neg && m <= 9223372036854775808ULL) {
        *out = m == 9223372036854775808ULL ? (-9223372036854775807LL - 1) : -(long long)m;
        return 1;
    }
    *out = neg ? (-9223372036854775807LL - 1) : 9223372036854775807LL;
    return 2;
bad:
    {
        size_t n = strlen(s);
        char *r = py_repr_bytes(s, n < 200 ? n : 200);
        cu_raise(e, "ValueError", "invalid literal for int() with base 10: %s", r);
        free(r);
        return 0;
    }
}

int py_int(const jv *v, long long *out, cu_exc *e)
{
    char *buf;
    int rc;
    double x;
    switch (jv_kind_of(v)) {
    case JV_BOOL:
    case JV_INT:
        *out = jv_int_val(v);
        return 1;
    case JV_LONG:
        *out = jv_long_text(v)[0] == '-' ? (-9223372036854775807LL - 1) : 9223372036854775807LL;
        return 2;
    case JV_FLOAT:
        x = jv_float_val(v);
        if (isnan(x)) {
            cu_raise(e, "ValueError", "cannot convert float NaN to integer");
            return 0;
        }
        if (isinf(x)) {
            cu_raise(e, "OverflowError", "cannot convert float infinity to integer");
            return 0;
        }
        x = trunc(x);
        if (x >= -9223372036854775808.0 && x < 9223372036854775808.0) {
            *out = (long long)x;
            return 1;
        }
        *out = x < 0 ? (-9223372036854775807LL - 1) : 9223372036854775807LL;
        return 2;
    case JV_STR:
        if (!(buf = encode_decimal(v, e))) return 0;
        rc = int_from_buffer(buf, out, e);
        free(buf);
        return rc;
    default:
        cu_raise(e, "TypeError", "int() argument must be a string or a number, not '%s'", py_type_name(v));
        return 0;
    }
}

int py_ascii_check(const jv *str, cu_exc *e)
{
    const uint16_t *u = jv_str_units(str);
    size_t n = jv_str_len(str), i, end;
    for (i = 0; i < n; i++) {
        if (u[i] >= 128) {
            for (end = i + 1; end < n && u[end] >= 128; end++)
                ;
            raise_encode(e, "ascii", u, i, end, "ordinal not in range(128)");
            return 0;
        }
    }
    return 1;
}
