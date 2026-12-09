#ifndef CU_CORE_ERROR_H
#define CU_CORE_ERROR_H

/* Why a call failed, in plain English, for the client to read. The core
   turns it into a tool error; the backend and the argument helpers fill it. */
typedef struct cu_error { char text[512]; } cu_error;

#if defined(__GNUC__) || defined(__clang__)
#define CU_PRINTF(f, a) __attribute__((format(printf, f, a)))
#else
#define CU_PRINTF(f, a)
#endif

/* printf into err->text; err may be NULL. What does not fit is cut off at
   a character boundary (src/core/text.h, utf8_fit), so the text stays
   UTF-8. */
void cu_error_set(cu_error *err, const char *fmt, ...) CU_PRINTF(2, 3);

#endif
