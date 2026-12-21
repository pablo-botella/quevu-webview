//go:build cgo && !android && !quevu_nogui

/*
 * qw_linux - the engine of Linux: WebKitGTK.
 *
 * It is not linked in, and building does not need its headers: it is
 * loaded when the first tab opens, as the window does with GTK, so a
 * program that carries this still starts where there is none. What is used
 * of it, and of the libraries under it, is declared here by hand. Version
 * 4.1 is looked for first, and 4.0, which is the same over an older
 * libsoup, after it. (The one called 6.0 is for GTK 4, and the window is
 * made with GTK 3.)
 *
 * Everything runs on the thread of the window.
 */
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "qw.h"

typedef int    gboolean;
typedef size_t gsize;
typedef ptrdiff_t gssize;
typedef void (*header_fn)(const char *name, const char *value, void *data);
typedef void (*scheme_fn)(void *request, void *data);

/* result, name, arguments */
#define SYMS(X) \
    X(unsigned, g_idle_add, (gboolean(*fn)(void *), void *data)) \
    X(unsigned long, g_signal_connect_data, \
      (void *obj, const char *signal, void (*fn)(void), void *data, void (*done)(void *, void *), int flags)) \
    X(void *, g_object_ref, (void *obj)) \
    X(void *, g_object_ref_sink, (void *obj)) \
    X(void, g_object_unref, (void *obj)) \
    X(void *, g_object_new, (gsize type, const char *first, ...)) \
    X(void *, g_object_get_data, (void *obj, const char *key)) \
    X(void, g_object_set_data, (void *obj, const char *key, void *data)) \
    X(void, g_free, (void *p)) \
    X(unsigned, g_io_error_quark, (void)) \
    X(void *, g_error_new_literal, (unsigned domain, int code, const char *message)) \
    X(void, g_error_free, (void *error)) \
    X(void *, g_malloc, (gsize n)) \
    X(gssize, g_input_stream_read, (void *stream, void *buf, gsize n, void *cancellable, void **error)) \
    X(void *, g_memory_input_stream_new_from_data, (const void *p, gssize n, void (*done)(void *))) \
    X(void, gtk_container_add, (void *container, void *widget)) \
    X(void, gtk_widget_show, (void *widget)) \
    X(void, gtk_widget_destroy, (void *widget)) \
    X(void, gtk_widget_grab_focus, (void *widget)) \
    X(gboolean, gtk_widget_is_focus, (void *widget)) \
    X(gboolean, gtk_widget_event, (void *widget, void *event)) \
    X(void *, gtk_get_current_event, (void)) \
    X(void, gdk_event_free, (void *event)) \
    X(void *, soup_message_headers_new, (int type)) \
    X(void, soup_message_headers_append, (void *headers, const char *name, const char *value)) \
    X(void, soup_message_headers_foreach, (void *headers, header_fn fn, void *data)) \
    X(char *, jsc_value_to_string, (void *value)) \
    X(void *, webkit_website_data_manager_new, (const char *first, ...)) \
    X(void *, webkit_website_data_manager_get_cookie_manager, (void *manager)) \
    X(void, webkit_cookie_manager_set_persistent_storage, (void *cookies, const char *file, int kind)) \
    X(void *, webkit_web_context_new_with_website_data_manager, (void *manager)) \
    X(void *, webkit_web_context_get_security_manager, (void *context)) \
    X(void, webkit_security_manager_register_uri_scheme_as_secure, (void *security, const char *scheme)) \
    X(void, webkit_security_manager_register_uri_scheme_as_cors_enabled, (void *security, const char *scheme)) \
    X(void, webkit_security_manager_register_uri_scheme_as_display_isolated, (void *security, const char *scheme)) \
    X(void, webkit_web_context_register_uri_scheme, \
      (void *context, const char *scheme, scheme_fn fn, void *data, void (*done)(void *))) \
    X(void *, webkit_uri_scheme_request_get_web_view, (void *request)) \
    X(const char *, webkit_uri_scheme_request_get_uri, (void *request)) \
    X(const char *, webkit_uri_scheme_request_get_http_method, (void *request)) \
    X(void *, webkit_uri_scheme_request_get_http_headers, (void *request)) \
    X(void *, webkit_uri_scheme_response_new, (void *stream, long long n)) \
    X(void, webkit_uri_scheme_response_set_status, (void *response, unsigned status, const char *reason)) \
    X(void, webkit_uri_scheme_response_set_content_type, (void *response, const char *type)) \
    X(void, webkit_uri_scheme_response_set_http_headers, (void *response, void *headers)) \
    X(void, webkit_uri_scheme_request_finish_with_response, (void *request, void *response)) \
    X(void, webkit_uri_scheme_request_finish_error, (void *request, void *error)) \
    X(void *, webkit_user_content_manager_new, (void)) \
    X(gboolean, webkit_user_content_manager_register_script_message_handler, (void *manager, const char *name)) \
    X(void, webkit_user_content_manager_add_script, (void *manager, void *script)) \
    X(void *, webkit_user_script_new, \
      (const char *source, int frames, int when, const char *const *allow, const char *const *block)) \
    X(void, webkit_user_script_unref, (void *script)) \
    X(void *, webkit_javascript_result_get_js_value, (void *result)) \
    X(gsize, webkit_web_view_get_type, (void)) \
    X(void *, webkit_web_view_get_settings, (void *view)) \
    X(void, webkit_settings_set_enable_developer_extras, (void *settings, gboolean on)) \
    X(void, webkit_settings_set_javascript_can_open_windows_automatically, (void *settings, gboolean on)) \
    X(void *, webkit_navigation_policy_decision_get_navigation_action, (void *decision)) \
    X(void, webkit_policy_decision_ignore, (void *decision)) \
    X(void, webkit_web_view_load_uri, (void *view, const char *uri)) \
    X(const char *, webkit_web_view_get_uri, (void *view)) \
    X(void *, webkit_navigation_action_get_request, (void *action)) \
    X(gboolean, webkit_navigation_action_is_user_gesture, (void *action)) \
    X(const char *, webkit_uri_request_get_uri, (void *request))
/* The same, for what not every version has. */
#define MAYBE(X)                                                                                        \
    X(void *, webkit_uri_scheme_request_get_http_body, (void *request))                                 \
    X(void, webkit_web_view_evaluate_javascript,                                                        \
      (void *view, const char *script, gssize n, const char *world, const char *source, void *cancel,   \
       void *done, void *data))                                                                         \
    X(void, webkit_web_view_run_javascript, (void *view, const char *script, void *cancel, void *done, void *data))

static struct {
#define X(result, name, args) result(*name) args;
    SYMS(X)
    MAYBE(X)
#undef X
} wk;

#define W(f) (*wk.f)
#define SIGNAL(obj, name, fn, e) \
    W(g_signal_connect_data)((obj), (name), (void (*)(void))(fn), engine_ref(e), engine_gone, 0)

static int loaded; /* 0: not tried; 1: there; -1: not there */

static int load(void)
{
    static const char *const names[] = {"libwebkit2gtk-4.1.so.0", "libwebkit2gtk-4.0.so.37"};
    size_t i;

    if (loaded)
        return loaded > 0;
    loaded = -1;
    for (i = 0; i < sizeof names / sizeof names[0]; i++) {
        void *lib = dlopen(names[i], RTLD_NOW);
        int   all = 1;
        if (!lib)
            continue;
        /* A name is looked for in everything the library brings along too. */
#define X(result, name, args)                        \
    *(void **)(&wk.name) = dlsym(lib, #name);        \
    all = all && wk.name;
        SYMS(X)
#undef X
#define X(result, name, args) *(void **)(&wk.name) = dlsym(lib, #name);
        MAYBE(X)
#undef X
        if (all && (wk.webkit_web_view_evaluate_javascript || wk.webkit_web_view_run_javascript)) {
            loaded = 1;
            return 1;
        }
        dlclose(lib);
    }
    return 0;
}

/* ---- the engine of a tab ---- */

/* A request of the page that waits for its answer. */
typedef struct pending {
    struct pending *next;
    uint64_t        id;
    void           *request;
} pending;

typedef struct engine {
    int      refs; /* the guest, the signals and the wakes on their way */
    qw_web  *web;  /* null once the guest is gone                       */
    void    *view;
    pending *waiting;
} engine;

static void *engine_ref(engine *e)
{
    __sync_add_and_fetch(&e->refs, 1);
    return e;
}

static void engine_unref(engine *e)
{
    if (__sync_sub_and_fetch(&e->refs, 1) == 0)
        free(e);
}

static void engine_gone(void *e, void *closure)
{
    (void)closure;
    engine_unref(e);
}

/* ---- what the page asks ---- */

static void put_header(const char *name, const char *value, void *p)
{
    qw_buf *out = p;
    qw_puts(out, name);
    qw_puts(out, ": ");
    qw_puts(out, value);
    qw_puts(out, "\n");
}

static void *read_body(void *request, size_t *n)
{
    void  *s = wk.webkit_uri_scheme_request_get_http_body ? W(webkit_uri_scheme_request_get_http_body)(request) : NULL;
    qw_buf out = {0};
    char   chunk[16384];
    gssize got;

    if (s) {
        while ((got = W(g_input_stream_read)(s, chunk, sizeof chunk, NULL, NULL)) > 0)
            qw_put(&out, chunk, (size_t)got);
        W(g_object_unref)(s);
    }
    *n = out.n;
    return qw_take(&out);
}

static void answer(void *request, int status, const char *reason, const char *headers, const void *body, size_t nbody)
{
    void *copy = NULL, *stream, *response, *hs = W(soup_message_headers_new)(1 /* of a response */);
    char *lines = qw_dup(headers), *line = lines, *end;

    if (nbody) {
        copy = W(g_malloc)(nbody);
        memcpy(copy, body, nbody);
    }
    stream = W(g_memory_input_stream_new_from_data)(copy, (gssize)nbody, wk.g_free);
    response = W(webkit_uri_scheme_response_new)(stream, (long long)nbody);
    W(g_object_unref)(stream);
    W(webkit_uri_scheme_response_set_status)(response, (unsigned)status, reason);
    for (; (end = strchr(line, '\n')) != NULL; line = end + 1) {
        char *value = strstr(line, ": ");
        *end = 0;
        if (!value)
            continue;
        *value = 0;
        value += 2;
        W(soup_message_headers_append)(hs, line, value);
        /* The engine wants to be told this one apart. */
        if (strcasecmp(line, "Content-Type") == 0)
            W(webkit_uri_scheme_response_set_content_type)(response, value);
    }
    free(lines);
    W(webkit_uri_scheme_response_set_http_headers)(response, hs); /* which are its own from here on */
    W(webkit_uri_scheme_request_finish_with_response)(request, response);
    W(g_object_unref)(response);
}

/*
 * A page asks for something of the origin of the program. It is written
 * down and goes up; the page waits, the window does not.
 */
static void on_request(void *request, void *data)
{
    void    *view = W(webkit_uri_scheme_request_get_web_view)(request);
    engine  *e = view ? W(g_object_get_data)(view, "quevu-webview") : NULL;
    void    *hs, *body;
    qw_buf   headers = {0};
    size_t   nbody = 0;
    pending *w;

    (void)data;
    if (!e || !e->web || !qw_serves(e->web)) {
        answer(request, 404, "Not Found", "", NULL, 0);
        return;
    }
    if ((hs = W(webkit_uri_scheme_request_get_http_headers)(request)) != NULL)
        W(soup_message_headers_foreach)(hs, put_header, &headers);
    body = read_body(request, &nbody);
    w = qw_alloc(sizeof *w);
    w->request = W(g_object_ref)(request);
    w->id = qw_emit_request(e->web, qw_dup(W(webkit_uri_scheme_request_get_http_method)(request)),
                            qw_dup(W(webkit_uri_scheme_request_get_uri)(request)), qw_take(&headers), body, nbody, 1);
    w->next = e->waiting;
    e->waiting = w;
}

/* A page called a function of the program. */
static void on_message(void *manager, void *result, void *data)
{
    engine *e = data;
    char   *text;
    (void)manager;
    if (!e->web)
        return;
    text = W(jsc_value_to_string)(W(webkit_javascript_result_get_js_value)(result));
    qw_emit_message(e->web, qw_dup(text), qw_dup(W(webkit_web_view_get_uri)(e->view)));
    W(g_free)(text);
}

/* How a request for a page ends when the tab is to stay where it was. */
#define NOT_FOLLOWED 19 /* G_IO_ERROR_CANCELLED */

static void drop(void *request)
{
    void *error = W(g_error_new_literal)(W(g_io_error_quark)(), NOT_FOLLOWED, "not followed");
    W(webkit_uri_scheme_request_finish_error)(request, error);
    W(g_error_free)(error);
}

/* A page that was not to be followed is no failure to show. */
static gboolean on_failed(void *view, int event, const char *uri, void *error, void *data)
{
    const struct {
        unsigned domain;
        int      code;
    } *why = error;
    (void)view, (void)event, (void)uri, (void)data;
    return why && why->domain == W(g_io_error_quark)() && why->code == NOT_FOLLOWED;
}

static const char *where(void *action)
{
    return W(webkit_uri_request_get_uri)(W(webkit_navigation_action_get_request)(action));
}

/*
 * A tab of the program, or a frame in it, goes to another page: one of the
 * program or one a page wrote itself, and no other. A link that asks for
 * another window opens none. The program is told of what is not followed.
 * WebKit does not say here whether it is the tab or a frame that goes; a
 * frame of others is refused before this by the policy the pages carry.
 */
static gboolean on_decide(void *view, void *decision, int type, void *data)
{
    engine     *e = data;
    const char *to;
    (void)view;
    if (!e->web || type > 1 /* an answer: not for us */)
        return 0;
    to = where(W(webkit_navigation_policy_decision_get_navigation_action)(decision));
    if (type == 0 && (qw_is_own(to) || qw_is_written(to, 1)))
        return 0;
    W(webkit_policy_decision_ignore)(decision);
    qw_emit_away(e->web, qw_dup(to), type == 1 ? QW_AWAY_WINDOW : QW_AWAY_PAGE);
    return 1;
}

/*
 * A page wants another window. In a tab of the program nothing opens, and
 * the program is told; in one of outside it gets this one, if the user
 * asked.
 */
static void *on_window(void *view, void *action, void *data)
{
    engine *e = data;
    if (!e->web)
        return NULL;
    if (qw_serves(e->web)) {
        qw_emit_away(e->web, qw_dup(where(action)), QW_AWAY_WINDOW);
        return NULL;
    }
    if (W(webkit_navigation_action_is_user_gesture)(action))
        W(webkit_web_view_load_uri)(view, W(webkit_uri_request_get_uri)(W(webkit_navigation_action_get_request)(action)));
    return NULL;
}

/* ---- what the program asks ---- */

static void reply(engine *e, const qw_cmd *c)
{
    pending **at = &e->waiting, *w;
    while (*at && (*at)->id != c->id)
        at = &(*at)->next;
    if (!(w = *at))
        return;
    *at = w->next;
    if (c->status)
        answer(w->request, c->status, c->text, c->headers, c->body, c->nbody);
    else
        drop(w->request);
    W(g_object_unref)(w->request);
    free(w);
}

static gboolean on_wake(void *data)
{
    engine *e = data;
    if (e->web) {
        qw_cmd *c = qw_drain(e->web);
        while (c) {
            qw_cmd *next = c->next;
            switch (c->kind) {
            case QW_NAVIGATE:
                W(webkit_web_view_load_uri)(e->view, c->text);
                break;
            case QW_EVAL:
                if (wk.webkit_web_view_evaluate_javascript)
                    W(webkit_web_view_evaluate_javascript)(e->view, c->text, -1, NULL, NULL, NULL, NULL, NULL);
                else
                    W(webkit_web_view_run_javascript)(e->view, c->text, NULL, NULL, NULL);
                break;
            case QW_REPLY:
                reply(e, c);
                break;
            }
            qw_cmd_free(c);
            c = next;
        }
    }
    engine_unref(e);
    return 0;
}

void qw_port_wake(void *e)
{
    W(g_idle_add)(on_wake, engine_ref(e));
}

/* ---- the guest ---- */

/*
 * The Tab key walks into the page. The widget would take the keyboard and
 * stop there, with nothing marked; the page is given the key as well, so
 * that it goes on to its first thing, or the last one walking backwards.
 */
static gboolean on_walk(void *view, int direction, void *data)
{
    engine *e = data;
    void   *key;
    if (!e->web || direction > 1 /* not Tab */ || W(gtk_widget_is_focus)(view))
        return 0;
    W(gtk_widget_grab_focus)(view);
    if ((key = W(gtk_get_current_event)()) != NULL) {
        if (*(int *)key == 8 /* GDK_KEY_PRESS */)
            W(gtk_widget_event)(view, key);
        W(gdk_event_free)(key);
    }
    return 1;
}

/*
 * The engine keeps one context for each folder of data: two over the same
 * one would step on each other. They last as long as the program.
 */
static void *context_of(const char *data)
{
    static struct known {
        struct known *next;
        char         *data;
        void         *context;
    } *all;
    struct known *k;
    void   *manager, *security;
    qw_buf  file = {0};
    char   *cookies;

    for (k = all; k; k = k->next)
        if (strcmp(k->data, data) == 0)
            return k->context;
    k = qw_alloc(sizeof *k);
    k->data = qw_dup(data);
    manager = W(webkit_website_data_manager_new)("base-data-directory", data, "base-cache-directory", data, NULL);
    qw_puts(&file, data);
    qw_puts(&file, "/cookies.sqlite");
    cookies = qw_take(&file);
    W(webkit_cookie_manager_set_persistent_storage)
    (W(webkit_website_data_manager_get_cookie_manager)(manager), cookies, 1 /* SQLite */);
    free(cookies);
    k->context = W(webkit_web_context_new_with_website_data_manager)(manager);
    W(g_object_unref)(manager);
    security = W(webkit_web_context_get_security_manager)(k->context);
    W(webkit_security_manager_register_uri_scheme_as_secure)(security, qw_scheme());
    W(webkit_security_manager_register_uri_scheme_as_cors_enabled)(security, qw_scheme());
    /*
     * Nobody else's page may ask for anything here. WebKit does not say
     * who makes a request of this kind, so it cannot be left for later.
     */
    W(webkit_security_manager_register_uri_scheme_as_display_isolated)(security, qw_scheme());
    W(webkit_web_context_register_uri_scheme)(k->context, qw_scheme(), on_request, NULL, NULL);
    k->next = all;
    all = k;
    return k->context;
}

static int32_t create(void *ctx, const quevu_site *site)
{
    qw_web *web = ctx;
    engine *e;
    void   *manager;

    if (!load())
        return QW_NO_ENGINE;
    e = qw_alloc(sizeof *e);
    e->refs = 1;
    e->web = web;
    *qw_native(web) = e;

    manager = W(webkit_user_content_manager_new)();
    if (*qw_script(web)) {
        void *script = W(webkit_user_script_new)(qw_script(web), 1 /* only the top frame */, 0 /* at the start */, NULL,
                                                 NULL);
        W(webkit_user_content_manager_add_script)(manager, script);
        W(webkit_user_script_unref)(script);
        SIGNAL(manager, "script-message-received::quevu", on_message, e);
        W(webkit_user_content_manager_register_script_message_handler)(manager, "quevu");
    }
    e->view = W(g_object_new)(W(webkit_web_view_get_type)(), "web-context", context_of(qw_data(web)),
                              "user-content-manager", manager, NULL);
    W(g_object_unref)(manager);
    W(g_object_ref_sink)(e->view);
    W(g_object_set_data)(e->view, "quevu-webview", e);
    SIGNAL(e->view, "create", on_window, e);
    if (qw_serves(web)) {
        SIGNAL(e->view, "decide-policy", on_decide, e);
        SIGNAL(e->view, "load-failed", on_failed, e);
        /* Nothing opens, so there is nothing to hold back: the program decides. */
        W(webkit_settings_set_javascript_can_open_windows_automatically)(W(webkit_web_view_get_settings)(e->view), 1);
    }
    SIGNAL(e->view, "focus", on_walk, e);
    W(webkit_settings_set_enable_developer_extras)(W(webkit_web_view_get_settings)(e->view), qw_devtools(web));
    /* The page of the tab holds one widget and gives it all its place. */
    W(gtk_container_add)(site->parent, e->view);
    W(gtk_widget_show)(e->view);
    W(webkit_web_view_load_uri)(e->view, qw_home(web));
    qw_attach(web, e);
    return 0;
}

static void focus(void *ctx, int32_t how)
{
    (void)how;
    W(gtk_widget_grab_focus)(((engine *)*qw_native(ctx))->view);
}

static void destroy(void *ctx)
{
    engine  *e = *qw_native(ctx);
    pending *w;

    qw_detach(e->web);
    *qw_native(e->web) = NULL;
    e->web = NULL;
    W(g_object_set_data)(e->view, "quevu-webview", NULL);
    while ((w = e->waiting) != NULL) {
        e->waiting = w->next;
        answer(w->request, 503, "Service Unavailable", "", NULL, 0);
        W(g_object_unref)(w->request);
        free(w);
    }
    W(gtk_widget_destroy)(e->view);
    W(g_object_unref)(e->view);
    e->view = NULL;
    engine_unref(e);
}

void qw_engine(quevu_guest *t)
{
    t->create = create;
    t->focus = focus;
    t->destroy = destroy;
}
