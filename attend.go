package qwebview

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"log"
	"net/http"
	"net/url"
	"runtime"
	"runtime/debug"
	"strings"
	"sync"
)

// attendant answers what the page of a tab asks.
type attendant struct {
	t       *Tab
	handler http.Handler
	away    func(Away)
	policy  string // what the pages of the program may bring, as a browser reads it
	funcs   map[string]func([]json.RawMessage) (any, error)
	ctx     context.Context
	cancel  context.CancelFunc
	mu      sync.Mutex
	last    chan struct{} // closed when the last thing queued is done
}

func newAttendant(t *Tab, h http.Handler, away func(Away), funcs map[string]func([]json.RawMessage) (any, error)) *attendant {
	a := &attendant{t: t, handler: h, away: away, funcs: funcs, last: make(chan struct{})}
	if h != nil {
		a.policy = policyOf(t.home)
	}
	a.ctx, a.cancel = context.WithCancel(context.Background())
	close(a.last)
	return a
}

// attend is called with one thing at a time and does not wait for it.
func (a *attendant) attend(ev event) {
	if ev.kind == evRequest {
		go a.request(ev)
		return
	}
	if ev.kind == evAway {
		a.tell(Away{URL: ev.a, What: ev.what})
		return
	}
	a.queue(func() { a.call(ev) })
}

// queue runs f after everything queued before it, and does not wait.
func (a *attendant) queue(f func()) {
	a.mu.Lock()
	before, done := a.last, make(chan struct{})
	a.last = done
	a.mu.Unlock()
	go func() {
		defer close(done)
		<-before
		f()
	}()
}

// tell gives the program an address the tab did not follow, in its turn.
func (a *attendant) tell(to Away) {
	if a.away == nil {
		return
	}
	a.queue(func() {
		defer func() {
			if p := recover(); p != nil {
				log.Printf("qwebview: panic telling of %s: %v\n%s", to.URL, p, debug.Stack())
			}
		}()
		a.away(to)
	})
}

// policyOf is the Content-Security-Policy every answer of the program
// carries: its pages bring nothing from another origin. The engines hold
// the door too, each as far as it can; this is the part they all read the
// same way. What a page writes itself, in a data: or a blob: address or in
// line, is its own. A policy of the handler's is kept: the browser obeys
// both.
func policyOf(home *url.URL) string {
	own := "'self' " + originOf(home)
	if home.Scheme != "https" && home.Scheme != "http" {
		// A protocol of the program's: not every engine takes a host with it.
		own = "'self' " + home.Scheme + ":"
	}
	return "default-src " + own + " data: blob: 'unsafe-inline' 'unsafe-eval'; frame-src " + own +
		" blob:; form-action " + own + "; base-uri " + own
}

/* ---- requests ---- */

// response is an http.ResponseWriter that keeps everything.
type response struct {
	header http.Header
	status int
	sent   http.Header // the headers as they were when the status was written
	body   bytes.Buffer
	stay   bool // it is no answer: the tab is not to go where it was going
}

func (r *response) Header() http.Header { return r.header }

func (r *response) WriteHeader(status int) {
	// The ones below 200 are news on the way, and there is nobody to tell.
	if r.status != 0 || status < 200 {
		return
	}
	r.status = status
	r.sent = r.header.Clone()
}

func (r *response) Write(p []byte) (int, error) {
	r.WriteHeader(http.StatusOK)
	return r.body.Write(p)
}

func (a *attendant) request(ev event) {
	res := a.follow(ev, a.answer(ev))
	if res.stay {
		a.t.native.reply(ev.id, 0, "", nil)
		return
	}
	body := res.body.Bytes()
	if len(body) > 0 && res.sent.Get("Content-Type") == "" {
		res.sent.Set("Content-Type", http.DetectContentType(body))
	}
	res.sent.Add("Content-Security-Policy", a.policy)
	if ev.a == http.MethodHead || res.status == http.StatusNoContent || res.status == http.StatusNotModified {
		body = nil
	}
	a.t.native.reply(ev.id, res.status, headerLines(res.sent), body)
}

// answer is what the handler says to a request.
func (a *attendant) answer(ev event) *response {
	res := &response{header: make(http.Header)}
	if !a.serve(res, ev) {
		// What a handler that failed had written is not an answer.
		res = &response{header: make(http.Header)}
		http.Error(res, http.StatusText(http.StatusInternalServerError), http.StatusInternalServerError)
	}
	res.WriteHeader(http.StatusOK)
	return res
}

// follow does what the engines leave undone with pages served by the
// program, since they only expect a redirection of a real server: a page is
// sent where it has to go, and for anything else the request is
// made again and its answer is the one that counts.
func (a *attendant) follow(ev event, res *response) *response {
	for range 10 {
		same := false
		switch res.status {
		case http.StatusMovedPermanently, http.StatusFound, http.StatusSeeOther:
		case http.StatusTemporaryRedirect, http.StatusPermanentRedirect:
			same = true
		default:
			return res
		}
		from, err := url.Parse(ev.b)
		if err != nil || res.sent.Get("Location") == "" {
			return res
		}
		to, err := from.Parse(res.sent.Get("Location"))
		if err != nil {
			return res
		}
		if originOf(to) != originOf(from) {
			if !strings.Contains(headerOf(ev.headers, "Accept"), "text/html") {
				return res
			}
			// The handler sends the tab to a page of others. It does not
			// go, and stays where it was.
			a.tell(Away{URL: to.String(), What: Page})
			return &response{stay: true}
		}
		if strings.Contains(headerOf(ev.headers, "Accept"), "text/html") && !(same && ev.a != http.MethodGet) {
			// The way to go without leaving a step behind in the history.
			where, _ := json.Marshal(to.String())
			page := &response{header: res.sent}
			page.header.Del("Location")
			page.header.Set("Content-Type", "text/html; charset=utf-8")
			fmt.Fprintf(page, "<!DOCTYPE html><script>location.replace(%s)</script>", where)
			return page
		}
		ev.b = to.String()
		if !same && ev.a != http.MethodHead {
			ev.a, ev.body = http.MethodGet, nil
		}
		res = a.answer(ev)
	}
	return res
}

// headerOf looks for a header in the lines the engine gave.
func headerOf(lines, name string) string {
	for line := range strings.SplitSeq(lines, "\n") {
		if n, value, found := strings.Cut(line, ": "); found && strings.EqualFold(n, name) {
			return value
		}
	}
	return ""
}

// serve runs the handler. It returns false if there was no way to.
func (a *attendant) serve(res *response, ev event) (ok bool) {
	defer func() {
		if p := recover(); p != nil {
			ok = false
			if p != http.ErrAbortHandler {
				log.Printf("qwebview: panic serving %s: %v\n%s", ev.b, p, debug.Stack())
			}
		}
	}()
	req, err := http.NewRequestWithContext(a.ctx, ev.a, ev.b, bytes.NewReader(ev.body))
	if err != nil {
		return false
	}
	for line := range strings.SplitSeq(ev.headers, "\n") {
		if name, value, found := strings.Cut(line, ": "); found {
			req.Header.Add(name, value)
		}
	}
	// As a server fills it in.
	req.RequestURI = req.URL.RequestURI()
	if !own(req, ev.vetted) {
		http.Error(res, "only for pages of this program", http.StatusForbidden)
		return true
	}
	a.handler.ServeHTTP(res, req)
	return true
}

// own says whether a request comes from the program or from a page of it.
// The headers come first, for a page cannot write these two: whatever they
// say is so. Without them it is for the engine to know, and that is not
// enough to change something where it may miss who asks: in a frame with a
// page of others.
func own(r *http.Request, vetted bool) bool {
	self := r.URL.Scheme + "://" + r.URL.Host
	if from := r.Header.Get("Origin"); from != "" {
		return from == self
	}
	if from := r.Header.Get("Referer"); from != "" {
		return from == self || strings.HasPrefix(from, self+"/")
	}
	safe := r.Method == http.MethodGet || r.Method == http.MethodHead || r.Method == http.MethodOptions
	return vetted && (safe || runtime.GOOS == "linux")
}

func headerLines(h http.Header) string {
	var b strings.Builder
	clean := strings.NewReplacer("\r", " ", "\n", " ")
	for name, values := range h {
		for _, v := range values {
			fmt.Fprintf(&b, "%s: %s\n", clean.Replace(name), clean.Replace(v))
		}
	}
	return b.String()
}

/* ---- functions ---- */

// call runs a function a page called and tells the page how it went.
func (a *attendant) call(ev event) {
	var msg struct {
		Key  string            `json:"key"`
		ID   string            `json:"id"`
		Name string            `json:"name"`
		Args []json.RawMessage `json:"args"`
		Away string            `json:"away"`
	}
	// The engine says which page is in the tab, and the key that it is the
	// page who calls and not a frame in it: WebKit does not tell those apart.
	from, err := url.Parse(ev.b)
	if err != nil || originOf(from) != originOf(a.t.home) {
		return
	}
	if json.NewDecoder(strings.NewReader(ev.a)).Decode(&msg) != nil || msg.Key != a.t.key {
		return
	}
	if msg.Away != "" {
		// The page was refused something by the policy, and its script says so.
		a.tell(Away{URL: msg.Away, What: Resource})
		return
	}
	fn := a.funcs[msg.Name]
	if fn == nil {
		return
	}
	value, err := run(fn, msg.Args)
	var out []byte
	if err == nil {
		out, err = json.Marshal(value)
	}
	if err != nil {
		out, _ = json.Marshal(err.Error())
	}
	id, _ := json.Marshal(msg.ID)
	a.t.native.eval(fmt.Sprintf("window.__quevu&&__quevu(%s,%t,%s)", id, err == nil, out))
}

func run(fn func([]json.RawMessage) (any, error), args []json.RawMessage) (value any, err error) {
	defer func() {
		if p := recover(); p != nil {
			log.Printf("qwebview: panic in a function called by a page: %v\n%s", p, debug.Stack())
			err = fmt.Errorf("%v", p)
		}
	}()
	return fn(args)
}

// bridge is the script that gives a page the functions of the program, and
// tells the program what the page was refused from outside. The key is
// known to nobody else: the script runs before those of the page,
// and in a page or a frame of others it leaves at once, telling nothing. The
// answers are told apart by a name nobody can guess, so one that comes
// late does not land on the page that came after.
func bridge(origin, key string, names []string) string {
	if names == nil {
		names = []string{}
	}
	o, _ := json.Marshal(origin)
	k, _ := json.Marshal(key)
	n, _ := json.Marshal(names)
	return fmt.Sprintf(`(function (origin, key, names) {
  "use strict";
  if (window !== window.top || location.protocol + "//" + location.host !== origin) return;
  var port = window.chrome && window.chrome.webview || window.webkit && window.webkit.messageHandlers.quevu || window.quevu;
  var waiting = new Map(), page = Math.random().toString(36).slice(2) + Date.now().toString(36), n = 0;
  document.addEventListener("securitypolicyviolation", function (ev) {
    if (/^[a-z][a-z0-9+.-]*:/i.test(ev.blockedURI || "")) port.postMessage(JSON.stringify({key: key, away: ev.blockedURI}));
  });
  Object.defineProperty(window, "__quevu", {value: function (id, ok, value) {
    var w = waiting.get(id);
    if (!w) return;
    waiting.delete(id);
    if (ok) w[0](value); else w[1](new Error(value));
  }});
  names.forEach(function (name) {
    window[name] = function () {
      var args = Array.prototype.slice.call(arguments), id = page + "-" + ++n;
      return new Promise(function (resolve, reject) {
        var text = JSON.stringify({key: key, id: id, name: name, args: args});
        waiting.set(id, [resolve, reject]);
        port.postMessage(text);
      });
    };
  });
})(%s, %s, %s);`, o, k, n)
}
