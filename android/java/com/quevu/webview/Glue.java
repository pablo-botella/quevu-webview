package com.quevu.webview;

import android.net.Uri;
import android.os.Build;
import android.webkit.WebView;

import java.lang.reflect.InvocationHandler;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;

import org.chromium.support_lib_boundary.WebMessageBoundaryInterface;
import org.chromium.support_lib_boundary.WebViewProviderFactoryBoundaryInterface;

/**
 * What the WebView offers beyond the API of the system: a script that runs
 * before those of a page, and an object to talk with the program, both
 * only in pages of the origins given. The library androidx.webkit asks for
 * them as done here; the WebView says which ones it has.
 */
final class Glue {
    private Glue() {}

    private static WebViewProviderFactoryBoundaryInterface factory;
    private static boolean tried;

    /** The door to all of it, or null if this WebView has none. */
    static synchronized WebViewProviderFactoryBoundaryInterface factory() {
        if (!tried) {
            tried = true;
            try {
                Class<?> c = Class.forName("org.chromium.support_lib_glue.SupportLibReflectionUtil", false, loader());
                factory = proxy(WebViewProviderFactoryBoundaryInterface.class,
                        (InvocationHandler) c.getDeclaredMethod("createWebViewProviderFactory").invoke(null));
            } catch (Throwable t) {
                factory = null;
            }
        }
        return factory;
    }

    /** Where the classes of the WebView are, which is another package. */
    private static ClassLoader loader() throws ReflectiveOperationException {
        if (Build.VERSION.SDK_INT >= 28)
            return WebView.getWebViewClassLoader();
        Method m = WebView.class.getDeclaredMethod("getFactory");
        m.setAccessible(true);
        return m.invoke(null).getClass().getClassLoader();
    }

    static boolean has(WebViewProviderFactoryBoundaryInterface f, String feature) {
        for (String s : f.getSupportedFeatures())
            if (s.equals(feature))
                return true;
        return false;
    }

    /** One of the WebView, as one of the interfaces copied here. */
    static <T> T proxy(Class<T> c, InvocationHandler h) {
        return c.cast(Proxy.newProxyInstance(Glue.class.getClassLoader(), new Class<?>[] {c}, h));
    }

    /** Who hears what a page posts to an object of addWebMessageListener. */
    interface Ear {
        /** On the thread of the window. reply goes to the page that posted. */
        void heard(String text, Uri from, boolean main, InvocationHandler reply);
    }

    /** An Ear, as the WebView wants it. */
    static InvocationHandler listener(final Ear ear) {
        return new InvocationHandler() {
            @Override
            public Object invoke(Object self, Method m, Object[] a) {
                switch (m.getName()) {
                case "onPostMessage": {
                    String text = null;
                    try {
                        text = proxy(WebMessageBoundaryInterface.class, (InvocationHandler) a[1]).getData();
                    } catch (RuntimeException e) {
                        // Not a string: none of ours.
                    }
                    ear.heard(text, (Uri) a[2], (Boolean) a[3], (InvocationHandler) a[4]);
                    return null;
                }
                case "getSupportedFeatures":
                    // What this side can take: without it the WebView drops
                    // what comes. Messages come as strings.
                    return new String[] {"WEB_MESSAGE_LISTENER"};
                case "hashCode":
                    return System.identityHashCode(self);
                case "equals":
                    return self == a[0];
                case "toString":
                    return "quevu";
                default:
                    return null;
                }
            }
        };
    }
}
