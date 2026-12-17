module github.com/pablo-botella/quevu-webview

go 1.26

require github.com/pablo-botella/quevu v0.0.2

// The tabs lent to guests are not in a published version of quevu yet.
replace github.com/pablo-botella/quevu => ../quevu
