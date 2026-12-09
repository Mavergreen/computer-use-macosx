#ifndef CU_JSON_H
#define CU_JSON_H

#include <stddef.h>
#include <stdint.h>

typedef enum { JV_NULL, JV_BOOL, JV_INT, JV_LONG, JV_FLOAT, JV_STR, JV_ARR, JV_OBJ } jv_kind;

/* Reference-counted. JV_LONG keeps its decimal text, JV_STR is UTF-16 code
   units plus a length, and JV_OBJ keeps insertion order. Constructors return
   a new reference; accessors return borrowed ones. */
typedef struct jv jv;

jv *jv_null(void);
jv *jv_bool(int);
jv *jv_int(long long);
jv *jv_long(const char *decimal);
jv *jv_float(double);
jv *jv_str_utf8(const char *);                 /* NULL if not valid UTF-8 */
jv *jv_str_u16(const uint16_t *, size_t);
jv *jv_arr(void);
void jv_arr_push(jv *, jv *);                  /* takes ownership */
jv *jv_obj(void);
void jv_obj_set(jv *, const char *key, jv *);  /* takes ownership of the value */
void jv_obj_set_jv(jv *, jv *key, jv *);       /* takes ownership of key and value */
jv *jv_ref(jv *);
void jv_unref(jv *);

jv_kind jv_kind_of(const jv *);
int jv_bool_val(const jv *);
long long jv_int_val(const jv *);
double jv_float_val(const jv *);
const char *jv_long_text(const jv *);
const uint16_t *jv_str_units(const jv *);
size_t jv_str_len(const jv *);
int jv_str_eq(const jv *, const char *utf8);
size_t jv_arr_len(const jv *);
jv *jv_arr_get(const jv *, size_t);
size_t jv_obj_len(const jv *);
jv *jv_obj_key(const jv *, size_t);
jv *jv_obj_val(const jv *, size_t);
jv *jv_obj_get(const jv *, const char *key);   /* NULL if absent */

jv *json_parse(const char *bytes, size_t n);   /* NULL on any error (bad UTF-8, syntax, extra data) */
char *json_dump_send(const jv *, size_t *len); /* protocol-message rules */
char *json_dump_py(const jv *, int indent);    /* inner-text rules; indent 0 = none */
char *jv_str_to_utf8(const jv *);              /* narrow-build UTF-8 */
char *jv_str_to_utf8_n(const jv *, size_t *len);
char *json_float_repr(double);                 /* Python 2.7 repr(float) */

#endif
