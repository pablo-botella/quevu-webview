/*
 * qw.h - a page of the web as the guest of a quevu tab.
 *
 * Two lanes, as in the window itself. What the program asks goes down: a
 * command is queued, the thread of the window is woken, and nobody waits.
 * What the page asks comes up: an event is queued, and a thread of the
 * program that was waiting in qw_wait takes it. The C never calls Go.
 *
 * qw_shared.c holds the lanes and knows nothing about any system. One
 * file per system holds the engine: qw_windows.c, qw_linux.c,
 * qw_darwin.m.
 */
#ifndef QW_H
#define QW_H

#include <stddef.h>
#include <stdint.h>

#include "quevu_guest.h"

/* What create returns when there is no web engine on the machine. */
#define QW_NO_ENGINE 1
/* And when there is one that does not answer. */
#define QW_NO_ANSWER 2


typedef struct qw_web qw_web;

/* ---- the side of the program ---- */

enum {
    QW_EV_END,     /* nothing more will come                              */
    QW_EV_REQUEST, /* id, a: method, b: url, headers, body: wants a reply */
    QW_EV_MESSAGE, /* a: text, b: url of the page that sent it            */
    QW_EV_AWAY     /* a: an address the tab did not follow, what: why     */
};

/* Why an address was not followed. What in webview.go says the same. */
enum {
    QW_AWAY_PAGE,    /* the tab was sent to a page of others */
    QW_AWAY_WINDOW,  /* a page asked for another window       */
    QW_AWAY_RESOURCE /* a page asked for something of others  */
};

typedef struct qw_event {
    int      kind;
    uint64_t id;
    char    *a, *b;
    char    *headers; /* "Name: value\n" for each */
    void    *body;
    size_t   nbody;
    int      vetted; /* the engine knows it comes from the program */
    int      what;   /* of QW_EV_AWAY */
} qw_event;

/*
 * home is the first page; script runs in every page before its own;
 * data is the folder for what pages leave behind; serves says that
 * qw_origin is answered by the program. Everything is copied.
 */
qw_web      *qw_new(const char *home, const char *script, const char *data, int serves, int devtools);
quevu_guest *qw_table(qw_web *w);
/* Waits for what comes next, whose strings the caller frees with qw_event_free. */
void         qw_wait(qw_web *w, qw_event *out);
void         qw_event_free(qw_event *ev);
/* The tab is over: wakes whoever waits. */
void         qw_end(qw_web *w);
void         qw_free(qw_web *w);

void qw_navigate(qw_web *w, const char *url);
void qw_eval(qw_web *w, const char *js);
/*
 * Answers a request. If it is no longer there, nothing happens. With status
 * 0 there is no answer: it was for a page, and the tab stays where it was.
 */
void qw_reply(qw_web *w, uint64_t id, int status, const char *reason, const char *headers, const void *body,
              size_t nbody);
/*
 * Where the pages the program serves itself live: a protocol of its own,
 * "quevu" unless it is told another name before anything else, and one
 * host. There is no such place on any network: the engine is told to ask
 * here instead.
 */
void        qw_set_scheme(const char *name);
const char *qw_scheme(void);
const char *qw_origin(void);

/* ---- between qw_shared.c and the engine ---- */

enum { QW_NAVIGATE, QW_EVAL, QW_REPLY };

typedef struct qw_cmd {
    struct qw_cmd *next;
    int      kind;
    uint64_t id;
    int      status;
    char    *text;    /* the url, the script or the reason */
    char    *headers; /* "Name: value\n" for each          */
    void    *body;
    size_t   nbody;
} qw_cmd;

/* What the engine is started with. */
const char *qw_home(const qw_web *w);
const char *qw_script(const qw_web *w);
const char *qw_data(const qw_web *w);
int         qw_serves(const qw_web *w);
int         qw_devtools(const qw_web *w);
/* What the engine keeps of its own for this tab; null to begin with. */
void      **qw_native(qw_web *w);

/*
 * The engine is there, and engine is what qw_port_wake will be given from
 * any thread, until qw_detach returns. Commands that came before wait.
 */
void    qw_attach(qw_web *w, void *engine);
void    qw_detach(qw_web *w);
void    qw_port_wake(void *engine);
/* On the thread of the window: everything queued, in order. */
qw_cmd *qw_drain(qw_web *w);
void    qw_cmd_free(qw_cmd *c);

/* These take what they are given. request returns the id to answer to. */
uint64_t qw_emit_request(qw_web *w, char *method, char *url, char *headers, void *body, size_t nbody, int vetted);
void     qw_emit_message(qw_web *w, char *text, char *url);
void     qw_emit_away(qw_web *w, char *url, int what);

/*
 * Whether an address is of the program, and whether it is one a page
 * writes itself (about:, and with wider, data: and blob: too). A tab of
 * the program follows no other.
 */
int qw_is_own(const char *url);
int qw_is_written(const char *url, int wider);

/* Fills in the functions of the table. */
void qw_engine(quevu_guest *table);

/* Memory; they end the program if there is none left. */
void *qw_alloc(size_t n); /* zeroed */
void *qw_grow(void *p, size_t n);
char *qw_dup(const char *s); /* null gives "" */

/* A string that grows. */
typedef struct qw_buf {
    char  *p;
    size_t n, cap;
} qw_buf;
void  qw_put(qw_buf *b, const void *p, size_t n);
void  qw_puts(qw_buf *b, const char *s);
char *qw_take(qw_buf *b); /* ended with a NUL; never null */

#endif /* QW_H */
