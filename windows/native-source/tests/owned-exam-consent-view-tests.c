/* Real owned Win32 dialogs placed offscreen by the fixture. No target app,
   network, shell command, login, credential, receipt or launcher. */
#include <stdio.h>
#include <wchar.h>
#include <windows.h>

#ifdef CX_EXAM_CONSENT_VIEW_BASELINE
int wmain(void) {
    puts("FAIL No independent first-party notice dialog is available.");
    return 1;
}
#else
#include "owned-exam-consent-view-probe.h"
#define DialogBoxIndirectParamW fixture_dialog_box
#include "../owned-exam-consent-view.inc"
#undef DialogBoxIndirectParamW

static const WCHAR verifiedNotice[]=L"第一方诊断告知\r\n用于核对固定、非内容事件。\r\n查看不等于同意。";
static int failures;
static void check(BOOL condition,const char *name) {
    printf("%s %s\n",condition?"PASS":"FAIL",name);
    if(!condition)++failures;
}

static void run_case(int action,CX_EXAM_CONSENT_VIEW_RESULT want,const char *label) {
    VIEW_CHECK c={0};
    HANDLE worker;
    CX_EXAM_CONSENT_VIEW_RESULT got;
    c.action=action;c.exactBody=verifiedNotice;
    worker=CreateThread(NULL,0,exercise_dialog,&c,0,NULL);
    if(!worker) {check(FALSE,"owned dialog driver created"); return;}
    got=cx_owned_exam_consent_view(NULL,"v1.0",verifiedNotice);
    WaitForSingleObject(worker,INFINITE);CloseHandle(worker);
    check(c.sawText && c.offscreen,"owned offscreen dialog displays exact notice in a read-only multiline edit");
    check(c.sawButtons && c.cancelDefault && c.refusesBareAccept,"distinct buttons; cancel is default and a bare command cannot accept");
    check(c.queued && got==want && !IsWindow(c.window),label);
}

int wmain(void) {
    check(cx_owned_exam_consent_view(NULL,"v1.0",NULL)==CX_EXAM_CONSENT_VIEW_ERROR,"missing notice cannot open an approval action");
    run_case(ACT_CLOSE,CX_EXAM_CONSENT_VIEW_DECLINE,"window close is decline");
    run_case(ACT_ESCAPE,CX_EXAM_CONSENT_VIEW_DECLINE,"Esc is decline");
    run_case(ACT_CANCEL,CX_EXAM_CONSENT_VIEW_DECLINE,"explicit decline is not accept");
    run_case(ACT_ACCEPT,CX_EXAM_CONSENT_VIEW_ACCEPT,"only the dedicated accept control yields accept");
    puts(failures?"OWNED CONSENT VIEW FAIL":"OWNED CONSENT VIEW PASS");
    return failures?1:0;
}
#endif
