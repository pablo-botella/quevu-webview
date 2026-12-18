package qwebview

import "encoding/json"

// sending is the script that brings the program the body of what its own
// pages send, which the WebView of Android does not give with the request.
// It runs in each page and frame of the program before their own scripts,
// and hands the body to the engine through window.quevuBody, an object
// only those pages have, just before the request goes: fetch and
// XMLHttpRequest say in a header which body is theirs, and a form, which
// cannot, waits until the engine has it. What a worker sends, it does not
// see.
func sending(origin string, serves bool) string {
	if !serves {
		return ""
	}
	o, _ := json.Marshal(origin)
	return "(function (origin) {" + sendScript + "})(" + string(o) + ");"
}

const sendScript = `
  "use strict";
  var port = window.quevuBody;
  if (!port || location.protocol + "//" + location.host !== origin) return;
  var waiting = new Map(), n = 0, tag = Math.random().toString(36).slice(2) + Date.now().toString(36);
  port.addEventListener("message", function (ev) {
    var done = waiting.get(ev.data);
    if (done) {
      waiting.delete(ev.data);
      done();
    }
  });
  function own(url) {
    try { return new URL(url, document.baseURI).origin === origin; } catch (e) { return false; }
  }
  function base64(bytes) {
    var s = "", b = ArrayBuffer.isView(bytes) ? new Uint8Array(bytes.buffer, bytes.byteOffset, bytes.byteLength) : new Uint8Array(bytes);
    for (var i = 0; i < b.length; i += 32768) s += String.fromCharCode.apply(null, b.subarray(i, i + 32768));
    return btoa(s);
  }
  // hand gives the engine the body of a request about to go, and returns
  // the id the request says it with.
  function hand(method, url, type, bytes, ack) {
    var id = tag + "-" + ++n;
    url = new URL(url, document.baseURI).href.replace(/#.*$/, "");
    port.postMessage(JSON.stringify({id: id, method: method, url: url, type: type || "", data: base64(bytes), ack: ack}));
    return id;
  }
  // handed is for a request that cannot say it: it goes once the engine has the body.
  function handed(method, url, type, bytes) {
    return new Promise(function (resolve) { waiting.set(hand(method, url, type, bytes, true), resolve); });
  }

  var fetch0 = window.fetch;
  window.fetch = function (input, init) {
    var req;
    try { req = new Request(input, init); } catch (e) { return fetch0.apply(this, arguments); }
    if (req.method === "GET" || req.method === "HEAD" || !own(req.url)) return fetch0.apply(this, arguments);
    return req.clone().arrayBuffer().then(function (bytes) {
      var type = req.headers.get("Content-Type");
      // Such a request drops the headers of its own.
      if (req.mode === "no-cors")
        return handed(req.method, req.url, type, bytes).then(function () { return fetch0.call(window, new Request(req, {body: bytes})); });
      var headers = new Headers(req.headers);
      headers.set("X-Quevu-Body", hand(req.method, req.url, type, bytes, false));
      return fetch0.call(window, new Request(req, {headers: headers, body: bytes}));
    });
  };

  var X = XMLHttpRequest.prototype, open0 = X.open, send0 = X.send, set0 = X.setRequestHeader, asked = new WeakMap();
  X.open = function (method, url) {
    try {
      asked.set(this, {method: String(method).toUpperCase(), url: new URL(url, document.baseURI).href, sync: arguments.length > 2 && !arguments[2], type: null});
    } catch (e) {
      asked.delete(this);
    }
    return open0.apply(this, arguments);
  };
  X.setRequestHeader = function (name, value) {
    var a = asked.get(this);
    if (a && String(name).toLowerCase() === "content-type") a.type = a.type === null ? String(value) : a.type + ", " + value;
    return set0.apply(this, arguments);
  };
  X.send = function (body) {
    var x = this, a = asked.get(x), req, type = null;
    if (!a || body == null || a.method === "GET" || a.method === "HEAD" || !own(a.url)) return send0.apply(x, arguments);
    if (body instanceof Document) {
      type = (body instanceof HTMLDocument ? "text/html" : "application/xml") + ";charset=UTF-8";
      body = new XMLSerializer().serializeToString(body);
    }
    try { req = new Request(a.url, {method: a.method, body: body}); } catch (e) { return send0.apply(x, arguments); }
    // What the page says the body is, as the browser would have sent it.
    type = a.type !== null ? a.type : type || req.headers.get("Content-Type");
    function go(bytes) {
      set0.call(x, "X-Quevu-Body", hand(a.method, a.url, type, bytes, false));
      if (type && a.type === null) set0.call(x, "Content-Type", type);
      return send0.call(x, bytes);
    }
    if (a.sync) {
      // Nothing can wait here: what cannot be read at once goes without its body.
      var now = typeof body === "string" ? new TextEncoder().encode(body) :
        body instanceof URLSearchParams ? new TextEncoder().encode(body.toString()) :
        body instanceof ArrayBuffer || ArrayBuffer.isView(body) ? body : null;
      return now ? go(now) : send0.apply(x, arguments);
    }
    req.arrayBuffer().then(go).catch(function () {});
  };

  var F = HTMLFormElement.prototype, submit0 = F.submit;
  function getter(name) { return Object.getOwnPropertyDescriptor(F, name).get; }
  var actionOf = getter("action"), methodOf = getter("method"), enctypeOf = getter("enctype");
  // Where and how a form goes, as the browser reads it: its button may say otherwise.
  function how(form, by) {
    function over(attr, prop, own) { return by && by.hasAttribute(attr) ? by[prop] : own.call(form); }
    return {
      method: over("formmethod", "formMethod", methodOf).toUpperCase(),
      action: over("formaction", "formAction", actionOf),
      enctype: over("formenctype", "formEnctype", enctypeOf),
      target: by && by.hasAttribute("formtarget") ? by.formTarget : null
    };
  }
  var withButton = (function () {
    try {
      var f = document.createElement("form"), b = document.createElement("button");
      b.name = "q";
      b.value = "v";
      f.appendChild(b);
      return new FormData(f, b).get("q") === "v";
    } catch (e) {
      return false;
    }
  })();
  function entries(form, by) {
    if (!by || withButton) return by ? new FormData(form, by) : new FormData(form);
    var data = new FormData(form);
    if (by.name) data.append(by.name, by.value);
    return data;
  }
  function lines(s) { return String(s).replace(/\r\n|\r|\n/g, "\r\n"); }
  function bodyOf(data, enctype) {
    if (enctype === "multipart/form-data") {
      var req = new Request(location.href, {method: "POST", body: data});
      return req.arrayBuffer().then(function (bytes) { return {type: req.headers.get("Content-Type"), bytes: bytes}; });
    }
    var plain = enctype === "text/plain", text = plain ? "" : new URLSearchParams();
    data.forEach(function (value, name) {
      value = typeof value === "string" ? value : value.name;
      if (plain) text += lines(name) + "=" + lines(value) + "\r\n";
      else text.append(lines(name), lines(value));
    });
    return Promise.resolve({type: plain ? "text/plain" : "application/x-www-form-urlencoded", bytes: new TextEncoder().encode(String(text))});
  }
  function send(form, by, h) {
    return bodyOf(entries(form, by), h.enctype).then(function (b) { return handed("POST", h.action, b.type, b.bytes); });
  }
  // go sends the form where its button said, now that the engine has the body.
  function go(form, h) {
    var names = ["action", "method", "target"], kept = names.map(function (n) { return form.getAttribute(n); });
    form.setAttribute("action", h.action);
    form.setAttribute("method", "post");
    if (h.target !== null) form.setAttribute("target", h.target);
    try {
      submit0.call(form);
    } finally {
      names.forEach(function (n, i) { if (kept[i] === null) form.removeAttribute(n); else form.setAttribute(n, kept[i]); });
    }
  }
  window.addEventListener("submit", function (ev) {
    var form = ev.target, by = ev.submitter || null, h;
    if (ev.defaultPrevented || !(form instanceof HTMLFormElement)) return;
    h = how(form, by);
    if (h.method !== "POST" || !own(h.action)) return;
    ev.preventDefault();
    send(form, by, h).then(function () { go(form, h); });
  });
  F.submit = function () {
    var form = this, h = how(form, null);
    if (h.method !== "POST" || !own(h.action)) return submit0.call(form);
    send(form, null, h).then(function () { go(form, h); });
  };

  var beacon0 = navigator.sendBeacon;
  if (beacon0)
    navigator.sendBeacon = function (url, data) {
      if (data == null || !own(url)) return beacon0.apply(navigator, arguments);
      window.fetch(url, {method: "POST", body: data, keepalive: true, credentials: "include"}).catch(function () {});
      return true;
    };
`
