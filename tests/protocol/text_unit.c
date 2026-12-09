/* src/core/text.c's UTF-8 cleaning: utf8_valid and utf8_clean. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/core/text.h"

static int fails;

static void check(const char *in, size_t n, const char *want, int line)
{
    text t = { NULL, 0, 0 };
    utf8_clean(&t, in, n);
    if (t.n != strlen(want) || memcmp(t.s, want, t.n) != 0) {
        fprintf(stderr, "FAIL: utf8_clean (line %d)\n", line);
        fails++;
    }
    if (!utf8_valid(t.s, t.n)) {
        fprintf(stderr, "FAIL: utf8_clean's result is not valid (line %d)\n", line);
        fails++;
    }
    if (utf8_valid(in, n) != (strcmp(in, want) == 0 && n == strlen(want))) {
        fprintf(stderr, "FAIL: utf8_valid (line %d)\n", line);
        fails++;
    }
    free(t.s);
}

#define R "\xEF\xBF\xBD"
#define CLEAN(in, want) check(in, sizeof in - 1, want, __LINE__)

int main(void)
{
    CLEAN("", "");
    CLEAN("plain", "plain");
    CLEAN("\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80", "\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80");
    CLEAN("\xF4\x8F\xBF\xBF", "\xF4\x8F\xBF\xBF");   /* U+10FFFF */
    CLEAN("\xED\x9F\xBF", "\xED\x9F\xBF");           /* U+D7FF */
    CLEAN("a\xED\xB2\x80" "b", "a" R "b");             /* a lone low surrogate */
    CLEAN("\xED\xA0\xBD!", R "!");                    /* a lone high surrogate */
    CLEAN("\xED\xA0\xBD\xED\xB8\x80", R R);           /* a pair in CESU-8 */
    CLEAN("a\xFF" "b", "a" R "b");
    CLEAN("\x80\x80", R R);                           /* stray continuations */
    CLEAN("\xC0\x80", R R);                           /* overlong NUL */
    CLEAN("\xE0\x80\x80", R R R);                     /* overlong */
    CLEAN("\xF4\x90\x80\x80", R R R R);               /* past U+10FFFF */
    CLEAN("\xE2\x82" "x", R "x");                     /* cut short */
    CLEAN("\xF0\x9F\x98", R);                         /* cut short at the end */
    CLEAN("\xC3", R);
    if (fails) return 1;
    printf("PASS: UTF-8 cleaning unit test\n");
    return 0;
}
