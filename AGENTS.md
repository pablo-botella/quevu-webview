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

## Two kinds of tab

| | Opened with | What it shows | Sockets |
|---|---|---|---|
| A tab of the program | `Open(win, name, source, away, options...)` | What the program gives it: `Handler(h)`, what an `http.Handler` answers starting with `/`, or `HTML(page)`, one page from a string | None |
| A tab of outside | `OpenURL(win, name, address, options...)` | A page that lives elsewhere: `https://...`, `file:///...` | The ones the page needs |

One never turns into the other. A tab of the program does not leave the
program, and a tab of outside does not come into it.

With `Handler` the engine asks and the handler answers inside the program.
There is no server, so nothing outside can reach it and there is no port
to choose, to find taken or to let through a firewall. Files, `fetch`,
forms, headers, status codes and redirections work as usual. Two things do
not:

- **An answer is sent whole**, when the handler returns: no streaming, no
  server-sent events, no WebSocket. To tell a page something new use
  `Eval`.
- **The pages live at `quevu://app`**, a protocol that exists only inside
  the tab. A browser does not know it, and another copy of the program
  answers its own pages and not these. The program can give it another
  name, one for all its tabs and before the first one:
  `qwebview.Scheme("orders")` and they live at `orders://app`. Android has
  no protocols of a program's own: there they live at
  `https://quevu.localhost` (`https://orders.localhost`), an address no
  network has, which the WebView asks the program for.

On Android the WebView does not give the program the body of what a page
sends. A script that comes with every page of the program hands it over
just before, for `fetch`, `XMLHttpRequest`, forms and `sendBeacon`. What a
worker sends arrives without its body, and so does a synchronous
`XMLHttpRequest` with a `Blob` or a `FormData`. The WebView takes no
redirection from the program either: quevu follows those of pages and
those within its origin, as on the other systems, but a picture or a
`fetch` that the handler sends to another origin gets a 502.

## Nothing from outside

A tab of the program goes to no page of others and brings nothing from
another origin: no picture, script, style, frame nor `fetch`. Nothing of
that reaches the network. Every address the tab did not follow is given
to `away`, the function `Open` asks for, which decides what to do with
it:

```go
away := func(to qwebview.Away) {
	switch to.What {
	case qwebview.Page:     // the tab was sent to a page of others: it stays where it was
		openInBrowser(to.URL)
	case qwebview.Window:   // a page asked for another window: none opens
		openInBrowser(to.URL) // or qwebview.OpenURL(win, "Docs", to.URL); the address may be the program's
	case qwebview.Resource: // a page asked for something of others: it was refused
		log.Print("refused: ", to.URL)
	}
}
tab := qwebview.Open(win, "Orders", qwebview.Handler(mux), away)
```

- **`away` has to be there.** It is an argument, so a program without it
  does not build, and with nil `Open` panics at once. It is called with one
  address at a time, in the order they came, outside the thread of the
  window.
- **What a page needs from outside, the handler fetches.** The page asks
  for an address of the program and the handler brings it: being a proxy
  is the program's choice, and then everything goes through the program.
  So pages use paths (`/css/page.css`), never whole addresses of
  somebody else.
- **What a page writes itself is its own**: `data:` and `blob:`
  addresses, scripts and styles in line.
- **How it is refused** depends on the engine. Every answer of the program
  carries a `Content-Security-Policy` that all of them obey, and the page
  sees a load that fails; a policy of the handler's own is kept, and the
  browser obeys both. On Windows and Android what still gets as far as the
  engine is answered with a 500. A page the handler redirects the tab to
  is not followed either: the tab stays where it was.
- **`Navigate` goes to pages of the program only.** With another address
  nothing happens.
- **Nothing a page does makes the program panic.**

What the engines do not tell alike:

- Of a frame that was refused, WebKit (Linux, macOS) tells only where it
  lives (`https://example.com`), not the whole address.
- A link with a `target` that a script presses, with no hand of the user
  in it, WebKit lets go: nothing opens and nothing is told. One the user
  presses is told as a `Window`, as `window.open` always is.
- What a frame of the program is refused is not told; it is refused all
  the same.

## Between the page and the program

```go
qwebview.Open(win, "Orders", qwebview.Handler(mux), away,
	qwebview.Func("add", func(args []json.RawMessage) (any, error) { ... }))

tab.Eval(`refresh()`) // from the program to the page
```

```js
const total = await add(2, 3) // from the page to the program
```

- A function returns a promise. An error of Go rejects it with an `Error`
  that has its text.
- The functions of a tab run one at a time and in the order they were
  called, outside the thread of the window. Requests to a handler run each
  in its goroutine, as in a server.
- `Eval` acts on the page that is there at that moment and does not wait.

| Option | Effect |
|---|---|
| `Func(name, fn)` | Gives the page a function of the program. Only for `Open`: `OpenURL` does not take it, and a program that tries does not build |
| `DevTools()` | Lets the user open the developer tools. On Android, from `chrome://inspect` on a computer, and for every tab of the program once one asks |
| `DataDir(dir)` | Where cookies, local storage and cache are kept. By default, a folder with the name of the program in the one for caches. Ignored on macOS and Android |
| `Place(opts...)` | Options of the tab: `Place(qui.Weight(10))` |

| Method | Effect |
|---|---|
| `Navigate(address)` | Takes the tab to another page; a path is one of the same origin. A tab of the program goes to its own pages only |
| `Eval(js)` | Runs JavaScript in the page |
| `Rename`, `Select`, `ID`, `IsFront`, `Close` | As in any tab |
| `Done()`, `Err()` | When the tab is over, and why: nil, `ErrNoEngine`, or what the engine said |

## A tab of outside

```go
docs := qwebview.OpenURL(win, "Docs", "https://example.com/docs")
```

It goes where its pages take it, as a browser does, and a link that asks
for a new window opens in the same tab. Its pages:

- do not have functions of the program: `Func` is not one of its options;
- cannot reach a handler of the program, with a tab of the program open
  next to it or without: not with a link, a form, a frame, a picture,
  `fetch` nor a redirection, and `Navigate` does not take it there
  either. On Android the address of the program is one of https that no
  network has, so a page that goes there ends in the error of the WebView.

If the program has to talk with pages of others, it does it as any other
program: with an `http.Server` at a port, and the checks that needs.

On Windows, macOS and Android a request of the program's own pages is
known by its `Origin` or its `Referer`, so do not give them a
`no-referrer` policy.

## The engine

It is the one the system has, looked for when the first tab opens. Where
there is none the program still runs, and the tab ends with `ErrNoEngine`.

| System | Engine | To build | To run |
|---|---|---|---|
| Windows | WebView2 (Edge) | gcc, as quevu itself | The WebView2 runtime, 110 or later: part of Windows 11, and of most Windows 10 |
| Linux | WebKitGTK | What quevu itself needs | `libwebkit2gtk-4.1` (or `4.0`), 2.36 or later |
| macOS | WKWebView (Safari) | The command line tools of Xcode | Nothing |
| Android | The WebView of the system (Chromium) | What quevu itself needs, and `quevu-apk` for the package: with `-http` if a tab opens pages of http, which Android refuses otherwise | A WebView with scripts at the start of a page and message listeners, as those of recent years |

State of each one:

- **Windows**: tested with the real engine.
- **Linux**: tested with WebKitGTK 4.1 (2.52) on X11 with Xfce. Not on
  Wayland, nor with 4.0. WebKit takes the signal `SIGUSR1` for itself and
  says so once on standard error: a program that uses that signal can give
  WebKit another with the variable `JSC_SIGNAL_FOR_GC`.
- **macOS**: built for Apple silicon and Intel, and its tests pass with the
  real engine on the machines of GitHub, on Apple silicon. Nobody has used
  it on a Mac yet.
- **Android**: tested in emulators. With Android 16 and its WebView
  the tests pass, and the keyboard, choosing files, Back, turning the
  screen and the fall of the process that draws the page (the tab starts
  again at home) were tried by hand. An Android 8 with no WebView ends the
  tab with `ErrNoEngine`, as it should. Not on a phone yet.
