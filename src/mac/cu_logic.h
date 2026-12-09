#ifndef CU_LOGIC_H
#define CU_LOGIC_H

#include "../json.h"
#include "../py.h"

/* The pure helpers inside src/mac/cu_actions.m, exposed so that
   tests/backend-logic-test.sh can check them against the real cu_actions.py
   without posting events. cu_parse_modifiers is in backend.h. */

/* _parse_combo: 1 on success, with *code -1 for None and *fallback a new
   reference to the one-character key (NULL for None); 0 with the exception
   set. */
int cu_logic_parse_combo(const jv *combo, unsigned long long *mods, int *code, jv **fallback, cu_exc *);
/* _CHAR_TO_KEY.get(unit): 1 when present. */
int cu_logic_char_to_key(unsigned unit, int *keycode, unsigned long long *mods);
/* scroll_directional's direction check, then the int32 conversion PyObjC
   applies to the two wheel deltas. 1 on success. */
int cu_logic_scroll_deltas(const jv *direction, long long amount, int *dy, int *dx, cu_exc *);
/* range(max(1, int(repeat))) in key(): 1 with *n the count, or 0 with the
   error Python raises before (or instead of) looping that many times. */
int cu_logic_repeat_count(long long repeat, unsigned long long *n, cu_exc *);

#endif
