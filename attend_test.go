package qwebview

import (
	"fmt"
	"io"
	"net/http"
	"net/url"
	"runtime"
	"strings"
	"testing"
	"time"
)

// What an engine that does not follow redirections is given instead.
func TestFollow(t *testing.T) {
	mux := http.NewServeMux()
	mux.HandleFunc("/a", func(w http.ResponseWriter, r *http.Request) { http.Redirect(w, r, "/b?n=1", http.StatusFound) })
	mux.HandleFunc("/b", func(w http.ResponseWriter, r *http.Request) { http.Redirect(w, r, "c", http.StatusSeeOther) })
	mux.HandleFunc("/c", func(w http.ResponseWriter, r *http.Request) {
		body, _ := io.ReadAll(r.Body)
		fmt.Fprintf(w, "%s %s", r.Method, body)
	})
	mux.HandleFunc("/keep", func(w http.ResponseWriter, r *http.Request) {
		http.Redirect(w, r, "/c", http.StatusTemporaryRedirect)
	})
	mux.HandleFunc("/out", func(w http.ResponseWriter, r *http.Request) {
		http.Redirect(w, r, "https://example.com/</script>", http.StatusFound)
	})
	mux.HandleFunc("/round", func(w http.ResponseWriter, r *http.Request) { http.Redirect(w, r, "/round", http.StatusFound) })
	went := make(chan Away, 1)
	a := newAttendant(tabAt("quevu://app/"), mux, func(to Away) { went <- to }, nil)
	defer a.cancel()

	const page = "Accept: text/html,*/*\n"
	for _, c := range []struct {
		method, path, headers string
		status                int
		body                  string
	}{
		{"GET", "/c", page, 200, "GET "},
		{"GET", "/a", "", 200, "GET "},
		{"POST", "/a", "", 200, "GET "},
		{"POST", "/keep", "", 200, "POST sent"},
		{"GET", "/a", page, 200, `<!DOCTYPE html><script>location.replace("quevu://app/b?n=1")</script>`},
		{"GET", "/out", page, 0, ""},
		{"GET", "/out", "", 302, ""},
		{"GET", "/round", "", 302, ""},
	} {
		ev := event{kind: evRequest, vetted: true, a: c.method, b: "quevu://app" + c.path, headers: c.headers + "Referer: quevu://app/\n"}
		if c.method == "POST" {
			ev.body = []byte("sent")
		}
		res := a.follow(ev, a.answer(ev))
		if res.stay != (c.status == 0) {
			t.Errorf("%s %s: stay is %v", c.method, c.path, res.stay)
		}
		if got := res.body.String(); res.status != c.status || c.status == 200 && got != c.body {
			t.Errorf("%s %s: %d %q, want %d %q", c.method, c.path, res.status, got, c.status, c.body)
		}
	}
	// The page of others the handler sent the tab to went to the program.
	select {
	case to := <-went:
		if to != (Away{URL: "https://example.com/%3C/script%3E", What: Page}) {
			t.Errorf("the program was told of %+v", to)
		}
	case <-time.After(10 * time.Second):
		t.Error("the program was not told of the page of others")
	}
}

func tabAt(home string) *Tab {
	u, err := url.Parse(home)
	if err != nil {
		panic(err)
	}
	return &Tab{home: u, inside: true}
}

// Every answer of the program says that its pages bring nothing from
// outside, and keeps what the handler said of its own.
func TestPolicy(t *testing.T) {
	for home, want := range map[string]string{
		"quevu://app/":             "default-src 'self' quevu: data: blob: 'unsafe-inline' 'unsafe-eval'; frame-src 'self' quevu: blob:; form-action 'self' quevu:; base-uri 'self' quevu:",
		"https://quevu.localhost/": "default-src 'self' https://quevu.localhost data: blob: 'unsafe-inline' 'unsafe-eval'; frame-src 'self' https://quevu.localhost blob:; form-action 'self' https://quevu.localhost; base-uri 'self' https://quevu.localhost",
	} {
		u, _ := url.Parse(home)
		if got := policyOf(u); got != want {
			t.Errorf("%s:\n%s\nwant\n%s", home, got, want)
		}
	}
}

// Without the function that takes the addresses not followed there is no tab.
func TestOpenNeedsItsFunction(t *testing.T) {
	for name, open := range map[string]func(){
		"no function": func() { Open(nil, "x", HTML("<p>x"), nil) },
		"no source":   func() { Open(nil, "x", Source{}, func(Away) {}) },
	} {
		func() {
			defer func() {
				if recover() == nil {
					t.Errorf("%s: Open did not panic", name)
				}
			}()
			open()
		}()
	}
}

// Only the program and its pages reach the handler.
func TestOwn(t *testing.T) {
	a := newAttendant(tabAt(origin+"/"), http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {}), nil, nil)
	defer a.cancel()
	unsure := 403 // a change nobody signs, where the engine can miss who asks
	if runtime.GOOS == "linux" {
		unsure = 200
	}
	for _, c := range []struct {
		method, headers string
		vetted          bool
		status          int
	}{
		{"GET", "", true, 200},
		{"GET", "", false, 403},
		{"GET", "Referer: " + origin + "/\n", false, 200},
		{"GET", "Referer: https://example.com/\n", true, 403},
		{"POST", "", true, unsure},
		{"POST", "", false, 403},
		{"POST", "Referer: " + origin + "/\n", true, 200},
		{"POST", "Origin: " + origin + "\n", true, 200},
		{"POST", "Origin: null\n", true, 403},
		{"POST", "Origin: https://example.com\nReferer: " + origin + "/\n", true, 403},
		{"POST", "Referer: https://example.com/" + origin + "/\n", true, 403},
		{"POST", "Referer: " + origin + ".example.com/\n", true, 403},
	} {
		ev := event{kind: evRequest, vetted: c.vetted, a: c.method, b: origin + "/x", headers: c.headers}
		if res := a.answer(ev); res.status != c.status {
			t.Errorf("%s %q, vetted %v: %d, want %d", c.method, c.headers, c.vetted, res.status, c.status)
		}
	}
}

const origin = "wvtest://app"

func TestScheme(t *testing.T) {
	s := scheme{name: "quevu"}
	for _, bad := range []string{"", "Orders", "my app", "9a", "a:b", "a/b", "a-b", "\u00f1", "https", "file", strings.Repeat("a", 33)} {
		if s.set(bad) == nil {
			t.Errorf("%q was taken", bad)
		}
	}
	if err := s.set("orders2"); err != nil || s.use() != "orders2" {
		t.Error(err, s.name)
	}
	if s.set("other") == nil || s.set("orders2") != nil || s.name != "orders2" {
		t.Error("it changed with a tab open")
	}
}

func TestOriginOf(t *testing.T) {
	for in, want := range map[string]string{
		"https://Example.com:443/a?b": "https://example.com",
		"http://example.com:80":       "http://example.com",
		"http://example.com:8080/x":   "http://example.com:8080",
		"quevu://app/":                "quevu://app",
		"file:///C:/docs/a.html":      "file://",
	} {
		u, err := url.Parse(in)
		if err != nil {
			t.Fatal(err)
		}
		if got := originOf(u); got != want {
			t.Errorf("%s: %s, want %s", in, got, want)
		}
	}
}

// A header cannot bring another one along.
func TestHeaderLines(t *testing.T) {
	got := headerLines(http.Header{"X": {"a\r\nSet-Cookie: b"}})
	if strings.Count(got, "\n") != 1 {
		t.Fatalf("%q", got)
	}
}

func TestBridge(t *testing.T) {
	// With no functions it still tells what the page was refused.
	if b := bridge("https://example.com", "key", nil); !strings.Contains(b, "securitypolicyviolation") {
		t.Fatal(b)
	}
	if b := bridge("https://example.com", "key", []string{"a", "</script>"}); strings.Contains(b, "</script>") {
		t.Fatal(b)
	}
}
