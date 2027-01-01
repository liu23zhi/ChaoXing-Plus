/* Compile the actual host injection code against a deterministic CDP transport. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
DWORD WINAPI test_tick_count(void);
#define GetTickCount test_tick_count
#define proc_port_owner test_port_owner
#define proc_port_owner_ex test_port_owner_ex
#define proc_alive test_proc_alive
#define WinMain HostWinMain
#define WinMainCRTStartup HostMainCRTStartup
#include "../host.c"
#undef WinMain
#undef WinMainCRTStartup

static DWORD calls, failures, failedChecks, ids[32];
static char methods[33];
static char response[256];
static DWORD scriptReplyMode;
/* t95：最后一次 net_ws_send_text 的原文，用来断言 eval 里是否带了 "contextId":N。 */
static char lastCommand[4096];
static DWORD lastCommandLength;
static BOOL emitRequest;
static BOOL targetFixture, ownerAllowed, mockClientAlive;
static DWORD ownerChecks, httpCalls, openCalls, closeCalls, fakeTick;
static DWORD httpBudget, httpAdvance;
static BOOL httpExitClient;
static DWORD openBudget, openAdvance;
static BOOL openExitClient;
static DWORD cancelReadMode;
static BOOL multipleTargets;
static CX_PORT_OWNER_REASON mockOwnerReason;
static const char *mockVersion;

DWORD WINAPI test_tick_count(void) { return fakeTick; }
BOOL test_proc_alive(DWORD pid) { (void)pid; return mockClientAlive; }
BOOL test_port_owner(USHORT port, DWORD rootPid, DWORD *owner, WCHAR *error, DWORD cap) {
    (void)port; (void)rootPid;
    ++ownerChecks;
    *owner = ownerAllowed ? 123 : 0;
    if (!ownerAllowed) h_error(error, cap, L"fixture listener ownership changed");
    return ownerAllowed;
}
BOOL test_port_owner_ex(USHORT port, DWORD rootPid, DWORD *owner, CX_PORT_OWNER_REASON *reason, WCHAR *error, DWORD cap) {
    BOOL ok = test_port_owner(port, rootPid, owner, error, cap);
    if (reason) *reason = ok ? CX_PORT_OWNER_VERIFIED : mockOwnerReason;
    /* Simulate elapsed work without sleeping in the deterministic endpoint loop. */
    if (!ok) fakeTick += 1000;
    return ok;
}

static void check(const char *name, BOOL passed) {
    h_print_utf8(passed ? "\nPASS " : "\nFAIL ");
    h_print_utf8(name);
    h_print_utf8("\n");
    if (!passed) ++failedChecks;
}

BOOL net_ws_send_text(NET_WS *ws, const char *text, DWORD length, WCHAR *error, DWORD cap) {
    JT tokens[32];
    WCHAR expression[1024];
    DWORD at = 0, n = 0, id, value;
    char digits[16];
    int params, token;
    const char *tail;
    (void)ws; (void)error; (void)cap;
    if (emitRequest) { h_print_utf8(text); h_print_utf8("\n"); }
    /* t95：捕获最近一次发出的 CDP 命令原文，供断言 eval 是否带 "contextId"。
       只做 memcpy 截断保存，不影响原有逻辑。 */
    {
        DWORD copy = length < (DWORD)(sizeof(lastCommand) - 1) ? length : (DWORD)(sizeof(lastCommand) - 1);
        CopyMemory(lastCommand, text, copy);
        lastCommand[copy] = 0;
        lastCommandLength = copy;
    }
    if (calls >= 32 || jparse(text, (int)length, tokens, 32) <= 0) return FALSE;
    id = (DWORD)jint(text, tokens, jkey(text, tokens, 0, "id"), -1);
    params = jkey(text, tokens, 0, "params");
    token = jkey(text, tokens, params, "expression");
    if (!emitRequest && !targetFixture && !jwstr(text, tokens, token, expression, 1024)) return FALSE;
    ids[calls] = id;
    methods[calls] = !emitRequest && !targetFixture && expression[0] == L'(' ? 'S' : 'R';
    methods[++calls] = 0;
    response[at++] = '{'; response[at++] = '"'; response[at++] = 'i';
    response[at++] = 'd'; response[at++] = '"'; response[at++] = ':';
    value = id;
    do { digits[n++] = (char)('0' + value % 10); value /= 10; } while (value);
    while (n) response[at++] = digits[--n];
    tail = calls <= failures ? ",\"error\":{\"message\":\"forced rejection\"}}" : ",\"result\":{\"result\":{\"type\":\"boolean\",\"value\":true}}}";
    if (targetFixture) {
        tail = jeq(text, tokens, jkey(text, tokens, 0, "method"), "Page.getFrameTree")
            ? ",\"result\":{\"frameTree\":{\"frame\":{\"id\":\"top\",\"url\":\"https://a.chaoxing.com/exam-ans/\"}}}}"
            : ",\"result\":{}}";
    }
    if (calls > failures && methods[calls - 1] == 'S') {
        if (scriptReplyMode == 1) tail = ",\"result\":{\"result\":{\"type\":\"boolean\",\"value\":false}}}";
        else if (scriptReplyMode == 2) tail = ",\"result\":{\"result\":{\"type\":\"undefined\"}}}";
        else if (scriptReplyMode == 3) tail = ",\"result\":{\"exceptionDetails\":{\"text\":\"script fixture threw\"}}}";
        else if (scriptReplyMode == 4) tail = ",\"result\":{\"result\":{\"type\":\"string\",\"value\":\"true\"}}}";
    }
    while (*tail) response[at++] = *tail++;
    response[at] = 0;
    return TRUE;
}

static BOOL transportErrorMode;
int net_ws_read(NET_WS *ws, char **text, DWORD *length, WCHAR *error, DWORD cap) {
    (void)ws; (void)error; (void)cap;
    if (transportErrorMode) { *text = NULL; *length = 0; return -1; }
    *length = (DWORD)h_len(response);
    *text = (char *)HeapAlloc(GetProcessHeap(), 0, *length + 1);
    if (!*text) return -1;
    CopyMemory(*text, response, *length + 1);
    return 1;
}
int net_ws_read_timeout(NET_WS *ws, char **text, DWORD *length, DWORD timeout, WCHAR *error, DWORD cap) {
    if (cancelReadMode && ((cancelReadMode <= 2 && timeout) || (cancelReadMode > 2 && !timeout))) {
        if (cancelReadMode & 1) fakeTick = h_started + h_duration;
        else mockClientAlive = FALSE;
        return timeout ? 0 : -1;
    }
    return net_ws_read(ws, text, length, error, cap);
}

void net_free(void *memory) { HeapFree(GetProcessHeap(), 0, memory); }
NET_WS *net_ws_open(USHORT port, const char *url, WCHAR *error, DWORD cap) {
    (void)port; (void)url; (void)error; (void)cap;
    ++openCalls;
    fakeTick += openAdvance;
    if (openExitClient) mockClientAlive = FALSE;
    return targetFixture ? (NET_WS *)1 : NULL;
}
NET_WS *net_ws_open_timeout(USHORT port, const char *url, DWORD timeoutMs, WCHAR *error, DWORD cap) {
    openBudget = timeoutMs;
    return net_ws_open(port, url, error, cap);
}
void net_ws_close(NET_WS *ws) { (void)ws; ++closeCalls; }
BOOL net_http_get(USHORT port, const char *path, char **body, DWORD *length, WCHAR *error, DWORD cap) {
    const char *fixture = lstrcmpA(path, "/json/version") == 0 ? (mockVersion ? mockVersion : "{\"Browser\":\"Chrome/75.0.3770.100\"}")
        : multipleTargets
            ? "[{\"id\":\"first-page\",\"type\":\"page\",\"url\":\"https://a.chaoxing.com/exam-ans/\",\"webSocketDebuggerUrl\":\"ws://127.0.0.1:38100/devtools/page/first\"},{\"id\":\"second-page\",\"type\":\"page\",\"url\":\"https://a.chaoxing.com/exam-ans/\",\"webSocketDebuggerUrl\":\"ws://127.0.0.1:38100/devtools/page/second\"}]"
            : "[{\"id\":\"owned-page\",\"type\":\"page\",\"url\":\"https://a.chaoxing.com/exam-ans/\",\"webSocketDebuggerUrl\":\"ws://127.0.0.1:38100/devtools/page/owned-page\"}]";
    (void)port; (void)error; (void)cap;
    ++httpCalls;
    if (!targetFixture) return FALSE;
    *length = (DWORD)h_len(fixture);
    *body = (char *)HeapAlloc(GetProcessHeap(), 0, *length + 1);
    if (!*body) return FALSE;
    CopyMemory(*body, fixture, *length + 1);
    return TRUE;
}
BOOL net_http_get_timeout(USHORT port, const char *path, char **body, DWORD *length,
                          DWORD timeoutMs, WCHAR *error, DWORD cap) {
    BOOL ok;
    httpBudget = timeoutMs;
    ok = net_http_get(port, path, body, length, error, cap);
    fakeTick += httpAdvance;
    if (httpExitClient) mockClientAlive = FALSE;
    return ok;
}

static void test_http_deadline_budget(void) {
    WCHAR error[HOST_ERROR_CAP];
    char *body = NULL;
    DWORD length = 0;
    BOOL ok;
    targetFixture = TRUE; mockClientAlive = TRUE; ownerAllowed = TRUE;
    h_client_pid = 123; h_current_page = NULL; h_task_pending = FALSE;
    h_started = 1000; h_duration = 100; fakeTick = 1050;
    httpCalls = httpBudget = httpAdvance = 0; httpExitClient = FALSE;
    ok = h_http_get(38100, "/json/version", 5000, &body, &length, error, HOST_ERROR_CAP);
    check("HTTP transport receives only the remaining run budget", ok && httpBudget == 50 && body != NULL);
    net_free(body); body = NULL; length = 0;
    httpAdvance = 50;
    ok = h_http_get(38100, "/json/version", 5000, &body, &length, error, HOST_ERROR_CAP);
    check("late HTTP response is discarded at the run deadline", !ok && !body && !length);
    httpCalls = 0;
    ok = h_http_get(38100, "/json/version", 5000, &body, &length, error, HOST_ERROR_CAP);
    check("expired run budget performs no HTTP request", !ok && httpCalls == 0);
    cx_options_init(&h_base_options); h_base_options.debugTimeoutMs = 1000;
    h_started = fakeTick = 1000; h_duration = 5000;
    httpCalls = 0; httpAdvance = 1000;
    ok = h_watch_targets(38100, &h_base_options, "true;", 5, "true;", 5, "body{}", 6, "true;", 5, error, HOST_ERROR_CAP);
    check("late version response cannot pass the endpoint deadline", !ok && httpCalls == 1 && httpBudget == 1000
        && lstrcmpA(h_report.stopReason, "endpoint-unavailable") == 0);
    h_started = fakeTick = 1000; h_duration = 50;
    httpCalls = 0; httpAdvance = 50;
    ok = h_watch_targets(38100, &h_base_options, "true;", 5, "true;", 5, "body{}", 6, "true;", 5, error, HOST_ERROR_CAP);
    check("run expiry before endpoint has a distinct stop reason", !ok && httpCalls == 1 && httpBudget == 50
        && lstrcmpA(h_report.stopReason, "duration-before-endpoint") == 0);
    h_started = fakeTick = 1000; h_duration = 5000; mockClientAlive = TRUE;
    httpCalls = 0; httpAdvance = 0; httpExitClient = TRUE;
    ok = h_watch_targets(38100, &h_base_options, "true;", 5, "true;", 5, "body{}", 6, "true;", 5, error, HOST_ERROR_CAP);
    check("owned client exit before endpoint is not reported as timeout", !ok && httpCalls == 1
        && lstrcmpA(h_report.stopReason, "client-exit-before-endpoint") == 0);
    httpExitClient = FALSE; mockClientAlive = TRUE;
    httpAdvance = 0; targetFixture = FALSE; h_client_pid = 0; h_duration = 0;
}

static void test_endpoint_probe(void) {
    WCHAR error[HOST_ERROR_CAP];
    DWORD i;
    BOOL ok;
    const CX_PORT_OWNER_REASON ownerReasons[] = { CX_PORT_OWNER_NO_LISTENER, CX_PORT_OWNER_NOT_OWNED,
        CX_PORT_OWNER_QUERY_FAILED, CX_PORT_OWNER_BINDING_REJECTED };
    const CX_ENDPOINT_REASON expected[] = { CX_ENDPOINT_NO_LISTENER, CX_ENDPOINT_LISTENER_NOT_OWNED,
        CX_ENDPOINT_LISTENER_QUERY_FAILED, CX_ENDPOINT_LISTENER_BINDING_REJECTED };
    const char *names[] = { "endpoint probe distinguishes no listener", "endpoint probe distinguishes foreign ownership",
        "endpoint probe distinguishes listener query failure", "endpoint probe distinguishes rejected binding" };
    cx_options_init(&h_base_options); h_base_options.quiet = TRUE; h_base_options.debugTimeoutMs = 1000;
    targetFixture = TRUE; mockClientAlive = TRUE; h_client_pid = 123;
    h_current_page = NULL; h_task_pending = FALSE; h_duration = 0;
    ownerAllowed = FALSE;
    for (i = 0; i < 4; ++i) {
        h_zero(&h_report, sizeof(h_report)); fakeTick = h_started = 1000;
        httpCalls = openCalls = ownerChecks = 0; mockOwnerReason = ownerReasons[i];
        ok = h_watch_targets(38100, &h_base_options, "true;", 5, "true;", 5, "body{}", 6, "true;", 5, error, HOST_ERROR_CAP);
        check(names[i], !ok && !httpCalls && !openCalls && ownerChecks == 1
            && h_report.endpointProbe.attempts == 1 && h_report.endpointProbe.lastReason == expected[i]
            && h_report.endpointProbe.reasonCounts[expected[i]] == 1 && h_report.endpointProbe.elapsedMs == 1000
            && !h_report.endpointProbe.ownershipVerified && !h_report.endpointProbe.versionResponseReceived
            && lstrcmpA(h_report.stopReason, "endpoint-unavailable") == 0);
    }
    ownerAllowed = TRUE; fakeTick = h_started = 1000; h_duration = 50;
    targetFixture = FALSE; httpAdvance = 50; httpCalls = 0;
    ok = h_watch_targets(38100, &h_base_options, "true;", 5, "true;", 5, "body{}", 6, "true;", 5, error, HOST_ERROR_CAP);
    check("endpoint probe retains HTTP failure beside duration stop reason", !ok && httpCalls == 1
        && h_report.endpointProbe.lastReason == CX_ENDPOINT_HTTP_FAILED && h_report.endpointProbe.ownershipVerified
        && h_report.endpointProbe.listenerSeen && !h_report.endpointProbe.versionResponseReceived
        && lstrcmpA(h_report.stopReason, "duration-before-endpoint") == 0);
    targetFixture = TRUE; httpAdvance = 0; h_duration = 0;
    mockVersion = "{\"Browser\":75}"; fakeTick = h_started = 1000;
    ok = h_watch_targets(38100, &h_base_options, "true;", 5, "true;", 5, "body{}", 6, "true;", 5, error, HOST_ERROR_CAP);
    check("endpoint probe separates invalid version from browser mismatch", !ok
        && h_report.endpointProbe.lastReason == CX_ENDPOINT_INVALID_VERSION && h_report.endpointProbe.versionResponseReceived
        && lstrcmpA(h_report.stopReason, "browser-mismatch") == 0);
    mockVersion = "{\"Browser\":\"Other/75\"}"; fakeTick = h_started = 1000;
    ok = h_watch_targets(38100, &h_base_options, "true;", 5, "true;", 5, "body{}", 6, "true;", 5, error, HOST_ERROR_CAP);
    check("endpoint probe records valid but mismatched browser", !ok
        && h_report.endpointProbe.lastReason == CX_ENDPOINT_BROWSER_MISMATCH
        && h_report.endpointProbe.reasonCounts[CX_ENDPOINT_BROWSER_MISMATCH] == 1);
    mockVersion = NULL; targetFixture = FALSE; h_client_pid = 0; h_duration = 0;
}

static void test_upgrade_deadline_budget(void) {
    H_NATIVE_PAGE *page;
    WCHAR error[HOST_ERROR_CAP];
    BOOL ok;
    DWORD mode;
    page = (H_NATIVE_PAGE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(H_NATIVE_PAGE));
    if (!page) { check("upgrade fixture allocation", FALSE); return; }
    cx_options_init(&h_base_options); h_base_options.quiet = TRUE;
    targetFixture = TRUE; mockClientAlive = TRUE; ownerAllowed = TRUE;
    h_client_pid = 123; h_current_page = NULL; h_task_pending = FALSE;
    h_started = 1000; h_duration = 100; fakeTick = 1050;
    openCalls = openBudget = openAdvance = closeCalls = calls = failures = 0;
    openExitClient = FALSE;
    lstrcpynA(page->url, "https://a.chaoxing.com/exam-ans/", sizeof(page->url));
    lstrcpynA(page->websocket, "ws://127.0.0.1:38100/devtools/page/fixture", sizeof(page->websocket));
    ok = h_page_open(page, 38100, &h_base_options, "true;", 5, error, HOST_ERROR_CAP);
    check("WebSocket Upgrade receives only the remaining run budget", ok && openBudget == 50 && page->state && page->ws);
    h_page_close(page);
    for (mode = 0; mode < 2; ++mode) {
        fakeTick = 1050; mockClientAlive = TRUE;
        openAdvance = mode ? 0 : 50; openExitClient = mode != 0;
        openCalls = closeCalls = calls = 0;
        ok = h_page_open(page, 38100, &h_base_options, "true;", 5, error, HOST_ERROR_CAP);
        check(mode ? "client exit during Upgrade leaves no session or CDP command" : "late Upgrade leaves no session or CDP command",
            !ok && openCalls == 1 && closeCalls == 1 && calls == 0 && !page->state && !page->ws && !h_current_page);
    }
    fakeTick = 1100; mockClientAlive = TRUE; openAdvance = 0; openExitClient = FALSE; openCalls = 0;
    ok = h_page_open(page, 38100, &h_base_options, "true;", 5, error, HOST_ERROR_CAP);
    check("expired run budget performs no WebSocket Upgrade", !ok && openCalls == 0 && !page->state && !page->ws);
    HeapFree(GetProcessHeap(), 0, page);
    openAdvance = 0; openExitClient = FALSE; targetFixture = FALSE; h_client_pid = 0; h_duration = 0;
}

static void prepare_stop_fixture(DWORD mode) {
    cx_options_init(&h_base_options);
    h_base_options.quiet = TRUE;
    targetFixture = TRUE; ownerAllowed = TRUE; mockClientAlive = TRUE;
    ownerChecks = httpCalls = openCalls = closeCalls = calls = failures = 0;
    h_zero(&h_report, sizeof(h_report));
    h_client_pid = 123; h_started = 1000; h_duration = 100; fakeTick = 1000;
    h_current_page = NULL; h_task_pending = FALSE; h_current_context = 0;
    cancelReadMode = mode; multipleTargets = FALSE;
}

static void test_normal_stop_cancellation(void) {
    const char created[] = "{\"method\":\"Runtime.executionContextCreated\",\"params\":{\"context\":{\"id\":1,\"origin\":\"https://a.chaoxing.com\",\"auxData\":{\"isDefault\":true,\"frameId\":\"top\"}}}}";
    H_NATIVE_PAGE *pages;
    WCHAR error[HOST_ERROR_CAP];
    DWORD mode;
    BOOL pumped, watched;
    for (mode = 1; mode <= 2; ++mode) {
        prepare_stop_fixture(mode);
        pages = (H_NATIVE_PAGE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(H_NATIVE_PAGE) * HOST_MAX_PAGES);
        if (!pages) { check("stop fixture allocation", FALSE); return; }
        pages[0].state = cx_session_create("https://a.chaoxing.com/exam-ans/", TRUE, TRUE);
        if (!pages[0].state) { HeapFree(GetProcessHeap(), 0, pages); check("stop session allocation", FALSE); return; }
        pages[0].ws = (NET_WS *)1; pages[0].nextId = 1;
        cx_session_feed(pages[0].state, created, sizeof(created) - 1);
        pumped = h_page_pump(&pages[0], &h_base_options, "true;", 5, "true;", 5, "body{}", 6, error, HOST_ERROR_CAP);
        check(mode == 1 ? "duration cancellation does not count an injection error" : "client exit cancellation does not count an injection error",
            pumped && calls == 1 && cx_session_stats(pages[0].state)->errors == 0 && h_report.errors == 0 && !h_task_pending);
        h_page_close(&pages[0]); HeapFree(GetProcessHeap(), 0, pages);

        prepare_stop_fixture(mode); multipleTargets = TRUE;
        pages = (H_NATIVE_PAGE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(H_NATIVE_PAGE) * HOST_MAX_PAGES);
        if (!pages) { check("cancelled targets allocation", FALSE); return; }
        h_targets_refresh(pages, 38100, &h_base_options, "true;", 5, error, HOST_ERROR_CAP);
        check(mode == 1 ? "duration cancellation stops target opens without errors or retries" : "client exit cancellation stops target opens without errors or retries",
            openCalls == 1 && calls == 1 && h_report.errors == 0 && !pages[0].retryAt && !pages[1].retryAt);
        h_page_close(&pages[0]); h_page_close(&pages[1]); HeapFree(GetProcessHeap(), 0, pages);
    }
    for (mode = 3; mode <= 4; ++mode) {
        prepare_stop_fixture(mode); h_base_options.extensionEnabled = FALSE;
        watched = h_watch_targets(38100, &h_base_options, "true;", 5, "true;", 5, "body{}", 6, "true;", 5, error, HOST_ERROR_CAP);
        check(mode == 3 ? "duration read closure does not count a transport error" : "client exit read closure does not count a transport error",
            watched && h_report.errors == 0 && openCalls == 1 && closeCalls == 1);
    }
    cancelReadMode = 0; multipleTargets = FALSE; targetFixture = FALSE;
    h_client_pid = 0; h_duration = 0; h_current_page = NULL; h_task_pending = FALSE;
}

static BOOL write_config_fixture(const WCHAR *path, const char *text) {
    HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD written = 0, length = (DWORD)h_len(text);
    BOOL ok;
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    ok = WriteFile(file, text, length, &written, NULL) && written == length;
    CloseHandle(file); return ok;
}
static BOOL config_fixture_keeps_page(void) {
    JT tokens[64];
    return h_config && jparse(h_config->current, (int)h_config->currentLength, tokens, 64) > 0
        && jeq(h_config->current, tokens, jkey(h_config->current, tokens, 0, "common.settings.fixture"), "page");
}
static void test_config_write_conflict(void) {
    typedef struct { WCHAR temporary[1024], directory[1024], file[1024]; H_NATIVE_PAGE pages[HOST_MAX_PAGES]; } FIXTURE;
    const char initial[] = "{\"settings\":{\"common.settings.fixture\":\"initial\"}}";
    const char external[] = "{\"settings\":{\"common.settings.fixture\":\"external\"}}";
    const char patch[] = "{\"common.settings.fixture\":\"page\"}";
    FIXTURE *fixture = (FIXTURE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(FIXTURE));
    WCHAR error[256]; HANDLE lock = INVALID_HANDLE_VALUE;
    BOOL prepared = FALSE;
    if (!fixture) { check("configuration conflict fixture allocates", FALSE); return; }
    if (!GetTempPathW(1024, fixture->temporary) || !GetTempFileNameW(fixture->temporary, L"cxc", 0, fixture->directory)) goto done;
    if (!DeleteFileW(fixture->directory) || !CreateDirectoryW(fixture->directory, NULL)) goto done;
    lstrcpyW(fixture->file, fixture->directory); lstrcatW(fixture->file, L"\\config.json");
    lstrcpyW(h_exe_path, fixture->directory); lstrcatW(h_exe_path, L"\\host.exe");
    if (!write_config_fixture(fixture->file, initial)) goto done;
    cx_options_init(&h_base_options); cx_options_init(&h_cli_options); cx_options_init(&h_json_options);
    lstrcpyW(h_base_options.configPath, fixture->file); h_base_options.configPathSet = TRUE;
    lstrcpyW(h_cli_options.configPath, fixture->file); h_cli_options.configPathSet = TRUE;
    if (!cx_options_apply_json_utf8(&h_base_options, initial, sizeof(initial) - 1, error, 256)) goto done;
    h_client_pid = 0; h_duration = 0; h_task_pending = FALSE; fakeTick = 1000;
    if (!h_config_begin(&h_base_options, error, 256)) goto done;
    h_config_queue(patch, sizeof(patch) - 1); h_config_tick(fixture->pages);
    if (!write_config_fixture(fixture->file, external)) goto done;
    lock = CreateFileW(fixture->file, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (lock == INVALID_HANDLE_VALUE) goto done;
    prepared = TRUE; h_config->pollAt = 0; fakeTick = 3000;
    h_config_tick(fixture->pages);
    check("failed config write cannot discard the newer in-memory page settings",
        h_config->dirtySet && config_fixture_keeps_page());
    CloseHandle(lock); lock = INVALID_HANDLE_VALUE; h_config->pollAt = 0; fakeTick = 5000;
    h_config_tick(fixture->pages);
    check("config reload resumes after the pending page patch is saved",
        !h_config->dirtySet && config_fixture_keeps_page());
done:
    check("configuration conflict fixture prepares real file replacement failure", prepared);
    if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
    h_config_close();
    if (fixture->file[0]) DeleteFileW(fixture->file);
    if (fixture->directory[0]) RemoveDirectoryW(fixture->directory);
    h_exe_path[0] = 0;
    HeapFree(GetProcessHeap(), 0, fixture);
}

static void test_owned_target_refresh(void) {
    H_NATIVE_PAGE *pages = (H_NATIVE_PAGE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(H_NATIVE_PAGE) * HOST_MAX_PAGES);
    WCHAR error[HOST_ERROR_CAP];
    DWORD beforeHttp, beforeOpen, beforeClose, beforeOwner;
    BOOL refreshed;
    if (!pages) { check("ownership fixture allocation", FALSE); return; }
    cx_options_init(&h_base_options);
    h_base_options.quiet = TRUE;
    targetFixture = TRUE; ownerAllowed = TRUE; mockClientAlive = TRUE;
    ownerChecks = httpCalls = openCalls = closeCalls = calls = failures = 0;
    h_client_pid = 123; h_duration = 0; h_task_pending = FALSE; fakeTick = 1000;
    refreshed = h_targets_refresh(pages, 38100, &h_base_options, "true;", 5, error, HOST_ERROR_CAP);
    check("initial verified ownership opens the target", refreshed && httpCalls == 1 && openCalls == 1 && pages[0].ws != NULL);
    check("target discovery and opening each verify ownership", ownerChecks >= 2);
    beforeHttp = httpCalls; beforeOpen = openCalls; beforeClose = closeCalls;
    ownerAllowed = FALSE;
    refreshed = h_targets_refresh(pages, 38100, &h_base_options, "true;", 5, error, HOST_ERROR_CAP);
    check("ownership change rejects refresh before any HTTP or WS", !refreshed && httpCalls == beforeHttp && openCalls == beforeOpen);
    check("ownership change closes the previous page session", pages[0].ws == NULL && pages[0].state == NULL && closeCalls == beforeClose + 1);
    h_page_close(&pages[0]);
    h_zero(&pages[0], sizeof(pages[0]));
    beforeOpen = openCalls;
    check("direct page reconnect rejects changed ownership before WS", !h_page_open(&pages[0], 38100, &h_base_options, "true;", 5, error, HOST_ERROR_CAP) && openCalls == beforeOpen);
    h_page_close(&pages[0]);
    h_zero(&pages[0], sizeof(pages[0]));
    h_client_pid = 0; h_base_options.attachPortSet = TRUE;
    beforeOwner = ownerChecks; beforeOpen = openCalls;
    refreshed = h_targets_refresh(pages, 38100, &h_base_options, "true;", 5, error, HOST_ERROR_CAP);
    check("explicit attach mode permits the debug ownership exception", refreshed && ownerChecks == beforeOwner && openCalls == beforeOpen + 1 && pages[0].ws != NULL);
    h_page_close(&pages[0]);
    h_zero(&pages[0], sizeof(pages[0]));
    h_client_pid = 123; h_base_options.attachPortSet = FALSE; ownerAllowed = TRUE;
    fakeTick = 0x90000000UL; beforeOpen = openCalls;
    refreshed = h_targets_refresh(pages, 38100, &h_base_options, "true;", 5, error, HOST_ERROR_CAP);
    check("zero retry deadline allows first connection with high TickCount", refreshed && openCalls == beforeOpen + 1 && pages[0].ws != NULL);
    h_page_close(&pages[0]);
    HeapFree(GetProcessHeap(), 0, pages);
    targetFixture = FALSE; h_client_pid = 0; h_current_page = NULL; h_task_pending = FALSE;
}

static BOOL run_replies(const WCHAR *strategy, DWORD retries, DWORD failCount, DWORD replyMode, DWORD *nextId) {
    WCHAR error[HOST_ERROR_CAP];
    calls = 0; methods[0] = 0; failures = failCount; scriptReplyMode = replyMode;
    return h_inject_asset(NULL, nextId, strategy, retries, "window.test=1;", 14, error, HOST_ERROR_CAP);
}
static BOOL run(const WCHAR *strategy, DWORD retries, DWORD failCount, DWORD *nextId) {
    return run_replies(strategy, retries, failCount, 0, nextId);
}

static void emit_script_expression(void) {
    int argc, length;
    WCHAR **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    char source[1024];
    WCHAR error[HOST_ERROR_CAP];
    if (!argv || argc < 3) ExitProcess(2);
    length = WideCharToMultiByte(CP_UTF8, 0, argv[2], -1, source, sizeof(source), NULL, NULL);
    LocalFree(argv);
    if (length <= 0) ExitProcess(2);
    emitRequest = TRUE;
    ExitProcess(h_inject_source(NULL, 1, source, (DWORD)length - 1, error, HOST_ERROR_CAP) ? 0 : 1);
}

static void emit_page_setup(void) {
    char *style = NULL, *bootstrap = NULL;
    DWORD styleLength, bootstrapLength, id = 1;
    WCHAR error[HOST_ERROR_CAP];
    BOOL ok;
    cx_options_init(&h_base_options);
    h_base_options.panelEnabled = FALSE;
    h_base_options.panelEnabledSet = TRUE;
    if (!cx_asset_load(L"sweetalert2.min.css", NULL, &style, &styleLength, error, HOST_ERROR_CAP)
        || !cx_asset_load(L"windows-bootstrap.js", NULL, &bootstrap, &bootstrapLength, error, HOST_ERROR_CAP)) ExitProcess(2);
    emitRequest = TRUE;
    ok = h_set_page_config(NULL, &id, &h_base_options, style, styleLength, FALSE, error, HOST_ERROR_CAP)
        && h_inject_runtime(NULL, id, bootstrap, bootstrapLength, error, HOST_ERROR_CAP);
    HeapFree(GetProcessHeap(), 0, style);
    HeapFree(GetProcessHeap(), 0, bootstrap);
    ExitProcess(ok ? 0 : 1);
}

/* 管道 CDP 传输在注入测试里不需要真实行为，提供最小替身以便链接 host.c。 */
BOOL net_pipe_send_frame(HANDLE writeHandle, const char *payload, DWORD length) {
    (void)writeHandle; (void)payload; (void)length;
    return FALSE;
}

int net_pipe_recv_frame(HANDLE readHandle, char **payload, DWORD *length, DWORD timeoutMs) {
    (void)readHandle; (void)timeoutMs;
    if (payload) *payload = NULL;
    if (length) *length = 0;
    return -1;
}
/* ---- auto 分派与注入判据（离线，不启动客户端） ---- */
static BOOL write_pe_with_section(const WCHAR *path, const char *sectionName) {
    HANDLE file;
    IMAGE_DOS_HEADER dos;
    IMAGE_NT_HEADERS nt;
    IMAGE_SECTION_HEADER section;
    DWORD written = 0, i;
    BOOL ok = FALSE;
    file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    ZeroMemory(&dos, sizeof(dos));
    dos.e_magic = IMAGE_DOS_SIGNATURE;
    dos.e_lfanew = (LONG)sizeof(dos);
    ZeroMemory(&nt, sizeof(nt));
    nt.Signature = IMAGE_NT_SIGNATURE;
    nt.FileHeader.NumberOfSections = 1;
    nt.FileHeader.SizeOfOptionalHeader = 0;
    ZeroMemory(&section, sizeof(section));
    for (i = 0; i < 8 && sectionName[i]; ++i) section.Name[i] = (BYTE)sectionName[i];
    ok = WriteFile(file, &dos, sizeof(dos), &written, NULL) && written == sizeof(dos)
        && WriteFile(file, &nt, sizeof(nt), &written, NULL) && written == sizeof(nt)
        && WriteFile(file, &section, sizeof(section), &written, NULL) && written == sizeof(section);
    CloseHandle(file);
    return ok;
}
static void touch_file(const WCHAR *path) {
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
}
/* 写 marker 并指定载体名。注入测试用的最小 PE 不导入 winmm.dll，
   因此这里只验证"未导入即不可复用"；导入成立的分支由
   scripts/windows-native-inject-mode-matrix.test.mjs 用真导入 winmm.dll 的
   carrier-fixture.exe 覆盖。 */
static void write_marker(const WCHAR *dir, const char *carrier) {
    WCHAR path[MAX_PATH];
    HANDLE file;
    DWORD written = 0;
    char text[64];
    int at = 0, k = 0;
    static const char prefix[] = "cxhook-proxy\r\ncarrier=";
    lstrcpyW(path, dir); lstrcatW(path, L"\\cxhook-proxy.marker");
    file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    while (prefix[at]) { text[at] = prefix[at]; ++at; }
    while (carrier[k] && at < 56) text[at++] = carrier[k++];
    text[at++] = '\r'; text[at++] = '\n';
    WriteFile(file, text, (DWORD)at, &written, NULL);
    CloseHandle(file);
}
static BOOL make_directory(const WCHAR *path) { CreateDirectoryW(path, NULL); return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES; }
static BOOL file_exists(const WCHAR *path) { return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES; }

static void test_inject_plan(void) {
    WCHAR root[MAX_PATH], plainDir[MAX_PATH], packedDir[MAX_PATH], installedDir[MAX_PATH];
    WCHAR plainClient[MAX_PATH], packedClient[MAX_PATH], installedClient[MAX_PATH];
    WCHAR path[MAX_PATH];
    H_INJECT_PLAN plan;
    if (!GetEnvironmentVariableW(L"CX_INJECT_TEST_DIR", root, MAX_PATH)) {
        WCHAR temp[MAX_PATH];
        if (!GetTempPathW(MAX_PATH, temp)) ExitProcess(2);
        lstrcpyW(root, temp);
        lstrcatW(root, L"cx-inject-plan");
    }
    make_directory(root);
    wsprintfW(plainDir, L"%s\\plain", root);
    wsprintfW(packedDir, L"%s\\packed", root);
    wsprintfW(installedDir, L"%s\\installed", root);
    make_directory(plainDir); make_directory(packedDir); make_directory(installedDir);
    wsprintfW(plainClient, L"%s\\CXExam.exe", plainDir);
    wsprintfW(packedClient, L"%s\\CXExam.exe", packedDir);
    wsprintfW(installedClient, L"%s\\CXExam.exe", installedDir);
    if (!write_pe_with_section(plainClient, ".text")
        || !write_pe_with_section(packedClient, ".themida")) ExitProcess(2);

    /* 1) 未加壳且无代理 → cdp-port（不传/传 auto 都一样，auto 不额外安装） */
    h_plan_inject(plainClient, FALSE, &plan);
    check("plain client plans cdp-port", plan.channel == H_INJECT_CHANNEL_CDP_PORT
        && plan.reason == H_INJECT_PLAN_PORTABLE && !plan.packed && !plan.proxyPresent);
    h_plan_inject(plainClient, TRUE, &plan);
    check("plain client stays on cdp-port in auto", plan.channel == H_INJECT_CHANNEL_CDP_PORT);

    /* 2) 加壳 → dll-proxy（auto 与默认都要命中） */
    h_plan_inject(packedClient, FALSE, &plan);
    check("packed client plans dll-proxy without an explicit mode", plan.channel == H_INJECT_CHANNEL_DLL_PROXY
        && plan.reason == H_INJECT_PLAN_PROXY_REQUIRED && plan.packed);
    h_plan_inject(packedClient, TRUE, &plan);
    check("packed client keeps dll-proxy in auto", plan.channel == H_INJECT_CHANNEL_DLL_PROXY);

    /* 3) 已装代理 + marker：最小 PE 不导入 winmm，故不可复用；marker 缺失也不认。 */
    lstrcpyW(path, installedDir); lstrcatW(path, L"\\cxhook-proxy.marker"); DeleteFileW(path);
    lstrcpyW(path, installedDir); lstrcatW(path, L"\\winmm.dll"); touch_file(path);
    h_plan_inject(installedClient, TRUE, &plan);
    check("dll without marker is not reused", plan.channel == H_INJECT_CHANNEL_CDP_PORT && plan.proxyPresent && !plan.markerPresent);
    write_marker(installedDir, "winmm");
    h_plan_inject(installedClient, TRUE, &plan);
    /* 有 DLL 有 marker，但客户端不导入该载体 → 不能声称可复用。 */
    check("carrier that the client never imports is not reusable",
        plan.channel == H_INJECT_CHANNEL_CDP_PORT && plan.proxyPresent && plan.markerPresent && !plan.proxyUsable);
    /* 不传 --inject-mode 时保持历史默认：有代理也不自动切换 */
    h_plan_inject(installedClient, FALSE, &plan);
    check("default mode keeps cdp-port even with an installed proxy", plan.channel == H_INJECT_CHANNEL_CDP_PORT);

    /* 4) 空/无效路径必须安全回落，不能崩 */
    h_plan_inject(NULL, TRUE, &plan);
    check("missing client path plans cdp-port", plan.channel == H_INJECT_CHANNEL_CDP_PORT && !plan.packed);
    h_plan_inject(L"", TRUE, &plan);
    check("empty client path plans cdp-port", plan.channel == H_INJECT_CHANNEL_CDP_PORT);
    h_plan_inject(L"Z:\\no-such-dir\\CXExam.exe", TRUE, &plan);
    check("nonexistent client path plans cdp-port", plan.channel == H_INJECT_CHANNEL_CDP_PORT && !plan.proxyPresent);
}

static void test_proxy_log_evidence(void) {
    WCHAR path[MAX_PATH];
    HANDLE file;
    DWORD written = 0, pid = GetCurrentProcessId();
    static const char confirmed[] = "winmm proxy loaded | C:\\x\\CXExam.exe\r\n"
                                    "winmm proxy: settings-only mode (forced) | C:\\x\\CXExam.exe\r\n";
    static const char failed[] = "winmm proxy loaded | C:\\x\\CXExam.exe\r\n"
                                 "winmm proxy: no injection port | C:\\x\\CXExam.exe\r\n";
    static const char unrelated[] = "winmm proxy loaded | C:\\x\\CXExam.exe\r\n";
    path[0] = 0;
    if (!h_proxy_log_path(pid, path, MAX_PATH)) ExitProcess(2);
    check("proxy log path names the client pid", h_wcontains(path, L"cxhook-"));
    DeleteFileW(path);
    check("absent proxy log is unknown, not failed", h_proxy_hook_state(pid, FALSE) == H_PROXY_HOOK_UNKNOWN);
    // 同一个「无日志」在「客户端确实导入载体 DLL」时含义完全不同：DLL 应该被加载却没有日志，
    // 说明它根本没跑起来。这是 t70 里报的 P0：这条路径以前和 UNKNOWN 混在一起，整轮照样 ok=true。
    check("absent proxy log with an expected carrier is ABSENT, not unknown",
          h_proxy_hook_state(pid, TRUE) == H_PROXY_HOOK_ABSENT);

    file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) ExitProcess(2);
    WriteFile(file, confirmed, (DWORD)(sizeof(confirmed) - 1), &written, NULL);
    CloseHandle(file);
    check("proxy log with cef hook evidence is confirmed", h_proxy_hook_state(pid, FALSE) == H_PROXY_HOOK_CONFIRMED);
    // 日志存在时载体期望值不该改变结论：CONFIRMED 优先于 ABSENT 判定。
    check("carrier expectation does not override a confirmed log",
          h_proxy_hook_state(pid, TRUE) == H_PROXY_HOOK_CONFIRMED);

    file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) ExitProcess(2);
    WriteFile(file, failed, (DWORD)(sizeof(failed) - 1), &written, NULL);
    CloseHandle(file);
    check("proxy log without an injection port is failed", h_proxy_hook_state(pid, FALSE) == H_PROXY_HOOK_FAILED);

    file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) ExitProcess(2);
    WriteFile(file, unrelated, (DWORD)(sizeof(unrelated) - 1), &written, NULL);
    CloseHandle(file);
    check("proxy log without hook evidence stays unknown", h_proxy_hook_state(pid, FALSE) == H_PROXY_HOOK_UNKNOWN);
    // 日志存在但无定论时也不能升级成 ABSENT：DLL 确实跑过（日志是它写的），只是没写下结论。
    check("inconclusive log stays unknown even when the carrier is expected",
          h_proxy_hook_state(pid, TRUE) == H_PROXY_HOOK_UNKNOWN);
    DeleteFileW(path);
}

/* ---- 注入判据：页面主世界哨兵（三态） ---- */
static void test_bundle_sentinel(void) {
    WCHAR error[HOST_ERROR_CAP];
    H_NATIVE_PAGE page;
    DWORD before;
    ZeroMemory(&page, sizeof(page));
    page.ws = (NET_WS *)1;
    page.nextId = 1;
    page.state = NULL;
    cx_options_init(&h_base_options);
    error[0] = 0;

    /* ---- t89：探针改成"延迟首探 + 有限次重探"，所以用例要先推进 fakeTick 再探 ---- */
#define T89_ADVANCE_MS(ms) (fakeTick += (ms))

    /* 确认：页面回答 boolean true → 注入落地 */
    ZeroMemory(&h_report, sizeof(h_report)); ZeroMemory(&page, sizeof(page));
    page.ws = (NET_WS *)1; page.nextId = 1;
    scriptReplyMode = 0; calls = 0; failures = 0; cancelReadMode = 0; transportErrorMode = FALSE;
    h_schedule_bundle_probe(&page);
    T89_ADVANCE_MS(H_BUNDLE_PROBE_DELAY_MS + 1);
    h_probe_bundle_sentinel(&page);
    check("bundle sentinel confirms a true page acknowledgement", h_report.injectEvidence.bundleInPage
        && !h_report.injectEvidence.bundleSentinelRejected);

    /* 明确否定：页面回答 boolean false → 拒绝，且不再重试 */
    ZeroMemory(&h_report, sizeof(h_report)); ZeroMemory(&page, sizeof(page));
    page.ws = (NET_WS *)1; page.nextId = 1;
    scriptReplyMode = 1; calls = 0;
    h_schedule_bundle_probe(&page);
    T89_ADVANCE_MS(H_BUNDLE_PROBE_DELAY_MS + 1);
    h_probe_bundle_sentinel(&page);
    check("bundle sentinel records an explicit false acknowledgement", !h_report.injectEvidence.bundleInPage
        && h_report.injectEvidence.bundleSentinelRejected);
    before = calls;
    T89_ADVANCE_MS(H_BUNDLE_PROBE_INTERVAL_MS * 2);
    h_probe_bundle_sentinel(&page);
    check("bundle sentinel stops probing after an explicit rejection", calls == before);

    /* 明确否定：脚本抛异常 */
    ZeroMemory(&h_report, sizeof(h_report)); ZeroMemory(&page, sizeof(page));
    page.ws = (NET_WS *)1; page.nextId = 1;
    scriptReplyMode = 3; calls = 0;
    h_schedule_bundle_probe(&page);
    T89_ADVANCE_MS(H_BUNDLE_PROBE_DELAY_MS + 1);
    h_probe_bundle_sentinel(&page);
    check("bundle sentinel records a page exception as rejection", !h_report.injectEvidence.bundleInPage
        && h_report.injectEvidence.bundleSentinelRejected);

    /* 无法判定：传输层错误不升级为否定（且会继续重试） */
    ZeroMemory(&h_report, sizeof(h_report)); ZeroMemory(&page, sizeof(page));
    page.ws = (NET_WS *)1; page.nextId = 1;
    scriptReplyMode = 0; calls = 0; transportErrorMode = TRUE;
    h_schedule_bundle_probe(&page);
    T89_ADVANCE_MS(H_BUNDLE_PROBE_DELAY_MS + 1);
    h_probe_bundle_sentinel(&page);
    check("bundle sentinel transport failure is unknown, not rejected", !h_report.injectEvidence.bundleInPage
        && !h_report.injectEvidence.bundleSentinelRejected);
    transportErrorMode = FALSE;

    /* 已确认后不重复探测 */
    ZeroMemory(&h_report, sizeof(h_report)); ZeroMemory(&page, sizeof(page));
    page.ws = (NET_WS *)1;
    h_report.injectEvidence.bundleInPage = TRUE;
    before = calls;
    T89_ADVANCE_MS(H_BUNDLE_PROBE_INTERVAL_MS * 4);
    h_probe_bundle_sentinel(&page);
    check("bundle sentinel probe stops once confirmed", calls == before);

    /* ================= t89 新增：三条钉子 ================= */

    /* #1 首次未确认、第二次确认 → bundleInPage = TRUE
       这是"探早了"的直接回归：旧实现只探一次，第一次探不到就永远 false。 */
    ZeroMemory(&h_report, sizeof(h_report)); ZeroMemory(&page, sizeof(page));
    page.ws = (NET_WS *)1; page.nextId = 1;
    scriptReplyMode = 2; calls = 0; transportErrorMode = FALSE; /* 首次：undefined（非 boolean → 未确认） */
    h_schedule_bundle_probe(&page);
    T89_ADVANCE_MS(H_BUNDLE_PROBE_DELAY_MS + 1);
    h_probe_bundle_sentinel(&page);
    {
        BOOL firstUnconfirmed = !h_report.injectEvidence.bundleInPage
            && !h_report.injectEvidence.bundleSentinelRejected;
        scriptReplyMode = 0; /* 第二次：true */
        T89_ADVANCE_MS(H_BUNDLE_PROBE_INTERVAL_MS + 1);
        h_probe_bundle_sentinel(&page);
        check("t89 #1 retry confirms the bundle when the first probe was too early",
              firstUnconfirmed && h_report.injectEvidence.bundleInPage
              && !h_report.injectEvidence.bundleSentinelRejected);
    }

    /* #2 探测次数用尽仍未确认 → bundleInPage=false 且 bundleSentinelRejected=false（不诬告）
       这条正是当前缺陷的钉子：绝不该把"我没问到"记成"页面说没跑"。
       前 6 次按 H_BUNDLE_PROBE_INTERVAL_MS（500ms）重试，后续按弱网退避 H_BUNDLE_PROBE_SLOW_INTERVAL_MS（1500ms）重试。 */
    ZeroMemory(&h_report, sizeof(h_report)); ZeroMemory(&page, sizeof(page));
    page.ws = (NET_WS *)1; page.nextId = 1;
    scriptReplyMode = 2; calls = 0; transportErrorMode = FALSE; /* 永远 undefined */
    h_schedule_bundle_probe(&page);
    {
        DWORD i;
        BOOL slowBackoffRespected = TRUE;
        for (i = 0; i < H_BUNDLE_PROBE_MAX + 3; ++i) {
            if (i == 6) {
                /* 第 6 次探针结束后必须进入 1500ms 弱网慢探间隔，仅推进 501ms 不得提前触发第 7 次。 */
                T89_ADVANCE_MS(H_BUNDLE_PROBE_INTERVAL_MS + 1);
                h_probe_bundle_sentinel(&page);
                if (page.bundleProbeCount != 6) slowBackoffRespected = FALSE;
                T89_ADVANCE_MS(H_BUNDLE_PROBE_SLOW_INTERVAL_MS - H_BUNDLE_PROBE_INTERVAL_MS);
            } else {
                T89_ADVANCE_MS((i < 6 ? H_BUNDLE_PROBE_INTERVAL_MS : H_BUNDLE_PROBE_SLOW_INTERVAL_MS) + 1);
            }
            h_probe_bundle_sentinel(&page);
        }
        check("t89 #2 exhausted probes stay unconfirmed and never claim the page rejected",
              slowBackoffRespected
              && !h_report.injectEvidence.bundleInPage
              && !h_report.injectEvidence.bundleSentinelRejected
              && page.bundleProbeCount == H_BUNDLE_PROBE_MAX);
    }

    /* #3 页面明确回 false → bundleSentinelRejected = TRUE（与 #2 形成对照） */
    ZeroMemory(&h_report, sizeof(h_report)); ZeroMemory(&page, sizeof(page));
    page.ws = (NET_WS *)1; page.nextId = 1;
    scriptReplyMode = 1; calls = 0; transportErrorMode = FALSE;
    h_schedule_bundle_probe(&page);
    T89_ADVANCE_MS(H_BUNDLE_PROBE_DELAY_MS + 1);
    h_probe_bundle_sentinel(&page);
    check("t89 #3 an explicit page false still upgrades to rejected",
          !h_report.injectEvidence.bundleInPage
          && h_report.injectEvidence.bundleSentinelRejected);

    /* #4 非 boolean 应答（string "true"）不再被当成否定 —— host.c 三态拆分的钉子。
       旧代码把这一支和 boolean false 共用同一个 rejected，属于"证据不足被写成证据显示没跑"。 */
    ZeroMemory(&h_report, sizeof(h_report)); ZeroMemory(&page, sizeof(page));
    page.ws = (NET_WS *)1; page.nextId = 1;
    scriptReplyMode = 4; calls = 0; transportErrorMode = FALSE;
    h_schedule_bundle_probe(&page);
    T89_ADVANCE_MS(H_BUNDLE_PROBE_DELAY_MS + 1);
    h_probe_bundle_sentinel(&page);
    check("t89 #4 a non-boolean acknowledgement is unconfirmed, not rejected",
          !h_report.injectEvidence.bundleInPage
          && !h_report.injectEvidence.bundleSentinelRejected
          && h_last_eval_state == H_EVAL_UNCONFIRMED);

    scriptReplyMode = 0; transportErrorMode = FALSE;
    ZeroMemory(&h_report, sizeof(h_report));
    error[0] = 0;
#undef T89_ADVANCE_MS
}

/* ══════════════════════════════════════════════════════════════════════════
   t93：探针是否真的被 h_page_pump 排期执行（而不是只被直接调用）

   为什么必须有这条：
     上面 test_bundle_sentinel 的**全部**用例都是直接 `h_probe_bundle_sentinel(&page)`，
     绕过了 h_page_pump。于是「探针函数本身写对了」能过，但「探针有没有被排期执行」
     完全没被覆盖 —— 这正是 2026-11-11 那个缺陷能长期隐藏的原因：
     探针原本在 h_page_pump 的任务处理循环（loop 2）内部，而 loop 2 的进入条件是
     `cx_session_next(...)`；bundle ACK 之后没有新任务 ⇒ loop 2 体一次也不进
     ⇒ 探针永不执行。6 份 report 全是 bundleInPage=False + sentinelRejected=False
     且 host.stdout.log 里一条 sentinel 日志都没有。

   本用例的构造（故意不直接调探针）：
     1) 建一个真实 CX_SESSION，喂 executionContextCreated 建立 top context；
     2) 喂 __CX_WIN_MSG__ kind=ready ⇒ bundleQueued=TRUE（session.c:238）；
     3) 让 h_page_pump 处理完这个 bundle 任务（ACK 成功 ⇒ h_schedule_bundle_probe 排期）；
     4) ★ 关键：ACK 之后 session 里**没有新任务**，cx_session_next 返回 FALSE；
     5) 推进 fakeTick 越过 H_BUNDLE_PROBE_DELAY_MS，再调一次 h_page_pump；
     6) 断言 bundleInPage 变 TRUE（= 探针真的被执行了）。

   若探针仍在 loop 2 内，第 5 步的 pump 会因「无任务」直接跳过整个 loop 2，
   探针永不执行，第 6 步必红。 */
static void test_probe_runs_without_pending_tasks(void) {
    const char created[] = "{\"method\":\"Runtime.executionContextCreated\",\"params\":{\"context\":{\"id\":1,\"origin\":\"https://a.chaoxing.com\",\"auxData\":{\"isDefault\":true,\"frameId\":\"top\"}}}}";
    /* __CX_WIN_MSG__ kind=ready：session.c:238 会把 top context 的 bundleQueued 置真。 */
    const char ready[] = "{\"method\":\"Runtime.consoleAPICalled\",\"params\":{\"type\":\"log\",\"executionContextId\":1,\"args\":[{\"type\":\"string\",\"value\":\"__CX_WIN_MSG__{\\\"kind\\\":\\\"ready\\\"}\"}]}}";
    H_NATIVE_PAGE *pages;
    WCHAR error[HOST_ERROR_CAP];
    BOOL pumped;
    DWORD callsAfterBundle;

    cx_options_init(&h_base_options);
    h_base_options.quiet = TRUE;
    h_base_options.extensionEnabled = TRUE;
    targetFixture = TRUE; ownerAllowed = TRUE; mockClientAlive = TRUE;
    ownerChecks = httpCalls = openCalls = closeCalls = calls = failures = 0;
    h_zero(&h_report, sizeof(h_report));
    h_client_pid = 123; h_started = 1000; h_duration = 60000; fakeTick = 1000;
    h_current_page = NULL; h_task_pending = FALSE; h_current_context = 0;
    cancelReadMode = 0; multipleTargets = FALSE; transportErrorMode = FALSE;
    scriptReplyMode = 0;   /* 页面一律回 boolean true */

    pages = (H_NATIVE_PAGE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(H_NATIVE_PAGE) * HOST_MAX_PAGES);
    if (!pages) { check("t93 probe fixture allocation", FALSE); return; }
    pages[0].state = cx_session_create("https://a.chaoxing.com/exam-ans/", TRUE, TRUE);
    if (!pages[0].state) {
        HeapFree(GetProcessHeap(), 0, pages);
        check("t93 probe session allocation", FALSE);
        return;
    }
    pages[0].ws = (NET_WS *)1;
    pages[0].nextId = 1;
    cx_session_feed(pages[0].state, created, sizeof(created) - 1);
    cx_session_feed(pages[0].state, ready, sizeof(ready) - 1);

    /* 第 3 步：一次 pump 处理完 bundle 任务（此时 fakeTick 还没到探针时间点）。 */
    pumped = h_page_pump(&pages[0], &h_base_options, "true;", 5, "true;", 5, "body{}", 6, error, HOST_ERROR_CAP);
    check("t93 setup: bundle task is acknowledged and the probe gets scheduled",
          pumped && cx_session_stats(pages[0].state)->bundles == 1 && pages[0].bundleProbeAt != 0);
    /* t95：ACK 时**必须**把 bundle 所在的 contextId 记到页面上。
       这一条是「记录路径」的钉子 —— 上面 t95 的三条用例是直接给 page.bundleContextId 赋值，
       绕过了 ACK 路径，因此测不到「代码里到底有没有记」。变异验证抓到的正是这个漏洞：
       删掉 `page->bundleContextId = task.contextId;` 后那三条照样全绿。
       fixture 的 top context 是 id=1（见本函数开头的 executionContextCreated）。 */
    check("t95 ACK records the bundle contextId on the page",
          pages[0].bundleContextId == 1);

    /* 第 4 步：ACK 后没有新任务。这是本缺陷的关键前提 —— 先证明它确实成立，
       否则后面的断言可能因为「恰好还有任务」而误绿。 */
    {
        CX_SESSION_TASK leftover;
        check("t93 setup: no pending task remains after the bundle acknowledgement",
              !cx_session_next(pages[0].state, &leftover));
    }

    /* 第 5 步：推进到探针到期，再 pump 一次（此时 loop 2 一定进不去）。 */
    callsAfterBundle = calls;
    fakeTick += H_BUNDLE_PROBE_DELAY_MS + 1;
    pumped = h_page_pump(&pages[0], &h_base_options, "true;", 5, "true;", 5, "body{}", 6, error, HOST_ERROR_CAP);

    /* 第 6 步：探针必须被执行。
       ★ 断言的是「探针执行过」这件事本身（bundleProbeCount 增加 + 真的发出了 eval），
       而**不是** bundleInPage。原因：mock 的 net_ws_read_timeout 永远返回同一份全局
       response buffer，h_wait_reply 在 id 不匹配时会重新读、读到的还是旧的 id，
       于是 probe 的 eval 可能一直等不到自己的应答而走超时分支。
       那是**测试夹具的局限**，不是被测实现的问题 —— 用它当断言会测出假红。
       「探针有没有被执行」的正确证据是：探针计数器前进 + 发出了新的 eval 请求。 */
    check("t93 probe counter advanced (probe body really ran)", pages[0].bundleProbeCount >= 1);
    check("t93 probe actually sent an evaluation to the page", calls > callsAfterBundle);
    check("t93 probe did not misreport the page as rejecting", !h_report.injectEvidence.bundleSentinelRejected);
    check("t93 probe runs even when there is no pending task",
          pumped && pages[0].bundleProbeCount >= 1 && calls > callsAfterBundle);

    h_page_close(&pages[0]);
    HeapFree(GetProcessHeap(), 0, pages);
    h_client_pid = 0; h_duration = 0; h_current_page = NULL;
    h_task_pending = FALSE; h_current_context = 0;
}

/* ══════════════════════════════════════════════════════════════════════════
   t95：探针必须定向到 bundle 所在的 frame

   背景（用户实证）：v4.3.0.4-2 的截图里面板已经显示 ⇒ bundle 确实执行了，
   但 report 里 `bundleInPage=false`。原因不是探针没跑（t93 已修），而是**探错了 frame**：
   `h_send_eval_result` 只在 `h_current_context > 0` 时才拼 `"contextId":N`，
   否则落到「默认执行上下文」= 主 frame。而 bundle 常注入在 about:blank /
   passport2 等子 frame 里，主 frame 的 `__CX_WIN_BUNDLE_LOADED__` 恒为 undefined。

   两条用例：
     1) bundleContextId = 5 → 发出的 eval JSON 必须含 `"contextId":5`
     2) bundleContextId = 0 → eval **不得**含 contextId（退化到旧行为）
   并额外断言探针调用前后 `h_current_context` 不变（保存/恢复生效）。 */
static void test_probe_targets_bundle_context(void) {
    H_NATIVE_PAGE page;
    WCHAR error[HOST_ERROR_CAP];
    int savedGlobal;

    /* ── 用例 1：bundleContextId = 5 → eval 带 "contextId":5 ───────────────── */
    ZeroMemory(&page, sizeof(page));
    ZeroMemory(&h_report, sizeof(h_report));
    page.ws = (NET_WS *)1;
    page.nextId = 1;
    page.bundleContextId = 5;
    /* ⚠️ h_send_eval_result 的拼串条件是
       `h_current_page && h_current_page->ws == ws && h_current_context > 0`。
       夹具必须把全局 h_current_page 指向本页，否则 contextId 永远不会被拼进命令 ——
       那是被测条件的正确行为，不是缺陷。（t93 用例没设也能过，是因为它只断「发了 eval」。） */
    h_current_page = &page;
    /* 预先排好期（等价于 bundle ACK 已调用 h_schedule_bundle_probe）。 */
    h_schedule_bundle_probe(&page);
    fakeTick += H_BUNDLE_PROBE_DELAY_MS + 1;
    /* 故意把全局设成一个**不同的**值，用来同时验证保存/恢复。 */
    h_current_context = 7;
    savedGlobal = h_current_context;
    lastCommand[0] = 0; lastCommandLength = 0;
    scriptReplyMode = 0; transportErrorMode = FALSE; calls = 0; failures = 0;

    h_probe_bundle_sentinel(&page);

    check("t95 #1 probe evaluation is addressed to the bundle frame",
          lastCommandLength > 0 && h_wcontains_a(lastCommand, "\"contextId\":5"));
    check("t95 #1 probe restores h_current_context after the call",
          h_current_context == savedGlobal);

    /* ── 用例 2：bundleContextId = 0（未知）→ eval 不带 contextId ─────────── */
    ZeroMemory(&page, sizeof(page));
    ZeroMemory(&h_report, sizeof(h_report));
    page.ws = (NET_WS *)1;
    page.nextId = 1;
    page.bundleContextId = 0;
    h_current_page = &page;
    h_schedule_bundle_probe(&page);
    fakeTick += H_BUNDLE_PROBE_DELAY_MS + 1;
    h_current_context = 0;
    savedGlobal = h_current_context;
    lastCommand[0] = 0; lastCommandLength = 0;
    scriptReplyMode = 0; transportErrorMode = FALSE; calls = 0; failures = 0;

    h_probe_bundle_sentinel(&page);

    check("t95 #2 unknown bundle context keeps the default-context behaviour",
          lastCommandLength > 0 && !h_wcontains_a(lastCommand, "contextId"));
    check("t95 #2 probe leaves h_current_context at zero", h_current_context == savedGlobal);

    /* ── 用例 3（补充）：bundleContextId = 5 但全局是 0，仍须定向到 5 ────────
       这是真实路径的形态：t93 外移后 loop 2 一整轮不进，h_current_context 停在 0，
       而探针仍要能定向到 bundle 的 frame。 */
    ZeroMemory(&page, sizeof(page));
    ZeroMemory(&h_report, sizeof(h_report));
    page.ws = (NET_WS *)1;
    page.nextId = 1;
    page.bundleContextId = 5;
    h_current_page = &page;
    h_schedule_bundle_probe(&page);
    fakeTick += H_BUNDLE_PROBE_DELAY_MS + 1;
    h_current_context = 0;   /* 模拟「loop 2 没进过」 */
    lastCommand[0] = 0; lastCommandLength = 0;
    scriptReplyMode = 0; transportErrorMode = FALSE; calls = 0; failures = 0;

    h_probe_bundle_sentinel(&page);

    check("t95 #3 probe targets the bundle frame even when the global context is zero",
          lastCommandLength > 0 && h_wcontains_a(lastCommand, "\"contextId\":5"));
    check("t95 #3 and the global stays zero afterwards", h_current_context == 0);

    h_current_context = 0;
    h_current_page = NULL;
    ZeroMemory(&h_report, sizeof(h_report));
}

static BOOL text_contains(const char *haystack, const char *needle) {
    DWORD i, k;
    if (!haystack || !needle || !needle[0]) return FALSE;
    for (i = 0; haystack[i]; ++i) {
        for (k = 0; needle[k] && haystack[i + k] == needle[k]; ++k) { }
        if (!needle[k]) return TRUE;
    }
    return FALSE;
}

static void test_debug_mode_logging(void) {
    static const char consoleLogEvt[] =
        "{\"method\":\"Runtime.consoleAPICalled\",\"params\":{\"type\":\"log\",\"executionContextId\":3,"
        "\"args\":[{\"type\":\"string\",\"value\":\"debug-console-payload\"},{\"type\":\"number\",\"value\":42}]}}";
    static const char consoleErrEvt[] =
        "{\"method\":\"Runtime.consoleAPICalled\",\"params\":{\"type\":\"error\",\"executionContextId\":3,"
        "\"args\":[{\"type\":\"string\",\"value\":\"raw-console-error-detail\"}]}}";
    static const char exceptionEvt[] =
        "{\"method\":\"Runtime.exceptionThrown\",\"params\":{\"exceptionDetails\":{\"executionContextId\":3,"
        "\"text\":\"Uncaught CustomBoom\",\"lineNumber\":11,\"columnNumber\":4,\"url\":\"https://third.party.example/app.js\","
        "\"exception\":{\"className\":\"CustomBoom\",\"description\":\"CustomBoom: raw-exc-msg\"},"
        "\"stackTrace\":{\"callFrames\":[{\"functionName\":\"vendorFn\",\"url\":\"https://third.party.example/app.js\",\"lineNumber\":11,\"columnNumber\":4}]}}}}";
    static const char bridgeLogEvt[] =
        "{\"method\":\"Runtime.consoleAPICalled\",\"params\":{\"type\":\"log\",\"executionContextId\":3,"
        "\"args\":[{\"type\":\"string\",\"value\":\"__CX_WIN_MSG__{\\\"source\\\":\\\"chaoxing-plus-windows\\\",\\\"instance\\\":\\\"native\\\",\\\"kind\\\":\\\"log\\\",\\\"detail\\\":{\\\"message\\\":\\\"bridge-log-text\\\"}}\"}]}}";
    static const char pageRuntimeEvt[] =
        "{\"method\":\"Runtime.consoleAPICalled\",\"params\":{\"type\":\"log\",\"executionContextId\":3,"
        "\"args\":[{\"type\":\"string\",\"value\":\"__CX_WIN_MSG__{\\\"source\\\":\\\"chaoxing-plus-windows\\\",\\\"instance\\\":\\\"native\\\",\\\"kind\\\":\\\"page-runtime\\\",\\\"detail\\\":{\\\"stage\\\":\\\"window-error\\\",\\\"top\\\":true,\\\"errorType\\\":\\\"CustomErr\\\",\\\"message\\\":\\\"raw-page-err\\\",\\\"stack\\\":\\\"at vendor (https://third.party.example/v.js:9:1)\\\"}}\"}]}}";
    static const char searchStatusEvt[] =
        "{\"method\":\"Runtime.consoleAPICalled\",\"params\":{\"type\":\"log\",\"executionContextId\":3,"
        "\"args\":[{\"type\":\"string\",\"value\":\"__CX_WIN_MSG__{\\\"source\\\":\\\"chaoxing-plus-windows\\\",\\\"instance\\\":\\\"native\\\",\\\"kind\\\":\\\"search-status\\\",\\\"detail\\\":{\\\"kind\\\":\\\"search\\\",\\\"status\\\":\\\"error\\\",\\\"reason\\\":\\\"http-error\\\",\\\"durationMs\\\":88,\\\"count\\\":0,\\\"rawDetail\\\":\\\"raw-search-upstream-502\\\"}}\"}]}}";
    static const char browserLogEvt[] =
        "{\"method\":\"Log.entryAdded\",\"params\":{\"entry\":{\"source\":\"network\",\"level\":\"error\",\"text\":\"Failed to load resource: 500\",\"url\":\"https://api.example/x\",\"lineNumber\":0}}}";
    WCHAR error[HOST_ERROR_CAP];
    char *expr = NULL;
    DWORD exprLen = 0, snapLen = 0, snapLines = 0;
    const char *snapText = NULL;
    BOOL snapTrunc = FALSE;
    CX_OPTIONS *opts = (CX_OPTIONS *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(CX_OPTIONS));
    H_NATIVE_PAGE *page = (H_NATIVE_PAGE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(H_NATIVE_PAGE));

    if (!opts || !page) {
        if (opts) HeapFree(GetProcessHeap(), 0, opts);
        if (page) HeapFree(GetProcessHeap(), 0, page);
        check("debug mode logging fixture allocates", FALSE);
        return;
    }

    cx_options_init(opts);
    opts->quiet = TRUE;
    opts->noDiskWrite = TRUE;
    opts->debugMode = FALSE;
    check("normal page config omits __CX_WIN_DEBUG_MODE__",
        h_build_page_config(opts, "body{}", 6, &expr, &exprLen, error, HOST_ERROR_CAP)
        && expr && !text_contains(expr, "__CX_WIN_DEBUG_MODE__"));
    if (expr) { HeapFree(GetProcessHeap(), 0, expr); expr = NULL; }

    opts->debugMode = TRUE;
    check("debug page config injects __CX_WIN_DEBUG_MODE__=true",
        h_build_page_config(opts, "body{}", 6, &expr, &exprLen, error, HOST_ERROR_CAP)
        && expr && text_contains(expr, ";window.__CX_WIN_DEBUG_MODE__=true"));
    if (expr) { HeapFree(GetProcessHeap(), 0, expr); expr = NULL; }

    page->state = cx_session_create("https://exam.example/test", TRUE, TRUE);
    h_current_page = page;
    lstrcpynA(h_instance, "native", sizeof(h_instance));

    /* 1. Normal mode preserves strict redaction and whitelist filtering. */
    h_audit = cx_audit_create(opts, error, HOST_ERROR_CAP);
    h_debug_mode = FALSE;
    h_capture_console = TRUE;
    cx_adapter_reset_script_stack_diagnostics();
    h_dispatch_event(consoleLogEvt, (DWORD)(sizeof(consoleLogEvt) - 1));
    h_dispatch_event(consoleErrEvt, (DWORD)(sizeof(consoleErrEvt) - 1));
    h_dispatch_event(exceptionEvt, (DWORD)(sizeof(exceptionEvt) - 1));
    h_dispatch_event(bridgeLogEvt, (DWORD)(sizeof(bridgeLogEvt) - 1));
    h_dispatch_event(pageRuntimeEvt, (DWORD)(sizeof(pageRuntimeEvt) - 1));
    h_dispatch_event(searchStatusEvt, (DWORD)(sizeof(searchStatusEvt) - 1));
    h_dispatch_event(browserLogEvt, (DWORD)(sizeof(browserLogEvt) - 1));
    check("normal mode omits raw console, raw exception, third-party stack, search rawDetail and browser Log",
        h_audit && cx_audit_snapshot(h_audit, &snapText, &snapLen, &snapLines, &snapTrunc)
        && !text_contains(snapText, "debug-console-payload")
        && !text_contains(snapText, "raw-console-error-detail")
        && !text_contains(snapText, "raw-exc-msg")
        && !text_contains(snapText, "third.party.example")
        && !text_contains(snapText, "bridge-log-text")
        && !text_contains(snapText, "raw-page-err")
        && !text_contains(snapText, "raw-search-upstream-502")
        && !text_contains(snapText, "Failed to load resource: 500"));
    if (h_audit) { cx_audit_close(h_audit); h_audit = NULL; }

    /* 2. Debug mode bypasses all whitelists and records full raw logs. */
    h_audit = cx_audit_create(opts, error, HOST_ERROR_CAP);
    h_debug_mode = TRUE;
    h_capture_console = TRUE;
    cx_adapter_reset_script_stack_diagnostics();
    cx_adapter_set_script_debug_mode(TRUE);
    h_dispatch_event(consoleLogEvt, (DWORD)(sizeof(consoleLogEvt) - 1));
    h_dispatch_event(consoleErrEvt, (DWORD)(sizeof(consoleErrEvt) - 1));
    h_dispatch_event(exceptionEvt, (DWORD)(sizeof(exceptionEvt) - 1));
    h_dispatch_event(bridgeLogEvt, (DWORD)(sizeof(bridgeLogEvt) - 1));
    h_dispatch_event(pageRuntimeEvt, (DWORD)(sizeof(pageRuntimeEvt) - 1));
    h_dispatch_event(searchStatusEvt, (DWORD)(sizeof(searchStatusEvt) - 1));
    h_dispatch_event(browserLogEvt, (DWORD)(sizeof(browserLogEvt) - 1));
    check("debug mode captures full console, raw exception, third-party stack, bridge log, search rawDetail and Log.entryAdded",
        h_audit && cx_audit_snapshot(h_audit, &snapText, &snapLen, &snapLines, &snapTrunc)
        && text_contains(snapText, "debug-console-payload 42")
        && text_contains(snapText, "raw-console-error-detail")
        && text_contains(snapText, "CustomBoom: raw-exc-msg")
        && text_contains(snapText, "vendorFn (https://third.party.example/app.js:12:5)")
        && text_contains(snapText, "bridge-log-text")
        && text_contains(snapText, "raw-page-err")
        && text_contains(snapText, "https://third.party.example/v.js:9:1")
        && text_contains(snapText, "raw-search-upstream-502")
        && text_contains(snapText, "Failed to load resource: 500"));
    if (h_audit) { cx_audit_close(h_audit); h_audit = NULL; }

    h_debug_mode = FALSE;
    cx_adapter_reset_script_stack_diagnostics();
    h_current_page = NULL;
    if (page->state) cx_session_free(page->state);
    HeapFree(GetProcessHeap(), 0, page);
    HeapFree(GetProcessHeap(), 0, opts);
}

void __stdcall InjectionTestMain(void) {
    DWORD id = 2;
    int argc;
    WCHAR **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    BOOL emit = argv && argc > 1 && lstrcmpW(argv[1], L"--emit-script-expression") == 0;
    BOOL pageSetup = argv && argc > 1 && lstrcmpW(argv[1], L"--emit-page-setup") == 0;
    if (argv) LocalFree(argv);
    if (emit) emit_script_expression();
    if (pageSetup) emit_page_setup();
    check("runtime retries twice then succeeds", run(L"runtime", 2, 2, &id) && calls == 3 && lstrcmpA(methods, "RRR") == 0);
    check("request IDs advance across retries", ids[0] == 2 && ids[1] == 3 && ids[2] == 4 && id == 5);
    check("script falls back to runtime in the same attempt", run(L"script", 2, 1, &id) && calls == 2 && lstrcmpA(methods, "SR") == 0);
    check("next asset does not reuse a prior request ID", ids[0] == 5 && ids[1] == 6 && id == 7);
    check("hybrid retries runtime after both methods fail", run(L"hybrid", 1, 2, &id) && calls == 3 && lstrcmpA(methods, "RSR") == 0);
    check("exhausted retries fail after exactly three attempts", !run(L"hybrid", 2, 32, &id) && calls == 6 && lstrcmpA(methods, "RSRSRS") == 0);
    check("zero retries still allows one fallback attempt", !run(L"script", 0, 32, &id) && calls == 2 && lstrcmpA(methods, "SR") == 0);
    check("success stops retrying immediately", run(L"runtime", 5, 0, &id) && calls == 1);
    check("script false result falls back to runtime", run_replies(L"script", 0, 0, 1, &id) && calls == 2 && lstrcmpA(methods, "SR") == 0);
    check("script missing execution result falls back to runtime", run_replies(L"script", 0, 0, 2, &id) && calls == 2 && lstrcmpA(methods, "SR") == 0);
    check("script exception falls back to runtime", run_replies(L"script", 0, 0, 3, &id) && calls == 2 && lstrcmpA(methods, "SR") == 0);
    check("script string true is not an execution acknowledgement", run_replies(L"script", 0, 0, 4, &id) && calls == 2 && lstrcmpA(methods, "SR") == 0);
    test_owned_target_refresh();
    {
        WCHAR gate[16];
        gate[0] = 0;
        GetEnvironmentVariableW(L"CX_INJECT_TEST_ONLY", gate, 16);
        if (!gate[0] || lstrcmpW(gate, L"plan") == 0) test_inject_plan();
        if (!gate[0] || lstrcmpW(gate, L"log") == 0) test_proxy_log_evidence();
        if (!gate[0] || lstrcmpW(gate, L"sentinel") == 0) test_bundle_sentinel();
    }
    test_http_deadline_budget();
    test_probe_runs_without_pending_tasks();
    test_probe_targets_bundle_context();
    test_endpoint_probe();
    test_upgrade_deadline_budget();
    test_normal_stop_cancellation();
    test_config_write_conflict();
    test_debug_mode_logging();
    {
        WCHAR error[HOST_ERROR_CAP];
        DWORD before = calls, i;
        char *style = (char *)HeapAlloc(GetProcessHeap(), 0, 1024 * 1024);
        cx_options_init(&h_base_options);
        check("preflight accepts ordinary assets without sending CDP", h_preflight_assets(&h_base_options, 100, 100, "body{}", 6, error, HOST_ERROR_CAP) && calls == before);
        check("oversized bootstrap is rejected before CDP", !h_preflight_assets(&h_base_options, 2UL * 1024 * 1024, 100, "body{}", 6, error, HOST_ERROR_CAP) && calls == before);
        check("oversized bundle is rejected before CDP", !h_preflight_assets(&h_base_options, 100, 2UL * 1024 * 1024, "body{}", 6, error, HOST_ERROR_CAP) && calls == before);
        if (style) for (i = 0; i < 1024 * 1024; ++i) style[i] = 1;
        check("style escaping expansion is preflighted before CDP", style && !h_preflight_assets(&h_base_options, 100, 100, style, 1024 * 1024, error, HOST_ERROR_CAP) && calls == before);
        if (style) HeapFree(GetProcessHeap(), 0, style);
    }
    h_print_utf8(failedChecks ? "NATIVE INJECTION TESTS FAIL\n" : "NATIVE INJECTION TESTS PASS\n");
    ExitProcess(failedChecks ? 1 : 0);
}


