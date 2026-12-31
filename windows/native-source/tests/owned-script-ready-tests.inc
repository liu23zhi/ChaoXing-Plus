/* Reuse the socket-free WinHTTP fixture. The script route has its own
   header, payload and policy contract, independent of device enrollment. */
enum {
    SR_OK, SR_CLOSED, SR_CHANGED, SR_STOP_AFTER_POLICY, SR_STOP_AFTER_POST,
    SR_OFF, SR_OLD_HASH, SR_EXTRA, SR_DUPLICATE, SR_WRONG_TYPE, SR_UNSIGNED,
    SR_REDIRECT, SR_POLICY_BUSY, SR_POST_BUSY, SR_LOST, SR_REVOKED, SR_STILL_BUSY,
    SR_REFUSED, SR_BODY, SR_WRONG_CODE, SR_PREVIOUS, SR_REPUBLISHED, SR_CURRENT_EXAM, SR_IMAGE_EXAM, SR_STACK_EXAM
};
static int srChecks;

static BOOL sr_current(void *context, const CX_OWNED_RUN_GRANT *grant) {
    if (context != grant) ++unexpected;
    ++srChecks;
    if (scenario == SR_CHANGED && srChecks == 2)
        ((CX_OWNED_RUN_GRANT *)context)->identity[0] = L'2';
    return scenario != SR_CLOSED && !(scenario == SR_STOP_AFTER_POLICY && srChecks >= 2)
        && !(scenario == SR_STOP_AFTER_POST && srChecks >= 3);
}

static HINTERNET WINAPI sr_request(HINTERNET conn, LPCWSTR method, LPCWSTR path, LPCWSTR ver,
    LPCWSTR ref, LPCWSTR *types, DWORD flags) {
    (void)conn;
    ++requestCount;
    if (flags != (localReceiptHost ? 0 : WINHTTP_FLAG_SECURE) || ver || ref || types || wcscmp(path, L"/api/extension-logs/script-ready")
        || srChecks != requestCount) ++unexpected;
    policy = !wcscmp(method, L"GET");
    if (policy) ++policyCount;
    else if (wcscmp(method, L"POST") || ++batchCount > policyCount) ++unexpected;
    return (HINTERNET)3;
}
static BOOL WINAPI sr_timeouts(HINTERNET request, int a, int b, int c, int d) {
    (void)request;
    if (a < 1 || a > 1200 || b != a || c != a || d != a) ++unexpected;
    return TRUE;
}
static BOOL WINAPI sr_headers(HINTERNET request, LPCWSTR h, DWORD len, DWORD flags) {
    static const WCHAR expected[] = L"Accept: application/json\r\nContent-Type: application/json; charset=utf-8\r\n"
        L"Authorization: Bearer sr_synthetic_receipt_1234567890\r\n"
        L"X-Script-Identity: 1111111111111111111111111111111111111111111111111111111111111111\r\n";
    (void)request; (void)len; (void)flags;
    if (wcscmp(h, expected)) ++unexpected;
    return TRUE;
}
static BOOL WINAPI sr_send(HINTERNET request, LPCWSTR headers, DWORD hLen, LPVOID body, DWORD len,
    DWORD total, DWORD_PTR context) {
    static const char stackPacket[] = "{\"version\":\"6.3.0\",\"content_hash\":\"" CX_EXAM_STACK_HASH "\"}";
    static const char imagePacket[] = "{\"version\":\"6.3.0\",\"content_hash\":\"" CX_EXAM_IMAGE_HASH "\"}";
    static const char scopedPacket[] = "{\"version\":\"6.3.0\",\"content_hash\":\"" CX_EXAM_NOTICE_HASH "\"}";
    static const char oldPacket[] = "{\"version\":\"6.3.0\",\"content_hash\":\"" CX_PREVIOUS_AUTO_DIAGNOSTIC_HASH "\"}";
    static const char packet[] = "{\"version\":\"6.3.0\",\"content_hash\":\"" CX_AUTO_DIAGNOSTIC_HASH "\"}";
    static const char allowed[] = "{\"enabled\":true,\"content_hash\":\"" CX_AUTO_DIAGNOSTIC_HASH "\"}";
    (void)request;
    if (headers || hLen || context || total != len) ++unexpected;
    dropped = FALSE;
    offset = 0;
    if (policy) {
        if (body || len) ++unexpected;
        status = 200;
        reply = allowed;
        if (scenario == SR_PREVIOUS || (scenario == SR_REPUBLISHED && policyCount > 1))
            reply = "{\"enabled\":true,\"content_hash\":\"" CX_PREVIOUS_AUTO_DIAGNOSTIC_HASH "\"}";
        if (scenario == SR_OFF || (scenario == SR_REVOKED && policyCount > 1))
            reply = "{\"enabled\":false,\"content_hash\":\"" CX_AUTO_DIAGNOSTIC_HASH "\"}";
        if (scenario == SR_OLD_HASH) reply = "{\"enabled\":true,\"content_hash\":\"" CX_D04_HASH "\"}";
        if (scenario == SR_EXTRA) reply = "{\"enabled\":true,\"content_hash\":\"" CX_AUTO_DIAGNOSTIC_HASH "\",\"extra\":1}";
        if (scenario == SR_DUPLICATE) reply = "{\"enabled\":true,\"enabled\":false,\"content_hash\":\"" CX_AUTO_DIAGNOSTIC_HASH "\"}";
        if (scenario == SR_WRONG_TYPE) reply = "{\"enabled\":\"true\",\"content_hash\":\"" CX_AUTO_DIAGNOSTIC_HASH "\"}";
        if (scenario == SR_STACK_EXAM) reply = "{\"enabled\":true,\"content_hash\":\"" CX_EXAM_STACK_HASH "\"}";
        if (scenario == SR_IMAGE_EXAM) reply = "{\"enabled\":true,\"content_hash\":\"" CX_EXAM_IMAGE_HASH "\"}";
        if (scenario == SR_CURRENT_EXAM) reply = "{\"enabled\":true,\"content_hash\":\"" CX_EXAM_NOTICE_HASH "\"}";
        if (scenario == SR_UNSIGNED) status = 403;
        if (scenario == SR_REDIRECT) status = 302;
        if (scenario == SR_POLICY_BUSY && policyCount == 1) status = 503;
    } else {
        if (!body || len != sizeof(packet) - 1 || memcmp(body, scenario == SR_PREVIOUS ? oldPacket : scenario == SR_CURRENT_EXAM ? scopedPacket : scenario == SR_IMAGE_EXAM ? imagePacket : scenario == SR_STACK_EXAM ? stackPacket : packet, len)) ++unexpected;
        status = 204;
        reply = "";
        if (scenario == SR_WRONG_CODE) status = 200;
        if (scenario == SR_BODY) reply = "{}";
        if (scenario == SR_REFUSED) status = 403;
        if (scenario == SR_STILL_BUSY || (scenario == SR_POST_BUSY && batchCount == 1)) status = 503;
        if ((scenario == SR_LOST || scenario == SR_REVOKED || scenario == SR_REPUBLISHED) && batchCount == 1) dropped = TRUE;
    }
    return TRUE;
}

static void script_ready_tests(const CX_OWNED_RUN_GRANT *grant) {
    static const WCHAR *equivalent[] = {
        L"https://owned.fixture.test/", L"HTTPS://OWNED.FIXTURE.TEST:443/",
        L"https://Owned.Fixture.Test", L"https://owned.fixture.test:443"
    };
    static const WCHAR *invalid[] = {
        L"http://203.0.113.1", L"http://10.22.33.44", L"https://owned.fixture.test//", L"https://owned.fixture.test/api",
        L"https://owned.fixture.test/adapter-service/", L"https://owned.fixture.test:443/api/",
        L"https://owned.fixture.test:", L"https://owned.fixture.test:0", L"https://owned.fixture.test:443:443",
        L"https://owned.fixture.test/tenant", L"https://owned.fixture.test:65979", L"https://owned.fixture.test?x=1",
        L"https://user@owned.fixture.test", L"https://owned%2efixture.test", L"https://owned.fixture.test/#fragment"
    };
    static const struct { int scenario, gets, posts; BOOL accepted; const char *name; } cases[] = {
        {SR_CURRENT_EXAM, 1, 1, TRUE, "preserve the scoped v1.0 script receipt"},
        {SR_IMAGE_EXAM, 1, 1, TRUE, "the image notice authorizes the exact v1.0 script receipt"},
        {SR_STACK_EXAM, 1, 1, TRUE, "the stack-disclosure notice authorizes the exact v1.0 script receipt"},
        {SR_OK, 1, 1, TRUE, "fixed metadata and empty 204 receipt, no device proof"},
        {SR_CLOSED, 0, 0, FALSE, "inactive grant cannot query script policy"},
        {SR_CHANGED, 1, 0, FALSE, "a different identity cannot reuse script policy"},
        {SR_STOP_AFTER_POLICY, 1, 0, FALSE, "stop between policy and script upload"},
        {SR_STOP_AFTER_POST, 1, 1, FALSE, "late response after stop is not confirmation"},
        {SR_OFF, 1, 0, FALSE, "disabled script policy"},
        {SR_OLD_HASH, 1, 0, FALSE, "different notice digest"},
        {SR_EXTRA, 1, 0, FALSE, "unexpected policy fields"},
        {SR_DUPLICATE, 1, 0, FALSE, "duplicate enabled fields"},
        {SR_WRONG_TYPE, 1, 0, FALSE, "enabled must be a boolean"},
        {SR_PREVIOUS, 1, 1, TRUE, "a previous same-version script posts its exact signed hash"},
        {SR_REPUBLISHED, 2, 1, FALSE, "a policy hash change cannot transfer pending authorization"},
        {SR_UNSIGNED, 1, 0, FALSE, "unsigned script denied despite plausible policy body"},
        {SR_REDIRECT, 1, 0, FALSE, "policy redirect not followed"},
        {SR_POLICY_BUSY, 2, 1, TRUE, "temporary policy failure rechecks the active grant"},
        {SR_POST_BUSY, 2, 2, TRUE, "temporary upload failure requires a new policy"},
        {SR_LOST, 2, 2, TRUE, "lost receipt retries fixed bytes under a new policy"},
        {SR_REVOKED, 2, 1, FALSE, "no retry after policy revocation"},
        {SR_STILL_BUSY, 2, 2, FALSE, "at most one retry"},
        {SR_REFUSED, 1, 1, FALSE, "script refusal is terminal"},
        {SR_BODY, 1, 1, FALSE, "nonempty 204 is not confirmation"},
        {SR_WRONG_CODE, 1, 1, FALSE, "empty 200 is not confirmation"}
    };
    static CX_OWNED_RUN_GRANT copy;
    DWORD i;
    g_http.openRequest = sr_request;
    g_http.setTimeouts = sr_timeouts;
    g_http.addHeaders = sr_headers;
    g_http.send = sr_send;
    reset(SR_OK); srChecks = 0;
    check(!cx_adapter_report_script_ready(grant, NULL, NULL) && !requestCount, "script reporting needs a live guard");
    for (i = 0; i < ARRAYSIZE(invalid); ++i) {
        copy = *grant; lstrcpyW(copy.service, invalid[i]);
        check(!cx_adapter_report_script_ready(&copy, sr_current, &copy) && !requestCount, "noncanonical script service rejected");
    }
    copy = *grant; copy.token[0] = L't';
    check(!cx_adapter_report_script_ready(&copy, sr_current, &copy) && !requestCount, "wrong credential kind");
    copy = *grant; copy.token[8] = L'\r';
    check(!cx_adapter_report_script_ready(&copy, sr_current, &copy) && !requestCount, "token with control characters");
    copy = *grant; copy.identity[0] = L'g';
    check(!cx_adapter_report_script_ready(&copy, sr_current, &copy) && !requestCount, "malformed script identity");
    copy = *grant; ZeroMemory(&copy.expires, sizeof(copy.expires));
    check(!cx_adapter_report_script_ready(&copy, sr_current, &copy) && !requestCount, "expired script grant");
    for (i = 0; i < ARRAYSIZE(equivalent); ++i) {
        copy = *grant; lstrcpyW(copy.service, equivalent[i]);
        reset(SR_OK); srChecks = 0;
        check(cx_adapter_report_script_ready(&copy, sr_current, &copy) && !wcscmp(copy.service, equivalent[i])
            && requestCount == 2 && !unexpected, "equivalent activation origin sends fixed routes without rewriting the grant");
    }
    copy = *grant; lstrcpyW(copy.service, L"http://127.0.0.1:8060");
    reset(SR_CURRENT_EXAM); srChecks = 0; localReceiptHost = L"127.0.0.1";
    check(cx_adapter_report_script_ready(&copy, sr_current, &copy) && policyCount == 1 && batchCount == 1 && !unexpected,
        "loopback script receipts use the current exam notice over HTTP");
    lstrcpyW(copy.service, L"http://192.168.1.20:8060");
    reset(SR_CURRENT_EXAM); srChecks = 0; localReceiptHost = L"192.168.1.20";
    cx_adapter_approve_lan(L"http://192.168.1.20:8061");
    check(!cx_adapter_report_script_ready(&copy, sr_current, &copy) && !requestCount,
        "a different LAN port has no approval to receive the script credential");
    cx_adapter_approve_lan(copy.service);
    reset(SR_CURRENT_EXAM); srChecks = 0;
    check(cx_adapter_report_script_ready(&copy, sr_current, &copy) && policyCount == 1 && batchCount == 1 && !unexpected,
        "an explicitly approved private origin can receive a signed script receipt");
    cx_adapter_approve_lan(NULL); localReceiptHost = NULL;
    for (i = 0; i < ARRAYSIZE(cases); ++i) {
        BOOL accepted;
        copy = *grant; reset(cases[i].scenario); srChecks = 0;
        accepted = cx_adapter_report_script_ready(&copy, sr_current, &copy);
        check(accepted == cases[i].accepted && policyCount == cases[i].gets && batchCount == cases[i].posts
            && requestCount == policyCount + batchCount && !unexpected, cases[i].name);
    }
    SecureZeroMemory(&copy, sizeof(copy));
}
