//go:build cgo && (windows || darwin || (linux && !quevu_nogui))

/* qw_shared - the two lanes between the program and the engine. See qw.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qw.h"

#ifdef _WIN32
#include <windows.h>
typedef SRWLOCK            lock_t;
typedef CONDITION_VARIABLE cond_t;
#define lock_init(l) InitializeSRWLock(l)
#define cond_init(c) InitializeConditionVariable(c)
#define lock(l) AcquireSRWLockExclusive(l)
#define unlock(l) ReleaseSRWLockExclusive(l)
#define cond_wait(c, l) SleepConditionVariableSRW(c, l, INFINITE, 0)
#define cond_wake(c) WakeAllConditionVariable(c)
#define lock_done(l) ((void)0)
#define cond_done(c) ((void)0)
#else
#include <pthread.h>
typedef pthread_mutex_t lock_t;
typedef pthread_cond_t  cond_t;
#define lock_init(l) pthread_mutex_init(l, NULL)
#define cond_init(c) pthread_cond_init(c, NULL)
#define lock(l) pthread_mutex_lock(l)
#define unlock(l) pthread_mutex_unlock(l)
#define cond_wait(c, l) pthread_cond_wait(c, l)
#define cond_wake(c) pthread_cond_broadcast(c)
#define lock_done(l) pthread_mutex_destroy(l)
#define cond_done(c) pthread_cond_destroy(c)
#endif

typedef struct event {
    struct event *next;
    qw_event      ev;
} event;

struct qw_web {
    quevu_guest table;
    char       *home, *script, *data;
    int         serves, devtools;
    void       *native;

    lock_t   mu; /* everything below */
    cond_t   arrived;
    qw_cmd  *cmds, **cmds_end;
    event   *events, **events_end;
    void    *engine; /* null: not there, or not any more */
    int      ended;
    uint64_t last_id;
};

/* ---- memory ---- */

static void *there(void *p)
{
    if (!p) {
        fputs("quevu-webview: out of memory\n", stderr);
        abort();
    }
    return p;
}

void *qw_alloc(size_t n)
{
    return there(calloc(1, n ? n : 1));
}

void *qw_grow(void *p, size_t n)
{
    return there(realloc(p, n ? n : 1));
}

static void *copy(const void *p, size_t n)
{
    char *out = qw_alloc(n + 1);
    if (n)
        memcpy(out, p, n);
    return out;
}

char *qw_dup(const char *s)
{
    return copy(s, s ? strlen(s) : 0);
}

void qw_put(qw_buf *b, const void *p, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        b->cap = (b->n + n + 1) * 2;
        b->p = qw_grow(b->p, b->cap);
    }
    if (n)
        memcpy(b->p + b->n, p, n);
    b->n += n;
    b->p[b->n] = 0;
}

void qw_puts(qw_buf *b, const char *s)
{
    qw_put(b, s, strlen(s));
}

char *qw_take(qw_buf *b)
{
    char *p;
    qw_put(b, "", 0);
    p = b->p;
    memset(b, 0, sizeof *b);
    return p;
}

/* ---- down ---- */

void qw_cmd_free(qw_cmd *c)
{
    free(c->text);
    free(c->headers);
    free(c->body);
    free(c);
}

static void post(qw_web *w, qw_cmd *c)
{
    lock(&w->mu);
    *w->cmds_end = c;
    w->cmds_end = &c->next;
    if (w->engine)
        qw_port_wake(w->engine);
    unlock(&w->mu);
}

qw_cmd *qw_drain(qw_web *w)
{
    qw_cmd *all;
    lock(&w->mu);
    all = w->cmds;
    w->cmds = NULL;
    w->cmds_end = &w->cmds;
    unlock(&w->mu);
    return all;
}

void qw_attach(qw_web *w, void *engine)
{
    lock(&w->mu);
    w->engine = engine;
    if (w->cmds)
        qw_port_wake(engine);
    unlock(&w->mu);
}

void qw_detach(qw_web *w)
{
    lock(&w->mu);
    w->engine = NULL;
    unlock(&w->mu);
}

static qw_cmd *cmd_of(int kind, const char *text)
{
    qw_cmd *c = qw_alloc(sizeof *c);
    c->kind = kind;
    c->text = qw_dup(text);
    return c;
}

void qw_navigate(qw_web *w, const char *url)
{
    post(w, cmd_of(QW_NAVIGATE, url));
}

void qw_eval(qw_web *w, const char *js)
{
    post(w, cmd_of(QW_EVAL, js));
}

void qw_reply(qw_web *w, uint64_t id, int status, const char *reason, const char *headers, const void *body,
              size_t nbody)
{
    qw_cmd *c = cmd_of(QW_REPLY, reason);
    c->id = id;
    c->status = status;
    c->headers = qw_dup(headers);
    c->body = copy(body, nbody);
    c->nbody = nbody;
    post(w, c);
}

/*
 * Android has no protocols of a program's own: there the pages live at an
 * address of https that no network has, which the WebView asks the program
 * for. servedOrigin in webview.go says the same.
 */
#ifdef __ANDROID__
#define ORIGIN "https://%s.localhost"
#define FIRST "https://quevu.localhost"
#else
#define ORIGIN "%s://app"
#define FIRST "quevu://app"
#endif

static char the_scheme[64] = "quevu", the_origin[80] = FIRST;

void qw_set_scheme(const char *name)
{
    snprintf(the_scheme, sizeof the_scheme, "%s", name);
    snprintf(the_origin, sizeof the_origin, ORIGIN, name);
}

const char *qw_scheme(void)
{
    return the_scheme;
}

const char *qw_origin(void)
{
    return the_origin;
}

/* ---- up ---- */

void qw_event_free(qw_event *ev)
{
    free(ev->a);
    free(ev->b);
    free(ev->headers);
    free(ev->body);
    memset(ev, 0, sizeof *ev);
}

static uint64_t emit(qw_web *w, qw_event ev)
{
    event *e = qw_alloc(sizeof *e);
    lock(&w->mu);
    ev.id = ++w->last_id;
    e->ev = ev;
    *w->events_end = e;
    w->events_end = &e->next;
    cond_wake(&w->arrived);
    unlock(&w->mu);
    return ev.id;
}

uint64_t qw_emit_request(qw_web *w, char *method, char *url, char *headers, void *body, size_t nbody, int vetted)
{
    qw_event ev = {QW_EV_REQUEST, 0, method, url, headers, body, nbody, vetted};
    return emit(w, ev);
}

void qw_emit_message(qw_web *w, char *text, char *url)
{
    qw_event ev = {QW_EV_MESSAGE, 0, text, url, NULL, NULL, 0, 1};
    emit(w, ev);
}

void qw_emit_away(qw_web *w, char *url, int what)
{
    qw_event ev = {QW_EV_AWAY, 0, url, NULL, NULL, NULL, 0, 1, what};
    emit(w, ev);
}

int qw_is_own(const char *url)
{
    size_t n = strlen(the_origin);
    return url && !strncmp(url, the_origin, n) && (!url[n] || strchr("/?#", url[n]));
}

int qw_is_written(const char *url, int wider)
{
    if (!url)
        return 0;
    if (!strncmp(url, "about:", 6))
        return 1;
    return wider && (!strncmp(url, "data:", 5) || !strncmp(url, "blob:", 5));
}

void qw_wait(qw_web *w, qw_event *out)
{
    event *e = NULL;
    memset(out, 0, sizeof *out);
    lock(&w->mu);
    while (!w->events && !w->ended)
        cond_wait(&w->arrived, &w->mu);
    /* Once the tab is over nobody waits for an answer any more. */
    if (!w->ended) {
        e = w->events;
        w->events = e->next;
        if (!w->events)
            w->events_end = &w->events;
    }
    unlock(&w->mu);
    if (e) {
        *out = e->ev;
        free(e);
    }
}

void qw_end(qw_web *w)
{
    lock(&w->mu);
    w->ended = 1;
    cond_wake(&w->arrived);
    unlock(&w->mu);
}

/* ---- the whole ---- */

qw_web *qw_new(const char *home, const char *script, const char *data, int serves, int devtools)
{
    qw_web *w = qw_alloc(sizeof *w);
    w->home = qw_dup(home);
    w->script = qw_dup(script);
    w->data = qw_dup(data);
    w->serves = serves;
    w->devtools = devtools;
    lock_init(&w->mu);
    cond_init(&w->arrived);
    w->cmds_end = &w->cmds;
    w->events_end = &w->events;
    w->table.size = sizeof w->table;
    w->table.ctx = w;
    qw_engine(&w->table);
    return w;
}

void qw_free(qw_web *w)
{
    qw_cmd *c = w->cmds, *nc;
    event  *e = w->events, *ne;
    for (; c; c = nc) {
        nc = c->next;
        qw_cmd_free(c);
    }
    for (; e; e = ne) {
        ne = e->next;
        qw_event_free(&e->ev);
        free(e);
    }
    cond_done(&w->arrived);
    lock_done(&w->mu);
    free(w->home);
    free(w->script);
    free(w->data);
    free(w);
}

quevu_guest *qw_table(qw_web *w)
{
    return &w->table;
}

const char *qw_home(const qw_web *w)
{
    return w->home;
}

const char *qw_script(const qw_web *w)
{
    return w->script;
}

const char *qw_data(const qw_web *w)
{
    return w->data;
}

int qw_serves(const qw_web *w)
{
    return w->serves;
}

int qw_devtools(const qw_web *w)
{
    return w->devtools;
}

void **qw_native(qw_web *w)
{
    return &w->native;
}
