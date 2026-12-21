package com.quevu.webview;

import android.content.Intent;
import android.graphics.Bitmap;
import android.net.Uri;
import android.os.Message;
import android.os.SystemClock;
import android.util.Base64;
import android.util.Log;
import android.view.ViewGroup;
import android.webkit.CookieManager;
import android.webkit.RenderProcessGoneDetail;
import android.webkit.ValueCallback;
import android.webkit.WebBackForwardList;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceRequest;
import android.webkit.WebResourceResponse;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.FrameLayout;

import java.io.ByteArrayInputStream;
import java.lang.reflect.InvocationHandler;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.Map;
import java.util.TreeMap;

import org.chromium.support_lib_boundary.JsReplyProxyBoundaryInterface;
import org.chromium.support_lib_boundary.WebViewProviderBoundaryInterface;
import org.chromium.support_lib_boundary.WebViewProviderFactoryBoundaryInterface;
import org.json.JSONException;
import org.json.JSONObject;

/**
 * The page of a tab: a WebView of the system, and what its pages ask of the
 * program. qw_android.c makes it on the thread of the window and speaks
 * for the program; everything here but what the WebView asks from its own
 * threads runs on that thread too.
 *
 * The pages of the program live at an origin of https that no network has:
 * the WebView asks here for all of it. It does not say who asks, nor give
 * the body of a request, so two objects are put in the pages of the
 * program alone: one for the functions of the program (window.quevu, see
 * bridge in attend.go) and one that brings the bodies before the requests
 * they go with (window.quevuBody, see send_android.go).
 */
final class Web {
    private static final String TAG = "quevu";
    private static final String CALLS = "quevu", BODIES = "quevuBody";
    /** The header that says which body a request goes with. */
    private static final String BODY = "X-Quevu-Body";

    private final ViewGroup parent;
    private final String home, served, script;
    private final boolean devtools;
    private final Bodies bodies = new Bodies();
    private WebView view;
    private ValueCallback<Uri[]> choosing;
    private boolean everywhere; // the WebView had no rule for the origin of home

    // Under the lock of this, as everything below.
    private long engine; // qw_android.c, until the tab is over
    private final HashMap<Long, Answer> waiting = new HashMap<>();
    private boolean atHome;  // the page in the tab is of the program
    private boolean leaving; // the tab is on its way to a page of others
    private boolean mixed;   // the page in the tab has had a frame of others
    private boolean ours;    // the last step of the way the tab goes was allowed to the program
    private String sent;     // where the program sent the tab

    private static native long request(long engine, byte[] method, byte[] url, byte[] headers, byte[] body, boolean vetted);

    private static native void message(long engine, byte[] text, byte[] origin);

    /** Why an address was not followed: as QW_AWAY_PAGE and the others in qw.h. */
    private static final int PAGE = 0, WINDOW = 1, RESOURCE = 2;

    private static native void away(long engine, byte[] url, int what);

    private static native boolean choose(long engine, Intent intent);

    private Web(long engine, ViewGroup parent, String home, String served, String script, boolean devtools) {
        this.engine = engine;
        this.parent = parent;
        this.home = home;
        this.served = served.isEmpty() ? null : served;
        this.script = script;
        this.devtools = devtools;
    }

    /**
     * Puts a page in the place of a tab, the home one on its way. served is
     * the origin of the pages of the program, or nothing if there are none;
     * script runs in each page of the origin of home before its own. Null if
     * there is no WebView, or not one that can.
     */
    static Web make(long engine, ViewGroup parent, byte[] home, byte[] served, byte[] script, boolean devtools) {
        Web w = new Web(engine, parent, text(home), text(served), text(script), devtools);
        return w.start() ? w : null;
    }

    private boolean start() {
        WebView v;
        try {
            v = new WebView(parent.getContext());
        } catch (Throwable t) {
            Log.w(TAG, "no WebView: " + t);
            return false;
        }
        if (devtools)
            WebView.setWebContentsDebuggingEnabled(true);
        WebSettings s = v.getSettings();
        s.setJavaScriptEnabled(true);
        s.setDomStorageEnabled(true);
        s.setAllowFileAccess(true);
        // In a tab of the program a page that asks for another window opens
        // none: the program is told, so there is nothing to hold back.
        s.setSupportMultipleWindows(served != null);
        s.setJavaScriptCanOpenWindowsAutomatically(served != null);
        v.setWebViewClient(new Client());
        v.setWebChromeClient(new Chrome());
        if (!(script.isEmpty() || glue(v))) {
            v.destroy();
            return false;
        }
        view = v;
        parent.addView(v, new FrameLayout.LayoutParams(-1, -1));
        go(home);
        return true;
    }

    /** What the pages of the origin of home get. False if the WebView cannot. */
    private boolean glue(WebView v) {
        WebViewProviderFactoryBoundaryInterface f = Glue.factory();
        if (f == null || !Glue.has(f, "WEB_MESSAGE_LISTENER") || !Glue.has(f, "DOCUMENT_START_SCRIPT:1")) {
            Log.w(TAG, "the WebView is too old");
            return false;
        }
        try {
            WebViewProviderBoundaryInterface p = Glue.proxy(WebViewProviderBoundaryInterface.class, f.createWebView(v));
            String[] there = {rule(Uri.parse(home))};
            try {
                p.addDocumentStartJavaScript(script, there);
            } catch (IllegalArgumentException e) {
                // An origin it has no rule for: the script looks at where it is.
                Log.i(TAG, "no rule of the WebView for " + there[0] + ": the script goes in every page");
                there = new String[] {"*"};
                everywhere = true;
                p.addDocumentStartJavaScript(script, there);
            }
            p.addWebMessageListener(CALLS, there, Glue.listener(new Glue.Ear() {
                @Override
                public void heard(String text, Uri from, boolean main, InvocationHandler reply) {
                    called(text, from, main);
                }
            }));
            if (served != null)
                p.addWebMessageListener(BODIES, new String[] {served}, Glue.listener(new Glue.Ear() {
                    @Override
                    public void heard(String text, Uri from, boolean main, InvocationHandler reply) {
                        handed(text, from, reply);
                    }
                }));
            return true;
        } catch (RuntimeException e) {
            Log.w(TAG, "the WebView refused: " + e);
            return false;
        }
    }

    /** The rule of addWebMessageListener for the origin of an address. */
    private static String rule(Uri u) {
        String scheme = u.getScheme() == null ? "" : u.getScheme().toLowerCase();
        if (!scheme.equals("http") && !scheme.equals("https"))
            return scheme + "://";
        return origin(u);
    }

    /** The origin of an address, as a page tells it. */
    private static String origin(Uri u) {
        String scheme = u.getScheme() == null ? "" : u.getScheme().toLowerCase();
        String host = u.getHost() == null ? "" : u.getHost().toLowerCase();
        int port = u.getPort();
        boolean usual = port == -1 || scheme.equals("https") && port == 443 || scheme.equals("http") && port == 80;
        return scheme + "://" + host + (usual ? "" : ":" + port);
    }

    private boolean isOwn(Uri u) {
        return served != null && served.equals(origin(u));
    }

    /* ---- what the program asks: on the thread of the window ---- */

    /** Takes the tab to a page. */
    void go(byte[] url) {
        go(text(url));
    }

    private void go(String url) {
        if (view == null)
            return;
        synchronized (this) {
            sent = bare(url);
        }
        view.loadUrl(url);
    }

    void run(byte[] js) {
        if (view != null)
            view.evaluateJavascript(text(js), null);
    }

    /** The program answers a request. */
    void answer(long id, int status, byte[] reason, byte[] headers, byte[] body) {
        Answer a;
        synchronized (this) {
            a = waiting.remove(id);
        }
        if (a == null)
            return;
        // With no answer the tab stays where it was.
        a.set(status == 0 ? refused(true) : response(a.url, status, text(reason), text(headers), body));
    }

    void focus() {
        if (view != null)
            view.requestFocus();
    }

    /** Back inside the page. False if there is nowhere to go back to. */
    boolean back() {
        if (view == null || !view.canGoBack())
            return false;
        WebBackForwardList list = view.copyBackForwardList();
        int at = list.getCurrentIndex();
        if (at > 0)
            synchronized (this) {
                // The user goes back there: the program sends the tab.
                sent = bare(list.getItemAtIndex(at - 1).getUrl());
            }
        view.goBack();
        return true;
    }

    /** What the picker of files said: once for each time choose opened it. */
    void chosen(int result, Intent data) {
        ValueCallback<Uri[]> c = choosing;
        choosing = null;
        if (c != null)
            c.onReceiveValue(WebChromeClient.FileChooserParams.parseResult(result, data));
    }

    /** The tab is over. Nothing is asked of the program after this. */
    void end() {
        synchronized (this) {
            engine = 0;
            for (Answer a : waiting.values())
                a.set(gone());
            waiting.clear();
        }
        bodies.clear();
        if (view != null) {
            parent.removeView(view);
            view.stopLoading();
            view.destroy();
            view = null;
        }
        CookieManager.getInstance().flush();
    }

    /* ---- what the pages ask ---- */

    /** The program is told of an address a tab of its own did not follow. */
    private void tell(String url, int what) {
        synchronized (this) {
            if (engine != 0)
                away(engine, bytes(url), what);
        }
    }

    /** Whether an address is one a page writes itself. */
    private static boolean written(Uri u) {
        String s = u.getScheme();
        return "about".equals(s) || "data".equals(s) || "blob".equals(s);
    }

    /** What a page of the program gets of what is not the program's. */
    private static WebResourceResponse refused(boolean page) {
        // With nothing to show, a tab stays where it was.
        return new WebResourceResponse("text/plain", "utf-8", page ? 204 : 500, page ? "No Content" : "Internal Server Error",
                new HashMap<String, String>(), new ByteArrayInputStream(new byte[0]));
    }

    /** A page of the origin of home calls a function. Only the page of the tab, not a frame in it. */
    private void called(String text, Uri from, boolean main) {
        if (text == null || !main)
            return;
        // A page whose origin is nobody's, as that of a file, says "null":
        // only the rule tells what it is, and if there is none, nothing does.
        String o = from != null && from.getScheme() != null ? origin(from) : everywhere ? "null" : home;
        synchronized (this) {
            if (engine != 0)
                message(engine, bytes(text), bytes(o));
        }
    }

    /** A page of the program gives the body of a request it is about to make. */
    private void handed(String text, Uri from, InvocationHandler reply) {
        if (text == null || from == null || !served.equals(origin(from)))
            return;
        try {
            JSONObject o = new JSONObject(text);
            Body b = new Body(o.getString("id"), o.getString("method"), bare(o.getString("url")), o.optString("type"),
                    Base64.decode(o.getString("data"), Base64.DEFAULT));
            bodies.put(b);
            if (o.optBoolean("ack"))
                Glue.proxy(JsReplyProxyBoundaryInterface.class, reply).postMessage(b.id);
        } catch (JSONException | IllegalArgumentException e) {
            Log.w(TAG, "a body that cannot be read: " + e);
        }
    }

    private final class Client extends WebViewClient {
        @Override
        public WebResourceResponse shouldInterceptRequest(WebView v, WebResourceRequest r) {
            return served == null ? null : intercept(r);
        }

        /*
         * The tab, or a frame in it, goes to another page because a page
         * says so. A tab of the program goes to its own pages and no other,
         * and the program is told of the rest. To a page of the program it
         * goes from another of the program. What the program and the user do
         * (loadUrl, back) does not come here.
         */
        @Override
        public boolean shouldOverrideUrlLoading(WebView v, WebResourceRequest r) {
            if (served != null && !isOwn(r.getUrl()) && !written(r.getUrl())) {
                tell(r.getUrl().toString(), r.isForMainFrame() ? PAGE : RESOURCE);
                return true;
            }
            if (!r.isForMainFrame() || !isOwn(r.getUrl()))
                return false;
            synchronized (Web.this) {
                return !(r.isRedirect() ? ours : atHome && !leaving);
            }
        }

        @Override
        public void onPageStarted(WebView v, String url, Bitmap icon) {
            boolean own = isOwn(Uri.parse(url));
            synchronized (Web.this) {
                atHome = own;
                leaving = false;
                mixed = false;
            }
        }

        @Override
        public boolean onRenderProcessGone(WebView v, RenderProcessGoneDetail detail) {
            lost(v);
            return true;
        }
    }

    private final class Chrome extends WebChromeClient {
        /*
         * A page of the program wants another window. The WebView does not
         * say for which address: it gives a view of nothing to go there,
         * and that one tells, goes nowhere and is thrown away.
         */
        @Override
        public boolean onCreateWindow(WebView v, boolean dialog, boolean user, Message result) {
            final WebView probe;
            try {
                probe = new WebView(v.getContext());
            } catch (Throwable t) {
                return false;
            }
            probe.setWebViewClient(new WebViewClient() {
                private boolean told;

                private void once(WebView p, String url) {
                    if (told)
                        return;
                    told = true;
                    tell(url, WINDOW);
                    p.post(new Runnable() {
                        @Override
                        public void run() {
                            probe.stopLoading();
                            probe.destroy();
                        }
                    });
                }

                @Override
                public boolean shouldOverrideUrlLoading(WebView p, WebResourceRequest r) {
                    once(p, r.getUrl().toString());
                    return true;
                }

                @Override
                public void onPageStarted(WebView p, String url, Bitmap icon) {
                    once(p, url);
                }

                @Override
                public WebResourceResponse shouldInterceptRequest(WebView p, WebResourceRequest r) {
                    return refused(false);
                }
            });
            ((WebView.WebViewTransport) result.obj).setWebView(probe);
            result.sendToTarget();
            return true;
        }

        @Override
        public boolean onShowFileChooser(WebView v, ValueCallback<Uri[]> callback, FileChooserParams params) {
            Intent intent;
            try {
                intent = params.createIntent();
            } catch (RuntimeException e) {
                return false;
            }
            synchronized (Web.this) {
                if (engine == 0 || choosing != null)
                    return false;
                choosing = callback;
                // The answer always comes, sometimes before this returns.
                choose(engine, intent);
            }
            return true;
        }
    }

    /**
     * The process that drew the page is over, killed by the system or
     * fallen. The view cannot be used again: another starts at home.
     */
    private void lost(WebView v) {
        parent.removeView(v);
        v.destroy();
        if (v != view)
            return;
        view = null;
        synchronized (this) {
            if (engine == 0)
                return;
            atHome = leaving = mixed = ours = false;
        }
        if (!start())
            Log.w(TAG, "the page could not start again");
    }

    /* ---- requests ---- */

    private WebResourceResponse intercept(WebResourceRequest r) {
        Uri u = r.getUrl();
        boolean main = r.isForMainFrame();
        Map<String, String> hs = r.getRequestHeaders();
        if (!isOwn(u)) {
            if (written(u))
                return null;
            // Nothing of others comes to a tab of the program.
            tell(u.toString(), main ? PAGE : RESOURCE);
            return refused(main);
        }
        String url = u.toString(), method = r.getMethod();
        boolean vetted;
        synchronized (this) {
            if (main) {
                vetted = bare(url).equals(sent) || (r.isRedirect() ? ours : atHome && !leaving);
                if (bare(url).equals(sent))
                    sent = null;
                ours = vetted;
            } else {
                vetted = atHome && !leaving && !mixed;
            }
        }
        // The body, if the page gave it before.
        Body b = null;
        String id = header(hs, BODY);
        if (id != null)
            b = bodies.take(id, 10000);
        else if (!method.equals("GET") && !method.equals("HEAD"))
            b = bodies.next(method, bare(url));
        StringBuilder h = new StringBuilder();
        for (Map.Entry<String, String> e : hs.entrySet()) {
            String name = e.getKey();
            if (name.equalsIgnoreCase(BODY) || b != null && name.equalsIgnoreCase("Content-Type"))
                continue;
            line(h, name, e.getValue());
        }
        if (b != null && !b.type.isEmpty())
            line(h, "Content-Type", b.type);
        // Only a page of the program has the id of a body it gave.
        if (b != null && id != null && header(hs, "Origin") == null)
            line(h, "Origin", served);
        String cookies = CookieManager.getInstance().getCookie(url);
        if (cookies != null && header(hs, "Cookie") == null)
            line(h, "Cookie", cookies);

        Answer a = new Answer(url);
        synchronized (this) {
            if (engine == 0)
                return gone();
            long n = request(engine, bytes(method), bytes(url), bytes(h.toString()), b == null ? new byte[0] : b.data, vetted);
            waiting.put(n, a);
        }
        WebResourceResponse res = a.await();
        if (main && vetted)
            synchronized (this) {
                // The page that comes is the program's, and has no frames yet.
                atHome = true;
                leaving = false;
                mixed = false;
            }
        return res;
    }

    private static String header(Map<String, String> hs, String name) {
        for (Map.Entry<String, String> e : hs.entrySet())
            if (e.getKey().equalsIgnoreCase(name))
                return e.getValue();
        return null;
    }

    private static void line(StringBuilder b, String name, String value) {
        b.append(name.replaceAll("[\r\n]", " ")).append(": ").append(value.replaceAll("[\r\n]", " ")).append('\n');
    }

    /** An address without what follows #, which no request carries. */
    private static String bare(String url) {
        int at = url.indexOf('#');
        return at < 0 ? url : url.substring(0, at);
    }

    /** What the program answered, as the WebView takes it. */
    private static WebResourceResponse response(String url, int status, String reason, String headers, byte[] body) {
        String mime = null, charset = null;
        TreeMap<String, String> hs = new TreeMap<>(String.CASE_INSENSITIVE_ORDER);
        CookieManager cookies = CookieManager.getInstance();
        boolean baked = false;
        for (String l : headers.split("\n")) {
            int at = l.indexOf(": ");
            if (at <= 0)
                continue;
            String name = l.substring(0, at), value = l.substring(at + 2);
            if (name.equalsIgnoreCase("Set-Cookie")) {
                // The WebView keeps them, not the answer.
                cookies.setCookie(url, value);
                baked = true;
                continue;
            }
            if (name.equalsIgnoreCase("Content-Type")) {
                String[] parts = value.split(";");
                mime = parts[0].trim();
                for (int i = 1; i < parts.length; i++) {
                    String p = parts[i].trim();
                    if (p.toLowerCase().startsWith("charset="))
                        charset = p.substring(8).replace("\"", "").trim();
                }
            }
            String before = hs.get(name);
            hs.put(name, before == null ? value : before + ", " + value);
        }
        if (baked)
            cookies.flush();
        // The WebView takes no redirections from here.
        if (status < 200 || status > 599 || status >= 300 && status < 400) {
            Log.w(TAG, "an answer the WebView cannot take: " + status + " for " + url);
            status = 502;
            reason = "Bad Gateway";
        }
        if (reason.isEmpty())
            reason = "Status " + status;
        return new WebResourceResponse(mime, charset, status, reason, hs, new ByteArrayInputStream(body));
    }

    private static WebResourceResponse gone() {
        return new WebResourceResponse("text/plain", "utf-8", 503, "Gone", new HashMap<String, String>(),
                new ByteArrayInputStream(new byte[0]));
    }

    /** A request that waits for its answer. */
    private static final class Answer {
        final String url;
        private WebResourceResponse res;

        Answer(String url) {
            this.url = url;
        }

        synchronized void set(WebResourceResponse r) {
            res = r;
            notifyAll();
        }

        synchronized WebResourceResponse await() {
            while (res == null)
                try {
                    wait();
                } catch (InterruptedException e) {
                    return gone();
                }
            return res;
        }
    }

    /** The body of a request, as the page gave it. */
    private static final class Body {
        final String id, method, url, type;
        final byte[] data;
        final long at = SystemClock.uptimeMillis();

        Body(String id, String method, String url, String type, byte[] data) {
            this.id = id;
            this.method = method;
            this.url = url;
            this.type = type;
            this.data = data;
        }
    }

    /** The bodies on their way, until their requests come. */
    private static final class Bodies {
        private final ArrayList<Body> all = new ArrayList<>();

        synchronized void put(Body b) {
            // One whose request never came is not kept for ever.
            long old = SystemClock.uptimeMillis() - 60000;
            for (int i = all.size() - 1; i >= 0; i--)
                if (all.get(i).at < old)
                    all.remove(i);
            all.add(b);
            notifyAll();
        }

        /** The body with that id, waiting for it a while if it is not there yet. */
        synchronized Body take(String id, long ms) {
            long end = SystemClock.uptimeMillis() + ms;
            for (;;) {
                for (int i = 0; i < all.size(); i++)
                    if (all.get(i).id.equals(id))
                        return all.remove(i);
                long left = end - SystemClock.uptimeMillis();
                if (left <= 0)
                    return null;
                try {
                    wait(left);
                } catch (InterruptedException e) {
                    return null;
                }
            }
        }

        /** The first body given for a request like this one: a form, which carries no id. */
        synchronized Body next(String method, String url) {
            for (int i = 0; i < all.size(); i++) {
                Body b = all.get(i);
                if (b.method.equals(method) && b.url.equals(url))
                    return all.remove(i);
            }
            return null;
        }

        synchronized void clear() {
            all.clear();
            notifyAll();
        }
    }

    private static String text(byte[] b) {
        return new String(b, StandardCharsets.UTF_8);
    }

    private static byte[] bytes(String s) {
        return s.getBytes(StandardCharsets.UTF_8);
    }
}
