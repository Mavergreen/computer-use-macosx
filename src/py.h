#ifndef CU_PY_H
#define CU_PY_H

#include "json.h"

/* type[0] == 0 means no exception. msg is what Python's str(e) gives. */
typedef struct { char type[48]; char *msg; } cu_exc;

void cu_raise(cu_exc *, const char *type, const char *fmt, ...);
void cu_exc_clear(cu_exc *);

const char *py_type_name(const jv *);       /* NoneType bool int long float unicode list dict */
int py_truthy(const jv *);
char *py_repr_unicode(const jv *str);       /* u'...' exactly as Python 2.7 */
char *py_repr(const jv *);                  /* repr(); a dict in insertion order */
char *py_repr_bytes(const char *s, size_t n); /* '...' as repr() of a Python 2 str */
char *py_float_repr(double);
char *py_format_g(double);                  /* "{0:g}".format(x) */

/* The helpers below return 0 with the exception set when Python would raise.
   jv results are new references. */
jv *py_get(const jv *obj, const char *key, jv *dflt, cu_exc *);   /* dict.get, or AttributeError; takes dflt (NULL = None) */
jv *py_getitem(const jv *obj, const char *key, cu_exc *);          /* obj[key]; KeyError / TypeError */
int py_unpack2(const jv *seq, jv **a, jv **b, cu_exc *);           /* "x, y = seq"; 1 on success */
int py_unpack4(const jv *seq, jv *out[4], cu_exc *);
int py_float(const jv *, double *, cu_exc *);                      /* float(x); 1 on success */
int py_float_bytes(const char *s, double *, cu_exc *);             /* float() of a Python 2 str */
/* int(x): 1 on success; 2 when Python's result is a long outside int64,
   with *out clamped to LLONG_MIN or LLONG_MAX by sign. */
int py_int(const jv *, long long *, cu_exc *);
int py_ascii_check(const jv *str, cu_exc *);                       /* str.format of a unicode arg: UnicodeEncodeError; 1 if ASCII */

#endif
