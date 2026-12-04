/* D16 A: only compiled by a first-party isolated test launcher, after its
   existing owned consent implementation. No release target includes this.
   The caller supplies an independently configured loopback HTTPS pin and a
   privately held, already-verified grant from its approved in-memory source.
   This entry point cannot obtain, import, renew or substitute credentials. */
#ifndef CX_OWNED_ISOLATED_LAUNCHER_TEST
#error The first-party diagnostic launcher is isolated-test-only
#endif

enum { XLD_STATE=411, XLD_REVIEW, XLD_ACCEPT, XLD_SEND, XLD_WITHDRAW };
typedef enum { XLD_DISABLED, XLD_NEW, XLD_REVIEWED, XLD_UNCERTAIN, XLD_ACCEPTED, XLD_ATTEMPTED, XLD_STOPPED } XLD_PHASE;
typedef struct {
    CX_OWNED_EXAM_CONSENT *consent;
    const WCHAR *pin;
    const CX_OWNED_RUN_GRANT *grant;
    CX_OWNED_EXAM_CURRENT current;
    void *context;
    XLD_PHASE phase;
    BOOL busy, closed;
    WCHAR launch[37];
} XLD_RUN;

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

static BOOL xld_uuid(WCHAR output[37]) {
    typedef BOOLEAN (WINAPI *XLD_RANDOM)(void *,ULONG);
    static const WCHAR hex[]=L"0123456789abcdef";
    HMODULE module=LoadLibraryW(L"advapi32.dll");
    XLD_RANDOM random=module?(XLD_RANDOM)(void*)GetProcAddress(module,"SystemFunction036"):NULL;
    BYTE bits[16]={0}; DWORD i,j=0;
    BOOL ok=random && random(bits,sizeof(bits));
    if (module) FreeLibrary(module);
    if (ok) {
        bits[6]=(BYTE)((bits[6]&0x0f)|0x40);
        bits[8]=(BYTE)((bits[8]&0x3f)|0x80);
        for (i=0;i<ARRAYSIZE(bits);++i) {
            if (i==4||i==6||i==8||i==10) output[j++]=L'-';
            output[j++]=hex[bits[i]>>4]; output[j++]=hex[bits[i]&0xf];
        }
        output[j]=0;
    }
    SecureZeroMemory(bits,sizeof(bits));
    return ok;
}

static void xld_layout(WORD *base) {
    WORD *next=cx_exam_view_dword(base,WS_POPUP|WS_CAPTION|WS_SYSMENU|DS_MODALFRAME|DS_CENTER|DS_SETFONT);
    next=cx_exam_view_dword(next,0);
    *next++=6; *next++=0; *next++=0; *next++=342; *next++=102;
    *next++=0; *next++=0;
    next=cx_exam_view_string(next,L"第一方启动器诊断（隔离验收）");
    *next++=9; next=cx_exam_view_string(next,L"MS Shell Dlg");
    next=cx_exam_view_control(base,next,SS_NOPREFIX,0,8,8,326,45,XLD_STATE,0x0082,L"");
    next=cx_exam_view_control(base,next,WS_TABSTOP|BS_PUSHBUTTON,0,8,62,77,18,XLD_REVIEW,0x0080,L"阅读诊断告知");
    next=cx_exam_view_control(base,next,WS_TABSTOP|BS_PUSHBUTTON,0,89,62,77,18,XLD_ACCEPT,0x0080,L"明确同意");
    next=cx_exam_view_control(base,next,WS_TABSTOP|BS_PUSHBUTTON,0,170,62,79,18,XLD_SEND,0x0080,L"发送就绪诊断");
    next=cx_exam_view_control(base,next,WS_TABSTOP|BS_PUSHBUTTON,0,253,62,81,18,XLD_WITHDRAW,0x0080,L"撤回同意");
    (void)cx_exam_view_control(base,next,WS_TABSTOP|BS_DEFPUSHBUTTON,0,253,82,81,15,IDCANCEL,0x0080,L"关闭");
}

static void xld_status(HWND w,const XLD_RUN *r,const WCHAR *text) {
    EnableWindow(GetDlgItem(w,XLD_REVIEW),!r->busy&&r->phase==XLD_NEW);
    EnableWindow(GetDlgItem(w,XLD_ACCEPT),!r->busy&&r->phase==XLD_REVIEWED);
    EnableWindow(GetDlgItem(w,XLD_SEND),!r->busy&&r->phase==XLD_ACCEPTED);
    EnableWindow(GetDlgItem(w,XLD_WITHDRAW),!r->busy&&
        (r->phase==XLD_ACCEPTED||r->phase==XLD_ATTEMPTED||r->phase==XLD_UNCERTAIN));
    if (text) SetDlgItemTextW(w,XLD_STATE,text);
}

static BOOL xld_current(void *context,const CX_OWNED_RUN_GRANT *grant) {
    const XLD_RUN *r=context;
    return !r->closed && r->current(r->context,grant) && !r->closed;
}

static INT_PTR CALLBACK xld_dialog(HWND w,UINT msg,WPARAM wp,LPARAM lp) {
    XLD_RUN *r=(XLD_RUN*)GetWindowLongPtrW(w,DWLP_USER);
    const UINT action=LOWORD(wp);
    const WCHAR *status=NULL;
    HWND button;
    WCHAR id[37],batch[37],event[37];
    CX_OWNED_EXAM_READY ready={0};
    BOOL ok;
    if (msg==WM_INITDIALOG) {
        r=(XLD_RUN*)lp;
        SetWindowLongPtrW(w,DWLP_USER,(LONG_PTR)r);
        xld_status(w,r,r->phase==XLD_NEW?
            L"只用于隔离验收。阅读告知及明确同意后，可手动发送一条固定的就绪诊断；不代表考试开始。":
            L"没有当前有效的独立隔离授权，诊断不可用。");
        SendMessageW(w,DM_SETDEFID,IDCANCEL,0);
        SetFocus(GetDlgItem(w,IDCANCEL));
        return FALSE;
    }
    if (!r) return FALSE;
    if (msg==WM_CLOSE || (msg==WM_COMMAND && action==IDCANCEL)) {
        r->closed=TRUE; cx_owned_exam_consent_close(r->consent);
        EndDialog(w,IDCANCEL);return TRUE;
    }
    if (msg!=WM_COMMAND || r->busy || r->closed || action<XLD_REVIEW || action>XLD_WITHDRAW ||
        HIWORD(wp)!=BN_CLICKED || !(button=GetDlgItem(w,action)) || (HWND)lp!=button ||
        !IsWindowVisible(button) || !IsWindowEnabled(button)) return FALSE;
    r->busy=TRUE;xld_status(w,r,NULL);
    if (action==XLD_REVIEW && r->phase==XLD_NEW) {
        ok=cx_owned_exam_consent_review_dialog(r->consent,r->pin,r->grant,xld_current,r,w);
        r->phase=ok?XLD_REVIEWED:XLD_STOPPED;
        status=ok?L"已核对告知。若愿意参与，请选择「明确同意」。":L"告知未确认；未发送诊断。";
    } else if (action==XLD_ACCEPT && r->phase==XLD_REVIEWED) {
        ok=xld_uuid(id) && cx_owned_exam_consent_accept(r->consent,r->grant,id);
        r->phase=ok?XLD_ACCEPTED:XLD_UNCERTAIN;
        status=ok?L"服务端已确认同意；尚未发送。仅可手动发送一条固定就绪诊断。":
            L"同意未取得确切回执；不会发送诊断。可尝试撤回，或到「我的设备」撤回。";
    } else if (action==XLD_SEND && r->phase==XLD_ACCEPTED) {
        /* Consume the single intent before any callback or I/O. The adapter
           keeps the exact IDs/time across its own single ambiguous retry. */
        r->phase=XLD_ATTEMPTED;
        ready.launch=r->launch;ready.batch=batch;ready.event=event;
        GetSystemTimeAsFileTime(&ready.observed);
        ok=xld_uuid(batch) && xld_uuid(event) && cx_owned_exam_consent_report_ready(r->consent,r->grant,&ready);
        status=ok?L"已收到一条就绪诊断的回执。本次运行不会再发送。":
            L"未取得就绪诊断的确切回执。本次运行不会再发送。";
    } else if (action==XLD_WITHDRAW) {
        r->phase=XLD_STOPPED;id[0]=0;
        (void)xld_uuid(id);
        ok=cx_owned_exam_consent_withdraw(r->consent,r->grant,id);
        status=ok?L"本机已停传，服务端已确认撤回。":
            L"本机已停传；服务端撤回未确认，请到「我的设备 → 考试诊断回传」撤回。";
    }
    r->busy=FALSE;
    if (!r->closed) xld_status(w,r,status);
    return TRUE;
}

/* Blocking, on the approved caller's owned UI thread. An unusable source
   renders only a disabled diagnostic; it never enrolls or sends. TRUE means
   the dialog ran, not that the user consented or any event was delivered. */
static BOOL cx_owned_exam_launcher_diagnostic(HWND owner,const WCHAR *loopbackPin,const CX_OWNED_RUN_GRANT *grant,
    CX_OWNED_EXAM_CURRENT current,void *context) {
    union { DWORD alignment; WORD words[320]; } dialog;
    XLD_RUN r={0}; FILETIME now; INT_PTR result;
    if (owner && GetWindowThreadProcessId(owner,NULL)!=GetCurrentThreadId()) return FALSE;
    GetSystemTimeAsFileTime(&now);
    if (xld_loopback_pin(loopbackPin) && grant && !lstrcmpW(loopbackPin,grant->service) && current &&
        CompareFileTime(&grant->expires,&now)>0 && current(context,grant) && xld_uuid(r.launch)) {
        r.consent=cx_owned_exam_consent_new();
        if (r.consent) {
            r.phase=XLD_NEW;r.pin=loopbackPin;r.grant=grant;r.current=current;r.context=context;
        }
    }
    xld_layout(dialog.words);
    result=DialogBoxIndirectParamW(GetModuleHandleW(NULL),(const DLGTEMPLATE*)dialog.words,owner,xld_dialog,(LPARAM)&r);
    cx_owned_exam_consent_destroy(&r.consent);
    SecureZeroMemory(&r,sizeof(r));
    return result==IDCANCEL;
}
