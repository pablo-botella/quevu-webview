//go:build cgo

package qwebview

import (
	"image"
	"image/png"
	"os"
	"path/filepath"
	"syscall"
	"testing"
	"time"
	"unsafe"

	"github.com/pablo-botella/quevu/qui"
)

// What the tests need of Windows to look at a window from outside and to
// press a key in it.

var (
	user32 = syscall.NewLazyDLL("user32.dll")
	gdi32  = syscall.NewLazyDLL("gdi32.dll")

	procFindWindow   = user32.NewProc("FindWindowW")
	procFindWindowEx = user32.NewProc("FindWindowExW")
	procClassName    = user32.NewProc("GetClassNameW")
	procVisible      = user32.NewProc("IsWindowVisible")
	procPostMessage  = user32.NewProc("PostMessageW")
	procThreadOf     = user32.NewProc("GetWindowThreadProcessId")
	procGUIThread    = user32.NewProc("GetGUIThreadInfo")
	procWindowRect   = user32.NewProc("GetWindowRect")
	procGetDC        = user32.NewProc("GetDC")
	procReleaseDC    = user32.NewProc("ReleaseDC")
	procPrintWindow  = user32.NewProc("PrintWindow")
	procCreateDC     = gdi32.NewProc("CreateCompatibleDC")
	procCreateBitmap = gdi32.NewProc("CreateCompatibleBitmap")
	procSelectObject = gdi32.NewProc("SelectObject")
	procDeleteObject = gdi32.NewProc("DeleteObject")
	procDeleteDC     = gdi32.NewProc("DeleteDC")
	procGetDIBits    = gdi32.NewProc("GetDIBits")
)

const (
	wmKeyDown = 0x0100
	wmKeyUp   = 0x0101
	vkTab     = 0x09
	pwAll     = 2 // PW_RENDERFULLCONTENT: what other processes draw too
)

func topWindow(title string) uintptr {
	p, _ := syscall.UTF16PtrFromString(title)
	h, _, _ := procFindWindow.Call(0, uintptr(unsafe.Pointer(p)))
	return h
}

func className(h uintptr) string {
	var buf [128]uint16
	n, _, _ := procClassName.Call(h, uintptr(unsafe.Pointer(&buf[0])), uintptr(len(buf)))
	return syscall.UTF16ToString(buf[:n])
}

// under finds a visible window of a class at any depth.
func under(parent uintptr, class string) uintptr {
	var after uintptr
	for {
		h, _, _ := procFindWindowEx.Call(parent, after, 0, 0)
		if h == 0 {
			return 0
		}
		if v, _, _ := procVisible.Call(h); v != 0 {
			if className(h) == class {
				return h
			}
			if in := under(h, class); in != 0 {
				return in
			}
		}
		after = h
	}
}

// focused is the class of the window with the keyboard on the thread of
// the window top.
func focused(top uintptr) string {
	var gi struct {
		size, flags                                   uint32
		active, focus, capture, menu, moveSize, caret uintptr
		rc                                            [4]int32
	}
	gi.size = uint32(unsafe.Sizeof(gi))
	thread, _, _ := procThreadOf.Call(top, 0)
	procGUIThread.Call(thread, uintptr(unsafe.Pointer(&gi)))
	return className(gi.focus)
}

// look leaves a picture of a window in the folder QWEBVIEW_SHOTS names,
// if it names one.
func look(t *testing.T, title, name string) {
	t.Helper()
	dir := os.Getenv("QWEBVIEW_SHOTS")
	if dir == "" {
		return
	}
	time.Sleep(500 * time.Millisecond) // what the page drew gets to the screen
	h := topWindow(title)
	var rc [4]int32
	procWindowRect.Call(h, uintptr(unsafe.Pointer(&rc[0])))
	w, ht := int(rc[2]-rc[0]), int(rc[3]-rc[1])
	screen, _, _ := procGetDC.Call(0)
	mem, _, _ := procCreateDC.Call(screen)
	bmp, _, _ := procCreateBitmap.Call(screen, uintptr(w), uintptr(ht))
	old, _, _ := procSelectObject.Call(mem, bmp)
	procPrintWindow.Call(h, mem, pwAll)
	procSelectObject.Call(mem, old)
	head := struct {
		size         uint32
		w, h         int32
		planes, bits uint16
		rest         [6]uint32
	}{size: 40, w: int32(w), h: int32(-ht), planes: 1, bits: 32}
	pix := make([]byte, w*ht*4)
	procGetDIBits.Call(mem, bmp, 0, uintptr(ht), uintptr(unsafe.Pointer(&pix[0])), uintptr(unsafe.Pointer(&head)), 0)
	procDeleteObject.Call(bmp)
	procDeleteDC.Call(mem)
	procReleaseDC.Call(0, screen)
	img := image.NewRGBA(image.Rect(0, 0, w, ht))
	for i := 0; i < len(pix); i += 4 {
		img.Pix[i], img.Pix[i+1], img.Pix[i+2], img.Pix[i+3] = pix[i+2], pix[i+1], pix[i], 255
	}
	f, err := os.Create(filepath.Join(dir, name+".png"))
	if err != nil {
		t.Fatal(err)
	}
	defer f.Close()
	if err := png.Encode(f, img); err != nil {
		t.Fatal(err)
	}
}

// Tab walks through the page and out of it, to the row of tabs, and from
// there back in.
func TestTheKeyboard(t *testing.T) {
	const title = "qwebview keyboard test"
	heard := make(ear, 16)
	page := `<!DOCTYPE html><input id="one"><input id="two"><script>
document.addEventListener("focusin", e => tell("on " + e.target.id));
tell("ready");
</script>`
	window(t, title, func(w *qui.Window) {
		tab := Open(w, "Keys", HTML(page), nowhere, heard.tell(), DataDir(dataDir(t)))
		heard.wait(t, tab, "ready")
		top := topWindow(title)
		press := func(h uintptr) {
			procPostMessage.Call(h, wmKeyDown, vkTab, 0x000f0001)
			procPostMessage.Call(h, wmKeyUp, vkTab, 0xc00f0001)
		}
		until(t, "the keyboard on the row of tabs or the page", func() bool { return focused(top) != "" })
		tab.Eval(`document.getElementById("one").focus()`)
		heard.wait(t, tab, "on one")
		inner := under(top, "Chrome_RenderWidgetHostHWND")
		if inner == 0 {
			t.Skip("the engine has no window to press a key in")
		}
		press(inner)
		select {
		case got := <-heard:
			if got != "on two" {
				t.Fatalf("Tab went to %q", got)
			}
		case <-time.After(10 * time.Second):
			// Whoever is at the machine may have gone to another window,
			// and then a page takes no keys. Only the page knows.
			tab.Eval(`tell("focus " + document.hasFocus())`)
			if got := <-heard; got == "focus false" {
				t.Skip("another window has the keyboard")
			} else {
				t.Fatalf("Tab went nowhere (%s)", got)
			}
		}
		press(inner)
		until(t, "Tab out of the page", func() bool { return focused(top) == "SysTabControl32" })
		press(under(top, "SysTabControl32"))
		heard.wait(t, tab, "on one")
	})
}

func until(t *testing.T, what string, ok func() bool) {
	t.Helper()
	for start := time.Now(); !ok(); time.Sleep(10 * time.Millisecond) {
		if time.Since(start) > 10*time.Second {
			t.Fatalf("never happened: %s", what)
		}
	}
}
