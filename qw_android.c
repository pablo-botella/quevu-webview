//go:build cgo && !quevu_nogui

/*
 * qw_android - the engine of Android: the WebView of the system, which is
 * Chromium. The page lives in Java, in com.quevu.webview.Web, which comes
 * in quevu_android.dex; this side keeps it for the tab and speaks for the
 * program.
 *
 * The window is on the main thread of the application, and so is all of
 * this but request and message, which the WebView calls from threads of
 * its own: those only go up, to the lane of events. Strings cross to Java
 * as bytes of UTF-8, which JNI would mangle past the first plane.
 */
#include <android/looper.h>
#include <fcntl.h>
#include <jni.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "qw.h"

typedef struct engine {
    qw_web           *web;
    const quevu_site *site;
    jobject           page;    /* the Web, a global reference                 */
    int               wake[2]; /* a byte in it brings the window to the lanes */
} engine;

static JavaVM   *vm;
static jclass    web_class;
static jmethodID j_make, j_go, j_run, j_answer, j_focus, j_back, j_end, j_chosen;

static JNIEnv *here(void)
{
    JNIEnv *env = NULL;
    (*vm)->GetEnv(vm, (void **)&env, JNI_VERSION_1_6);
    return env;
}

/* Bytes of Java as a string of C, ended with a NUL, for the lanes to free. */
static char *chars(JNIEnv *env, jbyteArray a, size_t *n)
{
    jsize len = a ? (*env)->GetArrayLength(env, a) : 0;
    char *out = qw_alloc((size_t)len + 1);
    if (len)
        (*env)->GetByteArrayRegion(env, a, 0, len, (jbyte *)out);
    if (n)
        *n = (size_t)len;
    return out;
}

static jbyteArray bytes(JNIEnv *env, const void *p, size_t n)
{
    jbyteArray a = (*env)->NewByteArray(env, (jsize)n);
    if (a && n)
        (*env)->SetByteArrayRegion(env, a, 0, (jsize)n, p);
    return a;
}

static jbyteArray text(JNIEnv *env, const char *s)
{
    return bytes(env, s, strlen(s));
}

/* Java does not throw at C: what it threw is forgotten here. */
static int threw(JNIEnv *env)
{
    if (!(*env)->ExceptionCheck(env))
        return 0;
    (*env)->ExceptionDescribe(env);
    (*env)->ExceptionClear(env);
    return 1;
}

/* ---- what the page asks ---- */

/* From a thread of the WebView. Returns the id the answer will bring. */
static jlong JNICALL n_request(JNIEnv *env, jclass cls, jlong p, jbyteArray method, jbyteArray url,
                               jbyteArray headers, jbyteArray body, jboolean vetted)
{
    engine *e = (engine *)(intptr_t)p;
    size_t  nbody = 0;
    char   *b = chars(env, body, &nbody);
    (void)cls;
    return (jlong)qw_emit_request(e->web, chars(env, method, NULL), chars(env, url, NULL), chars(env, headers, NULL), b,
                                  nbody, vetted);
}

static void JNICALL n_message(JNIEnv *env, jclass cls, jlong p, jbyteArray message, jbyteArray origin)
{
    engine *e = (engine *)(intptr_t)p;
    (void)cls;
    qw_emit_message(e->web, chars(env, message, NULL), chars(env, origin, NULL));
}

/* A tab of the program did not follow an address. From any thread. */
static void JNICALL n_away(JNIEnv *env, jclass cls, jlong p, jbyteArray url, jint what)
{
    engine *e = (engine *)(intptr_t)p;
    (void)cls;
    qw_emit_away(e->web, chars(env, url, NULL), (int)what);
}

/* The picker of files has said what was chosen, or that nothing was. */
static void chosen(void *ctx, int32_t result, void *intent)
{
    engine *e = ctx;
    JNIEnv *env = here();
    (*env)->CallVoidMethod(env, e->page, j_chosen, (jint)result, (jobject)intent);
    threw(env);
}

/* A page wants a file: the system shows its picker. */
static jboolean JNICALL n_choose(JNIEnv *env, jclass cls, jlong p, jobject intent)
{
    engine        *e = (engine *)(intptr_t)p;
    quevu_android *a = e->site->window;
    (void)env, (void)cls;
    return a->start(e->site->host, intent, chosen, e) != 0;
}

/* ---- what the program asks ---- */

static void drain(engine *e, JNIEnv *env)
{
    qw_cmd *c = qw_drain(e->web), *next;
    for (; c; c = next) {
        next = c->next;
        if ((*env)->PushLocalFrame(env, 8) == 0) {
            switch (c->kind) {
            case QW_NAVIGATE:
                (*env)->CallVoidMethod(env, e->page, j_go, text(env, c->text));
                break;
            case QW_EVAL:
                (*env)->CallVoidMethod(env, e->page, j_run, text(env, c->text));
                break;
            case QW_REPLY:
                (*env)->CallVoidMethod(env, e->page, j_answer, (jlong)c->id, (jint)c->status, text(env, c->text),
                                       text(env, c->headers), bytes(env, c->body, c->nbody));
                break;
            }
            threw(env);
            (*env)->PopLocalFrame(env, NULL);
        }
        qw_cmd_free(c);
    }
}

static int on_wake(int fd, int events, void *p)
{
    engine *e = p;
    char    junk[64];
    (void)events;
    while (read(fd, junk, sizeof junk) > 0)
        ;
    drain(e, here());
    return 1;
}

void qw_port_wake(void *p)
{
    engine *e = p;
    char    one = 1;
    if (write(e->wake[1], &one, 1) < 0) {
        /* Full: the window has enough to wake for. */
    }
}

/* ---- the guest ---- */

/* The class of the page and the ways to it, the first time. */
static int ready(JNIEnv *env)
{
    static const JNINativeMethod natives[] = {
        {"request", "(J[B[B[B[BZ)J", (void *)n_request},
        {"message", "(J[B[B)V", (void *)n_message},
        {"away", "(J[BI)V", (void *)n_away},
        {"choose", "(JLandroid/content/Intent;)Z", (void *)n_choose},
    };
    jclass c;

    if (web_class)
        return 1;
    if ((*env)->GetJavaVM(env, &vm) != 0)
        return 0;
    c = (*env)->FindClass(env, "com/quevu/webview/Web");
    if (threw(env) || !c)
        return 0;
    j_make = (*env)->GetStaticMethodID(env, c, "make", "(JLandroid/view/ViewGroup;[B[B[BZ)Lcom/quevu/webview/Web;");
    j_go = (*env)->GetMethodID(env, c, "go", "([B)V");
    j_run = (*env)->GetMethodID(env, c, "run", "([B)V");
    j_answer = (*env)->GetMethodID(env, c, "answer", "(JI[B[B[B)V");
    j_focus = (*env)->GetMethodID(env, c, "focus", "()V");
    j_back = (*env)->GetMethodID(env, c, "back", "()Z");
    j_end = (*env)->GetMethodID(env, c, "end", "()V");
    j_chosen = (*env)->GetMethodID(env, c, "chosen", "(ILandroid/content/Intent;)V");
    if (threw(env) || (*env)->RegisterNatives(env, c, natives, sizeof natives / sizeof *natives) != 0) {
        threw(env);
        (*env)->DeleteLocalRef(env, c);
        return 0;
    }
    web_class = (*env)->NewGlobalRef(env, c);
    (*env)->DeleteLocalRef(env, c);
    return 1;
}

static int32_t create(void *ctx, const quevu_site *site)
{
    qw_web        *web = ctx;
    quevu_android *a = site->window;
    JNIEnv        *env = a->env;
    engine        *e;
    jobject        page = NULL;

    if (!ready(env))
        return QW_NO_ENGINE;
    e = qw_alloc(sizeof *e);
    e->web = web;
    e->site = site;
    if (pipe2(e->wake, O_NONBLOCK | O_CLOEXEC)) {
        free(e);
        return QW_NO_ANSWER;
    }
    if ((*env)->PushLocalFrame(env, 8) == 0) {
        page = (*env)->CallStaticObjectMethod(env, web_class, j_make, (jlong)(intptr_t)e, (jobject)site->parent,
                                              text(env, qw_home(web)), text(env, qw_serves(web) ? qw_origin() : ""),
                                              text(env, qw_script(web)), (jboolean)(qw_devtools(web) != 0));
        if (threw(env))
            page = NULL;
        page = (*env)->PopLocalFrame(env, page);
    }
    if (!page) {
        close(e->wake[0]);
        close(e->wake[1]);
        free(e);
        return QW_NO_ENGINE;
    }
    e->page = (*env)->NewGlobalRef(env, page);
    (*env)->DeleteLocalRef(env, page);
    *qw_native(web) = e;
    ALooper_addFd(ALooper_forThread(), e->wake[0], ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, on_wake, e);
    qw_attach(web, e);
    return 0;
}

static engine *engine_of(void *ctx)
{
    return *qw_native(ctx);
}

static void focus(void *ctx, int32_t how)
{
    JNIEnv *env = here();
    (void)how;
    (*env)->CallVoidMethod(env, engine_of(ctx)->page, j_focus);
    threw(env);
}

/* Back goes back inside the page while it can. */
static int32_t key(void *ctx, uint32_t k, uint32_t mods)
{
    JNIEnv  *env = here();
    jboolean used;
    (void)mods;
    if (k != QUEVU_KEY_BACK)
        return 0;
    used = (*env)->CallBooleanMethod(env, engine_of(ctx)->page, j_back);
    return !threw(env) && used;
}

static void destroy(void *ctx)
{
    engine *e = engine_of(ctx);
    JNIEnv *env = here();

    /* No wake comes after this, and nothing of this tab is asked of Java. */
    qw_detach(e->web);
    ALooper_removeFd(ALooper_forThread(), e->wake[0]);
    close(e->wake[0]);
    close(e->wake[1]);
    (*env)->CallVoidMethod(env, e->page, j_end);
    threw(env);
    (*env)->DeleteGlobalRef(env, e->page);
    *qw_native(ctx) = NULL;
    free(e);
}

void qw_engine(quevu_guest *t)
{
    t->create = create;
    t->focus = focus;
    t->key = key;
    t->destroy = destroy;
}
