#ifndef CU_CORE_TEXT_H
#define CU_CORE_TEXT_H

/* Text inside the core: a growable buffer, UTF-8 walking and cutting, and
   numbers and values written out as text. */

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>

#include "yyjson.h"

#include "error.h"

/* Text built piece by piece. s is malloc'd, NUL-terminated after each put,
   and NULL until the first; it may hold NUL characters, so n is its length.
   Start from { NULL, 0, 0 } and free s when done. */
typedef struct {
    char *s;
    size_t n, cap;
} text;

void text_put(text *t, const char *s, size_t n);
void text_puts(text *t, const char *s);
void text_putf(text *t, const char *fmt, ...) CU_PRINTF(2, 3);
void text_vputf(text *t, const char *fmt, va_list ap);

/* The code point at s[*i], advancing *i past it; U+FFFD for a bad byte. */
unsigned utf8_next(const char *s, size_t n, size_t *i);
size_t utf8_count(const char *s, size_t n);
/* s (n bytes) as valid UTF-8: each sequence that is not UTF-8 becomes
   U+FFFD, a lone surrogate's three bytes (ED A0..BF xx) as one, and any
   other bad sequence as many as its maximal parts (Unicode's "U+FFFD
   substitution of maximal subparts"). Valid text is copied as it is. */
void utf8_clean(text *t, const char *s, size_t n);
bool utf8_valid(const char *s, size_t n);
/* How much of UTF-8 text s (n bytes) fits in max bytes without splitting a
   character. Every place the core shortens text cuts it here. */
size_t utf8_fit(const char *s, size_t n, size_t max);

/* A double in decimal. digits: the significant digits to round to, or 0 for
   as many as it takes to read back as d. The exponent form ("1e+16",
   "1.5e-05") is used when the decimal point would fall more than exp_after
   digits to the right of the first digit, or four or more to the left of
   it; otherwise a whole number ends in ".0". inf and nan name the infinite
   (after a "-" when negative) and the undefined. */
void text_float(text *t, double d, int digits, int exp_after, const char *inf, const char *nan);

/* A value spelled out as text, as args.h describes for arg_text. False when
   it is nested more than TEXT_MAX_DEPTH levels deep. */
#define TEXT_MAX_DEPTH 512
bool text_spell(text *t, yyjson_val *v);

#endif
