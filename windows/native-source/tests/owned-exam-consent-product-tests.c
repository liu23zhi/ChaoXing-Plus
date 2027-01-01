/* Exercise the public consent component and real transport implementation
   with in-process WinHTTP I/O substitutes. No launcher or external process. */
#include <stdio.h>
#include <wchar.h>
#ifndef CX_EXAM_CONSENT_VIEW_BASELINE
#include <windows.h>
#include "owned-exam-consent-view-probe.h"
#define DialogBoxIndirectParamW fixture_dialog_box
#endif
#include "../adapter-account.c"
#undef DialogBoxIndirectParamW

#ifndef CX_OWNED_EXAM_CONSENT_H
int wmain(void) {
    puts("FAIL No production first-party consent controller is available.");
    return 1;
}
#else
#include "owned-exam-consent-notice-fixture.h"

#define SCOPE_ID "11000000-0000-4000-8000-000000000001"
#define EVENT_ID "44000000-0000-4000-8000-000000000004"
#define BATCH_ID "33000000-0000-4000-8000-000000000003"
#define LAUNCH_ID "22000000-0000-4000-8000-000000000002"
#define DIGEST "bf373d707b4ed613a435174bcb5839029380e932aa19d367835bb66509124eed"
#define ACCEPT_REQ "55000000-0000-4000-8000-000000000005"
#define WITHDRAW_REQ "66000000-0000-4000-8000-000000000006"
static const WCHAR origin[] = L"https://owned.fixture.test";
static const WCHAR identity[] = L"1111111111111111111111111111111111111111111111111111111111111111";
static const WCHAR token[] = L"sr_synthetic_scope_1234567890";
static const char enrollment[] = "{\"deviceId\":\"" SCOPE_ID "\",\"deviceCredential\":\"agd_0123456789abcdefghijklmnopqrstuvwxyzABCDEFG\"}";
static const char state[] = "{\"deviceId\":\"" SCOPE_ID "\",\"version\":\"v1.0\",\"content_hash\":\"" DIGEST "\",\"epoch\":0,\"accepted\":false}";
static const char unapproved[] = "{\"deviceId\":\"" SCOPE_ID "\",\"version\":\"unapproved\",\"content_hash\":\"" DIGEST "\",\"epoch\":0,\"accepted\":false}";
static const char acceptance[] = "{\"deviceId\":\"" SCOPE_ID "\",\"version\":\"v1.0\",\"content_hash\":\"" DIGEST "\",\"epoch\":1,\"accepted\":true,\"request_id\":\"" ACCEPT_REQ "\",\"decidedAt\":\"2026-12-03T00:00:00Z\"}";
static const char withdrawal[] = "{\"deviceId\":\"" SCOPE_ID "\",\"version\":\"v1.0\",\"content_hash\":\"" DIGEST "\",\"epoch\":2,\"accepted\":false,\"request_id\":\"" WITHDRAW_REQ "\",\"decidedAt\":\"2026-12-03T00:00:00Z\"}";
static const char receipt[] = "{\"scope\":{\"mode\":\"native_exam\",\"version\":\"6.3.0\",\"device_id\":\"" SCOPE_ID "\",\"launch_id\":\"" LAUNCH_ID "\"},\"batch_id\":\"" BATCH_ID "\",\"accepted_event_ids\":[\"" EVENT_ID "\"]}";

static int calls, decisions, batches, views, failures;
static BOOL allowed=TRUE, foreignNotice=FALSE, reentrantCloseRejected=FALSE;
static BOOL withdrawDuringCheck=FALSE, reentrantWithdrawUnconfirmed=FALSE;
static CX_OWNED_EXAM_CONSENT *windowConsent;
static enum { ENROLL, STATUS, REVIEW, DECIDE, POLICY, BATCH } endpoint;
static const char *response;
static DWORD statusCode, offset;
#ifdef CX_OWNED_LAUNCHER_WIRE_FIXTURE
static BOOL launcherWire,launcherAccepted,launcherLoseReceipt,launcherBadDecision,launcherMismatch;
static int launcherPolicies;
static char launcherFirstPacket[1024],launcherPreviousPacket[1024],launcherReply[512];

static BOOL launcher_decision(const char *body) {
    JT fields[16]; char id[37],expect[16];
    BOOL accept=strstr(body,"\"action\":\"accept\"")!=NULL;
    BOOL withdraw=strstr(body,"\"action\":\"withdraw\"")!=NULL;
    if (accept==withdraw || launcherAccepted==accept || !strstr(body,"\"content_hash\":\"" DIGEST "\"") ||
        jparse(body,(int)strlen(body),fields,ARRAYSIZE(fields))<=0 || fields[0].count!=10 ||
        !xco_ascii(body,fields,"request_id",id,ARRAYSIZE(id)) || strlen(id)!=36) return FALSE;
    wsprintfA(expect,"\"epoch\":%u",accept?0:1);
    if (!strstr(body,expect)) return FALSE;
    ++decisions;launcherAccepted=accept;
    wsprintfA(launcherReply,"{\"deviceId\":\"" SCOPE_ID "\",\"version\":\"v1.0\",\"content_hash\":\"" DIGEST
        "\",\"epoch\":%u,\"accepted\":%s,\"request_id\":\"%s\",\"decidedAt\":\"2026-12-03T00:00:00Z\"}",
        accept?1:2,accept?"true":"false",accept&&launcherBadDecision?ACCEPT_REQ:id);
    response=launcherReply;
    return TRUE;
}

static BOOL launcher_batch(const char *body) {
    JT fields[32]; int entries,n;
    WCHAR checked[37]; FILETIME observed;
    char device[37],launch[37],batch[37],event[37];
    if (!launcherAccepted || jparse(body,(int)strlen(body),fields,ARRAYSIZE(fields))<=0 || fields[0].count!=12 ||
        !cx_exam_field(body,fields,0,"mode","native_exam") || !cx_exam_field(body,fields,0,"version","6.3.0") ||
        !xco_ascii(body,fields,"device_id",device,ARRAYSIZE(device)) || strcmp(device,SCOPE_ID) ||
        !xco_uuid(body,fields,"launch_id",checked) || !xco_ascii(body,fields,"launch_id",launch,ARRAYSIZE(launch)) ||
        !xco_uuid(body,fields,"batch_id",checked) || !xco_ascii(body,fields,"batch_id",batch,ARRAYSIZE(batch)) ||
        (entries=jkey(body,fields,0,"entries"))<0 || fields[entries].type!='[' || fields[entries].count!=1 ||
        fields[entries+1].type!='{' || fields[entries+1].count!=10 ||
        !jwstr(body,fields,jkey(body,fields,entries+1,"event_id"),checked,ARRAYSIZE(checked)) ||
        !cx_exam_uuid(checked,event) ||
        (n=jkey(body,fields,entries+1,"event_seq"))<0 || fields[n].type!='p' || !jeq(body,fields,n,"1") ||
        (n=jkey(body,fields,entries+1,"time"))<0 || !jwstr(body,fields,n,checked,ARRAYSIZE(checked)) ||
        !cx_grant_time(checked,&observed) ||
        !cx_exam_field(body,fields,entries+1,"event","sync.success") ||
        !cx_exam_field(body,fields,entries+1,"level","info")) return FALSE;
    ++batches;
    if (!launcherFirstPacket[0]) {
        strcpy(launcherFirstPacket,body);
        if (launcherLoseReceipt) {response="{}";return TRUE;}
    } else if (strcmp(launcherFirstPacket,body)) launcherMismatch=TRUE;
    wsprintfA(launcherReply,"{\"scope\":{\"mode\":\"native_exam\",\"version\":\"6.3.0\",\"device_id\":\"%s\","
        "\"launch_id\":\"%s\"},\"batch_id\":\"%s\",\"accepted_event_ids\":[\"%s\"]}",device,launch,batch,event);
    response=launcherReply;
    return TRUE;
}
#endif
static void check(BOOL ok,const char *name) {
    printf("%s %s\n",ok?"PASS":"FAIL",name);
    if (!ok) ++failures;
}

static HINTERNET WINAPI open_http(LPCWSTR agent,DWORD mode,LPCWSTR proxy,LPCWSTR bypass,DWORD flags) {
    (void)agent;(void)proxy;(void)bypass;(void)flags;
    return mode==WINHTTP_ACCESS_TYPE_NO_PROXY?(HINTERNET)1:NULL;
}
static HINTERNET WINAPI connect_http(HINTERNET open,LPCWSTR host,INTERNET_PORT port,DWORD reserved) {
    (void)open;(void)reserved;
#ifdef CX_OWNED_LAUNCHER_WIRE_FIXTURE
    if (launcherWire) return !lstrcmpW(host,L"127.0.0.1")&&port==18443?(HINTERNET)2:NULL;
#endif
    return !lstrcmpW(host,L"owned.fixture.test")&&port==443?(HINTERNET)2:NULL;
}
static HINTERNET WINAPI request_http(HINTERNET conn,LPCWSTR method,LPCWSTR path,LPCWSTR ver,LPCWSTR ref,LPCWSTR *types,DWORD flags) {
    (void)conn;(void)ver;(void)ref;(void)types;
    ++calls;
    if (flags!=WINHTTP_FLAG_SECURE) return NULL;
    if (!lstrcmpW(method,L"POST")&&!lstrcmpW(path,L"/api/agreements/devices")) endpoint=ENROLL;
    else if (!lstrcmpW(method,L"GET")&&!lstrcmpW(path,L"/api/agreements/decisions")) endpoint=STATUS;
    else if (!lstrcmpW(method,L"GET")&&!lstrcmpW(path,L"/api/agreements/current?version=v1.0")) endpoint=REVIEW;
    else if (!lstrcmpW(method,L"POST")&&!lstrcmpW(path,L"/api/agreements/decisions")) endpoint=DECIDE;
    else if (!lstrcmpW(method,L"GET")&&!lstrcmpW(path,L"/api/extension-logs/receipt-policy?mode=native_exam")) endpoint=POLICY;
    else if (!lstrcmpW(method,L"POST")&&!lstrcmpW(path,L"/api/extension-logs/batches")) endpoint=BATCH;
    else return NULL;
    return (HINTERNET)3;
}
static BOOL WINAPI timeouts_http(HINTERNET h,int a,int b,int c,int d) {
    (void)h;(void)a;(void)b;(void)c;(void)d;return TRUE;
}
static BOOL WINAPI options_http(HINTERNET h,DWORD opt,LPVOID value,DWORD length) {
    (void)h;
    return opt==WINHTTP_OPTION_DISABLE_FEATURE&&length==sizeof(DWORD)&&
        *(DWORD*)value==(WINHTTP_DISABLE_COOKIES|WINHTTP_DISABLE_REDIRECTS|WINHTTP_DISABLE_AUTHENTICATION);
}
static BOOL WINAPI headers_http(HINTERNET h,LPCWSTR value,DWORD length,DWORD flags) {
    (void)h;(void)length;(void)flags;
    if (wcsstr(value,L"Cookie:")) return FALSE;
    if (endpoint==ENROLL) return !wcsstr(value,L"Authorization:")&&!wcsstr(value,L"X-Script-Identity:")&&!wcsstr(value,L"X-Agreement-Device:");
    return wcsstr(value,L"Authorization: Bearer sr_synthetic_scope_1234567890\r\n")&&
        wcsstr(value,L"X-Script-Identity: 1111111111111111111111111111111111111111111111111111111111111111\r\n")&&
        wcsstr(value,L"X-Agreement-Device: agd_0123456789abcdefghijklmnopqrstuvwxyzABCDEFG\r\n");
}
static BOOL WINAPI send_http(HINTERNET h,LPCWSTR headers,DWORD hl,LPVOID payload,DWORD len,DWORD total,DWORD_PTR ctx) {
    char body[1024];
    (void)h;(void)headers;(void)hl;(void)ctx;
    statusCode=200;offset=0;
    if (len>=sizeof(body)||len!=total||((endpoint==DECIDE||endpoint==BATCH)?!payload||!len:payload||len)) return FALSE;
    if (len) memcpy(body,payload,len);
    body[len]=0;
    switch(endpoint){
    case ENROLL: statusCode=201;response=enrollment;break;
    case STATUS: response=foreignNotice?unapproved:state;break;
    case REVIEW: response=reviewedNotice;break;
    case DECIDE:
#ifdef CX_OWNED_LAUNCHER_WIRE_FIXTURE
        if (launcherWire) return launcher_decision(body);
#endif
        if (!strstr(body,"\"content_hash\":\"" DIGEST "\"")) return FALSE;
        if (strstr(body,"\"action\":\"accept\"")&&strstr(body,"\"epoch\":0")&&strstr(body,ACCEPT_REQ)) response=acceptance;
        else if (strstr(body,"\"action\":\"withdraw\"")&&strstr(body,"\"epoch\":1")&&strstr(body,WITHDRAW_REQ)) response=withdrawal;
        else return FALSE;
        ++decisions;break;
    case POLICY:
#ifdef CX_OWNED_LAUNCHER_WIRE_FIXTURE
        if (launcherWire) ++launcherPolicies;
#endif
        response="{\"enabled\":true,\"transport\":\"receipt-v1\"}";break;
    case BATCH:
#ifdef CX_OWNED_LAUNCHER_WIRE_FIXTURE
        if (launcherWire) return launcher_batch(body);
#endif
        if (!strstr(body,"\"device_id\":\"" SCOPE_ID "\"")||!strstr(body,"\"event\":\"sync.success\"")||
            !strstr(body,EVENT_ID)||strstr(body,"browser_id")) return FALSE;
        response=receipt;++batches;break;
    }
    return TRUE;
}
static BOOL WINAPI receive_http(HINTERNET h,LPVOID reserved){(void)h;(void)reserved;return TRUE;}
static BOOL WINAPI query_http(HINTERNET h,DWORD flags,LPCWSTR name,LPVOID result,LPDWORD size,LPDWORD index){
    (void)h;(void)flags;(void)name;(void)size;(void)index;*(DWORD*)result=statusCode;return TRUE;
}
static BOOL WINAPI read_http(HINTERNET h,LPVOID buf,DWORD limit,LPDWORD got){
    DWORD left=(DWORD)strlen(response)-offset;(void)h;*got=limit<left?limit:left;
    memcpy(buf,response+offset,*got);offset+=*got;return TRUE;
}
static BOOL WINAPI close_http(HINTERNET h){(void)h;return TRUE;}
static BOOL current_scope(void *ctx,const CX_OWNED_RUN_GRANT *g) {
    (void)ctx;
    if (withdrawDuringCheck) {
        withdrawDuringCheck=FALSE;
        reentrantWithdrawUnconfirmed=!cx_owned_exam_consent_withdraw(windowConsent,g,L"66000000-0000-4000-8000-000000000006");
    }
    return g && allowed && !lstrcmpW(g->service,origin);
}
static BOOL display_scope(void *ctx,const char *version,const WCHAR *body) {
    if (ctx) {
        const CX_OWNED_RUN_GRANT *grant=ctx;
        cx_owned_exam_consent_close(windowConsent);
        reentrantCloseRejected=!cx_owned_exam_consent_destroy(&windowConsent) &&
            !cx_owned_exam_consent_accept(windowConsent,grant,L"55000000-0000-4000-8000-000000000005");
    }
    ++views;
    return !strcmp(version,"v1.0") && body && lstrlenW(body)>80;
}
/* The exact WinHTTP-stubbed, approved document is now shown in real
   user32 controls. A button click alone is not a server decision. */
static void actual_review_dialog(const CX_OWNED_RUN_GRANT *g,const CX_OWNED_EXAM_READY *e) {
    CX_OWNED_EXAM_CONSENT *c;
    VIEW_CHECK ui={0};HANDLE worker;
    int before=decisions,writes=batches;
    BOOL reviewed;
    c=cx_owned_exam_consent_new();
    ui.action=ACT_ACCEPT;
    worker=CreateThread(NULL,0,exercise_dialog,&ui,0,NULL);
    if (!c || !worker) {
        if (worker) {WaitForSingleObject(worker,INFINITE);CloseHandle(worker);}
        check(FALSE,"owned actual dialog test initialized");
        goto done;
    }
    reviewed=cx_owned_exam_consent_review_dialog(c,origin,g,current_scope,NULL,NULL);
    WaitForSingleObject(worker,INFINITE);CloseHandle(worker);
    check(reviewed && ui.sawText && ui.sawButtons && ui.cancelDefault && ui.refusesBareAccept && ui.offscreen && ui.queued &&
        decisions==before && !cx_owned_exam_consent_report_ready(c,g,e) && batches==writes,
        "actual owned dialog confirmation is review intent only: no decision or event");
    check(cx_owned_exam_consent_accept(c,g,L"55000000-0000-4000-8000-000000000005") &&
        decisions==before+1 && batches==writes,
        "separate explicit confirmation gets exact server decision, without any implicit upload");
    check(cx_owned_exam_consent_withdraw(c,g,L"66000000-0000-4000-8000-000000000006") &&
        decisions==before+2 && !cx_owned_exam_consent_report_ready(c,g,e) && batches==writes,
        "actual dialog flow owner withdraws and does not send a diagnostic sample");
done:
    check(cx_owned_exam_consent_destroy(&c),"owned actual dialog scope destroyed");
}

int wmain(void) {
    static CX_OWNED_RUN_GRANT g;
    CX_OWNED_EXAM_CONSENT *c;
    CX_OWNED_EXAM_READY e={0};
    int seen;
    check(xco_approved_v1(NULL,"v1.0",CX_EXAM_AUX_DEVICE_HASH) &&
        !xco_approved_v1(NULL,"custom",CX_EXAM_AUX_DEVICE_HASH) &&
        xco_approved_v1(NULL,"v1.0",CX_EXAM_STACK_HASH) &&
        !xco_approved_v1(NULL,"v1.0",CX_BROWSER_STACK_HASH) &&
        !xco_approved_v1(NULL,"custom",CX_EXAM_STACK_HASH) &&
        xco_approved_v1(NULL,"v1.0",CX_EXAM_IMAGE_HASH) &&
        !xco_approved_v1(NULL,"v1.0",CX_BROWSER_IMAGE_HASH) &&
        !xco_approved_v1(NULL,"custom",CX_EXAM_IMAGE_HASH), "image and stack notices are pinned to the exam scope");
    check(xco_approved_v1(NULL,"v1.2-retention","5375c27baf3a133e59e9f00e2b636dfb4474d8e258106fb1e67f3db7c2e26567") &&
        !xco_approved_v1(NULL,"v1.2-retention",DIGEST), "configurable retention requires its own exact notice");
    check(xco_approved_v1(NULL,"v1.3-extension","2fea41dd85cd09aa84eb89a163a13c48b37eade993ecff7bcedfb11379fcdf94") &&
        !xco_approved_v1(NULL,"v1.3-extension","5375c27baf3a133e59e9f00e2b636dfb4474d8e258106fb1e67f3db7c2e26567") &&
        !xco_approved_v1(NULL,"v1.2-retention","2fea41dd85cd09aa84eb89a163a13c48b37eade993ecff7bcedfb11379fcdf94") &&
        !xco_approved_v1(NULL,"v1.3","2fea41dd85cd09aa84eb89a163a13c48b37eade993ecff7bcedfb11379fcdf94"), "extension terms require the exact version and digest");
    check(xco_approved_v1(NULL,"v1.0",DIGEST) &&
        xco_approved_v1(NULL,"v1.0","93a4c6d73427092e5b2f0154549bf40b70dfcae81f65a41128e3abdc9739b1c2") &&
        !xco_approved_v1(NULL,"v1.0","2fea41dd85cd09aa84eb89a163a13c48b37eade993ecff7bcedfb11379fcdf94") &&
        !xco_approved_v1(NULL,"v1.3-extension","93a4c6d73427092e5b2f0154549bf40b70dfcae81f65a41128e3abdc9739b1c2") &&
        !xco_approved_v1(NULL,"v1.0","93a4c6d73427092e5b2f0154549bf40b70dfcae81f65a41128e3abdc9739b1c3"), "only the two reviewed v1.0 digests qualify");
    if (!cx_load_http()||!cx_grant_capture(&g,origin,token,identity,L"2099-01-01T00:00:00Z")) return 2;
    g_http.open=open_http;g_http.connect=connect_http;g_http.openRequest=request_http;
    g_http.setTimeouts=timeouts_http;g_http.setOption=options_http;g_http.addHeaders=headers_http;
    g_http.send=send_http;g_http.receive=receive_http;g_http.query=query_http;g_http.read=read_http;g_http.close=close_http;
    c=cx_owned_exam_consent_new();
    if (!c) return 2;
    foreignNotice=TRUE;
    check(!cx_owned_exam_consent_review(c,origin,&g,current_scope,display_scope,NULL)&&calls==2&&views==0&&decisions==0,
        "unapproved current notice refused before display or decision");
    check(cx_owned_exam_consent_destroy(&c)&&!c,"closed scope releases its private state");
    c=cx_owned_exam_consent_new(); if (!c) return 2;
    foreignNotice=FALSE;seen=calls;
    check(cx_owned_exam_consent_review(c,origin,&g,current_scope,display_scope,NULL)&&calls==seen+3&&views==1&&decisions==0,
        "canonical HTTPS enrollment, own epoch zero and exact approved document review");
    e.device=L"77000000-0000-4000-8000-000000000077";e.launch=L"22000000-0000-4000-8000-000000000002";
    e.batch=L"33000000-0000-4000-8000-000000000003"; e.event=L"44000000-0000-4000-8000-000000000004";
    GetSystemTimeAsFileTime(&e.observed);
    seen=calls;
    check(!cx_owned_exam_consent_report_ready(c,&g,&e)&&calls==seen,"review without explicit decision cannot send");
    allowed=FALSE;
    check(!cx_owned_exam_consent_accept(c,&g,L"55000000-0000-4000-8000-000000000005")&&calls==seen,
        "caller reports current grant absent: no write");
    allowed=TRUE;
    check(cx_owned_exam_consent_accept(c,&g,L"55000000-0000-4000-8000-000000000005")&&decisions==1,
        "only an explicit exact decision acknowledgement enables the sender");
    check(cx_owned_exam_consent_report_ready(c,&g,&e)&&batches==1,"ready event is bound to independently enrolled installation");
    check(cx_owned_exam_consent_withdraw(c,&g,L"66000000-0000-4000-8000-000000000006")&&decisions==2,
        "matching withdrawal removes the local permission");
    seen=calls;
    check(!cx_owned_exam_consent_report_ready(c,&g,&e)&&calls==seen&&batches==1,"post-withdrawal never transmits");
    check(cx_owned_exam_consent_destroy(&c)&&!c,"release isolated consent state");
    windowConsent=cx_owned_exam_consent_new(); if (!windowConsent) return 2;
    check(!cx_owned_exam_consent_review(windowConsent,origin,&g,current_scope,display_scope,&g) &&
        windowConsent && reentrantCloseRejected && decisions==2 &&
        cx_owned_exam_consent_destroy(&windowConsent) && !windowConsent,
        "close during review cannot accept or free in-flight state; owner may destroy after return");
    windowConsent=cx_owned_exam_consent_new(); if (!windowConsent) return 2;
    check(cx_owned_exam_consent_review(windowConsent,origin,&g,current_scope,display_scope,NULL) &&
        cx_owned_exam_consent_accept(windowConsent,&g,L"55000000-0000-4000-8000-000000000005"),
        "a separate scope can be explicitly enabled for the nested-withdrawal regression");
    seen=calls; withdrawDuringCheck=TRUE;
    check(!cx_owned_exam_consent_report_ready(windowConsent,&g,&e) && reentrantWithdrawUnconfirmed &&
        !cx_owned_exam_consent_report_ready(windowConsent,&g,&e) && calls==seen && batches==1,
        "withdrawal inside the current-grant callback stops locally even while busy; no HTTP");
    check(cx_owned_exam_consent_destroy(&windowConsent)&&!windowConsent,"free scope after nested withdrawal");
    actual_review_dialog(&g,&e);
    puts(failures?"OWNED CONSENT PRODUCT FAIL":"OWNED CONSENT PRODUCT PASS");
    return failures?1:0;
}
#endif
