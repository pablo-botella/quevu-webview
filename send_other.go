//go:build !android

package qwebview

// sending is only needed on Android: see send_android.go.
func sending(origin string, serves bool) string { return "" }
