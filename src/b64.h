#ifndef CU_B64_H
#define CU_B64_H

#include <stddef.h>

/* base64.b64encode: the standard alphabet, padded, no newlines. Returns a
   NUL-terminated malloc'd string. */
char *b64_encode(const unsigned char *data, size_t n);
/* base64.b64decode, which is binascii.a2b_base64: characters outside the
   alphabet are skipped, and a pad ends the input once a quad has two
   characters. Returns malloc'd bytes and their length, or NULL when Python
   raises TypeError("Incorrect padding"). */
unsigned char *b64_decode(const char *text, size_t n, size_t *out_len);

#endif
