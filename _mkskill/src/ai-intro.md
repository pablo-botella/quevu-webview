---
mkskill:
  pos: 5
  in: ai*
---

# quevu-webview - agent notes

Go package `github.com/pablo-botella/quevu-webview`, imported as
`qwebview`. It is a guest of a tab of `quevu/qui` (`Window.OpenHost`),
written in C and Objective-C behind cgo, with no third-party library: one
file per system talks to its engine (`qw_windows.c`, `qw_linux.c`,
`qw_darwin.m`, `qw_android.c`) and `qw_shared.c` holds the two lanes.
Commands go down and events come up through a queue; the C never calls Go.

On Android the page lives in Java: `android/java`, which
`android/classes.sh` turns into `quevu_android.dex`, the file `quevu-apk`
puts in the package; make it again after changing the Java. The
interfaces in `org/chromium/support_lib_boundary` are the WebView's own,
found by their names: do not rename them. `send_android.go` is the script
that brings the bodies of requests, which the WebView does not give.

What was decided, and is not to be changed without asking: a tab of the
program (`Open`) and a tab of outside (`OpenURL`) are two kinds, and one
never turns into the other. The first goes to no page of others and
brings nothing from another origin; the second has no functions of the
program and reaches none of its pages. An error is preferred to a leak,
but nothing that comes from a page or an address of others may make the
program panic. The door is held twice: the policy every answer of the
program carries (`policyOf` in `attend.go`), which all engines read the
same way, and what each engine lets a program refuse (`on_go`,
`on_frame`, `on_request`, `on_window` in `qw_windows.c`; `on_decide` in
`qw_linux.c`; `decidePolicyForNavigationAction` in `qw_darwin.m`;
`shouldOverrideUrlLoading`, `intercept` and `onCreateWindow` in
`Web.java`). A change keeps both.

`quevu_guest.h` is a copy of the one in `quevu/qui`: change it there.
`WebView2.h` is Microsoft's (BSD, see `WebView2.LICENSE`): leave it as is.
