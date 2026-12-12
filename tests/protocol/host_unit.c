/* Unit checks for src/host_walk.c over a fake process table and a fake
   tmux. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/host_walk.h"

static int failures, checks;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) {
        failures++;
        fprintf(stderr, "host: FAIL %s\n", what);
    }
}

typedef struct {
    int pid, ppid;
    const char *name, *bundle, *tty;
} proc;

typedef struct {
    const char *key;      /* the argv joined by spaces */
    const char *out;      /* NULL: fail with why */
    const char *why;
} reply;

typedef struct {
    const proc *procs;
    size_t nprocs;
    const reply *replies;
    size_t nreplies;
    int vanish_pid;       /* parent() fails for this pid; 0 for none */
    int refuse_pid;       /* parent() is refused for this pid; 0 for none */
} world;

static const proc *find(const world *w, int pid)
{
    size_t i;
    for (i = 0; i < w->nprocs; i++)
        if (w->procs[i].pid == pid)
            return &w->procs[i];
    return NULL;
}

static bool f_parent(void *ctx, int pid, int *ppid, const char **why)
{
    const world *w = ctx;
    const proc *p = find(w, pid);
    if (pid == w->refuse_pid) {
        *why = "not permitted";
        return false;
    }
    if (!p || pid == w->vanish_pid)
        return false;
    *ppid = p->ppid;
    return true;
}

static bool f_name(void *ctx, int pid, char *buf, size_t n, const char **why)
{
    (void)why;
    const proc *p = find(ctx, pid);
    if (!p || !p->name)
        return false;
    snprintf(buf, n, "%s", p->name);
    return true;
}

static char *dup(const char *s)
{
    char *r = malloc(strlen(s) + 1);
    strcpy(r, s);
    return r;
}

static char *f_app(void *ctx, int pid)
{
    const proc *p = find(ctx, pid);
    return p && p->bundle ? dup(p->bundle) : NULL;
}

static bool f_tty(void *ctx, int pid, char *buf, size_t n)
{
    const proc *p = find(ctx, pid);
    if (!p || !p->tty)
        return false;
    snprintf(buf, n, "%s", p->tty);
    return true;
}

static char *f_tmux(void *ctx, int server_pid, const char *const *argv,
                    const char **why)
{
    const world *w = ctx;
    char key[256] = "";
    size_t i;
    (void)server_pid;
    for (i = 0; argv[i]; i++) {
        if (i)
            strcat(key, " ");
        strcat(key, argv[i]);
    }
    for (i = 0; i < w->nreplies; i++)
        if (strcmp(w->replies[i].key, key) == 0) {
            if (w->replies[i].out)
                return dup(w->replies[i].out);
            *why = w->replies[i].why;
            return NULL;
        }
    *why = "unexpected query";
    return NULL;
}

static host_os os_for(world *w)
{
    host_os os;
    os.ctx = w;
    os.parent = f_parent;
    os.name = f_name;
    os.regular_app = f_app;
    os.tty = f_tty;
    os.tmux = f_tmux;
    return os;
}

#define NELEM(a) (sizeof(a) / sizeof((a)[0]))
#define ITERM "dev.mavergreen.iterm2.app"
#define PANES "list-panes -a -F #{pane_tty} #{session_name}"
#define CLIENTS "list-clients -t claudes -F #{client_pid}"

static host_found run(world *w, int self)
{
    host_os os = os_for(w);
    host_found f;
    host_find(&os, self, &f);
    return f;
}

static int has(const char *s, const char *word)
{
    return s && strstr(s, word) != NULL;
}

static void expect(const host_found *f, size_t n, const char *b0,
                   const char *b1, int complete, const char *word,
                   const char *what)
{
    int ok = f->n == n && f->complete == (bool)complete;
    if (ok && n > 0)
        ok = strcmp(f->bundles[0], b0) == 0;
    if (ok && n > 1)
        ok = strcmp(f->bundles[1], b1) == 0;
    if (ok && n == 0 && word)
        ok = has(f->reason, word);
    check(ok, what);
}

static const proc chain[] = {
    {500, 400, "engine", NULL, NULL},
    {400, 300, "zsh", NULL, NULL},
    {300, 200, "login", NULL, NULL},
    {200, 1, "iTerm2", ITERM, NULL},
};

static const proc helper[] = {
    {500, 450, "engine", NULL, NULL},
    {450, 200, "helper", NULL, NULL},
    {200, 1, "Client", "com.example.Client", NULL},
};

static const proc tmuxw[] = {
    {500, 480, "engine", NULL, NULL},
    {480, 470, "claude", NULL, NULL},
    {470, 460, "zsh", NULL, "/dev/ttys022"},
    {460, 1, "tmux", NULL, NULL},
    {94733, 94700, "zsh", NULL, "/dev/ttys003"},
    {94700, 200, "login", NULL, NULL},
    {200, 1, "iTerm2", ITERM, NULL},
    {95000, 95001, "zsh", NULL, NULL},
    {95001, 210, "login", NULL, NULL},
    {210, 1, "Terminal", "com.apple.Terminal", NULL},
};

static const reply panes_ok = {PANES,
    "/dev/ttys022 claudes\n/dev/ttys003 linuxize\n", NULL};

static void t_direct(void)
{
    world w = {chain, NELEM(chain), NULL, 0, 0, 0};
    host_found f = run(&w, 500);
    expect(&f, 1, ITERM, NULL, 1, NULL, "direct_terminal");
    host_found_free(&f);
}

static void t_helpers(void)
{
    world w = {helper, NELEM(helper), NULL, 0, 0, 0};
    host_found f = run(&w, 500);
    expect(&f, 1, "com.example.Client", NULL, 1, NULL, "skips_helpers");
    host_found_free(&f);
}

static void t_tmux_one(void)
{
    reply r[2];
    world w;
    host_found f;
    r[0] = panes_ok;
    r[1].key = CLIENTS; r[1].out = "94733\n"; r[1].why = NULL;
    w.procs = tmuxw; w.nprocs = NELEM(tmuxw);
    w.replies = r; w.nreplies = 2; w.vanish_pid = 0;
    f = run(&w, 500);
    expect(&f, 1, ITERM, NULL, 1, NULL, "tmux_one_client");
    host_found_free(&f);
}

static void t_two(void)
{
    reply r[2];
    world w;
    host_found f;
    r[0] = panes_ok;
    r[1].key = CLIENTS; r[1].out = "94733\n95000\n"; r[1].why = NULL;
    w.procs = tmuxw; w.nprocs = NELEM(tmuxw);
    w.replies = r; w.nreplies = 2; w.vanish_pid = 0;
    f = run(&w, 500);
    expect(&f, 2, ITERM, "com.apple.Terminal", 1, NULL, "two_clients");
    host_found_free(&f);
}

static void t_tmux_fails(void)
{
    reply r[1];
    world w;
    host_found f;
    r[0].key = PANES; r[0].out = NULL; r[0].why = "timed out";
    w.procs = tmuxw; w.nprocs = NELEM(tmuxw);
    w.replies = r; w.nreplies = 1; w.vanish_pid = 0;
    f = run(&w, 500);
    expect(&f, 0, NULL, NULL, 0, "tmux", "tmux_fails incomplete");
    check(has(f.reason, "timed out"), "tmux_fails reason says why");
    host_found_free(&f);
}

static void t_detached(void)
{
    reply r[2];
    world w;
    host_found f;
    r[0] = panes_ok;
    r[1].key = CLIENTS; r[1].out = ""; r[1].why = NULL;
    w.procs = tmuxw; w.nprocs = NELEM(tmuxw);
    w.replies = r; w.nreplies = 2; w.vanish_pid = 0;
    f = run(&w, 500);
    expect(&f, 0, NULL, NULL, 1, "no client", "detached_empties");
    check(has(f.reason, "claudes"), "detached reason names the session");
    host_found_free(&f);
}

static void t_nearest_tty(void)
{
    static const proc p[] = {
        {500, 480, "engine", NULL, "/dev/ttys099"},
        {480, 470, "claude", NULL, NULL},
        {470, 460, "zsh", NULL, "/dev/ttys022"},
        {460, 1, "tmux", NULL, NULL},
        {94733, 200, "zsh", NULL, NULL},
        {200, 1, "iTerm2", ITERM, NULL},
    };
    reply r[2];
    world w;
    host_found f;
    r[0] = panes_ok;
    r[1].key = CLIENTS; r[1].out = "94733\n"; r[1].why = NULL;
    w.procs = p; w.nprocs = NELEM(p);
    w.replies = r; w.nreplies = 2; w.vanish_pid = 0;
    f = run(&w, 500);
    expect(&f, 1, ITERM, NULL, 1, NULL, "tty nearest the server wins");
    host_found_free(&f);
}

static void t_bad_client(void)
{
    reply r[2];
    world w;
    host_found f;
    r[0] = panes_ok;
    r[1].key = CLIENTS; r[1].out = "94733\nbogus\n"; r[1].why = NULL;
    w.procs = tmuxw; w.nprocs = NELEM(tmuxw);
    w.replies = r; w.nreplies = 2; w.vanish_pid = 0;
    f = run(&w, 500);
    expect(&f, 1, ITERM, NULL, 0, NULL, "unparsable client pid is incomplete");
    host_found_free(&f);
}

static void t_ssh(void)
{
    static const proc p[] = {
        {500, 400, "engine", NULL, NULL},
        {400, 300, "zsh", NULL, "/dev/ttys001"},
        {300, 1, "sshd", NULL, NULL},
    };
    world w = {p, NELEM(p), NULL, 0, 0, 0};
    host_found f = run(&w, 500);
    expect(&f, 0, NULL, NULL, 1, "no app", "ssh_no_app");
    host_found_free(&f);
}

static void t_vanish(void)
{
    world w = {chain, NELEM(chain), NULL, 0, 300, 0};
    host_found f = run(&w, 500);
    expect(&f, 0, NULL, NULL, 0, NULL, "parent_vanishes");
    check(has(f.reason, "process 300"), "parent_vanishes reason names the pid");
    host_found_free(&f);
}

static void t_refused(void)
{
    world w = {chain, NELEM(chain), NULL, 0, 0, 300};
    host_found f = run(&w, 500);
    expect(&f, 0, NULL, NULL, 0, "not permitted", "parent_refused");
    check(has(f.reason, "process 300"), "parent_refused reason names the pid");
    host_found_free(&f);
}

static void t_cycle(void)
{
    static const proc p[] = {
        {500, 600, "engine", NULL, NULL},
        {600, 601, "a", NULL, NULL},
        {601, 600, "b", NULL, NULL},
    };
    world w = {p, NELEM(p), NULL, 0, 0, 0};
    host_found f = run(&w, 500);
    expect(&f, 0, NULL, NULL, 0, "64 steps", "cycle_guard");
    host_found_free(&f);
}

static void t_override(void)
{
    host_found f;
    check(host_from_override(" a , b,,", &f), "override: list taken");
    expect(&f, 2, "a", "b", 1, NULL, "override_parsing list");
    host_found_free(&f);
    check(host_from_override("none", &f), "override: none taken");
    expect(&f, 0, NULL, NULL, 1, "CU_MAVERICKS_HOST=none", "override none");
    host_found_free(&f);
    check(host_from_override(" none ", &f), "override: ' none ' taken");
    expect(&f, 0, NULL, NULL, 1, "CU_MAVERICKS_HOST=none",
           "override ' none ' trims to the off switch");
    host_found_free(&f);
    check(host_from_override("None", &f), "override: None taken");
    expect(&f, 1, "None", NULL, 1, NULL, "override None is a bundle id");
    host_found_free(&f);
    check(host_from_override("none,a", &f), "override: none,a taken");
    expect(&f, 2, "none", "a", 1, NULL, "override none,a is two bundles");
    host_found_free(&f);
    check(!host_from_override(",", &f), "override: comma walks");
    check(!host_from_override("", &f), "override: empty walks");
    check(!host_from_override(NULL, &f), "override: NULL walks");
}

static host_found make(const char *a, const char *b, int complete,
                       const char *reason)
{
    host_found f;
    f.n = 0;
    f.bundles = malloc(2 * sizeof(char *));
    if (a) f.bundles[f.n++] = dup(a);
    if (b) f.bundles[f.n++] = dup(b);
    f.complete = complete;
    f.reason = reason ? dup(reason) : NULL;
    return f;
}

static void t_merge(void)
{
    host_found k, fr;

    k = make("a", NULL, 1, NULL);
    fr = make("b", NULL, 0, NULL);
    host_merge(&k, &fr);
    expect(&k, 2, "a", "b", 0, NULL, "incomplete_keeps_set add");
    host_found_free(&k); host_found_free(&fr);

    k = make("a", NULL, 1, NULL);
    fr = make(NULL, NULL, 0, "the tmux query timed out");
    host_merge(&k, &fr);
    expect(&k, 1, "a", NULL, 0, NULL, "incomplete_keeps_set empty");
    host_found_free(&k); host_found_free(&fr);

    k = make("a", "b", 1, NULL);
    fr = make("b", NULL, 1, NULL);
    host_merge(&k, &fr);
    expect(&k, 1, "b", NULL, 1, NULL, "complete_replaces");
    host_found_free(&k); host_found_free(&fr);

    k = make("a", "b", 1, NULL);
    fr = make(NULL, NULL, 1, "no client is attached");
    host_merge(&k, &fr);
    expect(&k, 0, NULL, NULL, 1, "no client", "complete_replaces empty");
    host_found_free(&k); host_found_free(&fr);

    k = make(NULL, NULL, 0, "old");
    fr = make(NULL, NULL, 0, "new reason");
    host_merge(&k, &fr);
    check(has(k.reason, "new reason"), "merge: empty known follows fresh");
    host_found_free(&k); host_found_free(&fr);
}

int main(void)
{
    t_direct(); t_helpers(); t_tmux_one(); t_two(); t_tmux_fails();
    t_detached(); t_nearest_tty(); t_bad_client(); t_ssh(); t_vanish(); t_refused(); t_cycle(); t_override(); t_merge();
    if (failures) {
        fprintf(stderr, "host: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("PASS: host walk unit checks (%d)\n", checks);
    return 0;
}
