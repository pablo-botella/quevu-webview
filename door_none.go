//go:build !(cgo && (windows || darwin || (linux && !android && !quevu_nogui)))

package qwebview

import "github.com/pablo-botella/quevu/qui"

// Where there is no window there are no pages.

type native struct{}

func openNative(*qui.Window, string, setup, func(event)) (*native, *qui.HostTab, <-chan struct{}) {
	return nil, nil, nil
}

func (*native) navigate(string)                   {}
func (*native) eval(string)                       {}
func (*native) reply(uint64, int, string, []byte) {}

func failure(int) error { return ErrNoEngine }
