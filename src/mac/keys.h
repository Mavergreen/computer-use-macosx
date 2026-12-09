#ifndef CU_MAC_KEYS_H
#define CU_MAC_KEYS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../backend.h"

/* The keyboard and scroll rules of src/mac/backend.m that post no events,
   exposed so that tests/backend-logic-test.sh can check them against the
   tables in tests/backend/logic-expected.json. cu_parse_modifiers, the
   other one, is in backend.h. Text is UTF-8 with a length. */

/* The most times key presses one combo. */
#define KEYS_MAX_REPEAT 1000

/* A combo is keys joined by "+". Each part is stripped of white space and
   lowercased, and empty parts are left out. All but the last part must be
   modifiers, whose mask goes in *mods. The last is a key: *code gets its
   Mac virtual keycode, or -1 when it is a single character of the Basic
   Multilingual Plane that no key is named for, which *fallback then gets
   (malloc'd, *fallback_len bytes) for typing. */
bool keys_parse_combo(const char *combo, size_t len, uint64_t *mods, int *code,
                      char **fallback, size_t *fallback_len, cu_error *err);

/* The key, and the modifiers (shift or none), that type the character ch
   on a US layout. False when no key does. */
bool keys_char_to_key(uint32_t ch, int *code, uint64_t *mods);

/* How many times key presses a combo: once for a repeat below 1, and an
   error past KEYS_MAX_REPEAT. */
bool keys_repeat_count(int repeat, int *count, cu_error *err);

/* A scroll wheel event's vertical and horizontal line deltas: up and left
   are positive. The event holds 32-bit deltas, so a larger amount is an
   error. */
bool keys_scroll_deltas(cu_scroll_dir dir, int64_t amount, int32_t *dy, int32_t *dx, cu_error *err);

#endif
