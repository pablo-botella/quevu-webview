package org.chromium.support_lib_boundary;

import java.lang.reflect.InvocationHandler;

/** What one WebView does. See WebViewProviderFactoryBoundaryInterface. */
public interface WebViewProviderBoundaryInterface {
    InvocationHandler addDocumentStartJavaScript(String script, String[] allowedOriginRules);

    void addWebMessageListener(String jsObjectName, String[] allowedOriginRules, InvocationHandler listener);
}
