#include "owned-exam-consent-view.h"

#define CX_EXAM_VIEW_VERSION_ID 1103
#define CX_EXAM_VIEW_NOTICE_MAX 8192

typedef struct CX_EXAM_CONSENT_VIEW_TEXT {
    WCHAR title[96];
    WCHAR *notice;
    DWORD noticeLen;
} CX_EXAM_CONSENT_VIEW_TEXT;

/* Standard, resource-independent dialog template. Only fixed strings enter
 * the template; the verified version and notice are assigned as plain text
 * after creating the controls. Keep DWORD alignment for every item. */
static WORD *cx_exam_view_dword(WORD *next,DWORD value) {
    *next++=(WORD)value; *next++=(WORD)(value>>16);
    return next;
}

static WORD *cx_exam_view_string(WORD *next,const WCHAR *text) {
    while (*text) *next++=*text++;
    *next++=0;
    return next;
}

static WORD *cx_exam_view_control(WORD *base,WORD *next,DWORD style,DWORD exStyle,
    WORD x,WORD y,WORD width,WORD height,WORD id,WORD atom,const WCHAR *label) {
    if ((next-base)&1) *next++=0;
    next=cx_exam_view_dword(next,style|WS_CHILD|WS_VISIBLE);
    next=cx_exam_view_dword(next,exStyle);
    *next++=x; *next++=y; *next++=width; *next++=height; *next++=id;
    *next++=0xffff; *next++=atom;
    next=cx_exam_view_string(next,label);
    *next++=0; /* no additional creation data */
    return next;
}

static void cx_exam_view_template(WORD *base) {
    WORD *next=cx_exam_view_dword(base,WS_POPUP|WS_CAPTION|WS_SYSMENU|DS_MODALFRAME|DS_CENTER|DS_SETFONT);
    next=cx_exam_view_dword(next,0);
    *next++=5; /* banner, notice, privacy hint, decline and accept */
    *next++=0; *next++=0; *next++=304; *next++=240;
    *next++=0; *next++=0; /* no menu, standard dialog class */
    next=cx_exam_view_string(next,L"诊断数据同意");
    *next++=9;
    next=cx_exam_view_string(next,L"MS Shell Dlg");
    next=cx_exam_view_control(base,next,SS_NOPREFIX,0,8,8,288,13,CX_EXAM_VIEW_VERSION_ID,0x0082,L"");
    next=cx_exam_view_control(base,next,WS_TABSTOP|WS_VSCROLL|ES_MULTILINE|ES_READONLY|ES_AUTOVSCROLL,
        WS_EX_CLIENTEDGE,8,24,288,170,CX_EXAM_CONSENT_NOTICE_ID,0x0081,L"");
    next=cx_exam_view_control(base,next,SS_NOPREFIX,0,8,199,288,14,0xffff,0x0082,
        L"此窗口只供核对。继续后仍需单独确认；关闭不构成同意。");
    next=cx_exam_view_control(base,next,WS_TABSTOP|BS_DEFPUSHBUTTON,0,134,218,76,15,
        CX_EXAM_CONSENT_DECLINE_ID,0x0080,L"拒绝 / 关闭");
    (void)cx_exam_view_control(base,next,WS_TABSTOP|BS_PUSHBUTTON,0,220,218,76,15,
        CX_EXAM_CONSENT_ACCEPT_ID,0x0080,L"继续确认");
}

static INT_PTR CALLBACK cx_exam_consent_view_proc(HWND dialog,UINT msg,WPARAM wParam,LPARAM lParam) {
    if (msg==WM_INITDIALOG) {
        const CX_EXAM_CONSENT_VIEW_TEXT *text=(const CX_EXAM_CONSENT_VIEW_TEXT*)lParam;
        HWND banner=GetDlgItem(dialog,CX_EXAM_VIEW_VERSION_ID);
        HWND notice=GetDlgItem(dialog,CX_EXAM_CONSENT_NOTICE_ID);
        HWND decline=GetDlgItem(dialog,CX_EXAM_CONSENT_DECLINE_ID);
        HWND accept=GetDlgItem(dialog,CX_EXAM_CONSENT_ACCEPT_ID);
        if (!text||!banner||!notice||!decline||!accept ||
            !SetWindowTextW(banner,text->title)) {
            EndDialog(dialog,CX_EXAM_CONSENT_VIEW_ERROR);
            return TRUE;
        }
        SendMessageW(notice,EM_SETLIMITTEXT,CX_EXAM_VIEW_NOTICE_MAX*2+1,0);
        if (!SetWindowTextW(notice,text->notice) || (DWORD)GetWindowTextLengthW(notice)!=text->noticeLen) {
            EndDialog(dialog,CX_EXAM_CONSENT_VIEW_ERROR);
            return TRUE;
        }
        SendMessageW(notice,EM_SETSEL,0,0);
        SendMessageW(notice,EM_SCROLLCARET,0,0);
        SendMessageW(dialog,DM_SETDEFID,CX_EXAM_CONSENT_DECLINE_ID,0);
        SetFocus(decline);
        return FALSE; /* focus was explicitly assigned */
    }
    if (msg==WM_CLOSE || (msg==WM_COMMAND && LOWORD(wParam)==CX_EXAM_CONSENT_DECLINE_ID)) {
        EndDialog(dialog,CX_EXAM_CONSENT_VIEW_DECLINE);
        return TRUE;
    }
    if (msg==WM_COMMAND && LOWORD(wParam)==CX_EXAM_CONSENT_ACCEPT_ID &&
        HIWORD(wParam)==BN_CLICKED && lParam &&
        (HWND)lParam==GetDlgItem(dialog,CX_EXAM_CONSENT_ACCEPT_ID) &&
        IsWindowVisible(dialog) && IsWindowEnabled((HWND)lParam)) {
        EndDialog(dialog,CX_EXAM_CONSENT_VIEW_ACCEPT);
        return TRUE;
    }
    return FALSE;
}

CX_EXAM_CONSENT_VIEW_RESULT cx_owned_exam_consent_view(HWND owner,const char *version,const WCHAR *body) {
    union { DWORD alignment; WORD words[256]; } dialog;
    CX_EXAM_CONSENT_VIEW_TEXT text={0};
    static const WCHAR prefix[]=L"请核对当前已验证的诊断告知。版本：";
    DWORD i,len,at=0;
    BOOL nonblank=FALSE;
    INT_PTR result;
    if (!version||!body || (owner&&GetWindowThreadProcessId(owner,NULL)!=GetCurrentThreadId()))
        return CX_EXAM_CONSENT_VIEW_ERROR;
    CopyMemory(text.title,prefix,(ARRAYSIZE(prefix)-1)*sizeof(WCHAR));
    at=ARRAYSIZE(prefix)-1;
    for (i=0;i<48&&version[i];++i) {
        char ch=version[i];
        if (!((ch>='0'&&ch<='9') || (ch>='A'&&ch<='Z') || (ch>='a'&&ch<='z') ||
            (i && (ch=='.'||ch=='_'||ch=='-')))) return CX_EXAM_CONSENT_VIEW_ERROR;
        text.title[at++]=(WCHAR)ch;
    }
    if (!i||version[i]) return CX_EXAM_CONSENT_VIEW_ERROR;
    for (len=0;len<=CX_EXAM_VIEW_NOTICE_MAX&&body[len];++len)
        if (body[len]>L' ') nonblank=TRUE;
    if (!nonblank||len>CX_EXAM_VIEW_NOTICE_MAX) return CX_EXAM_CONSENT_VIEW_ERROR;
    text.notice=HeapAlloc(GetProcessHeap(),0,(len*2+1)*sizeof(WCHAR));
    if (!text.notice) return CX_EXAM_CONSENT_VIEW_ERROR;
    at=0;
    for (i=0;i<len;++i) {
        /* Standard multiline EDIT expects CRLF. Retain the verified input
         * unchanged; only its plain-text display copy is normalized. */
        if (body[i]==L'\n' && (!i||body[i-1]!=L'\r')) text.notice[at++]=L'\r';
        text.notice[at++]=body[i];
        if (body[i]==L'\r' && body[i+1]!=L'\n') text.notice[at++]=L'\n';
    }
    text.notice[at]=0;
    text.noticeLen=at;
    cx_exam_view_template(dialog.words);
    result=DialogBoxIndirectParamW(GetModuleHandleW(NULL),(const DLGTEMPLATE*)dialog.words,owner,
        cx_exam_consent_view_proc,(LPARAM)&text);
    SecureZeroMemory(text.notice,(len*2+1)*sizeof(WCHAR));
    HeapFree(GetProcessHeap(),0,text.notice);
    if (result==CX_EXAM_CONSENT_VIEW_ACCEPT) return CX_EXAM_CONSENT_VIEW_ACCEPT;
    if (result==CX_EXAM_CONSENT_VIEW_DECLINE) return CX_EXAM_CONSENT_VIEW_DECLINE;
    return CX_EXAM_CONSENT_VIEW_ERROR;
}

#undef CX_EXAM_VIEW_NOTICE_MAX
#undef CX_EXAM_VIEW_VERSION_ID
