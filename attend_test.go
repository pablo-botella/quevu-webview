package qwebview

import (
	"fmt"
	"io"
	"net/http"
	"net/url"
	"runtime"
	"strings"
	"testing"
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
	a := newAttendant(nil, mux, nil)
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
		{"GET", "/out", page, 200, `<!DOCTYPE html><script>location.replace("https://example.com/%3C/script%3E")</script>`},
		{"GET", "/out", "", 302, ""},
		{"GET", "/round", "", 302, ""},
	} {
		ev := event{request: true, vetted: true, a: c.method, b: "quevu://app" + c.path, headers: c.headers + "Referer: quevu://app/\n"}
		if c.method == "POST" {
			ev.body = []byte("sent")
		}
		res := a.follow(ev, a.answer(ev))
		if got := res.body.String(); res.status != c.status || c.status == 200 && got != c.body {
			t.Errorf("%s %s: %d %q, want %d %q", c.method, c.path, res.status, got, c.status, c.body)
		}
	}
}

// Only the program and its pages reach the handler.
func TestOwn(t *testing.T) {
	a := newAttendant(nil, http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {}), nil)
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
		ev := event{request: true, vetted: c.vetted, a: c.method, b: origin + "/x", headers: c.headers}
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

func TestNoFunctionsNoBridge(t *testing.T) {
	if bridge("https://example.com", "key", nil) != "" {
		t.Fatal("a script for nothing")
	}
	if b := bridge("https://example.com", "key", []string{"a", "</script>"}); strings.Contains(b, "</script>") {
		t.Fatal(b)
	}
}
