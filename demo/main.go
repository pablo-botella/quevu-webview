// The demo is a program whose window is a page it serves itself, with no
// port open: the page is in the executable, asks for data with fetch and
// calls a function of the program.
//
//	go build -o demo.exe ./demo
package main

import (
	"embed"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"os"
	"time"

	qwebview "github.com/pablo-botella/quevu-webview"
	"github.com/pablo-botella/quevu/qui"
)

//go:embed index.html
var files embed.FS

func main() {
	mux := http.NewServeMux()
	mux.Handle("/", http.FileServerFS(files))
	mux.HandleFunc("GET /time", func(w http.ResponseWriter, r *http.Request) {
		json.NewEncoder(w).Encode(time.Now().Format(time.TimeOnly))
	})

	win := qui.NewWindow("quevu, with a page")
	tab := qwebview.Open(win, "Page", qwebview.Handler(mux),
		qwebview.DevTools(),
		qwebview.Func("add", func(args []json.RawMessage) (any, error) {
			sum := 0.0
			for _, a := range args {
				var n float64
				if json.Unmarshal(a, &n) != nil {
					return nil, errors.New("that is not a number")
				}
				sum += n
			}
			return sum, nil
		}))
	go func() {
		<-tab.Done()
		if err := tab.Err(); err != nil {
			fmt.Fprintln(os.Stderr, err)
			win.Quit()
		}
	}()

	// The program tells the page something nobody asked for.
	go func() {
		for n := 1; ; n++ {
			select {
			case <-tab.Done():
				return
			case <-time.After(time.Second):
				tab.Eval(fmt.Sprintf("window.tick && tick(%d)", n))
			}
		}
	}()
	win.OnClose(win.Quit)
	if err := win.Run(); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}
