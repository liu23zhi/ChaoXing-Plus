/* Exercise the normal GUI close branch with a real HWND and an isolated
   transport, without a target client, a real token, or any network traffic. */
#include "home-tests.c"
static const WCHAR endOrigin[] = L"https://owned.fixture.test";
static const WCHAR endPath[] = L"/api/script-command/a1/heartbeat";
static const WCHAR endToken[] = L"sr_synthetic_normal_exit_fixture";
static const WCHAR endIdentity[] = L"1111111111111111111111111111111111111111111111111111111111111111";
static const WCHAR expiry[] = L"2099-01-01T00:00:00Z";
static DWORD endRequests, wrongWire, status = 204;
static BOOL transport = TRUE, invalidClose;
static BOOL end_request(const WCHAR *base,const WCHAR *method,const WCHAR *path,const WCHAR *auth,
    const WCHAR *identity,const char *body,DWORD timeout,DWORD limit,CX_ADAPTER_REPLY *reply,WCHAR *err,DWORD cap) {
    (void)err; (void)cap;
    ++endRequests;
    if (lstrcmpW(base,endOrigin) || lstrcmpW(method,L"POST") ||
        lstrcmpW(path,L"/api/script-command/a1/end") || lstrcmpW(auth,L"Bearer sr_synthetic_normal_exit_fixture") ||
        lstrcmpW(identity,endIdentity) || body || timeout > 2000 || limit > 2048) ++wrongWire;
    ZeroMemory(reply,sizeof(*reply)); reply->status=status;
    return transport;
}
#define cx_adapter_request_identity end_request
#include "../script-lease.c"
#undef cx_adapter_request_identity
#ifdef CX_LEASE_FIXTURE_BASELINE
#define cx_script_lease_end(grant) (cx_script_lease_stop(), FALSE)
#endif

static BOOL start_fixture(const WCHAR *base,const WCHAR *path,const WCHAR *token,CX_OWNED_RUN_GRANT *grant) {
    return cx_grant_capture(grant,base,token,endIdentity,expiry) &&
        cx_script_lease_start(base,path,token,endIdentity,expiry,NULL,0);
}
static void CALLBACK close_fixture(HWND hwnd,UINT msg,UINT_PTR timer,DWORD tick) {
    HWND found=owned_window(HOME_CLASS);
    (void)hwnd; (void)msg; (void)tick;
    if (!found) return;
    KillTimer(NULL,timer);
    if (invalidClose) cx_script_lease_cancel();
    SendMessageW(found,WM_CLOSE,0,0);
}
static void test_window(BOOL invalid, BOOL visible) {
    DWORD before=endRequests;
    invalidClose=invalid;
    cx_options_init(&testOptions); testOptions.noDiskWrite=TRUE;
    cx_home_config_init(&shared); shared.examTestPage=TRUE;
    check(start_fixture(endOrigin,endPath,endToken,&shared.verifiedExam),"test window has an active grant");
    showWindows=visible;
    if (!SetTimer(NULL,0,20,close_fixture)) ExitProcess(5);
    check(cx_home_run(&testOptions,&shared,test_home_exam_noop,NULL,0),"test window closed normally");
    check(endRequests-before==(!invalid && visible ? 1u : 0u) && !cx_script_lease_active(), invalid ?
        "invalidated window close makes no release POST" : visible ?
        "visible normal window close sends exactly one end and clears local lease" :
        "hidden or noninteractive close falls back to local cleanup without POST");
}

void OwnedLeaseEndMain(void) {
    static CX_OWNED_RUN_GRANT a,b; DWORD before;
    static const WCHAR *badPaths[]={L"/heartbeat",L"/api/script-command/a1/heartbeat?next=end",
        L"/api/script-command/a%2fb/heartbeat",L"/api/script-command/a/b/heartbeat",L"/api/script-command/../heartbeat"};
    DWORD i;
    test_window(FALSE,TRUE); test_window(TRUE,TRUE); test_window(FALSE,FALSE);
    check(start_fixture(endOrigin,endPath,endToken,&a),"first lease activated");
    check(start_fixture(endOrigin,endPath,L"sr_synthetic_replacement_fixture",&b),"replacement lease activated");
    before=endRequests;
    check(!cx_script_lease_end(&a) && endRequests==before && cx_script_lease_active(),
        "stale owner cannot stop or revoke replacement lease");
    a=b; ZeroMemory(&a.expires,sizeof(a.expires));
    check(!cx_script_lease_end(&a) && endRequests==before && cx_script_lease_active(),
        "unmatched grant deadline cannot revoke or stop the current lease");
    cx_script_lease_stop();
    check(endRequests==before,"replacement and generic local cleanup never post end");
    for(i=0;i<ARRAYSIZE(badPaths);++i) {
        check(start_fixture(endOrigin,badPaths[i],endToken,&a),"legacy heartbeat accepted by existing monitor");
        check(!cx_script_lease_end(&a) && endRequests==before,"noncanonical heartbeat path never produces remote release");
        cx_script_lease_stop();
    }
    check(start_fixture(L"http://127.0.0.1:8080",endPath,endToken,&a),"HTTP compatibility fixture activated locally");
    check(!cx_script_lease_end(&a) && endRequests==before,"no release credentials sent over HTTP");
    cx_script_lease_stop();
    check(start_fixture(endOrigin,endPath,endToken,&a),"failure fixture activated");
    transport=FALSE;
    check(!cx_script_lease_end(&a) && !cx_script_lease_active() && endRequests==before+1 &&
        !cx_script_lease_end(&a) && endRequests==before+1,"network failure clears local lease without retry");
    transport=TRUE; status=200; before=endRequests;
    check(start_fixture(endOrigin,endPath,endToken,&a) && !cx_script_lease_end(&a) &&
        !cx_script_lease_active() && endRequests==before+1,"unexpected successful status is not a confirmed end");
    status=204; before=endRequests;
    check(start_fixture(endOrigin,endPath,endToken,&a) && cx_script_lease_end(&a) &&
        !cx_script_lease_active() && endRequests==before+1,"exact no-content acknowledgement confirms the release");
    check(wrongWire==0,"fixed same-origin bodyless HTTPS request with bounded timeout and matching session proof");
    {
        /* 弱网/闪退实测夹具：真实回环 UDP 监听 + 模拟 HTTPS 失败，验证 cx_script_lease_end 与
           cx_script_lease_end_emergency 均能无明文凭据地送达 CXEND1 数据报。 */
        WSADATA wsa;
        SOCKET rx = INVALID_SOCKET;
        struct sockaddr_in bindAddr, boundAddr;
        int boundLen = (int)sizeof(boundAddr), got;
        DWORD rcvTimeout = 1500;
        char buf[300];
        BOOL wsaOk = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
        if (wsaOk) {
            rx = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
            ZeroMemory(&bindAddr, sizeof(bindAddr));
            bindAddr.sin_family = AF_INET;
            bindAddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            bindAddr.sin_port = 0;
            if (rx != INVALID_SOCKET && bind(rx, (struct sockaddr *)&bindAddr, sizeof(bindAddr)) == 0
                && getsockname(rx, (struct sockaddr *)&boundAddr, &boundLen) == 0) {
                USHORT udpPort = ntohs(boundAddr.sin_port);
                (void)setsockopt(rx, SOL_SOCKET, SO_RCVTIMEO, (const char *)&rcvTimeout, sizeof(rcvTimeout));
                transport = FALSE;
                check(start_fixture(L"https://127.0.0.1", endPath, endToken, &a),
                    "weak-network UDP lease fixture activated");
                cx_script_lease_set_udp_end_port(udpPort);
                check(!cx_script_lease_end(&a) && !cx_script_lease_active(),
                    "weak-network HTTPS failure still clears local lease after UDP beacon");
                ZeroMemory(buf, sizeof(buf));
                got = recvfrom(rx, buf, (int)sizeof(buf) - 1, 0, NULL, NULL);
                check(got > 140 && got < 200
                    && CompareStringA(LOCALE_INVARIANT, 0, buf, 10, "CXEND1 a1 ", 10) == CSTR_EQUAL,
                    "real loopback UDP receives CXEND1 fast-release datagram even when weak-network HTTPS fails");
                /* 排空第二份冗余包 */
                (void)recvfrom(rx, buf, (int)sizeof(buf) - 1, 0, NULL, NULL);
                /* 再测崩溃兜底入口 cx_script_lease_end_emergency() */
                check(start_fixture(L"https://127.0.0.1", endPath, endToken, &a),
                    "emergency crash UDP lease fixture activated");
                cx_script_lease_set_udp_end_port(udpPort);
                cx_script_lease_end_emergency();
                ZeroMemory(buf, sizeof(buf));
                got = recvfrom(rx, buf, (int)sizeof(buf) - 1, 0, NULL, NULL);
                check(got > 140 && got < 200
                    && CompareStringA(LOCALE_INVARIANT, 0, buf, 10, "CXEND1 a1 ", 10) == CSTR_EQUAL,
                    "emergency crash handler delivers real loopback UDP CXEND1 datagram without blocking");
                cx_script_lease_stop();
                transport = TRUE;
            } else {
                check(FALSE, "loopback UDP receiver bound for weak-network release fixture");
            }
            if (rx != INVALID_SOCKET) closesocket(rx);
            WSACleanup();
        } else {
            check(FALSE, "WSAStartup succeeded for loopback UDP fixture");
        }
    }
    SecureZeroMemory(&a,sizeof(a)); SecureZeroMemory(&b,sizeof(b));
    output(failures ? "OWNED LEASE END FAIL\n" : "OWNED LEASE END PASS\n");
    ExitProcess(failures ? 1 : 0);
}
