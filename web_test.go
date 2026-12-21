//go:build cgo && (windows || darwin || (linux && !quevu_nogui))

package qwebview

import (
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
	"testing/fstest"
	"time"

	"github.com/pablo-botella/quevu/qui"
)

// The tests open real windows with the real engine: there is nothing to
// learn from a pretended one. What the pages see comes back by calling
// tell, a function of the program.

// The window has to run on the first thread on macOS, and the only moment
// to ask for it is this one. The tests run on another, there and everywhere.
func init() { runtime.LockOSThread() }

func TestMain(m *testing.M) {
	// Not the default name, which the demo uses.
	if err := Scheme("wvtest"); err != nil {
		panic(err)
	}
	code := make(chan int)
	go func() { code <- m.Run() }()
	for {
		select {
		case run := <-mainThread:
			run()
		case c := <-code:
			if runtime.GOOS == "android" {
				// What was said last is still on its way to the log.
				time.Sleep(500 * time.Millisecond)
			}
			os.Exit(c)
		}
	}
}

var mainThread = make(chan func())

// served is where the pages of the handlers of these tests live.
var served = servedOrigin("wvtest")

const patience = 60 * time.Second

// window runs a window while f does.
func window(t *testing.T, title string, f func(w *qui.Window)) {
	t.Helper()
	w := qui.NewWindow(title)
	w.SetStats(0, nil)
	ready, ran := make(chan struct{}), make(chan error, 1)
	w.OnReady(func() { close(ready) })
	mainThread <- func() { ran <- w.Run() }
	select {
	case <-ready:
	case err := <-ran:
		t.Skipf("no window here: %v", err)
	case <-time.After(patience):
		t.Fatal("the window does not open")
	}
	defer func() {
		w.Quit()
		select {
		case err := <-ran:
			if err != nil {
				t.Error(err)
			}
		case <-time.After(patience):
			t.Error("the window does not close")
		}
	}()
	f(w)
}

type ear chan string

func (e ear) tell() Option {
	return Func("tell", func(args []json.RawMessage) (any, error) {
		var s string
		if err := json.Unmarshal(args[0], &s); err != nil {
			return nil, err
		}
		e <- s
		return nil, nil
	})
}

func (e ear) wait(t *testing.T, tab *Tab, want string) {
	t.Helper()
	select {
	case got := <-e:
		if got != want {
			t.Fatalf("the page says %q, want %q", got, want)
		}
	case <-tab.Done():
		noEngine(t, tab)
		t.Fatalf("the tab is over: %v", tab.Err())
	case <-time.After(patience):
		t.Fatalf("the page never said %q", want)
	}
}

func waitOver(t *testing.T, tab *Tab) {
	t.Helper()
	select {
	case <-tab.Done():
		noEngine(t, tab)
	case <-time.After(patience):
		t.Fatal("the tab is not over")
	}
}

// noEngine skips a test where there is nothing to draw a page with.
func noEngine(t *testing.T, tab *Tab) {
	t.Helper()
	if tab.Err() == ErrNoEngine {
		t.Skip(ErrNoEngine)
	}
}

// script runs the rest of the page and tells what goes wrong in it.
const script = `<!DOCTYPE html><meta charset="utf-8"><title>t</title><body>page<script>
(async () => { %s })().catch(e => tell("failed: " + e));
</script>`

func TestAPageServedWithoutSockets(t *testing.T) {
	heard := make(ear, 16)
	mux := http.NewServeMux()
	mux.Handle("/static/", http.StripPrefix("/static/", http.FileServerFS(fstest.MapFS{
		"page.css": {Data: []byte("body { color: rgb(1, 2, 3); }")},
		"page.js":  {Data: []byte("window.fromFile = 'script of a file';")},
	})))
	mux.HandleFunc("GET /{$}", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/html; charset=utf-8")
		fmt.Fprint(w, `<!DOCTYPE html><meta charset="utf-8">
<link rel="stylesheet" href="/static/page.css"><script src="/static/page.js"></script>
<body><h1>Served with no port</h1><script>
(async () => {
  tell(window.fromFile);
  tell(getComputedStyle(document.body).color);
  let r = await fetch("/echo?a=1&b=%C3%B1", {method: "POST", headers: {"X-Asked": "yes"}, body: "café \u{1F600}"});
  tell(r.status + " " + r.headers.get("X-Answer") + " " + await r.text());
  r = await fetch("/bytes");
  const b = new Uint8Array(await r.arrayBuffer());
  let ok = b.length === 3000000;
  for (let i = 0; i < b.length; i++) if (b[i] !== i % 251) { ok = false; break; }
  tell("bytes " + b.length + " " + ok);
  r = await fetch("/nothing");
  tell(r.status + "");
  r = await fetch("/broken");
  tell(r.status + "");
  const all = await Promise.all([3, 1, 2].map(n => fetch("/slow?n=" + n).then(r => r.text())));
  tell(all.join(","));
  localStorage.setItem("k", "kept");
  tell(localStorage.getItem("k"));
  location.href = "/second?x=1";
})().catch(e => tell("failed: " + e));
</script>`)
	})
	mux.HandleFunc("POST /echo", func(w http.ResponseWriter, r *http.Request) {
		body, _ := io.ReadAll(r.Body)
		w.Header().Set("X-Answer", r.Header.Get("X-Asked"))
		w.WriteHeader(http.StatusCreated)
		fmt.Fprintf(w, "%s %s %s", r.FormValue("a"), r.URL.Query().Get("b"), body)
	})
	mux.HandleFunc("/bytes", func(w http.ResponseWriter, r *http.Request) {
		b := make([]byte, 3000000)
		for i := range b {
			b[i] = byte(i % 251)
		}
		w.Header().Set("Content-Type", "application/octet-stream")
		w.Write(b)
	})
	mux.HandleFunc("/broken", func(w http.ResponseWriter, r *http.Request) { panic(http.ErrAbortHandler) })
	arrived := make(chan struct{}, 3)
	mux.HandleFunc("/slow", func(w http.ResponseWriter, r *http.Request) {
		// The three are here at once, or none goes on.
		arrived <- struct{}{}
		for len(arrived) < 3 {
			select {
			case <-r.Context().Done():
				return
			case <-time.After(5 * time.Millisecond):
			}
		}
		fmt.Fprint(w, r.FormValue("n"))
	})
	mux.HandleFunc("/second", func(w http.ResponseWriter, r *http.Request) {
		http.Redirect(w, r, "/third?x=2", http.StatusFound)
	})
	mux.HandleFunc("/third", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/html")
		fmt.Fprint(w, `<body><script>tell(location.pathname + location.search)</script>`)
	})
	stuck, gone := make(chan struct{}), make(chan struct{})
	mux.HandleFunc("/stuck", func(w http.ResponseWriter, r *http.Request) {
		close(stuck)
		<-r.Context().Done()
		close(gone)
	})

	window(t, "qwebview handler test", func(w *qui.Window) {
		tab := Open(w, "Served", Handler(mux), nowhere, heard.tell(), DataDir(dataDir(t)))
		heard.wait(t, tab, "script of a file")
		heard.wait(t, tab, "rgb(1, 2, 3)")
		heard.wait(t, tab, "201 yes 1 ñ café \U0001F600")
		heard.wait(t, tab, "bytes 3000000 true")
		heard.wait(t, tab, "404")
		heard.wait(t, tab, "500")
		heard.wait(t, tab, "3,1,2")
		heard.wait(t, tab, "kept")
		look(t, "qwebview handler test", "served")
		heard.wait(t, tab, "/third?x=2")

		// The other way, and a path of its own.
		tab.Eval(`tell("told " + (1 + 1))`)
		heard.wait(t, tab, "told 2")
		tab.Navigate("/third?x=3")
		heard.wait(t, tab, "/third?x=3")

		// A request is let go when the tab closes.
		tab.Eval(`fetch("/stuck")`)
		select {
		case <-stuck:
		case <-time.After(patience):
			t.Fatal("the request never came")
		}
		tab.Close()
		waitOver(t, tab)
		if tab.Err() != nil {
			t.Fatal(tab.Err())
		}
		select {
		case <-gone:
		case <-time.After(patience):
			t.Fatal("the request outlives its tab")
		}
		// Too late, and harmless.
		tab.Eval("1")
		tab.Navigate("/")
	})
}

func TestFunctionsOfTheProgram(t *testing.T) {
	heard := make(ear, 16)
	add := Func("add", func(args []json.RawMessage) (any, error) {
		sum := 0
		for _, a := range args {
			n := 0
			if err := json.Unmarshal(a, &n); err != nil {
				return nil, errors.New("not a number")
			}
			sum += n
		}
		return map[string]int{"sum": sum}, nil
	})
	var order []string
	note := Func("note", func(args []json.RawMessage) (any, error) {
		// The first ones take longer: the order is still the one of the page.
		time.Sleep(time.Duration(10-len(order)) * time.Millisecond)
		order = append(order, string(args[0]))
		return strings.Join(order, ""), nil
	})
	boom := Func("boom", func([]json.RawMessage) (any, error) { panic("on purpose") })
	page := fmt.Sprintf(script, `
  tell(JSON.stringify(await add(1, 2, 3)));
  try { await add("x"); tell("no error"); } catch (e) { tell(e instanceof Error ? e.message : "not an Error"); }
  try { await boom(); tell("no error"); } catch (e) { tell(e.message); }
  const all = []; for (let i = 0; i < 10; i++) all.push(note(i));
  tell((await Promise.all(all))[9]);
`)
	window(t, "qwebview functions test", func(w *qui.Window) {
		tab := Open(w, "Functions", HTML(page), nowhere, heard.tell(), add, note, boom, DataDir(dataDir(t)))
		heard.wait(t, tab, `{"sum":6}`)
		heard.wait(t, tab, "not a number")
		heard.wait(t, tab, "on purpose")
		heard.wait(t, tab, "0123456789")
	})
	// The tab went with its window.
}

// nowhere is for the tests that are not about addresses of others.
func nowhere(Away) {}

// went is what the program was told of the addresses a tab did not follow.
type went struct {
	came chan Away
	kept []Away // the ones that came while another was waited for
}

func (g *went) take(to Away) { g.came <- to }

// wait is for the address that ends with path to come, as one of the
// kinds, in whatever order they come.
func (g *went) wait(t *testing.T, tab *Tab, path string, kinds ...What) Away {
	t.Helper()
	return g.waitFor(t, tab, path, func(u string) bool { return strings.HasSuffix(u, path) }, kinds...)
}

func (g *went) waitFor(t *testing.T, tab *Tab, path string, this func(string) bool, kinds ...What) Away {
	t.Helper()
	is := func(to Away) bool {
		if !this(to.URL) {
			return false
		}
		for _, k := range kinds {
			if to.What == k {
				return true
			}
		}
		t.Fatalf("%s came as a %s, want one of %v", to.URL, to.What, kinds)
		return false
	}
	for i, to := range g.kept {
		if is(to) {
			g.kept = append(g.kept[:i], g.kept[i+1:]...)
			return to
		}
	}
	late := time.After(patience)
	for {
		select {
		case to := <-g.came:
			if is(to) {
				return to
			}
			g.kept = append(g.kept, to)
		case <-tab.Done():
			noEngine(t, tab)
			t.Fatalf("the tab is over: %v", tab.Err())
		case <-late:
			t.Fatalf("the program was never told of %s", path)
		}
	}
}

// A tab of the program does not leave it and brings nothing from outside:
// what it is asked for goes to the program instead, and never to the
// network.
func TestNothingFromOutside(t *testing.T) {
	heard := make(ear, 64)
	told := &went{came: make(chan Away, 256)}
	reached := make(chan string, 64)
	stranger := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		select {
		case reached <- r.Method + " " + r.URL.Path:
		default:
		}
		w.Header().Set("Access-Control-Allow-Origin", "*")
		w.Header().Set("Content-Type", "text/html")
		fmt.Fprint(w, "<p>a stranger")
	}))
	defer stranger.Close()
	mux := http.NewServeMux()
	mux.HandleFunc("/{$}", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/html")
		fmt.Fprintf(w, `<!DOCTYPE html><meta charset="utf-8"><body>home<script>
const out = %q;
const wait = ms => new Promise(done => setTimeout(done, ms));
async function resources() {
  let s = "";
  try { await fetch(out + "/fetch"); s += "fetched"; } catch (e) { s += "refused"; }
  for (const tag of ["img", "script", "iframe"])
    document.body.append(Object.assign(document.createElement(tag), {src: out + "/" + tag}));
  document.head.append(Object.assign(document.createElement("link"), {rel: "stylesheet", href: out + "/css"}));
  // What the page writes itself is its own.
  const own = new Image();
  own.onload = () => tell("own picture");
  own.onerror = () => tell("no own picture");
  own.src = "data:image/gif;base64,R0lGODlhAQABAAAAACH5BAEKAAEALAAAAAABAAEAAAICTAEAOw==";
  await wait(500);
  tell("resources " + s);
}
function link(path, target) {
  const a = Object.assign(document.createElement("a"), {href: path[0] === "/" && target === "in" ? path : out + path});
  if (target) a.target = target === "in" ? "_blank" : target;
  document.body.append(a);
  a.click();
}
function form() {
  const f = Object.assign(document.createElement("form"), {method: "post", action: out + "/form"});
  document.body.append(f);
  f.submit();
}
tell("home");
</script>`, stranger.URL)
	})
	mux.HandleFunc("/leave", func(w http.ResponseWriter, r *http.Request) {
		http.Redirect(w, r, stranger.URL+"/redirect", http.StatusFound)
	})
	mux.HandleFunc("/inside", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/html")
		fmt.Fprint(w, `<body><script>tell("inside")</script>`)
	})

	window(t, "qwebview outside test", func(w *qui.Window) {
		tab := Open(w, "Inside", Handler(mux), told.take, heard.tell(), DataDir(dataDir(t)))
		heard.wait(t, tab, "home")
		still := func(after string) {
			t.Helper()
			tab.Eval(`tell("at " + location.pathname)`)
			select {
			case got := <-heard:
				if got != "at /" {
					t.Fatalf("after %s the page says %q", after, got)
				}
			case <-time.After(patience):
				t.Fatalf("after %s the page is gone", after)
			}
		}

		// What a page brings.
		tab.Eval("resources()")
		heard.wait(t, tab, "own picture")
		heard.wait(t, tab, "resources refused")
		for _, path := range []string{"/fetch", "/img", "/script", "/css"} {
			told.wait(t, tab, path, Resource)
		}
		// Of a frame, WebKit tells only where it lives.
		told.waitFor(t, tab, "/iframe", func(u string) bool {
			return strings.HasSuffix(u, "/iframe") || strings.TrimSuffix(u, "/") == stranger.URL
		}, Resource)

		// Where a page goes.
		tab.Eval(fmt.Sprintf("location.href = %q", stranger.URL+"/location"))
		told.wait(t, tab, "/location", Page)
		still("a location of others")
		tab.Eval(`link("/link")`)
		told.wait(t, tab, "/link", Page)
		still("a link to others")
		tab.Eval("form()")
		told.wait(t, tab, "/form", Page, Resource)
		still("a form for others")
		tab.Eval(`location.href = "/leave"`)
		told.wait(t, tab, "/redirect", Page)
		still("a redirection to others")

		// Another window, for a page of others or for one of the program.
		tab.Eval(fmt.Sprintf("window.open(%q)", stranger.URL+"/open"))
		told.wait(t, tab, "/open", Window)
		tab.Eval(`window.open("/inside")`)
		if to := told.wait(t, tab, "/inside", Window); to.URL != served+"/inside" {
			t.Errorf("a window for a page of the program came as %s", to.URL)
		}
		// A link with a target that a script presses: WebKit lets it go
		// unless it was the user who pressed, and then it tells as well.
		if runtime.GOOS == "windows" || runtime.GOOS == "android" {
			tab.Eval(`link("/target", "_blank")`)
			told.wait(t, tab, "/target", Window)
			tab.Eval(`link("/inside", "in")`)
			told.wait(t, tab, "/inside", Window)
		}
		still("the windows asked for")

		// The program cannot send it out either, and it still goes home.
		tab.Navigate(stranger.URL + "/navigate")
		time.Sleep(500 * time.Millisecond)
		still("the program sending it out")
		tab.Navigate("/inside")
		heard.wait(t, tab, "inside")

		for more := true; more; {
			select {
			case r := <-reached:
				t.Errorf("the network was reached: %s", r)
			default:
				more = false
			}
		}
	})
}

// A tab of outside has no functions of the program and reaches none of
// its pages, with one of them open next to it.
func TestATabOfOutside(t *testing.T) {
	heard := make(ear, 16)
	read := make(chan string, 64)
	mux := http.NewServeMux()
	// The WebView of Android asks for this one for the page of the program.
	mux.HandleFunc("/favicon.ico", http.NotFound)
	mux.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != "/" {
			select {
			case read <- r.Method + " " + r.URL.Path + ", " + whose(r):
			default:
			}
			return
		}
		w.Header().Set("Content-Type", "text/html")
		fmt.Fprint(w, `<body><script>tell("home")</script>`)
	})
	said := make(ear, 4)
	stranger := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/said" {
			said <- r.FormValue("s")
			return
		}
		if r.URL.Path == "/redirect" {
			http.Redirect(w, r, served+"/read/redirect", http.StatusFound)
			return
		}
		w.Header().Set("Content-Type", "text/html")
		fmt.Fprintf(w, `<iframe name="in"></iframe><form method="post" action="%[1]s/read/form" target="in"><input name="how" value="form"></form>
<script>(async () => {
  let s = typeof window.tell, sent = 0;
  const text = JSON.stringify({id: "x", name: "tell", args: ["intruder"]});
  for (const port of [() => window.chrome.webview, () => window.webkit.messageHandlers.quevu, () => window.quevu])
    try { port().postMessage(text); sent++; } catch (e) {}
  try { await fetch("%[1]s/read/post", {method: "POST", mode: "no-cors", body: "x"}); s += " sent"; } catch (e) { s += " refused"; }
  try { document.forms[0].submit(); } catch (e) {}
  for (const policy of ["no-referrer", "unsafe-url"]) {
    try { await fetch("%[1]s/read/fetch", {mode: "no-cors", referrerPolicy: policy}); } catch (e) {}
    for (const tag of ["img", "script", "iframe"]) {
      const it = document.createElement(tag);
      it.referrerPolicy = policy;
      it.src = "%[1]s/read/" + tag;
      document.body.append(it);
    }
    await new Promise(done => setTimeout(done, 300));
  }
  await fetch("/said?s=" + encodeURIComponent(s));
  // Where it may end up from here on is its own business: on Android the
  // address of the program is one of https that leads nowhere.
  const link = document.createElement("a");
  link.referrerPolicy = "no-referrer";
  link.href = "%[1]s/read/link";
  document.body.append(link);
  link.click();
  await new Promise(done => setTimeout(done, 300));
  try { location.href = "%[1]s/read/location"; } catch (e) {}
  await new Promise(done => setTimeout(done, 300));
  try { location.href = "/redirect"; } catch (e) {}
})()</script>`, served)
	}))
	defer stranger.Close()

	window(t, "qwebview stranger test", func(w *qui.Window) {
		inside := Open(w, "Inside", Handler(mux), nowhere, heard.tell(), DataDir(dataDir(t)))
		heard.wait(t, inside, "home")
		tab := OpenURL(w, "Outside", stranger.URL, DataDir(dataDir(t)))
		select {
		case s := <-said:
			t.Logf("the stranger: %s", s)
			if !strings.HasPrefix(s, "undefined ") {
				t.Errorf("the stranger has the functions of the program: %s", s)
			}
		case <-tab.Done():
			noEngine(t, tab)
			t.Fatalf("the tab is over: %v", tab.Err())
		case <-time.After(patience):
			t.Fatal("the stranger never loaded")
		}
		time.Sleep(2 * time.Second) // for the link, the location and the redirection it tries afterwards
		// The program does not take it there either.
		tab.Navigate(served + "/read/navigate")
		time.Sleep(time.Second)
		for more := true; more; {
			select {
			case o := <-read:
				t.Errorf("the stranger reached the handler: %s", o)
			case s := <-heard:
				t.Errorf("somebody else called: %s", s)
			default:
				more = false
			}
		}
	})
}

// whose is what a request says of where it comes from.
func whose(r *http.Request) string {
	return fmt.Sprintf("Origin %q, Referer %q, Sec-Fetch-Site %q", r.Header.Get("Origin"), r.Header.Get("Referer"), r.Header.Get("Sec-Fetch-Site"))
}

// A page at an address, opened before the window, and one on disk.
func TestAnAddress(t *testing.T) {
	at := make(ear, 4)
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Access-Control-Allow-Origin", "*")
		if r.URL.Path == "/said" {
			at <- r.FormValue("s")
			return
		}
		w.Header().Set("Content-Type", "text/html")
		fmt.Fprint(w, `<script>fetch("/said?s=" + encodeURIComponent("at " + location.pathname))</script>`)
	}))
	defer server.Close()
	window(t, "qwebview address test", func(w *qui.Window) {
		tab := OpenURL(w, "Address", server.URL+"/here", DataDir(dataDir(t)))
		at.wait(t, tab, "at /here")
		tab.Navigate("/there")
		at.wait(t, tab, "at /there")

		file := filepath.Join(t.TempDir(), "page.html")
		page := fmt.Sprintf(`<script>fetch(%q)</script>`, server.URL+"/said?s=a+file")
		if err := os.WriteFile(file, []byte(page), 0o600); err != nil {
			t.Fatal(err)
		}
		path := filepath.ToSlash(file)
		if !strings.HasPrefix(path, "/") {
			path = "/" + path
		}
		onDisk := OpenURL(w, "File", "file://"+path, DataDir(dataDir(t)))
		at.wait(t, onDisk, "a file")
	})
}

// Opening and closing at once leaves nothing behind, whoever wins.
func TestOpenAndClose(t *testing.T) {
	window(t, "qwebview hurry test", func(w *qui.Window) {
		for i := range 6 {
			tab := Open(w, "Hurry", HTML("<p>x"), nowhere, DataDir(dataDir(t)))
			time.Sleep(time.Duration(i*i*20) * time.Millisecond)
			tab.Close()
			waitOver(t, tab)
			if tab.Err() != nil {
				t.Fatal(tab.Err())
			}
		}
		Open(w, "Last", HTML("<p>x"), nowhere, DataDir(dataDir(t)))
	})
}

var sharedData string

// dataDir is one folder for all the tests: what the engine keeps there is
// still in use for a while after a tab closes.
func dataDir(t *testing.T) string {
	if sharedData == "" {
		sharedData = filepath.Join(os.TempDir(), "qwebview-test")
	}
	return sharedData
}
