/* Win32 fixture for the fixed native receipt path. Substitute HTTP I/O only:
   URL parsing, secure flags, headers, JSON, policy and receipt are real code.
   No TLS trust mutation, network traffic, launcher, or exam is involved. */
#include <stdio.h>
#include <wchar.h>
#include "../adapter-account.c"

#ifdef CX_EXAM_RECEIPT_BASELINE
typedef struct CX_OWNED_EXAM_READY {
    const WCHAR *platform, *proof, *consentedIdentity, *device, *launch, *batch, *event;
    FILETIME observed;
} CX_OWNED_EXAM_READY;
static BOOL report(const CX_OWNED_RUN_GRANT *g, const CX_OWNED_EXAM_READY *a) {
    return cx_adapter_report_owned_exam_ready(g, a->device, a->launch);
}
#else
#define report cx_adapter_report_owned_exam_ready
#endif

static const WCHAR provider[] = L"https://owned.fixture.test";
static const WCHAR identity[] = L"1111111111111111111111111111111111111111111111111111111111111111";
static const WCHAR token[] = L"sr_synthetic_receipt_1234567890";
static const WCHAR proof[] = L"agd_0123456789abcdefghijklmnopqrstuvwxyzABCDEFG";
static const WCHAR device[] = L"10000000-0000-4000-8000-000000000001";
static const WCHAR launch[] = L"20000000-0000-4000-8000-000000000002";
static const WCHAR batch[] = L"30000000-0000-4000-8000-000000000003";
static const WCHAR event[] = L"40000000-0000-4000-8000-000000000004";
static const char enabled[] = "{\"enabled\":true,\"transport\":\"receipt-v1\"}";
static const char exact[] = "{\"scope\":{\"version\":\"6.3.0\",\"mode\":\"native_exam\","
    "\"device_id\":\"10000000-0000-4000-8000-000000000001\",\"launch_id\":\"20000000-0000-4000-8000-000000000002\"},"
    "\"batch_id\":\"30000000-0000-4000-8000-000000000003\","
    "\"accepted_event_ids\":[\"40000000-0000-4000-8000-000000000004\"]}";
static const char foreign[] = "{\"scope\":{\"version\":\"6.3.0\",\"mode\":\"native_exam\","
    "\"device_id\":\"10000000-0000-4000-8000-000000000001\",\"launch_id\":\"20000000-0000-4000-8000-000000000002\"},"
    "\"batch_id\":\"30000000-0000-4000-8000-000000000003\","
    "\"accepted_event_ids\":[\"50000000-0000-4000-8000-000000000005\"]}";
enum { ACCEPT, DISABLED, OLD_POLICY, LOST, REVOKED, WRONG_ACK, DENIED, EMPTY_ACK };
static int scenario, requestCount, policyCount, batchCount, unexpected, failures;
static BOOL policy, dropped;
static DWORD status, offset;
static const char *reply;
static char expectedPacket[640], firstPacket[640];

static void check(BOOL condition, const char *name) {
    printf("%s %s\n", condition ? "PASS" : "FAIL", name);
    if (!condition) ++failures;
}

static HINTERNET WINAPI fake_open(LPCWSTR agent, DWORD access, LPCWSTR proxy, LPCWSTR bypass, DWORD flags) {
    (void)agent; (void)proxy; (void)bypass; (void)flags;
    if (access != WINHTTP_ACCESS_TYPE_NO_PROXY) ++unexpected;
    return (HINTERNET)1;
}
static const WCHAR *localReceiptHost;
static HINTERNET WINAPI fake_connect(HINTERNET session, LPCWSTR host, INTERNET_PORT port, DWORD reserved) {
    (void)session; (void)reserved;
    if (lstrcmpW(host, localReceiptHost ? localReceiptHost : L"owned.fixture.test")
        || port != (localReceiptHost ? 8060 : 443)) ++unexpected;
    return (HINTERNET)2;
}
static HINTERNET WINAPI fake_request(HINTERNET conn, LPCWSTR method, LPCWSTR path, LPCWSTR ver,
    LPCWSTR ref, LPCWSTR *types, DWORD flags) {
    (void)conn; (void)ver; (void)ref; (void)types;
    ++requestCount;
    if (flags != WINHTTP_FLAG_SECURE) ++unexpected;
    if (!lstrcmpW(method,L"GET") && !lstrcmpW(path,L"/api/extension-logs/receipt-policy?mode=native_exam")) policy = TRUE;
    else if (!lstrcmpW(method,L"POST") && !lstrcmpW(path,L"/api/extension-logs/batches")) policy = FALSE;
    else { ++unexpected; return NULL; }
    if (policy) ++policyCount; else ++batchCount;
    return (HINTERNET)3;
}
static BOOL WINAPI fake_timeouts(HINTERNET request, int a, int b, int c, int d) {
    (void)request; (void)a; (void)b; (void)c; (void)d; return TRUE;
}
static BOOL WINAPI fake_options(HINTERNET request, DWORD option, LPVOID value, DWORD length) {
    (void)request;
    if (length != sizeof(DWORD) || option != WINHTTP_OPTION_DISABLE_FEATURE ||
        *(const DWORD*)value != (WINHTTP_DISABLE_COOKIES|WINHTTP_DISABLE_REDIRECTS|WINHTTP_DISABLE_AUTHENTICATION))
        ++unexpected;
    return TRUE;
}
static BOOL WINAPI fake_headers(HINTERNET request, LPCWSTR h, DWORD len, DWORD flags) {
    static const WCHAR auth[] = L"Authorization: Bearer sr_synthetic_receipt_1234567890\r\n";
    (void)request; (void)len; (void)flags;
    if (!wcsstr(h,auth) || !wcsstr(h,L"X-Agreement-Device: agd_0123456789abcdefghijklmnopqrstuvwxyzABCDEFG\r\n") ||
        !wcsstr(h,L"X-Script-Identity: 1111111111111111111111111111111111111111111111111111111111111111\r\n") ||
        wcsstr(h,L"Cookie:")) ++unexpected;
    return TRUE;
}
static BOOL WINAPI fake_send(HINTERNET request,LPCWSTR headers,DWORD hLen,LPVOID payload,DWORD len,DWORD total,DWORD_PTR context) {
    (void)request; (void)headers; (void)hLen; (void)context;
    dropped = FALSE; status = 200; offset = 0;
    if (policy) {
        if (payload || len || total) ++unexpected;
        reply = (scenario == DISABLED || (scenario == REVOKED && policyCount > 1)) ?
            "{\"enabled\":false,\"transport\":\"receipt-v1\"}" : scenario == OLD_POLICY ?
            "{\"enabled\":true}" : enabled;
    } else {
        if (!payload || len != strlen(expectedPacket) || total != len || memcmp(payload,expectedPacket,len))
            ++unexpected;
        if (payload && len < sizeof(firstPacket)) {
            if (!firstPacket[0]) { memcpy(firstPacket,payload,len); firstPacket[len]=0; }
            else if (strlen(firstPacket) != len || memcmp(firstPacket,payload,len)) ++unexpected;
        }
        reply = scenario == WRONG_ACK ? foreign : scenario == EMPTY_ACK ? "" : exact;
        if (scenario == DENIED) status = 403;
        if (scenario == EMPTY_ACK) status = 204;
        if ((scenario == LOST || scenario == REVOKED) && batchCount == 1) dropped = TRUE;
    }
    return TRUE;
}
static BOOL WINAPI fake_receive(HINTERNET request,LPVOID reserved) { (void)request; (void)reserved; return !dropped; }
static BOOL WINAPI fake_query(HINTERNET request,DWORD selector,LPCWSTR name,LPVOID value,LPDWORD size,LPDWORD index) {
    (void)request; (void)selector; (void)name; (void)size; (void)index; *(DWORD*)value=status; return TRUE;
}
static BOOL WINAPI fake_read(HINTERNET request,LPVOID buffer,DWORD capacity,LPDWORD read) {
    DWORD available=(DWORD)strlen(reply)-offset;
    (void)request; *read=capacity<available?capacity:available;
    memcpy(buffer,reply+offset,*read); offset+=*read; return TRUE;
}
static BOOL WINAPI fake_close(HINTERNET handle) { (void)handle; return TRUE; }
static void reset(int mode) {
    scenario=mode; requestCount=policyCount=batchCount=unexpected=0; firstPacket[0]=0;
}
static void test(const CX_OWNED_RUN_GRANT *g,const CX_OWNED_EXAM_READY *a,int mode,
    BOOL expected,int queries,int writes,const char *name) {
    BOOL actual;
    reset(mode); actual=report(g,a);
    check(actual==expected && requestCount==queries+writes && policyCount==queries &&
        batchCount==writes && !unexpected,name);
}

#include "owned-exam-consent-fixtures.h"
#ifndef CX_EXAM_RECEIPT_BASELINE
#include "owned-script-ready-tests.inc"
#endif

int wmain(void) {
    CX_OWNED_RUN_GRANT g, invalid;
    CX_OWNED_EXAM_READY a = {provider,proof,identity,device,launch,batch,event,{0}}, bad;
    SYSTEMTIME t;
    if (!cx_load_http() || !cx_grant_capture(&g,provider,token,identity,L"2099-01-01T00:00:00Z")) return 2;
    GetSystemTimeAsFileTime(&a.observed);
    if (!FileTimeToSystemTime(&a.observed,&t)) return 2;
    snprintf(expectedPacket,sizeof(expectedPacket),
        "{\"mode\":\"native_exam\",\"version\":\"6.3.0\",\"device_id\":\"10000000-0000-4000-8000-000000000001\","
        "\"launch_id\":\"20000000-0000-4000-8000-000000000002\",\"batch_id\":\"30000000-0000-4000-8000-000000000003\","
        "\"entries\":[{\"event_id\":\"40000000-0000-4000-8000-000000000004\",\"event_seq\":1,\"time\":\"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ\","
        "\"event\":\"sync.success\",\"level\":\"info\"}]}",
        (unsigned)t.wYear,(unsigned)t.wMonth,(unsigned)t.wDay,(unsigned)t.wHour,(unsigned)t.wMinute,(unsigned)t.wSecond,(unsigned)t.wMilliseconds);
    g_http.open=fake_open; g_http.connect=fake_connect; g_http.openRequest=fake_request;
    g_http.setTimeouts=fake_timeouts; g_http.setOption=fake_options; g_http.addHeaders=fake_headers;
    g_http.send=fake_send; g_http.receive=fake_receive; g_http.query=fake_query; g_http.read=fake_read; g_http.close=fake_close;
    invalid=g; lstrcpyW(invalid.token,L"tk_fixture_ordinary_1234567890");
    test(&invalid,&a,ACCEPT,FALSE,0,0,"ordinary credential cannot send an exam receipt");
    bad=a; bad.proof=NULL;
    test(&g,&bad,ACCEPT,FALSE,0,0,"no explicit exam agreement proof means zero HTTP calls");
    bad=a; bad.consentedIdentity=L"2222222222222222222222222222222222222222222222222222222222222222";
    test(&g,&bad,ACCEPT,FALSE,0,0,"consent snapshot does not match current lease identity");
    bad=a; bad.platform=L"https://another.fixture.test";
    test(&g,&bad,ACCEPT,FALSE,0,0,"grant on another origin cannot receive the platform proof");
    invalid=g; lstrcpyW(invalid.service,L"http://owned.fixture.test"); bad=a; bad.platform=invalid.service;
    test(&invalid,&bad,ACCEPT,FALSE,0,0,"plaintext never receives credentials");
    invalid=g; ZeroMemory(&invalid.expires,sizeof(invalid.expires));
    test(&invalid,&a,ACCEPT,FALSE,0,0,"expired lease is not sent");
    bad=a; ZeroMemory(&bad.observed,sizeof(bad.observed));
    test(&g,&bad,ACCEPT,FALSE,0,0,"stale event is not sent");
    test(&g,&a,OLD_POLICY,FALSE,1,0,"boolean or old policy cannot authorize receipt upload");
    test(&g,&a,DISABLED,FALSE,1,0,"disabled policy cannot upload");
    test(&g,&a,ACCEPT,TRUE,1,1,"one fixed event accepts only its exact durable receipt");
    test(&g,&a,LOST,TRUE,2,2,"lost response rechecks policy and sends byte-identical batch once");
    test(&g,&a,REVOKED,FALSE,2,1,"withdrawn before retry means no second upload");
    test(&g,&a,DENIED,FALSE,1,1,"server consent denial is terminal");
    test(&g,&a,WRONG_ACK,FALSE,2,2,"another event receipt never acknowledges our event");
    test(&g,&a,EMPTY_ACK,FALSE,2,2,"empty success never acknowledges a durable event");
#ifndef CX_EXAM_RECEIPT_BASELINE
    xf_run(&g,&a);
    script_ready_tests(&g);
#endif
    SecureZeroMemory(&g,sizeof(g)); SecureZeroMemory(&invalid,sizeof(invalid));
    puts(failures ? "NATIVE EXAM RECEIPT FAIL" : "NATIVE EXAM RECEIPT PASS");
    return failures ? 1 : 0;
}
