/* The session's grants (grants.h): a table of apps by bundle id, each
   granted at a tier or denied with a reason, and the grant flags. */

#include <stdlib.h>
#include <string.h>

#include "../sys.h"
#include "grants.h"
#include "text.h"

typedef struct {
    char *bundle_id;
    grant_state state;
    cu_tier tier;
    char *reason;               /* why it is denied, or NULL */
} grant;

static grant *g_table;
static size_t g_n, g_cap;
/* The granted apps, in grant order: the table's bundle ids, and tiers. */
static const char **g_list_ids;
static cu_tier *g_list_tiers;
static size_t g_nlist, g_list_cap;
static unsigned g_flags;
static bool g_off;

static char *copy_of(const char *s, size_t n)
{
    char *c = malloc(n + 1);
    if (!c) abort();
    memcpy(c, s, n);
    c[n] = 0;
    return c;
}

static grant *find(const char *bundle_id)
{
    size_t i;
    for (i = 0; i < g_n; i++)
        if (strcmp(g_table[i].bundle_id, bundle_id) == 0) return &g_table[i];
    return NULL;
}

static void unlist(const char *bundle_id)
{
    size_t i;
    for (i = 0; i < g_nlist && strcmp(g_list_ids[i], bundle_id) != 0; i++)
        ;
    if (i == g_nlist) return;
    memmove(&g_list_ids[i], &g_list_ids[i + 1], (g_nlist - i - 1) * sizeof *g_list_ids);
    memmove(&g_list_tiers[i], &g_list_tiers[i + 1], (g_nlist - i - 1) * sizeof *g_list_tiers);
    g_nlist--;
}

/* Granted again keeps its place in the list, with the new tier. */
static void list(const char *bundle_id, cu_tier tier)
{
    size_t i;
    for (i = 0; i < g_nlist; i++)
        if (strcmp(g_list_ids[i], bundle_id) == 0) {
            g_list_tiers[i] = tier;
            return;
        }
    if (g_nlist == g_list_cap) {
        g_list_cap = g_list_cap ? g_list_cap * 2 : 8;
        g_list_ids = realloc(g_list_ids, g_list_cap * sizeof *g_list_ids);
        g_list_tiers = realloc(g_list_tiers, g_list_cap * sizeof *g_list_tiers);
        if (!g_list_ids || !g_list_tiers) abort();
    }
    g_list_ids[g_nlist] = bundle_id;
    g_list_tiers[g_nlist++] = tier;
}

void grants_set(const char *bundle_id, grant_state s, cu_tier tier, const char *reason)
{
    grant *g = find(bundle_id);
    if (s == GRANT_UNDECIDED) {
        if (!g) return;
        unlist(g->bundle_id);
        free(g->bundle_id);
        free(g->reason);
        *g = g_table[--g_n];
        return;
    }
    if (!g) {
        if (g_n == g_cap) {
            g_cap = g_cap ? g_cap * 2 : 8;
            g_table = realloc(g_table, g_cap * sizeof *g_table);
            if (!g_table) abort();
        }
        g = &g_table[g_n++];
        g->bundle_id = copy_of(bundle_id, strlen(bundle_id));
        g->reason = NULL;
    }
    g->state = s;
    g->tier = tier;
    free(g->reason);
    g->reason = NULL;
    if (s == GRANT_GRANTED) {
        list(g->bundle_id, tier);
    } else {
        unlist(g->bundle_id);
        if (reason) g->reason = copy_of(reason, strlen(reason));
    }
}

grant_state grants_get(const char *bundle_id, cu_tier *tier)
{
    grant *g = find(bundle_id);
    if (!g) return GRANT_UNDECIDED;
    if (g->state == GRANT_GRANTED && tier) *tier = g->tier;
    return g->state;
}

const char *grants_reason(const char *bundle_id)
{
    grant *g = find(bundle_id);
    return g && g->state == GRANT_DENIED ? g->reason : NULL;
}

unsigned grants_flags(void) { return g_flags; }
void grants_add_flags(unsigned flags) { g_flags |= flags; }
bool grants_off(void) { return g_off; }

size_t grants_list(const char *const **bundle_ids, const cu_tier **tiers)
{
    *bundle_ids = (const char *const *)g_list_ids;
    *tiers = g_list_tiers;
    return g_nlist;
}

/* ---- Seeding from the environment ----------------------------------------- */

static bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f'; }

/* The next item of a comma-separated list, stripped of white space, as
   *item and *n; false at the end. Empty items are skipped. */
static bool next_item(const char **p, const char **item, size_t *n)
{
    const char *s = *p, *end;
    while (*s) {
        end = strchr(s, ',');
        if (!end) end = s + strlen(s);
        *p = *end ? end + 1 : end;
        while (s < end && is_space(*s)) s++;
        while (end > s && is_space(end[-1])) end--;
        if (end > s) {
            *item = s;
            *n = (size_t)(end - s);
            return true;
        }
        s = *p;
    }
    return false;
}

static void matches_free(cu_app_match *m, size_t count)
{
    size_t i;
    for (i = 0; i < count; i++) {
        free(m[i].bundle_id);
        free(m[i].display_name);
    }
    free(m);
}

/* The one app the name means, as a malloc'd bundle id, or NULL, logged,
   when it means none or several. */
static char *resolve_one(const char *var, const char *name, size_t n)
{
    const char *fate = g_off ? "granted as given, approvals being off" : "ignored";
    cu_app_match *m = NULL;
    size_t count = 0, i;
    cu_error err;
    text t = { NULL, 0, 0 };
    char *id;
    if (!cu_resolve_app(name, n, &m, &count, &err)) {
        sys_log("%s: looking up \"%.*s\" failed, so it is %s: %s", var, (int)n, name, fate, err.text);
        return NULL;
    }
    if (count == 1) {
        id = copy_of(m[0].bundle_id, strlen(m[0].bundle_id));
        matches_free(m, count);
        return id;
    }
    if (count == 0) {
        sys_log("%s: no app is called \"%.*s\", so it is %s", var, (int)n, name, fate);
    } else {
        for (i = 0; i < count; i++) text_putf(&t, "%s%s (%s)", i ? ", " : "", m[i].display_name, m[i].bundle_id);
        sys_log("%s: \"%.*s\" could be any of %s, so it is %s; name it by bundle id", var, (int)n, name, t.s, fate);
        free(t.s);
    }
    matches_free(m, count);
    return NULL;
}

/* resolve_one; with approvals off, a name it gives no app for is granted
   as given, since every app named is. */
static char *resolve(const char *var, const char *name, size_t n)
{
    char *id = resolve_one(var, name, n);
    return id || !g_off ? id : copy_of(name, n);
}

static void seed_deny(const char *list)
{
    const char *p = list, *item;
    size_t n;
    char *id;
    if (g_off) {
        if (p && next_item(&p, &item, &n))
            sys_log("CU_MAVERICKS_DENY is ignored: approvals are off (CU_MAVERICKS_APPROVALS=off)");
        return;
    }
    while (p && next_item(&p, &item, &n)) {
        if ((id = resolve("CU_MAVERICKS_DENY", item, n)) == NULL) continue;
        grants_set(id, GRANT_DENIED, CU_TIER_VIEW, GRANTS_DENY_LIST_REASON);
        free(id);
    }
}

static void seed_apps(const char *list)
{
    const char *p = list, *item;
    size_t n;
    char *id;
    cu_tier tier;
    unsigned warnings;
    cu_error err;
    while (p && next_item(&p, &item, &n)) {
        if ((id = resolve("CU_MAVERICKS_APPS", item, n)) == NULL) continue;
        if (g_off) {
            grants_set(id, GRANT_GRANTED, CU_TIER_FULL, NULL);
        } else if (grants_get(id, NULL) == GRANT_DENIED) {
            sys_log("CU_MAVERICKS_APPS: %s is also on CU_MAVERICKS_DENY, so it stays denied", id);
        } else if (!cu_app_tier(id, &tier, &warnings, &err)) {
            sys_log("CU_MAVERICKS_APPS: the category of %s is unknown, so it is ignored: %s", id, err.text);
        } else {
            grants_set(id, GRANT_GRANTED, tier, NULL);
        }
        free(id);
    }
}

static void seed_flags(const char *list)
{
    static const struct { const char *name; unsigned flag; } flags[] = {
        { "clipboardRead", GRANT_FLAG_CLIPBOARD_READ },
        { "clipboardWrite", GRANT_FLAG_CLIPBOARD_WRITE },
        { "systemKeyCombos", GRANT_FLAG_SYSTEM_KEYS },
    };
    const char *p = list, *item;
    size_t n, i;
    while (p && next_item(&p, &item, &n)) {
        for (i = 0; i < sizeof flags / sizeof *flags; i++)
            if (strlen(flags[i].name) == n && memcmp(flags[i].name, item, n) == 0) break;
        if (i < sizeof flags / sizeof *flags) g_flags |= flags[i].flag;
        else sys_log("CU_MAVERICKS_GRANTS: no flag is called \"%.*s\", so it is ignored", (int)n, item);
    }
}

void grants_init(const core_env *env)
{
    while (g_n) grants_set(g_table[g_n - 1].bundle_id, GRANT_UNDECIDED, CU_TIER_VIEW, NULL);
    g_flags = 0;
    g_off = env->approvals_off;
    seed_deny(env->deny);
    seed_apps(env->apps);
    seed_flags(env->grants);
}
