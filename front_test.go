//go:build cgo && (windows || darwin || (linux && !quevu_nogui))

package qwebview

import (
	"testing"
	"time"

	"github.com/pablo-botella/quevu/qui"
)

// The window tells which tab is in front by its ID, and a tab with a page
// has one like any other: a program can keep what it shows by the tab it
// is on, and know which one the user is looking at.
func TestWhichTabIsInFront(t *testing.T) {
	window(t, "qwebview front test", func(w *qui.Window) {
		fronts := make(chan qui.TabID, 64)
		w.OnFront(func(front qui.TabID) {
			select {
			case fronts <- front:
			default:
			}
		})
		a := Open(w, "A", HTML("<p>a"), nowhere, DataDir(dataDir(t)))
		b := Open(w, "B", HTML("<p>b"), nowhere, DataDir(dataDir(t)))
		if a.ID() == 0 || b.ID() == 0 || a.ID() == b.ID() {
			t.Fatalf("the tabs are %d and %d: each should have an ID of its own", a.ID(), b.ID())
		}
		// Waits to be told that a tab is in front, whatever was told before.
		told := func(tab *Tab, name string) {
			t.Helper()
			late := time.After(patience)
			for {
				select {
				case front := <-fronts:
					if front == tab.ID() {
						return
					}
				case <-late:
					noEngine(t, tab)
					t.Fatalf("nobody was told that %s is in front", name)
				}
			}
		}
		is := func(tab *Tab, want bool) {
			t.Helper()
			for range 500 {
				if tab.IsFront() == want {
					return
				}
				time.Sleep(10 * time.Millisecond)
			}
			t.Fatalf("the tab says it is in front: %v, want %v", !want, want)
		}

		// The first tab opened is the one in front.
		told(a, "A")
		is(a, true)
		is(b, false)
		// The program brings the other.
		b.Select()
		told(b, "B")
		is(b, true)
		is(a, false)
		// The one in front is closed: its neighbour comes.
		b.Close()
		waitOver(t, b)
		told(a, "A")
		is(a, true)
		is(b, false)
	})
}
