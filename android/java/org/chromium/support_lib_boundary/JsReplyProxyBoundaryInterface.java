package org.chromium.support_lib_boundary;

/** The way back to the page that sent a message. See WebViewProviderFactoryBoundaryInterface. */
public interface JsReplyProxyBoundaryInterface {
    void postMessage(String message);
}
