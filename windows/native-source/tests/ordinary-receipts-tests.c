/* Synthetic receipt policy/batch/status transport: no network, registry or real credentials. */
#include "../adapter-account.h"
#include "../json.h"
#include "../ordinary-receipts.h"
#include <shellapi.h>

#ifdef CX_OWNED_NATIVE_BROWSER_EXPORT
static BOOL testNativeBrowserExport, testNativeBrowserBridge;
#define TEST_NATIVE_BROWSER_EXPORT_HOST L"816f4f9b-4142-4f6a-8efc-666ccdd665b0"
#endif

static void test_text(const char *text) {
    DWORD used;
    (void)WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, (DWORD)lstrlenA(text), &used, NULL);
}
static void test_fail(int line) {
    char text[96];
    wsprintfA(text, "ordinary native receipts fixture failed at line %d\r\n", line);
#ifdef CX_OWNED_NATIVE_BROWSER_EXPORT
    if (testNativeBrowserExport) {
        DWORD written;
        (void)WriteFile(GetStdHandle(STD_ERROR_HANDLE), text, (DWORD)lstrlenA(text), &written, NULL);
        ExitProcess((UINT)line);
    }
#endif
    test_text(text);
    ExitProcess((UINT)line);
}
#define CHECK(value) do { if (!(value)) test_fail(__LINE__); } while (0)

#define TEST_OUTBOX L"diagnostics\\ordinary-receipts.v1.outbox"
#define TEST_KEY L"synthetic-ordinary-api-key"
#define TEST_AUTH L"Bearer synthetic-ordinary-api-key"
#define TEST_PROOF L"agd_aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
#define TEST_BASE L"https://ordinary-fixture.invalid/tenant"
#define CX_D04_PROVIDER_ORIGIN L"https://ordinary-fixture.invalid"
#define TEST_BROWSER L"test.browser:1"
#define TEST_DEVICE L"test.device-1"
#define TEST_D04_DEVICE L"9358f426-14f0-48ae-8ef3-242fec29f12b"
#define TEST_VERSION L"6.3.0"
#define TEST_DAY (24ULL * 60 * 60 * 10000000)
static const WCHAR *testBase = TEST_BASE;
static const WCHAR *testAuth = TEST_AUTH;
static const WCHAR *testProof = TEST_PROOF;
static ULONGLONG testAdvance;
static int testGets, testPosts, testUUID;
static int testStatuses;
static char testStatusLast[64];
static BOOL testStatusUnavailable, testInvalidateWitness, testWitness;
static DWORD testStatusReply = 200;
static BOOL testActor = TRUE, testStopActorOnPolicy, testStopActorOnBatch;
static char testOriginal[768], testLast[768];
static char testDisk[65536];
static const WCHAR *testToggleDuringPolicy;
static volatile LONG testKeep = 1, testRevokeAfterPost;

static void test_system_time(FILETIME *dst) {
    const SYSTEMTIME st = {2026, 11, 0, 28, 1, 2, 3, 456};
    ULARGE_INTEGER now;
#ifdef CX_OWNED_NATIVE_BROWSER_EXPORT
    if (testNativeBrowserExport) {
        GetSystemTimeAsFileTime(dst);
        return;
    }
#endif
    CHECK(SystemTimeToFileTime(&st, dst));
    now.LowPart = dst->dwLowDateTime;
    now.HighPart = dst->dwHighDateTime;
    now.QuadPart += testAdvance;
    dst->dwLowDateTime = now.LowPart;
    dst->dwHighDateTime = now.HighPart;
}

#define GetSystemTimeAsFileTime test_system_time
static BOOL test_receipt_until(const WCHAR *base, const WCHAR *method, const WCHAR *path, const WCHAR *auth,
    const WCHAR *proof, const char *body, DWORD limit, CX_ADAPTER_REPLY *reply, HANDLE stop) {
    return WaitForSingleObject(stop, 0) == WAIT_TIMEOUT &&
        cx_adapter_agreement_request(base, method, path, auth, proof, body, limit, reply);
}
#define CX_ORDINARY_DIAGNOSTIC_REQUEST test_receipt_until
#include "../ordinary-receipts.inc"
#undef CX_ORDINARY_DIAGNOSTIC_REQUEST
#undef GetSystemTimeAsFileTime

typedef enum TEST_RESULT {
    TEST_MATCH, TEST_LOST, TEST_OTHER_SCOPE, TEST_COUNT_ONLY, TEST_EXTRA_ID,
    TEST_WRONG_BATCH, TEST_WRONG_EVENT, TEST_DENIED, TEST_DISABLED,
    TEST_UNKNOWN, TEST_BAD_POLICY, TEST_UNAVAILABLE, TEST_THROTTLED, TEST_POLICY_FORBIDDEN
} TEST_RESULT;
static TEST_RESULT testPolicy = TEST_MATCH, testReceipt = TEST_LOST;

static BOOL test_response(CX_ADAPTER_REPLY *reply, DWORD status, const char *body, DWORD limit) {
    reply->status = status;
    if (body) {
        reply->length = (DWORD)lstrlenA(body);
        CHECK(reply->length < limit);
        reply->body = (char *)HeapAlloc(GetProcessHeap(), 0, reply->length + 1);
        CHECK(reply->body);
        CopyMemory(reply->body, body, reply->length + 1);
    }
    return TRUE;
}

#ifdef CX_OWNED_NATIVE_BROWSER_EXPORT
BOOL owned_receipts_product_uuid_v4(WCHAR *out, DWORD cap);

/* device-quota.c is linked only for its UUID helpers. Fail closed on any
   unexpected device request; there is no WinHTTP adapter in this binary. */
BOOL cx_adapter_request(const WCHAR *base, const WCHAR *method, const WCHAR *path,
    const WCHAR *authorization, const char *json, DWORD timeout, DWORD limit,
    CX_ADAPTER_REPLY *reply, WCHAR *error, DWORD cap) {
    (void)base; (void)method; (void)path; (void)authorization; (void)json;
    (void)timeout; (void)limit; (void)reply; (void)error; (void)cap;
    CHECK(FALSE);
    return FALSE;
}

static void test_emit_native_body(const char *body) {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD length = (DWORD)lstrlenA(body);
    CHECK(testPosts <= 4 && cx_or_write_bytes(out, body, length) && cx_or_write_bytes(out, "\n", 1));
}

/* The parent sends one raw compact Gin JSON line or DROP per body. The
   bounded private pipe carries only synthetic test receipts, never headers. */
static BOOL test_read_native_reply(CX_ADAPTER_REPLY *reply, DWORD limit) {
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    ULONGLONG started = GetTickCount64();
    BOOL sawCR = FALSE;
    DWORD length = 0;
    char line[CX_OR_REPLY_CAP];
    CHECK(GetFileType(in) == FILE_TYPE_PIPE && limit <= sizeof(line));
    while (GetTickCount64() - started < 30000) {
        DWORD available, got;
        unsigned char c;
        CHECK(PeekNamedPipe(in, NULL, 0, NULL, &available, NULL));
        if (!available) { Sleep(10); continue; }
        CHECK(ReadFile(in, &c, 1, &got, NULL) && got == 1);
        if (c == '\n') {
            CHECK(length);
            line[length] = 0;
            if (!lstrcmpA(line, "DROP")) return FALSE;
            return test_response(reply, 200, line, limit);
        }
        CHECK(!sawCR);
        if (c == '\r') { sawCR = TRUE; continue; }
        CHECK(c >= 0x20 && c <= 0x7e && length + 1 < limit);
        line[length++] = (char)c;
    }
    CHECK(FALSE);
    return FALSE;
}
#endif

void cx_adapter_reply_free(CX_ADAPTER_REPLY *reply) {
    if (reply->body) HeapFree(GetProcessHeap(), 0, reply->body);
    ZeroMemory(reply, sizeof(*reply));
}
BOOL cx_device_uuid_v4(WCHAR *out, DWORD cap) {
#ifdef CX_OWNED_NATIVE_BROWSER_EXPORT
    if (testNativeBrowserExport) return owned_receipts_product_uuid_v4(out, cap);
#endif
    CHECK(cap >= 37);
    wsprintfW(out, L"00000000-0000-4000-8000-%012d", ++testUUID);
    return TRUE;
}
static DWORD WINAPI test_switch_off_while_pump_owns_queue(void *dir) {
    CHECK(cx_ordinary_receipts_set_local_enabled(dir, FALSE));
    CHECK(!cx_ordinary_receipts_local_enabled(dir));
    CHECK(!cx_ordinary_receipts_set_local_enabled(dir, TRUE));
    CHECK(!cx_ordinary_receipts_local_enabled(dir));
    return 0;
}

BOOL cx_adapter_agreement_request(const WCHAR *base, const WCHAR *method, const WCHAR *path,
    const WCHAR *authorization, const WCHAR *proof, const char *json, DWORD limit, CX_ADAPTER_REPLY *reply) {
    JT tok[48];
    int entries, entry, seq, when;
    char device[129], browser[129], version[32], launch[40], batch[40], event[40], output[768];
    const char *extra = "";
    CHECK(!lstrcmpW(base, testBase));
    CHECK(!lstrcmpW(authorization, testAuth));
    CHECK(!lstrcmpW(proof, testProof));
    if (!lstrcmpW(method, L"GET")) {
        static const char enabledPolicy[] = "{\"enabled\":true,\"transport\":\"receipt-v1\"}";
        CHECK(!lstrcmpW(path, L"api/extension-logs/receipt-policy?mode=native_browser") && !json);
        ++testGets;
        if (testInvalidateWitness) testWitness = FALSE;
        if (testStopActorOnPolicy) testActor = FALSE;
        if (testToggleDuringPolicy) {
            HANDLE off = CreateThread(NULL, 0, test_switch_off_while_pump_owns_queue,
                (void *)testToggleDuringPolicy, 0, NULL);
            CHECK(off && WaitForSingleObject(off, 1000) == WAIT_OBJECT_0);
            CloseHandle(off);
            testToggleDuringPolicy = NULL;
        }
        switch (testPolicy) {
        case TEST_UNKNOWN: return FALSE;
        case TEST_DENIED: return test_response(reply, 401, NULL, limit);
        case TEST_DISABLED: return test_response(reply, 200, "{\"enabled\":false,\"transport\":\"receipt-v1\"}", limit);
        case TEST_BAD_POLICY: return test_response(reply, 200, "{\"enabled\":\"true\",\"transport\":\"receipt-v1\"}", limit);
        /* A plausible body must never override a non-200 HTTP status. */
        case TEST_THROTTLED: return test_response(reply, 429, enabledPolicy, limit);
        case TEST_UNAVAILABLE: return test_response(reply, 503, enabledPolicy, limit);
        case TEST_POLICY_FORBIDDEN: return test_response(reply, 403, enabledPolicy, limit);
        default: return test_response(reply, 200, enabledPolicy, limit);
        }
    }
    if (!lstrcmpW(method, L"POST") && !lstrcmpW(path, L"api/extension-logs/status?mode=native_browser&device_id=" TEST_D04_DEVICE)) {
        CHECK(cx_d04_transport_allowed(base, method, path, json) && lstrlenA(json) < ARRAYSIZE(testStatusLast));
        lstrcpyA(testStatusLast, json);
        ++testStatuses;
        return !testStatusUnavailable && test_response(reply, testStatusReply, "{\"accepted\":true}", limit);
    }
    CHECK(!lstrcmpW(method, L"POST") && !lstrcmpW(path, L"api/extension-logs/batches") && json);
    CHECK(++testPosts <= testGets && lstrlenA(json) < (int)sizeof(testLast));
    lstrcpyA(testLast, json);
    if (testOriginal[0]) CHECK(!lstrcmpA(testOriginal, json));
    CHECK(jparse(json, lstrlenA(json), tok, ARRAYSIZE(tok)) > 0 && tok[0].count == 14);
    CHECK(jeq(json, tok, jkey(json, tok, 0, "mode"), "native_browser"));
    CHECK(jstr(json, tok, jkey(json, tok, 0, "version"), version, ARRAYSIZE(version)));
    CHECK(jstr(json, tok, jkey(json, tok, 0, "device_id"), device, ARRAYSIZE(device)));
    CHECK(jstr(json, tok, jkey(json, tok, 0, "browser_id"), browser, ARRAYSIZE(browser)));
    CHECK(jstr(json, tok, jkey(json, tok, 0, "launch_id"), launch, ARRAYSIZE(launch)));
    CHECK(jstr(json, tok, jkey(json, tok, 0, "batch_id"), batch, ARRAYSIZE(batch)));
    CHECK((entries = jkey(json, tok, 0, "entries")) >= 0 && tok[entries].type == '[' && tok[entries].count == 1);
    entry = entries + 1;
    CHECK(tok[entry].type == '{' && tok[entry].count == 10);
    CHECK(jstr(json, tok, jkey(json, tok, entry, "event_id"), event, ARRAYSIZE(event)));
    CHECK((seq = jkey(json, tok, entry, "event_seq")) >= 0 && jint(json, tok, seq, 0) == 1);
    CHECK((when = jkey(json, tok, entry, "time")) >= 0);
#ifdef CX_OWNED_NATIVE_BROWSER_EXPORT
    if (!testNativeBrowserExport)
#endif
        CHECK(jeq(json, tok, when, "2026-11-28T01:02:03.456Z"));
    CHECK(jeq(json, tok, jkey(json, tok, entry, "event"), "extension.ready"));
    CHECK(jeq(json, tok, jkey(json, tok, entry, "level"), "info"));
#ifdef CX_OWNED_NATIVE_BROWSER_EXPORT
    if (testNativeBrowserExport) {
        test_emit_native_body(json);
        if (testNativeBrowserBridge) return test_read_native_reply(reply, limit);
    }
#endif
    if (InterlockedCompareExchange(&testRevokeAfterPost, 0, 0)) InterlockedExchange(&testKeep, 0);
    if (testStopActorOnBatch) testActor = FALSE;
    switch (testReceipt) {
    case TEST_LOST: return FALSE;
    case TEST_UNAVAILABLE: return test_response(reply, 503, "private service detail", limit);
    case TEST_THROTTLED: return test_response(reply, 429, "private retry detail", limit);
    case TEST_DENIED: return test_response(reply, 403, NULL, limit);
    case TEST_COUNT_ONLY: return test_response(reply, 200, "{\"accepted\":1}", limit);
    case TEST_OTHER_SCOPE: lstrcpyA(browser, "other.browser"); break;
    case TEST_WRONG_BATCH: lstrcpyA(batch, "00000000-0000-4000-8000-999999999999"); break;
    case TEST_WRONG_EVENT: lstrcpyA(event, "00000000-0000-4000-8000-999999999999"); break;
    case TEST_EXTRA_ID: extra = ",\"00000000-0000-4000-8000-999999999999\""; break;
    default: break;
    }
    wsprintfA(output, "{\"scope\":{\"mode\":\"native_browser\",\"version\":\"%s\",\"device_id\":\"%s\","
        "\"browser_id\":\"%s\",\"launch_id\":\"%s\"},\"batch_id\":\"%s\",\"accepted_event_ids\":[\"%s\"%s]}",
        version, device, browser, launch, batch, event, extra);
    return test_response(reply, 200, output, limit);
}

static BOOL test_run(const WCHAR *dir, BOOL capture) {
    return cx_ordinary_receipts_pump(dir, TEST_BASE, TEST_KEY, TEST_PROOF, TEST_DEVICE,
        capture ? TEST_BROWSER : NULL, capture ? TEST_VERSION : NULL, capture);
}
static const WCHAR testConsent4[] = L"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa:4";
static const WCHAR testConsent6[] = L"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa:6";
static WCHAR testRequired[82];

static BOOL test_consent_queue(const WCHAR *dir, const WCHAR *consent, BOOL capture) {
    return cx_ordinary_receipts_pump_scoped(dir, TEST_BASE, TEST_KEY, TEST_PROOF, TEST_DEVICE, consent,
        capture ? TEST_BROWSER : NULL, capture ? TEST_VERSION : NULL, capture, NULL, NULL);
}

static BOOL test_read(const WCHAR *dir) {
    WCHAR path[MAX_PATH];
    HANDLE file;
    DWORD count = 0;
    CHECK(lstrlenW(dir) + 40 < MAX_PATH);
    wsprintfW(path, L"%s\\%s", dir, TEST_OUTBOX);
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) { CHECK(GetLastError() == ERROR_FILE_NOT_FOUND); return FALSE; }
    CHECK(ReadFile(file, testDisk, (DWORD)sizeof(testDisk) - 1, &count, NULL) && count > 0 && count < sizeof(testDisk) - 1);
    CHECK(CloseHandle(file));
    testDisk[count] = 0;
    return TRUE;
}
static BOOL test_contains(const char *text, const char *needle) {
    int i;
    for (; *text; ++text) {
        for (i = 0; needle[i] && text[i] == needle[i]; ++i) {}
        if (!needle[i]) return TRUE;
    }
    return FALSE;
}
static void test_pending(const WCHAR *dir) {
    CHECK(test_read(dir));
    CHECK(test_contains(testDisk, testOriginal));
    CHECK(!test_contains(testDisk, "synthetic-ordinary-api-key"));
    CHECK(!test_contains(testDisk, "agd_"));
    CHECK(!test_contains(testDisk, "ordinary-fixture.invalid"));
}
static void test_cold(const WCHAR *dir) {
    int i;
    char *start, *end;
    CHECK(testPosts == 0 && testUUID == 0 && test_read(dir));
    start = testDisk;
    while (*start && *start != '\n') ++start;
    CHECK(*start++ == '\n');
    end = start;
    while (*end && *end != '\n') ++end;
    CHECK(end - start > 0 && end - start < (int)sizeof(testOriginal));
    for (i = 0; start + i < end; ++i) testOriginal[i] = start[i];
    testOriginal[i] = 0;
    testReceipt = TEST_MATCH;
    CHECK(test_run(dir, FALSE) && testPosts == 1 && testUUID == 0 && !test_read(dir));
    test_text("cold child replay matched exact stored packet and retired it\r\n");
}
static void test_cold_process(const WCHAR *dir, const WCHAR *operation) {
    WCHAR path[MAX_PATH], args[MAX_PATH * 2];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    DWORD result = 0;
    CHECK(GetModuleFileNameW(NULL, path, ARRAYSIZE(path)) > 0);
    wsprintfW(args, L"\"%s\" %s \"%s\"", path, operation, dir);
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    CHECK(CreateProcessW(path, args, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi));
    CHECK(WaitForSingleObject(pi.hProcess, 10000) == WAIT_OBJECT_0);
    CHECK(GetExitCodeProcess(pi.hProcess, &result) && result == 0);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CHECK(!test_read(dir));
}

static void test_policy_http(const WCHAR *dir) {
    static const TEST_RESULT statuses[] = {TEST_THROTTLED, TEST_UNAVAILABLE, TEST_POLICY_FORBIDDEN};
    char snapshot[CX_OR_PACKET_CAP + 128];
    DWORD length, i;
    int gets, posts, uuids;
    CHECK(!test_read(dir));
    for (i = 0; i < ARRAYSIZE(statuses); ++i) {
        gets = testGets; posts = testPosts; uuids = testUUID;
        testPolicy = statuses[i];
        CHECK(!test_run(dir, TRUE) && testGets == gets + 1 && testPosts == posts &&
            testUUID == uuids && !test_read(dir));
    }
    test_text("policy GET 429/503/403 with enabled-looking bodies: no new UUID, outbox or POST\r\n");

    testPolicy = TEST_MATCH; testReceipt = TEST_LOST;
    gets = testGets;
    CHECK(!test_run(dir, FALSE) && testGets == gets && testPosts == posts && !test_read(dir));
    CHECK(!test_run(dir, TRUE) && testPosts == posts + 1 && test_read(dir));
    length = (DWORD)lstrlenA(testDisk) + 1;
    CHECK(length <= sizeof(snapshot));
    CopyMemory(snapshot, testDisk, length);
    posts = testPosts; uuids = testUUID;
    for (i = 0; i < ARRAYSIZE(statuses) - 1; ++i) {
        gets = testGets;
        testPolicy = statuses[i];
        CHECK(!test_run(dir, TRUE) && testGets == gets + 1 && testPosts == posts &&
            testUUID == uuids && test_read(dir) && (DWORD)lstrlenA(testDisk) + 1 == length &&
            cx_or_equals(testDisk, snapshot, length));
    }
    test_cold_process(dir, L"--cold");
    test_text("policy GET 429/503 preserved the exact outbox; cold recovery acknowledged it once\r\n");

    testPolicy = TEST_MATCH;
    CHECK(!test_run(dir, TRUE) && testPosts == posts + 1 && test_read(dir));
    gets = testGets; posts = testPosts; uuids = testUUID;
    testPolicy = TEST_POLICY_FORBIDDEN;
    CHECK(!test_run(dir, TRUE) && testGets == gets + 1 && testPosts == posts &&
        testUUID == uuids && !test_read(dir));
    testPolicy = TEST_MATCH;
    CHECK(!test_run(dir, FALSE) && testGets == gets + 1 && testPosts == posts && !test_read(dir));
    test_text("policy GET 403 purged pending work without POST; recovery did not resurrect it\r\n");
}

static BOOL test_keep(void *context) {
    const int *beforeSaved = (const int *)context;
    return InterlockedCompareExchange(&testKeep, 0, 0) && (!beforeSaved || testUUID == *beforeSaved);
}

static BOOL test_guarded(const WCHAR *dir, BOOL capture, int *untilBuild) {
    return cx_ordinary_receipts_pump_guarded(dir, TEST_BASE, TEST_KEY, TEST_PROOF, TEST_DEVICE,
        capture ? TEST_BROWSER : NULL, capture ? TEST_VERSION : NULL, capture, test_keep, untilBuild);
}

static void test_local_controls(const WCHAR *dir) {
    int gets, posts, uuid;
    HANDLE temp;
    WCHAR tempPath[MAX_PATH], markerPath[MAX_PATH];
    testOriginal[0] = 0;
    CHECK(!cx_ordinary_receipts_local_enabled(NULL) && !cx_ordinary_receipts_set_local_enabled(NULL, TRUE));
    CHECK(cx_ordinary_receipts_local_enabled(dir) && cx_ordinary_receipts_set_local_enabled(dir, TRUE));
    testPolicy = TEST_MATCH;
    testReceipt = TEST_LOST;
    CHECK(!test_run(dir, TRUE) && test_read(dir));

    gets = testGets; posts = testPosts;
    wsprintfW(tempPath, L"%s\\%s.tmp", dir, TEST_OUTBOX);
    temp = CreateFileW(tempPath, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(temp != INVALID_HANDLE_VALUE && CloseHandle(temp));
    CHECK(cx_ordinary_receipts_set_local_enabled(dir, FALSE) && !cx_ordinary_receipts_local_enabled(dir));
    CHECK(!test_run(dir, TRUE) && !test_read(dir) && GetFileAttributesW(tempPath) == INVALID_FILE_ATTRIBUTES);
    CHECK(testGets == gets && testPosts == posts);
    test_cold_process(dir, L"--off");
    CHECK(cx_ordinary_receipts_set_local_enabled(dir, TRUE) && cx_ordinary_receipts_local_enabled(dir));
    CHECK(!test_run(dir, FALSE) && testGets == gets && testPosts == posts); /* no resurrection */
    wsprintfW(markerPath, L"%s\\diagnostics\\%s", dir, CX_OR_OPT_OUT);
    CHECK(CreateDirectoryW(markerPath, NULL));
    CHECK(!cx_ordinary_receipts_local_enabled(dir) && !cx_ordinary_receipts_set_local_enabled(dir, TRUE));
    CHECK(!test_run(dir, TRUE) && testGets == gets && testPosts == posts);
    CHECK(RemoveDirectoryW(markerPath)); /* unexpected marker is not silently replaced or enabled */
    test_text("local default-on, durable opt-out, outbox/temp purge and clean re-enable passed\r\n");

    CHECK(!test_run(dir, TRUE) && test_read(dir));
    gets = testGets; posts = testPosts;
    testToggleDuringPolicy = dir;
    CHECK(!test_run(dir, FALSE) && !test_read(dir)); /* legacy caller also observes disk OFF before POST */
    CHECK(testGets == gets + 1 && testPosts == posts && !cx_ordinary_receipts_local_enabled(dir));
    CHECK(cx_ordinary_receipts_set_local_enabled(dir, TRUE));
    CHECK(!test_run(dir, FALSE) && testPosts == posts);
    test_text("concurrent opt-out returned without waiting for network; no POST or replay\r\n");

    InterlockedExchange(&testKeep, 1);
    gets = testGets; posts = testPosts; uuid = testUUID;
    CHECK(!test_guarded(dir, TRUE, &uuid) && !test_read(dir)); /* build began, stop before saving */
    CHECK(testGets == gets + 1 && testPosts == posts && testUUID > uuid);

    CHECK(!test_run(dir, TRUE) && test_read(dir));
    gets = testGets; posts = testPosts;
    InterlockedExchange(&testKeep, 0);
    CHECK(!test_guarded(dir, FALSE, NULL) && !test_read(dir) && testGets == gets && testPosts == posts);

    InterlockedExchange(&testKeep, 1);
    InterlockedExchange(&testRevokeAfterPost, 1);
    testReceipt = TEST_MATCH;
    CHECK(!test_guarded(dir, TRUE, NULL) && !test_read(dir) && testPosts == posts + 1);
    InterlockedExchange(&testRevokeAfterPost, 0);
    CHECK(!test_run(dir, FALSE) && testPosts == posts + 1); /* in-flight POST happened; no retry */
    test_text("guard stopped a new save, cleared pending packets and never replayed an in-flight POST\r\n");
}


static BOOL test_actor(void *context) {
    (void)context;
    return testActor;
}
static BOOL test_no_event(void *context) {
    (void)context;
    return testWitness;
}
static BOOL test_generation(const WCHAR *dir, const WCHAR *generation, BOOL capture, BOOL bound,
    BOOL witness, BOOL *deferred) {
    FILETIME observed;
    if (capture) test_system_time(&observed);
    return cx_ordinary_receipts_pump_d04_until(dir, testBase, TEST_KEY, TEST_PROOF, TEST_D04_DEVICE, generation,
        capture ? TEST_BROWSER : NULL, capture ? TEST_VERSION : NULL, capture ? &observed : NULL, test_keep, NULL, bound, test_actor,
        witness ? test_no_event : NULL, NULL, deferred);
}
static BOOL test_d04(const WCHAR *dir, BOOL capture, BOOL bound, BOOL witness) {
    return test_generation(dir, testConsent4, capture, bound, witness, NULL);
}

static void test_required_notice(const WCHAR *dir) {
    static const WCHAR *badEpoch[] = {L"", L"0", L"01", L"-1", L"+1", L"1x", L"4:1",
        L"9007199254740992", L"10000000000000000"};
    static const TEST_RESULT blocked[] = {TEST_DISABLED, TEST_DENIED, TEST_POLICY_FORBIDDEN,
        TEST_UNKNOWN, TEST_BAD_POLICY, TEST_THROTTLED, TEST_UNAVAILABLE};
    WCHAR marker[MAX_PATH], generation[96];
    HANDLE readOnly;
    DWORD i;
    BOOL deferred;
    int gets = testGets, posts = testPosts, statuses = testStatuses, uuids = testUUID;
    testBase = CX_D04_PROVIDER_ORIGIN;
    testOriginal[0] = 0;
    testPolicy = TEST_MATCH; testReceipt = TEST_MATCH; testActor = testWitness = TRUE;
    InterlockedExchange(&testKeep, 1);
    CHECK(!test_read(dir) && cx_ordinary_receipts_enabled_for_generation(dir, testConsent4));
    CHECK(!cx_ordinary_receipts_enabled_for_generation(dir, NULL));
    for (i = 0; i < ARRAYSIZE(badEpoch); ++i) {
        wsprintfW(generation, L"%S:%s", CX_AUTO_DIAGNOSTIC_HASH, badEpoch[i]);
        CHECK(!cx_ordinary_receipts_enabled_for_generation(dir, generation));
        CHECK(!test_generation(dir, generation, TRUE, TRUE, FALSE, NULL));
    }
    wsprintfW(marker, L"%s\\diagnostics\\%s", dir, CX_OR_OPT_OUT);
    CHECK(CreateDirectoryW(marker, NULL));
    CHECK(!cx_ordinary_receipts_enabled_for_generation(dir, testRequired));
    CHECK(!test_generation(dir, testRequired, TRUE, TRUE, FALSE, NULL));
    CHECK(RemoveDirectoryW(marker));
    CHECK(cx_ordinary_receipts_set_local_enabled(dir, FALSE));
    wsprintfW(generation, L"%S:4", CX_BROWSER_IMAGE_HASH);
    CHECK(cx_ordinary_receipts_enabled_for_generation(dir, generation));
    wsprintfW(generation, L"%S:4", CX_EXAM_IMAGE_HASH);
    CHECK(!cx_ordinary_receipts_enabled_for_generation(dir, generation));
    wsprintfW(generation, L"%S:4", CX_PREVIOUS_AUTO_DIAGNOSTIC_HASH);
    CHECK(cx_ordinary_receipts_enabled_for_generation(dir, generation));
    /* Keep this exact empty legacy marker locked against writes, replacement and deletion. */
    readOnly = CreateFileW(marker, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(readOnly != INVALID_HANDLE_VALUE && !cx_ordinary_receipts_local_enabled(dir));
    CHECK(!cx_ordinary_receipts_enabled_for_generation(dir, testConsent4) && !test_d04(dir, TRUE, TRUE, TRUE));
    CHECK(cx_ordinary_receipts_enabled_for_generation(dir, testRequired));
    wsprintfW(generation, L"%S:9007199254740991", CX_AUTO_DIAGNOSTIC_HASH);
    CHECK(cx_ordinary_receipts_enabled_for_generation(dir, generation));
    generation[63] = generation[63] == L'0' ? L'1' : L'0';
    CHECK(!cx_ordinary_receipts_enabled_for_generation(dir, generation));
    CHECK(!test_generation(dir, generation, TRUE, TRUE, FALSE, NULL));
    CHECK(!test_consent_queue(dir, testRequired, TRUE)); /* no live consent guard */
    InterlockedExchange(&testKeep, 0);
    CHECK(!test_generation(dir, testRequired, TRUE, TRUE, TRUE, NULL));
    CHECK(testGets == gets && testPosts == posts && testStatuses == statuses && !test_read(dir));
    InterlockedExchange(&testKeep, 1);
    for (i = 0; i < ARRAYSIZE(blocked); ++i) {
        testPolicy = blocked[i];
        CHECK(!test_generation(dir, testRequired, TRUE, TRUE, TRUE, &deferred) && testGets == ++gets);
        CHECK(deferred == (i >= 3) && testUUID == uuids && testPosts == posts && testStatuses == statuses && !test_read(dir));
    }
    testPolicy = TEST_MATCH;
    CHECK(test_generation(dir, testRequired, TRUE, FALSE, FALSE, NULL) && testStatuses == statuses);
    CHECK(!test_generation(dir, testRequired, FALSE, FALSE, TRUE, NULL) && testStatuses == statuses);
    CHECK(!test_generation(dir, testRequired, FALSE, TRUE, TRUE, NULL) && testStatuses == ++statuses);
    testReceipt = TEST_LOST;
    CHECK(!test_generation(dir, testRequired, TRUE, TRUE, FALSE, NULL) && testStatuses == ++statuses);
    lstrcpyA(testOriginal, testLast);
    test_pending(dir);
    CHECK(!test_contains(testDisk, CX_AUTO_DIAGNOSTIC_HASH));
    posts = testPosts;
    testPolicy = TEST_UNAVAILABLE;
    CHECK(!test_generation(dir, testRequired, FALSE, TRUE, FALSE, NULL) && testPosts == posts);
    test_pending(dir);
    test_cold_process(dir, L"--required-restart");
    testOriginal[0] = 0;
    testPolicy = TEST_MATCH;
    CHECK(!test_generation(dir, testRequired, TRUE, FALSE, FALSE, NULL) && test_read(dir));
    wsprintfW(generation, L"%S:6", CX_AUTO_DIAGNOSTIC_HASH);
    gets = testGets;
    CHECK(!test_generation(dir, generation, FALSE, TRUE, TRUE, NULL) && !test_read(dir));
    CHECK(testGets == gets && testStatuses == statuses);
    CHECK(!test_generation(dir, testRequired, TRUE, FALSE, FALSE, NULL) && test_read(dir));
    InterlockedExchange(&testKeep, 0);
    CHECK(!test_generation(dir, testRequired, FALSE, TRUE, TRUE, NULL) && !test_read(dir));
    InterlockedExchange(&testKeep, 1);
    CHECK(CloseHandle(readOnly) && !cx_ordinary_receipts_local_enabled(dir));
    CHECK(!cx_ordinary_receipts_enabled_for_generation(dir, testConsent4));
    CHECK(cx_ordinary_receipts_set_local_enabled(dir, TRUE));
    testBase = TEST_BASE;
    test_text("mandatory receipts: exact notice, live consent, legacy marker, server policy, scoped retry and D04 checks passed\r\n");
}

/* The host has only one eligible event per real launch, one batch per durable
   packet. Observe counts on disk, not the number of send attempts. */
static void test_d04_status(const WCHAR *dir) {
    FILETIME observed;
    DWORD attrs;
    HANDLE file;
    WCHAR debris[MAX_PATH];
    int start = testStatuses, gets;
    testBase = CX_D04_PROVIDER_ORIGIN;
    testOriginal[0] = 0;
    testPolicy = TEST_MATCH; testReceipt = TEST_MATCH; testWitness = TRUE;
    InterlockedExchange(&testKeep, 1);

    CHECK(test_d04(dir, TRUE, TRUE, FALSE));
    CHECK(testStatuses == start + 1 && !lstrcmpA(testStatusLast, "{\"queued_batches\":1}") && !test_read(dir));
    start = testStatuses; gets = testGets;
    CHECK(!test_d04(dir, FALSE, TRUE, FALSE) && testGets == gets && testStatuses == start); /* idle/retry != zero */
    CHECK(!test_d04(dir, FALSE, TRUE, TRUE) && testStatuses == ++start && !lstrcmpA(testStatusLast, "{\"queued_batches\":0}"));
    testInvalidateWitness = TRUE;
    CHECK(!test_d04(dir, FALSE, TRUE, TRUE) && testStatuses == start);
    testInvalidateWitness = FALSE; testWitness = TRUE;

    /* An expired outbox, binding cleanup, or orphan temp isn't no-event evidence. */
    testReceipt = TEST_LOST;
    CHECK(!test_d04(dir, TRUE, TRUE, FALSE) && test_read(dir) && testStatuses == ++start);
    CHECK(!test_contains(testDisk, "queued_batches") && !test_contains(testDisk, "last_error"));
    testAdvance = TEST_DAY;
    CHECK(!test_d04(dir, FALSE, TRUE, TRUE) && !test_read(dir) && testStatuses == start);
    testAdvance = 0;
    wsprintfW(debris, L"%s\\%s.tmp", dir, TEST_OUTBOX);
    file = CreateFileW(debris, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(file != INVALID_HANDLE_VALUE && CloseHandle(file));
    CHECK(!test_d04(dir, FALSE, TRUE, TRUE) && testStatuses == start);
    attrs = GetFileAttributesW(debris);
    CHECK(attrs == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND);

    /* A binding cleanup is not a producer witness. */
    CHECK(!cx_ordinary_receipts_pump_scoped(dir, testBase, TEST_KEY, TEST_PROOF, TEST_D04_DEVICE, testConsent6,
        TEST_BROWSER, TEST_VERSION, TRUE, test_keep, NULL) && test_read(dir));
    CHECK(!test_d04(dir, FALSE, TRUE, TRUE) && !test_read(dir) && testStatuses == start);
    /* Unknown transport/malformed replies are not classified as offline/timeouts.
       A new verified HTTP failure is current evidence, even on an event retry. */
    CHECK(!test_d04(dir, TRUE, TRUE, FALSE) && testStatuses == ++start);
    wsprintfW(debris, L"%s\\%s", dir, TEST_OUTBOX);
    file = CreateFileW(debris, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(file != INVALID_HANDLE_VALUE);
    CHECK(!test_d04(dir, TRUE, TRUE, FALSE) && testStatuses == start); /* failed save cannot inflate pending */
    CHECK(CloseHandle(file));
    CHECK(!test_d04(dir, TRUE, TRUE, FALSE) && testStatuses == ++start && !lstrcmpA(testStatusLast, "{\"queued_batches\":2}"));
    testReceipt = TEST_UNAVAILABLE;
    CHECK(!test_d04(dir, FALSE, TRUE, FALSE) && testStatuses == ++start && !lstrcmpA(testStatusLast, "{\"queued_batches\":2,\"last_error\":\"sync.failed\"}"));
    testReceipt = TEST_THROTTLED;
    CHECK(!test_d04(dir, FALSE, TRUE, FALSE) && testStatuses == ++start && !lstrcmpA(testStatusLast, "{\"queued_batches\":2,\"last_error\":\"sync.failed\"}"));
    testReceipt = TEST_COUNT_ONLY;
    CHECK(!test_d04(dir, FALSE, TRUE, FALSE) && testStatuses == start);
    testReceipt = TEST_LOST;
    CHECK(!test_d04(dir, FALSE, TRUE, FALSE) && testStatuses == start && test_read(dir));
    CHECK(!test_contains(testDisk, "queued_batches") && !test_contains(testDisk, "last_error"));
    testStatusUnavailable = TRUE; testReceipt = TEST_MATCH;
    CHECK(test_d04(dir, TRUE, TRUE, FALSE) && testStatuses == ++start && !lstrcmpA(testStatusLast, "{\"queued_batches\":3}"));
    testStatusUnavailable = FALSE;
    CHECK(test_d04(dir, FALSE, TRUE, FALSE) && test_d04(dir, FALSE, TRUE, FALSE) && !test_read(dir));
    CHECK(testStatuses == start); /* lost status is never retransmitted */
    testStatusUnavailable = TRUE; testReceipt = TEST_LOST;
    CHECK(!test_d04(dir, TRUE, TRUE, FALSE) && testStatuses == ++start && test_read(dir));
    test_cold_process(dir, L"--d04-restart");
    testReceipt = TEST_MATCH; testStatusUnavailable = FALSE;
    testStatusReply = 403;
    CHECK(test_d04(dir, TRUE, TRUE, FALSE) && testStatuses == ++start && !test_read(dir));
    testStatusReply = 200;
    /* An exit/mode-switch may end the D04 actor during network I/O.
       It does not withdraw consent, purge an event, or change its receipt. */
    testStopActorOnPolicy = TRUE;
    CHECK(test_d04(dir, TRUE, TRUE, FALSE) && testStatuses == start && !test_read(dir));
    testStopActorOnPolicy = FALSE;
    CHECK(!testActor);
    testReceipt = TEST_LOST;
    CHECK(!test_d04(dir, TRUE, TRUE, FALSE) && testStatuses == start && test_read(dir));
    lstrcpyA(testOriginal, testLast);
    testActor = TRUE; testStopActorOnBatch = TRUE; testReceipt = TEST_UNAVAILABLE;
    CHECK(!test_d04(dir, FALSE, TRUE, FALSE) && testStatuses == start && !testActor);
    test_pending(dir);
    testStopActorOnBatch = FALSE; testReceipt = TEST_MATCH;
    CHECK(test_d04(dir, FALSE, TRUE, FALSE) && !test_read(dir) && testStatuses == start);
    testOriginal[0] = 0;
    testActor = TRUE;
    test_system_time(&observed);
    CHECK(cx_ordinary_receipts_pump_d04(dir, testBase, TEST_KEY, TEST_PROOF, TEST_D04_DEVICE, testConsent4,
        TEST_BROWSER, TEST_VERSION, &observed, test_keep, NULL, TRUE, NULL, test_no_event) && testStatuses == start);
    test_text("D04 actor cancellation during policy/batch: no status; lost event retried unchanged\r\n");
    /* Legacy, missing live guard, off-pin, policy/local denial or revocation cannot send D04. */
    CHECK(test_d04(dir, TRUE, FALSE, FALSE) && testStatuses == start);
    CHECK(cx_ordinary_receipts_pump_scoped(dir, testBase, TEST_KEY, TEST_PROOF, TEST_D04_DEVICE, testConsent4,
        TEST_BROWSER, TEST_VERSION, TRUE, test_keep, NULL) && testStatuses == start);
    CHECK(cx_ordinary_receipts_pump_d04(dir, testBase, TEST_KEY, TEST_PROOF, TEST_D04_DEVICE, testConsent4,
        TEST_BROWSER, TEST_VERSION, &observed, NULL, NULL, TRUE, test_actor, test_no_event) && testStatuses == start);
    testBase = TEST_BASE;
    CHECK(test_d04(dir, TRUE, TRUE, FALSE) && testStatuses == start);
    testBase = CX_D04_PROVIDER_ORIGIN;
    testPolicy = TEST_UNKNOWN;
    CHECK(!test_d04(dir, TRUE, TRUE, TRUE) && testStatuses == start);
    testPolicy = TEST_DISABLED;
    CHECK(!test_d04(dir, FALSE, TRUE, TRUE) && testStatuses == start);
    testPolicy = TEST_MATCH;
    CHECK(cx_ordinary_receipts_set_local_enabled(dir, FALSE));
    CHECK(!test_d04(dir, TRUE, TRUE, TRUE) && testStatuses == start);
    CHECK(cx_ordinary_receipts_set_local_enabled(dir, TRUE));
    InterlockedExchange(&testKeep, 0);
    CHECK(!test_d04(dir, FALSE, TRUE, TRUE) && testStatuses == start);
    InterlockedExchange(&testKeep, 1);
    testBase = TEST_BASE;
    test_text("D04: exact pending counts, bounded no-event, classified 429/503, offline drop, separate receipt and guards passed\r\n");
}

static BOOL test_ready_at(const WCHAR *dir, const FILETIME *observed) {
    return cx_ordinary_receipts_pump_d04(dir, TEST_BASE, TEST_KEY, TEST_PROOF, TEST_DEVICE,
        NULL, observed ? TEST_BROWSER : NULL, observed ? TEST_VERSION : NULL, observed,
        NULL, NULL, FALSE, NULL, NULL);
}

static void test_ready_clock(const WCHAR *dir) {
    const char *expected = "2026-11-28T01:02:03.456Z";
    char line[160], serialized[25];
    FILETIME observed, future;
    JT tokens[48];
    int entries, posts = testPosts;
    testAdvance = 0; test_system_time(&observed);
    testAdvance = 50000000ULL; test_system_time(&future);
    testPolicy = TEST_MATCH; testReceipt = TEST_LOST;
    CHECK(!test_ready_at(dir, &observed) && testPosts == posts + 1 && test_read(dir));
    lstrcpyA(testOriginal, testLast);
    testAdvance = 100000000ULL; testReceipt = TEST_MATCH;
    CHECK(test_ready_at(dir, NULL) && testPosts == posts + 2 && !test_read(dir));
    CHECK(jparse(testLast, lstrlenA(testLast), tokens, ARRAYSIZE(tokens)) > 0);
    entries = jkey(testLast, tokens, 0, "entries");
    CHECK(entries >= 0 && jstr(testLast, tokens, jkey(testLast, tokens, entries + 1, "time"),
        serialized, ARRAYSIZE(serialized)) && !lstrcmpA(expected, serialized));
    wsprintfA(line, "ready_observed=%s serialized_event_time=%s mock_dispatch_delay_ms=5000 receipts_confirmed=1\r\n",
        expected, serialized);
    test_text(line);
    testOriginal[0] = 0;
    testAdvance = 0; /* system clock moved behind the original observation */
    CHECK(!test_ready_at(dir, &future) && testPosts == posts + 2 && !test_read(dir));
    testAdvance = TEST_DAY; /* the prior observation reached its retention limit */
    CHECK(!test_ready_at(dir, &observed) && testPosts == posts + 2 && !test_read(dir));
    test_text("delayed event kept its observation time; retry unchanged; future and expired events never posted\r\n");
    testAdvance = 0; testReceipt = TEST_LOST;
}

#ifdef CX_OWNED_NATIVE_BROWSER_EXPORT
static BOOL test_native_browser_pump(const WCHAR *dir, const WCHAR *browser, const FILETIME *observed) {
    return cx_ordinary_receipts_pump_d04(dir, TEST_BASE, TEST_KEY, TEST_PROOF, TEST_NATIVE_BROWSER_EXPORT_HOST,
        testConsent4, browser, browser ? TEST_VERSION : NULL, observed, NULL, NULL, FALSE, NULL, NULL);
}

static void test_native_browser_export(const WCHAR *dir) {
    WCHAR browsers[2][CX_DEVICE_INSTANCE_CAP];
    char launches[2][37], expectedHost[CX_DEVICE_ID_CAP], expectedBrowser[129], observedBrowser[129];
    DWORD i, bytes;
    FILETIME ready;
    JT tokens[48];
    if (testNativeBrowserBridge) CHECK(GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_PIPE);
    CHECK(cx_or_ascii(TEST_NATIVE_BROWSER_EXPORT_HOST, expectedHost, sizeof(expectedHost)) && cx_or_uuid(expectedHost));
    CHECK(!test_native_browser_pump(dir, NULL, NULL) && !test_read(dir) && !testGets && !testPosts);
    for (i = 0; i < ARRAYSIZE(browsers); ++i) {
        CHECK(cx_device_instance_new(browsers[i], ARRAYSIZE(browsers[i])));
        CHECK(cx_or_ascii(browsers[i], expectedBrowser, sizeof(expectedBrowser)) && cx_or_uuid(expectedBrowser));
        testOriginal[0] = 0;
        test_system_time(&ready);
        testReceipt = TEST_LOST;
        CHECK(!test_native_browser_pump(dir, browsers[i], &ready) && testPosts == (int)(2 * i + 1) && test_read(dir));
        lstrcpyA(testOriginal, testLast);
        bytes = (DWORD)lstrlenA(testOriginal);
        testReceipt = TEST_MATCH;
        CHECK(test_native_browser_pump(dir, NULL, NULL) && testPosts == (int)(2 * i + 2) && !test_read(dir)
            && (DWORD)lstrlenA(testLast) == bytes && cx_or_equals(testLast, testOriginal, bytes));
        CHECK(jparse(testLast, (int)bytes, tokens, ARRAYSIZE(tokens)) > 0);
        CHECK(jeq(testLast, tokens, jkey(testLast, tokens, 0, "device_id"), expectedHost));
        CHECK(jstr(testLast, tokens, jkey(testLast, tokens, 0, "browser_id"), observedBrowser, ARRAYSIZE(observedBrowser))
            && !lstrcmpA(expectedBrowser, observedBrowser));
        CHECK(jstr(testLast, tokens, jkey(testLast, tokens, 0, "launch_id"), launches[i], ARRAYSIZE(launches[i]))
            && cx_or_uuid(launches[i]));
        CHECK(!test_contains(testLast, "synthetic-ordinary-api-key") && !test_contains(testLast, "agd_")
            && !test_contains(testLast, "ordinary-fixture.invalid"));
    }
    CHECK(lstrcmpW(browsers[0], browsers[1]) && lstrcmpA(launches[0], launches[1]));
    CHECK(!test_native_browser_pump(dir, NULL, NULL) && !test_read(dir) && testGets == 4 && testPosts == 4);
}
#endif

static BOOL test_remove_empty_dir(const WCHAR *dir) {
    WCHAR folder[MAX_PATH];
    wsprintfW(folder, L"%s\\diagnostics", dir);
    if (!RemoveDirectoryW(folder) && !cx_ordinary_missing(GetLastError())) return FALSE;
    return RemoveDirectoryW(dir);
}

void WINAPI OrdinaryReceiptsTestMain(void) {
    WCHAR temp[MAX_PATH], dir[MAX_PATH];
    WCHAR **argv;
    int argc, posts, i;
    BOOL readyClockOnly, policyHTTPOnly;
    static const TEST_RESULT mismatched[] = {TEST_OTHER_SCOPE, TEST_COUNT_ONLY, TEST_EXTRA_ID, TEST_WRONG_BATCH, TEST_WRONG_EVENT};

    CHECK(wsprintfW(testRequired, L"%S:4", CX_AUTO_DIAGNOSTIC_HASH) == 66);
    argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    CHECK(argv);
#ifdef CX_OWNED_NATIVE_BROWSER_EXPORT
    testNativeBrowserBridge = argc > 1 && !lstrcmpW(argv[1], L"--bridge-native-browser-batches");
    testNativeBrowserExport = testNativeBrowserBridge || (argc > 1 && !lstrcmpW(argv[1], L"--export-native-browser-batches"));
    if (testNativeBrowserExport)
        CHECK(argc == 3 && !lstrcmpW(argv[2], TEST_NATIVE_BROWSER_EXPORT_HOST));
#endif
    if (argc == 3 && !lstrcmpW(argv[1], L"--cold")) {
        test_cold(argv[2]);
        LocalFree(argv);
        ExitProcess(0);
    }
    if (argc == 3 && !lstrcmpW(argv[1], L"--required-restart")) {
        testBase = CX_D04_PROVIDER_ORIGIN; testReceipt = TEST_MATCH;
        CHECK(!cx_ordinary_receipts_local_enabled(argv[2]) && test_read(argv[2]));
        CHECK(test_generation(argv[2], testRequired, FALSE, TRUE, FALSE, NULL));
        CHECK(!test_read(argv[2]) && test_contains(testDisk, testLast) && !testStatuses && testPosts == 1 && !testUUID);
        CHECK(!cx_ordinary_receipts_local_enabled(argv[2]));
        LocalFree(argv); ExitProcess(0);
    }
    if (argc == 3 && !lstrcmpW(argv[1], L"--d04-restart")) {
        testBase = CX_D04_PROVIDER_ORIGIN; testReceipt = TEST_MATCH;
        CHECK(test_read(argv[2]) && test_d04(argv[2], FALSE, TRUE, FALSE));
        CHECK(!test_read(argv[2]) && !testStatuses && testPosts == 1 && !testUUID);
        test_text("D04 cold restart: restored exact event, no status replay\r\n");
        LocalFree(argv); ExitProcess(0);
    }
    if (argc == 3 && !lstrcmpW(argv[1], L"--new-consent")) {
        CHECK(test_read(argv[2]));
        testPolicy = TEST_MATCH;
        testReceipt = TEST_MATCH;
        CHECK(!test_consent_queue(argv[2], testConsent6, FALSE) && testPosts == 0 && testGets == 0 && !test_read(argv[2]));
        test_text("cold new consent discards an old pending packet without contacting transport\r\n");
        LocalFree(argv);
        ExitProcess(0);
    }
    if (argc == 3 && !lstrcmpW(argv[1], L"--off")) {
        CHECK(!cx_ordinary_receipts_local_enabled(argv[2]) && !test_run(argv[2], TRUE));
        CHECK(testGets == 0 && testPosts == 0 && !test_read(argv[2]));
        LocalFree(argv);
        ExitProcess(0);
    }
    readyClockOnly = argc == 2 && !lstrcmpW(argv[1], L"--ready-clock");
    policyHTTPOnly = argc == 2 && !lstrcmpW(argv[1], L"--policy-http");
#ifdef CX_OWNED_NATIVE_BROWSER_EXPORT
    CHECK(argc == 1 || readyClockOnly || policyHTTPOnly || testNativeBrowserExport);
#else
    CHECK(argc == 1 || readyClockOnly || policyHTTPOnly);
#endif
    LocalFree(argv);
    CHECK(GetTempPathW(ARRAYSIZE(temp), temp) > 0 && lstrlenW(temp) < MAX_PATH - 64);
    wsprintfW(dir, L"%sCX-ordinary-receipts-fixture-%u-%u", temp, GetCurrentProcessId(), GetTickCount());
    CHECK(CreateDirectoryW(dir, NULL));
    {
        WCHAR folder[MAX_PATH];
        wsprintfW(folder, L"%s\\diagnostics", dir);
        CHECK(cx_ordinary_receipts_local_enabled(dir) && cx_ordinary_receipts_discard(dir));
        CHECK(GetFileAttributesW(folder) == INVALID_FILE_ATTRIBUTES);
    }
#ifdef CX_OWNED_NATIVE_BROWSER_EXPORT
    if (testNativeBrowserExport) {
        test_native_browser_export(dir);
        CHECK(test_remove_empty_dir(dir));
        ExitProcess(0);
    }
#endif
    if (readyClockOnly) {
        test_ready_clock(dir);
        CHECK(test_remove_empty_dir(dir));
        ExitProcess(0);
    }
    if (policyHTTPOnly) {
        test_policy_http(dir);
        CHECK(test_remove_empty_dir(dir));
        ExitProcess(0);
    }

    CHECK(!test_run(dir, FALSE) && !test_read(dir) && testPosts == 0);
    testPolicy = TEST_UNKNOWN;
    CHECK(!test_run(dir, TRUE) && !test_read(dir) && testPosts == 0);
    testPolicy = TEST_BAD_POLICY;
    CHECK(!test_run(dir, TRUE) && !test_read(dir) && testPosts == 0);
    testPolicy = TEST_DENIED;
    CHECK(!test_run(dir, TRUE) && !test_read(dir) && testPosts == 0);
    testPolicy = TEST_DISABLED;
    CHECK(!test_run(dir, TRUE) && !test_read(dir) && testPosts == 0);

    testPolicy = TEST_MATCH;
    CHECK(!test_run(dir, TRUE) && testPosts == 1);
    lstrcpyA(testOriginal, testLast);
    test_pending(dir);
    for (i = 0; i < ARRAYSIZE(mismatched); ++i) {
        testReceipt = mismatched[i];
        posts = testPosts;
        CHECK(!test_run(dir, FALSE) && testPosts == posts + 1);
        test_pending(dir);
    }
    testPolicy = TEST_UNKNOWN;
    posts = testPosts;
    CHECK(!test_run(dir, TRUE) && testPosts == posts);
    test_pending(dir);
    test_cold_process(dir, L"--cold");
    testOriginal[0] = 0;

    testPolicy = TEST_MATCH;
    testReceipt = TEST_LOST;
    CHECK(!test_run(dir, TRUE) && test_read(dir));
    posts = testPosts;
    testPolicy = TEST_DISABLED;
    CHECK(!test_run(dir, TRUE) && !test_read(dir) && testPosts == posts);
    testPolicy = TEST_MATCH;
    CHECK(!test_run(dir, TRUE) && test_read(dir));
    testReceipt = TEST_DENIED;
    CHECK(!test_run(dir, FALSE) && !test_read(dir));

    testReceipt = TEST_LOST;
    CHECK(!test_run(dir, TRUE) && test_read(dir));
    i = testGets;
    posts = testPosts;
    CHECK(cx_ordinary_receipts_discard(dir) && !test_read(dir));
    CHECK(testPosts == posts && testGets == i);

    CHECK(!test_run(dir, TRUE) && test_read(dir));
    posts = testPosts;
    testAdvance = TEST_DAY;
    CHECK(!test_run(dir, FALSE) && !test_read(dir) && testPosts == posts);
    testAdvance = 0;

    CHECK(!test_run(dir, TRUE) && test_read(dir));
    posts = testPosts;
    testAuth = L"Bearer synthetic-foreign-account";
    CHECK(!cx_ordinary_receipts_pump(dir, TEST_BASE, L"synthetic-foreign-account", TEST_PROOF, TEST_DEVICE,
        NULL, NULL, FALSE) && !test_read(dir) && testPosts == posts);
    testAuth = TEST_AUTH;
    CHECK(!test_run(dir, TRUE) && test_read(dir));
    posts = testPosts;
    testBase = L"https://other-fixture.invalid/tenant";
    CHECK(!cx_ordinary_receipts_pump(dir, testBase, TEST_KEY, TEST_PROOF, TEST_DEVICE, NULL, NULL, FALSE)
        && !test_read(dir) && testPosts == posts);
    testBase = TEST_BASE;
    CHECK(!test_run(dir, TRUE) && test_read(dir));
    posts = testPosts;
    CHECK(!cx_ordinary_receipts_pump(dir, TEST_BASE, TEST_KEY, TEST_PROOF, L"foreign-device", NULL, NULL, FALSE)
        && !test_read(dir) && testPosts == posts);

    CHECK(!test_run(dir, TRUE) && test_read(dir));
    lstrcpyA(testOriginal, testLast);
    for (i = 0; i < 68; ++i) CHECK(!test_run(dir, TRUE));
    CHECK(test_read(dir));
    for (i = 0, posts = 0; testDisk[i]; ++i) if (testDisk[i] == '\n') ++posts;
    CHECK(posts == 65);
    testPolicy = TEST_DENIED;
    CHECK(!test_run(dir, FALSE) && !test_read(dir));
    test_local_controls(dir);
    testPolicy = TEST_MATCH; testReceipt = TEST_LOST;
    CHECK(!test_consent_queue(dir, testConsent4, TRUE) && test_read(dir));
    {
        WCHAR path[MAX_PATH];
        HANDLE noDeleteShare;
        wsprintfW(path, L"%s\\%s", dir, TEST_OUTBOX);
        noDeleteShare = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, NULL);
        CHECK(noDeleteShare != INVALID_HANDLE_VALUE);
        CHECK(!cx_ordinary_receipts_discard(dir)); /* disk purge failed during withdrawal */
        CHECK(CloseHandle(noDeleteShare));
    }
    test_cold_process(dir, L"--new-consent");
    test_d04_status(dir);
    test_required_notice(dir);
    test_ready_clock(dir);
    test_policy_http(dir);
    CHECK(test_remove_empty_dir(dir));
    test_text("ordinary native receipts: policy, fixed safe data, exact receipts, cold retry, denial, scope, 24h and cap passed\r\n");
    ExitProcess(0);
}
