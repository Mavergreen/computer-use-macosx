#ifndef CU_FAKE_BACKEND_H
#define CU_FAKE_BACKEND_H

#include "../../src/json.h"

/* The C twin of fake_cu.py: backend.h and sys.h over a virtual clock, with
   canned results from a scenario and defaults from defaults.json. */

void fake_configure(const jv *scenario, const jv *defaults);  /* fake_cu.configure */
jv *fake_calls(void);                    /* the call log, borrowed */
void fake_append_call(const char *name, jv *params);          /* takes params */
void fake_advance(double seconds);       /* fake_cu.advance */

#endif
