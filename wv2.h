/*
 * wv2.h - WebView2.h, which is Microsoft's and is kept as it came, without
 * the warnings gcc has for it.
 */
#pragma GCC system_header
#ifndef COBJMACROS
#define COBJMACROS
#endif
#define CINTERFACE
#include "WebView2.h"

/*
 * What came after that version of the header and is needed here. The order
 * of the functions is what counts; the ones nobody calls have no types.
 */
typedef struct SchemeRegistration SchemeRegistration;
typedef struct SchemeRegistrationVtbl {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(SchemeRegistration *self, REFIID iid, void **out);
    ULONG(STDMETHODCALLTYPE *AddRef)(SchemeRegistration *self);
    ULONG(STDMETHODCALLTYPE *Release)(SchemeRegistration *self);
    HRESULT(STDMETHODCALLTYPE *get_SchemeName)(SchemeRegistration *self, LPWSTR *out);
    HRESULT(STDMETHODCALLTYPE *get_TreatAsSecure)(SchemeRegistration *self, BOOL *out);
    HRESULT(STDMETHODCALLTYPE *put_TreatAsSecure)(SchemeRegistration *self, BOOL value);
    HRESULT(STDMETHODCALLTYPE *GetAllowedOrigins)(SchemeRegistration *self, UINT32 *n, LPWSTR **out);
    HRESULT(STDMETHODCALLTYPE *SetAllowedOrigins)(SchemeRegistration *self, UINT32 n, LPCWSTR *origins);
    HRESULT(STDMETHODCALLTYPE *get_HasAuthorityComponent)(SchemeRegistration *self, BOOL *out);
    HRESULT(STDMETHODCALLTYPE *put_HasAuthorityComponent)(SchemeRegistration *self, BOOL value);
} SchemeRegistrationVtbl;
struct SchemeRegistration {
    const SchemeRegistrationVtbl *lpVtbl;
};
static const IID IID_SchemeRegistration = /* ICoreWebView2CustomSchemeRegistration */
    {0xd60ac92c, 0x37a6, 0x4b26, {0xa3, 0x9e, 0x95, 0xcf, 0xe5, 0x90, 0x47, 0xbb}};

typedef struct EnvironmentOptions4 EnvironmentOptions4;
typedef struct EnvironmentOptions4Vtbl {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(EnvironmentOptions4 *self, REFIID iid, void **out);
    ULONG(STDMETHODCALLTYPE *AddRef)(EnvironmentOptions4 *self);
    ULONG(STDMETHODCALLTYPE *Release)(EnvironmentOptions4 *self);
    HRESULT(STDMETHODCALLTYPE *GetCustomSchemeRegistrations)(EnvironmentOptions4 *self, UINT32 *n,
                                                             SchemeRegistration ***out);
    HRESULT(STDMETHODCALLTYPE *SetCustomSchemeRegistrations)(EnvironmentOptions4 *self, UINT32 n,
                                                             SchemeRegistration **schemes);
} EnvironmentOptions4Vtbl;
struct EnvironmentOptions4 {
    const EnvironmentOptions4Vtbl *lpVtbl;
};
static const IID IID_EnvironmentOptions4 = /* ICoreWebView2EnvironmentOptions4 */
    {0xac52d13f, 0x0d38, 0x475a, {0x9d, 0xca, 0x87, 0x65, 0x80, 0xd6, 0x79, 0x3e}};

typedef struct NavigationStarting3 NavigationStarting3;
typedef struct NavigationStarting3Vtbl {
    HRESULT(STDMETHODCALLTYPE *QueryInterface)(NavigationStarting3 *self, REFIID iid, void **out);
    ULONG(STDMETHODCALLTYPE *AddRef)(NavigationStarting3 *self);
    ULONG(STDMETHODCALLTYPE *Release)(NavigationStarting3 *self);
    void *before[9]; /* seven of the first interface and two of the second */
    HRESULT(STDMETHODCALLTYPE *get_NavigationKind)(NavigationStarting3 *self, int *kind);
} NavigationStarting3Vtbl;
struct NavigationStarting3 {
    const NavigationStarting3Vtbl *lpVtbl;
};
enum { KIND_RELOAD, KIND_BACK_OR_FORWARD, KIND_NEW_DOCUMENT };
static const IID IID_NavigationStarting3 = /* ICoreWebView2NavigationStartingEventArgs3 */
    {0xddffe494, 0x4942, 0x4bd2, {0xab, 0x73, 0x35, 0xb8, 0xff, 0x40, 0xe1, 0x9f}};
