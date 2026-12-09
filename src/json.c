#include "json.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define JSON_MAX_DEPTH 512

typedef struct { char *s; size_t n, cap; } jv_sb;

struct jv {
    jv_kind kind;
    long refs;
    union {
        int b;
        long long i;
        double f;
        char *lng;
        struct { uint16_t *u; size_t n; } s;
        struct { jv **items; size_t n, cap; } a;
        struct { jv **keys; jv **vals; size_t n, cap; size_t *idx; size_t hcap; } o;
    } u;
};

static void *jv_xmalloc(size_t n)
{
    void *p = malloc(n ? n : 1);
    if (!p) abort();
    return p;
}

static void *jv_xrealloc(void *p, size_t n)
{
    p = realloc(p, n ? n : 1);
    if (!p) abort();
    return p;
}

static jv *jv_new(jv_kind k)
{
    jv *v = jv_xmalloc(sizeof *v);
    memset(v, 0, sizeof *v);
    v->kind = k;
    v->refs = 1;
    return v;
}

jv *jv_null(void) { return jv_new(JV_NULL); }

jv *jv_bool(int b)
{
    jv *v = jv_new(JV_BOOL);
    v->u.b = b ? 1 : 0;
    return v;
}

jv *jv_int(long long i)
{
    jv *v = jv_new(JV_INT);
    v->u.i = i;
    return v;
}

jv *jv_long(const char *decimal)
{
    jv *v = jv_new(JV_LONG);
    size_t n = strlen(decimal);
    v->u.lng = jv_xmalloc(n + 1);
    memcpy(v->u.lng, decimal, n + 1);
    return v;
}

jv *jv_float(double f)
{
    jv *v = jv_new(JV_FLOAT);
    v->u.f = f;
    return v;
}

jv *jv_str_u16(const uint16_t *u, size_t n)
{
    jv *v = jv_new(JV_STR);
    v->u.s.u = jv_xmalloc(n * sizeof(uint16_t));
    if (n) memcpy(v->u.s.u, u, n * sizeof(uint16_t));
    v->u.s.n = n;
    return v;
}

static jv *jv_str_take(uint16_t *u, size_t n)
{
    jv *v = jv_new(JV_STR);
    v->u.s.u = u;
    v->u.s.n = n;
    return v;
}

/* Python 2.7's UTF-8 decoder: encoded surrogates are accepted, overlong
   forms and code points above U+10FFFF are not. Four-byte sequences become
   surrogate pairs, as on a narrow build. */
static size_t utf8_seq(const unsigned char *p, size_t avail, uint32_t *cp)
{
    unsigned c = p[0];
    if (c < 0x80) { *cp = c; return 1; }
    if (c >= 0xc2 && c <= 0xdf) {
        if (avail < 2 || (p[1] & 0xc0) != 0x80) return 0;
        *cp = ((c & 0x1fu) << 6) | (p[1] & 0x3fu);
        return 2;
    }
    if (c >= 0xe0 && c <= 0xef) {
        unsigned lo = c == 0xe0 ? 0xa0 : 0x80;
        if (avail < 3 || p[1] < lo || p[1] > 0xbf || (p[2] & 0xc0) != 0x80) return 0;
        *cp = ((c & 0x0fu) << 12) | ((p[1] & 0x3fu) << 6) | (p[2] & 0x3fu);
        return 3;
    }
    if (c >= 0xf0 && c <= 0xf4) {
        unsigned lo = c == 0xf0 ? 0x90 : 0x80, hi = c == 0xf4 ? 0x8f : 0xbf;
        if (avail < 4 || p[1] < lo || p[1] > hi || (p[2] & 0xc0) != 0x80 || (p[3] & 0xc0) != 0x80)
            return 0;
        *cp = ((c & 0x07u) << 18) | ((p[1] & 0x3fu) << 12) | ((p[2] & 0x3fu) << 6) | (p[3] & 0x3fu);
        return 4;
    }
    return 0;
}

typedef struct { uint16_t *u; size_t n, cap; } u16buf;

static void u16_push(u16buf *b, uint16_t c)
{
    if (b->n == b->cap) {
        b->cap = b->cap ? b->cap * 2 : 16;
        b->u = jv_xrealloc(b->u, b->cap * sizeof(uint16_t));
    }
    b->u[b->n++] = c;
}

static void u16_push_cp(u16buf *b, uint32_t cp)
{
    if (cp >= 0x10000) {
        cp -= 0x10000;
        u16_push(b, (uint16_t)(0xd800 + (cp >> 10)));
        u16_push(b, (uint16_t)(0xdc00 + (cp & 0x3ff)));
    } else {
        u16_push(b, (uint16_t)cp);
    }
}

static int jv_utf8_to_u16(const char *s, size_t n, uint16_t **out, size_t *outn)
{
    u16buf b = { NULL, 0, 0 };
    const unsigned char *p = (const unsigned char *)s;
    size_t i = 0;
    while (i < n) {
        uint32_t cp;
        size_t k = utf8_seq(p + i, n - i, &cp);
        if (!k) { free(b.u); return 0; }
        u16_push_cp(&b, cp);
        i += k;
    }
    *out = b.u;
    *outn = b.n;
    return 1;
}

jv *jv_str_utf8(const char *s)
{
    uint16_t *u;
    size_t n;
    if (!jv_utf8_to_u16(s, strlen(s), &u, &n)) return NULL;
    return jv_str_take(u, n);
}

jv *jv_arr(void) { return jv_new(JV_ARR); }

void jv_arr_push(jv *a, jv *v)
{
    if (a->u.a.n == a->u.a.cap) {
        a->u.a.cap = a->u.a.cap ? a->u.a.cap * 2 : 8;
        a->u.a.items = jv_xrealloc(a->u.a.items, a->u.a.cap * sizeof(jv *));
    }
    a->u.a.items[a->u.a.n++] = v;
}

jv *jv_obj(void) { return jv_new(JV_OBJ); }

static size_t hash_units(const uint16_t *u, size_t n)
{
    size_t h = 2166136261u, i;
    for (i = 0; i < n; i++) h = (h ^ u[i]) * 16777619u;
    return h;
}

static int units_eq(const jv *k, const uint16_t *u, size_t n)
{
    return k->u.s.n == n && (n == 0 || memcmp(k->u.s.u, u, n * sizeof(uint16_t)) == 0);
}

static void obj_index_add(jv *o, size_t i)
{
    const jv *k = o->u.o.keys[i];
    size_t m = o->u.o.hcap - 1, h = hash_units(k->u.s.u, k->u.s.n) & m;
    while (o->u.o.idx[h]) h = (h + 1) & m;
    o->u.o.idx[h] = i + 1;
}

static void obj_reindex(jv *o)
{
    size_t i;
    o->u.o.hcap = 16;
    while (o->u.o.hcap < o->u.o.n * 2) o->u.o.hcap *= 2;
    free(o->u.o.idx);
    o->u.o.idx = jv_xmalloc(o->u.o.hcap * sizeof(size_t));
    memset(o->u.o.idx, 0, o->u.o.hcap * sizeof(size_t));
    for (i = 0; i < o->u.o.n; i++) obj_index_add(o, i);
}

static long obj_find(const jv *o, const uint16_t *u, size_t n)
{
    size_t i;
    if (o->u.o.idx) {
        size_t m = o->u.o.hcap - 1, h = hash_units(u, n) & m;
        while (o->u.o.idx[h]) {
            i = o->u.o.idx[h] - 1;
            if (units_eq(o->u.o.keys[i], u, n)) return (long)i;
            h = (h + 1) & m;
        }
        return -1;
    }
    for (i = 0; i < o->u.o.n; i++)
        if (units_eq(o->u.o.keys[i], u, n)) return (long)i;
    return -1;
}

void jv_obj_set_jv(jv *o, jv *key, jv *val)
{
    long at = obj_find(o, key->u.s.u, key->u.s.n);
    if (at >= 0) {
        jv_unref(o->u.o.vals[at]);
        o->u.o.vals[at] = val;
        jv_unref(key);
        return;
    }
    if (o->u.o.n == o->u.o.cap) {
        o->u.o.cap = o->u.o.cap ? o->u.o.cap * 2 : 8;
        o->u.o.keys = jv_xrealloc(o->u.o.keys, o->u.o.cap * sizeof(jv *));
        o->u.o.vals = jv_xrealloc(o->u.o.vals, o->u.o.cap * sizeof(jv *));
    }
    o->u.o.keys[o->u.o.n] = key;
    o->u.o.vals[o->u.o.n] = val;
    o->u.o.n++;
    if (o->u.o.n >= 8) {
        if (!o->u.o.idx || o->u.o.hcap < o->u.o.n * 2) obj_reindex(o);
        else obj_index_add(o, o->u.o.n - 1);
    }
}

void jv_obj_set(jv *o, const char *key, jv *val)
{
    jv *k = jv_str_utf8(key);
    if (!k) abort();
    jv_obj_set_jv(o, k, val);
}

jv *jv_ref(jv *v)
{
    if (v) v->refs++;
    return v;
}

void jv_unref(jv *v)
{
    size_t i;
    if (!v || --v->refs > 0) return;
    switch (v->kind) {
    case JV_LONG: free(v->u.lng); break;
    case JV_STR: free(v->u.s.u); break;
    case JV_ARR:
        for (i = 0; i < v->u.a.n; i++) jv_unref(v->u.a.items[i]);
        free(v->u.a.items);
        break;
    case JV_OBJ:
        for (i = 0; i < v->u.o.n; i++) {
            jv_unref(v->u.o.keys[i]);
            jv_unref(v->u.o.vals[i]);
        }
        free(v->u.o.keys);
        free(v->u.o.vals);
        free(v->u.o.idx);
        break;
    default: break;
    }
    free(v);
}

jv_kind jv_kind_of(const jv *v) { return v->kind; }
int jv_bool_val(const jv *v) { return v->kind == JV_BOOL ? v->u.b : 0; }
long long jv_int_val(const jv *v) { return v->kind == JV_INT ? v->u.i : v->kind == JV_BOOL ? v->u.b : 0; }
double jv_float_val(const jv *v) { return v->kind == JV_FLOAT ? v->u.f : 0.0; }
const char *jv_long_text(const jv *v) { return v->kind == JV_LONG ? v->u.lng : NULL; }
const uint16_t *jv_str_units(const jv *v) { return v->kind == JV_STR ? v->u.s.u : NULL; }
size_t jv_str_len(const jv *v) { return v->kind == JV_STR ? v->u.s.n : 0; }
size_t jv_arr_len(const jv *v) { return v->kind == JV_ARR ? v->u.a.n : 0; }
jv *jv_arr_get(const jv *v, size_t i) { return v->kind == JV_ARR && i < v->u.a.n ? v->u.a.items[i] : NULL; }
size_t jv_obj_len(const jv *v) { return v->kind == JV_OBJ ? v->u.o.n : 0; }
jv *jv_obj_key(const jv *v, size_t i) { return v->kind == JV_OBJ && i < v->u.o.n ? v->u.o.keys[i] : NULL; }
jv *jv_obj_val(const jv *v, size_t i) { return v->kind == JV_OBJ && i < v->u.o.n ? v->u.o.vals[i] : NULL; }

int jv_str_eq(const jv *v, const char *utf8)
{
    uint16_t *u;
    size_t n;
    int eq;
    if (!v || v->kind != JV_STR || !jv_utf8_to_u16(utf8, strlen(utf8), &u, &n)) return 0;
    eq = units_eq(v, u, n);
    free(u);
    return eq;
}

jv *jv_obj_get(const jv *o, const char *key)
{
    uint16_t *u;
    size_t n;
    long at;
    if (!o || o->kind != JV_OBJ || !jv_utf8_to_u16(key, strlen(key), &u, &n)) return NULL;
    at = obj_find(o, u, n);
    free(u);
    return at >= 0 ? o->u.o.vals[at] : NULL;
}

/* ---- parser ---- */

typedef struct { const unsigned char *p, *end; int depth; } ps;

static void skip_ws(ps *s)
{
    while (s->p < s->end && (*s->p == ' ' || *s->p == '\t' || *s->p == '\n' || *s->p == '\r'))
        s->p++;
}

static int lit(ps *s, const char *word)
{
    size_t n = strlen(word);
    if ((size_t)(s->end - s->p) < n || memcmp(s->p, word, n) != 0) return 0;
    s->p += n;
    return 1;
}

static int hexval(unsigned c)
{
    if (c >= '0' && c <= '9') return (int)(c - '0');
    if (c >= 'a' && c <= 'f') return (int)(c - 'a' + 10);
    if (c >= 'A' && c <= 'F') return (int)(c - 'A' + 10);
    return -1;
}

static jv *parse_string(ps *s)
{
    u16buf b = { NULL, 0, 0 };
    s->p++;
    for (;;) {
        unsigned c;
        if (s->p >= s->end) goto fail;
        c = *s->p;
        if (c == '"') { s->p++; break; }
        if (c < 0x20) goto fail;
        if (c == '\\') {
            if (s->p + 1 >= s->end) goto fail;
            c = s->p[1];
            s->p += 2;
            switch (c) {
            case '"': u16_push(&b, '"'); break;
            case '\\': u16_push(&b, '\\'); break;
            case '/': u16_push(&b, '/'); break;
            case 'b': u16_push(&b, '\b'); break;
            case 'f': u16_push(&b, '\f'); break;
            case 'n': u16_push(&b, '\n'); break;
            case 'r': u16_push(&b, '\r'); break;
            case 't': u16_push(&b, '\t'); break;
            case 'u': {
                int k, h;
                unsigned v = 0;
                if (s->end - s->p < 4) goto fail;
                for (k = 0; k < 4; k++) {
                    if ((h = hexval(s->p[k])) < 0) goto fail;
                    v = v * 16 + (unsigned)h;
                }
                s->p += 4;
                u16_push(&b, (uint16_t)v);
                break;
            }
            default: goto fail;
            }
            continue;
        }
        if (c < 0x80) {
            u16_push(&b, (uint16_t)c);
            s->p++;
        } else {
            uint32_t cp;
            size_t k = utf8_seq(s->p, (size_t)(s->end - s->p), &cp);
            if (!k) goto fail;
            u16_push_cp(&b, cp);
            s->p += k;
        }
    }
    return jv_str_take(b.u, b.n);
fail:
    free(b.u);
    return NULL;
}

static int is_digit(const ps *s, const unsigned char *q)
{
    return q < s->end && *q >= '0' && *q <= '9';
}

static jv *parse_number(ps *s)
{
    const unsigned char *start = s->p, *q = s->p;
    int is_float = 0;
    size_t n;
    char *text;
    jv *v;
    if (*q == '-') q++;
    if (is_digit(s, q) && *q != '0') {
        while (is_digit(s, q)) q++;
    } else if (is_digit(s, q)) {
        q++;
    } else {
        return NULL;
    }
    if (q < s->end && *q == '.' && is_digit(s, q + 1)) {
        is_float = 1;
        q += 2;
        while (is_digit(s, q)) q++;
    }
    if (q < s->end && (*q == 'e' || *q == 'E')) {
        const unsigned char *e = q + 1;
        if (e < s->end && (*e == '+' || *e == '-')) e++;
        if (is_digit(s, e)) {
            while (is_digit(s, e)) e++;
            is_float = 1;
            q = e;
        }
    }
    n = (size_t)(q - start);
    text = jv_xmalloc(n + 1);
    memcpy(text, start, n);
    text[n] = 0;
    s->p = q;
    if (is_float) {
        v = jv_float(strtod(text, NULL));
    } else {
        const char *d = text[0] == '-' ? text + 1 : text;
        const char *lim = text[0] == '-' ? "9223372036854775808" : "9223372036854775807";
        size_t nd = strlen(d);
        if (nd < 19 || (nd == 19 && strcmp(d, lim) <= 0)) {
            unsigned long long m = 0;
            size_t k;
            for (k = 0; k < nd; k++) m = m * 10 + (unsigned)(d[k] - '0');
            if (text[0] == '-')
                v = jv_int(m == 9223372036854775808ULL ? (-9223372036854775807LL - 1) : -(long long)m);
            else
                v = jv_int((long long)m);
        } else {
            v = jv_long(text);
        }
    }
    free(text);
    return v;
}

static jv *parse_value(ps *s);

static jv *parse_array(ps *s)
{
    jv *a, *v;
    if (++s->depth > JSON_MAX_DEPTH) return NULL;
    a = jv_arr();
    s->p++;
    skip_ws(s);
    if (s->p < s->end && *s->p == ']') { s->p++; s->depth--; return a; }
    for (;;) {
        if (!(v = parse_value(s))) goto fail;
        jv_arr_push(a, v);
        skip_ws(s);
        if (s->p >= s->end) goto fail;
        if (*s->p == ']') { s->p++; break; }
        if (*s->p != ',') goto fail;
        s->p++;
        skip_ws(s);
    }
    s->depth--;
    return a;
fail:
    jv_unref(a);
    return NULL;
}

static jv *parse_object(ps *s)
{
    jv *o, *k, *v;
    if (++s->depth > JSON_MAX_DEPTH) return NULL;
    o = jv_obj();
    s->p++;
    skip_ws(s);
    if (s->p < s->end && *s->p == '}') { s->p++; s->depth--; return o; }
    for (;;) {
        if (s->p >= s->end || *s->p != '"' || !(k = parse_string(s))) goto fail;
        skip_ws(s);
        if (s->p >= s->end || *s->p != ':') { jv_unref(k); goto fail; }
        s->p++;
        skip_ws(s);
        if (!(v = parse_value(s))) { jv_unref(k); goto fail; }
        jv_obj_set_jv(o, k, v);
        skip_ws(s);
        if (s->p >= s->end) goto fail;
        if (*s->p == '}') { s->p++; break; }
        if (*s->p != ',') goto fail;
        s->p++;
        skip_ws(s);
    }
    s->depth--;
    return o;
fail:
    jv_unref(o);
    return NULL;
}

static jv *parse_value(ps *s)
{
    if (s->p >= s->end) return NULL;
    switch (*s->p) {
    case '"': return parse_string(s);
    case '{': return parse_object(s);
    case '[': return parse_array(s);
    case 'n': return lit(s, "null") ? jv_null() : NULL;
    case 't': return lit(s, "true") ? jv_bool(1) : NULL;
    case 'f': return lit(s, "false") ? jv_bool(0) : NULL;
    case 'N': return lit(s, "NaN") ? jv_float(NAN) : NULL;
    case 'I': return lit(s, "Infinity") ? jv_float(HUGE_VAL) : NULL;
    case '-':
        if (s->p + 1 < s->end && s->p[1] == 'I')
            return lit(s, "-Infinity") ? jv_float(-HUGE_VAL) : NULL;
        return parse_number(s);
    default:
        return parse_number(s);
    }
}

jv *json_parse(const char *bytes, size_t n)
{
    ps s;
    jv *v;
    s.p = (const unsigned char *)bytes;
    s.end = s.p + n;
    s.depth = 0;
    skip_ws(&s);
    if (!(v = parse_value(&s))) return NULL;
    skip_ws(&s);
    if (s.p != s.end) { jv_unref(v); return NULL; }
    return v;
}

/* ---- output ---- */

static void jv_sb_putn(jv_sb *b, const char *s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        while (b->n + n + 1 > b->cap) b->cap = b->cap ? b->cap * 2 : 64;
        b->s = jv_xrealloc(b->s, b->cap);
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}

static void jv_sb_puts(jv_sb *b, const char *s) { jv_sb_putn(b, s, strlen(s)); }

static void jv_sb_putc(jv_sb *b, char c) { jv_sb_putn(b, &c, 1); }

static char *jv_sb_finish(jv_sb *b, size_t *len)
{
    if (!b->s) jv_sb_putn(b, "", 0);
    if (len) *len = b->n;
    return b->s;
}

static void put_utf8_cp(jv_sb *b, uint32_t cp)
{
    char t[4];
    if (cp < 0x80) {
        t[0] = (char)cp;
        jv_sb_putn(b, t, 1);
    } else if (cp < 0x800) {
        t[0] = (char)(0xc0 | (cp >> 6));
        t[1] = (char)(0x80 | (cp & 0x3f));
        jv_sb_putn(b, t, 2);
    } else if (cp < 0x10000) {
        t[0] = (char)(0xe0 | (cp >> 12));
        t[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
        t[2] = (char)(0x80 | (cp & 0x3f));
        jv_sb_putn(b, t, 3);
    } else {
        t[0] = (char)(0xf0 | (cp >> 18));
        t[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
        t[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
        t[3] = (char)(0x80 | (cp & 0x3f));
        jv_sb_putn(b, t, 4);
    }
}

static void put_utf8_units(jv_sb *b, const uint16_t *u, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        uint32_t c = u[i];
        if (c >= 0xd800 && c <= 0xdbff && i + 1 < n && u[i + 1] >= 0xdc00 && u[i + 1] <= 0xdfff) {
            c = (((c - 0xd800) << 10) | (uint32_t)(u[i + 1] - 0xdc00)) + 0x10000;
            i++;
        }
        put_utf8_cp(b, c);
    }
}

char *jv_str_to_utf8_n(const jv *v, size_t *len)
{
    jv_sb b = { NULL, 0, 0 };
    put_utf8_units(&b, v->u.s.u, v->u.s.n);
    return jv_sb_finish(&b, len);
}

char *jv_str_to_utf8(const jv *v) { return jv_str_to_utf8_n(v, NULL); }

static void put_json_string(jv_sb *b, const jv *v, int ascii)
{
    static const char hex[] = "0123456789abcdef";
    size_t i, run = 0;
    const uint16_t *u = v->u.s.u;
    jv_sb_putc(b, '"');
    for (i = 0; i < v->u.s.n; i++) {
        unsigned c = u[i];
        const char *esc = NULL;
        char t[7];
        switch (c) {
        case '"': esc = "\\\""; break;
        case '\\': esc = "\\\\"; break;
        case '\n': esc = "\\n"; break;
        case '\r': esc = "\\r"; break;
        case '\t': esc = "\\t"; break;
        case '\b': esc = "\\b"; break;
        case '\f': esc = "\\f"; break;
        default: break;
        }
        if (!esc && (c < 0x20 || (ascii && c > 0x7e))) {
            t[0] = '\\';
            t[1] = 'u';
            t[2] = hex[(c >> 12) & 15];
            t[3] = hex[(c >> 8) & 15];
            t[4] = hex[(c >> 4) & 15];
            t[5] = hex[c & 15];
            t[6] = 0;
            esc = t;
        }
        if (esc) {
            put_utf8_units(b, u + run, i - run);
            jv_sb_puts(b, esc);
            run = i + 1;
        }
    }
    put_utf8_units(b, u + run, v->u.s.n - run);
    jv_sb_putc(b, '"');
}

/* Adds one unit in the last mantissa digit of "%e" output, away from zero.
   At a power of two the round-trip interval is wider above than below, so
   the nearest N-digit string can fail while the next one up succeeds; that
   one is then the shortest, as David Gay's mode 0 finds it. */
static int bump_mantissa(char *buf)
{
    char *e = strchr(buf, 'e'), tail[16];
    size_t first = buf[0] == '-' ? 1 : 0, i;
    if (!e) return 0;
    for (i = (size_t)(e - buf); i-- > first;) {
        if (buf[i] == '.') continue;
        if (buf[i] != '9') { buf[i]++; return 1; }
        buf[i] = '0';
    }
    buf[first] = '1';
    snprintf(tail, sizeof tail, "e%+03d", atoi(e + 1) + 1);
    strcpy(e, tail);
    return 1;
}

/* Python 2.7's float repr: the shortest digit string that round-trips,
   then fixed notation when -4 < decpt <= 16, else exponent notation. */
char *json_float_repr(double f)
{
    char buf[40], digits[20], exp[16];
    const char *p;
    int prec, nd = 0, e, decpt, neg, k;
    jv_sb b = { NULL, 0, 0 };
    if (isnan(f)) { jv_sb_puts(&b, "nan"); return jv_sb_finish(&b, NULL); }
    if (isinf(f)) { jv_sb_puts(&b, f > 0 ? "inf" : "-inf"); return jv_sb_finish(&b, NULL); }
    if (f == 0) { jv_sb_puts(&b, signbit(f) ? "-0.0" : "0.0"); return jv_sb_finish(&b, NULL); }
    for (prec = 1; prec <= 17; prec++) {
        snprintf(buf, sizeof buf, "%.*e", prec - 1, f);
        if (strtod(buf, NULL) == f) break;
        if (bump_mantissa(buf) && strtod(buf, NULL) == f) break;
    }
    p = buf;
    neg = *p == '-';
    if (neg) p++;
    for (; *p && *p != 'e'; p++)
        if (*p >= '0' && *p <= '9') digits[nd++] = *p;
    while (nd > 1 && digits[nd - 1] == '0') nd--;
    e = atoi(p + 1);
    decpt = e + 1;
    if (neg) jv_sb_putc(&b, '-');
    if (decpt > -4 && decpt <= 16) {
        if (decpt <= 0) {
            jv_sb_puts(&b, "0.");
            for (k = 0; k < -decpt; k++) jv_sb_putc(&b, '0');
            jv_sb_putn(&b, digits, (size_t)nd);
        } else if (decpt >= nd) {
            jv_sb_putn(&b, digits, (size_t)nd);
            for (k = nd; k < decpt; k++) jv_sb_putc(&b, '0');
            jv_sb_puts(&b, ".0");
        } else {
            jv_sb_putn(&b, digits, (size_t)decpt);
            jv_sb_putc(&b, '.');
            jv_sb_putn(&b, digits + decpt, (size_t)(nd - decpt));
        }
    } else {
        jv_sb_putc(&b, digits[0]);
        if (nd > 1) {
            jv_sb_putc(&b, '.');
            jv_sb_putn(&b, digits + 1, (size_t)(nd - 1));
        }
        snprintf(exp, sizeof exp, "e%c%02d", e < 0 ? '-' : '+', e < 0 ? -e : e);
        jv_sb_puts(&b, exp);
    }
    return jv_sb_finish(&b, NULL);
}

static void jv_put_float(jv_sb *b, double f)
{
    char *r;
    if (isnan(f)) { jv_sb_puts(b, "NaN"); return; }
    if (isinf(f)) { jv_sb_puts(b, f > 0 ? "Infinity" : "-Infinity"); return; }
    r = json_float_repr(f);
    jv_sb_puts(b, r);
    free(r);
}

static void newline(jv_sb *b, int indent, int level)
{
    int i;
    jv_sb_putc(b, '\n');
    for (i = 0; i < indent * level; i++) jv_sb_putc(b, ' ');
}

static void dump(jv_sb *b, const jv *v, int py, int indent, int level)
{
    const char *item_sep = py ? ", " : ",", *key_sep = py ? ": " : ":";
    char t[32];
    size_t i;
    switch (v->kind) {
    case JV_NULL: jv_sb_puts(b, "null"); break;
    case JV_BOOL: jv_sb_puts(b, v->u.b ? "true" : "false"); break;
    case JV_INT:
        snprintf(t, sizeof t, "%lld", v->u.i);
        jv_sb_puts(b, t);
        break;
    case JV_LONG: jv_sb_puts(b, v->u.lng); break;
    case JV_FLOAT: jv_put_float(b, v->u.f); break;
    case JV_STR: put_json_string(b, v, py); break;
    case JV_ARR:
        if (!v->u.a.n) { jv_sb_puts(b, "[]"); break; }
        jv_sb_putc(b, '[');
        if (indent) newline(b, indent, level + 1);
        for (i = 0; i < v->u.a.n; i++) {
            if (i) {
                jv_sb_puts(b, item_sep);
                if (indent) newline(b, indent, level + 1);
            }
            dump(b, v->u.a.items[i], py, indent, level + 1);
        }
        if (indent) newline(b, indent, level);
        jv_sb_putc(b, ']');
        break;
    case JV_OBJ:
        if (!v->u.o.n) { jv_sb_puts(b, "{}"); break; }
        jv_sb_putc(b, '{');
        if (indent) newline(b, indent, level + 1);
        for (i = 0; i < v->u.o.n; i++) {
            if (i) {
                jv_sb_puts(b, item_sep);
                if (indent) newline(b, indent, level + 1);
            }
            put_json_string(b, v->u.o.keys[i], py);
            jv_sb_puts(b, key_sep);
            dump(b, v->u.o.vals[i], py, indent, level + 1);
        }
        if (indent) newline(b, indent, level);
        jv_sb_putc(b, '}');
        break;
    }
}

char *json_dump_send(const jv *v, size_t *len)
{
    jv_sb b = { NULL, 0, 0 };
    dump(&b, v, 0, 0, 0);
    return jv_sb_finish(&b, len);
}

char *json_dump_py(const jv *v, int indent)
{
    jv_sb b = { NULL, 0, 0 };
    dump(&b, v, 1, indent > 0 ? indent : 0, 0);
    return jv_sb_finish(&b, NULL);
}
