/* Tests own the synthetic grant, WinHTTP I/O substitution and all HWNDs.
   Run only on a private desktop/display. Never use system input. */
#include <stdio.h>
#if !__has_include("../owned-exam-launcher-diagnostic.inc")
int wmain(void) {
    puts("FAIL No isolated owned launcher diagnostic control.");
    return 1;
}
#else
#define wmain prior_owned_exam_consent_product_tests
#define CX_OWNED_LAUNCHER_WIRE_FIXTURE 1
#include "owned-exam-consent-product-tests.c"
#undef wmain
#include "../owned-exam-launcher-diagnostic.inc"

static BOOL launcherCurrent=TRUE;
static const WCHAR launcherOrigin[]=L"https://127.0.0.1:18443";
static BOOL launcher_current(void *opaque,const CX_OWNED_RUN_GRANT *g) {
    const CX_OWNED_RUN_GRANT *original=opaque;
    return launcherCurrent && original && g && !lstrcmpW(original->token,g->token) &&
        !lstrcmpW(original->identity,g->identity) && !lstrcmpW(original->service,g->service) &&
        !CompareFileTime(&original->expires,&g->expires);
}
static BOOL CALLBACK find_launcher(HWND w,LPARAM arg) {
    WCHAR title[96];DWORD pid=0;
    GetWindowThreadProcessId(w,&pid);
    if (pid==GetCurrentProcessId() && IsWindowVisible(w) &&
        GetWindowTextW(w,title,ARRAYSIZE(title)) && !lstrcmpW(title,L"第一方启动器诊断（隔离验收）")) {
        *(HWND*)arg=w;return FALSE;
    }
    return TRUE;
}
static BOOL button(HWND w,UINT id) {
    HWND child=GetDlgItem(w,id);
    return child && IsWindowVisible(child) && IsWindowEnabled(child);
}
static BOOL click(HWND w,UINT id,BOOL queue) {
    HWND child=GetDlgItem(w,id);DWORD_PTR result;
    if (!child) return FALSE;
    if (queue) return PostMessageW(w,WM_COMMAND,MAKEWPARAM(id,BN_CLICKED),(LPARAM)child);
    return SendMessageTimeoutW(w,WM_COMMAND,MAKEWPARAM(id,BN_CLICKED),(LPARAM)child,SMTO_ABORTIFHUNG,1500,&result)!=0;
}
static BOOL launcher_wait(HWND w,UINT id) {
    DWORD started=GetTickCount();
    while (GetTickCount()-started<2000) {
        if (button(w,id)) return TRUE;
        Sleep(10);
    }
    return FALSE;
}
static BOOL status_contains(HWND w,const WCHAR *phrase) {
    WCHAR text[128];
    return GetDlgItemTextW(w,XLD_STATE,text,ARRAYSIZE(text)) && wcsstr(text,phrase)!=NULL;
}
enum { NO_SOURCE, WRONG_ORIGIN, CLOSE_NOTICE, DECLINE_NOTICE, DECISION_UNCERTAIN,
    SEND_RETRY, SEND_NEW_RUN, CLOSE_ACCEPTED, WITHDRAW, STALE };
static DWORD WINAPI launcher_actions(void *argument) {
    int scenario=*(int*)argument, reads=calls, writes=batches, choices=decisions;
    DWORD started=GetTickCount(); HWND w=NULL; VIEW_CHECK ui={0}; DWORD_PTR result;
    BOOL saw;
    while (GetTickCount()-started<4000 && !w) {
        EnumWindows(find_launcher,(LPARAM)&w);
        if (!w) Sleep(10);
    }
    if (!w) {check(FALSE,"owned launcher displayed its own window");return 1;}
    check(!button(w,XLD_ACCEPT) && !button(w,XLD_SEND) && calls==reads && decisions==choices && batches==writes &&
        click(w,XLD_ACCEPT,FALSE) && click(w,XLD_SEND,FALSE) && calls==reads,
        "visible startup and disabled pre-consent actions never access the provider");
    if (scenario==NO_SOURCE || scenario==WRONG_ORIGIN) {
        check(!button(w,XLD_REVIEW) && click(w,XLD_REVIEW,FALSE) && calls==reads,
            "missing or non-loopback authorization disables review without network");
        goto done;
    }
    if (!button(w,XLD_REVIEW) || !click(w,XLD_REVIEW,TRUE)) {
        check(FALSE,"approved isolated launcher can review its verified notice");goto done;
    }
    ui.action=scenario==CLOSE_NOTICE?ACT_CLOSE:scenario==DECLINE_NOTICE?ACT_CANCEL:ACT_ACCEPT;
    saw=exercise_dialog(&ui)==0 && ui.sawText && ui.queued;
    if (scenario==CLOSE_NOTICE || scenario==DECLINE_NOTICE) {
        check(saw && IsWindow(w) && !button(w,XLD_ACCEPT) && !button(w,XLD_SEND) && decisions==choices && batches==writes,
            "closing or declining the notice leaves no decision or diagnostic event");
        goto done;
    }
    check(saw && launcher_wait(w,XLD_ACCEPT) && decisions==choices && batches==writes &&
        SendMessageTimeoutW(w,WM_COMMAND,MAKEWPARAM(XLD_ACCEPT,BN_CLICKED),0,SMTO_ABORTIFHUNG,800,&result) &&
        click(w,XLD_SEND,FALSE) && decisions==choices && batches==writes,
        "exact notice continue is separate from acceptance; bare command and disabled send are ignored");
    check(click(w,XLD_ACCEPT,FALSE) && decisions==choices+1 && batches==writes,
        "explicit acceptance makes one decision and does not auto-send");
    if (scenario==DECISION_UNCERTAIN) {
        check(!button(w,XLD_SEND) && click(w,XLD_SEND,FALSE) && batches==writes,
            "ambiguous decision acknowledgement never unlocks send");
        goto done;
    }
    check(button(w,XLD_SEND) && button(w,XLD_WITHDRAW),"only precise acceptance unlocks the distinct send and withdraw controls");
    if (scenario==CLOSE_ACCEPTED) goto done;
    if (scenario==WITHDRAW) {
        check(click(w,XLD_WITHDRAW,FALSE) && decisions==choices+2 && !button(w,XLD_SEND) &&
            click(w,XLD_SEND,FALSE) && batches==writes,
            "withdrawal stops locally and an exact withdrawal receipt never unlocks another send");
        goto done;
    }
    reads=calls;
    if (scenario==STALE) launcherCurrent=FALSE;
    check(click(w,XLD_SEND,FALSE) && !button(w,XLD_SEND) && click(w,XLD_SEND,FALSE) &&
        batches==writes+(scenario==SEND_RETRY?2:scenario==SEND_NEW_RUN?1:0) &&
        (scenario==STALE?calls==reads&&status_contains(w,L"未取得"):status_contains(w,L"已收到一条")),
        "one manual send per run; a second click or stale grant creates no event");
    if (scenario==SEND_RETRY)
        check(launcherPolicies==2 && !launcherMismatch && launcherFirstPacket[0],
            "ambiguous upload rechecks policy and reuses the exact fixed packet once");
    if (scenario==SEND_NEW_RUN) {
        JT first[32],next[32];int a,b; BOOL fresh=TRUE;
        const char *keys[]={"launch_id","batch_id","event_id"};
        const char *packet=launcherFirstPacket;
        fresh=jparse(launcherPreviousPacket,(int)strlen(launcherPreviousPacket),first,ARRAYSIZE(first))>0 &&
            jparse(packet,(int)strlen(packet),next,ARRAYSIZE(next))>0;
        for (int i=0;fresh&&i<3;++i) {
            a=i==2?jkey(launcherPreviousPacket,first,jkey(launcherPreviousPacket,first,0,"entries")+1,keys[i]):
                jkey(launcherPreviousPacket,first,0,keys[i]);
            b=i==2?jkey(packet,next,jkey(packet,next,0,"entries")+1,keys[i]):jkey(packet,next,0,keys[i]);
            fresh=a>=0&&b>=0&&first[a].end-first[a].start==36&&next[b].end-next[b].start==36&&
                strncmp(launcherPreviousPacket+first[a].start,packet+next[b].start,36)!=0;
        }
        check(fresh,"a separate launcher run creates fresh launch, batch and event identifiers");
    }
done:
    PostMessageW(w,WM_CLOSE,0,0);
    return 0;
}

static DWORD WINAPI launcher_deadline(void *done) {
    /* If a broken window or message leaves the modal thread blocked, only
       this dedicated fixture process is terminated. Never wait on its UI or
       stdio locks on the timeout path. */
    if (WaitForSingleObject((HANDLE)done,45000)!=WAIT_OBJECT_0)
        TerminateProcess(GetCurrentProcess(),124);
    return 0;
}

int wmain(void) {
    static CX_OWNED_RUN_GRANT g, foreign;
    HANDLE done=CreateEventW(NULL,TRUE,FALSE,NULL);
    HANDLE deadline=done?CreateThread(NULL,0,launcher_deadline,done,0,NULL):NULL;
    if (!deadline) {if (done) CloseHandle(done);return 2;}
    if (!cx_load_http() || !cx_grant_capture(&g,launcherOrigin,token,identity,L"2099-01-01T00:00:00Z") ||
        !cx_grant_capture(&foreign,origin,token,identity,L"2099-01-01T00:00:00Z")) return 2;
    g_http.open=open_http;g_http.connect=connect_http;g_http.openRequest=request_http;
    g_http.setTimeouts=timeouts_http;g_http.setOption=options_http;g_http.addHeaders=headers_http;
    g_http.send=send_http;g_http.receive=receive_http;g_http.query=query_http;g_http.read=read_http;g_http.close=close_http;
    launcherWire=TRUE;
    for (int i=NO_SOURCE;i<=STALE;++i) {
        HANDLE worker;int writes=batches;
        launcherCurrent=TRUE;launcherAccepted=FALSE;launcherPolicies=0;launcherFirstPacket[0]=0;
        launcherLoseReceipt=i==SEND_RETRY;launcherBadDecision=i==DECISION_UNCERTAIN;
        launcherMismatch=FALSE;
        worker=CreateThread(NULL,0,launcher_actions,&i,0,NULL);
        if (!worker) return 2;
        BOOL shown=cx_owned_exam_launcher_diagnostic(NULL,i==WRONG_ORIGIN?origin:launcherOrigin,
            i==NO_SOURCE?NULL:i==WRONG_ORIGIN?&foreign:&g,launcher_current,i==WRONG_ORIGIN?&foreign:&g);
        WaitForSingleObject(worker,INFINITE);CloseHandle(worker);
        check(shown,"closing the isolated launcher destroys its scope");
        if (i==CLOSE_ACCEPTED) check(writes==batches,"closing an accepted window never transmits");
        if (i==SEND_RETRY) strcpy(launcherPreviousPacket,launcherFirstPacket);
    }
    puts(failures?"OWNED LAUNCHER DIAGNOSTIC FAIL":"OWNED LAUNCHER DIAGNOSTIC PASS");
    fflush(stdout);
    SetEvent(done);WaitForSingleObject(deadline,INFINITE);CloseHandle(deadline);CloseHandle(done);
    return failures?1:0;
}
#endif
