package org.chromium.support_lib_boundary;

import android.webkit.WebView;

import java.lang.reflect.InvocationHandler;

/*
 * The doors the WebView opens beyond the API of the system, the ones the
 * library androidx.webkit goes through. The WebView finds a method by the
 * name of its interface, its own name and its parameters: these four
 * interfaces carry the same, and only what quevu uses.
 */

/** Where everything else comes from. */
public interface WebViewProviderFactoryBoundaryInterface {
    InvocationHandler createWebView(WebView webview);

    String[] getSupportedFeatures();
}
