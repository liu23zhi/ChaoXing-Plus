/* D16 A: only compiled by a first-party isolated test launcher, after its
   existing owned consent implementation. No release target includes this.
   The caller supplies an independently configured loopback HTTPS pin and a
   privately held, already-verified grant from its approved in-memory source.
   This entry point cannot obtain, import, renew or substitute credentials. */
#ifndef CX_OWNED_ISOLATED_LAUNCHER_TEST
#error The first-party diagnostic launcher is isolated-test-only
#endif

#include "owned-exam-launcher-ui.inc"

static BOOL xld_loopback_pin(const WCHAR *pin) {
    static const WCHAR loopback[]=L"https://127.0.0.1:";
    DWORD port=0,i=ARRAYSIZE(loopback)-1;
    if (!pin || lstrlenW(pin)<=(int)i || !cx_mem_equal(pin,loopback,i*sizeof(WCHAR)) || pin[i]==L'0') return FALSE;
    for (;pin[i];++i) {
        if (pin[i]<L'0'||pin[i]>L'9') return FALSE;
        port=port*10+pin[i]-L'0';
        if (port>65535) return FALSE;
    }
    return port!=0;
}

/* The isolated fixture accepts only the exact independently pinned loopback. */
static INT_PTR xld_open_isolated_dialog(HINSTANCE instance,LPCDLGTEMPLATEW layout,HWND parent,DLGPROC proc,LPARAM data) {
    return DialogBoxIndirectParamW(instance,layout,parent,proc,data);
}

static BOOL cx_owned_exam_launcher_diagnostic(HWND owner,const WCHAR *loopbackPin,const CX_OWNED_RUN_GRANT *grant,
    CX_OWNED_EXAM_CURRENT current,void *context) {
    return xld_run_dialog(owner,L"第一方启动器诊断（隔离验收）",xld_loopback_pin(loopbackPin)?loopbackPin:NULL,
        grant,current,context,xld_open_isolated_dialog);
}
