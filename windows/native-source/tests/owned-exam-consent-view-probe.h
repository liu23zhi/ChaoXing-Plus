/* Shared test-only dialog driver. It keeps only our own native dialog
   outside the visible desktop and sends messages only to that HWND.
   No keyboard/mouse injection, desktop switches or new desktops. */
#include "../owned-exam-consent-view.h"

typedef struct VIEW_PROBE_ARGS {
    DLGPROC productionProc;
    LPARAM productionContext;
} VIEW_PROBE_ARGS;

static const WCHAR viewProbeProperty[] = L"Owned.Consent.Fixture.Offscreen";

static INT_PTR CALLBACK fixture_dialog_proc(HWND dialog,UINT msg,WPARAM wParam,LPARAM lParam) {
    VIEW_PROBE_ARGS *args=(VIEW_PROBE_ARGS*)GetPropW(dialog,viewProbeProperty);
    if (msg==WM_INITDIALOG) {
        args=(VIEW_PROBE_ARGS*)lParam;
        if (!SetPropW(dialog,viewProbeProperty,args)) {
            EndDialog(dialog,CX_EXAM_CONSENT_VIEW_ERROR);return TRUE;
        }
        SetWindowLongPtrW(dialog,GWL_EXSTYLE,
            GetWindowLongPtrW(dialog,GWL_EXSTYLE)|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW);
        SetWindowPos(dialog,NULL,GetSystemMetrics(SM_XVIRTUALSCREEN)-8192,
            GetSystemMetrics(SM_YVIRTUALSCREEN)-8192,0,0,
            SWP_NOZORDER|SWP_NOSIZE|SWP_NOACTIVATE);
        return args->productionProc(dialog,msg,wParam,args->productionContext);
    }
    if (!args) return FALSE;
    if (msg==WM_NCDESTROY) RemovePropW(dialog,viewProbeProperty);
    return args->productionProc(dialog,msg,wParam,lParam);
}

static INT_PTR fixture_dialog_box(HINSTANCE app,LPCDLGTEMPLATEW layout,HWND owner,DLGPROC routine,LPARAM context) {
    VIEW_PROBE_ARGS args={routine,context};
    return DialogBoxIndirectParamW(app,layout,owner,fixture_dialog_proc,(LPARAM)&args);
}

enum { ACT_CLOSE, ACT_ESCAPE, ACT_CANCEL, ACT_ACCEPT };
typedef struct VIEW_CHECK {
    int action;
    HWND window;
    const WCHAR *exactBody;
    BOOL sawText, sawButtons, cancelDefault, refusesBareAccept, offscreen, queued;
} VIEW_CHECK;

static BOOL CALLBACK find_dialog(HWND window, LPARAM arg) {
    VIEW_CHECK *c=(VIEW_CHECK*)arg;
    DWORD pid=0;
    GetWindowThreadProcessId(window,&pid);
    if (pid==GetCurrentProcessId() && GetPropW(window,viewProbeProperty) && IsWindowVisible(window)) {
        c->window=window;
        return FALSE;
    }
    return TRUE;
}

static BOOL CALLBACK close_fixture_dialog(HWND w, LPARAM unused) {
    DWORD pid=0; (void)unused;
    GetWindowThreadProcessId(w,&pid);
    if (pid==GetCurrentProcessId() && GetPropW(w,viewProbeProperty)) PostMessageW(w,WM_CLOSE,0,0);
    return TRUE;
}

static DWORD WINAPI exercise_dialog(void *arg) {
    VIEW_CHECK *c=arg;
    DWORD started=GetTickCount();
    HWND text, accept, cancel;
    WCHAR body[4096];
    RECT bounds;
    DWORD_PTR result=0;
    while (GetTickCount()-started<4000) {
        EnumWindows(find_dialog,(LPARAM)c);
        if (c->window) break;
        Sleep(20);
    }
    if (!c->window) {
        EnumWindows(close_fixture_dialog,0);
        return 1;
    }
    c->offscreen=GetWindowRect(c->window,&bounds) &&
        bounds.right<GetSystemMetrics(SM_XVIRTUALSCREEN) && bounds.bottom<GetSystemMetrics(SM_YVIRTUALSCREEN);
    text=GetDlgItem(c->window,CX_EXAM_CONSENT_NOTICE_ID);
    accept=GetDlgItem(c->window,CX_EXAM_CONSENT_ACCEPT_ID);
    cancel=GetDlgItem(c->window,CX_EXAM_CONSENT_DECLINE_ID);
    c->sawText=GetWindowTextW(text,body,ARRAYSIZE(body))>0 && (!c->exactBody || !lstrcmpW(body,c->exactBody)) &&
        (GetWindowLongW(text,GWL_STYLE)&(ES_MULTILINE|ES_READONLY))==(ES_MULTILINE|ES_READONLY);
    c->sawButtons=accept && cancel && accept!=cancel && IsWindowVisible(accept) && IsWindowVisible(cancel);
    c->cancelDefault=SendMessageTimeoutW(c->window,DM_GETDEFID,0,0,SMTO_ABORTIFHUNG,800,&result) &&
        HIWORD(result)==DC_HASDEFID && LOWORD(result)==CX_EXAM_CONSENT_DECLINE_ID;
    c->refusesBareAccept=SendMessageTimeoutW(c->window,WM_COMMAND,
        MAKEWPARAM(CX_EXAM_CONSENT_ACCEPT_ID,BN_CLICKED),0,SMTO_ABORTIFHUNG,800,&result) &&
        IsWindow(c->window);
    switch(c->action) {
    case ACT_CLOSE:
        c->queued=PostMessageW(c->window,WM_CLOSE,0,0);break;
    case ACT_ESCAPE:
        c->queued=PostMessageW(text,WM_KEYDOWN,VK_ESCAPE,1);break;
    case ACT_CANCEL:
        c->queued=PostMessageW(c->window,WM_COMMAND,MAKEWPARAM(CX_EXAM_CONSENT_DECLINE_ID,BN_CLICKED),(LPARAM)cancel);break;
    case ACT_ACCEPT:
        c->queued=PostMessageW(c->window,WM_COMMAND,MAKEWPARAM(CX_EXAM_CONSENT_ACCEPT_ID,BN_CLICKED),(LPARAM)accept);break;
    }
    started=GetTickCount();
    while (IsWindow(c->window) && GetTickCount()-started<2500) Sleep(20);
    if (IsWindow(c->window)) {c->queued=FALSE;PostMessageW(c->window,WM_CLOSE,0,0);}
    return 0;
}
