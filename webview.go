// Package qwebview puts pages of the web in a tab of a quevu window.
//
//	tab := qwebview.Open(w, "Orders", qwebview.Handler(mux), away)
//
// There are two kinds of tab, and one never turns into the other.
//
// A tab of the program, which Open opens, shows what the program gives it:
//
//   - Handler: an http.Handler of the program. The page is made of what it
//     answers, as in any web application, but there is no server: no port
//     is opened and no socket is used, and nothing outside the program can
//     reach it. The engine asks, and the handler answers, in memory.
//   - HTML: one page the program already has as a string. No sockets
//     either.
//
// Such a tab goes nowhere else and brings nothing from anywhere else: no
// page, picture, script, frame nor request of another origin. Every
// address it does not follow is given to a function of the program, which
// Open asks for. With Func its pages can call functions of the program,
// and with Eval the program can do something in the page. Neither uses
// sockets.
//
// A tab of outside, which OpenURL opens, shows a page that lives somewhere
// else, on the network or on disk. It has no functions of the program and
// reaches nothing of it.
//
// The page is drawn by the engine the system brings: WebView2 (Edge) on
// Windows, WebKitGTK on Linux, WKWebView (Safari) on macOS, the WebView of
// the system on Android. It is looked for when the tab opens, so a program
// with this package starts on a machine that has none: the tab ends with
// ErrNoEngine.
//
// It is a module apart from quevu so that a program that shows no pages
// carries nothing of this.
package qwebview

import (
	"crypto/rand"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"sync"

	"github.com/pablo-botella/quevu/qui"
)

// ErrNoEngine is how a tab ends where there is nothing to draw a page
// with: WebView2 or WebKitGTK is not installed, the WebView of Android is
// missing or too old, or the program was built without cgo.
var ErrNoEngine = errors.New("qwebview: there is no web engine on this machine")

var errNoAnswer = errors.New("qwebview: the web engine does not answer")

type startError struct{ code int }

func (e *startError) Error() string {
	return fmt.Sprintf("qwebview: the web engine could not start (%#08x)", uint32(e.code))
}

// Source is what a tab of the program shows: Handler or HTML.
type Source struct {
	handler http.Handler
}

// Handler shows what an http.Handler of the program answers, starting with
// "/". The files of an fs.FS, for instance, are http.FileServerFS(files).
//
// The handler is called in a goroutine for each request, as a server would,
// and the context of the request ends with the tab. Two things are not as
// in a server: an answer is sent whole when the handler returns, so there
// is no streaming and no WebSocket (Eval is the way to tell a page
// something new); and pages should use paths ("/data") and not whole
// addresses, since the one they live at changes with the system.
//
// Only the program and its own pages get here, and the pages get nothing
// from anywhere else. What a page needs from outside it asks the handler
// for, and the handler fetches it: being a proxy is the program's choice.
func Handler(h http.Handler) Source {
	return Source{handler: h}
}

// HTML shows one page.
func HTML(page string) Source {
	return Handler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != "/" {
			http.NotFound(w, r)
			return
		}
		w.Header().Set("Content-Type", "text/html; charset=utf-8")
		w.Write([]byte(page))
	}))
}

// What is the reason an address reached the function of Open.
type What int

const (
	// Page: the tab was sent to a page that is not of the program, by a
	// link, a script, a form or a redirection. It stays where it was.
	Page What = iota
	// Window: a page asked for another window, with a link that has a
	// target or with window.open. Nothing is opened. The address may be
	// one of the program.
	Window
	// Resource: a page asked for something that is not of the program: a
	// picture, a script, a style, a frame, a fetch. It is refused.
	Resource
)

func (w What) String() string {
	switch w {
	case Page:
		return "page"
	case Window:
		return "window"
	case Resource:
		return "resource"
	}
	return fmt.Sprintf("What(%d)", int(w))
}

// Away is an address a tab of the program was asked for and did not
// follow.
type Away struct {
	URL  string
	What What
}

// protocol is the one of the pages the program serves.
var protocol = scheme{name: "quevu"}

type scheme struct {
	mu   sync.Mutex
	name string
	used bool
}

func (s *scheme) use() string {
	s.mu.Lock()
	defer s.mu.Unlock()
	s.used = true
	return s.name
}

func (s *scheme) set(name string) error {
	ok := name != "" && len(name) <= 32 && name[0] >= 'a' && name[0] <= 'z'
	for _, c := range []byte(name) {
		ok = ok && (c >= 'a' && c <= 'z' || c >= '0' && c <= '9')
	}
	if !ok {
		return fmt.Errorf("qwebview: %q cannot be a protocol: up to 32 small letters and digits, a letter first", name)
	}
	switch name {
	case "about", "app", "blob", "chrome", "cid", "data", "devtools", "edge", "file", "filesystem", "ftp",
		"http", "https", "javascript", "mailto", "resource", "tel", "webkit", "ws", "wss":
		return fmt.Errorf("qwebview: the protocol %q is taken", name)
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.used && name != s.name {
		return errors.New("qwebview: Scheme has to come before the first tab")
	}
	s.name = name
	return nil
}

// Scheme gives a name to the protocol the pages of a Handler live at, which
// is "quevu" otherwise: with Scheme("orders") they are at "orders://app".
// Android has no protocols of a program's own, and there they are at
// "https://orders.localhost", an address no network has. There is one for
// the whole program, and it has to be said before the first Open. What
// pages keep, as localStorage, belongs to the name: with another they
// start with nothing.
func Scheme(name string) error { return protocol.set(name) }

// An Option changes how a tab of the program is opened.
type Option interface{ apply(*config) }

// An OutsideOption changes how any tab is opened: it is an Option that
// OpenURL takes as well. Func is not one.
type OutsideOption interface {
	Option
	outside()
}

type inner func(*config)

func (o inner) apply(c *config) { o(c) }

type shared func(*config)

func (o shared) apply(c *config) { o(c) }
func (o shared) outside()        {}

type config struct {
	names    []string
	funcs    map[string]func([]json.RawMessage) (any, error)
	devtools bool
	data     string
	place    []qui.TabOption
}

// Func gives the page a function of the program, as window.name. There it
// takes any arguments and returns a promise: fn gets the arguments as JSON,
// what it returns is turned into JSON and resolves the promise, and an
// error rejects it with an Error that has its text.
//
//	qwebview.Func("add", func(args []json.RawMessage) (any, error) { ... })
//
//	const total = await add(2, 3)
//
// The functions of a tab run one at a time, in the order the page called
// them, and not on the thread of the window: one that takes long delays the
// next ones and nothing else.
//
// Only a tab of the program has them: OpenURL does not take this option.
func Func(name string, fn func(args []json.RawMessage) (any, error)) Option {
	return inner(func(c *config) {
		if c.funcs == nil {
			c.funcs = make(map[string]func([]json.RawMessage) (any, error))
		}
		if _, there := c.funcs[name]; !there {
			c.names = append(c.names, name)
		}
		c.funcs[name] = fn
	})
}

// DevTools lets the user open the developer tools of the engine.
func DevTools() OutsideOption { return shared(func(c *config) { c.devtools = true }) }

// DataDir says in which folder the engine keeps what pages leave behind:
// cookies, local storage, its cache. Without it, it is a folder with the
// name of the program in the one the system has for caches. Tabs with the
// same folder share it all, as the tabs of a browser do. On macOS and on
// Android the system chooses the place and this is ignored.
func DataDir(dir string) OutsideOption { return shared(func(c *config) { c.data = dir }) }

// Place passes on options of the tab itself, such as qui.Weight.
func Place(opts ...qui.TabOption) OutsideOption {
	return shared(func(c *config) { c.place = append(c.place, opts...) })
}

// Tab is a tab with a page in it.
type Tab struct {
	tab    *qui.HostTab
	native *native
	inside bool // a tab of the program
	home   *url.URL
	key    string // what the calls of its pages carry
	done   chan struct{}
	err    error // written before done is closed
}

// setup is what the native side needs to open a tab.
type setup struct {
	scheme             string
	home, script, data string
	serves, devtools   bool
	place              []qui.TabOption
}

// event is something the page asked.
type event struct {
	kind    int
	id      uint64
	vetted  bool   // the engine let it through knowing where it comes from
	a, b    string // method and address; text and address of who sent it; or the address not followed
	what    What   // of an address not followed
	headers string
	body    []byte
}

const (
	evRequest = iota
	evMessage
	evAway
)

// Open opens a tab of the program, which shows src. It returns at once,
// and may be called before the window runs: the page loads when there is
// a window. If there is no way to show it, the tab closes and Err says
// why.
//
// The tab does not leave the pages of the program, and they get nothing
// from outside. away is given every address the tab was asked for and did
// not follow, with the reason, and decides what to do about it: open it in
// the browser of the system, in a tab of OpenURL, or nothing. It is called
// with one address at a time, in the order they came, and not on the
// thread of the window. It has to be there: Open panics without it.
func Open(w *qui.Window, name string, src Source, away func(Away), opts ...Option) *Tab {
	if src.handler == nil {
		panic("qwebview: Open needs a Source: Handler or HTML")
	}
	if away == nil {
		panic("qwebview: Open needs a function for the addresses the tab does not follow")
	}
	var cfg config
	for _, o := range opts {
		o.apply(&cfg)
	}
	return open(w, name, servedOrigin(protocol.use())+"/", src.handler, away, cfg)
}

// OpenURL opens a tab of outside, which shows the page at an address:
// "https://example.com", or "file:///C:/docs/index.html". It goes where
// its pages take it, as a browser does, but to no page of the program,
// and its pages have no functions of the program: the options are those
// of Open but Func.
func OpenURL(w *qui.Window, name, address string, opts ...OutsideOption) *Tab {
	var cfg config
	for _, o := range opts {
		o.apply(&cfg)
	}
	protocol.use()
	return open(w, name, address, nil, nil, cfg)
}

func open(w *qui.Window, name, address string, handler http.Handler, away func(Away), cfg config) *Tab {
	if cfg.data == "" {
		cfg.data = defaultData()
	}
	t := &Tab{key: rand.Text(), inside: handler != nil, done: make(chan struct{})}
	proto := protocol.use()
	src := struct {
		home    string
		handler http.Handler
	}{address, handler}
	home, err := url.Parse(src.home)
	if err != nil {
		t.err = fmt.Errorf("qwebview: %w", err)
		close(t.done)
		return t
	}
	t.home = home
	if runtime.GOOS != "darwin" && runtime.GOOS != "android" {
		// If it cannot be, the engine goes on without keeping anything.
		os.MkdirAll(cfg.data, 0o700)
	}
	p := setup{
		scheme:   proto,
		home:     src.home,
		script:   t.script(cfg.names),
		data:     cfg.data,
		serves:   src.handler != nil,
		devtools: cfg.devtools,
		place:    cfg.place,
	}
	a := newAttendant(t, src.handler, away, cfg.funcs)
	// Nothing is attended until t.native is written.
	ready := make(chan struct{})
	n, tab, over := openNative(w, name, p, func(ev event) { <-ready; a.attend(ev) })
	if n == nil {
		t.err = ErrNoEngine
		close(t.done)
		return t
	}
	t.native, t.tab = n, tab
	close(ready)
	go func() {
		<-tab.Done()
		a.cancel()
		<-over
		t.err = tab.Err()
		var ge *qui.GuestError
		if errors.As(t.err, &ge) {
			t.err = failure(ge.Code)
		}
		close(t.done)
	}()
	return t
}

// Navigate takes the tab to another page. A path, as "/orders?id=7", is
// one of the same origin the tab was opened with. A tab of the program
// goes to its own pages only: with any other address nothing happens.
func (t *Tab) Navigate(address string) {
	if t.native == nil {
		return
	}
	u, err := t.home.Parse(address)
	if err == nil {
		address = u.String()
	}
	if t.inside && (err != nil || originOf(u) != originOf(t.home)) {
		return
	}
	t.native.navigate(address)
}

// script is what runs in every page of the tab before its own scripts.
func (t *Tab) script(names []string) string {
	if !t.inside {
		return ""
	}
	return bridge(originOf(t.home), t.key, names) + sending(originOf(t.home), true)
}

// Eval runs JavaScript in the page that is in the tab at that moment. It
// does not wait, and what the script returns is lost. While a page is
// still loading its own scripts may not be there yet: one that expects to
// be told things can say it is ready with a Func.
func (t *Tab) Eval(js string) {
	if t.native != nil {
		t.native.eval(js)
	}
}

// Rename changes the name of the tab.
func (t *Tab) Rename(name string) {
	if t.tab != nil {
		t.tab.Rename(name)
	}
}

// Select brings the tab to the front and gives the keyboard to the page.
func (t *Tab) Select() {
	if t.tab != nil {
		t.tab.Select()
	}
}

// ID is what tells this tab from every other of its window: what
// qui.Window.OnFront is given when the tab comes to the front. It is zero
// if the tab could not be opened.
func (t *Tab) ID() qui.TabID {
	if t.tab == nil {
		return 0
	}
	return t.tab.ID()
}

// IsFront reports whether the tab is the one in front of its window, as
// the window last said: see qui.HostTab.IsFront. Windows only so far.
func (t *Tab) IsFront() bool { return t.tab != nil && t.tab.IsFront() }

// Close closes the tab. It does not wait: Done tells when it is over.
func (t *Tab) Close() {
	if t.tab != nil {
		t.tab.Close()
	}
}

// Done is closed when the tab is over, whatever the cause. A handler or a
// function that was running may still be.
func (t *Tab) Done() <-chan struct{} { return t.done }

// Err says how the tab ended: nil if it was closed or went with its
// window, ErrNoEngine if there is nothing to draw pages with. Before Done
// is closed it is nil.
func (t *Tab) Err() error {
	select {
	case <-t.done:
		return t.err
	default:
		return nil
	}
}

func defaultData() string {
	dir, err := os.UserCacheDir()
	if err != nil {
		dir = os.TempDir()
	}
	name := "quevu-webview"
	if exe, err := os.Executable(); err == nil {
		name = strings.TrimSuffix(filepath.Base(exe), ".exe")
	}
	return filepath.Join(dir, name, "webview")
}

// servedOrigin is where the pages of a Handler live. qw_set_scheme in
// qw_shared.c says the same.
func servedOrigin(proto string) string {
	if runtime.GOOS == "android" {
		return "https://" + proto + ".localhost"
	}
	return proto + "://app"
}

// originOf is the origin of an address as a page would tell it from its
// own location: the scheme and the host.
func originOf(u *url.URL) string {
	host := strings.ToLower(u.Host)
	switch u.Scheme {
	case "https":
		host = strings.TrimSuffix(host, ":443")
	case "http":
		host = strings.TrimSuffix(host, ":80")
	}
	return strings.ToLower(u.Scheme) + "://" + host
}
