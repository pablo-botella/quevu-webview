//go:build cgo

/*
 * qw_darwin - the engine of macOS: WKWebView, which is Safari.
 *
 * Everything runs on the main thread, which is the one of the window.
 * Memory is kept by hand (no automatic reference counting).
 */
#import <Cocoa/Cocoa.h>
#import <WebKit/WebKit.h>

#include <stdlib.h>
#include <string.h>

#include "qw.h"

@class QuevuWebHelper;

/* A request of the page that waits for its answer. */
typedef struct pending {
    struct pending     *next;
    uint64_t            id;
    id<WKURLSchemeTask> task;
} pending;

typedef struct engine {
    int             refs; /* the guest, the helper and the wakes on their way */
    qw_web         *web;  /* null once the guest is gone                      */
    WKWebView      *view;
    QuevuWebHelper *helper;
    pending        *waiting;
    int             sent;    /* the program is taking the tab somewhere      */
    int             outside; /* a page of others is on its way to the tab    */
    int             mixed;   /* the page in the tab has had a frame of others */
    NSMutableArray *frames;  /* pages of the program that frames may ask for */
} engine;

static NSString *str(const char *s)
{
    NSString *out = [NSString stringWithUTF8String:s];
    return out ? out : @"";
}

/* Whether an address is of the program. */
static BOOL is_own(NSURL *u)
{
    return [[u scheme] isEqualToString:str(qw_scheme())] && [[u host] isEqualToString:@"app"];
}

/* Whether an address is of neither the program nor the page itself. */
static BOOL is_foreign(NSURL *u)
{
    NSString *scheme = [[u scheme] lowercaseString];
    /* These three are written by the page. */
    return !is_own(u) && ![scheme isEqualToString:@"about"] && ![scheme isEqualToString:@"data"] &&
           ![scheme isEqualToString:@"blob"];
}

static void engine_unref(engine *e)
{
    if (__sync_sub_and_fetch(&e->refs, 1) == 0)
        free(e);
}

static char *utf8(NSString *s)
{
    return qw_dup([s UTF8String]);
}

static NSURL *url_of(const char *s)
{
    NSURL *u = [NSURL URLWithString:str(s)];
    return u ? u : [NSURL URLWithString:@"about:blank"];
}

/* The words of the system for its own buttons, in the user's language. */
static NSString *word(NSString *s)
{
    return [[NSBundle bundleForClass:[NSApplication class]] localizedStringForKey:s value:s table:nil];
}

/* ---- the view ---- */

/*
 * The keys of the Edit menu belong to the menu, and a program may not have
 * one: without this, Command+C would do nothing in a page.
 */
@interface QuevuWebPage : WKWebView
@end

@implementation QuevuWebPage
- (BOOL)performKeyEquivalent:(NSEvent *)ev
{
    NSEventModifierFlags mods = [ev modifierFlags] & (NSEventModifierFlagCommand | NSEventModifierFlagControl |
                                                      NSEventModifierFlagOption | NSEventModifierFlagShift);
    NSString   *chars = [[ev charactersIgnoringModifiers] lowercaseString];
    NSResponder *at = [[self window] firstResponder];
    SEL         does = NULL;

    if ([chars length] == 1 && [at isKindOfClass:[NSView class]] && [(NSView *)at isDescendantOf:self]) {
        unichar c = [chars characterAtIndex:0];
        if (mods == NSEventModifierFlagCommand) {
            if (c == 'c')
                does = @selector(copy:);
            else if (c == 'x')
                does = @selector(cut:);
            else if (c == 'v')
                does = @selector(paste:);
            else if (c == 'a')
                does = @selector(selectAll:);
            else if (c == 'z')
                does = NSSelectorFromString(@"undo:");
        } else if (mods == (NSEventModifierFlagCommand | NSEventModifierFlagShift) && c == 'z') {
            does = NSSelectorFromString(@"redo:");
        }
        if (does && [NSApp sendAction:does to:nil from:self])
            return YES;
    }
    return [super performKeyEquivalent:ev];
}
@end

/* ---- what the page asks ---- */

/* It speaks for the tab to the view, which may outlive it for a while. */
@interface QuevuWebHelper : NSObject <WKURLSchemeHandler, WKScriptMessageHandler, WKUIDelegate, WKNavigationDelegate> {
  @public
    engine *e;
}
@end

@implementation QuevuWebHelper

- (void)dealloc
{
    engine_unref(e);
    [super dealloc];
}

static void *read_body(NSURLRequest *req, size_t *n)
{
    qw_buf         out = {0};
    NSData        *whole = [req HTTPBody];
    NSInputStream *s = [req HTTPBodyStream];

    if (whole) {
        qw_put(&out, [whole bytes], [whole length]);
    } else if (s) {
        uint8_t   chunk[16384];
        NSInteger got;
        [s open];
        while ((got = [s read:chunk maxLength:sizeof chunk]) > 0)
            qw_put(&out, chunk, (size_t)got);
        [s close];
    }
    *n = out.n;
    return qw_take(&out);
}

/*
 * A page asks for something of the origin of the program. It is written
 * down and goes up; the page waits, the window does not.
 */
- (void)webView:(WKWebView *)view startURLSchemeTask:(id<WKURLSchemeTask>)task
{
    NSURLRequest *req = [task request];
    NSDictionary *hs = [req allHTTPHeaderFields];
    qw_buf        headers = {0};
    size_t        nbody = 0;
    int           vetted;
    void         *body;
    pending      *w;

    (void)view;
    if (!e->web) {
        [task didFailWithError:[NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorCancelled userInfo:nil]];
        return;
    }
    for (NSString *name in hs) {
        qw_puts(&headers, [name UTF8String]);
        qw_puts(&headers, ": ");
        qw_puts(&headers, [[hs objectForKey:name] UTF8String]);
        qw_puts(&headers, "\n");
    }
    body = read_body(req, &nbody);
    w = qw_alloc(sizeof *w);
    w->task = [task retain];
    /*
     * A page for the tab or for a frame went through the delegate. Anything
     * else is of our page while nobody else has been in it. Once it has had
     * a frame of others it may come from there, and has to carry its own
     * proof: WebKit does not say who asks, and a script or a style of our
     * own may come without a word about it.
     */
    vetted = is_own([req URL]) && [[req URL] isEqual:[req mainDocumentURL]];
    if (!vetted) {
        NSUInteger at = [e->frames indexOfObject:[req URL]];
        if (at != NSNotFound) {
            vetted = 1;
            [e->frames removeObjectAtIndex:at];
        } else {
            vetted = !e->mixed && is_own([req mainDocumentURL]);
        }
    }
    w->id = qw_emit_request(e->web, utf8([req HTTPMethod]), utf8([[req URL] absoluteString]), qw_take(&headers), body,
                            nbody, vetted);
    w->next = e->waiting;
    e->waiting = w;
}

/* The page does not want it any more, and then it must not be answered. */
- (void)webView:(WKWebView *)view stopURLSchemeTask:(id<WKURLSchemeTask>)task
{
    pending **at = &e->waiting, *w;
    (void)view;
    while (*at && (*at)->task != task)
        at = &(*at)->next;
    if (!(w = *at))
        return;
    *at = w->next;
    [w->task release];
    free(w);
}

/* A page called a function of the program. */
- (void)userContentController:(WKUserContentController *)manager didReceiveScriptMessage:(WKScriptMessage *)message
{
    WKSecurityOrigin *from = [[message frameInfo] securityOrigin];
    NSString         *who;

    (void)manager;
    if (!e->web || ![[message body] isKindOfClass:[NSString class]])
        return;
    who = [NSString stringWithFormat:@"%@://%@", [from protocol], [from host]];
    if ([from port] != 0)
        who = [who stringByAppendingFormat:@":%ld", (long)[from port]];
    qw_emit_message(e->web, utf8([message body]), utf8(who));
}

/*
 * The tab, or a frame in it, goes to another page: one of the program or
 * one a page wrote itself, and no other. A link that asks for another
 * window opens none. The program is told of what is not followed. To a page
 * of the program the tab goes from another of the program, or because the
 * program says so, or back to where it was.
 */
- (void)webView:(WKWebView *)view
    decidePolicyForNavigationAction:(WKNavigationAction *)action
                    decisionHandler:(void (^)(WKNavigationActionPolicy))decide
{
    BOOL own = is_own([[action request] URL]);
    BOOL whole = ![action targetFrame] || [[action targetFrame] isMainFrame];
    BOOL again = [action navigationType] == WKNavigationTypeBackForward ||
                 [action navigationType] == WKNavigationTypeReload;
    BOOL allowed = YES;

    (void)view;
    if (![action targetFrame] || is_foreign([[action request] URL])) {
        decide(WKNavigationActionPolicyCancel);
        if (e->web)
            qw_emit_away(e->web, utf8([[[action request] URL] absoluteString]),
                         ![action targetFrame] ? QW_AWAY_WINDOW : whole ? QW_AWAY_PAGE : QW_AWAY_RESOURCE);
        return;
    }
    if (own && !(whole && (e->sent || again))) {
        WKSecurityOrigin *from = [[action sourceFrame] securityOrigin];
        allowed = [[from protocol] isEqualToString:str(qw_scheme())] && [[from host] isEqualToString:@"app"] &&
                  !(whole && e->outside);
    }
    if (own && allowed && !whole)
        [e->frames addObject:[[action request] URL]];
    if (!whole && is_foreign([[action request] URL]))
        e->mixed = 1;
    if (whole && own)
        e->sent = 0;
    if (whole && allowed)
        e->outside = !own;
    decide(allowed ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
}

- (void)webView:(WKWebView *)view didCommitNavigation:(WKNavigation *)navigation
{
    (void)view;
    (void)navigation;
    [e->frames removeAllObjects];
    e->outside = 0;
    e->mixed = 0;
}

- (void)webView:(WKWebView *)view didFailProvisionalNavigation:(WKNavigation *)navigation withError:(NSError *)error
{
    (void)view;
    (void)navigation;
    (void)error;
    e->outside = 0;
}

/* ---- what a browser does around a page ---- */

/*
 * A page wants another window. In a tab of the program nothing opens, and
 * the program is told; in one of outside it gets this one.
 */
- (WKWebView *)webView:(WKWebView *)view
    createWebViewWithConfiguration:(WKWebViewConfiguration *)config
               forNavigationAction:(WKNavigationAction *)action
                    windowFeatures:(WKWindowFeatures *)features
{
    (void)config;
    (void)features;
    if (!e->web)
        return nil;
    if (qw_serves(e->web))
        qw_emit_away(e->web, utf8([[[action request] URL] absoluteString]), QW_AWAY_WINDOW);
    else
        [view loadRequest:[action request]];
    return nil;
}

- (void)webView:(WKWebView *)view
    runJavaScriptAlertPanelWithMessage:(NSString *)message
                      initiatedByFrame:(WKFrameInfo *)frame
                     completionHandler:(void (^)(void))done
{
    NSAlert *box = [[[NSAlert alloc] init] autorelease];
    (void)frame;
    [box setMessageText:message];
    [box addButtonWithTitle:word(@"OK")];
    [box beginSheetModalForWindow:[view window]
                completionHandler:^(NSModalResponse r) {
                    (void)r;
                    done();
                }];
}

- (void)webView:(WKWebView *)view
    runJavaScriptConfirmPanelWithMessage:(NSString *)message
                        initiatedByFrame:(WKFrameInfo *)frame
                       completionHandler:(void (^)(BOOL))done
{
    NSAlert *box = [[[NSAlert alloc] init] autorelease];
    (void)frame;
    [box setMessageText:message];
    [box addButtonWithTitle:word(@"OK")];
    [box addButtonWithTitle:word(@"Cancel")];
    [box beginSheetModalForWindow:[view window]
                completionHandler:^(NSModalResponse r) {
                    done(r == NSAlertFirstButtonReturn);
                }];
}

- (void)webView:(WKWebView *)view
    runJavaScriptTextInputPanelWithPrompt:(NSString *)prompt
                              defaultText:(NSString *)text
                         initiatedByFrame:(WKFrameInfo *)frame
                        completionHandler:(void (^)(NSString *))done
{
    NSAlert     *box = [[[NSAlert alloc] init] autorelease];
    NSTextField *field = [[[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 300, 24)] autorelease];
    (void)frame;
    [field setStringValue:text ? text : @""];
    [box setMessageText:prompt];
    [box setAccessoryView:field];
    [box addButtonWithTitle:word(@"OK")];
    [box addButtonWithTitle:word(@"Cancel")];
    [box beginSheetModalForWindow:[view window]
                completionHandler:^(NSModalResponse r) {
                    done(r == NSAlertFirstButtonReturn ? [field stringValue] : nil);
                }];
}

- (void)webView:(WKWebView *)view
    runOpenPanelWithParameters:(WKOpenPanelParameters *)params
              initiatedByFrame:(WKFrameInfo *)frame
             completionHandler:(void (^)(NSArray<NSURL *> *))done
{
    NSOpenPanel *panel = [NSOpenPanel openPanel];
    (void)frame;
    [panel setAllowsMultipleSelection:[params allowsMultipleSelection]];
    [panel setCanChooseDirectories:[params allowsDirectories]];
    [panel setCanChooseFiles:YES];
    [panel beginSheetModalForWindow:[view window]
                  completionHandler:^(NSModalResponse r) {
                      done(r == NSModalResponseOK ? [panel URLs] : nil);
                  }];
}

@end

/* ---- what the program asks ---- */

static void reply(engine *e, const qw_cmd *c)
{
    pending            **at = &e->waiting, *w;
    NSMutableDictionary *hs = [NSMutableDictionary dictionary];
    NSHTTPURLResponse   *res;
    char                *line = c->headers, *end;

    while (*at && (*at)->id != c->id)
        at = &(*at)->next;
    if (!(w = *at))
        return;
    *at = w->next;
    if (!c->status) {
        /* It was for a page, and the tab stays where it was. */
        [w->task didFailWithError:[NSError errorWithDomain:NSURLErrorDomain code:NSURLErrorCancelled userInfo:nil]];
        [w->task release];
        free(w);
        return;
    }
    for (; (end = strchr(line, '\n')) != NULL; line = end + 1) {
        char     *value = strstr(line, ": ");
        NSString *name, *before;
        *end = 0;
        if (!value)
            continue;
        *value = 0;
        name = str(line);
        before = [hs objectForKey:name];
        [hs setObject:before ? [NSString stringWithFormat:@"%@, %@", before, str(value + 2)] : str(value + 2)
               forKey:name];
    }
    res = [[[NSHTTPURLResponse alloc] initWithURL:[[w->task request] URL]
                                       statusCode:c->status
                                      HTTPVersion:@"HTTP/1.1"
                                     headerFields:hs] autorelease];
    [w->task didReceiveResponse:res];
    [w->task didReceiveData:[NSData dataWithBytes:c->body length:c->nbody]];
    [w->task didFinish];
    [w->task release];
    free(w);
}

/* Pages on disk have to be given leave to read what is next to them. */
static void go(engine *e, const char *address)
{
    NSURL *u = url_of(address);
    e->sent = is_own(u);
    if ([u isFileURL])
        [e->view loadFileURL:u allowingReadAccessToURL:[u URLByDeletingLastPathComponent]];
    else
        [e->view loadRequest:[NSURLRequest requestWithURL:u]];
}

static void drain(engine *e)
{
    qw_cmd *c = qw_drain(e->web);
    while (c) {
        qw_cmd *next = c->next;
        switch (c->kind) {
        case QW_NAVIGATE:
            go(e, c->text);
            break;
        case QW_EVAL:
            [e->view evaluateJavaScript:str(c->text) completionHandler:nil];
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
    engine *e = p;
    __sync_add_and_fetch(&e->refs, 1);
    dispatch_async(dispatch_get_main_queue(), ^{
        @autoreleasepool {
            if (e->web)
                drain(e);
            engine_unref(e);
        }
    });
}

/* ---- the guest ---- */

static int32_t create(void *ctx, const quevu_site *site)
{
    @autoreleasepool {
        qw_web  *web = ctx;
        NSView  *parent = site->parent;
        engine  *e = qw_alloc(sizeof *e);
        WKWebViewConfiguration *config = [[[WKWebViewConfiguration alloc] init] autorelease];

        e->refs = 2; /* the guest and the helper */
        e->web = web;
        *qw_native(web) = e;
        e->helper = [[QuevuWebHelper alloc] init];
        e->helper->e = e;
        e->frames = [[NSMutableArray alloc] init];

        /*
         * In a tab of outside only what the user does opens windows, and
         * they open here. In one of the program nothing opens, so there is
         * nothing to hold back: the program decides.
         */
        [[config preferences] setJavaScriptCanOpenWindowsAutomatically:qw_serves(web) ? YES : NO];
        if (qw_devtools(web))
            [[config preferences] setValue:@YES forKey:@"developerExtrasEnabled"];
        /* After the view exists it would be too late to say who answers. */
        if (qw_serves(web))
            [config setURLSchemeHandler:e->helper forURLScheme:str(qw_scheme())];
        if (*qw_script(web)) {
            WKUserScript *script =
                [[[WKUserScript alloc] initWithSource:str(qw_script(web))
                                        injectionTime:WKUserScriptInjectionTimeAtDocumentStart
                                     forMainFrameOnly:YES] autorelease];
            [[config userContentController] addUserScript:script];
            [[config userContentController] addScriptMessageHandler:e->helper name:@"quevu"];
        }
        e->view = [[QuevuWebPage alloc] initWithFrame:[parent bounds] configuration:config];
        [e->view setUIDelegate:e->helper];
        if (qw_serves(web))
            [e->view setNavigationDelegate:e->helper];
#if defined(__MAC_OS_X_VERSION_MAX_ALLOWED) && __MAC_OS_X_VERSION_MAX_ALLOWED >= 130300
        if (@available(macOS 13.3, *))
            [e->view setInspectable:qw_devtools(web) ? YES : NO];
#endif
        [parent addSubview:e->view];
        go(e, qw_home(web));
        qw_attach(web, e);
    }
    return 0;
}

static engine *engine_of(void *ctx)
{
    return *qw_native(ctx);
}

static void resize(void *ctx, int32_t width, int32_t height)
{
    [engine_of(ctx)->view setFrame:NSMakeRect(0, 0, width, height)];
}

static void focus(void *ctx, int32_t how)
{
    WKWebView *view = engine_of(ctx)->view;
    (void)how;
    [[view window] makeFirstResponder:view];
}

static void destroy(void *ctx)
{
    @autoreleasepool {
        engine  *e = engine_of(ctx);
        pending *w;

        qw_detach(e->web);
        *qw_native(e->web) = NULL;
        e->web = NULL;
        while ((w = e->waiting) != NULL) {
            e->waiting = w->next;
            [w->task didFailWithError:[NSError errorWithDomain:NSURLErrorDomain
                                                          code:NSURLErrorCancelled
                                                      userInfo:nil]];
            [w->task release];
            free(w);
        }
        [e->view stopLoading];
        [e->view setUIDelegate:nil];
        [e->view setNavigationDelegate:nil];
        /* It holds on to the helper for as long as it has it. */
        [[[e->view configuration] userContentController] removeScriptMessageHandlerForName:@"quevu"];
        [e->view removeFromSuperview];
        [e->view release];
        e->view = nil;
        [e->helper release];
        e->helper = nil;
        [e->frames release];
        e->frames = nil;
        engine_unref(e);
    }
}

void qw_engine(quevu_guest *t)
{
    t->create = create;
    t->resize = resize;
    t->focus = focus;
    t->destroy = destroy;
}
