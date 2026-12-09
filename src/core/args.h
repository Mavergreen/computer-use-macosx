#ifndef CU_CORE_ARGS_H
#define CU_CORE_ARGS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "yyjson.h"

#include "error.h"

/* Typed reads of a tool's arguments. args is the arguments object, or NULL
   when the call gave none. Each helper returns ARG_ABSENT when the argument
   is missing and ARG_BAD when it cannot be read as its type; both set err
   to a message that names the argument ("repeat must be an integer"), and
   the core puts the tool's name in front.

   The rules are the ones model clients rely on: numbers may come as JSON
   numbers, as numeric strings, or as booleans (1 and 0).
   - A number (arg_number) is a JSON number, true or false, or a string
     holding a decimal number, "inf", "infinity" or "nan" (in any case, with
     a sign), with whitespace around it.
   - An integer (arg_int) is the same, except that a string must hold a
     whole number (an optional sign, then digits) and a fraction is cut off
     toward zero. It must fit in 64 bits.
   - Digits and whitespace may be any decimal digit and any whitespace
     character of Unicode 5.2 in the Basic Multilingual Plane, as the tables
     in args.c list them.
   - A boolean (arg_bool) is any JSON value: false, null, 0, "", [] and {}
     are false, and everything else is true.
   - A string (arg_string) is a JSON string, which may hold NUL characters.
   - Text (arg_text) is a string as it is, or any other value spelled out:
     true and false as True and False, null as None, an integer in decimal,
     and a fraction rounded to 12 significant digits, in exponent form from
     1e+11 up and below 1e-04 ("1.5", "2.0", "1e+16", "inf", "nan"). A list
     or object is written [a, b] or {k: v}, its strings as u'...' with
     backslash escapes, its integers beyond 64 bits with an L after them,
     and its fractions with as many digits as it takes to read them back,
     in exponent form from 1e+16 up.
   When an argument appears twice, the last one counts. */

typedef enum { ARG_OK, ARG_ABSENT, ARG_BAD } arg_result;

/* The argument's value, or NULL when it is absent. */
yyjson_val *arg_get(yyjson_val *args, const char *name);

arg_result arg_int(yyjson_val *args, const char *name, int64_t *out, cu_error *err);
arg_result arg_number(yyjson_val *args, const char *name, double *out, cu_error *err);
/* *out stays valid while args does, and *len is its length. */
arg_result arg_string(yyjson_val *args, const char *name, const char **out, size_t *len, cu_error *err);
/* *out is malloc'd and NUL-terminated, for the caller to free; *len is its
   length. */
arg_result arg_text(yyjson_val *args, const char *name, char **out, size_t *len, cu_error *err);
arg_result arg_bool(yyjson_val *args, const char *name, bool *out, cu_error *err);
/* An array of two numbers, [x, y]. */
arg_result arg_point(yyjson_val *args, const char *name, double out[2], cu_error *err);

/* The conversions on their own, for a value already in hand. */
bool text_to_number(const char *s, size_t len, double *out);
bool value_to_int(yyjson_val *v, int64_t *out);
bool value_to_number(yyjson_val *v, double *out);
bool value_truthy(yyjson_val *v);

#endif
