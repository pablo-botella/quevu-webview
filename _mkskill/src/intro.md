---
mkskill:
  pos: 10
  in: readme
---

# quevu-webview

A page of the web in a tab of a
[quevu](https://github.com/pablo-botella/quevu) window. The page can be
served by the program itself, **with no port and no sockets**.

```go
mux := http.NewServeMux()
mux.Handle("/", http.FileServerFS(files))         // an embed.FS, for instance
mux.HandleFunc("GET /orders", listOrders)

win := qui.NewWindow("Orders")
tab := qwebview.Open(win, "Orders", qwebview.Handler(mux))
win.OnClose(win.Quit)
win.Run()
```

It is a module apart: a quevu program that shows no pages carries nothing
of this.
