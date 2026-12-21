//go:build cgo

/*
 * qw_windows - the engine of Windows: WebView2, which is Edge.
 *
 * It comes with Windows 11 and with the updates of Windows 10. Nothing of
 * Microsoft's is linked or shipped here: what is normally the work of
 * WebView2Loader.dll, finding the runtime in the registry and loading it,
 * is done below, as webview/webview (MIT, Copyright (c) 2017 Serge
 * Zaitsev, 2022 Steffen Andre Langnes) showed how to.
 *
 * Everything runs on the thread of the window, which has COM started. The
 * engine lives in other processes and answers with messages, so nothing
 * arrives unless somebody runs a message loop.
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>
#include <shlwapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qw.h"
#include "wv2.h"

#define WM_QW_WAKE (WM_APP + 1)
/* How long the engine has to start, in milliseconds. */
#define PATIENCE 60000
/* The oldest runtime with everything used here: the one of WebView2.h. */
#define OLDEST_BUILD 1150

static const WCHAR class_name[] = L"quevu_webview";

typedef ICoreWebView2WebResourceRequestedEventArgs asked;

/* A request of the page that waits for its answer. */
typedef struct pending {
    struct pending    *next;
    uint64_t           id;
    asked             *args;
    ICoreWebView2Deferral *deferral;
} pending;

typedef struct engine {
    LONG     refs; /* the guest and every handler the runtime holds */
    qw_web  *web;  /* null once the guest is gone                   */
    HWND     box;
    quevu_site site;
    ICoreWebView2Environment *env;
    ICoreWebView2Controller  *ctl;
    ICoreWebView2            *view;
    int      answered; /* to what create is waiting for */
    HRESULT  result;
    pending *waiting;
    int      sent; /* the program is taking the tab somewhere         */
    int      ours; /* the last step of the navigation under way is own */
    LPWSTR   to;   /* the page of the program the whole tab goes to    */
    int      mixed; /* the page in the tab has had a frame of others   */
} engine;

/* Whether an address is of the program. */
static int is_own(const WCHAR *url)
{
    const char *own = qw_origin();
    if (!url)
        return 0;
    for (; *own; own++, url++)
        if (*url != (WCHAR)*own)
            return 0;
    return !*url || wcschr(L"/?#", *url);
}

/* Whether an address is one a page writes itself: see qw_is_written. */
static int is_written(const WCHAR *url, int wider)
{
    if (!url)
        return 0;
    if (!wcsncmp(url, L"about:", 6))
        return 1;
    return wider && (!wcsncmp(url, L"data:", 5) || !wcsncmp(url, L"blob:", 5));
}

/* Whether the page in the tab is of the program. */
static int at_home(engine *e)
{
    LPWSTR at = NULL;
    int    own = SUCCEEDED(ICoreWebView2_get_Source(e->view, &at)) && is_own(at);
    CoTaskMemFree(at);
    return own;
}

static void engine_release(engine *e)
{
    if (InterlockedDecrement(&e->refs) == 0)
        free(e);
}

/* ---- strings ---- */

static WCHAR *wide(const char *s)
{
    int    n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    WCHAR *out = qw_alloc((size_t)n * sizeof *out);
    MultiByteToWideChar(CP_UTF8, 0, s, -1, out, n);
    return out;
}

static char *narrow(const WCHAR *s)
{
    int   n = s ? WideCharToMultiByte(CP_UTF8, 0, s, -1, NULL, 0, NULL, NULL) : 0;
    char *out = qw_alloc((size_t)n + 1);
    if (n)
        WideCharToMultiByte(CP_UTF8, 0, s, -1, out, n, NULL, NULL);
    return out;
}

/* A string the runtime gave, as one of ours. */
static char *taken(LPWSTR s)
{
    char *out = narrow(s);
    CoTaskMemFree(s);
    return out;
}

/* ---- handlers ---- */

/*
 * What the runtime calls back. All its interfaces for that are alike: the
 * three functions of IUnknown and an Invoke with two arguments, so one
 * object serves them all, each with its own name and its own function.
 */
typedef HRESULT(STDMETHODCALLTYPE *invoke)(void *self, void *a, void *b);

typedef struct handler {
    const struct handler_table *table;
    LONG     refs;
    engine  *e;
    const IID *iid;
} handler;

typedef struct handler_table {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(void *self, REFIID iid, void **out);
    ULONG(STDMETHODCALLTYPE *AddRef)(void *self);
    ULONG(STDMETHODCALLTYPE *Release)(void *self);
    invoke Invoke;
} handler_table;

static HRESULT STDMETHODCALLTYPE handler_query(void *self, REFIID iid, void **out)
{
    handler *h = self;
    if (!out)
        return E_POINTER;
    *out = NULL;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, h->iid))
        return E_NOINTERFACE;
    InterlockedIncrement(&h->refs);
    *out = h;
    return S_OK;
}

static ULONG STDMETHODCALLTYPE handler_ref(void *self)
{
    return (ULONG)InterlockedIncrement(&((handler *)self)->refs);
}

static ULONG STDMETHODCALLTYPE handler_release(void *self)
{
    handler *h = self;
    LONG     left = InterlockedDecrement(&h->refs);
    if (left == 0) {
        engine_release(h->e);
        free(h);
    }
    return (ULONG)left;
}

static void *new_handler(engine *e, const IID *iid, const handler_table *table)
{
    handler *h = qw_alloc(sizeof *h);
    h->table = table;
    h->refs = 1;
    h->iid = iid;
    h->e = e;
    InterlockedIncrement(&e->refs);
    return h;
}

#define HANDLER(name, interface_id)                           \
    static const IID *const   iid_##name = &interface_id;      \
    static const handler_table table_##name = {handler_query, handler_ref, handler_release, on_##name}
/* Hands a new handler over in a call; what it leaves is ours to let go. */
#define WITH(var, name, call)                                    \
    do {                                                         \
        void *var = new_handler(e, iid_##name, &table_##name); \
        hr = (call);                                             \
        handler_release(var);                                    \
    } while (0)

/* The results come as an HRESULT in the place of the first pointer. */
static void answer(engine *e, HRESULT hr)
{
    e->result = hr;
    e->answered = 1;
}

static HRESULT STDMETHODCALLTYPE on_environment(void *self, void *result, void *env)
{
    engine *e = ((handler *)self)->e;
    HRESULT hr = (HRESULT)(intptr_t)result;
    if (!e->web)
        return S_OK;
    if (SUCCEEDED(hr) && env) {
        e->env = env;
        ICoreWebView2Environment_AddRef(e->env);
    }
    answer(e, env ? hr : E_FAIL);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE on_controller(void *self, void *result, void *ctl)
{
    engine *e = ((handler *)self)->e;
    HRESULT hr = (HRESULT)(intptr_t)result;
    if (!e->web) {
        /* It came when nobody was waiting any more. */
        if (SUCCEEDED(hr) && ctl)
            ICoreWebView2Controller_Close((ICoreWebView2Controller *)ctl);
        return S_OK;
    }
    if (SUCCEEDED(hr) && ctl) {
        e->ctl = ctl;
        ICoreWebView2Controller_AddRef(e->ctl);
    }
    answer(e, ctl ? hr : E_FAIL);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE on_script(void *self, void *result, void *id)
{
    engine *e = ((handler *)self)->e;
    (void)id;
    if (e->web)
        answer(e, (HRESULT)(intptr_t)result);
    return S_OK;
}

/* A page called a function of the program. */
static HRESULT STDMETHODCALLTYPE on_message(void *self, void *sender, void *p)
{
    engine *e = ((handler *)self)->e;
    ICoreWebView2WebMessageReceivedEventArgs *args = p;
    LPWSTR text = NULL, from = NULL;
    (void)sender;
    if (!e->web || FAILED(ICoreWebView2WebMessageReceivedEventArgs_TryGetWebMessageAsString(args, &text)))
        return S_OK;
    ICoreWebView2WebMessageReceivedEventArgs_get_Source(args, &from);
    qw_emit_message(e->web, taken(text), taken(from));
    return S_OK;
}

/* Tab walked past the last thing of the page, or before the first. */
static HRESULT STDMETHODCALLTYPE on_leave(void *self, void *sender, void *p)
{
    engine *e = ((handler *)self)->e;
    ICoreWebView2MoveFocusRequestedEventArgs *args = p;
    COREWEBVIEW2_MOVE_FOCUS_REASON reason = COREWEBVIEW2_MOVE_FOCUS_REASON_NEXT;
    (void)sender;
    if (!e->web)
        return S_OK;
    ICoreWebView2MoveFocusRequestedEventArgs_get_Reason(args, &reason);
    e->site.leave(e->site.host, reason == COREWEBVIEW2_MOVE_FOCUS_REASON_PREVIOUS);
    ICoreWebView2MoveFocusRequestedEventArgs_put_Handled(args, TRUE);
    return S_OK;
}

static int back_or_again(ICoreWebView2NavigationStartingEventArgs *args)
{
    NavigationStarting3 *more = NULL;
    int kind = KIND_NEW_DOCUMENT;
    if (SUCCEEDED(ICoreWebView2NavigationStartingEventArgs_QueryInterface(args, &IID_NavigationStarting3,
                                                                          (void **)&more)) && more) {
        more->lpVtbl->get_NavigationKind(more, &kind);
        more->lpVtbl->Release(more);
    }
    return kind != KIND_NEW_DOCUMENT;
}

/*
 * The tab goes to another page: one of the program, or none. To that one it
 * goes from another of the program, or because the program says so, or back
 * to where it was. An address of others is not followed, not even as the
 * end of a redirection, and the program is told of it.
 */
static HRESULT STDMETHODCALLTYPE on_go(void *self, void *sender, void *p)
{
    engine *e = ((handler *)self)->e;
    ICoreWebView2NavigationStartingEventArgs *args = p;
    LPWSTR to = NULL;
    BOOL   hop = FALSE;
    int    own, home, allowed;

    (void)sender;
    if (!e->web)
        return S_OK;
    ICoreWebView2NavigationStartingEventArgs_get_Uri(args, &to);
    ICoreWebView2NavigationStartingEventArgs_get_IsRedirected(args, &hop);
    own = is_own(to);
    if (!own && !is_written(to, 0)) {
        ICoreWebView2NavigationStartingEventArgs_put_Cancel(args, TRUE);
        qw_emit_away(e->web, taken(to), QW_AWAY_PAGE);
        return S_OK;
    }
    home = at_home(e);
    allowed = !own || (hop ? e->ours : e->sent || home || back_or_again(args));
    /* What others start while the program's is on its way does not spend it. */
    if (own || home)
        e->sent = 0;
    CoTaskMemFree(e->to);
    e->to = own && allowed ? to : NULL;
    if (!e->to)
        CoTaskMemFree(to);
    if (allowed)
        e->ours = own;
    else
        ICoreWebView2NavigationStartingEventArgs_put_Cancel(args, TRUE);
    return S_OK;
}

/*
 * A frame goes to another page: one of the program, or one the page wrote
 * itself. The runtime does not say who sends it, so if there ever is one of
 * others in the page, no frame goes to the program any more.
 */
static HRESULT STDMETHODCALLTYPE on_frame(void *self, void *sender, void *p)
{
    engine *e = ((handler *)self)->e;
    ICoreWebView2NavigationStartingEventArgs *args = p;
    LPWSTR to = NULL;

    (void)sender;
    if (!e->web)
        return S_OK;
    ICoreWebView2NavigationStartingEventArgs_get_Uri(args, &to);
    if (is_own(to)) {
        if (e->mixed || !at_home(e))
            ICoreWebView2NavigationStartingEventArgs_put_Cancel(args, TRUE);
    } else if (!is_written(to, 1)) {
        e->mixed = 1;
        ICoreWebView2NavigationStartingEventArgs_put_Cancel(args, TRUE);
        qw_emit_away(e->web, taken(to), QW_AWAY_RESOURCE);
        return S_OK;
    }
    CoTaskMemFree(to);
    return S_OK;
}

/* The page before is gone, with its frames. */
static HRESULT STDMETHODCALLTYPE on_arrival(void *self, void *sender, void *args)
{
    (void)sender, (void)args;
    ((handler *)self)->e->mixed = 0;
    return S_OK;
}

/* Whether a request is for the page the whole tab goes to, which on_go saw. */
static int is_entering(engine *e, const WCHAR *url)
{
    size_t n;
    if (!e->to || !url)
        return 0;
    n = wcscspn(e->to, L"#");
    return n == wcscspn(url, L"#") && !wcsncmp(e->to, url, n);
}

/*
 * A page wants another window. In a tab of the program nothing opens, and
 * the program is told; in one of outside it gets this one, if the user
 * asked.
 */
static HRESULT STDMETHODCALLTYPE on_window(void *self, void *sender, void *p)
{
    engine *e = ((handler *)self)->e;
    ICoreWebView2 *view = sender;
    ICoreWebView2NewWindowRequestedEventArgs *args = p;
    BOOL   user = FALSE;
    LPWSTR url = NULL;
    ICoreWebView2NewWindowRequestedEventArgs_put_Handled(args, TRUE);
    if (!e->web)
        return S_OK;
    if (qw_serves(e->web)) {
        if (SUCCEEDED(ICoreWebView2NewWindowRequestedEventArgs_get_Uri(args, &url)) && url)
            qw_emit_away(e->web, taken(url), QW_AWAY_WINDOW);
        return S_OK;
    }
    ICoreWebView2NewWindowRequestedEventArgs_get_IsUserInitiated(args, &user);
    if (user && SUCCEEDED(ICoreWebView2NewWindowRequestedEventArgs_get_Uri(args, &url)))
        ICoreWebView2_Navigate(view, url);
    CoTaskMemFree(url);
    return S_OK;
}

static char *read_headers(ICoreWebView2WebResourceRequest *req)
{
    ICoreWebView2HttpRequestHeaders            *hs = NULL;
    ICoreWebView2HttpHeadersCollectionIterator *it = NULL;
    qw_buf out = {0};
    BOOL   more = FALSE;

    if (SUCCEEDED(ICoreWebView2WebResourceRequest_get_Headers(req, &hs)) && hs) {
        if (SUCCEEDED(ICoreWebView2HttpRequestHeaders_GetIterator(hs, &it)) && it) {
            ICoreWebView2HttpHeadersCollectionIterator_get_HasCurrentHeader(it, &more);
            while (more) {
                LPWSTR name = NULL, value = NULL;
                if (SUCCEEDED(ICoreWebView2HttpHeadersCollectionIterator_GetCurrentHeader(it, &name, &value))) {
                    char *n = taken(name), *v = taken(value);
                    qw_puts(&out, n);
                    qw_puts(&out, ": ");
                    qw_puts(&out, v);
                    qw_puts(&out, "\n");
                    free(n);
                    free(v);
                }
                if (FAILED(ICoreWebView2HttpHeadersCollectionIterator_MoveNext(it, &more)))
                    break;
            }
            ICoreWebView2HttpHeadersCollectionIterator_Release(it);
        }
        ICoreWebView2HttpRequestHeaders_Release(hs);
    }
    return qw_take(&out);
}

static void *read_body(ICoreWebView2WebResourceRequest *req, size_t *n)
{
    IStream *s = NULL;
    qw_buf   out = {0};
    char     chunk[16384];

    if (SUCCEEDED(ICoreWebView2WebResourceRequest_get_Content(req, &s)) && s) {
        ULONG got;
        do {
            got = 0;
            if (FAILED(IStream_Read(s, chunk, sizeof chunk, &got)))
                break;
            qw_put(&out, chunk, got);
        } while (got);
        IStream_Release(s);
    }
    *n = out.n;
    return qw_take(&out);
}

/*
 * What a page of the program asks of others gets this, and the program is
 * told, unless it was told already.
 */
static void refuse(engine *e, asked *args, LPWSTR url, int told)
{
    ICoreWebView2WebResourceResponse *res = NULL;
    if (SUCCEEDED(ICoreWebView2Environment_CreateWebResourceResponse(e->env, NULL, 500, L"Internal Server Error", L"",
                                                                     &res)) && res) {
        ICoreWebView2WebResourceRequestedEventArgs_put_Response(args, res);
        ICoreWebView2WebResourceResponse_Release(res);
    }
    if (told)
        CoTaskMemFree(url);
    else
        qw_emit_away(e->web, taken(url), QW_AWAY_RESOURCE);
}

/*
 * The page asks for something. If it is of its own origin it is written
 * down and goes up; the page waits, the window does not. Nothing else
 * leaves the program.
 */
static HRESULT STDMETHODCALLTYPE on_request(void *self, void *sender, void *p)
{
    engine *e = ((handler *)self)->e;
    asked  *args = p;
    ICoreWebView2WebResourceRequest *req = NULL;
    ICoreWebView2Deferral *deferral = NULL;
    LPWSTR   method = NULL, url = NULL;
    pending *w;
    char    *headers;
    void    *body;
    size_t   nbody = 0;
    int      vetted;
    COREWEBVIEW2_WEB_RESOURCE_CONTEXT what = COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL;

    (void)sender;
    if (!e->web || FAILED(ICoreWebView2WebResourceRequestedEventArgs_get_Request(args, &req)) || !req)
        return S_OK;
    ICoreWebView2WebResourceRequest_get_Uri(req, &url);
    if (!is_own(url)) {
        ICoreWebView2WebResourceRequest_Release(req);
        /* A page the tab or a frame cannot go to was told of in on_go, or in on_frame. */
        ICoreWebView2WebResourceRequestedEventArgs_get_ResourceContext(args, &what);
        if (is_written(url, 1))
            CoTaskMemFree(url);
        else
            refuse(e, args, url, what == COREWEBVIEW2_WEB_RESOURCE_CONTEXT_DOCUMENT);
        return S_OK;
    }
    if (FAILED(ICoreWebView2WebResourceRequestedEventArgs_GetDeferral(args, &deferral)) || !deferral) {
        CoTaskMemFree(url);
        ICoreWebView2WebResourceRequest_Release(req);
        return S_OK;
    }
    ICoreWebView2WebResourceRequest_get_Method(req, &method);
    headers = read_headers(req);
    body = read_body(req, &nbody);
    ICoreWebView2WebResourceRequest_Release(req);

    w = qw_alloc(sizeof *w);
    w->args = args;
    ICoreWebView2WebResourceRequestedEventArgs_AddRef(args);
    w->deferral = deferral;
    /*
     * A page for the whole tab went through on_go, and one for a frame
     * through on_frame. The rest of what a frame of others asks for does
     * not get here: the filter is for the process of our pages.
     */
    ICoreWebView2WebResourceRequestedEventArgs_get_ResourceContext(args, &what);
    vetted = what == COREWEBVIEW2_WEB_RESOURCE_CONTEXT_DOCUMENT ? is_entering(e, url) || (at_home(e) && !e->mixed) : at_home(e);
    w->id = qw_emit_request(e->web, taken(method), taken(url), headers, body, nbody, vetted);
    w->next = e->waiting;
    e->waiting = w;
    return S_OK;
}

HANDLER(environment, IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler);
HANDLER(controller, IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler);
HANDLER(script, IID_ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler);
HANDLER(message, IID_ICoreWebView2WebMessageReceivedEventHandler);
HANDLER(leave, IID_ICoreWebView2MoveFocusRequestedEventHandler);
HANDLER(window, IID_ICoreWebView2NewWindowRequestedEventHandler);
HANDLER(go, IID_ICoreWebView2NavigationStartingEventHandler);
HANDLER(frame, IID_ICoreWebView2NavigationStartingEventHandler);
HANDLER(arrival, IID_ICoreWebView2ContentLoadingEventHandler);
HANDLER(request, IID_ICoreWebView2WebResourceRequestedEventHandler);

/* ---- answers ---- */

/* Takes a pending request off the list, lets the engine go on and frees it. */
static void settle(pending *w)
{
    ICoreWebView2Deferral_Complete(w->deferral);
    ICoreWebView2Deferral_Release(w->deferral);
    ICoreWebView2WebResourceRequestedEventArgs_Release(w->args);
    free(w);
}

static void reply(engine *e, const qw_cmd *c)
{
    pending **at = &e->waiting, *w;
    ICoreWebView2WebResourceResponse *res = NULL;
    IStream *body = NULL;
    WCHAR   *reason, *headers;

    while (*at && (*at)->id != c->id)
        at = &(*at)->next;
    if (!(w = *at))
        return;
    *at = w->next;
    reason = wide(c->text);
    headers = wide(c->headers);
    if (c->nbody)
        body = SHCreateMemStream(c->body, (UINT)c->nbody);
    /* With nothing to show, the tab stays where it was. */
    if (SUCCEEDED(ICoreWebView2Environment_CreateWebResourceResponse(e->env, body, c->status ? c->status : 204,
                                                                     c->status ? reason : L"No Content", headers,
                                                                     &res)) &&
        res) {
        ICoreWebView2WebResourceRequestedEventArgs_put_Response(w->args, res);
        ICoreWebView2WebResourceResponse_Release(res);
    }
    if (body)
        IStream_Release(body);
    free(reason);
    free(headers);
    settle(w);
}

static void drain(engine *e)
{
    qw_cmd *c = qw_drain(e->web);
    while (c) {
        qw_cmd *next = c->next;
        WCHAR  *text;
        switch (c->kind) {
        case QW_NAVIGATE:
            text = wide(c->text);
            e->sent = is_own(text);
            ICoreWebView2_Navigate(e->view, text);
            free(text);
            break;
        case QW_EVAL:
            text = wide(c->text);
            ICoreWebView2_ExecuteScript(e->view, text, NULL);
            free(text);
            break;
        case QW_REPLY:
            reply(e, c);
            break;
        }
        qw_cmd_free(c);
        c = next;
    }
}

void qw_port_wake(void *p)
{
    PostMessageW(((engine *)p)->box, WM_QW_WAKE, 0, 0);
}

/* ---- the protocol of the pages of the program ---- */

/*
 * The engine learns that there is such a protocol from the options it starts
 * with. They are always the same, so there is one of each thing for the
 * whole process and nobody counts who holds them.
 */
static ULONG STDMETHODCALLTYPE still(void *self)
{
    (void)self;
    return 1;
}

static HRESULT STDMETHODCALLTYPE no_change(void *self, void *value)
{
    (void)self, (void)value;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE no_flag(void *self, BOOL value)
{
    (void)self, (void)value;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE no_list(void *self, UINT32 n, void *list)
{
    (void)self, (void)n, (void)list;
    return E_NOTIMPL;
}

static HRESULT STDMETHODCALLTYPE say_yes(void *self, BOOL *out)
{
    (void)self;
    *out = TRUE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE say_no(void *self, BOOL *out)
{
    (void)self;
    *out = FALSE;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE say_nothing(void *self, LPWSTR *out)
{
    (void)self;
    *out = NULL;
    return S_OK;
}

static HRESULT copy_out(const WCHAR *s, LPWSTR *out)
{
    size_t size = (wcslen(s) + 1) * sizeof *s;
    if (!(*out = CoTaskMemAlloc(size)))
        return E_OUTOFMEMORY;
    memcpy(*out, s, size);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE say_scheme(void *self, LPWSTR *out)
{
    WCHAR  *name = wide(qw_scheme());
    HRESULT hr = copy_out(name, out);
    (void)self;
    free(name);
    return hr;
}

/* The first runtimes that let a program have protocols of its own. */
static HRESULT STDMETHODCALLTYPE say_version(void *self, LPWSTR *out)
{
    (void)self;
    return copy_out(L"110.0.1587.40", out);
}

/* No page of others may ask for anything. */
static HRESULT STDMETHODCALLTYPE say_nobody(void *self, UINT32 *n, LPWSTR **out)
{
    (void)self;
    *n = 0;
    *out = NULL;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE scheme_query(void *self, REFIID iid, void **out)
{
    *out = IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_SchemeRegistration) ? self : NULL;
    return *out ? S_OK : E_NOINTERFACE;
}

static const SchemeRegistrationVtbl scheme_table = {
    (void *)scheme_query, (void *)still,      (void *)still,   (void *)say_scheme, (void *)say_yes,
    (void *)no_flag,      (void *)say_nobody, (void *)no_list, (void *)say_yes,    (void *)no_flag,
};
static SchemeRegistration scheme = {&scheme_table};

static HRESULT STDMETHODCALLTYPE say_schemes(void *self, UINT32 *n, SchemeRegistration ***out)
{
    (void)self;
    *n = 0;
    if (!(*out = CoTaskMemAlloc(sizeof **out)))
        return E_OUTOFMEMORY;
    **out = &scheme;
    *n = 1;
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE options_query(void *self, REFIID iid, void **out);

static const ICoreWebView2EnvironmentOptionsVtbl options_table = {
    (void *)options_query, (void *)still,     (void *)still,       (void *)say_nothing, (void *)no_change, (void *)say_nothing,
    (void *)no_change,     (void *)say_version, (void *)no_change, (void *)say_no,      (void *)no_flag,
};
static const EnvironmentOptions4Vtbl options4_table = {
    (void *)options_query, (void *)still, (void *)still, (void *)say_schemes, (void *)no_list,
};
static ICoreWebView2EnvironmentOptions options = {(void *)&options_table};
static EnvironmentOptions4             options4 = {&options4_table};

static HRESULT STDMETHODCALLTYPE options_query(void *self, REFIID iid, void **out)
{
    (void)self;
    if (IsEqualIID(iid, &IID_IUnknown) || IsEqualIID(iid, &IID_ICoreWebView2EnvironmentOptions))
        *out = &options;
    else if (IsEqualIID(iid, &IID_EnvironmentOptions4))
        *out = &options4;
    else
        *out = NULL;
    return *out ? S_OK : E_NOINTERFACE;
}

/* ---- starting ---- */

/*
 * The runtime installed on the machine, for everybody or for this user.
 * Its folder ends with its version.
 */
static int find_runtime(WCHAR *dll, size_t cap)
{
    static const WCHAR key[] = L"SOFTWARE\\Microsoft\\EdgeUpdate\\ClientState\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}";
#if defined(__aarch64__)
    static const WCHAR tail[] = L"\\EBWebView\\arm64\\EmbeddedBrowserWebView.dll";
#elif defined(__x86_64__)
    static const WCHAR tail[] = L"\\EBWebView\\x64\\EmbeddedBrowserWebView.dll";
#else
    static const WCHAR tail[] = L"\\EBWebView\\x86\\EmbeddedBrowserWebView.dll";
#endif
    const HKEY roots[] = {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER};
    int        i;

    for (i = 0; i < 2; i++) {
        WCHAR        path[MAX_PATH], *version;
        const WCHAR *p;
        DWORD        size = sizeof path;
        HKEY         k;
        LSTATUS      st;
        int          dots = 0;

        if (RegOpenKeyExW(roots[i], key, 0, KEY_READ | KEY_WOW64_32KEY, &k) != ERROR_SUCCESS)
            continue;
        st = RegGetValueW(k, NULL, L"EBWebView", RRF_RT_REG_SZ, NULL, path, &size);
        RegCloseKey(k);
        if (st != ERROR_SUCCESS || !(version = wcsrchr(path, L'\\')))
            continue;
        for (p = version + 1; *p && dots < 2; p++)
            if (*p == L'.')
                dots++;
        if (dots < 2 || _wtoi(p) < OLDEST_BUILD)
            continue;
        if (wcslen(path) + sizeof tail / sizeof tail[0] > cap)
            continue;
        wcscpy(dll, path);
        wcscat(dll, tail);
        if (GetFileAttributesW(dll) != INVALID_FILE_ATTRIBUTES)
            return 1;
    }
    return 0;
}

/*
 * Runs the messages of the window until the runtime answers. This happens
 * only inside create, which may.
 */
static HRESULT wait_answer(engine *e, HRESULT asked_for)
{
    ULONGLONG until = GetTickCount64() + PATIENCE;

    if (FAILED(asked_for))
        return asked_for;
    while (!e->answered) {
        ULONGLONG now = GetTickCount64();
        MSG       msg;
        if (now >= until)
            return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        while (!e->answered && PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                /* Not ours: whoever it is for finds it afterwards. */
                PostQuitMessage((int)msg.wParam);
                return E_ABORT;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!e->answered)
            MsgWaitForMultipleObjects(0, NULL, FALSE, (DWORD)(until - now), QS_ALLINPUT);
    }
    e->answered = 0;
    return e->result;
}

typedef HRESULT(STDMETHODCALLTYPE *create_environment)(BOOLEAN check_running, int runtime, PCWSTR data, IUnknown *options,
                                                       void *handler);

static LRESULT CALLBACK box_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    engine *e = (engine *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (e && e->ctl && e->web) {
        if (msg == WM_QW_WAKE) {
            drain(e);
            return 0;
        }
        if (msg == WM_SETFOCUS) {
            ICoreWebView2Controller_MoveFocus(e->ctl, COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static void let_go(engine *e)
{
    pending *w;

    qw_detach(e->web);
    *qw_native(e->web) = NULL;
    e->web = NULL;
    while ((w = e->waiting) != NULL) {
        e->waiting = w->next;
        settle(w);
    }
    if (e->ctl) {
        ICoreWebView2Controller_Close(e->ctl);
        ICoreWebView2Controller_Release(e->ctl);
    }
    if (e->view)
        ICoreWebView2_Release(e->view);
    if (e->env)
        ICoreWebView2Environment_Release(e->env);
    e->ctl = NULL, e->view = NULL, e->env = NULL;
    if (e->box) {
        SetWindowLongPtrW(e->box, GWLP_USERDATA, 0);
        DestroyWindow(e->box);
    }
    CoTaskMemFree(e->to);
    e->to = NULL;
    engine_release(e);
}

static HRESULT start(engine *e, create_environment make)
{
    EventRegistrationToken token;
    ICoreWebView2Settings *settings = NULL;
    WCHAR  *text;
    RECT    rc;
    HRESULT hr;

    text = wide(qw_data(e->web));
    /* The last installed runtime, which other programs may be using too. */
    WITH(h, environment, make(TRUE, 0, *text ? text : NULL, (IUnknown *)&options, h));
    free(text);
    if (FAILED(hr = wait_answer(e, hr)))
        return hr;
    WITH(h, controller, ICoreWebView2Environment_CreateCoreWebView2Controller(e->env, e->box, h));
    if (FAILED(hr = wait_answer(e, hr)))
        return hr;
    if (FAILED(hr = ICoreWebView2Controller_get_CoreWebView2(e->ctl, &e->view)))
        return hr;

    if (SUCCEEDED(ICoreWebView2_get_Settings(e->view, &settings)) && settings) {
        ICoreWebView2Settings_put_AreDevToolsEnabled(settings, qw_devtools(e->web) ? TRUE : FALSE);
        ICoreWebView2Settings_Release(settings);
    }
    WITH(h, leave, ICoreWebView2Controller_add_MoveFocusRequested(e->ctl, h, &token));
    if (SUCCEEDED(hr))
        WITH(h, window, ICoreWebView2_add_NewWindowRequested(e->view, h, &token));
    if (SUCCEEDED(hr))
        WITH(h, message, ICoreWebView2_add_WebMessageReceived(e->view, h, &token));
    if (SUCCEEDED(hr) && qw_serves(e->web)) {
        WITH(h, request, ICoreWebView2_add_WebResourceRequested(e->view, h, &token));
        if (SUCCEEDED(hr))
            WITH(h, go, ICoreWebView2_add_NavigationStarting(e->view, h, &token));
        if (SUCCEEDED(hr))
            WITH(h, frame, ICoreWebView2_add_FrameNavigationStarting(e->view, h, &token));
        if (SUCCEEDED(hr))
            WITH(h, arrival, ICoreWebView2_add_ContentLoading(e->view, h, &token));
        if (SUCCEEDED(hr)) {
            /* Everything the page asks for, to refuse what is not of the program. */
            hr = ICoreWebView2_AddWebResourceRequestedFilter(e->view, L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
        }
    }
    if (FAILED(hr))
        return hr;
    if (*qw_script(e->web)) {
        text = wide(qw_script(e->web));
        WITH(h, script, ICoreWebView2_AddScriptToExecuteOnDocumentCreated(e->view, text, h));
        free(text);
        if (FAILED(hr = wait_answer(e, hr)))
            return hr;
    }
    GetClientRect(e->box, &rc);
    ICoreWebView2Controller_put_Bounds(e->ctl, rc);
    text = wide(qw_home(e->web));
    e->sent = is_own(text);
    hr = ICoreWebView2_Navigate(e->view, text);
    free(text);
    return hr;
}

static int32_t create(void *ctx, const quevu_site *site)
{
    qw_web *web = ctx;
    WCHAR   dll[MAX_PATH + 64];
    HMODULE lib;
    create_environment make;
    WNDCLASSEXW wc = {0};
    HINSTANCE   inst = GetModuleHandleW(NULL);
    engine *e;
    RECT    rc;
    HRESULT hr;

    if (!find_runtime(dll, sizeof dll / sizeof dll[0]))
        return QW_NO_ENGINE;
    /* It stays loaded: it does not expect to leave a program that goes on. */
    if (!(lib = LoadLibraryW(dll)))
        return QW_NO_ENGINE;
    make = (create_environment)(void *)GetProcAddress(lib, "CreateWebViewEnvironmentWithOptionsInternal");
    if (!make)
        return QW_NO_ENGINE;

    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = box_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = class_name;
    RegisterClassExW(&wc); /* fails if it is there already, and that is fine */

    e = qw_alloc(sizeof *e);
    e->refs = 1;
    e->web = web;
    e->site = *site;
    *qw_native(web) = e;
    GetClientRect(site->parent, &rc);
    e->box = CreateWindowExW(WS_EX_CONTROLPARENT, class_name, NULL, WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN, 0, 0,
                             rc.right, rc.bottom, site->parent, NULL, inst, NULL);
    if (!e->box) {
        let_go(e);
        return QW_NO_ANSWER;
    }
    SetWindowLongPtrW(e->box, GWLP_USERDATA, (LONG_PTR)e);

    hr = start(e, make);
    if (FAILED(hr)) {
        let_go(e);
        return hr == HRESULT_FROM_WIN32(ERROR_TIMEOUT) ? QW_NO_ANSWER : (int32_t)hr;
    }
    qw_attach(web, e);
    return 0;
}

/* ---- the rest of the guest ---- */

static engine *engine_of(void *ctx)
{
    return *qw_native(ctx);
}

static void resize(void *ctx, int32_t width, int32_t height)
{
    engine *e = engine_of(ctx);
    RECT    rc = {0, 0, width, height};
    MoveWindow(e->box, 0, 0, width, height, TRUE);
    ICoreWebView2Controller_put_Bounds(e->ctl, rc);
}

static void show(void *ctx, int32_t visible)
{
    /* A page nobody sees is told so, and rests. */
    ICoreWebView2Controller_put_IsVisible(engine_of(ctx)->ctl, visible ? TRUE : FALSE);
}

static void focus(void *ctx, int32_t how)
{
    ICoreWebView2Controller_MoveFocus(engine_of(ctx)->ctl,
                                      how == QUEVU_FOCUS_FORWARD    ? COREWEBVIEW2_MOVE_FOCUS_REASON_NEXT
                                      : how == QUEVU_FOCUS_BACKWARD ? COREWEBVIEW2_MOVE_FOCUS_REASON_PREVIOUS
                                                                    : COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
}

static void destroy(void *ctx)
{
    let_go(engine_of(ctx));
}

void qw_engine(quevu_guest *t)
{
    t->create = create;
    t->resize = resize;
    t->show = show;
    t->focus = focus;
    t->destroy = destroy;
}
