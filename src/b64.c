/* The base64 module as cu_actions uses it: b64encode of JPEG bytes, and
   b64decode in write_jpeg_to_disk (CPython 2.7's binascii.a2b_base64). */

#include <stdlib.h>
#include <string.h>

#include "b64.h"

static const char alphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/* port: binascii.b2a_base64 (without its trailing newline) */
char *b64_encode(const unsigned char *data, size_t n)
{
    size_t i, o = 0;
    char *out = malloc((n + 2) / 3 * 4 + 1);
    if (!out) abort();
    for (i = 0; i + 2 < n; i += 3) {
        unsigned long v = (unsigned long)data[i] << 16 | (unsigned long)data[i + 1] << 8 | data[i + 2];
        out[o++] = alphabet[v >> 18 & 63];
        out[o++] = alphabet[v >> 12 & 63];
        out[o++] = alphabet[v >> 6 & 63];
        out[o++] = alphabet[v & 63];
    }
    if (n - i == 1) {
        unsigned long v = (unsigned long)data[i] << 16;
        out[o++] = alphabet[v >> 18 & 63];
        out[o++] = alphabet[v >> 12 & 63];
        out[o++] = '=';
        out[o++] = '=';
    } else if (n - i == 2) {
        unsigned long v = (unsigned long)data[i] << 16 | (unsigned long)data[i + 1] << 8;
        out[o++] = alphabet[v >> 18 & 63];
        out[o++] = alphabet[v >> 12 & 63];
        out[o++] = alphabet[v >> 6 & 63];
        out[o++] = '=';
    }
    out[o] = 0;
    return out;
}

/* port: binascii's table_a2b_base64 ('=' decodes as 0; -1 is not base64) */
static int value_of(unsigned char c)
{
    const char *p;
    if (c == '=') return 0;
    if (c == 0) return -1;
    p = strchr(alphabet, c);
    return p ? (int)(p - alphabet) : -1;
}

/* port: binascii_find_valid -- the (num+1)th character of s that is valid
   base64 ('=' included), or -1 */
static int find_valid(const unsigned char *s, size_t n, int num)
{
    for (; n > 0; s++, n--) {
        if (*s <= 0x7f && value_of(*s) >= 0) {
            if (num == 0) return *s;
            num--;
        }
    }
    return -1;
}

/* port: binascii.a2b_base64 */
unsigned char *b64_decode(const char *text, size_t n, size_t *out_len)
{
    const unsigned char *s = (const unsigned char *)text;
    unsigned char *out = malloc(n / 4 * 3 + 3);
    unsigned long left = 0;
    int bits = 0, quad = 0, v;
    size_t o = 0;
    if (!out) abort();
    for (; n > 0; n--, s++) {
        unsigned char c = *s;
        if (c > 0x7f || c == '\r' || c == '\n' || c == ' ') continue;
        if (c == '=') {
            if (quad < 2 || (quad == 2 && find_valid(s, n, 1) != '=')) continue;
            bits = 0;
            break;
        }
        v = value_of(c);
        if (v < 0) continue;
        quad = (quad + 1) & 3;
        left = left << 6 | (unsigned long)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[o++] = (unsigned char)(left >> bits & 0xff);
            left &= (1UL << bits) - 1;
        }
    }
    if (bits != 0) {
        free(out);
        return NULL;
    }
    *out_len = o;
    return out;
}
