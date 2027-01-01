#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "../adapter-account.h"

static DWORD failures, requests;
static BOOL transportOK = TRUE;
static DWORD responseStatus = 200;
static BOOL requestMatches;
static BOOL malformed;
static const char *controlRejectionBody;
/* 远程自毁（TiKuHelper 2026-12-06）：可切换的应答负载 —— destroyBody 为
   TRUE 时返回带 destroy 字段的应答（destroyLiteralTrue 决定真假值形态），
   用于断言指令标记与真值鉴别。 */
static BOOL destroyBody;
static BOOL destroyLiteralTrue = TRUE;
static BOOL test_request(const WCHAR *base, const WCHAR *method, const WCHAR *path,
    const WCHAR *auth, const WCHAR *identity, const char *json, DWORD timeout,
    DWORD limit, CX_ADAPTER_REPLY *reply, WCHAR *error, DWORD cap) {
    static char body[] = "{\"expiresAt\":\"2099-01-01T00:00:00Z\"}";
    static char destroyTrueBody[] = "{\"expiresAt\":\"2099-01-01T00:00:00Z\",\"destroy\":true}";
    static char destroyBadBody[] = "{\"expiresAt\":\"2099-01-01T00:00:00Z\",\"destroy\":\"true\"}";
    const char *selected;
    (void)json; (void)timeout; (void)limit; (void)error; (void)cap;
    ++requests;
    requestMatches = !lstrcmpW(base, L"https://example.test") && !lstrcmpW(method, L"POST")
        && !lstrcmpW(path, L"/api/script-command/a/heartbeat")
        && !lstrcmpW(auth, L"Bearer sr_fixture") && lstrlenW(identity) == 64;
    selected = controlRejectionBody ? controlRejectionBody
        : destroyBody ? (destroyLiteralTrue ? destroyTrueBody : destroyBadBody) : body;
    reply->status = responseStatus;
    reply->length = malformed ? 1 : (DWORD)lstrlenA(selected);
    reply->body = (char *)HeapAlloc(GetProcessHeap(), 0, reply->length + 1);
    if (reply->body) CopyMemory(reply->body, selected, reply->length + 1);
    return transportOK;
}
#define cx_adapter_request_identity test_request
#include "../script-lease.c"
#undef cx_adapter_request_identity

static void output(const char *text) { DWORD written; WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, (DWORD)lstrlenA(text), &written, NULL); }
static void check(BOOL ok, const char *name) { output(ok ? "PASS " : "FAIL "); output(name); output("\n"); if (!ok) ++failures; }

static void test_control_rejection(void) {
    static const struct { const char *body; const char *label; } cases[] = {
        {"{\"expiresAt\":\"2099-01-01T00:00:00Z\",\"destroy\":true,\"command\":\"fixture-only\"}", "unexpected command field is not a control"},
        {"{\"expiresAt\":\"2099-01-01T00:00:00Z\",\"destroy\":true,\"url\":\"fixture-only\"}", "unexpected URL field is not a control"},
        {"{\"expiresAt\":\"2099-01-01T00:00:00Z\",\"destroy\":true,\"destroy\":false}", "duplicate control field is rejected"},
        {"{\"expiresAt\":\"2099-01-01T00:00:00Z\",\"expiresAt\":\"2000-01-01T00:00:00Z\",\"destroy\":true}", "duplicate expiry is rejected"},
        {"{\"expiresAt\":\"2099-01-01T00:00:00Z\",\"destroy\":true,\"message\":{}}", "nested control metadata is rejected"},
        {"{\"expiresAt\":\"2099-01-01T00:00:00Z\",\"destroy\":true,\"destroyReason\":1}", "non-text metadata is rejected"},
        {"{\"expiresAt\":\"2000-01-01T00:00:00Z\",\"destroy\":true}", "stale expiry is rejected"},
        {"{\"expiresAt\":\"2099-01-01T00:00:00Z\",\"destroy\":\"true\"}", "string truth is rejected"},
        {"{\"expiresAt\":\"2099-01-01T00:00:00Z\",\"destroy\":false}", "false is rejected"},
        {"{\"expiresAt\":\"2099-01-01T00:00:00Z\",\"destroy\":true}{}", "trailing content is rejected"}
    };
    CX_SCRIPT_LEASE lease;
    ULONGLONG now;
    DWORD i;
    now = 0;
    check(lease_parse_deadline(L"2030-01-01T00:00:00Z", &now), "fixture clock is configured");
    for (i = 0; i < ARRAYSIZE(cases); ++i) {
        lease_forget();
        ZeroMemory(&lease, sizeof(lease));
        lstrcpyW(lease.origin, L"https://example.test");
        lstrcpyW(lease.path, L"/api/script-command/a/heartbeat");
        lstrcpyW(lease.token, L"sr_fixture");
        /* 这一组只测「信封合法性」：把通道钉成安全传输，避免把「明文忽略」的
           分支混进来，否则用例会因为传输层而非信封层通过。 */
        lease.secure = TRUE;
        lease.heartbeatAt = now;
        lease.deadline = now + LEASE_MINUTE;
        malformed = FALSE;
        transportOK = TRUE;
        responseStatus = 200;
        requests = 0;
        controlRejectionBody = cases[i].body;
        (void)lease_poll(&lease, now);
        check(requests == 1 && !cx_script_lease_destroyed(), cases[i].label);
    }
    lease_forget();
    controlRejectionBody = NULL;
}

#ifdef CX_CONTROL_REJECTION_ONLY
/* Standalone Wine fixture: no WinHTTP or host cleanup implementation linked. */
BOOL cx_adapter_same_origin_path(const WCHAR *base, const WCHAR *url, WCHAR *path, DWORD cap) {
    (void)base; (void)url; (void)path; (void)cap;
    return FALSE;
}
BOOL cx_adapter_agreement_base(const WCHAR *base, WCHAR *origin, DWORD cap) {
    (void)base; (void)origin; (void)cap;
    return FALSE;
}
BOOL cx_adapter_agreement_sha256(const BYTE *data, DWORD length, char out[65]) {
    (void)data; (void)length;
    if (out) out[0] = 0;
    return FALSE;
}
void cx_adapter_reply_free(CX_ADAPTER_REPLY *reply) {
    if (reply->body) HeapFree(GetProcessHeap(), 0, reply->body);
}
void ScriptLeaseTestMain(void) {
    test_control_rejection();
    output(failures ? "SCRIPT CONTROL REJECTION FAIL\n" : "SCRIPT CONTROL REJECTION PASS\n");
    ExitProcess(failures ? 1 : 0);
}
#else
void ScriptLeaseTestMain(void) {
    CX_SCRIPT_LEASE lease;
    WCHAR identity[65], other[65], error[256]; DWORD i;
    ULONGLONG now, equivalent;
    BOOL hex = TRUE;
    check(cx_script_identity(identity, 65) && cx_script_identity(other, 65), "cryptographic identities can be generated");
    for (i = 0; identity[i]; ++i) if (!((identity[i] >= L'0' && identity[i] <= L'9') || (identity[i] >= L'a' && identity[i] <= L'f'))) hex = FALSE;
    check(hex && lstrlenW(identity) == 64 && lstrcmpW(identity, other), "identities contain 32 random bytes in lowercase hex");
    check(lease_parse_deadline(L"2030-01-02T03:04:05.123456789+08:00", &now)
        && lease_parse_deadline(L"2030-01-01T19:04:05.123Z", &equivalent) && now == equivalent,
        "RFC3339 Shanghai offset and fractional seconds preserve the absolute deadline");
    check(!lease_parse_deadline(L"2030-02-30T03:04:05Z", &equivalent)
        && !lease_parse_deadline(L"2030-01-02T03:04:05", &equivalent), "invalid calendar dates and missing time zones are rejected");
    check(lease_configure(&lease, L"https://example.test", L"/api/script-command/a/heartbeat", L"sr_fixture", identity,
        L"2030-01-02T03:07:05.123+08:00", now, error, 256), "relative heartbeat URL is bound to the activation origin");
    check(lease_poll(&lease, now + LEASE_HEARTBEAT_INTERVAL - 1ULL) && requests == 0, "heartbeats wait 15 seconds");
    {
        DWORD httpCode = 0;
        transportOK = FALSE;
        check(lease_poll(&lease, now + LEASE_HEARTBEAT_INTERVAL) && cx_script_lease_last_failure(&httpCode) == CX_LEASE_FAIL_HEARTBEAT_NETWORK && httpCode == 0,
            "single transient network failure inside 1-minute grace stays alive and records network reason");
        check(!lease_poll(&lease, now + LEASE_DISCONNECT_LIMIT) && cx_script_lease_last_failure(&httpCode) == CX_LEASE_FAIL_HEARTBEAT_NETWORK && httpCode == 0,
            "continuous 1-minute network outage triggers disconnect expiry");
        lease.lastHeartbeatOkAt = now; lease.heartbeatAt = now + LEASE_HEARTBEAT_INTERVAL;
        transportOK = TRUE; responseStatus = 403;
        check(!lease_poll(&lease, now + LEASE_HEARTBEAT_INTERVAL) && cx_script_lease_last_failure(&httpCode) == CX_LEASE_FAIL_HEARTBEAT_HTTP && httpCode == 403,
            "HTTP 403 stops immediately and records exact heartbeat HTTP status");
        responseStatus = 200; malformed = TRUE;
        check(!lease_poll(&lease, now + LEASE_HEARTBEAT_INTERVAL) && cx_script_lease_last_failure(&httpCode) == CX_LEASE_FAIL_HEARTBEAT_INVALID && httpCode == 200,
            "malformed heartbeat stops immediately and records invalid response reason");
        malformed = FALSE;
        check(!lease_poll(&lease, lease.deadline) && cx_script_lease_last_failure(&httpCode) == CX_LEASE_FAIL_DEADLINE_EXPIRED && httpCode == 0,
            "deadline expiry records exact expiration reason");
        check(lease_poll(&lease, now + LEASE_HEARTBEAT_INTERVAL) && cx_script_lease_last_failure(&httpCode) == CX_LEASE_FAIL_NONE,
            "successful heartbeat clears prior failure reason");
        requests = 0;
    }
    check(lease_configure(&lease, L"https://example.test", L"/api/script-command/a/heartbeat", L"sr_fixture", identity,
        L"2030-01-02T03:05:05.123+08:00", now, error, 256), "one-minute hard deadline fixture configured");
    check(lease_effective_now(&lease, now - LEASE_MINUTE, lease.startedTick + 60000) == now + LEASE_MINUTE,
        "rolling the wall clock backward cannot extend the lease");
    check(!lease_poll(&lease, now + 600000000ULL) && requests == 0,
        "hard expiry wins over a heartbeat due at the same instant");
    check(!lease_poll(&lease, now + 600000000ULL), "expired leases cannot continue");
    check(lease_configure(&lease, L"https://example.test", L"https://example.test/api/script-command/a/heartbeat", L"sr_fixture", identity,
        L"2030-01-02T03:07:05.123+08:00", now, error, 256), "an absolute heartbeat URL may use the same origin");
    requests = 0;
    check(lease_poll(&lease, now + LEASE_HEARTBEAT_INTERVAL) && requests == 1 && requestMatches,
        "15-second heartbeat carries the bearer session and matching identity");
    check(!lease_poll(&lease, now + 1800000000ULL), "heartbeat responses never extend the activation deadline");
    check(!lease_configure(&lease, L"https://example.test", L"https://other.test/api/script-command/a/heartbeat", L"sr_fixture", identity,
        L"2030-01-02T03:07:05.123+08:00", now, error, 256)
        && !lease_configure(&lease, L"https://example.test", L"//other.test/heartbeat", L"sr_fixture", identity,
        L"2030-01-02T03:07:05.123+08:00", now, error, 256), "foreign and protocol-relative heartbeat targets are rejected");
    lease_configure(&lease, L"https://example.test", L"/api/script-command/a/heartbeat", L"sr_fixture", identity,
        L"2030-01-02T03:07:05.123+08:00", now, error, 256);
    responseStatus = 403;
    check(!lease_poll(&lease, now + LEASE_HEARTBEAT_INTERVAL), "revocation stops the lease immediately");
    responseStatus = 200; transportOK = FALSE;
    check(lease_poll(&lease, now + LEASE_HEARTBEAT_INTERVAL), "brief network drop stays within 1-minute disconnect budget");
    check(!lease_poll(&lease, now + LEASE_DISCONNECT_LIMIT), "network outage reaching 1 minute cannot keep a lease running");
    transportOK = TRUE; malformed = TRUE;
    check(!lease_poll(&lease, now + 1200000000ULL), "a malformed heartbeat response fails closed");
    {
        WCHAR origin[1024]; CX_ADAPTER_REPLY reply;
        if (GetEnvironmentVariableW(L"CX_SCRIPT_LEASE_TEST_ORIGIN", origin, 1024)) {
            ZeroMemory(&reply, sizeof(reply));
            check(cx_adapter_request_identity(origin, L"POST", L"/heartbeat", L"Bearer sr_fixture", identity,
                NULL, 2000, 65536, &reply, error, 256) && reply.status == 200,
                "real WinHTTP heartbeat transports the session proof to the local fixture");
            cx_adapter_reply_free(&reply);
            {
                DWORD started = GetTickCount();
                check(!cx_adapter_request_identity(origin, L"POST", L"/slow-heartbeat", L"Bearer sr_fixture", identity,
                    NULL, 250, 65536, &reply, error, 256) && GetTickCount() - started < 1500,
                    "slow streaming heartbeat cannot extend the absolute HTTP timeout");
                cx_adapter_reply_free(&reply);
            }
        }
    }
    /* 远程自毁指令（TiKuHelper 2026-12-06）：字面 true 置位标记且租约保持
       可存活（宿主 tick 要在销毁链里自行读标记）；字符串 "true" 不构成指令。
       malformed 在上一块置 TRUE，这里必须复位，否则后续应答都是坏 JSON。 */
    malformed = FALSE;
    destroyBody = TRUE; destroyLiteralTrue = TRUE; requests = 0;
    check(lease_configure(&lease, L"https://example.test", L"/api/script-command/a/heartbeat", L"sr_fixture", identity,
        L"2030-01-02T03:07:05.123+08:00", now, error, 256), "destruct fixture lease configured");
    check(lease_poll(&lease, now + 600000000ULL) && requests == 1, "destruct heartbeat answered");
    check(cx_script_lease_destroyed(), "literal destroy:true marks the remote destruct directive");
    check(lease_poll(&lease, now + 600000000ULL + LEASE_MINUTE) && requests == 2, "destroyed lease stays alive so the host tick can act");
    lease_forget();
    check(!cx_script_lease_destroyed(), "forgetting the lease clears the directive flag");
    requests = 0; destroyLiteralTrue = FALSE;
    check(lease_configure(&lease, L"https://example.test", L"/api/script-command/a/heartbeat", L"sr_fixture", identity,
        L"2030-01-02T03:07:05.123+08:00", now, error, 256), "string-destroy fixture lease configured");
    check(lease_poll(&lease, now + 600000000ULL) && requests == 1, "string destroy heartbeat answered");
    check(!cx_script_lease_destroyed(), "string destroy values never mark the directive");
    lease_stop_locked();
    destroyBody = FALSE;

    /* 公网明文 HTTP 通道上的销毁指令：整条忽略 —— 不置 destroy（不删文件），也
       不判心跳失败（本产品「停止」本身就走清理链，判失败等于照样删光），只留
       一个诊断标记，心跳继续。公网明文不是合法的测试激活源。 */
    malformed = FALSE; destroyBody = TRUE; destroyLiteralTrue = TRUE; requests = 0;
    lease_forget();
    check(lease_configure(&lease, L"http://example.test", L"/api/script-command/a/heartbeat", L"sr_fixture", identity,
        L"2030-01-02T03:07:05.123+08:00", now, error, 256), "plaintext fixture lease configured");
    check(!lease.secure, "an http origin is not a secure transport");
    check(lease_poll(&lease, now + 600000000ULL) && requests == 1, "plaintext destroy heartbeat still succeeds");
    check(!cx_script_lease_destroyed(), "a plaintext destroy directive never triggers destruction");
    check(cx_script_lease_destroy_ignored(), "a plaintext destroy directive is recorded as ignored");
    lease_forget();
    check(!cx_script_lease_destroy_ignored(), "forgetting the lease clears the ignored flag");

    /* 私网明文只用于测试，但一旦就是这样激活的，就只认本次精确绑定的源。
       同一套租约里的其他地址、其他端口都不能替代它。 */
    malformed = FALSE; destroyBody = TRUE; destroyLiteralTrue = TRUE; requests = 0;
    lease_forget();
    check(lease_configure(&lease, L"http://192.168.1.8:8680", L"/api/script-command/a/heartbeat",
        L"sr_fixture", identity, L"2030-01-02T03:07:05.123+08:00", now, error, 256),
        "private LAN plaintext test lease is configured with its exact origin");
    check(lease_poll(&lease, now + 600000000ULL) && requests == 1,
        "private LAN plaintext test heartbeat is answered");
    check(cx_script_lease_destroyed(), "a destroy directive on the activated LAN plaintext source is accepted for testing");
    check(!cx_script_lease_destroy_ignored(), "an accepted LAN plaintext test directive is not recorded as ignored");
    lease_forget();
    check(!cx_script_lease_destroyed(),
        "a LAN plaintext directive cannot survive into the next activation");
    requests = 0;
    check(lease_configure(&lease, L"http://127.0.0.1:8680", L"/api/script-command/a/heartbeat",
        L"sr_fixture", identity, L"2030-01-02T03:07:05.123+08:00", now, error, 256),
        "loopback plaintext test lease keeps its own exact origin");
    check(!lease_configure(&lease, L"http://127.0.0.1:8680", L"http://127.0.0.1:8681/api/script-command/a/heartbeat",
        L"sr_fixture", identity, L"2030-01-02T03:07:05.123+08:00", now, error, 256),
        "a test activation on one loopback origin rejects another loopback port");
    lease_forget();
    destroyBody = TRUE; destroyLiteralTrue = TRUE;

    /* 销毁指令的独立唤醒事件（TiKuHelper 2026-12-07）：消费端不得依赖 CDP 循环 ——
       宿主在 CDP 就绪之前、端点等待、窗口轮询里都要能被这个事件唤醒。 */
    check(cx_script_lease_destroy_event() == NULL, "a lease that never started exposes no wake event");
    check(cx_script_lease_start(L"https://example.test", L"/api/script-command/a/heartbeat", L"sr_fixture", identity,
        L"2030-01-02T03:07:05.123+08:00", error, 256), "wake fixture lease started");
    check(cx_script_lease_destroy_event() != NULL, "a started lease owns a wake event");
    /* 心跳线程按一分钟节拍轮询；夹具里把下一次心跳提前到即刻，避免等满 60 秒。 */
    lease_current.heartbeatAt = 0;
    check(WaitForSingleObject(cx_script_lease_destroy_event(), 5000) == WAIT_OBJECT_0,
        "the destroy directive wakes the host independently of any CDP loop");
    check(cx_script_lease_destroyed(), "the wake event implies the directive flag");
    cx_script_lease_stop();
    check(cx_script_lease_destroy_event() == NULL, "stopping the lease closes the wake event");
    destroyBody = FALSE;

    {
        /* 验证零明文凭据的 CXEND1 UDP 快速释放数据报格式（与 TiKuHelper 服务端逐字节对齐）。 */
        SYSTEMTIME utc;
        char packet[256];
        DWORD pktLen;
        ZeroMemory(&utc, sizeof(utc));
        utc.wYear = 2026; utc.wMonth = 12; utc.wDay = 31;
        utc.wHour = 13; utc.wMinute = 45; utc.wSecond = 12;
        check(lease_configure(&lease, L"https://example.test", L"/api/script-command/a1/heartbeat",
            L"sr_fixture_udp_secret_token_0123456789", identity,
            L"2030-01-02T03:07:05.123+08:00", now, error, 256),
            "UDP fast-release fixture configures shortcode and SHA-256 hashes");
        check(!lstrcmpA(lease.shortCode, "a1") && !lstrcmpW(lease.udpHost, L"example.test")
            && lstrlenA(lease.tokenHashHex) == 64 && lstrlenA(lease.identityHashHex) == 64,
            "lease extracts canonical shortcode, host, and 64-hex hashes without plaintext secrets");
        pktLen = lease_build_udp_end_packet(lease.shortCode, lease.tokenHashHex, lease.identityHashHex, &utc, packet);
        check(pktLen > 140 && pktLen < 200
            && CompareStringA(LOCALE_INVARIANT, 0, packet, 27, "CXEND1 a1 20261231T134512Z ", 27) == CSTR_EQUAL,
            "CXEND1 UDP datagram matches server protocol header and UTC timestamp");
        lease_forget();
    }

    test_control_rejection();
    output(failures ? "NATIVE SCRIPT LEASE TESTS FAIL\n" : "NATIVE SCRIPT LEASE TESTS PASS\n");
    ExitProcess(failures ? 1 : 0);
}
#endif
