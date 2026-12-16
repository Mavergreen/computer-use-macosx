/* grants_unit DEFAULTS

   Checks the grant table (src/core/grants.c) as the environment seeds it,
   and core_env_read's checks of the approval variables. The names resolve
   and the tiers come from the fake backend (fake_backend.c), scripted per
   case with canned results as a scenario would be; DEFAULTS is
   tests/protocol/defaults.json. The log is captured here, so a check can
   ask what was said about a name that was ignored. */

#define _POSIX_C_SOURCE 200809L

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "yyjson.h"

#include "../../src/backend.h"
#include "../../src/core/core.h"
#include "../../src/core/grants.h"
#include "../../src/sys.h"
#include "fake_backend.h"

static int failures, checks;
static char g_log[8192];

double sys_now(void) { return fake_now(); }
void sys_sleep(double seconds) { fake_advance(seconds); }
bool sys_stopping(void) { return false; }
void sys_write_stdout(const char *s, size_t n) { (void)s; (void)n; }

void sys_log(const char *fmt, ...)
{
    size_t used = strlen(g_log);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_log + used, sizeof g_log - used, fmt, ap);
    va_end(ap);
    used = strlen(g_log);
    if (used + 1 < sizeof g_log) strcat(g_log, "\n");
}

static void check(const char *what, bool ok)
{
    checks++;
    if (!ok) {
        failures++;
        fprintf(stderr, "FAIL grants: %s\n", what);
    }
}

static void unset_all(void)
{
    unsetenv("CU_MAVERICKS_BUTTONS");
    unsetenv("CU_MAVERICKS_APPS");
    unsetenv("CU_MAVERICKS_DENY");
    unsetenv("CU_MAVERICKS_GRANTS");
    unsetenv("CU_MAVERICKS_APPROVALS");
    unsetenv("CU_MAVERICKS_APPROVAL_TIMEOUT");
    unsetenv("CU_MAVERICKS_UNHIDE_IDLE");
}

static yyjson_doc *g_defaults, *g_scenario;

/* Reads the environment and seeds the grants, over a fake scripted by
   canned (a scenario's "canned" object, as JSON text). */
static bool seed(const char *canned)
{
    char text[2048];
    core_env env;
    cu_error err;
    snprintf(text, sizeof text, "{\"canned\": %s}", canned);
    yyjson_doc_free(g_scenario);
    g_scenario = yyjson_read(text, strlen(text), 0);
    if (!g_scenario) {
        fprintf(stderr, "grants_unit: bad canned JSON: %s\n", canned);
        exit(2);
    }
    if (!fake_configure(yyjson_doc_get_root(g_scenario), yyjson_doc_get_root(g_defaults), &err)) {
        fprintf(stderr, "grants_unit: %s\n", err.text);
        exit(2);
    }
    g_log[0] = 0;
    if (!core_env_read(&env, &err)) {
        fprintf(stderr, "grants_unit: core_env_read: %s\n", err.text);
        return false;
    }
    grants_init(&env);
    return true;
}

static bool granted_at(const char *bundle_id, cu_tier want)
{
    cu_tier tier = CU_TIER_VIEW;
    return grants_get(bundle_id, &tier) == GRANT_GRANTED && tier == want;
}

static void check_apps(void)
{
    const char *const *ids;
    const cu_tier *tiers;
    size_t n;
    unset_all();
    setenv("CU_MAVERICKS_APPS", "Safari,com.apple.TextEdit", 1);
    check("seeding from CU_MAVERICKS_APPS", seed("{\"app_tier\": [{\"tier\": \"view\"}, {\"tier\": \"full\"}]}"));
    check("Safari is granted at view", granted_at("com.apple.Safari", CU_TIER_VIEW));
    check("TextEdit is granted at full", granted_at("com.apple.TextEdit", CU_TIER_FULL));
    n = grants_list(&ids, &tiers);
    check("both are listed, in grant order", n == 2 && strcmp(ids[0], "com.apple.Safari") == 0 &&
                                              strcmp(ids[1], "com.apple.TextEdit") == 0 &&
                                              tiers[0] == CU_TIER_VIEW && tiers[1] == CU_TIER_FULL);
    check("an app not listed is undecided", grants_get("com.apple.Mail", NULL) == GRANT_UNDECIDED);
    check("no flags without CU_MAVERICKS_GRANTS", grants_flags() == 0);
    check("approvals are on when unset", !grants_off());
}

static void check_both_lists(void)
{
    const char *const *ids;
    const cu_tier *tiers;
    unset_all();
    setenv("CU_MAVERICKS_APPS", "com.apple.TextEdit, Safari", 1);
    setenv("CU_MAVERICKS_DENY", "Safari", 1);
    check("seeding from both lists", seed("{}"));
    check("an app on both lists is denied", grants_get("com.apple.Safari", NULL) == GRANT_DENIED);
    check("a denied app has a reason", grants_reason("com.apple.Safari") != NULL);
    check("the other app is granted", granted_at("com.apple.TextEdit", CU_TIER_FULL));
    check("a granted app has no reason", grants_reason("com.apple.TextEdit") == NULL);
    check("only the granted app is listed",
          grants_list(&ids, &tiers) == 1 && strcmp(ids[0], "com.apple.TextEdit") == 0);
}

static void check_unresolved(void)
{
    const char *const *ids;
    const cu_tier *tiers;
    unset_all();
    setenv("CU_MAVERICKS_APPS", "Notes,Nothing", 1);
    setenv("CU_MAVERICKS_DENY", "Nothing", 1);
    /* The deny list resolves first: Nothing, then Notes and Nothing. */
    check("seeding with names that do not resolve",
          seed("{\"resolve_app\": [[], [{\"bundleId\": \"com.apple.Notes\", \"displayName\": \"Notes\"},"
               "{\"bundleId\": \"org.example.Notes\", \"displayName\": \"Notes\"}], []]}"));
    check("an ambiguous or unknown name grants nothing", grants_list(&ids, &tiers) == 0);
    check("neither candidate is decided", grants_get("com.apple.Notes", NULL) == GRANT_UNDECIDED &&
                                          grants_get("org.example.Notes", NULL) == GRANT_UNDECIDED);
    check("the ambiguous name is logged with its candidates",
          strstr(g_log, "Notes") && strstr(g_log, "com.apple.Notes") && strstr(g_log, "org.example.Notes"));
    check("the unknown name is logged for both lists",
          strstr(g_log, "CU_MAVERICKS_APPS") && strstr(g_log, "CU_MAVERICKS_DENY") && strstr(g_log, "Nothing"));
}

/* With approvals off (the spec's wild west switch) every app listed is
   granted at full, a name that resolves to no one app is granted as
   given, and the deny list is neither applied nor resolved. */
static void check_off(void)
{
    unset_all();
    setenv("CU_MAVERICKS_APPROVALS", "off", 1);
    setenv("CU_MAVERICKS_APPS", "Safari,Nothing,com.apple.TextEdit", 1);
    setenv("CU_MAVERICKS_DENY", "com.apple.TextEdit,Safari", 1);
    check("seeding with approvals off", seed("{\"resolve_app\": [null, [], null]}"));
    check("off: Safari is granted at full, not its category's view",
          granted_at("com.apple.Safari", CU_TIER_FULL));
    check("off: a name that resolves to no app is granted as given", granted_at("Nothing", CU_TIER_FULL));
    check("off: an app on both lists is granted, the deny list being ignored",
          granted_at("com.apple.TextEdit", CU_TIER_FULL));
    check("off: the deny list's being ignored is logged",
          strstr(g_log, "CU_MAVERICKS_DENY") != NULL && strstr(g_log, "off") != NULL);
}

static void check_flags(void)
{
    unset_all();
    setenv("CU_MAVERICKS_GRANTS", "clipboardRead,systemKeyCombos", 1);
    check("seeding the flags", seed("{}"));
    check("exactly clipboardRead and systemKeyCombos",
          grants_flags() == (GRANT_FLAG_CLIPBOARD_READ | GRANT_FLAG_SYSTEM_KEYS));
    grants_add_flags(GRANT_FLAG_CLIPBOARD_WRITE);
    check("a flag can be added", grants_flags() == (GRANT_FLAG_CLIPBOARD_READ | GRANT_FLAG_SYSTEM_KEYS |
                                                    GRANT_FLAG_CLIPBOARD_WRITE));
    setenv("CU_MAVERICKS_GRANTS", "clipboardWrite,bogus", 1);
    check("seeding an unknown flag", seed("{}"));
    check("the unknown flag is ignored", grants_flags() == GRANT_FLAG_CLIPBOARD_WRITE);
    check("and logged", strstr(g_log, "bogus") != NULL);
}

static void check_set(void)
{
    const char *const *ids;
    const cu_tier *tiers;
    unset_all();
    check("seeding nothing", seed("{}"));
    grants_set("a.one", GRANT_GRANTED, CU_TIER_CLICK, NULL);
    grants_set("b.two", GRANT_GRANTED, CU_TIER_FULL, NULL);
    grants_set("c.three", GRANT_DENIED, CU_TIER_FULL, "the person said no");
    check("a grant is kept", granted_at("a.one", CU_TIER_CLICK));
    check("a denial keeps its reason", grants_get("c.three", NULL) == GRANT_DENIED && grants_reason("c.three") &&
                                       strcmp(grants_reason("c.three"), "the person said no") == 0);
    grants_set("a.one", GRANT_DENIED, CU_TIER_VIEW, "changed");
    check("a grant withdrawn leaves the list",
          grants_list(&ids, &tiers) == 1 && strcmp(ids[0], "b.two") == 0 && tiers[0] == CU_TIER_FULL);
    grants_set("c.three", GRANT_UNDECIDED, CU_TIER_VIEW, NULL);
    check("undecided again", grants_get("c.three", NULL) == GRANT_UNDECIDED && grants_reason("c.three") == NULL);
}

static void check_env(void)
{
    core_env env;
    cu_error err;
    unset_all();
    check("defaults read", core_env_read(&env, &err));
    check("the approval timeout defaults to 55 s", env.approval_timeout == 55);
    check("button hints default to off", !env.buttons);
    setenv("CU_MAVERICKS_BUTTONS", "on", 1);
    check("button hints require opt-in", core_env_read(&env, &err) && env.buttons);
    unsetenv("CU_MAVERICKS_BUTTONS");
    check("approvals default to on", !env.approvals_off);
    check("the lists default to unset", !env.apps && !env.deny && !env.grants);
    setenv("CU_MAVERICKS_APPROVALS", "off", 1);
    check("approvals off reads", seed("{}"));
    check("CU_MAVERICKS_APPROVALS=off makes grants_off() true", grants_off());
    setenv("CU_MAVERICKS_APPROVALS", "", 1);
    check("an empty CU_MAVERICKS_APPROVALS reads", seed("{}"));
    check("and leaves approvals on", !grants_off());
    setenv("CU_MAVERICKS_APPROVALS", "on", 1);
    check("CU_MAVERICKS_APPROVALS=on is refused",
          !core_env_read(&env, &err) && strstr(err.text, "CU_MAVERICKS_APPROVALS") != NULL);
    unset_all();
    setenv("CU_MAVERICKS_APPROVAL_TIMEOUT", "abc", 1);
    check("CU_MAVERICKS_APPROVAL_TIMEOUT=abc is refused, naming the variable",
          !core_env_read(&env, &err) && strstr(err.text, "CU_MAVERICKS_APPROVAL_TIMEOUT") != NULL);
    setenv("CU_MAVERICKS_APPROVAL_TIMEOUT", "0", 1);
    check("a zero timeout is refused", !core_env_read(&env, &err));
    setenv("CU_MAVERICKS_APPROVAL_TIMEOUT", "Infinity", 1);
    check("an infinite timeout is refused", !core_env_read(&env, &err));
    setenv("CU_MAVERICKS_APPROVAL_TIMEOUT", "2.5", 1);
    check("a fractional timeout reads", core_env_read(&env, &err) && env.approval_timeout == 2.5);
    unset_all();
    setenv("CU_MAVERICKS_APPS", "A,B", 1);
    check("the lists are copied", core_env_read(&env, &err) && env.apps && strcmp(env.apps, "A,B") == 0 &&
                                  !env.deny);
}

int main(int argc, char **argv)
{
    yyjson_read_err rerr;
    if (argc != 2) {
        fprintf(stderr, "usage: grants_unit defaults.json\n");
        return 2;
    }
    g_defaults = yyjson_read_file(argv[1], 0, NULL, &rerr);
    if (!g_defaults) {
        fprintf(stderr, "grants_unit: %s does not parse: %s\n", argv[1], rerr.msg);
        return 2;
    }
    check_apps();
    check_both_lists();
    check_unresolved();
    check_off();
    check_flags();
    check_set();
    check_env();
    if (failures) {
        fprintf(stderr, "grants_unit: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("PASS: grants unit: %d checks\n", checks);
    return 0;
}
