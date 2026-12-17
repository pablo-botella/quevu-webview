/*
 * quevu_guest.h - what a tab of the window and its guest say to each
 * other.
 *
 * A host tab is a tab the window lends to somebody else: a component that
 * puts in it whatever it likes (a page of the web, a form) with code of
 * its own. The window knows nothing about what is inside.
 *
 * A guest copies this header into its own package. Two cgo packages
 * cannot call each other's C by name, so nothing here is a function to
 * link with: the guest hands over a table of functions and the window
 * calls them, and what the guest may ask of the window comes in the site
 * it is given. Every structure starts with its size, which says which
 * version of it the other side was built with. New fields go at the end.
 *
 * Rules:
 *
 * - Every function of a guest runs on the thread of the window, one at a
 *   time. Any of them but destroy may be null.
 * - Only create, and what is run with quevu_ui_call, may run a message
 *   loop of their own (a native file dialog does; so does waiting for an
 *   engine to start). The rest must return at once.
 * - The window is alive while create or a call runs, and messages keep
 *   arriving: resize, show, focus and style may come in the middle of a
 *   call of a guest that is already there. destroy may not: closing that
 *   tab, or the window, waits until the function returns. While create
 *   runs, nothing else of that guest is called.
 * - A guest does not destroy itself from one of its own functions. It
 *   tells its host program, which closes the tab.
 * - A guest puts its windows inside a container of its own, a child of
 *   parent, and not straight on parent: what the controls on parent say
 *   goes to the window, not to the guest. On Windows that container needs
 *   WS_EX_CONTROLPARENT for the Tab key to walk into it. On Linux parent
 *   takes one widget, and gives it all the place there is.
 * - GTK and Cocoa do the fonts, the scale and the walk with the Tab key by
 *   themselves: there style is never called, and focus only with
 *   QUEVU_FOCUS_DIRECT.
 */
#ifndef QUEVU_GUEST_H
#define QUEVU_GUEST_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* How the keyboard arrives, for focus. */
#define QUEVU_FOCUS_DIRECT   0 /* the tab was chosen: the usual first place */
#define QUEVU_FOCUS_FORWARD  1 /* walking in with Tab: the first place      */
#define QUEVU_FOCUS_BACKWARD 2 /* walking in with Shift+Tab: the last one   */

/* The keys a guest is asked about. They mean the same on every system. */
#define QUEVU_KEY_ENTER  1u
#define QUEVU_KEY_ESCAPE 2u
#define QUEVU_KEY_TAB    3u
#define QUEVU_KEY_F3     4u
#define QUEVU_KEY_FIND   5u /* Ctrl+F; Command+F on macOS */

#define QUEVU_MOD_SHIFT 1u
#define QUEVU_MOD_CTRL  2u
#define QUEVU_MOD_ALT   4u

/*
 * The place a guest is given. It is valid until destroy returns; the
 * font, until the next style.
 */
typedef struct quevu_site {
    uint32_t size;
    uint32_t dpi;    /* 96 is 100%; 0 where the system does the scaling   */
    void    *parent; /* where to live: HWND, GtkContainer or NSView       */
    void    *window; /* the main window: HWND, GtkWindow or NSWindow      */
    void    *font;   /* the font of the interface: HFONT; may be null     */
    void    *host;   /* for the functions below                           */
    /*
     * Gives the keyboard back to the window: the user walked out of the
     * guest with Tab, or with Shift+Tab (backward). Only a guest whose
     * keys do not go through the window needs it.
     */
    void (*leave)(void *host, int32_t backward);
} quevu_site;

/* A guest. The window copies it; ctx goes back as it came. */
typedef struct quevu_guest {
    uint32_t size;
    void    *ctx;
    /*
     * Takes the place given. Zero is success; with any other value the
     * tab closes, nothing else of the guest is called, and the program
     * gets the value. It happens some time after the tab is opened.
     */
    int32_t (*create)(void *ctx, const quevu_site *site);
    /*
     * The place measures this much, from 0, 0 of parent: pixels, or the
     * units of the toolkit where the system does the scaling.
     */
    void (*resize)(void *ctx, int32_t width, int32_t height);
    /* The tab went to the front, or left it. */
    void (*show)(void *ctx, int32_t visible);
    /* The keyboard is for the guest: QUEVU_FOCUS_*. */
    void (*focus)(void *ctx, int32_t how);
    /*
     * A key was pressed while the keyboard was inside the guest, and
     * nobody has used it yet. Returns 1 if the guest did, and nobody else
     * hears of it, or 0 to let it follow its course.
     */
    int32_t (*key)(void *ctx, uint32_t key, uint32_t mods);
    /* The font or the scale changed. */
    void (*style)(void *ctx, const quevu_site *site);
    /*
     * The place is about to go. Called exactly once if create succeeded,
     * and it is the last call.
     */
    void (*destroy)(void *ctx);
} quevu_guest;

/*
 * A function to run on the thread of the window. window is the main
 * window, as in quevu_site.
 */
typedef void (*quevu_call)(void *ctx, void *window);

#ifdef __cplusplus
}
#endif

#endif /* QUEVU_GUEST_H */
