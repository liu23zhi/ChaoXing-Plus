/* Only the WinHTTP boundary is substituted. No socket, real account,
   consent write, launcher, certificate change, or external process. */
#include <stdio.h>
#include <wchar.h>
/* Even an eligible D04 origin cannot use the proof-only route. */
#define CX_D04_PROVIDER_ORIGIN L"https://owned.fixture.test"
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

static const WCHAR *expectedMethod, *expectedPath, *expectedLocalHost;
static const char *expectedBody;
static BOOL expectedAuth, expectedProofOnly;
static INTERNET_PORT expectedLocalPort;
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
    if (expectedLocalPort ? (lstrcmpW(host,expectedLocalHost) || port!=expectedLocalPort)
                          : (lstrcmpW(host,L"owned.fixture.test") || port!=443)) ++issues;
    return (HINTERNET)2;
}
static HINTERNET WINAPI fake_request(HINTERNET h,LPCWSTR m,LPCWSTR p,LPCWSTR version,LPCWSTR ref,LPCWSTR *a,DWORD f) {
    (void)h;(void)version;(void)ref;(void)a;
    if (!expectedMethod || !expectedPath || lstrcmpW(m,expectedMethod) ||
        lstrcmpW(p,expectedPath) || f!=(expectedLocalPort ? 0 : WINHTTP_FLAG_SECURE)) ++issues;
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
    if (expectedLocalPort && !expectedProofOnly) {
        if (!auth || !wcsstr(auth,L"Authorization: Bearer tk_fixture\r\n") || run ||
            !scope || !wcsstr(scope,L"X-Agreement-Device: agd_0123456789abcdefghijklmnopqrstuvwxyzABCDEFG\r\n")) ++issues;
    } else if (expectedProofOnly) {
        if (auth || run || !scope || !wcsstr(scope,L"X-Agreement-Device: agd_0123456789abcdefghijklmnopqrstuvwxyzABCDEFG\r\n")) ++issues;
    } else if (expectedAuth) {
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
    expectedProofOnly=FALSE;expectedLocalPort=0;expectedLocalHost=NULL;
    responseCode=status;remaining=size;limit=8500;opened=sent=issues=0;
}
static void ordinary_device_agreements(void) {
    static const WCHAR bearer[] = L"Bearer tk_fixture";
    static const WCHAR device[] = L"12345678-1234-4234-8234-123456789abc";
    static const struct { const WCHAR *url, *host; INTERNET_PORT port; } loopback[] = {
        { L"http://127.0.0.1", L"127.0.0.1", 80 },
        { L"http://127.0.0.1:65535", L"127.0.0.1", 65535 },
        { L"http://[::1]", L"[::1]", 80 },
        { L"http://[::1]:8060", L"[::1]", 8060 }
    };
    static const WCHAR *invalidBase[] = {
        L"http://owned.fixture.test", L"http://2130706433", L"http://127.0.0.1:0080", L"http://127.0.0.1:65536",
        L"http://localhost", L"http://[::]", L"http://[2001:db8::1]", L"http://[fd00::1]", L"http://[::1]:0",
        L"http://[::1]:080", L"http://127.1", L"http://127.0.0.2", L"http://127.0.0.1.invalid",
        L"http://127.0.0.1@owned.fixture.test", L"http://owned.fixture.test@127.0.0.1", L"http://127.0.0.1:0",
        L"http://127.0.0.1:", L"http://127.0.0.1:65537", L"http://127.0.0.1:80:80", L"http://127.0.0.1:80x",
        L"http://127.0.0.1/prefix", L"http://127.0.0.1?query", L"http://127.0.0.1/#fragment",
        L"https://owned.fixture.test:65979", L"https://owned.fixture.test/a/../b", L"https://owned.fixture.test/%2fother",
        L"https://owned.fixture.test\\other", L"https://owned.fixture.test//other"
    };
    static const struct {
        const WCHAR *method, *path, *auth, *credential;
        const char *body;
    } denied[] = {
        {L"POST", L"api/agreements/devices", bearer, NULL, NULL},
        {L"POST", L"api/agreements/devices", NULL, proof, NULL},
        {L"POST", L"api/agreements/devices", NULL, NULL, "{}"},
        {L"GET", L"api/agreements/status", NULL, NULL, NULL},
        {L"GET", L"api/agreements/status", NULL, L"invalid", NULL},
        {L"GET", L"api/agreements/status", L"", proof, NULL},
        {L"GET", L"api/agreements/status", NULL, proof, "{}"},
        {L"GET", L"api/agreements/status\u00ad", NULL, proof, NULL},
        {L"GET", L"api/agreements/current?version=", NULL, proof, NULL},
        {L"GET", L"api/agreements/current?version=v1&extra=1", NULL, proof, NULL},
        {L"GET", L"api/agreements/current?version=v1%23other", NULL, proof, NULL},
        {L"POST", L"api/agreements/decisions", NULL, proof, NULL},
        {L"PUT", L"api/agreements/decisions", NULL, proof, decision},
        {L"POST", L"api/agreements/consents", NULL, proof, decision},
        {L"POST", L"api/extension-logs/batches", NULL, proof, "{}"},
        {L"GET", L"api/extension-logs/receipt-policy?mode=native_browser", NULL, proof, NULL},
        {L"POST", CX_D04_ADMISSION_PATH, NULL, proof, "{}"},
        {L"POST", CX_D04_STATUS_PREFIX L"40000000-0000-4000-8000-000000000004", NULL, proof, "{}"},
        {L"GET", L"api/user/device-quota", NULL, proof, NULL}
    };
    CX_ADAPTER_REPLY r = {0};
    DWORD i;
    expect_request(L"POST", L"/api/agreements/devices", NULL, FALSE, 201, 0);
    check(cx_adapter_agreement_request(origin, L"POST", L"api/agreements/devices", NULL, NULL, NULL, 2048, &r)
        && opened == 1 && sent == 1 && !issues && r.status == 201, "ordinary HTTPS enrollment sends no credentials");
    cx_adapter_reply_free(&r);
    expect_request(L"GET", L"/school/api/agreements/current?version=v1.3-extension", NULL, FALSE, 200, 1);
    expectedProofOnly = TRUE;
    check(cx_adapter_agreement_request(L"https://owned.fixture.test:443/school/", L"GET",
        L"api/agreements/current?version=v1.3-extension", NULL, proof, NULL, 2048, &r)
        && opened == 1 && sent == 1 && !issues && r.status == 200, "ordinary HTTPS notice preserves the service path and only sends the device proof");
    cx_adapter_reply_free(&r);
    for (i = 0; i < 2; ++i) {
        const char *body = i ? withdrawal : decision;
        expect_request(L"POST", L"/api/agreements/decisions", body, FALSE, 200, 0);
        expectedProofOnly = TRUE;
        check(cx_adapter_agreement_request(origin, L"POST", L"api/agreements/decisions", NULL, proof, body, 2048, &r)
            && opened == 1 && sent == 1 && !issues && r.status == 200, "ordinary HTTPS accept and withdraw use the device proof alone");
        cx_adapter_reply_free(&r);
    }
    {
        static const WCHAR *hosts[]={L"http://10.0.0.1",L"http://172.16.0.1:8060",L"http://172.31.255.254",
            L"http://192.168.0.1",L"http://127.0.0.1"};
        static const WCHAR *blocked[]={L"http://172.15.255.255",L"http://172.32.0.1",L"http://192.169.1.1",
            L"http://010.0.0.1",L"http://10.0.0.1.evil.invalid",L"http://10.0.0.1@127.0.0.1",L"http://10.0.0.1:65536"};
        for (i=0;i<ARRAYSIZE(hosts);++i) {
            check(cx_test_network(hosts[i])==(i==4?CX_LOOPBACK:CX_LAN),"only literal IPv4 private ranges qualify");
            cx_adapter_approve_lan(hosts[i]);
            check(cx_adapter_private_http(hosts[i]) && !cx_adapter_private_http(L"http://10.0.0.1:9999"),
                "confirmation is restricted to an exact endpoint");
        }
        cx_adapter_approve_lan(NULL);
        check(!cx_adapter_private_http(hosts[0]),"forgetting the site removes LAN approval");
        for (i=0;i<ARRAYSIZE(blocked);++i) {
            cx_adapter_approve_lan(blocked[i]);
            check(!cx_adapter_private_http(blocked[i]) && cx_test_network(blocked[i])==CX_PUBLIC,
                "a malformed or public authority cannot be approved");
        }
    }
    /* Use real WinHttpCrackUrl, but no actual port 80/65535 or non-local connection. */
    for (i = 0; i < ARRAYSIZE(loopback); ++i) {
        const WCHAR *base = loopback[i].url;
        expect_request(L"GET", L"/api/agreements/status", NULL, FALSE, 200, 0);
        expectedLocalHost = loopback[i].host;
        expectedLocalPort = loopback[i].port;
        expectedProofOnly = TRUE;
        check(cx_adapter_agreement_request(base, L"GET", L"api/agreements/status", NULL, proof, NULL, 2048, &r)
            && opened == 1 && sent == 1 && !issues && r.status == 200,
            "ordinary loopback status works with the device proof alone");
        cx_adapter_reply_free(&r);
        expect_request(L"GET", L"/api/agreements/status", NULL, FALSE, 200, 0);
        expectedLocalHost = loopback[i].host;
        expectedLocalPort = loopback[i].port;
        check(cx_adapter_agreement_request(base, L"GET", L"api/agreements/status", bearer, proof, NULL, 2048, &r)
            && opened == 1 && sent == 1 && !issues && r.status == 200,
            "ordinary local status uses the exact literal authority, selected port, token and proof");
        cx_adapter_reply_free(&r);
    }
    expect_request(NULL, NULL, NULL, FALSE, 0, 0);
    check(cx_d04_transport_allowed(origin, L"POST", CX_D04_ADMISSION_PATH, "{}"),
        "the D04 origin in this transport fixture is pinned");
    for (i = 0; i < ARRAYSIZE(invalidBase); ++i) {
        /* An unexpected open in one case must not poison every later case. */
        expect_request(NULL, NULL, NULL, FALSE, 0, 0);
        check(!cx_adapter_agreement_request(invalidBase[i], L"GET", L"api/agreements/status", NULL, proof, NULL, 2048, &r)
            && !opened && !r.body && !r.status, "ambiguous service, port or path rejected before opening WinHTTP");
        if (!wcsncmp(invalidBase[i], L"http://", 7)) {
            expect_request(NULL, NULL, NULL, FALSE, 0, 0);
            check(!cx_adapter_agreement_request(invalidBase[i], L"GET", L"api/agreements/status", bearer, proof, NULL, 2048, &r)
                && !cx_adapter_ordinary_device_probe(invalidBase[i], bearer, device, TRUE, &r)
                && !cx_adapter_ordinary_device_probe(invalidBase[i], bearer, device, FALSE, &r)
                && !opened && !sent && !r.body && !r.status, "nonliteral, remote or malformed HTTP never receives a token");
        }
    }
    for (i = 0; i < ARRAYSIZE(denied); ++i) {
        expect_request(NULL, NULL, NULL, FALSE, 0, 0);
        check(!cx_adapter_agreement_request(origin, denied[i].method, denied[i].path, denied[i].auth,
            denied[i].credential, denied[i].body, 2048, &r) && !opened && !r.body && !r.status,
            "unsupported method, route, credential or payload rejected before opening WinHTTP");
    }
    expect_request(NULL, NULL, NULL, FALSE, 0, 0);
    check(!cx_adapter_diagnostic_agreement_request(origin, L"GET", L"api/agreements/status", NULL, proof,
        NULL, 2048, &r, NULL) && !opened, "the synchronous diagnostic channel still requires an access token");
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
    ordinary_device_agreements();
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
        && !cx_adapter_exam_agreement_request(alternate.service,&alternate,CX_EXAM_AGREEMENT_STATUS,proof,NULL,NULL,&r)
        && !cx_adapter_exam_agreement_request(alternate.service,&alternate,CX_EXAM_AGREEMENT_DECISION,proof,NULL,decision,&r)
        && !opened && !sent,"no HTTP loopback exception for exam agreement operations");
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
