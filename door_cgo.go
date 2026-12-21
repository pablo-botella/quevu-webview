//go:build cgo && (windows || darwin || (linux && !quevu_nogui))

package qwebview

/*
#cgo CFLAGS: -Wall
#cgo windows CFLAGS: -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00
#cgo windows LDFLAGS: -lole32 -luuid -lshlwapi -ladvapi32 -luser32
#cgo linux,!android LDFLAGS: -ldl -lpthread
#cgo android LDFLAGS: -llog -landroid
#cgo darwin CFLAGS: -Wno-deprecated-declarations
#cgo darwin LDFLAGS: -framework Cocoa -framework WebKit
#include <stdlib.h>
#include "qw.h"
*/
import "C"

import (
	"net/http"
	"sync"
	"unsafe"

	"github.com/pablo-botella/quevu/qui"
)

// Origin is where the pages the program serves itself seem to live. It is
// not the same on every system: a page should not write it down, and use
// paths instead.
// The engine asks for the name of the protocol from its own thread, so it
// is said once and before there is one.
var sayScheme sync.Once

// native is the C side of a tab. Its lock is what lets a late answer find
// out that there is nothing to answer to any more.
type native struct {
	mu sync.RWMutex
	c  *C.qw_web
}

func cbool(b bool) C.int {
	if b {
		return 1
	}
	return 0
}

// openNative opens the tab. attend is called with what the page asks, one
// thing at a time, until the tab is over; it returns a channel closed
// when it will not be called again.
func openNative(w *qui.Window, name string, p setup, attend func(event)) (*native, *qui.HostTab, <-chan struct{}) {
	sayScheme.Do(func() {
		name := C.CString(p.scheme)
		defer C.free(unsafe.Pointer(name))
		C.qw_set_scheme(name)
	})
	home, script, data := C.CString(p.home), C.CString(p.script), C.CString(p.data)
	n := &native{c: C.qw_new(home, script, data, cbool(p.serves), cbool(p.devtools))}
	C.free(unsafe.Pointer(home))
	C.free(unsafe.Pointer(script))
	C.free(unsafe.Pointer(data))

	c := n.c
	tab := w.OpenHost(name, unsafe.Pointer(C.qw_table(c)), p.place...)
	told, over := make(chan struct{}), make(chan struct{})
	go func() {
		// Whatever ends the tab ends the wait below, also if the engine
		// never got to be there.
		<-tab.Done()
		C.qw_end(c)
		close(told)
	}()
	go func() {
		defer close(over)
		for {
			var ev C.qw_event
			C.qw_wait(c, &ev)
			if ev.kind == C.QW_EV_END {
				break
			}
			e := event{kind: evMessage, id: uint64(ev.id), a: C.GoString(ev.a), b: C.GoString(ev.b)}
			switch ev.kind {
			case C.QW_EV_AWAY:
				e.kind = evAway
				e.what = What(ev.what)
			case C.QW_EV_REQUEST:
				e.kind = evRequest
				e.vetted = ev.vetted != 0
				e.headers = C.GoString(ev.headers)
				e.body = C.GoBytes(ev.body, C.int(ev.nbody))
			}
			C.qw_event_free(&ev)
			attend(e)
		}
		<-told
		n.mu.Lock()
		n.c = nil
		n.mu.Unlock()
		C.qw_free(c)
	}()
	return n, tab, over
}

func (n *native) navigate(url string) {
	n.with(url, func(c *C.qw_web, s *C.char) { C.qw_navigate(c, s) })
}

func (n *native) eval(js string) {
	n.with(js, func(c *C.qw_web, s *C.char) { C.qw_eval(c, s) })
}

func (n *native) with(text string, do func(*C.qw_web, *C.char)) {
	n.mu.RLock()
	defer n.mu.RUnlock()
	if n.c == nil {
		return
	}
	s := C.CString(text)
	defer C.free(unsafe.Pointer(s))
	do(n.c, s)
}

func (n *native) reply(id uint64, status int, headers string, body []byte) {
	n.with(headers, func(c *C.qw_web, h *C.char) {
		reason := C.CString(http.StatusText(status))
		defer C.free(unsafe.Pointer(reason))
		var p unsafe.Pointer
		if len(body) > 0 {
			p = unsafe.Pointer(&body[0])
		}
		C.qw_reply(c, C.uint64_t(id), C.int(status), reason, h, p, C.size_t(len(body)))
	})
}

// failure says in words of Go what the engine ended with.
func failure(code int) error {
	switch code {
	case C.QW_NO_ENGINE:
		return ErrNoEngine
	case C.QW_NO_ANSWER:
		return errNoAnswer
	}
	return &startError{code}
}
