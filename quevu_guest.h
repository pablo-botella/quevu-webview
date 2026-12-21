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
 * There is one exception, quevu_android_java, and it is of Android alone:
 * there the whole program is linked once, into the one library the system
 * loads, so a function of the window can be found by its name.
 *
 * Rules:
 *
 * - Every function of a guest runs on the thread of the window, one at a
 *   time. Any of them but destroy may be null.
 * - Only create, and what is run with quevu_ui_call, may run a message
 *   loop of their own (a native file dialog does; so does waiting for an
 *   engine to start). The rest must return at once. On Android nobody
 *   may: see quevu_android.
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
 *   takes one widget, and gives it all the place there is. On Android it
 *   is a FrameLayout of that guest alone.
 * - GTK and Cocoa do the fonts, the scale and the walk with the Tab key by
 *   themselves: there style is never called, and focus only with
 *   QUEVU_FOCUS_DIRECT. Android does the same, but a view keeps the
 *   colors and the size of the letters it was made with: there style is
 *   called when the user changes one of them, and a guest takes the new
 *   ones by making its views again.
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
#define QUEVU_KEY_BACK   6u /* Back, on Android: the guest in front is
                             * asked, wherever the keyboard is */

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
    void    *parent; /* where to live: HWND, GtkContainer, NSView or, on
                      * Android, ViewGroup                                */
    void    *window; /* the main window: HWND, GtkWindow, NSWindow or, on
                      * Android, the address of a quevu_android           */
    void    *font;   /* the font of the interface: HFONT; may be null     */
    void    *host;   /* for the functions below                           */
    /*
     * Gives the keyboard back to the window: the user walked out of the
     * guest with Tab, or with Shift+Tab (backward). Only a guest whose
     * keys do not go through the window needs it.
     */
    void (*leave)(void *host, int32_t backward);
    /*
     * Sends something to the program: op and the bytes mean what the two
     * ends of the guest agree on. The bytes are copied and it returns at
     * once. What is sent arrives in order, and all of it before the
     * program hears that the tab is over. Only on the thread of the
     * window, from create, also one that fails, until destroy returns. A
     * window older than this field gives a site whose size does not reach
     * it.
     */
    void (*emit)(void *host, uint32_t op, const void *data, uint32_t len);
} quevu_site;

/* What a screen opened with the start of quevu_android ended with. */
typedef void (*quevu_answer)(void *ctx, int32_t result, void *intent);

/*
 * Android. The window is an Activity there, and one does not last: the
 * system destroys it and makes another when it sees fit, and for a while
 * there may be none. The window of quevu goes on through all that, and so
 * does parent, which moves from one to the next. That is why window is not
 * the Activity but this, which stays in its place while the window is there.
 *
 * All of it, the functions too, is for the thread of the window and no
 * other. An object that is given to a function is good until it returns:
 * whoever wants to keep it makes a global reference. parent is one
 * already, good until destroy returns.
 *
 * A guest that needs classes of its own keeps them, compiled, in a file
 * called quevu_android.dex in the folder of its Go package: quevu-apk puts
 * those of every package of the program in the APK. FindClass finds them
 * from create and from a quevu_call: what it gives is to be kept.
 */
typedef struct quevu_android {
    uint32_t size;
    void    *env;      /* the JNIEnv of this thread                       */
    void    *app;      /* the Application, a Context that is always there */
    void    *activity; /* the Activity of the moment, or null: read it here
                        * each time. Views are made with the context of
                        * parent, which follows it.                       */
    /*
     * Opens a screen of somebody else with an Intent, as the picker of
     * files of the system is, and returns at once: 1, or 0 if it could
     * not. host is the one of the site of the guest that asks, or null
     * from a call without a tab.
     *
     * answer is called once, always. With what comes back: the result,
     * where -1 is RESULT_OK, and an Intent or null. Or with 0 and null: if
     * nothing could be opened, because nobody takes that Intent or the
     * program is not on the screen, before start returns; and if the tab
     * or the window goes first, before destroy.
     */
    int32_t (*start)(void *host, void *intent, quevu_answer answer, void *ctx);
    /*
     * There is one message loop, the one of the system, and no other can
     * run inside it. So a quevu_call that has to wait says with hold that
     * it is not over, and returns; release says that it is, with the number
     * hold gave. Between the two all is as if the function had not
     * returned: its tab does not close, the next call waits, and so does
     * Quit, though that one closes first what start opened, so whoever
     * waits for an answer has it at once.
     *
     * release may come before the function returns. The second time, or
     * with another number, it does nothing. If it never comes the call is
     * never over, and no other runs. hold out of a quevu_call gives 0.
     *
     * The Activity may go and come back in between: the call goes on, and
     * the answer arrives by the next one. If the system ends the process
     * all of it is lost with the window, and nobody is told.
     */
    uint32_t (*hold)(void);
    void (*release)(uint32_t call);
} quevu_android;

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

#ifdef __ANDROID__
/*
 * Java with no window, for what cannot wait for one: a file to open when
 * the program starts, say. Returns the JavaVM, and leaves in app the
 * Application: a global reference that is always good. For any thread,
 * which attaches itself to the JavaVM and detaches before it ends, and
 * from the moment the program runs. From such a thread FindClass finds
 * the classes of the system and no other.
 *
 * It is a function to link with, and nothing says so when it is missing:
 * against a quevu that does not have it the program builds and links
 * without a complaint, and its library is not loaded on the device. A
 * guest that copies this header asks in its go.mod for a quevu that
 * brings it: v0.0.5 or later.
 */
void *quevu_android_java(void **app);
#endif

#ifdef __cplusplus
}
#endif

#endif /* QUEVU_GUEST_H */
