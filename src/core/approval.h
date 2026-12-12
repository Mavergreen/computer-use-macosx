#ifndef CU_CORE_APPROVAL_H
#define CU_CORE_APPROVAL_H

/* Asking the person (inside the core): request_access, and the one
   approval that may be pending while the loop goes on reading lines.

   request_access resolves each requested name, answers at once for the
   apps already decided, and asks about the rest in two places at once: an
   MCP elicitation in the client, when it announced the capability at
   initialize, and the backend's panel on the desktop. The first answer
   settles every pending app and flag, the other asker is withdrawn, and
   only then does the tools/call get its reply. A late answer from the
   withdrawn asker is ignored. Which denials last for the session: an
   unchecked app, or "Deny", from either asker; a decline, a cancel, a
   malformed answer, a timeout, a cancelled tools/call and having no way
   to ask deny for that call only. */

#include <stdbool.h>

#include "yyjson.h"

#include "error.h"
#include "tools.h"

#define APPROVALS_OFF_NOTICE \
    "App approvals are off (CU_MAVERICKS_APPROVALS=off), so every app is granted and nothing else is hidden."

/* "view", "click" or "full". */
const char *approval_tier_name(cu_tier tier);
/* Run from core_init: forgets any approval, and sets the timeout in
   seconds. */
void approval_init(double timeout);
/* An approval is waiting for an answer: every tools/call gets the busy
   reply until it is settled. */
bool approval_pending(void);
/* The request_access tool. When it starts an approval it returns true with
   nothing in out, and the core must then call approval_adopt. */
bool approval_request_access(yyjson_val *args, tool_out *out, cu_error *err);
/* After a tool has run: true when it started an approval, which then keeps
   a copy of the call's id (NULL: none) and answers the call itself, so the
   core must not reply. */
bool approval_adopt(yyjson_val *id);
/* A message from the client with an id, a result or an error, and no
   method: the answer to the elicitation, or else ignored. */
void approval_response(yyjson_val *msg);
/* notifications/cancelled: when its requestId is the pending call's, both
   askers are withdrawn and the call gets no reply. */
void approval_cancelled(yyjson_val *params);
/* When the pending approval times out (sys_now's clock), or 0. */
double approval_deadline(void);
/* Past the deadline, denies the pending apps for this call and answers. */
void approval_fire(void);
/* The session is ending: takes the panel down, writing nothing, so that
   core_shutdown can show the hidden apps again before its first write. */
void approval_close_panel(void);
/* The session is ending: withdraws both askers (the elicitation's
   cancellation is written unless a stop signal came), without a reply. */
void approval_withdraw(void);

/* What core.c provides for it. */

/* A message the server sends on its own, as one line. */
void core_write(yyjson_mut_doc *doc);
/* The reply to the tools/call with this id: one text item, not an
   error. */
void core_answer(yyjson_val *id, const char *text, size_t n);

#endif
