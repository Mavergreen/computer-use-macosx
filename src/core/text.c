/* Text inside the core; see text.h. */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "text.h"

/* ---- The buffer ----------------------------------------------------------- */

void text_put(text *t, const char *s, size_t n)
{
    if (t->n + n + 1 > t->cap) {
        t->cap = (t->n + n + 1) * 2;
        t->s = realloc(t->s, t->cap);
        if (!t->s) abort();
    }
    if (n) memcpy(t->s + t->n, s, n);
    t->n += n;
    t->s[t->n] = 0;
}

void text_puts(text *t, const char *s) { text_put(t, s, strlen(s)); }

void text_vputf(text *t, const char *fmt, va_list ap)
{
    va_list again;
    int n;
    va_copy(again, ap);
    n = vsnprintf(NULL, 0, fmt, again);
    va_end(again);
    if (n < 0) return;
    text_put(t, "", 0);
    if (t->n + (size_t)n + 1 > t->cap) {
        t->cap = t->n + (size_t)n + 1;
        t->s = realloc(t->s, t->cap);
        if (!t->s) abort();
    }
    vsnprintf(t->s + t->n, (size_t)n + 1, fmt, ap);
    t->n += (size_t)n;
}

void text_putf(text *t, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    text_vputf(t, fmt, ap);
    va_end(ap);
}

/* ---- UTF-8 ---------------------------------------------------------------- */

unsigned utf8_next(const char *s, size_t n, size_t *i)
{
    const unsigned char *p = (const unsigned char *)s + *i;
    size_t left = n - *i, len, k;
    unsigned c;
    if (p[0] < 0x80) len = 1, c = p[0];
    else if ((p[0] & 0xE0) == 0xC0) len = 2, c = p[0] & 0x1F;
    else if ((p[0] & 0xF0) == 0xE0) len = 3, c = p[0] & 0x0F;
    else if ((p[0] & 0xF8) == 0xF0) len = 4, c = p[0] & 0x07;
    else len = 0, c = 0;
    if (len == 0 || len > left) {
        *i += 1;
        return 0xFFFD;
    }
    for (k = 1; k < len; k++) c = (c << 6) | (p[k] & 0x3F);
    *i += len;
    return c;
}

/* The length of the valid UTF-8 character at p (left bytes), or 0; *part
   is then how many bytes the bad sequence spans (at least 1). */
static size_t utf8_strict(const unsigned char *p, size_t left, size_t *part)
{
    unsigned char lo = 0x80, hi = 0xBF;
    size_t len, k;
    *part = 1;
    if (p[0] < 0x80) return 1;
    if (p[0] >= 0xC2 && p[0] <= 0xDF) len = 2;
    else if (p[0] >= 0xE0 && p[0] <= 0xEF) len = 3;
    else if (p[0] >= 0xF0 && p[0] <= 0xF4) len = 4;
    else return 0;
    if (p[0] == 0xE0) lo = 0xA0;
    else if (p[0] == 0xF0) lo = 0x90;
    else if (p[0] == 0xF4) hi = 0x8F;
    if (p[0] == 0xED && left >= 3 && p[1] >= 0xA0 && p[1] <= 0xBF && p[2] >= 0x80 && p[2] <= 0xBF) {
        *part = 3;   /* a lone surrogate */
        return 0;
    }
    if (p[0] == 0xED) hi = 0x9F;
    for (k = 1; k < len; k++) {
        if (k >= left || p[k] < lo || p[k] > hi) {
            *part = k;
            return 0;
        }
        lo = 0x80;
        hi = 0xBF;
    }
    return len;
}

bool utf8_valid(const char *s, size_t n)
{
    size_t i = 0, len, part;
    while (i < n) {
        len = utf8_strict((const unsigned char *)s + i, n - i, &part);
        if (!len) return false;
        i += len;
    }
    return true;
}

void utf8_clean(text *t, const char *s, size_t n)
{
    size_t i = 0, start = 0, len, part;
    text_put(t, "", 0);
    while (i < n) {
        len = utf8_strict((const unsigned char *)s + i, n - i, &part);
        if (len) {
            i += len;
            continue;
        }
        text_put(t, s + start, i - start);
        text_puts(t, "\xEF\xBF\xBD");
        i += part;
        start = i;
    }
    text_put(t, s + start, n - start);
}

size_t utf8_count(const char *s, size_t n)
{
    size_t i = 0, count = 0;
    while (i < n) {
        utf8_next(s, n, &i);
        count++;
    }
    return count;
}

size_t utf8_fit(const char *s, size_t n, size_t max)
{
    const unsigned char *p = (const unsigned char *)s;
    size_t start, len;
    if (n <= max) return n;
    if (max == 0) return 0;
    /* The last character that starts inside the first max bytes, and
       whether all of it is inside them. Only those bytes are read. */
    start = max - 1;
    while (start > 0 && (p[start] & 0xC0) == 0x80 && max - start < 4) start--;
    if (p[start] < 0x80) len = 1;
    else if ((p[start] & 0xE0) == 0xC0) len = 2;
    else if ((p[start] & 0xF0) == 0xE0) len = 3;
    else if ((p[start] & 0xF8) == 0xF0) len = 4;
    else return max;    /* not UTF-8 here; cut where asked */
    return start + len > max ? start : max;
}

void cu_error_set(cu_error *err, const char *fmt, ...)
{
    va_list ap;
    int n;
    size_t len;
    if (!err) return;
    va_start(ap, fmt);
    n = vsnprintf(err->text, sizeof err->text, fmt, ap);
    va_end(ap);
    if (n < 0) {
        err->text[0] = 0;
        return;
    }
    len = (size_t)n < sizeof err->text ? (size_t)n : sizeof err->text - 1;
    if ((size_t)n > len) err->text[utf8_fit(err->text, (size_t)n, len)] = 0;
}

/* ---- Numbers -------------------------------------------------------------- */

void text_float(text *t, double d, int digits, int exp_after, const char *inf, const char *nan)
{
    char buf[48], dig[24];
    int prec, exp10, decpt, nd = 0, i;
    const char *p;
    if (isnan(d)) {
        text_puts(t, nan);
        return;
    }
    if (isinf(d)) {
        if (d < 0) text_put(t, "-", 1);
        text_puts(t, inf);
        return;
    }
    if (digits > 0) {
        snprintf(buf, sizeof buf, "%.*e", digits - 1, d);
    } else {
        for (prec = 1; prec <= 17; prec++) {
            snprintf(buf, sizeof buf, "%.*e", prec - 1, d);
            if (strtod(buf, NULL) == d) break;
        }
    }
    p = buf;
    if (*p == '-') p++;
    for (; *p && *p != 'e' && nd < (int)sizeof dig - 1; p++)
        if (*p >= '0' && *p <= '9') dig[nd++] = *p;
    while (*p && *p != 'e') p++;
    while (nd > 1 && dig[nd - 1] == '0') nd--;
    dig[nd] = 0;
    exp10 = *p ? atoi(p + 1) : 0;
    decpt = exp10 + 1;
    if (signbit(d)) text_put(t, "-", 1);
    if (decpt <= -4 || decpt > exp_after) {
        text_put(t, dig, 1);
        if (nd > 1) {
            text_put(t, ".", 1);
            text_put(t, dig + 1, (size_t)nd - 1);
        }
        text_putf(t, "e%c%02d", exp10 < 0 ? '-' : '+', exp10 < 0 ? -exp10 : exp10);
    } else if (decpt <= 0) {
        text_put(t, "0.", 2);
        for (i = 0; i < -decpt; i++) text_put(t, "0", 1);
        text_put(t, dig, (size_t)nd);
    } else if (decpt >= nd) {
        text_put(t, dig, (size_t)nd);
        for (i = nd; i < decpt; i++) text_put(t, "0", 1);
        text_put(t, ".0", 2);
    } else {
        text_put(t, dig, (size_t)decpt);
        text_put(t, ".", 1);
        text_put(t, dig + decpt, (size_t)(nd - decpt));
    }
}

/* ---- Values --------------------------------------------------------------- */

/* A string inside a list or object: u'...', or u"..." when it holds a ' and
   no ", with a backslash before the quote and itself, \t \n \r, \xNN for
   other control characters and U+007F to U+00FF, \uNNNN up to U+FFFF and
   \UNNNNNNNN beyond. */
static void quoted(text *t, const char *s, size_t n)
{
    char quote = '\'';
    size_t i = 0;
    if (memchr(s, '\'', n) && !memchr(s, '"', n)) quote = '"';
    text_put(t, "u", 1);
    text_put(t, &quote, 1);
    while (i < n) {
        unsigned c = utf8_next(s, n, &i);
        if (c == (unsigned)quote || c == '\\') {
            char ch = (char)c;
            text_put(t, "\\", 1);
            text_put(t, &ch, 1);
        } else if (c >= 0x10000) {
            text_putf(t, "\\U%08x", c);
        } else if (c >= 0x100) {
            text_putf(t, "\\u%04x", c);
        } else if (c == '\t') {
            text_puts(t, "\\t");
        } else if (c == '\n') {
            text_puts(t, "\\n");
        } else if (c == '\r') {
            text_puts(t, "\\r");
        } else if (c < 0x20 || c >= 0x7F) {
            text_putf(t, "\\x%02x", c);
        } else {
            char ch = (char)c;
            text_put(t, &ch, 1);
        }
    }
    text_put(t, &quote, 1);
}

/* A raw number is one too big for int64, uint64 or a finite double. */
static bool raw_is_integer(const char *s) { return strpbrk(s, ".eEnNiI") == NULL; }

static void spell_real(text *t, double d, bool nested)
{
    if (nested) text_float(t, d, 0, 16, "inf", "nan");
    else text_float(t, d, 12, 11, "inf", "nan");
}

static bool spell(text *t, yyjson_val *v, int depth)
{
    bool nested = depth > 0, first = true;
    yyjson_val *item, *key;
    yyjson_arr_iter ai;
    yyjson_obj_iter oi;
    if (depth > TEXT_MAX_DEPTH) return false;
    switch (yyjson_get_type(v)) {
    case YYJSON_TYPE_NULL: text_puts(t, "None"); break;
    case YYJSON_TYPE_BOOL: text_puts(t, yyjson_get_bool(v) ? "True" : "False"); break;
    case YYJSON_TYPE_NUM:
        if (yyjson_is_uint(v)) {
            text_putf(t, "%llu", (unsigned long long)yyjson_get_uint(v));
            if (nested && yyjson_get_uint(v) > (uint64_t)INT64_MAX) text_put(t, "L", 1);
        } else if (yyjson_is_sint(v)) {
            text_putf(t, "%lld", (long long)yyjson_get_sint(v));
        } else {
            spell_real(t, yyjson_get_real(v), nested);
        }
        break;
    case YYJSON_TYPE_RAW:   /* beyond 64 bits, or beyond a finite double */
        if (raw_is_integer(yyjson_get_raw(v))) {
            text_puts(t, yyjson_get_raw(v));
            if (nested) text_put(t, "L", 1);
        } else {
            spell_real(t, strtod(yyjson_get_raw(v), NULL), nested);
        }
        break;
    case YYJSON_TYPE_STR:
        if (nested) quoted(t, yyjson_get_str(v), yyjson_get_len(v));
        else text_put(t, yyjson_get_str(v), yyjson_get_len(v));
        break;
    case YYJSON_TYPE_ARR:
        text_put(t, "[", 1);
        yyjson_arr_iter_init(v, &ai);
        while ((item = yyjson_arr_iter_next(&ai)) != NULL) {
            if (!first) text_puts(t, ", ");
            first = false;
            if (!spell(t, item, depth + 1)) return false;
        }
        text_put(t, "]", 1);
        break;
    case YYJSON_TYPE_OBJ:
        text_put(t, "{", 1);
        yyjson_obj_iter_init(v, &oi);
        while ((key = yyjson_obj_iter_next(&oi)) != NULL) {
            if (!first) text_puts(t, ", ");
            first = false;
            quoted(t, yyjson_get_str(key), yyjson_get_len(key));
            text_puts(t, ": ");
            if (!spell(t, yyjson_obj_iter_get_val(key), depth + 1)) return false;
        }
        text_put(t, "}", 1);
        break;
    default: break;
    }
    return true;
}

bool text_spell(text *t, yyjson_val *v)
{
    text_put(t, "", 0);
    return spell(t, v, 0);
}
