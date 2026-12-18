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

`quevu_guest.h` is a copy of the one in `quevu/qui`: change it there.
`WebView2.h` is Microsoft's (BSD, see `WebView2.LICENSE`): leave it as is.

## What a tab shows

| Source | What it is | Sockets |
|---|---|---|
| `Handler(h)` | What an `http.Handler` of the program answers, starting with `/` | None |
| `HTML(page)` | One page, from a string | None |
| `URL(address)` | A page that lives elsewhere: `https://...`, `file:///...` | The ones the page needs |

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

## Between the page and the program

```go
qwebview.Open(win, "Orders", qwebview.Handler(mux),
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
| `Func(name, fn)` | Gives the page a function of the program |
| `DevTools()` | Lets the user open the developer tools. On Android, from `chrome://inspect` on a computer, and for every tab of the program once one asks |
| `DataDir(dir)` | Where cookies, local storage and cache are kept. By default, a folder with the name of the program in the one for caches. Ignored on macOS and Android |
| `Place(opts...)` | Options of the tab: `Place(qui.Weight(10))` |

| Method | Effect |
|---|---|
| `Navigate(address)` | Takes the tab to another page; a path is one of the same origin |
| `Eval(js)` | Runs JavaScript in the page |
| `Rename`, `Select`, `Close` | As in any tab |
| `Done()`, `Err()` | When the tab is over, and why: nil, `ErrNoEngine`, or what the engine said |

## Pages of others

A tab can end up showing a page of somebody else: the program took it
there, or the user followed a link. Such a page:

- does not have the functions of `Func`: only pages of the origin the tab
  was opened with do, and the engine, not the page, says which one it is;
- cannot reach the handler: not with a link, a form, a frame, a picture,
  `fetch` nor a redirection. Only the program, with `Navigate`, and the
  user, going back, return from there to a page of the program.

If the program has to talk with pages of others, it does it as any other
program: with an `http.Server` at a port, and the checks that needs.

On Windows, macOS and Android a request of your own pages is known by its
`Origin` or its `Referer`, so do not give them a `no-referrer` policy.

On Windows, once a page of yours has a frame with a page of others, its
frames cannot go to pages of the program any more until the tab goes to
another one: the engine does not say which frame asks.

A link that asks for a new window opens in the same tab.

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
- **Android**: tested in emulators. With Android 16 and its WebView 133
  the tests pass, and the keyboard, choosing files, Back, turning the
  screen and the fall of the process that draws the page (the tab starts
  again at home) were tried by hand. An Android 8 with no WebView ends the
  tab with `ErrNoEngine`, as it should. Not on a phone yet.
