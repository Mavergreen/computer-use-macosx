/* The portable walk behind host detection; see host_walk.h. */

#include "host_walk.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_STEPS 64
#define MAX_DEPTH 3   /* a client's climb may pass one more tmux server, or two */

typedef struct {
    const host_os *os;
    host_found *out;
    size_t cap;
    char *reason;     /* the latest thing that went wrong or came up empty */
} walk;

static char *dup_str(const char *s)
{
    size_t n = strlen(s) + 1;
    char *r = malloc(n);
    if (r)
        memcpy(r, s, n);
    return r;
}

static void set_reason(walk *w, const char *msg)
{
    free(w->reason);
    w->reason = dup_str(msg);
}

static void say_s(walk *w, const char *fmt, const char *a)
{
    char buf[512];
    snprintf(buf, sizeof buf, fmt, a);
    set_reason(w, buf);
}

static void say_d(walk *w, const char *fmt, int num)
{
    char buf[512];
    snprintf(buf, sizeof buf, fmt, num);
    set_reason(w, buf);
}

static bool has_bundle(const host_found *f, const char *b)
{
    size_t i;
    for (i = 0; i < f->n; i++)
        if (strcmp(f->bundles[i], b) == 0)
            return true;
    return false;
}

/* takes ownership of b */
static void add_bundle(walk *w, char *b)
{
    host_found *f = w->out;
    if (!b)
        return;
    if (has_bundle(f, b)) {
        free(b);
        return;
    }
    if (f->n == w->cap) {
        size_t nc = w->cap ? w->cap * 2 : 4;
        char **nb = realloc(f->bundles, nc * sizeof *nb);
        if (!nb) {
            free(b);
            f->complete = false;
            return;
        }
        f->bundles = nb;
        w->cap = nc;
    }
    f->bundles[f->n++] = b;
}

/* "the WHAT of process PID could not be read", with ": WHY" when the read
   was refused rather than the process gone */
static void say_unread(walk *w, const char *what, int pid, const char *why)
{
    char buf[512];
    w->out->complete = false;
    if (why)
        snprintf(buf, sizeof buf, "the %s of process %d could not be read: %s",
                 what, pid, why);
    else
        snprintf(buf, sizeof buf, "the %s of process %d could not be read",
                 what, pid);
    set_reason(w, buf);
}

/* Whether pid is a tmux server. *failed is set, with the reason given,
   when a read it needed was refused or its parent is gone. */
static bool is_tmux_server(walk *w, int pid, bool *failed)
{
    const host_os *os = w->os;
    char nm[256];
    const char *why = NULL;
    int pp;
    *failed = false;
    if (!os->name(os->ctx, pid, nm, sizeof nm, &why)) {
        if (why) {
            *failed = true;
            say_unread(w, "name", pid, why);
        }
        return false;
    }
    if (strcmp(nm, "tmux") != 0)
        return false;
    if (!os->parent(os->ctx, pid, &pp, &why)) {
        *failed = true;
        say_unread(w, "parent", pid, why);
        return false;
    }
    if (pp == 1)
        return true;
    if (!os->name(os->ctx, pp, nm, sizeof nm, &why)) {
        if (why) {
            *failed = true;
            say_unread(w, "name", pp, why);
        }
        return false;
    }
    return strcmp(nm, "launchd") == 0;
}

static void climb(walk *w, int pid, int depth);

/* One line of list-panes output: "<tty> <session>". The session is
   whatever follows the first space. Returns a malloc'd name or NULL. */
static char *session_of(const char *panes, const char *tty)
{
    size_t tl = strlen(tty);
    const char *p = panes;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        if (len > tl && strncmp(p, tty, tl) == 0 && p[tl] == ' ') {
            char *s = malloc(len - tl);
            if (!s)
                return NULL;
            memcpy(s, p + tl + 1, len - tl - 1);
            s[len - tl - 1] = '\0';
            return s;
        }
        p += len + (eol ? 1 : 0);
    }
    return NULL;
}

static void through_tmux(walk *w, int server, const char *tty, int depth)
{
    const host_os *os = w->os;
    const char *why = "no reason given";
    const char *a1[] = {"list-panes", "-a", "-F",
                        "#{pane_tty} #{session_name}", NULL};
    char *panes, *session, *clients, *p;
    const char *a2[6];

    if (depth >= MAX_DEPTH) {
        w->out->complete = false;
        set_reason(w, "gave up: tmux servers nested too deeply");
        return;
    }
    if (!tty[0]) {
        w->out->complete = false;
        set_reason(w, "no terminal found between the engine and the tmux server");
        return;
    }
    panes = os->tmux(os->ctx, server, a1, &why);
    if (!panes) {
        w->out->complete = false;
        say_s(w, "the tmux query for panes failed: %s", why);
        return;
    }
    session = session_of(panes, tty);
    free(panes);
    if (!session) {
        w->out->complete = false;
        say_s(w, "tmux does not list %s as one of its panes", tty);
        return;
    }
    a2[0] = "list-clients"; a2[1] = "-t"; a2[2] = session;
    a2[3] = "-F"; a2[4] = "#{client_pid}"; a2[5] = NULL;
    clients = os->tmux(os->ctx, server, a2, &why);
    if (!clients) {
        w->out->complete = false;
        say_s(w, "the tmux query for clients failed: %s", why);
        free(session);
        return;
    }
    {
        size_t before = w->out->n;
        int seen = 0, skipped = 0;
        p = clients;
        while (*p) {
            char *end;
            long v;
            if (*p == '\n') {
                p++;
                continue;
            }
            errno = 0;
            v = strtol(p, &end, 10);
            if (end == p || errno != 0 || v <= 1 || v > INT_MAX ||
                (*end != '\n' && *end != '\0')) {
                skipped++;
                while (*p && *p != '\n')
                    p++;
                continue;
            }
            p = end;
            seen++;
            climb(w, (int)v, depth + 1);
        }
        if (skipped) {
            w->out->complete = false;
            if (seen == 0)
                set_reason(w, "tmux printed a client that is not a process "
                           "id");
        }
        if (seen == 0 && !skipped)
            say_s(w, "no client is attached to tmux session %s", session);
        else if (seen > 0 && w->out->n == before &&
                 (w->out->complete || !w->reason))
            say_s(w, "no app among the ancestors of the clients of tmux "
                  "session %s", session);
    }
    free(clients);
    free(session);
}

static void climb(walk *w, int pid, int depth)
{
    const host_os *os = w->os;
    char tty[256];
    int steps;

    tty[0] = '\0';
    for (steps = 0; steps < MAX_STEPS; steps++) {
        bool failed;
        char *app;
        const char *why;
        int pp;

        if (pid <= 1) {
            set_reason(w, "no app among the ancestors");
            return;
        }
        app = os->regular_app(os->ctx, pid);
        if (app) {
            add_bundle(w, app);
            return;
        }
        if (is_tmux_server(w, pid, &failed)) {
            through_tmux(w, pid, tty, depth);
            return;
        }
        if (failed)
            return;
        {
            /* the last one seen is the nearest the server */
            char t[256];
            if (os->tty(os->ctx, pid, t, sizeof t))
                snprintf(tty, sizeof tty, "%s", t);
        }
        why = NULL;
        if (!os->parent(os->ctx, pid, &pp, &why)) {
            say_unread(w, "parent", pid, why);
            return;
        }
        pid = pp;
    }
    w->out->complete = false;
    say_d(w, "gave up after %d steps up the process tree", MAX_STEPS);
}

void host_find(const host_os *os, int self_pid, host_found *out)
{
    walk w;
    memset(out, 0, sizeof *out);
    out->complete = true;
    w.os = os;
    w.out = out;
    w.cap = 0;
    w.reason = NULL;
    climb(&w, self_pid, 0);
    if (out->n == 0) {
        out->reason = w.reason ? w.reason
                      : dup_str("no app among the ancestors");
    } else {
        free(w.reason);
    }
}

bool host_from_override(const char *env, host_found *out)
{
    walk w;
    const char *p;
    size_t any = 0;

    if (!env)
        return false;
    for (p = env; *p; p++)
        if (*p != ' ' && *p != '\t' && *p != ',')
            any = 1;
    if (!any)
        return false;
    memset(out, 0, sizeof *out);
    out->complete = true;
    w.os = NULL;
    w.out = out;
    w.cap = 0;
    w.reason = NULL;
    p = env;
    while (*p) {
        const char *s = p, *e;
        char *item;
        while (*p && *p != ',')
            p++;
        e = p;
        if (*p)
            p++;
        while (s < e && (*s == ' ' || *s == '\t'))
            s++;
        while (e > s && (e[-1] == ' ' || e[-1] == '\t'))
            e--;
        if (e == s)
            continue;
        item = malloc((size_t)(e - s) + 1);
        if (!item)
            continue;
        memcpy(item, s, (size_t)(e - s));
        item[e - s] = '\0';
        add_bundle(&w, item);
    }
    if (out->n == 1 && strcmp(out->bundles[0], "none") == 0) {
        host_found_free(out);
        memset(out, 0, sizeof *out);
        out->complete = true;
        out->reason = dup_str("turned off by CU_MAVERICKS_HOST=none");
    }
    return true;
}

void host_found_free(host_found *f)
{
    size_t i;
    for (i = 0; i < f->n; i++)
        free(f->bundles[i]);
    free(f->bundles);
    free(f->reason);
    memset(f, 0, sizeof *f);
}

void host_merge(host_found *known, const host_found *fresh)
{
    size_t i;
    if (fresh->complete) {
        walk w;
        host_found next;
        memset(&next, 0, sizeof next);
        w.os = NULL; w.out = &next; w.cap = 0; w.reason = NULL;
        for (i = 0; i < fresh->n; i++)
            add_bundle(&w, dup_str(fresh->bundles[i]));
        next.complete = true;
        next.reason = fresh->n == 0 && fresh->reason
                      ? dup_str(fresh->reason) : NULL;
        host_found_free(known);
        *known = next;
        return;
    }
    {
        walk w;
        w.os = NULL; w.out = known; w.cap = known->n; w.reason = NULL;
        for (i = 0; i < fresh->n; i++)
            add_bundle(&w, dup_str(fresh->bundles[i]));
        known->complete = false;
        if (known->n == 0) {
            free(known->reason);
            known->reason = fresh->reason ? dup_str(fresh->reason) : NULL;
        } else {
            free(known->reason);
            known->reason = NULL;
        }
    }
}
