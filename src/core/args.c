/* Typed reads of a tool's arguments; the rules are in args.h. */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "args.h"
#include "text.h"

yyjson_val *arg_get(yyjson_val *args, const char *name)
{
    yyjson_val *key, *val, *found = NULL;
    yyjson_obj_iter it;
    size_t n = strlen(name);
    if (!args || !yyjson_is_obj(args)) return NULL;
    yyjson_obj_iter_init(args, &it);
    while ((key = yyjson_obj_iter_next(&it)) != NULL) {
        val = yyjson_obj_iter_get_val(key);
        if (yyjson_get_len(key) == n && memcmp(yyjson_get_str(key), name, n) == 0) found = val;
    }
    return found;
}

/* ---- Numbers in text ------------------------------------------------------ */

/* The first code point of each run of ten decimal digits in the BMP. */
static const unsigned digit_zeros[] = {
    0x0030, 0x0660, 0x06F0, 0x07C0, 0x0966, 0x09E6, 0x0A66, 0x0AE6, 0x0B66, 0x0BE6,
    0x0C66, 0x0CE6, 0x0D66, 0x0E50, 0x0ED0, 0x0F20, 0x1040, 0x1090, 0x17E0, 0x1810,
    0x1946, 0x19D0, 0x1A80, 0x1A90, 0x1B50, 0x1BB0, 0x1C40, 0x1C50, 0xA620, 0xA8D0,
    0xA900, 0xA9D0, 0xAA50, 0xABF0, 0xFF10,
};

static const unsigned spaces[] = {
    0x0009, 0x000A, 0x000B, 0x000C, 0x000D, 0x001C, 0x001D, 0x001E, 0x001F, 0x0020,
    0x0085, 0x00A0, 0x1680, 0x180E, 0x2000, 0x2001, 0x2002, 0x2003, 0x2004, 0x2005,
    0x2006, 0x2007, 0x2008, 0x2009, 0x200A, 0x2028, 0x2029, 0x202F, 0x205F, 0x3000,
};

static int decimal_digit(unsigned c)
{
    size_t i;
    if (c == 0x19DA) return 1;   /* NEW TAI LUE THAM DIGIT ONE, outside its run */
    for (i = 0; i < sizeof digit_zeros / sizeof *digit_zeros; i++)
        if (c >= digit_zeros[i] && c < digit_zeros[i] + 10) return (int)(c - digit_zeros[i]);
    return -1;
}

static int is_space(unsigned c)
{
    size_t i;
    for (i = 0; i < sizeof spaces / sizeof *spaces; i++)
        if (c == spaces[i]) return 1;
    return 0;
}

/* The next code point of valid UTF-8, or 0 at the end or on a bad byte. */
static unsigned next_cp(const unsigned char **p, const unsigned char *end)
{
    const unsigned char *s = *p;
    unsigned c;
    size_t n, i;
    if (s >= end) return 0;
    if (s[0] < 0x80) n = 1, c = s[0];
    else if ((s[0] & 0xE0) == 0xC0) n = 2, c = s[0] & 0x1F;
    else if ((s[0] & 0xF0) == 0xE0) n = 3, c = s[0] & 0x0F;
    else if ((s[0] & 0xF8) == 0xF0) n = 4, c = s[0] & 0x07;
    else return 0;
    if ((size_t)(end - s) < n) return 0;
    for (i = 1; i < n; i++) c = (c << 6) | (s[i] & 0x3F);
    *p = s + n;
    return c;
}

/* A number in text, as ASCII in a new string to free: spaces become ' ' and
   digits '0'..'9'. NULL for any other character outside ASCII, or a NUL. A
   character is never shorter than the byte it becomes, so len + 1 fits. */
static char *to_ascii(const char *s, size_t len)
{
    const unsigned char *p = (const unsigned char *)s, *end = p + len;
    size_t k = 0;
    char *out = malloc(len + 1);
    bool bad = false;
    if (!out) abort();
    while (p < end && !bad) {
        unsigned c = next_cp(&p, end);
        int d;
        if (c == 0) bad = true;
        else if (is_space(c)) out[k++] = ' ';
        else if ((d = decimal_digit(c)) >= 0) out[k++] = (char)('0' + d);
        else if (c < 0x80) out[k++] = (char)c;
        else bad = true;
    }
    if (bad) {
        free(out);
        return NULL;
    }
    out[k] = 0;
    return out;
}

static const char *skip_spaces(const char *s)
{
    while (*s == ' ') s++;
    return s;
}

static bool ends_in_spaces(const char *s)
{
    return *skip_spaces(s) == 0;
}

/* A whole number: spaces, a sign, spaces, digits, spaces. */
static bool parse_int(const char *s, int64_t *out, bool *overflow)
{
    bool neg = false;
    uint64_t v = 0, limit;
    *overflow = false;
    s = skip_spaces(s);
    if (*s == '+' || *s == '-') neg = *s++ == '-';
    s = skip_spaces(s);
    if (*s < '0' || *s > '9') return false;
    limit = neg ? (uint64_t)INT64_MAX + 1 : (uint64_t)INT64_MAX;
    for (; *s >= '0' && *s <= '9'; s++) {
        unsigned d = (unsigned)(*s - '0');
        if (v > (limit - d) / 10) *overflow = true;
        else v = v * 10 + d;
    }
    if (!ends_in_spaces(s)) return false;
    if (*overflow) return false;
    *out = neg ? (int64_t)(0 - v) : (int64_t)v;
    return true;
}

static bool word(const char **s, const char *w)
{
    size_t i;
    for (i = 0; w[i]; i++) {
        char c = (*s)[i];
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != w[i]) return false;
    }
    *s += i;
    return true;
}

/* A decimal number, "inf", "infinity" or "nan", with spaces around it. */
static bool parse_float(const char *s, double *out)
{
    const char *start, *p;
    bool neg = false, digits = false;
    s = skip_spaces(s);
    start = s;
    if (*s == '+' || *s == '-') neg = *s++ == '-';
    p = s;
    if (word(&p, "infinity") || word(&p, "inf")) {
        if (!ends_in_spaces(p)) return false;
        *out = neg ? -HUGE_VAL : HUGE_VAL;
        return true;
    }
    p = s;
    if (word(&p, "nan")) {
        if (!ends_in_spaces(p)) return false;
        *out = NAN;
        return true;
    }
    while (*s >= '0' && *s <= '9') s++, digits = true;
    if (*s == '.') {
        s++;
        while (*s >= '0' && *s <= '9') s++, digits = true;
    }
    if (!digits) return false;
    if (*s == 'e' || *s == 'E') {
        s++;
        if (*s == '+' || *s == '-') s++;
        if (*s < '0' || *s > '9') return false;
        while (*s >= '0' && *s <= '9') s++;
    }
    if (!ends_in_spaces(s)) return false;
    *out = strtod(start, NULL);
    return true;
}

bool text_to_number(const char *s, size_t len, double *out)
{
    bool ok;
    char *ascii = to_ascii(s, len);
    if (!ascii) return false;
    ok = parse_float(ascii, out);
    free(ascii);
    return ok;
}

/* A raw number is one too big for int64, uint64 or a finite double. */
static bool raw_is_integer(const char *s)
{
    return strpbrk(s, ".eEnNiI") == NULL;
}

/* ---- Conversions ---------------------------------------------------------- */

bool value_to_number(yyjson_val *v, double *out)
{
    switch (yyjson_get_type(v)) {
    case YYJSON_TYPE_BOOL: *out = yyjson_get_bool(v) ? 1.0 : 0.0; return true;
    case YYJSON_TYPE_NUM: *out = yyjson_get_num(v); return true;
    case YYJSON_TYPE_RAW: {
        const char *s = yyjson_get_raw(v);
        if (!parse_float(s, out)) return false;
        /* A whole number too big for a double is an error, not infinity. */
        return !(raw_is_integer(s) && isinf(*out));
    }
    case YYJSON_TYPE_STR: return text_to_number(yyjson_get_str(v), yyjson_get_len(v), out);
    default: return false;
    }
}

typedef enum { INT_OK, INT_NOT_INTEGER, INT_TOO_BIG } int_status;

static int_status double_to_int(double d, int64_t *out)
{
    if (isnan(d)) return INT_NOT_INTEGER;
    d = trunc(d);
    if (!(d >= -9223372036854775808.0 && d < 9223372036854775808.0)) return INT_TOO_BIG;
    *out = (int64_t)d;
    return INT_OK;
}

static int_status to_int(yyjson_val *v, int64_t *out)
{
    bool overflow;
    char *ascii;
    int_status status;
    switch (yyjson_get_type(v)) {
    case YYJSON_TYPE_BOOL:
        *out = yyjson_get_bool(v) ? 1 : 0;
        return INT_OK;
    case YYJSON_TYPE_NUM:
        if (yyjson_is_sint(v)) {
            *out = yyjson_get_sint(v);
            return INT_OK;
        }
        if (yyjson_is_uint(v)) {
            if (yyjson_get_uint(v) > (uint64_t)INT64_MAX) return INT_TOO_BIG;
            *out = (int64_t)yyjson_get_uint(v);
            return INT_OK;
        }
        return double_to_int(yyjson_get_real(v), out);
    case YYJSON_TYPE_RAW:   /* beyond int64, uint64 or a finite double */
        return raw_is_integer(yyjson_get_raw(v)) || isinf(strtod(yyjson_get_raw(v), NULL))
               ? INT_TOO_BIG : INT_NOT_INTEGER;
    case YYJSON_TYPE_STR:
        ascii = to_ascii(yyjson_get_str(v), yyjson_get_len(v));
        if (!ascii) return INT_NOT_INTEGER;
        if (parse_int(ascii, out, &overflow)) status = INT_OK;
        else status = overflow ? INT_TOO_BIG : INT_NOT_INTEGER;
        free(ascii);
        return status;
    default:
        return INT_NOT_INTEGER;
    }
}

bool value_to_int(yyjson_val *v, int64_t *out)
{
    return to_int(v, out) == INT_OK;
}

bool value_truthy(yyjson_val *v)
{
    switch (yyjson_get_type(v)) {
    case YYJSON_TYPE_NULL: return false;
    case YYJSON_TYPE_BOOL: return yyjson_get_bool(v);
    case YYJSON_TYPE_NUM: return yyjson_get_num(v) != 0.0;
    case YYJSON_TYPE_RAW: return true;
    case YYJSON_TYPE_STR: return yyjson_get_len(v) != 0;
    case YYJSON_TYPE_ARR: return yyjson_arr_size(v) != 0;
    case YYJSON_TYPE_OBJ: return yyjson_obj_size(v) != 0;
    default: return false;
    }
}

/* ---- The helpers ---------------------------------------------------------- */

/* The value as the client wrote it, for a message, shortened to fit. */
static void shown(yyjson_val *v, char *buf, size_t cap)
{
    size_t len = 0, k;
    char *text = yyjson_val_write(v, YYJSON_WRITE_ALLOW_INF_AND_NAN, &len);
    if (!text) {
        buf[0] = 0;
        return;
    }
    k = len < cap ? len : utf8_fit(text, len, cap - 4);
    memcpy(buf, text, k);
    strcpy(buf + k, k < len ? "..." : "");
    free(text);
}

static arg_result absent(const char *name, cu_error *err)
{
    cu_error_set(err, "%s is required", name);
    return ARG_ABSENT;
}

static arg_result bad(yyjson_val *v, const char *name, const char *what, cu_error *err)
{
    char got[64];
    shown(v, got, sizeof got);
    cu_error_set(err, "%s must be %s, not %s", name, what, got);
    return ARG_BAD;
}

arg_result arg_int(yyjson_val *args, const char *name, int64_t *out, cu_error *err)
{
    yyjson_val *v = arg_get(args, name);
    if (!v) return absent(name, err);
    switch (to_int(v, out)) {
    case INT_OK: return ARG_OK;
    case INT_TOO_BIG: return bad(v, name, "an integer that fits in 64 bits", err);
    default: return bad(v, name, "an integer", err);
    }
}

arg_result arg_number(yyjson_val *args, const char *name, double *out, cu_error *err)
{
    yyjson_val *v = arg_get(args, name);
    if (!v) return absent(name, err);
    if (value_to_number(v, out)) return ARG_OK;
    return bad(v, name, "a number", err);
}

arg_result arg_string(yyjson_val *args, const char *name, const char **out, size_t *len, cu_error *err)
{
    yyjson_val *v = arg_get(args, name);
    if (!v) return absent(name, err);
    if (!yyjson_is_str(v)) return bad(v, name, "a string", err);
    *out = yyjson_get_str(v);
    *len = yyjson_get_len(v);
    return ARG_OK;
}

arg_result arg_bool(yyjson_val *args, const char *name, bool *out, cu_error *err)
{
    yyjson_val *v = arg_get(args, name);
    if (!v) return absent(name, err);
    *out = value_truthy(v);
    return ARG_OK;
}

arg_result arg_point(yyjson_val *args, const char *name, double out[2], cu_error *err)
{
    yyjson_val *v = arg_get(args, name);
    if (!v) return absent(name, err);
    if (!yyjson_is_arr(v) || yyjson_arr_size(v) != 2 ||
        !value_to_number(yyjson_arr_get(v, 0), &out[0]) || !isfinite(out[0]) ||
        !value_to_number(yyjson_arr_get(v, 1), &out[1]) || !isfinite(out[1]))
        return bad(v, name, "[x, y], two numbers", err);
    return ARG_OK;
}

arg_result arg_text(yyjson_val *args, const char *name, char **out, size_t *len, cu_error *err)
{
    yyjson_val *v = arg_get(args, name);
    text t = { NULL, 0, 0 };
    if (!v) return absent(name, err);
    if (!text_spell(&t, v)) {
        free(t.s);
        cu_error_set(err, "%s is nested more than %d levels deep", name, TEXT_MAX_DEPTH);
        return ARG_BAD;
    }
    *out = t.s;
    *len = t.n;
    return ARG_OK;
}
