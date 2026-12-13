#ifndef CU_FAKE_BACKEND_H
#define CU_FAKE_BACKEND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

#include "yyjson.h"

#include "../../src/core/error.h"

/* backend.h and sys.h over a virtual clock, answering from a scenario's
   canned results and defaults.json, as fake_cu.py does for mcp_server.py. */

/* Takes the scenario's canned results, listdir and hosts (fake_set_hosts). Every
   canned result and default must convert to its call's typed result; one
   that cannot is an error, naming the call. The values must outlive the
   run. */
bool fake_configure(yyjson_val *scenario, yyjson_val *defaults, cu_error *err);
/* The hosts cu_hosts answers with, from o's "host_bundle" (a string, one
   host, or null, none) or "host_bundles" (a list), and "host_reason", the
   reason given when there is none. Without a reason, an empty set is one
   the core says nothing about, as Python did not. o is a scenario, or an
   input entry that changes the hosts from there on. */
bool fake_set_hosts(yyjson_val *o, cu_error *err);
/* The call log: an array of [name, {param: value}], in calls_doc. */
yyjson_mut_doc *fake_calls_doc(void);
yyjson_mut_val *fake_calls(void);
/* Log a call; params is an object made in fake_calls_doc. */
void fake_append_call(const char *name, yyjson_mut_val *params);
/* Also write each call to f, one JSON array per line, as it is made. */
void fake_stream_calls(FILE *f);
/* The person answers the panel: v is a list of booleans, one per app and
   then one per flag of the open panel, or "deny". The panel's done runs;
   with no panel open, nothing happens. False, with err set, when v is
   neither or has the wrong length. */
bool fake_panel_answer(yyjson_val *v, cu_error *err);
/* An answer, as fake_panel_answer takes, reaching the panel that closed
   last (answered or withdrawn) after it closed, as a click AppKit had
   queued could: its done runs again, with that panel's ctx, even while a
   newer panel is open. False, with err set, when no panel has closed or
   v is not an answer of its length. */
bool fake_panel_late(yyjson_val *v, cu_error *err);
void fake_advance(double seconds);
double fake_now(void);

/* The scenario files' text, which stand for a raw byte 0x80..0xFF as the
   lone surrogate U+DC80..U+DCFF, read here as WTF-8 (ED B2 80..ED B3 BF):
   those sequences back to raw bytes. A malloc'd copy, NUL-terminated. */
char *fake_raw_bytes(const char *s, size_t len, size_t *out_len);

#endif
