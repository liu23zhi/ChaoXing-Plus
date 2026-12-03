/* Only the WinHTTP boundary is substituted. No socket, real account,
   consent write, launcher, certificate change, or external process. */
#include <stdio.h>
#include <wchar.h>
#include "../adapter-account.c"

static const WCHAR origin[] = L"https://owned.fixture.test";
static const WCHAR proof[] = L"agd_0123456789abcdefghijklmnopqrstuvwxyzABCDEFG";
static const WCHAR identity[] = L"1111111111111111111111111111111111111111111111111111111111111111";
static const WCHAR token[] = L"sr_synthetic_receipt_123456789";
#define DECISION_PREFIX "{\"version\":\"v1.0\",\"content_hash\":\"" \
    "1234567890abcdef1234567890abcdef1234567890abcdef1234567890abcdef\","
static const char decision[] = DECISION_PREFIX
    "\"epoch\":0,\"request_id\":\"40000000-0000-4000-8000-000000000004\",\"action\":\"accept\"}";
static const char withdrawal[] = DECISION_PREFIX
    "\"epoch\":1,\"request_id\":\"40000000-0000-4000-8000-000000000005\",\"action\":\"withdraw\"}";
static const char duplicate[] = DECISION_PREFIX
    "\"epoch\":0,\"epoch\":1,\"request_id\":\"40000000-0000-4000-8000-000000000004\"}";
static const char badAction[] = DECISION_PREFIX
    "\"epoch\":0,\"request_id\":\"40000000-0000-4000-8000-000000000004\",\"action\":\"override\"}";
static const char badEpoch[] = DECISION_PREFIX
    "\"epoch\":9007199254740991,\"request_id\":\"40000000-0000-4000-8000-000000000004\",\"action\":\"accept\"}";

static const WCHAR *expectedMethod, *expectedPath;
static const char *expectedBody;
static BOOL expectedAuth;
static DWORD responseCode, remaining, limit;
static int opened, sent, issues, failures;

static void check(BOOL ok, const char *name) {
    printf("%s %s\n",ok ? "PASS" : "FAIL",name);
    if (!ok) ++failures;
}
static HINTERNET WINAPI fake_open(LPCWSTR a,DWORD access,LPCWSTR p,LPCWSTR b,DWORD f) {
    (void)a;(void)p;(void)b;(void)f;
    if (access!=WINHTTP_ACCESS_TYPE_NO_PROXY) ++issues;
    ++opened; return (HINTERNET)1;
}
static HINTERNET WINAPI fake_connect(HINTERNET h,LPCWSTR host,INTERNET_PORT port,DWORD r) {
    (void)h;(void)r;
    if (lstrcmpW(host,L"owned.fixture.test") || port!=443) ++issues;
    return (HINTERNET)2;
}
static HINTERNET WINAPI fake_request(HINTERNET h,LPCWSTR m,LPCWSTR p,LPCWSTR version,LPCWSTR ref,LPCWSTR *a,DWORD f) {
    (void)h;(void)version;(void)ref;(void)a;
    if (!expectedMethod || !expectedPath || lstrcmpW(m,expectedMethod) ||
        lstrcmpW(p,expectedPath) || f!=WINHTTP_FLAG_SECURE) ++issues;
    return (HINTERNET)3;
}
static BOOL WINAPI fake_timeouts(HINTERNET r,int a,int b,int c,int d) {
    (void)r;
    if (a<=0 || b<=0 || c<=0 || d<=0 || (DWORD)a>limit || (DWORD)b>limit ||
        (DWORD)c>limit || (DWORD)d>limit) ++issues;
    return TRUE;
}
static BOOL WINAPI fake_option(HINTERNET r,DWORD option,LPVOID v,DWORD n) {
    (void)r;
    if (option!=WINHTTP_OPTION_DISABLE_FEATURE || n!=sizeof(DWORD) ||
        *(DWORD*)v!=(WINHTTP_DISABLE_COOKIES|WINHTTP_DISABLE_REDIRECTS|WINHTTP_DISABLE_AUTHENTICATION)) ++issues;
    return TRUE;
}
static BOOL WINAPI fake_headers(HINTERNET r,LPCWSTR h,DWORD n,DWORD f) {
    const WCHAR *auth = wcsstr(h,L"Authorization:");
    const WCHAR *scope = wcsstr(h,L"X-Agreement-Device:");
    const WCHAR *run = wcsstr(h,L"X-Script-Identity:");
    (void)r;(void)n;(void)f;
    if (wcsstr(h,L"Cookie:") || wcsstr(h,L"X-Device-Id:")) ++issues;
    if (expectedAuth) {
        if (!auth || !wcsstr(auth,L"Authorization: Bearer sr_synthetic_receipt_123456789\r\n") ||
            !scope || !wcsstr(scope,L"X-Agreement-Device: agd_0123456789abcdefghijklmnopqrstuvwxyzABCDEFG\r\n") ||
            !run || !wcsstr(run,L"X-Script-Identity: 1111111111111111111111111111111111111111111111111111111111111111\r\n")) ++issues;
    } else if (auth || scope || run) ++issues;
    return TRUE;
}
static BOOL WINAPI fake_send(HINTERNET r,LPCWSTR h,DWORD n,LPVOID b,DWORD len,DWORD total,DWORD_PTR c) {
    (void)r;(void)h;(void)n;(void)c; ++sent;
    if (total!=len || (expectedBody ? (!b || strlen(expectedBody)!=len || memcmp(b,expectedBody,len))
        : b || len)) ++issues;
    return TRUE;
}
static BOOL WINAPI fake_receive(HINTERNET r,LPVOID a) { (void)r;(void)a; return TRUE; }
static BOOL WINAPI fake_query(HINTERNET r,DWORD q,LPCWSTR n,LPVOID out,LPDWORD size,LPDWORD index) {
    (void)r;(void)q;(void)n;(void)index;
    if (*size<sizeof(DWORD)) return FALSE;
    *(DWORD *)out=responseCode; *size=sizeof(DWORD); return TRUE;
}
static BOOL WINAPI fake_read(HINTERNET r,LPVOID out,DWORD cap,LPDWORD got) {
    (void)r; *got=remaining<cap ? remaining : cap;
    if (*got) memset(out,'x',*got);
    remaining-=*got; return TRUE;
}
static BOOL WINAPI fake_close(HINTERNET h) { (void)h;return TRUE; }
static void expect_request(const WCHAR *m,const WCHAR *p,const char *b,BOOL a,DWORD status,DWORD size) {
    expectedMethod=m;expectedPath=p;expectedBody=b;expectedAuth=a;
    responseCode=status;remaining=size;limit=8500;opened=sent=issues=0;
}
static FILETIME later(DWORD millis) {
    ULARGE_INTEGER t; FILETIME f;
    GetSystemTimeAsFileTime(&f);
    t.LowPart=f.dwLowDateTime;t.HighPart=f.dwHighDateTime;
    t.QuadPart+=(ULONGLONG)millis*10000;
    f.dwLowDateTime=t.LowPart;f.dwHighDateTime=t.HighPart;return f;
}
int wmain(void) {
    static CX_OWNED_RUN_GRANT g, alternate;
    CX_ADAPTER_REPLY r={0};
    if (!cx_load_http()) return 2;
    g_http.open=fake_open;g_http.connect=fake_connect;g_http.openRequest=fake_request;
    g_http.setTimeouts=fake_timeouts;g_http.setOption=fake_option;g_http.addHeaders=fake_headers;
    g_http.send=fake_send;g_http.receive=fake_receive;g_http.query=fake_query;g_http.read=fake_read;g_http.close=fake_close;
    lstrcpyW(g.service,origin);lstrcpyW(g.token,token);lstrcpyW(g.identity,identity);g.expires=later(60000);
    expect_request(L"POST",L"/api/agreements/devices",NULL,FALSE,201,1);
    check(cx_adapter_exam_agreement_request(origin,&g,CX_EXAM_AGREEMENT_ENROLL,NULL,NULL,NULL,&r)
        && opened==1 && sent==1 && !issues && r.status==201 && r.length==1,
        "enrollment pins valid scope and sends zero credentials");
    cx_adapter_reply_free(&r);
    expect_request(L"GET",L"/api/agreements/decisions",NULL,TRUE,200,0);
    check(cx_adapter_exam_agreement_request(origin,&g,CX_EXAM_AGREEMENT_STATUS,proof,NULL,NULL,&r)
        && opened==1 && sent==1 && !issues && r.status==200,"status preserves native identity and proof");
    cx_adapter_reply_free(&r);
    expect_request(L"GET",L"/api/agreements/current?version=v1.0",NULL,TRUE,200,0);
    check(cx_adapter_exam_agreement_request(origin,&g,CX_EXAM_AGREEMENT_NOTICE,proof,"v1.0",NULL,&r)
        && opened==1 && sent==1 && !issues && r.status==200,"notice uses only the pinned version query");
    cx_adapter_reply_free(&r);
    expect_request(L"POST",L"/api/agreements/decisions",decision,TRUE,409,0);
    check(cx_adapter_exam_agreement_request(origin,&g,CX_EXAM_AGREEMENT_DECISION,proof,NULL,decision,&r)
        && opened==1 && sent==1 && !issues && r.status==409,"decision conflict is handed back without retry");
    cx_adapter_reply_free(&r);
    expect_request(L"POST",L"/api/agreements/decisions",withdrawal,TRUE,200,0);
    check(cx_adapter_exam_agreement_request(origin,&g,CX_EXAM_AGREEMENT_DECISION,proof,NULL,withdrawal,&r)
        && opened==1 && sent==1 && !issues && r.status==200,"withdrawal sends the same fixed decision POST");
    cx_adapter_reply_free(&r);
    expect_request(NULL,NULL,NULL,FALSE,0,0);
    check(!cx_adapter_exam_agreement_request(L"https://unrelated.fixture.test",&g,CX_EXAM_AGREEMENT_STATUS,proof,NULL,NULL,&r)
        && !opened && !r.body,"grant cannot be sent to a different HTTPS origin");
    alternate=g; lstrcpyW(alternate.service,L"https://owned.fixture.test/api");
    check(!cx_adapter_exam_agreement_request(alternate.service,&alternate,CX_EXAM_AGREEMENT_STATUS,proof,NULL,NULL,&r)
        && !opened,"configuration and grant require an already canonical bare HTTPS origin");
    alternate=g; lstrcpyW(alternate.service,L"https://owned%2efixture.test");
    check(!cx_adapter_exam_agreement_request(alternate.service,&alternate,CX_EXAM_AGREEMENT_STATUS,proof,NULL,NULL,&r)
        && !opened,"escaped authority cannot be used as an HTTPS pin");
    alternate=g; lstrcpyW(alternate.service,L"http://127.0.0.1");
    check(!cx_adapter_exam_agreement_request(alternate.service,&alternate,CX_EXAM_AGREEMENT_ENROLL,NULL,NULL,NULL,&r)
        && !opened,"no HTTP loopback exception for agreement operations");
    alternate=g; alternate.identity[0]=L'G';
    check(!cx_adapter_exam_agreement_request(origin,&alternate,CX_EXAM_AGREEMENT_STATUS,proof,NULL,NULL,&r)
        && !opened,"invalid lease identity cannot be normalized or forwarded");
    alternate=g; alternate.expires=later(0);
    check(!cx_adapter_exam_agreement_request(origin,&alternate,CX_EXAM_AGREEMENT_ENROLL,NULL,NULL,NULL,&r)
        && !opened,"expired grant cannot enroll");
    check(!cx_adapter_exam_agreement_request(origin,&g,CX_EXAM_AGREEMENT_ENROLL,proof,NULL,NULL,&r)
        && !cx_adapter_exam_agreement_request(origin,&g,CX_EXAM_AGREEMENT_STATUS,NULL,NULL,NULL,&r)
        && !cx_adapter_exam_agreement_request(origin,&g,CX_EXAM_AGREEMENT_STATUS,L"bad-proof",NULL,NULL,&r)
        && !opened,"only enrollment lacks a valid dedicated proof");
    check(!cx_adapter_exam_agreement_request(origin,&g,CX_EXAM_AGREEMENT_NOTICE,proof,"v1&other=value",NULL,&r)
        && !cx_adapter_exam_agreement_request(origin,&g,CX_EXAM_AGREEMENT_STATUS,proof,"v1",NULL,&r)
        && !cx_adapter_exam_agreement_request(origin,&g,(CX_EXAM_AGREEMENT_ROUTE)99,proof,NULL,NULL,&r)
        && !opened,"no arbitrary routes or injected query parameters");
    check(!cx_adapter_exam_agreement_request(origin,&g,CX_EXAM_AGREEMENT_DECISION,proof,NULL,duplicate,&r)
        && !cx_adapter_exam_agreement_request(origin,&g,CX_EXAM_AGREEMENT_DECISION,proof,NULL,badAction,&r)
        && !cx_adapter_exam_agreement_request(origin,&g,CX_EXAM_AGREEMENT_DECISION,proof,NULL,badEpoch,&r)
        && !opened,"only exact allowlisted decision JSON can be sent");
    expect_request(L"GET",L"/api/agreements/decisions",NULL,TRUE,302,0);
    check(cx_adapter_exam_agreement_request(origin,&g,CX_EXAM_AGREEMENT_STATUS,proof,NULL,NULL,&r)
        && opened==1 && sent==1 && !issues && r.status==302,"redirect not followed");
    cx_adapter_reply_free(&r);
    expect_request(L"GET",L"/api/agreements/decisions",NULL,TRUE,200,16385);
    check(!cx_adapter_exam_agreement_request(origin,&g,CX_EXAM_AGREEMENT_STATUS,proof,NULL,NULL,&r)
        && opened==1 && sent==1 && !issues && r.status==0 && !r.body,"status response is bounded");
    expect_request(L"GET",L"/api/agreements/decisions",NULL,TRUE,200,0);
    g.expires=later(2000); limit=2000;
    check(cx_adapter_exam_agreement_request(origin,&g,CX_EXAM_AGREEMENT_STATUS,proof,NULL,NULL,&r)
        && opened==1 && sent==1 && !issues && r.status==200,"remaining lease time bounds the request");
    cx_adapter_reply_free(&r);
    return failures ? 1 : 0;
}
