#ifndef CU_GRANTS_H
#define CU_GRANTS_H

#include <stdbool.h>
#include <stddef.h>

#include "../backend.h"
#include "core.h"

/* The session's grants: for each app, by bundle id, whether it is granted
   (and at which tier) or denied (and why), plus the grant flags. They last
   for the process, which is the client's session. */

typedef enum { GRANT_UNDECIDED, GRANT_GRANTED, GRANT_DENIED } grant_state;
enum { GRANT_FLAG_CLIPBOARD_READ = 1, GRANT_FLAG_CLIPBOARD_WRITE = 2, GRANT_FLAG_SYSTEM_KEYS = 4 };

/* The reason CU_MAVERICKS_DENY's apps are denied with. */
#define GRANTS_DENY_LIST_REASON "it is on CU_MAVERICKS_DENY"

/* Empties the table and seeds it from the environment: CU_MAVERICKS_DENY's
   apps denied, then CU_MAVERICKS_APPS' granted at their tier (an app on
   both stays denied), and CU_MAVERICKS_GRANTS' flags. Names resolve
   through cu_resolve_app and tiers come from cu_app_tier; a name that
   matches no app or more than one, and a flag it does not know, is logged
   and ignored. With approvals off (the spec's wild west switch),
   CU_MAVERICKS_DENY is ignored, and CU_MAVERICKS_APPS' apps are granted at
   full, a name that matches no one app as given. Run from core_init,
   after cu_backend_init. */
void grants_init(const core_env *env);
/* CU_MAVERICKS_APPROVALS=off. */
bool grants_off(void);
/* The app's state; *tier is set when it is granted. tier may be NULL. */
grant_state grants_get(const char *bundle_id, cu_tier *tier);
/* tier counts only when s is GRANT_GRANTED, and reason (copied; may be
   NULL) only when it is GRANT_DENIED. GRANT_UNDECIDED forgets the app. */
void grants_set(const char *bundle_id, grant_state s, cu_tier tier, const char *reason);
/* Why the app is denied, or NULL when it is not; valid until the next
   grants_set or grants_init. */
const char *grants_reason(const char *bundle_id);
/* The granted flags, a mask of GRANT_FLAG_*. */
unsigned grants_flags(void);
void grants_add_flags(unsigned flags);
/* All granted, in grant order, for replies and for hiding. The arrays are
   the table's, valid until the next grants_set or grants_init. */
size_t grants_list(const char *const **bundle_ids, const cu_tier **tiers);

#endif
