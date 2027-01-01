#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include "../home.h"
#include "../browser-session.h"
#include "../browser-extension.h"
#include "../adapter-account.h"
#include "../account-window.h"
#include "../device-quota.h"
#include "../ordinary-channel.h"
#include "../audit.h"

#define SETTINGS_PANEL_ENABLED 1510
#define SETTINGS_PANEL_COLLAPSED 1511
#define SETTINGS_PANEL_TOP 1512
#define SETTINGS_PANEL_RIGHT 1513
#define SETTINGS_PANEL_WIDTH 1514
#define SETTINGS_PANEL_THEME 1515
#define SETTINGS_ANSWER_THREADS 1518
#define SETTINGS_ANSWER_DIALOG 1519
#define SETTINGS_ANSWER_COUNTDOWN 1520
#define SETTINGS_ANSWER_RETRY 1521
#define SETTINGS_AUTO_SUBMIT 1522
#define SETTINGS_LOG_ENABLED 1523
#define SETTINGS_EXTENSION_ENABLED 1524
#define SETTINGS_ENABLE_ANSWER 1525
#define SETTINGS_AI_FALLBACK 1526
#define SETTINGS_ASYNC_SEARCH 1527
#define SETTINGS_DEEP_THINKING 1528
#define SETTINGS_AI_FAILURE 1529
#define SETTINGS_EXAM_AUTO_SUBMIT 1530
#define SETTINGS_LOCAL_CACHE 1531

static DWORD failures, browserStarts, networkCalls, closedSessions, destroyedSessions;
/* cx_browser_poll 的替身用：非 0 表示「只有这个会话还在跑」。 */
static DWORD runningSession;
/* 上报失败注入（断言「失败不阻断本地」）。 */
static BOOL reportFails;
static HANDLE fetchEntered, fetchRelease;
static BOOL blockFetch, showWindows;
static BOOL edgeInstalled = TRUE, chromeInstalled = TRUE, mockCachePackage, rejectFirstVerify;
static BOOL lastCacheNoDiskWrite, lastCachePathMatched;
static DWORD cachedFetches, forcedFetches, verifyCalls;
static DWORD resolveCalls, resolveExamCalls, addressProbeCalls, inspectCalls;
static DWORD inspectStatus;
static const char *inspectReply;
static BOOL inspectWireOK;
static BOOL inspectMatrixOnly, inspectMatrixConflict;
static DWORD inspectMatrixResolveCalls, inspectMatrixUnexpected;
static const char inspectMatrixAddress[] = "{\"address\":\"https://shared.inspect.test/can-inspect\"}";
static HANDLE scriptEditEntered, scriptEditRelease;
static DWORD activationCalls, activationStatus, denialNoticeCalls;
static BOOL denialNoticeMatchesExpected;
static const WCHAR *expectedNoticeText;
static const char *activationReply;
static const WCHAR *activationBase = L"https://activation.example.invalid/";
static const char *preflightReply;
static DWORD preflightStatus, preflightCalls;
static DWORD windowCreateCalls;
static int resolveMode;
#ifdef CX_OWNED_COLD_HOST_LIFECYCLE
static BOOL coldFault;
#endif
static BOOL test_script_request(const WCHAR *base, const WCHAR *method, const WCHAR *path,
    const WCHAR *authorization, const char *json, DWORD timeout, DWORD limit,
    CX_ADAPTER_REPLY *reply, WCHAR *error, DWORD cap);
static DWORD publicRequests, deviceAgreementRequests;
static BOOL deviceAgreementFixture;
static BOOL publicRequestOK;
static BOOL test_script_address_check(const WCHAR *input, WCHAR *error, DWORD cap) {
    (void)input; (void)error; (void)cap;
    ++addressProbeCalls;
    return FALSE;
}

static CX_OPTIONS testOptions;
static int WINAPI test_script_denial_notice(HWND owner, LPCWSTR text, LPCWSTR title, UINT type) {
    ++denialNoticeCalls;
    denialNoticeMatchesExpected = !owner && type == (MB_OK | MB_ICONWARNING)
        && !lstrcmpW(title, testOptions.debugMode ? L"超星学习助手 - 启动调试" : L"超星学习助手")
        && expectedNoticeText && text && !lstrcmpW(text, expectedNoticeText);
    return IDOK;
}

static BOOL test_show_window(HWND window, int command) {
    return ShowWindow(window, showWindows ? command : SW_HIDE);
}
static HWND WINAPI test_create_window(DWORD exStyle, LPCWSTR className, LPCWSTR name, DWORD style,
    int x, int y, int width, int height, HWND parent, HMENU menu, HINSTANCE instance, LPVOID parameter) {
    ++windowCreateCalls;
    return CreateWindowExW(exStyle, className, name, style, x, y, width, height, parent, menu, instance, parameter);
}
static BOOL test_extension_fetch(const WCHAR *base, const WCHAR *source, BYTE **data,
    DWORD *size, WCHAR *version, DWORD versionCap, WCHAR *error, DWORD errorCap) {
    (void)base; (void)version; (void)versionCap;
    InterlockedIncrement((volatile LONG *)&networkCalls);
    *data = NULL; *size = 0;
    if (lstrcmpW(source, L"edge")) ExitProcess(9);
    if (blockFetch) {
        SetEvent(fetchEntered);
        if (WaitForSingleObject(fetchRelease, 5000) != WAIT_OBJECT_0) ExitProcess(10);
    }
    if (error && errorCap) lstrcpynW(error, L"Mock HTTP 503: no verified extension package", (int)errorCap);
    return FALSE;
}
static BOOL test_browser_start(const CX_BROWSER_OPTIONS *options, CX_BROWSER_SESSION **session,
    WCHAR *error, DWORD errorCap) {
    (void)options; (void)error; (void)errorCap; ++browserStarts; *session = NULL; return FALSE;
}
static BOOL test_extension_fetch_cached(const WCHAR *base, const WCHAR *source, const WCHAR *cacheDir,
    BOOL noDiskWrite, BOOL forceRefresh, const WCHAR *expectedID, CX_EXTENSION_VERIFIER verify, CX_EXTENSION_TEST *test,
    BYTE **data, DWORD *size, WCHAR *version, DWORD versionCap, WCHAR *error, DWORD errorCap) {
    if (test) ZeroMemory(test,sizeof(*test));
    ++cachedFetches; if (forceRefresh) ++forcedFetches;
    lastCacheNoDiskWrite = noDiskWrite;
    lastCachePathMatched = cacheDir && noDiskWrite && !*cacheDir;
    if (mockCachePackage) {
        *data = (BYTE *)HeapAlloc(GetProcessHeap(), 0, 1); *size = 1;
        if (!*data) return FALSE;
        **data = 0x43;
        if (version && versionCap) lstrcpynW(version, L"2.0.0", (int)versionCap);
        return verify && verify(*data,*size,expectedID,error,errorCap);
    }
    return test_extension_fetch(base, source, data, size, version, versionCap, error, errorCap);
}
static BOOL test_find_browser(const WCHAR *browser, WCHAR *out, DWORD cap) {
    BOOL found = lstrcmpiW(browser, L"edge") == 0 ? edgeInstalled : chromeInstalled;
    if (found) lstrcpynW(out, lstrcmpiW(browser, L"edge") == 0 ? L"C:\\mock\\msedge.exe" : L"C:\\mock\\chrome.exe", (int)cap);
    return found;
}
static BOOL test_browser_close(CX_BROWSER_SESSION *session, WCHAR *error, DWORD errorCap) {
    (void)session; (void)error; (void)errorCap; ++closedSessions; return TRUE;
}
static void test_browser_destroy(CX_BROWSER_SESSION *session) { (void)session; ++destroyedSessions; }
static BOOL test_browser_poll(CX_BROWSER_SESSION *session, BOOL *running, WCHAR *error, DWORD cap) {
    (void)error; (void)cap;
    /* runningSession 非 0 时，只有该 id 的会话「还在跑」，其余视为已退出 ——
       用来驱动「进程自己退出 → 会话数 -1 后上报」这条时机。 */
    *running = runningSession ? ((UINT_PTR)session == (UINT_PTR)runningSession) : TRUE;
    return TRUE;
}
static DWORD test_browser_pid(const CX_BROWSER_SESSION *session) { (void)session; return 123; }
static BOOL test_browser_exit_code_known;
static DWORD test_browser_exit_code_value;
static BOOL test_browser_exit_code(const CX_BROWSER_SESSION *session, DWORD *exitCode) {
    (void)session;
    if (exitCode) *exitCode = test_browser_exit_code_value;
    return test_browser_exit_code_known;
}
static const WCHAR *test_browser_id(const CX_BROWSER_SESSION *session) {
    (void)session; return L"lcmeenlnjihhjcjoakekikoaldigonac";
}
static const WCHAR *test_browser_version(const CX_BROWSER_SESSION *session) { (void)session; return L"2.0.0"; }
static BOOL test_channel_open(const WCHAR *instance, const WCHAR *id, const WCHAR *kind,
    CX_ORDINARY_RESULT verify, CX_ORDINARY_CACHE cache, void *context, CX_ORDINARY_CHANNEL **out,
    WCHAR *error, DWORD errorCap) {
    (void)error; (void)errorCap;
    (void)instance; (void)id; (void)kind; (void)verify; (void)cache; (void)context; *out = NULL; return TRUE;
}
static BOOL test_channel_attach(CX_ORDINARY_CHANNEL *channel, HANDLE job) { (void)channel; (void)job; return FALSE; }
static void test_channel_close(CX_ORDINARY_CHANNEL *channel) { (void)channel; }
static const WCHAR *test_channel_name(const CX_ORDINARY_CHANNEL *channel) { (void)channel; return L"owned-test-no-registry"; }
static DWORD guideSiteCalls;
static HWND guideSiteOwner;
static WCHAR guideSiteUrl[CX_HOME_ADAPTER_URL_CAP];
static BOOL test_open_website(HWND owner, const WCHAR *homePage) {
    ++guideSiteCalls;
    guideSiteOwner = owner;
    lstrcpynW(guideSiteUrl, homePage, ARRAYSIZE(guideSiteUrl));
    return TRUE;
}
static BOOL deleteTokenFixture, changeAddressFixture;
static BOOL test_account_window(HWND parent, CX_HOME_CONFIG *config, BOOL signedHere) {
    if (changeAddressFixture && parent && signedHere) {
        lstrcpyW(config->adapterBaseUrl, L"http://127.0.0.1:18060");
        SecureZeroMemory(config->apiKey, sizeof(config->apiKey));
        return TRUE;
    }
    if (!signedHere || !deleteTokenFixture || !parent || !config->apiKey[0]) return FALSE;
    SecureZeroMemory(config->apiKey, sizeof(config->apiKey));
    return TRUE;
}
/* No fixture can send a real diagnostic. Execute the first-party work
   item deterministically, including the interval before its policy check. */
static DWORD scriptPolicyChecks, scriptWorkItems;
static DWORD WINAPI home_run_log_upload_work(LPVOID opaque);
static BOOL heldScriptWork;
static LPTHREAD_START_ROUTINE scriptTask;
static LPVOID scriptArgument;
static BOOL WINAPI test_queue_script_work(LPTHREAD_START_ROUTINE run, LPVOID argument, ULONG flags) {
    (void)flags;
    if (run == home_run_log_upload_work) {
        (void)run(argument);
        return TRUE;
    }
    ++scriptWorkItems;
    if (heldScriptWork) {
        if (scriptTask) return FALSE;
        scriptTask = run; scriptArgument = argument;
    } else (void)run(argument);
    return TRUE;
}
static BOOL test_script_ready(const CX_OWNED_RUN_GRANT *grant,
    BOOL (*current)(void *,const CX_OWNED_RUN_GRANT *), void *context) {
    if (!grant || !current || !current(context,grant) || lstrlenW(grant->identity)!=64 ||
        (lstrcmpW(grant->service,L"https://fixture.invalid") && lstrcmpW(grant->service,L"https://activation.example.invalid/")))
        ExitProcess(9);
    ++scriptPolicyChecks;
    return FALSE; /* a disabled provider must not change the launch result */
}
static DWORD nativeBrowserLogUploads, nativeBrowserLogRejected, nativeBrowserLogTextLength;
static DWORD nativeBrowserLogLastOffset, nativeBrowserLogLastChunkIndex, nativeBrowserLogFinalCalls;
static BOOL nativeBrowserLogTruncated, nativeBrowserLogHasStart, nativeBrowserLogHasStop, nativeBrowserLogHasCrash, nativeBrowserLogLastInProgress;
static char nativeBrowserLogVersion[32], nativeBrowserLogDevice[129], nativeBrowserLogBrowser[129];
static char nativeBrowserLogLaunch[37], nativeBrowserLogStartedAt[25];
static WCHAR nativeBrowserLogBase[256], nativeBrowserLogToken[256], nativeBrowserLogProof[64];
static BOOL test_contains_text(const char *text, const char *needle) {
    DWORD i, j;
    if (!text || !needle) return FALSE;
    for (i = 0; text[i]; ++i) {
        for (j = 0; needle[j] && text[i + j] == needle[j]; ++j) {}
        if (!needle[j]) return TRUE;
    }
    return FALSE;
}
static CX_RUN_LOG_SEGMENT_STATUS test_native_browser_run_log_segment(
    const WCHAR *base, const WCHAR *token, const WCHAR *proof,
    const char *version, const char *device, const char *browser, const char *launch,
    const char *startedAt, DWORD offset, DWORD chunkIndex, BOOL inProgress,
    const char *text, DWORD length, BOOL truncated, DWORD *outExpectedOffset) {
    if (outExpectedOffset) *outExpectedOffset = 0;
    ++nativeBrowserLogUploads;
    lstrcpynW(nativeBrowserLogBase, base ? base : L"", ARRAYSIZE(nativeBrowserLogBase));
    lstrcpynW(nativeBrowserLogToken, token ? token : L"", ARRAYSIZE(nativeBrowserLogToken));
    lstrcpynW(nativeBrowserLogProof, proof ? proof : L"", ARRAYSIZE(nativeBrowserLogProof));
    lstrcpynA(nativeBrowserLogVersion, version ? version : "", ARRAYSIZE(nativeBrowserLogVersion));
    lstrcpynA(nativeBrowserLogDevice, device ? device : "", ARRAYSIZE(nativeBrowserLogDevice));
    lstrcpynA(nativeBrowserLogBrowser, browser ? browser : "", ARRAYSIZE(nativeBrowserLogBrowser));
    lstrcpynA(nativeBrowserLogLaunch, launch ? launch : "", ARRAYSIZE(nativeBrowserLogLaunch));
    lstrcpynA(nativeBrowserLogStartedAt, startedAt ? startedAt : "", ARRAYSIZE(nativeBrowserLogStartedAt));
    nativeBrowserLogLastOffset = offset;
    nativeBrowserLogLastChunkIndex = chunkIndex;
    nativeBrowserLogLastInProgress = inProgress;
    if (!inProgress) ++nativeBrowserLogFinalCalls;
    nativeBrowserLogTextLength = offset + length;
    nativeBrowserLogTruncated = truncated;
    if (text && test_contains_text(text, "[\xE5\x90\xAF\xE5\x8A\xA8]")) nativeBrowserLogHasStart = TRUE;
    if (text && test_contains_text(text, "[\xE7\xBB\x93\xE6\x9D\x9F]")) nativeBrowserLogHasStop = TRUE;
    if (text && test_contains_text(text, "[\xE8\xBF\x9B\xE7\xA8\x8B\xE5\xB4\xA9\xE6\xBA\x83]")) nativeBrowserLogHasCrash = TRUE;
    if (nativeBrowserLogRejected) return CX_RUN_LOG_SEG_REJECTED;
    return (length > 0 || (offset > 0 && !inProgress)) && length <= (256UL * 1024UL)
        ? CX_RUN_LOG_SEG_OK : CX_RUN_LOG_SEG_REJECTED;
}
static BOOL test_native_browser_run_log(const WCHAR *base, const WCHAR *token, const WCHAR *proof,
    const char *version, const char *device, const char *browser, const char *launch,
    const char *startedAt, const char *text, DWORD length, BOOL truncated) {
    return test_native_browser_run_log_segment(base, token, proof, version, device, browser, launch,
        startedAt, 0, 0, FALSE, text, length, truncated, NULL) == CX_RUN_LOG_SEG_OK;
}

/* Deterministic carrier catalog for the real picker controls. Production
   home.obj uses selection.c/assets.c; this fixture links neither. */
static const WCHAR *const test_practice_carriers[] = { L"winmm", L"wininet", L"crypt32", L"iphlpapi", L"oleacc" };
DWORD cx_selection_carrier_count(void) { return ARRAYSIZE(test_practice_carriers); }
const WCHAR *cx_selection_carrier_name(DWORD index) {
    return index < ARRAYSIZE(test_practice_carriers) ? test_practice_carriers[index] : NULL;
}
BOOL cx_selection_client_caps(const WCHAR *clientPath, DWORD *injectDisabledMask,
                              DWORD *carrierDisabledMask, DWORD *reasons) {
    (void)clientPath;
    if (injectDisabledMask) *injectDisabledMask = 0;
    if (carrierDisabledMask) *carrierDisabledMask = 0;
    if (reasons) *reasons = 0;
    return TRUE;
}
void cx_selection_reason_text(DWORD reasons, WCHAR *out, DWORD cap) {
    (void)reasons;
    if (out && cap) out[0] = 0;
}

/* 设备槽位的替身先声明、后定义（定义放在 #include "../home.c" 之后，
   这样可以复用 device-quota.h 的类型而不依赖 home.c 内部的静态辅助函数）。 */
static BOOL test_device_quota_fetch(const WCHAR *baseUrl, const WCHAR *apiKey,
    const WCHAR *deviceId, CX_DEVICE_PROBE probe, CX_DEVICE_QUOTA *quota);
static BOOL test_device_sessions_report(const WCHAR *baseUrl, const WCHAR *apiKey,
    const WCHAR *deviceId, int count, DWORD timeoutMs, WCHAR *error, DWORD errorCap);
static BOOL test_extension_verify(const BYTE *data, DWORD size, const WCHAR *id, WCHAR *error, DWORD cap) {
    (void)data; (void)size; (void)id; ++verifyCalls;
    if (rejectFirstVerify && verifyCalls == 1) {
        if (error && cap) lstrcpynW(error, L"Mock cached package signature failure", (int)cap);
        return FALSE;
    }
    return TRUE;
}

static int fixture_work_width, fixture_work_height;
static BOOL WINAPI test_get_monitor_info(HMONITOR monitor, LPMONITORINFO info) {
    if (!GetMonitorInfoW(monitor, info)) return FALSE;
    if (fixture_work_width > 0 && info->rcWork.right - info->rcWork.left > fixture_work_width)
        info->rcWork.right = info->rcWork.left + fixture_work_width;
    if (fixture_work_height > 0 && info->rcWork.bottom - info->rcWork.top > fixture_work_height)
        info->rcWork.bottom = info->rcWork.top + fixture_work_height;
    return TRUE;
}
#define GetMonitorInfoW test_get_monitor_info
#define ShowWindow test_show_window
#define CreateWindowExW test_create_window
#define cx_adapter_extension_fetch test_extension_fetch
#define cx_adapter_extension_fetch_cached test_extension_fetch_cached
#define cx_browser_start test_browser_start
#define cx_browser_close test_browser_close
#define cx_browser_destroy test_browser_destroy
#define cx_browser_poll test_browser_poll
#define cx_browser_pid test_browser_pid
#define cx_browser_exit_code test_browser_exit_code
#define cx_browser_extension_id test_browser_id
#define cx_browser_extension_version test_browser_version
#define cx_ordinary_channel_open test_channel_open
#define cx_ordinary_channel_attach_job test_channel_attach
#define cx_ordinary_channel_close test_channel_close
#define cx_ordinary_channel_name test_channel_name
#define cx_account_window test_account_window
#define cx_ordinary_open_website test_open_website
#define cx_adapter_report_script_ready test_script_ready
#define cx_adapter_report_native_browser_run_log test_native_browser_run_log
#define cx_adapter_report_native_browser_run_log_segment test_native_browser_run_log_segment
#define QueueUserWorkItem test_queue_script_work
#define cx_adapter_request test_script_request
#define cx_adapter_script_address_check test_script_address_check
#define cx_browser_extension_verify test_extension_verify
#define cx_browser_extension_verify_ordinary test_extension_verify
/* 设备槽位：网络一律不真的发出去，只记录「该发的都发了」。 */
#define cx_device_quota_fetch test_device_quota_fetch
#define cx_device_sessions_report test_device_sessions_report
#define MessageBoxW test_script_denial_notice
static HANDLE WINAPI test_create_thread(LPSECURITY_ATTRIBUTES attributes, SIZE_T stack,
    LPTHREAD_START_ROUTINE start, LPVOID argument, DWORD flags, LPDWORD threadId);
static BOOL test_ready_device_probe(const WCHAR *base, const WCHAR *authorization, const WCHAR *device,
    BOOL quota, CX_ADAPTER_REPLY *reply);
static BOOL test_ready_agreement_request(const WCHAR *base, const WCHAR *method, const WCHAR *path,
    const WCHAR *authorization, const WCHAR *proof, const char *json, DWORD limit, CX_ADAPTER_REPLY *reply);
static BOOL test_diagnostic_device_probe(const WCHAR *base, const WCHAR *authorization, const WCHAR *device,
    BOOL quota, CX_ADAPTER_REPLY *reply, HANDLE stop);
static BOOL test_diagnostic_agreement_request(const WCHAR *base, const WCHAR *method, const WCHAR *path,
    const WCHAR *authorization, const WCHAR *proof, const char *json, DWORD limit, CX_ADAPTER_REPLY *reply, HANDLE stop);
#define CreateThread test_create_thread
#define cx_adapter_ordinary_device_probe test_ready_device_probe
#define cx_adapter_client_decision(base,auth,proof,device,reply,stop) \
    ((stop) ? test_diagnostic_agreement_request(base,L"GET",L"api/agreements/decisions",auth,proof,NULL,16384,reply,stop) \
            : CX_HOME_AGREEMENT_REQUEST(base,L"GET",L"api/agreements/decisions",auth,proof,NULL,16384,reply))
#define cx_adapter_agreement_request test_ready_agreement_request
#define cx_adapter_diagnostic_device_probe test_diagnostic_device_probe
#define cx_adapter_diagnostic_agreement_request test_diagnostic_agreement_request
#include "../home.c"
#undef QueueUserWorkItem
#undef cx_adapter_report_script_ready
#undef cx_adapter_report_native_browser_run_log
#undef cx_adapter_report_native_browser_run_log_segment
#undef cx_adapter_diagnostic_agreement_request
#undef cx_adapter_diagnostic_device_probe
#undef cx_adapter_agreement_request
#undef cx_adapter_ordinary_device_probe
#undef cx_adapter_client_decision
#undef CreateThread
#undef MessageBoxW
#undef GetMonitorInfoW
#undef ShowWindow
#undef CreateWindowExW
#undef cx_adapter_request
#undef cx_adapter_script_address_check
#undef cx_device_sessions_report

static HOME_STATE *readyThreadFixture;
static BOOL failReadyThread;
static DWORD readyThreadFailures, readyThreadStarts;
static HOME_NATIVE_READY readyThreadSnapshots[2];

/* Only the dedicated owned fixture uses these responses. The ordinary owner
 * decoder, policy check, outbox, worker, and HWND settle path stay real. */
static HOME_STATE *readyDecisionFixture;
static enum { READY_TEST_UNKNOWN, READY_TEST_CURRENT, READY_TEST_DENIED } readyTestDecision;
static BOOL readyPolicyUnavailable;
static int readyTestPosts, readyTestUnexpected;
static BOOL readyTestChangeScope;
static char readyTestPacket[CX_OR_PACKET_CAP];
static HANDLE exitDiagPostEntered, exitDiagReleasePost, exitDiagCloseRequested, exitDiagPostReturned;
static volatile LONG exitDiagCancelled, exitDiagLateRequests;
static BOOL exitDiagCold;
static char exitDiagColdWire[CX_OR_PACKET_CAP];
static const WCHAR readyTestDevice[] = L"11111111-1111-4111-8111-111111111111";
static const WCHAR readyTestLogical[] = L"22222222-2222-4222-8222-222222222222";
static const WCHAR readyTestProof[] = L"agd_0000000000000000000000000000000000000000000";
static const char *readyTestHash = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";

static BOOL ready_test_reply(CX_ADAPTER_REPLY *reply, DWORD status, const char *body) {
    reply->status = status;
    if (!body) return TRUE;
    reply->length = lstrlenA(body);
    reply->body = HeapAlloc(GetProcessHeap(), 0, reply->length + 1);
    if (!reply->body) return FALSE;
    CopyMemory(reply->body, body, reply->length + 1);
    return TRUE;
}

static void exit_diag_observe_request(void) {
    if (exitDiagCloseRequested && WaitForSingleObject(exitDiagCloseRequested, 0) == WAIT_OBJECT_0)
        InterlockedIncrement(&exitDiagLateRequests);
}

static BOOL test_ready_device_probe(const WCHAR *base, const WCHAR *auth, const WCHAR *device,
    BOOL quota, CX_ADAPTER_REPLY *reply) {
    exit_diag_observe_request();
#ifdef CX_OWNED_AGREEMENT_DEVICE_PROBE
    if (CX_OWNED_AGREEMENT_DEVICE_PROBE) return fixture_matrix_probe(base, auth, device, quota, reply);
#endif
    if (!readyDecisionFixture) return cx_adapter_ordinary_device_probe(base, auth, device, quota, reply);
    if (lstrcmpW(base, L"https://fixture.invalid") || lstrcmpW(auth, L"Bearer owned-count-fixture")
        || lstrcmpW(device, readyTestDevice)) { ++readyTestUnexpected; return FALSE; }
    if (readyTestDecision == READY_TEST_UNKNOWN) return FALSE;
    if (readyTestDecision == READY_TEST_DENIED) return ready_test_reply(reply, 403, NULL);
    return ready_test_reply(reply, 200, quota
        ? "{\"schemaReady\":true,\"devices\":[{\"deviceId\":\"11111111-1111-4111-8111-111111111111\"}]}" : NULL);
}

static BOOL test_ready_agreement_request(const WCHAR *base, const WCHAR *method, const WCHAR *path,
    const WCHAR *auth, const WCHAR *proof, const char *json, DWORD limit, CX_ADAPTER_REPLY *reply) {
    if (deviceAgreementFixture) {
        static const char hash[] = "f4929c83c2c064a06a9a63585c08e526a702f82f0cec7a3f3f71fc334b8b1c3f";
        char body[768];
        if (auth || json || lstrcmpW(base, L"http://127.0.0.1:18060")) return FALSE;
        ++deviceAgreementRequests;
        if (!proof && !lstrcmpW(path, L"api/agreements/devices") && !lstrcmpW(method, L"POST"))
            return ready_test_reply(reply, 201, "{\"deviceId\":\"22222222-2222-4222-8222-222222222222\","
                "\"deviceCredential\":\"agd_0000000000000000000000000000000000000000000\"}");
        if (!proof || lstrcmpW(proof, readyTestProof) || lstrcmpW(method, L"GET")) return FALSE;
        if (!lstrcmpW(path, L"api/agreements/decisions"))
            wsprintfA(body, "{\"deviceId\":\"22222222-2222-4222-8222-222222222222\",\"version\":\"v1.0\","
                "\"content_hash\":\"%s\",\"epoch\":0,\"accepted\":false}", hash);
        else if (!lstrcmpW(path, L"api/agreements/current?version=v1.0"))
            wsprintfA(body, "{\"type\":\"user_agreement\",\"version\":\"v1.0\",\"content_hash\":\"%s\","
                "\"summary\":\"Local test\",\"publishedAt\":\"2026-12-14T10:00:00Z\","
                "\"needsAcceptance\":true,\"body\":\"Current agreement\"}", hash);
        else return FALSE;
        return ready_test_reply(reply, 200, body);
    }
    return test_diagnostic_agreement_request(base, method, path, auth, proof, json, limit, reply, NULL);
}

static BOOL test_diagnostic_device_probe(const WCHAR *base, const WCHAR *auth, const WCHAR *device,
    BOOL quota, CX_ADAPTER_REPLY *reply, HANDLE stop) {
    if (stop && WaitForSingleObject(stop, 0) != WAIT_TIMEOUT) return FALSE;
    return test_ready_device_probe(base, auth, device, quota, reply);
}

static BOOL test_diagnostic_agreement_request(const WCHAR *base, const WCHAR *method, const WCHAR *path,
    const WCHAR *auth, const WCHAR *proof, const char *json, DWORD limit, CX_ADAPTER_REPLY *reply, HANDLE stop) {
    if (stop && WaitForSingleObject(stop, 0) != WAIT_TIMEOUT) return FALSE;
    exit_diag_observe_request();
    if (exitDiagCold) {
        CX_OR_FIELDS fields;
        ULONGLONG at;
        char body[CX_OR_REPLY_CAP];
        if (!lstrcmpW(base, L"https://fixture.invalid") && !lstrcmpW(auth, L"Bearer owned-count-fixture") &&
            !lstrcmpW(proof, readyTestProof)) {
            if (!lstrcmpW(method, L"GET") && !lstrcmpW(path, cx_or_policy_path) && !json)
                return ready_test_reply(reply, 200, "{\"transport\":\"receipt-v1\",\"enabled\":true}");
            if (!lstrcmpW(method, L"POST") && !lstrcmpW(path, cx_or_batches_path) && json &&
                !lstrcmpA(json, exitDiagColdWire) &&
                cx_or_packet_decode(json, "11111111-1111-4111-8111-111111111111", &fields, &at)) {
                ++readyTestPosts;
                wsprintfA(body, "{\"scope\":{\"mode\":\"native_browser\",\"version\":\"%s\",\"device_id\":\"%s\","
                    "\"browser_id\":\"%s\",\"launch_id\":\"%s\"},\"batch_id\":\"%s\",\"accepted_event_ids\":[\"%s\"]}",
                    fields.version, fields.device, fields.browser, fields.launch, fields.batch, fields.event);
                return ready_test_reply(reply, 200, body);
            }
        }
        ++readyTestUnexpected;
        return FALSE;
    }
    if (!lstrcmpW(method, L"GET") && !lstrcmpW(path, L"api/agreements/decisions")
        && !lstrcmpW(proof, readyTestProof) && ((!lstrcmpW(base, L"https://fixture.invalid") && !lstrcmpW(auth, L"Bearer owned-count-fixture"))
        || (!lstrcmpW(base, L"https://owned-cold.fixture.invalid") && !lstrcmpW(auth, L"Bearer tk_owned_cold_fixture")))) {
        char body[256];
        if (readyDecisionFixture && readyTestDecision == READY_TEST_UNKNOWN) return FALSE;
        if (readyDecisionFixture && readyTestDecision == READY_TEST_DENIED) return ready_test_reply(reply, 403, NULL);
        wsprintfA(body, "{\"deviceId\":\"%S\",\"version\":\"v1.0\",\"content_hash\":\"%s\",\"accepted\":true,\"epoch\":4}",
            readyTestLogical, readyTestHash);
        return ready_test_reply(reply, 200, body);
    }
    if (!readyDecisionFixture) return cx_adapter_agreement_request(base, method, path, auth, proof, json, limit, reply);
    if (!lstrcmpW(base, L"https://fixture.invalid") && !lstrcmpW(auth, L"Bearer owned-count-fixture")
        && !lstrcmpW(proof, readyTestProof) && readyTestDecision == READY_TEST_CURRENT) {
        if (!lstrcmpW(method, L"GET") && !lstrcmpW(path, L"api/extension-logs/receipt-policy?mode=native_browser")) {
            if (readyTestChangeScope) InterlockedIncrement(&readyDecisionFixture->diagnosticScope);
            if (readyPolicyUnavailable) return ready_test_reply(reply, 503, NULL);
            return ready_test_reply(reply, 200, "{\"transport\":\"receipt-v1\",\"enabled\":true}");
        }
        if (!lstrcmpW(method, L"POST") && !lstrcmpW(path, L"api/extension-logs/batches") && json
            && lstrlenA(json) < ARRAYSIZE(readyTestPacket)) {
            ++readyTestPosts;
            lstrcpyA(readyTestPacket, json);
            if (exitDiagPostEntered) {
                HANDLE signals[2] = {stop, exitDiagReleasePost};
                DWORD waited;
                if (!SetEvent(exitDiagPostEntered)) ExitProcess(7);
                /* The mock transport returns on the supplied stop event. The
                 * separate rescue exists only to let old synchronous code fail
                 * visibly instead of hanging; neither path returns a receipt. */
                waited = stop ? WaitForMultipleObjects(2, signals, FALSE, 8000)
                    : WaitForSingleObject(exitDiagReleasePost, 8000);
                if (stop && waited == WAIT_OBJECT_0) InterlockedIncrement(&exitDiagCancelled);
                else if (waited != WAIT_OBJECT_0 + (stop ? 1 : 0)) ExitProcess(7);
                if (!SetEvent(exitDiagPostReturned)) ExitProcess(7);
            }
            return FALSE; /* transport response lost after the real local append */
        }
    }
    ++readyTestUnexpected;
    return FALSE;
}

static WCHAR directCaptureClient[MAX_PATH];
static DWORD practicePickers, directCallbacks;
static int practiceChoice = IDCANCEL;
static int practiceModeChoice = -1;
static int practiceCarrierChoice = -1;
static const WCHAR *directExpectedMode = L"auto";
static const WCHAR *directExpectedCarrier = L"auto";
static void empty_practice_roots(PP_SEARCH *search) { (void)search; }

static HANDLE WINAPI test_create_thread(LPSECURITY_ATTRIBUTES attributes, SIZE_T stack,
    LPTHREAD_START_ROUTINE start, LPVOID argument, DWORD flags, LPDWORD threadId) {
    BOOL observed = readyThreadFixture && readyThreadFixture == argument && start == home_device_work;
    HANDLE thread;
    if (start == pp_search_worker) {
        /* Drive the real modal with an owned file, never scan the desktop. */
        PP_WINDOW *picker = (PP_WINDOW *)argument;
        HWND button = GetDlgItem(picker->window, practiceChoice);
        picker->roots = empty_practice_roots;
        ++practicePickers;
        if (practiceChoice == IDOK && !pp_row(picker, directCaptureClient, TRUE)) ExitProcess(9);
        if (practiceModeChoice >= 0) {
            HWND inject = GetDlgItem(picker->window, PP_INJECT);
            if (!inject || SendMessageW(inject, CB_SETCURSEL, (WPARAM)practiceModeChoice, 0) != practiceModeChoice
                || SendMessageW(picker->window, WM_COMMAND, MAKEWPARAM(PP_INJECT, CBN_SELCHANGE), (LPARAM)inject) != 0)
                ExitProcess(9);
            if (practiceCarrierChoice >= 0) {
                HWND carrier = GetDlgItem(picker->window, PP_CARRIER);
                if (!carrier || !IsWindowEnabled(carrier)
                    || SendMessageW(carrier, CB_SETCURSEL, (WPARAM)practiceCarrierChoice, 0) != practiceCarrierChoice
                    || SendMessageW(picker->window, WM_COMMAND, MAKEWPARAM(PP_CARRIER, CBN_SELCHANGE), (LPARAM)carrier) != 0)
                    ExitProcess(9);
            }
        }
        if (!button || !PostMessageW(button, BM_CLICK, 0, 0)) ExitProcess(9);
    }
    if (observed && failReadyThread) {
        failReadyThread = FALSE;
        ++readyThreadFailures;
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return NULL;
    }
    thread = CreateThread(attributes, stack, start, argument, flags, threadId);
    if (observed && thread) {
        DWORD index = readyThreadStarts++;
        if (index < ARRAYSIZE(readyThreadSnapshots)) readyThreadSnapshots[index] = readyThreadFixture->deviceJob->ready;
    }
    return thread;
}

static BOOL test_script_request(const WCHAR *base, const WCHAR *method, const WCHAR *path,
    const WCHAR *authorization, const char *json, DWORD timeout, DWORD limit,
    CX_ADAPTER_REPLY *reply, WCHAR *error, DWORD cap) {
#ifdef CX_OWNED_COLD_HOST_LIFECYCLE
    (void)base; (void)method; (void)path; (void)authorization; (void)json;
    (void)timeout; (void)limit; (void)reply; (void)error; (void)cap;
    coldFault = TRUE;
    return FALSE;
#else
    JT tokens[32]; WCHAR identity[128]; char ascii[128], body[2048]; int count, value;
    if (!lstrcmpW(path, L"/api/agreements/current")) {
        static const char response[] = "{\"type\":\"user_agreement\",\"version\":\"v1.0\","
            "\"content_hash\":\"4b740ee882378b2a512051fecc7ab128dfd6bd4b39db64038bdd1ce3d74d0a45\","
            "\"summary\":\"Local test\",\"publishedAt\":\"2026-12-14T10:00:00Z\","
            "\"needsAcceptance\":null,\"body\":\"Public notice\"}";
        ++publicRequests;
        publicRequestOK = !lstrcmpW(base, L"http://127.0.0.1:18060") && !lstrcmpW(method, L"GET")
            && !authorization && !json && timeout == 5000 && limit == HA_WIRE_LIMIT;
        ZeroMemory(reply, sizeof(*reply));
        if (!publicRequestOK) return FALSE;
        reply->body = HeapAlloc(GetProcessHeap(), 0, sizeof(response));
        if (!reply->body) return FALSE;
        CopyMemory(reply->body, response, sizeof(response));
        reply->status = 200; reply->length = sizeof(response)-1;
        return TRUE;
    }
    if (!lstrcmpW(path, L"/api/script-launch/inspect")) {
        ++inspectCalls;
        ZeroMemory(reply, sizeof(*reply));
        inspectWireOK = !lstrcmpW(base, L"https://provider.fixture.invalid")
            && !lstrcmpW(method, L"POST") && authorization
            && !lstrcmpW(authorization, L"Bearer tk_test_only")
            && json && !lstrcmpA(json, inspectMatrixOnly ? inspectMatrixAddress : "{\"address\":\"https://fixture.invalid/launch\"}")
            && timeout <= 10000 && limit <= 4096;
        if (!inspectWireOK || !inspectStatus || !inspectReply) return FALSE;
        if (scriptEditEntered) {
            SetEvent(scriptEditEntered);
            if (WaitForSingleObject(scriptEditRelease, 5000) != WAIT_OBJECT_0) return FALSE;
        }
        reply->status = inspectStatus;
        reply->length = lstrlenA(inspectReply);
        reply->body = (char *)HeapAlloc(GetProcessHeap(), 0, reply->length + 1);
        if (!reply->body) return FALSE;
        CopyMemory(reply->body, inspectReply, reply->length + 1);
        return TRUE;
    }
    if (inspectMatrixOnly) {
        /* The positive preflight may reach the existing resolve path, but
           this fixture must never obtain a grant or use the network. */
        if (!lstrcmpW(path, L"/api/script-launch/resolve") && !lstrcmpW(method, L"POST")
            && !lstrcmpW(base, L"https://shared.inspect.test") && !authorization) {
            ++inspectMatrixResolveCalls;
            if (inspectMatrixConflict) return ready_test_reply(reply, 409,
                "{\"code\":\"SCRIPT_DEVICE_BUSY\",\"message\":\"当前脚本已有运行会话\"}");
        } else ++inspectMatrixUnexpected;
        return FALSE;
    }
    if (preflightReply) {
        ++preflightCalls;
        ZeroMemory(reply, sizeof(*reply));
        if (lstrcmpW(base, activationBase) || lstrcmpW(method, L"POST") ||
            lstrcmpW(path, L"/api/script-command/fixture/activate?preflight=1") || authorization) return FALSE;
        reply->status = preflightStatus;
        reply->length = lstrlenA(preflightReply);
        reply->body = (char *)HeapAlloc(GetProcessHeap(), 0, reply->length + 1);
        if (!reply->body) return FALSE;
        CopyMemory(reply->body, preflightReply, reply->length + 1);
        return TRUE;
    }
    if (activationReply) {
        ++activationCalls;
        ZeroMemory(reply, sizeof(*reply));
        if (lstrcmpW(base, activationBase) || lstrcmpW(method, L"POST") ||
            lstrcmpW(path, L"/api/script-command/fixture/activate") || authorization) return FALSE;
        reply->status = activationStatus;
        reply->length = lstrlenA(activationReply);
        reply->body = (char *)HeapAlloc(GetProcessHeap(), 0, reply->length + 1);
        if (!reply->body) return FALSE;
        CopyMemory(reply->body, activationReply, reply->length + 1);
        return TRUE;
    }
    if (lstrcmpW(path, L"/api/script-launch/resolve"))
        return cx_adapter_request(base, method, path, authorization, json, timeout, limit, reply, error, cap);
    ++resolveCalls; ZeroMemory(reply, sizeof(*reply));
    if (lstrcmpW(base, L"https://fixture.invalid") || lstrcmpW(method, L"POST") || authorization) return FALSE;
    count = jparse(json, lstrlenA(json), tokens, 32); value = count > 0 ? jkey(json, tokens, 0, "identity") : -1;
    if (!jwstr(json, tokens, value, identity, 128)) return FALSE;
    WideCharToMultiByte(CP_UTF8, 0, identity, -1, ascii, 128, NULL, NULL);
    if (resolveMode == 3) lstrcpyA(body, "{\"message\":\"fixture denied\"}");
    else wsprintfA(body, "{\"origin\":\"%s\",\"identity\":\"%s\",\"token\":\"sr_fixture_verified_session_0123456789\",\"expiresAt\":\"2099-01-01T00:00:00Z\",\"heartbeatUrl\":\"/heartbeat\",\"parameters\":{\"cx.new.work.answer-retry\":4}}",
        resolveMode == 2 ? "https://other.invalid" : "https://fixture.invalid", ascii);
    reply->status = resolveMode == 3 ? 403 : 200; reply->length = lstrlenA(body);
    reply->body = (char *)HeapAlloc(GetProcessHeap(), 0, reply->length + 1);
    if (!reply->body) return FALSE;
    CopyMemory(reply->body, body, reply->length + 1); return TRUE;
#endif
}

/* ---- 设备槽位替身实现 ---------------------------------------------------- */

/* 最近一次上报的 (deviceId, count)：用于断言「device_id 是宿主的、
   count 是当前会话数」。 */
static WCHAR lastReportDeviceId[CX_DEVICE_ID_CAP];
static int lastReportCount = -1;
static DWORD reportCalls, quotaCalls;
static DWORD reportFailuresRemaining, reportReceipts;
/* 配额查询结果由用例指定。 */
static BOOL quotaFetchResult = FALSE;
static int quotaLimit, quotaUsed, quotaAvailable;
static WCHAR quotaLimitSource[32];

static BOOL test_device_quota_fetch(const WCHAR *baseUrl, const WCHAR *apiKey,
    const WCHAR *deviceId, CX_DEVICE_PROBE probe, CX_DEVICE_QUOTA *quota) {
    (void)baseUrl; (void)apiKey; (void)deviceId; (void)probe;
    ++quotaCalls;
    if (!quota) return FALSE;
    ZeroMemory(quota, sizeof(*quota));
    if (!quotaFetchResult) {
        lstrcpynW(quota->error, L"mock quota unavailable", 256);
        return FALSE;
    }
    quota->known = TRUE;
    quota->limit = quotaLimit;
    quota->used = quotaUsed;
    quota->available = quotaAvailable;
    home_copy(quota->limitSource, CX_DEVICE_LIMIT_SOURCE_CAP, quotaLimitSource);
    return TRUE;
}
static BOOL test_device_sessions_report(const WCHAR *baseUrl, const WCHAR *apiKey,
    const WCHAR *deviceId, int count, DWORD timeoutMs, WCHAR *error, DWORD errorCap) {
#ifdef CX_OWNED_COLD_HOST_LIFECYCLE
    /* Only the real device-quota adapter boundary is stubbed in this build. */
    return cx_device_sessions_report(baseUrl, apiKey, deviceId, count, timeoutMs, error, errorCap);
#else
    (void)baseUrl; (void)apiKey; (void)timeoutMs;
    ++reportCalls;
    home_copy(lastReportDeviceId, CX_DEVICE_ID_CAP, deviceId);
    lastReportCount = count;
    if (reportFails || reportFailuresRemaining) {
        if (reportFailuresRemaining) --reportFailuresRemaining;
        if (error && errorCap) lstrcpynW(error, L"mock report failure", (int)errorCap);
        return FALSE;
    }
    ++reportReceipts;
    if (error && errorCap) error[0] = 0;
    return TRUE;
#endif
}

static CX_HOME_CONFIG shared, separate;
static char settingsOutput[CX_OPTIONS_JSON_CAP];
static WCHAR errorText[512], browserKind[16];
static DWORD dialogInspections, homeInspections;
static BOOL examCalled;

static void output(const char *value) {
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), value, (DWORD)lstrlenA(value), &written, NULL);
}
static void check(BOOL passed, const char *name) {
    output(passed ? "PASS " : "FAIL "); output(name); output("\n");
    if (!passed) ++failures;
}
#include "ordinary-source-store-tests.inc"
static BOOL contains(const char *text, const char *needle) {
    DWORD i, k;
    for (i = 0; text[i]; ++i) {
        for (k = 0; needle[k] && text[i + k] == needle[k]; ++k) { }
        if (!needle[k]) return TRUE;
    }
    return FALSE;
}
static DWORD count_occurrences(const char *text, const char *needle) {
    DWORD count = 0, i, k, length = (DWORD)lstrlenA(needle);
    if (!length) return 0;
    for (i = 0; text[i]; ++i) {
        for (k = 0; k < length && text[i + k] == needle[k]; ++k) { }
        if (k == length) { ++count; i += length - 1; }
    }
    return count;
}
static int directCaptureMode;
static BOOL directCaptureOk;
static const WCHAR *directFailureText;
static DWORD plainOpenCalls;
BOOL cx_open_local_client_file(HWND owner, const WCHAR *path, WCHAR *error, DWORD cap) {
    ++plainOpenCalls;
    check(IsWindow(owner) && !lstrcmpW(path, directCaptureClient),
        "ordinary open receives exactly the client shown on the practice page");
    if (plainOpenCalls == 1) {
        home_copy(error, cap, L"已取消打开客户端。");
        return FALSE;
    }
    return TRUE;
}
static BOOL test_direct_failed(CX_OPTIONS *received, WCHAR *error, DWORD cap) {
    (void)received;
    home_copy(error, cap, directFailureText);
    return FALSE;
}
static BOOL test_direct_capture(CX_OPTIONS *received, WCHAR *error, DWORD cap) {
    (void)error; (void)cap;
    ++directCallbacks;
    directCaptureOk = received && received->practiceClientPicked && received->clientPathSet
        && !lstrcmpW(received->clientPath, directCaptureClient)
        && received->injectModeSet && !lstrcmpW(received->injectMode, directExpectedMode)
        && received->proxyTargetSet && !lstrcmpW(received->proxyTarget, directExpectedCarrier)
        && received->stopClientOnExit;
    if (!directCaptureOk) return TRUE;
    if (directCaptureMode == 0) {
        directCaptureOk = received->answerModeAuto && !received->autoSubmit
            && contains(received->sharedSettingsJson, "\"cx.new.study.enableAnswer\":false")
            && contains(received->sharedSettingsJson, "\"cx.new.study.upload\":\"save\"")
            && contains(received->sharedSettingsJson, "\"cx.new.study.mode\":\"manually\"")
            && contains(received->sharedSettingsJson, "\"common.settings.windows-manual-answer-count\":3")
            && !contains(received->sharedSettingsJson, "tk_fixture_direct");
    } else {
        directCaptureOk = !received->answerModeAuto
            && contains(received->sharedSettingsJson, "\"common.settings.windows-manual-answer-count\":3")
            && contains(received->sharedSettingsJson, "\"script.ui.panelMode\":\"hold\"")
            && contains(received->sharedSettingsJson, "tk_fixture_direct")
            && !contains(received->sharedSettingsJson, "\"cx.new.study.enableAnswer\":false");
    }
    return TRUE;
}
static BOOL CALLBACK find_window(HWND window, LPARAM parameter) {
    struct { const WCHAR *name; HWND found; } *search = (void *)parameter;
    DWORD pid; WCHAR name[80];
    GetWindowThreadProcessId(window, &pid);
    if (pid == GetCurrentProcessId() && GetClassNameW(window, name, 80) && !lstrcmpW(name, search->name)) {
        search->found = window; return FALSE;
    }
    return TRUE;
}
static HWND owned_window(const WCHAR *name) {
    struct { const WCHAR *name; HWND found; } search;
    search.name = name; search.found = NULL; EnumWindows(find_window, (LPARAM)&search); return search.found;
}
static void clear_messages(void) {
    MSG message;
    while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) {
        if (message.message != WM_QUIT) { TranslateMessage(&message); DispatchMessageW(&message); }
    }
}
static BOOL test_home_exam_noop(CX_OPTIONS *value, WCHAR *error, DWORD cap) {
    (void)value; (void)error; (void)cap; return TRUE;
}
static HOME_STATE *make_home(void) {
    HOME_STATE *state = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*state));
    if (!state || !home_reserve_slot(state, 0) || !home_reserve_ready(state)) ExitProcess(3);
    state->options = &testOptions; state->config = &shared;
    state->examRun = test_home_exam_noop; /* this fixture represents the full home, not HEAD-only diagnostics */
    state->window = CreateWindowExW(0, HOME_CLASS, L"Home test", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
        0, 0, 840, 510, NULL, NULL, home_instance, state);
    if (!state->window) ExitProcess(4);
    state->list = home_control(0, L"LISTBOX", L"", WS_CHILD, 0, 0, 100, 100, state->window, HOME_SESSION_LIST);
    state->status = home_control(0, L"STATIC", L"", WS_CHILD, 0, 100, 100, 20, state->window, HOME_STATUS);
    return state;
}
static void free_home(HOME_STATE *state) {
    if (state->worker) {
        SetEvent(fetchRelease);
        WaitForSingleObject(state->worker, 5000);
        CloseHandle(state->worker); state->worker = NULL;
    }
    if (state->verifyJob) {
        InterlockedExchange(&state->verifyJob->cancelled, 1);
        if (state->verifyJob->stop) SetEvent(state->verifyJob->stop);
    }
    if (state->verifyWorker) {
        WaitForSingleObject(state->verifyWorker, 5000);
        CloseHandle(state->verifyWorker); state->verifyWorker = NULL;
    }
    if (state->verifyJob) {
        if (state->verifyJob->stop) CloseHandle(state->verifyJob->stop);
        SecureZeroMemory(state->verifyJob, sizeof(*state->verifyJob));
        HeapFree(GetProcessHeap(), 0, state->verifyJob);
        state->verifyJob = NULL;
    }
    state->verifyPending = FALSE;
    if (IsWindow(state->window)) DestroyWindow(state->window);
    clear_messages(); home_free_tables(state); SecureZeroMemory(state, sizeof(*state)); HeapFree(GetProcessHeap(), 0, state);
}

static void script_denial_notice_tests(void) {
    static const char bootstrap[] =
        "\"common.settings.tiku-adapter.baseurl\":\"https://activation.example.invalid/\","
        "\"common.settings.tiku-adapter.script-activation-token\":\"fixture-once\","
        "\"common.settings.tiku-adapter.script-session-url\":\"https://activation.example.invalid/api/script-command/fixture/activate\"";
    static const char setting[] = ",\"common.settings.tiku-adapter.script-notify-on-denied\":";
    static const char denied[] = "{\"code\":\"SCRIPT_ACTIVATION_UNAVAILABLE\",\"message\":\"脚本激活资格不可用或已使用\"}";
    static const struct {
        const char *preference;
        const char *response;
        DWORD status;
        BOOL quiet, silent, expectedErrorCleared;
        DWORD expectedNotices;
        const WCHAR *expectedNotice;
        const char *label;
    } cases[] = {
        { "true", denied, 409, FALSE, FALSE, TRUE, 1, L"脚本激活资格不可用或已使用", "explicit opt-in shows the actual activation-code rejection reason" },
        { "false", denied, 409, FALSE, FALSE, FALSE, 0, NULL, "Boolean false keeps the actual reason without a box" },
        { NULL, denied, 409, FALSE, FALSE, FALSE, 0, NULL, "missing preference keeps the actual reason without a box" },
        { "\"true\"", denied, 409, FALSE, FALSE, FALSE, 0, NULL, "string true cannot opt into a warning" },
        { "true", denied, 409, TRUE, FALSE, TRUE, 1, L"脚本激活资格不可用或已使用", "explicit opt-in overrides quiet mode" },
        { "true", denied, 409, FALSE, TRUE, TRUE, 1, L"脚本激活资格不可用或已使用", "explicit opt-in overrides silent mode" },
        { "true", "{\"code\":\"SCRIPT_REJECTED\",\"message\":\"fixture generic rejection reason\"}", 402, FALSE, FALSE, TRUE, 1, L"fixture generic rejection reason", "generic API rejection shows its actual reason" }
    };
    DWORD i;
    for (i = 0; i < ARRAYSIZE(cases); ++i) {
        BOOL applied;
        cx_options_init(&testOptions); cx_home_config_init(&shared);
        testOptions.quiet = cases[i].quiet; testOptions.silentScenario = cases[i].silent;
        wsprintfA(testOptions.sharedSettingsJson, "%s%s%s", bootstrap,
            cases[i].preference ? setting : "", cases[i].preference ? cases[i].preference : "");
        testOptions.sharedSettingsLength = (DWORD)lstrlenA(testOptions.sharedSettingsJson);
        testOptions.sharedSettingsSet = TRUE;
        activationReply = cases[i].response; activationStatus = cases[i].status;
        activationCalls = denialNoticeCalls = 0; denialNoticeMatchesExpected = FALSE; errorText[0] = 0;
        expectedNoticeText = cases[i].expectedNotice;
        applied = cx_home_config_apply_options(&shared, &testOptions, errorText, ARRAYSIZE(errorText));
        check(!applied, cases[i].label);
        check(activationCalls == 1, "activation denial calls the API once");
        check(denialNoticeCalls == cases[i].expectedNotices
            && (!denialNoticeCalls || denialNoticeMatchesExpected), "activation notice matches preference and API reason");
        check((errorText[0] == 0) == cases[i].expectedErrorCleared, "activation error is cleared only after an opted-in notice");
        check(!shared.apiKey[0] && !shared.scriptIdentity[0] && !cx_script_lease_active(),
            "rejected activation leaves runtime credentials and lease empty");
    }
    cx_options_init(&testOptions); cx_home_config_init(&shared);
    testOptions.debugMode = TRUE;
    wsprintfA(testOptions.sharedSettingsJson, "%s", bootstrap);
    testOptions.sharedSettingsLength = (DWORD)lstrlenA(testOptions.sharedSettingsJson);
    testOptions.sharedSettingsSet = TRUE;
    activationReply = denied; activationStatus = 409;
    activationCalls = denialNoticeCalls = 0; denialNoticeMatchesExpected = FALSE; errorText[0] = 0;
    expectedNoticeText = L"脚本激活资格不可用或已使用";
    check(!cx_home_config_apply_options(&shared, &testOptions, errorText, ARRAYSIZE(errorText))
        && activationCalls == 1 && denialNoticeCalls == 1 && denialNoticeMatchesExpected
        && shared.debugNoticeShown && errorText[0],
        "debug mode shows activation failure once and preserves the reason for the PowerShell window");
    activationReply = NULL; errorText[0] = 0;
    cx_options_init(&testOptions); cx_home_config_init(&shared);
}

static void script_lan_http_activation_tests(void) {
    static const WCHAR lanBase[] = L"http://192.168.1.8:8680";
    static const WCHAR publicHTTP[] = L"http://guangzhou.zelly.cn:10086";
    static const char denied[] = "{\"code\":\"SCRIPT_ACTIVATION_UNAVAILABLE\",\"message\":\"fixture denied\"}";
    const WCHAR *previousBase = activationBase;
    const char *previousReply = activationReply;
    const char *bootstrap = "\"common.settings.tiku-adapter.baseurl\":\"http://192.168.1.8:8680\","
        "\"common.settings.tiku-adapter.script-activation-token\":\"fixture-once\","
        "\"common.settings.tiku-adapter.script-session-url\":\"http://192.168.1.8:8680/api/script-command/fixture/activate\"";
    cx_adapter_approve_lan(NULL);
    activationBase = lanBase;
    activationReply = denied;
    activationStatus = 409;
    activationCalls = 0;
    cx_options_init(&testOptions);
    cx_home_config_init(&shared);
    wsprintfA(testOptions.sharedSettingsJson, "%s", bootstrap);
    testOptions.sharedSettingsLength = (DWORD)lstrlenA(testOptions.sharedSettingsJson);
    testOptions.sharedSettingsSet = TRUE;
    errorText[0] = 0;
    check(!cx_home_config_apply_options(&shared, &testOptions, errorText, ARRAYSIZE(errorText)),
        "a rejected LAN HTTP activation still finishes normally as a rejection");
    check(activationCalls == 1 && cx_adapter_private_http(lanBase),
        "managed script activation auto-approves only its exact private LAN HTTP base");
    cx_adapter_approve_lan(NULL);
    activationBase = publicHTTP;
    activationCalls = 0;
    cx_options_init(&testOptions);
    cx_home_config_init(&shared);
    wsprintfA(testOptions.sharedSettingsJson,
        "\"common.settings.tiku-adapter.baseurl\":\"http://guangzhou.zelly.cn:10086\","
        "\"common.settings.tiku-adapter.script-activation-token\":\"fixture-once\","
        "\"common.settings.tiku-adapter.script-session-url\":\"http://guangzhou.zelly.cn:10086/api/script-command/fixture/activate\"");
    testOptions.sharedSettingsLength = (DWORD)lstrlenA(testOptions.sharedSettingsJson);
    testOptions.sharedSettingsSet = TRUE;
    errorText[0] = 0;
    check(!cx_home_config_apply_options(&shared, &testOptions, errorText, ARRAYSIZE(errorText))
        && activationCalls == 1 && !cx_adapter_private_http(publicHTTP),
        "managed script activation never approves a public HTTP base");
    cx_adapter_approve_lan(NULL);
    activationBase = previousBase;
    activationReply = previousReply;
    activationStatus = 0;
    errorText[0] = 0;
    cx_options_init(&testOptions);
    cx_home_config_init(&shared);
}

static void script_preflight_tests(void) {
    static const char bootstrap[] =
        "\"common.settings.tiku-adapter.baseurl\":\"https://activation.example.invalid/\","
        "\"common.settings.tiku-adapter.script-activation-token\":\"fixture-once\","
        "\"common.settings.tiku-adapter.script-session-url\":\"https://activation.example.invalid/api/script-command/fixture/activate\"";
    static const char busy[] = "{\"code\":\"SCRIPT_DEVICE_BUSY\",\"message\":\"该脚本已有设备在线\"}";
    cx_options_init(&testOptions);
    cx_home_config_init(&shared);
    preflightCalls = 0;
    check(cx_home_config_preflight_script(&testOptions, errorText, ARRAYSIZE(errorText)) && preflightCalls == 0,
        "a non-script launch performs no activation preflight");
    wsprintfA(testOptions.sharedSettingsJson, "%s", bootstrap);
    testOptions.sharedSettingsLength = (DWORD)lstrlenA(testOptions.sharedSettingsJson);
    testOptions.sharedSettingsSet = TRUE;
    preflightReply = busy;
    preflightStatus = 409;
    errorText[0] = 0;
    check(!cx_home_config_preflight_script(&testOptions, errorText, ARRAYSIZE(errorText))
        && preflightCalls == 1 && !lstrcmpW(errorText, L"该脚本已有设备在线"),
        "busy preflight rejects before any client start and preserves the service reason");
    preflightReply = "";
    preflightStatus = 204;
    preflightCalls = 0;
    errorText[0] = 0;
    check(cx_home_config_preflight_script(&testOptions, errorText, ARRAYSIZE(errorText))
        && preflightCalls == 1 && !errorText[0],
        "an available preflight succeeds without consuming or presenting a ticket");
    preflightReply = NULL;
    preflightStatus = 0;
    preflightCalls = 0;
    errorText[0] = 0;
    cx_options_init(&testOptions);
    cx_home_config_init(&shared);
}

static void settings_tests(void) {
    HOME_STATE *state = make_home(); DWORD length = 0;
    const char *initial = "\"common.settings.keep\":true,\"common.settings.override\":1";
    lstrcpyA(testOptions.sharedSettingsJson, "\"common.settings.tiku-adapter.baseurl\":\"https://saved.example/\",\"common.settings.tiku-adapter.key\":\"tk_saved\"");
    testOptions.sharedSettingsLength = (DWORD)lstrlenA(testOptions.sharedSettingsJson); testOptions.sharedSettingsSet = TRUE;
    check(cx_home_config_apply_options(&shared, &testOptions, errorText, 512)
        && !lstrcmpW(shared.adapterBaseUrl, L"https://saved.example/") && !lstrcmpW(shared.apiKey, L"tk_saved"),
        "homepage inherits the existing adapter address and credentials without replacing them with defaults");
    lstrcpyA(testOptions.sharedSettingsJson, initial); testOptions.sharedSettingsLength = (DWORD)lstrlenA(initial); testOptions.sharedSettingsSet = TRUE;
    home_copy(shared.settingsJson, CX_HOME_SETTINGS_CAP,
        L"{\"common.settings.override\":2,\"cx.new.work.retry\":true,\"question.cache.secret\":\"discard\",\"cx.new.unknown.secret\":9}");
    home_copy(shared.apiKey, CX_HOME_API_KEY_CAP, L"tk_quoted\"key\\tail");
    check(home_build_settings(state, &shared, settingsOutput, sizeof(settingsOutput), &length, errorText, 512)
        && contains(settingsOutput, "\"common.settings.keep\":true")
        && contains(settingsOutput, "\"common.settings.override\":2")
        && contains(settingsOutput, "\"cx.new.work.retry\":true"),
        "settings merge preserves shared values and applies allowed overrides");
    check(!contains(settingsOutput, "question.cache.secret") && !contains(settingsOutput, "cx.new.unknown.secret"),
        "settings exclude question caches and unknown namespaces");
    check(contains(settingsOutput, "tk_quoted\\\"key\\\\tail"), "adapter credentials are escaped as JSON values");
    check(!lstrcmpA(testOptions.sharedSettingsJson, initial), "building session settings does not overwrite shared options");
    home_copy(shared.settingsJson, CX_HOME_SETTINGS_CAP, L"{");
    check(!home_build_settings(state, &shared, settingsOutput, sizeof(settingsOutput), &length, errorText, 512),
        "malformed settings JSON is rejected");
    home_copy(shared.settingsJson, CX_HOME_SETTINGS_CAP, L"{}");
    free_home(state);
}

static void CALLBACK dialog_tick(HWND window, UINT message, UINT_PTR timer, DWORD time) {
    HWND dialog = owned_window(SETTINGS_CLASS); HICON icon;
    (void)window; (void)message; (void)time;
    if (!dialog) return;
    KillTimer(NULL, timer); ++dialogInspections;
    icon = LoadIconW(home_instance, MAKEINTRESOURCEW(CX_RESOURCE_APP_ICON));
    check(icon && (HICON)SendMessageW(dialog, WM_GETICON, ICON_BIG, 0) == icon,
        "settings dialog binds the actual application window icon");
    check(!GetDlgItem(dialog, 1509) && !GetDlgItem(dialog, 1501),
        "settings dialog omits the advanced JSON editor and local CRX input");
    check(!GetDlgItem(dialog, 1502) && !GetDlgItem(dialog, 1503)
        && !FindWindowExW(dialog, NULL, L"STATIC", L"访问令牌"),
        "preference pages cannot edit the service or token");
    check((GetDlgItem(dialog, SETTINGS_BROWSER) != NULL) == (dialogInspections == 1),
        "only custom sessions show a browser selector");
    check(GetDlgItem(dialog, SETTINGS_PANEL_ENABLED) && GetDlgItem(dialog, SETTINGS_PANEL_COLLAPSED)
        && GetDlgItem(dialog, SETTINGS_PANEL_TOP) && GetDlgItem(dialog, SETTINGS_PANEL_RIGHT)
        && GetDlgItem(dialog, SETTINGS_PANEL_WIDTH) && GetDlgItem(dialog, SETTINGS_PANEL_THEME),
        "settings dialog exposes panel visibility, collapse, position, width, and theme controls");
    check(!GetDlgItem(dialog, 1516) && !GetDlgItem(dialog, 1517)
        && !GetDlgItem(dialog, 1542) && !GetDlgItem(dialog, 1553),
        "shared and custom session dialogs have no manual trigger or shortcut fields");
    check(GetDlgItem(dialog, SETTINGS_ANSWER_THREADS) && GetDlgItem(dialog, SETTINGS_ANSWER_DIALOG)
        && GetDlgItem(dialog, SETTINGS_ANSWER_COUNTDOWN) && GetDlgItem(dialog, SETTINGS_ANSWER_RETRY)
        && GetDlgItem(dialog, SETTINGS_AUTO_SUBMIT) && GetDlgItem(dialog, SETTINGS_LOG_ENABLED),
        "settings dialog exposes threads, dialog, countdown, retry, submit, and log controls");
    check(GetDlgItem(dialog, SETTINGS_EXTENSION_ENABLED) && GetDlgItem(dialog, SETTINGS_ENABLE_ANSWER)
        && GetDlgItem(dialog, SETTINGS_AI_FALLBACK) && GetDlgItem(dialog, SETTINGS_ASYNC_SEARCH)
        && GetDlgItem(dialog, SETTINGS_DEEP_THINKING) && GetDlgItem(dialog, SETTINGS_AI_FAILURE)
        && GetDlgItem(dialog, SETTINGS_EXAM_AUTO_SUBMIT) && GetDlgItem(dialog, SETTINGS_LOCAL_CACHE),
        "settings dialog exposes the same exam and AI controls as the extension floating panel");
    SendMessageW(GetDlgItem(dialog, SETTINGS_BROWSER), CB_SETCURSEL, 1, 0);
    SendMessageW(GetDlgItem(dialog, SETTINGS_PANEL_ENABLED), BM_SETCHECK, BST_UNCHECKED, 0);
    SendMessageW(GetDlgItem(dialog, SETTINGS_PANEL_COLLAPSED), BM_SETCHECK, BST_CHECKED, 0);
    SetWindowTextW(GetDlgItem(dialog, SETTINGS_PANEL_TOP), L"30");
    SetWindowTextW(GetDlgItem(dialog, SETTINGS_PANEL_RIGHT), L"40");
    SetWindowTextW(GetDlgItem(dialog, SETTINGS_PANEL_WIDTH), L"520");
    SendMessageW(GetDlgItem(dialog, SETTINGS_PANEL_THEME), CB_SETCURSEL, 2, 0);
    SetWindowTextW(GetDlgItem(dialog, SETTINGS_ANSWER_THREADS), L"2");
    SendMessageW(GetDlgItem(dialog, SETTINGS_ANSWER_DIALOG), BM_SETCHECK, BST_UNCHECKED, 0);
    SetWindowTextW(GetDlgItem(dialog, SETTINGS_ANSWER_COUNTDOWN), L"7");
    SetWindowTextW(GetDlgItem(dialog, SETTINGS_ANSWER_RETRY), L"5");
    SendMessageW(GetDlgItem(dialog, SETTINGS_AUTO_SUBMIT), BM_SETCHECK, BST_UNCHECKED, 0);
    SendMessageW(GetDlgItem(dialog, SETTINGS_LOG_ENABLED), BM_SETCHECK, BST_UNCHECKED, 0);
    SendMessageW(GetDlgItem(dialog, SETTINGS_EXTENSION_ENABLED), BM_SETCHECK, BST_UNCHECKED, 0);
    SendMessageW(GetDlgItem(dialog, SETTINGS_ENABLE_ANSWER), BM_SETCHECK, BST_UNCHECKED, 0);
    SendMessageW(GetDlgItem(dialog, SETTINGS_AI_FALLBACK), BM_SETCHECK, BST_CHECKED, 0);
    SendMessageW(GetDlgItem(dialog, SETTINGS_ASYNC_SEARCH), CB_SETCURSEL, 1, 0);
    SendMessageW(GetDlgItem(dialog, SETTINGS_DEEP_THINKING), BM_SETCHECK, BST_CHECKED, 0);
    SendMessageW(GetDlgItem(dialog, SETTINGS_AI_FAILURE), CB_SETCURSEL, 1, 0);
    SendMessageW(GetDlgItem(dialog, SETTINGS_EXAM_AUTO_SUBMIT), BM_SETCHECK, BST_CHECKED, 0);
    SendMessageW(GetDlgItem(dialog, SETTINGS_LOCAL_CACHE), BM_SETCHECK, BST_UNCHECKED, 0);
    SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(SETTINGS_SAVE, BN_CLICKED), 0);
}
static BOOL ordinary_automatic_settings(HOME_STATE *state, const CX_HOME_CONFIG *config, DWORD *length) {
    BOOL ok;
    if (!home_device_begin_injection(state, L"11111111-1111-4111-8111-111111111111")) return FALSE;
    ok = home_build_settings(state, config, settingsOutput, sizeof(settingsOutput), length, errorText, 512)
        && contains(settingsOutput, "\"common.settings.windows-answer-mode\":\"auto\"")
        && !contains(settingsOutput, "windows-answer-key")
        && contains(settingsOutput, "\"common.settings.extension-enabled\":false")
        && contains(settingsOutput, "\"cx.new.study.enableAnswer\":false")
        && contains(settingsOutput, "\"common.settings.windows-auto-submit\":false");
    home_device_end_injection(state);
    return ok;
}

static void dialog_tests(void) {
    HOME_STATE *state = make_home(); BOOL accepted; DWORD outputLength = 0;
    home_copy(shared.apiKey, CX_HOME_API_KEY_CAP, L"tk_shared");
    if (!SetTimer(NULL, 0, 20, dialog_tick)) ExitProcess(5);
    accepted = home_settings_dialog(state, FALSE, L"edge", &separate, browserKind, 16);
    check(accepted && ordinary_automatic_settings(state, &separate, &outputLength),
        "custom browser session has fixed automatic mode and preserves disabled controls");
    check(accepted && !lstrcmpW(separate.apiKey, L"tk_shared") && !lstrcmpW(browserKind, L"chrome"),
        "separate settings retain the shared owner without a second credential form");
    check(contains(settingsOutput, "\"common.settings.windows-panel-enabled\":false")
        && contains(settingsOutput, "\"common.settings.windows-panel-collapsed\":true")
        && contains(settingsOutput, "\"common.settings.windows-panel-top\":30")
        && contains(settingsOutput, "\"common.settings.windows-panel-right\":40")
        && contains(settingsOutput, "\"common.settings.windows-panel-width\":520")
        && contains(settingsOutput, "\"common.settings.windows-panel-theme\":\"green\""),
        "native form emits panel settings as valid shared settings");
    check(contains(settingsOutput, "\"common.settings.windows-answer-threads\":2")
        && contains(settingsOutput, "\"common.settings.windows-show-answer-dialog\":false")
        && contains(settingsOutput, "\"common.settings.windows-answer-countdown\":7")
        && contains(settingsOutput, "\"common.settings.windows-answer-retry\":5")
        && contains(settingsOutput, "\"common.settings.windows-auto-submit\":false")
        && contains(settingsOutput, "\"common.settings.windows-log-enabled\":false"),
        "native form emits answer and logging settings as valid shared settings");
    check(contains(settingsOutput, "\"common.settings.extension-enabled\":false")
        && contains(settingsOutput, "\"cx.new.study.enableAnswer\":false")
        && contains(settingsOutput, "\"cx.new.study.enableAIFallbackAnswer\":true")
        && contains(settingsOutput, "\"cx.new.study.useAsyncTikuSearch\":false")
        && contains(settingsOutput, "\"cx.new.study.deepThinking\":true")
        && contains(settingsOutput, "\"cx.new.study.aiFallbackFailureAction\":\"skip\"")
        && contains(settingsOutput, "\"cx.new.study.enableExamAutoSubmit\":true")
        && contains(settingsOutput, "\"cx.new.study.enableLocalQuestionCache\":false"),
        "native form emits extension floating-panel settings as shared settings");
    check(!lstrcmpW(shared.apiKey, L"tk_shared") && !lstrcmpW(shared.settingsJson, L"{}"),
        "separate settings never replace the common configuration");
    if (!SetTimer(NULL, 0, 20, dialog_tick)) ExitProcess(5);
    check(home_settings_dialog(state, TRUE, L"edge", NULL, NULL, 0)
        && !lstrcmpW(shared.apiKey, L"tk_shared") && lstrcmpW(shared.settingsJson, L"{}"),
        "saving common preferences preserves the service credential");
    check(ordinary_automatic_settings(state, &shared, &outputLength),
        "shared browser session has fixed automatic mode and preserves disabled controls");
    check(dialogInspections == 2, "all real settings dialogs complete their message loops");
    free_home(state);
}

static void browser_selection_tests(void) {
    WCHAR browser[16], path[128];
    edgeInstalled = TRUE; chromeInstalled = TRUE;
    check(home_find_default_browser(test_find_browser, browser, 16, path, 128)
        && !lstrcmpiW(browser, L"edge") && !lstrcmpW(path, L"C:\\mock\\msedge.exe"),
        "combined browser selection prefers Edge when both browsers are installed");
    edgeInstalled = FALSE;
    check(home_find_default_browser(test_find_browser, browser, 16, path, 128)
        && !lstrcmpiW(browser, L"chrome") && !lstrcmpW(path, L"C:\\mock\\chrome.exe"),
        "combined browser selection falls back to Chrome when Edge is unavailable");
    edgeInstalled = FALSE; chromeInstalled = FALSE;
    check(!home_find_default_browser(test_find_browser, browser, 16, path, 128),
        "combined browser selection reports when neither supported browser is installed");
    chromeInstalled = TRUE;
}

static void test_attach_admitted_device(HOME_STATE *);
static void mock_authorized_update(HOME_STATE *state) {
    test_attach_admitted_device(state);
    lstrcpyW(state->admittedOwner.device, readyTestDevice);
    lstrcpyW(state->deviceId, readyTestDevice);
    lstrcpyW(state->config->adapterBaseUrl, state->admittedOwner.base);
    lstrcpyW(state->config->apiKey, state->admittedOwner.key);
    readyDecisionFixture = state;
    readyTestDecision = READY_TEST_CURRENT;
}

static void worker_tests(void) {
    HOME_STATE *state = make_home(); DWORD start, beforeNetwork = networkCalls; BOOL sawWorker;
    blockFetch = TRUE; ResetEvent(fetchEntered); ResetEvent(fetchRelease);
    mock_authorized_update(state);
    home_begin(state, HOME_UPDATE, NULL, &shared);
    sawWorker = state->worker != NULL && WaitForSingleObject(fetchEntered, 5000) == WAIT_OBJECT_0;
    check(sawWorker, "online extension retrieval runs on a worker thread");
    home_begin(state, HOME_CHROME, L"chrome", &shared);
    check(networkCalls == beforeNetwork + 1, "a second action cannot start another in-flight operation");
    SendMessageW(state->window, WM_CLOSE, 0, 0);
    check(IsWindow(state->window) && state->closing && state->worker,
        "closing during a download retains the window until worker completion");
    SetEvent(fetchRelease); start = GetTickCount();
    while (IsWindow(state->window) && GetTickCount() - start < 5000) {
        clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
    }
    check(!state->worker, "the completed download worker is joined and its handle released");
    check(!browserStarts, "HTTP download failure never starts a browser");
    check(!IsWindow(state->window), "closing intention survives a failed download and finishes shutdown");
    readyDecisionFixture = NULL; free_home(state); blockFetch = FALSE;

    state = make_home(); mockCachePackage = TRUE; rejectFirstVerify = TRUE; verifyCalls = 0;
    testOptions.noDiskWrite = TRUE;
    {
        DWORD beforeFetches = cachedFetches, beforeForced = forcedFetches;
        home_begin(state, HOME_EDGE, L"edge", &shared); start = GetTickCount();
        while (state->worker && GetTickCount() - start < 5000) {
            clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
        }
        check(cachedFetches == beforeFetches && forcedFetches == beforeForced && !verifyCalls,
            "a session without confirmed agreement cannot fetch even a cached extension");
        beforeForced = forcedFetches;
        home_begin(state, HOME_UPDATE, NULL, &shared); start = GetTickCount();
        while (state->worker && GetTickCount() - start < 5000) {
            clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
        }
        check(forcedFetches == beforeForced && !state->operationOK, "unsigned manual update cannot reach the provider");
        mock_authorized_update(state);
        home_begin(state, HOME_UPDATE, NULL, &shared); start = GetTickCount();
        while (state->worker && GetTickCount() - start < 5000) {
            clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
        }
        check(!state->operationOK && verifyCalls==1 && forcedFetches==beforeForced+1,
            "a package that fails the ordinary channel check cannot pass a manual update");
        beforeForced=forcedFetches;
        rejectFirstVerify = FALSE;
        home_begin(state, HOME_UPDATE, NULL, &shared); start = GetTickCount();
        while (state->worker && GetTickCount() - start < 5000) {
            clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
        }
        check(forcedFetches == beforeForced + 1 && state->operationOK && lastCacheNoDiskWrite && lastCachePathMatched,
            "verified manual update bypasses the cache and honors no-disk-write");
        readyDecisionFixture = NULL;
    }
    testOptions.noDiskWrite = FALSE; mockCachePackage = FALSE; rejectFirstVerify = FALSE;
    free_home(state);

    state = make_home();
    state->sessions[0].session = (CX_BROWSER_SESSION *)(UINT_PTR)1;
    home_copy(state->sessions[0].browser, 16, L"edge");
    home_copy(state->sessions[0].version, 64, L"1.2.3");
    home_refresh_list(state);
    check(SendMessageW(state->list, LB_GETCURSEL, 0, 0) != LB_ERR,
        "first owned browser session is selected automatically in the home list");
    SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_CLOSE_SESSION, BN_CLICKED), 0);
    start = GetTickCount();
    while (state->worker && GetTickCount() - start < 5000) {
        clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
    }
    clear_messages();
    check(!state->sessions[0].session && closedSessions == 1 && destroyedSessions == 1,
        "close selected session closes and destroys the automatically selected browser");
    check(SendMessageW(state->list, LB_GETCOUNT, 0, 0) == 0,
        "closed browser session is removed from the home list");
    free_home(state);

    state = make_home(); closedSessions = 0; destroyedSessions = 0;
    state->sessions[0].session = (CX_BROWSER_SESSION *)(UINT_PTR)1;
    state->sessions[1].session = (CX_BROWSER_SESSION *)(UINT_PTR)2;
    home_copy(state->sessions[0].browser, 16, L"edge");
    home_copy(state->sessions[1].browser, 16, L"chrome");
    home_refresh_list(state);
    SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_CLOSE_SESSION, BN_CLICKED), 0);
    start = GetTickCount();
    while (state->worker && GetTickCount() - start < 5000) {
        clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
    }
    clear_messages();
    check(!state->sessions[0].session && state->sessions[1].session
        && SendMessageW(state->list, LB_GETCURSEL, 0, 0) != LB_ERR,
        "closing the selected first session selects the next remaining session");
    SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_CLOSE_SESSION, BN_CLICKED), 0);
    start = GetTickCount();
    while (state->worker && GetTickCount() - start < 5000) {
        clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
    }
    clear_messages();
    check(!state->sessions[1].session && SendMessageW(state->list, LB_GETCOUNT, 0, 0) == 0
        && closedSessions == 2 && destroyedSessions == 2,
        "consecutive close actions close and remove every selected session");
    free_home(state);

    closedSessions = 0; destroyedSessions = 0;
    state = make_home();
    {
        HWND closeAll = home_control(0, L"BUTTON", L"关闭全部", WS_CHILD | WS_VISIBLE | WS_DISABLED,
            0, 0, 0, 0, state->window, HOME_CLOSE_ALL);
        if (!home_reserve_slot(state, 4)) ExitProcess(3);
        state->sessions[0].session = (CX_BROWSER_SESSION *)(UINT_PTR)17;
        state->sessions[2].session = (CX_BROWSER_SESSION *)(UINT_PTR)23;
        state->sessions[4].session = (CX_BROWSER_SESSION *)(UINT_PTR)31;
        home_copy(state->sessions[0].browser, 16, L"edge");
        home_copy(state->sessions[2].browser, 16, L"edge");
        home_copy(state->sessions[4].browser, 16, L"chrome");
        home_refresh_list(state);
        home_buttons(state, TRUE);
        check(closeAll && home_open_sessions(state) == 3 && IsWindowEnabled(closeAll),
            "close all is enabled when three owned sessions are listed");
        SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_CLOSE_ALL, BN_CLICKED), (LPARAM)closeAll);
        start = GetTickCount();
        while (state->worker && GetTickCount() - start < 5000) {
            clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
        }
        clear_messages();
        check(closedSessions == 3 && destroyedSessions == 3 && home_open_sessions(state) == 0
            && !state->sessions[0].session && !state->sessions[2].session && !state->sessions[4].session,
            "close all closes and destroys every owned browser session");
        check(IsWindow(state->window) && !state->closing,
            "close all keeps the home open");
        check(!IsWindowEnabled(closeAll),
            "close all disables itself after complete cleanup");
        SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_CLOSE_ALL, BN_CLICKED), (LPARAM)closeAll);
        clear_messages();
        check(!state->worker && IsWindow(state->window) && closedSessions == 3,
            "close all with no remaining sessions is a no-op");
    }
    free_home(state);

    closedSessions = 0; destroyedSessions = 0;
    state = make_home(); state->sessions[0].session = (CX_BROWSER_SESSION *)(UINT_PTR)1;
    home_copy(state->sessions[0].browser, 16, L"edge");
    SendMessageW(state->window, WM_CLOSE, 0, 0); start = GetTickCount();
    while (IsWindow(state->window) && GetTickCount() - start < 5000) {
        clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
    }
    check(!IsWindow(state->window) && closedSessions == 1 && destroyedSessions == 1,
        "shutdown closes and destroys every owned browser session");
    free_home(state);
}

/* ============================================================================
   设备槽位用例（C4-3 / C4-4 / C5-1 / C5-2，对应 141 §5/§8）
   ========================================================================== */

/* device_id / client_instance 的字面量必须与 device-quota.h 一致。
   此处**故意写字面量**而不是引用宏：宏改名时这条要变红。 */
static void device_key_tests(void) {
    check(!lstrcmpA(CX_DEVICE_ID_KEY, "common.settings.device-id"),
        "device storage key literal is common.settings.device-id");
    check(!lstrcmpA(CX_DEVICE_INSTANCE_KEY, "common.settings.device-instance"),
        "client instance storage key literal is common.settings.device-instance");
}

/* 链接是 /NODEFAULTLIB（无 CRT），wcsstr 不可用；这里手写一个窄宽的宽字串查找。 */
static void device_config_path_tests(void) {
    WCHAR path[CX_HOME_EXTENSION_PATH_CAP], expected[CX_HOME_EXTENSION_PATH_CAP];
    DWORD n = GetModuleFileNameW(NULL, expected, ARRAYSIZE(expected));
    if (!n || n >= ARRAYSIZE(expected) - 64) ExitProcess(7);
    while (n && expected[n-1] != L'\\') --n;
    lstrcpyW(expected + n, L"chaoxing_plus_data\\device\\identity.json");
    check(n && cx_device_config_path(NULL, FALSE, path, ARRAYSIZE(path))
        && !lstrcmpiW(path, expected), "ordinary device state defaults to the executable's own data directory");
    check(cx_device_config_path(L"custom data/", FALSE, path, ARRAYSIZE(path))
        && GetFullPathNameW(L"custom data\\device\\identity.json", ARRAYSIZE(expected), expected, NULL)
        && !lstrcmpiW(path, expected), "an explicit data directory also owns the device settings");
    n = (DWORD)lstrlenW(expected);
    check(!cx_device_config_path(L"custom data", FALSE, path, n) && !path[0]
        && cx_device_config_path(L"custom data", FALSE, path, n + 1) && !lstrcmpiW(path, expected),
        "device config path reserves exactly one trailing NUL");
}

static BOOL read_text_file(const WCHAR *path, char **text, DWORD *length) {
    HANDLE file;
    DWORD size, got;
    char *buffer;
    *text = NULL; length[0] = 0;
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    size = GetFileSize(file, NULL);
    buffer = (char *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)size + 1);
    if (!buffer) { CloseHandle(file); return FALSE; }
    if (!ReadFile(file, buffer, size, &got, NULL)) { HeapFree(GetProcessHeap(), 0, buffer); CloseHandle(file); return FALSE; }
    CloseHandle(file);
    buffer[got] = 0;
    *text = buffer; length[0] = got;
    return TRUE;
}
static void device_id_tests(void) {
    WCHAR directory[MAX_PATH], file[MAX_PATH], id[CX_DEVICE_ID_CAP], error[256];
    WCHAR second[CX_DEVICE_ID_CAP], third[CX_DEVICE_ID_CAP];
    char *text = NULL;
    DWORD length = 0;
    HANDLE handle;

    GetTempPathW(MAX_PATH, directory);
    lstrcatW(directory, L"cxdevice-");
    {
        WCHAR unique[32];
        wsprintfW(unique, L"%lu", (unsigned long)GetCurrentProcessId());
        lstrcatW(directory, unique);
    }
    CreateDirectoryW(directory, NULL);
    file[0] = 0;
    lstrcpynW(file, directory, MAX_PATH);
    lstrcatW(file, L"\\config.json");
    DeleteFileW(file);

    /* 文件不存在 → 生成 UUIDv4 并写回。 */
    id[0] = 0; error[0] = 0;
    check(cx_device_id_ensure(file, FALSE, id, CX_DEVICE_ID_CAP, error, 256) && lstrlenW(id) == 36,
        "a missing config file gets a freshly generated device id");
    handle = CreateFileW(file, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    check(handle != INVALID_HANDLE_VALUE,
        "the generated device id is written back to the configuration file (C4-1)");
    if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);

    /* 第二次读：必须复用同一个值（R5 要求宿主槽位跨重启稳定）。 */
    second[0] = 0;
    check(cx_device_id_ensure(file, FALSE, second, CX_DEVICE_ID_CAP, NULL, 0)
        && !lstrcmpW(second, id),
        "a second start reuses the persisted device id instead of regenerating it");

    /* --no-disk-write：文件不存在时不得创建（不绕过「不写盘」约定）。 */
    DeleteFileW(file);
    second[0] = 0;
    check(cx_device_id_ensure(file, TRUE, second, CX_DEVICE_ID_CAP, NULL, 0) && lstrlenW(second) == 36
        && GetFileAttributesW(file) == INVALID_FILE_ATTRIBUTES,
        "--no-disk-write keeps the device id in memory and never creates the config file");

    /* 已有文件但 settings 里没有该键 → 补写，且保留文件里其它内容。 */
    {
        static const char seed[] = "{\"port\":7777,\"settings\":{\"common.settings.keep\":true}}";
        DWORD written = 0;
        handle = CreateFileW(file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (handle != INVALID_HANDLE_VALUE) {
            WriteFile(handle, seed, (DWORD)sizeof(seed) - 1, &written, NULL);
            CloseHandle(handle);
        }
        third[0] = 0;
        check(cx_device_id_ensure(file, FALSE, third, CX_DEVICE_ID_CAP, NULL, 0) && lstrlenW(third) == 36,
            "an existing config without a device id gets one injected");
        text = NULL; length = 0;
        if (read_text_file(file, &text, &length)) {
            check(contains(text, "\"common.settings.device-id\"") && contains(text, "7777")
                && contains(text, "common.settings.keep"),
                "injecting the device id preserves every other key in the config file");
            HeapFree(GetProcessHeap(), 0, text);
        } else check(FALSE, "injected config file is readable");
        /* 再读一次必须拿到同一个值（不是每次生成新的）。 */
        DeleteFileW(file);
    }

    DeleteFileW(file);
    RemoveDirectoryW(directory);
}


static void device_injection_tests(void) {
    HOME_STATE *state = make_home();
    DWORD length = 0;
    home_copy(state->deviceId, CX_DEVICE_ID_CAP, L"11111111-2222-4333-8444-555555555555");

    /* 1) 没置注入上下文（= 考试模式 / 设置对话框预览）时不得出现设备键。 */
    state->injectDeviceKeys = FALSE;
    check(home_build_settings(state, &shared, settingsOutput, sizeof(settingsOutput), &length, errorText, 512)
        && !contains(settingsOutput, "common.settings.device-id")
        && !contains(settingsOutput, "common.settings.device-instance"),
        "device keys are absent while no browser session is being built");

    /* 2) 置上之后必须出现，且 device_id 是宿主的。 */
    check(home_device_begin_injection(state, state->deviceId), "use the confirmed host device");
    home_copy(state->injectInstance, CX_DEVICE_INSTANCE_CAP, L"aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee");
    check(home_build_settings(state, &shared, settingsOutput, sizeof(settingsOutput), &length, errorText, 512)
        && contains(settingsOutput, "\"common.settings.device-id\":\"11111111-2222-4333-8444-555555555555\"")
        && contains(settingsOutput, "\"common.settings.device-instance\":\"aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee\""),
        "browser session settings carry the host device id and this session instance");

    /* 3) 两个会话的 instance 必须不同 —— 必须**执行源码那段原文**
       （home_device_begin_injection），不能在测试里手搓 cx_device_instance_new：
       后者绕过了 home_work 的真实注入路径，把实现改成固定值时用例仍会绿（假钉子）。 */
    {
        WCHAR first[CX_DEVICE_INSTANCE_CAP], second[CX_DEVICE_INSTANCE_CAP];
        DWORD issuedBefore = state->issuedInstanceCount;
        BOOL made = home_device_begin_injection(state, state->deviceId);
        home_copy(first, CX_DEVICE_INSTANCE_CAP, state->injectInstance);
        home_device_end_injection(state);
        made = home_device_begin_injection(state, state->deviceId) && made;
        home_copy(second, CX_DEVICE_INSTANCE_CAP, state->injectInstance);
        home_device_end_injection(state);
        check(made && first[0] && second[0] && lstrcmpW(first, second) != 0,
            "each browser session gets its own client instance");
        check(state->issuedInstanceCount == issuedBefore + 2
            && CompareStringOrdinal(state->issuedInstances[issuedBefore], -1, first, -1, FALSE) == CSTR_EQUAL
            && CompareStringOrdinal(state->issuedInstances[issuedBefore + 1], -1, second, -1, FALSE) == CSTR_EQUAL,
            "single EXE run remembers every issued browser UUID to retry collisions");
        /* 同时验证它确实是 UUIDv4 形态（36 字符、版本位 4、variant 8/9/a/b）。 */
        check(lstrlenW(first) == 36 && first[14] == L'4'
            && (first[19] == L'8' || first[19] == L'9' || first[19] == L'a' || first[19] == L'b'),
            "session client instance is a well formed uuid v4");
        /* 结束注入必须真把上下文清干净（否则设置对话框预览会带出设备键）。 */
        check(!state->injectDeviceKeys && !state->injectInstance[0],
            "ending the injection context clears both flags");
    }

    /* 4) 注入上下文是「每次调用一次性」的：下一次构造（例如考试模式）不得带上设备键。
       注意不能在 home_build_settings 之后就地断言 false —— 真正的清除点在 home_work
       的 done 标签与 cx_home_run 的启动段，这里只验证「没置就绝不出现」这条语义。 */
    state->injectDeviceKeys = FALSE;
    check(home_build_settings(state, &shared, settingsOutput, sizeof(settingsOutput), &length, errorText, 512)
        && !contains(settingsOutput, "common.settings.device-instance"),
        "turning the injection context off removes the device keys again");
    free_home(state);
}

/* C4-4：四个时机各上报一次，且 count 是当前会话数；退出时同步上报 0。 */
/* 等设备线程把结果经 HOME_DEVICE_DONE 交回 UI 线程。
   上报/查询都在独立线程里跑，所以「发起了」和「报到了」是两件事 ——
   用例必须等 settle 之后才看 reportCalls，否则断言的是竞态不是语义。 */
static void drain_device(HOME_STATE *state) {
    DWORD start = GetTickCount();
    while (state->deviceWorker && GetTickCount() - start < 5000) {
        clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
    }
    clear_messages();
}

static void test_attach_consent(HOME_STATE *state) {
    lstrcpyW(state->admittedOwner.logicalDevice, readyTestLogical);
    lstrcpyW(state->admittedOwner.proof, readyTestProof);
    lstrcpyA(state->admittedOwner.version, "v1.0");
    lstrcpyA(state->admittedOwner.hash, readyTestHash);
    lstrcpyA(state->admittedOwner.epoch, "4");
}

static void test_attach_admitted_device(HOME_STATE *state) {
    test_attach_consent(state);
    state->deviceInitialized = TRUE;
    home_copy(state->admittedOwner.base, ARRAYSIZE(state->admittedOwner.base), L"https://fixture.invalid");
    home_copy(state->admittedOwner.key, ARRAYSIZE(state->admittedOwner.key), L"owned-count-fixture");
    home_copy(state->admittedOwner.device, ARRAYSIZE(state->admittedOwner.device), L"host-device-id");
    home_copy(state->deviceId, CX_DEVICE_ID_CAP, state->admittedOwner.device);
}

static BOOL exitReceiptTickSeen;
static void CALLBACK exit_receipt_tick(HWND timerWindow, UINT message, UINT_PTR timer, DWORD time) {
    HWND window = owned_window(HOME_CLASS);
    HOME_STATE *state = window ? (HOME_STATE *)GetWindowLongPtrW(window, GWLP_USERDATA) : NULL;
    (void)timerWindow; (void)message; (void)time;
    KillTimer(NULL, timer);
    if (!state || !state->ordinaryLayout) { PostQuitMessage(1); return; }
    if (!home_reserve_slot(state, 1)) ExitProcess(7);
    exitReceiptTickSeen = TRUE;
    test_attach_admitted_device(state);
    state->sessions[0].session = (CX_BROWSER_SESSION *)(UINT_PTR)10;
    state->sessions[1].session = (CX_BROWSER_SESSION *)(UINT_PTR)11;
    state->heartbeatAt = GetTickCount();
    SendMessageW(window, WM_CLOSE, 0, 0);
}

static void exit_receipt_tests(void) {
    static const struct {
        DWORD failuresBeforeSuccess, posts, receipts;
        const char *name;
    } cases[] = {
        {0, 1, 1, "confirmed exit zero does not POST again in message-loop teardown"},
        {1, 2, 1, "unconfirmed exit zero is retried once in message-loop teardown"},
        {2, 2, 0, "two unconfirmed exit zeros still finish ordinary shutdown"},
    };
    DWORD i, browserCallsBefore = browserStarts, networkCallsBefore = networkCalls;
    BOOL oldShowWindows = showWindows;
    showWindows = FALSE;
    for (i = 0; i < ARRAYSIZE(cases); ++i) {
        char line[100];
        BOOL ok;
        reportCalls = reportReceipts = closedSessions = destroyedSessions = 0;
        reportFailuresRemaining = cases[i].failuresBeforeSuccess;
        lastReportCount = -1;
        exitReceiptTickSeen = FALSE;
        cx_options_init(&testOptions); cx_home_config_init(&shared);
        testOptions.noDiskWrite = testOptions.noDiskWriteSet = TRUE;
        if (!SetTimer(NULL, 0, 20, exit_receipt_tick)) ExitProcess(7);
        ok = cx_home_run(&testOptions, &shared, test_home_exam_noop, errorText, ARRAYSIZE(errorText));
        wsprintfA(line, "EXIT_ZERO failures=%lu posts=%lu receipts=%lu last_count=%d\n",
            (unsigned long)cases[i].failuresBeforeSuccess, (unsigned long)reportCalls,
            (unsigned long)reportReceipts, lastReportCount);
        output(line);
        check(ok && exitReceiptTickSeen && closedSessions == 2 && destroyedSessions == 2 &&
            !owned_window(HOME_CLASS) && reportCalls == cases[i].posts &&
            reportReceipts == cases[i].receipts && lastReportCount == 0 &&
            !lstrcmpW(lastReportDeviceId, L"host-device-id"), cases[i].name);
    }
    showWindows = oldShowWindows;
    check(browserStarts == browserCallsBefore && networkCalls == networkCallsBefore,
        "only owned shutdown and acknowledgement doubles ran; no browser or network was started");
}

void HomeExitReceiptTestMain(void) {
    exit_receipt_tests();
    output(failures ? "ORDINARY HOME EXIT RECEIPTS FAIL\n" : "ORDINARY HOME EXIT RECEIPTS PASS\n");
    ExitProcess(failures ? 1 : 0);
}

static void device_report_tests(void) {
    HOME_STATE *state;
    DWORD start;

    reportCalls = 0; lastReportCount = -1; lastReportDeviceId[0] = 0;
    closedSessions = 0; destroyedSessions = 0;
    state = make_home();
    test_attach_admitted_device(state);

    /* 时机 1：会话启动成功（HOME_OPERATION_DONE 里 pendingSession 落位）。 */
    state->sessions[0].session = NULL;
    state->pendingSession = (CX_BROWSER_SESSION *)(UINT_PTR)7;
    state->pendingSlot = 0;
    state->operation = HOME_EDGE;
    state->operationOK = TRUE;
    home_copy(state->pendingBrowser, 16, L"edge");
    SendMessageW(state->window, HOME_OPERATION_DONE, 0, 0);
    drain_device(state);
    check(reportCalls == 1 && lastReportCount == 1
        && !lstrcmpW(lastReportDeviceId, L"host-device-id"),
        "starting a session reports count=1 with the host device id");

    /* 时机 3：主动关闭一个会话后 count 回到 0。 */
    state->sessions[0].session = (CX_BROWSER_SESSION *)(UINT_PTR)7;
    home_refresh_list(state);
    SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_CLOSE_SESSION, BN_CLICKED), 0);
    start = GetTickCount();
    while (state->worker && GetTickCount() - start < 5000) {
        clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
    }
    drain_device(state);
    check(reportCalls == 2 && lastReportCount == 0,
        "closing the last session reports count=0");
    drain_device(state);
    free_home(state);

    reportCalls = 0; lastReportCount = -1;
    closedSessions = 0; destroyedSessions = 0;
    state = make_home();
    test_attach_admitted_device(state);
    state->sessions[0].session = (CX_BROWSER_SESSION *)(UINT_PTR)14;
    state->sessions[1].session = (CX_BROWSER_SESSION *)(UINT_PTR)15;
    home_copy(state->sessions[0].browser, 16, L"edge");
    home_copy(state->sessions[1].browser, 16, L"chrome");
    home_refresh_list(state);
    SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_CLOSE_ALL, BN_CLICKED), 0);
    start = GetTickCount();
    while (state->worker && GetTickCount() - start < 5000) {
        clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
    }
    clear_messages();
    drain_device(state);
    check(closedSessions == 2 && destroyedSessions == 2 && reportCalls == 1 && lastReportCount == 0,
        "close all reports count=0 after closing both sessions");
    free_home(state);

    /* 时机 2：进程自己退出（cx_browser_poll 报 not running）。 */
    reportCalls = 0; lastReportCount = -1;
    state = make_home();
    test_attach_admitted_device(state);
    state->sessions[0].session = (CX_BROWSER_SESSION *)(UINT_PTR)8;
    state->sessions[1].session = (CX_BROWSER_SESSION *)(UINT_PTR)9;
    runningSession = 8; /* 第 8 号会话「已退出」，第 9 号仍在跑 */
    state->heartbeatAt = GetTickCount(); /* 抑制本轮的 60 秒心跳，只看退出上报 */
    home_poll_sessions(state);
    drain_device(state);
    check(reportCalls == 1 && lastReportCount == 1,
        "a session exiting on its own reports the remaining session count");
    free_home(state);

    /* 时机 4：HOME_EXIT → 同步上报 0（R7 回落）。 */
    reportCalls = 0; lastReportCount = -1;
    closedSessions = 0; destroyedSessions = 0;
    state = make_home();
    test_attach_admitted_device(state);
    state->sessions[0].session = (CX_BROWSER_SESSION *)(UINT_PTR)10;
    state->sessions[1].session = (CX_BROWSER_SESSION *)(UINT_PTR)11;
    state->sessions[2].session = (CX_BROWSER_SESSION *)(UINT_PTR)12;
    SendMessageW(state->window, WM_CLOSE, 0, 0);
    start = GetTickCount();
    while (IsWindow(state->window) && GetTickCount() - start < 5000) {
        clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
    }
    check(reportCalls >= 1 && lastReportCount == 0,
        "exiting with three open sessions reports count=0 (falls back to the host slot)");
    free_home(state);
    runningSession = 0;

    /* 红线 3：上报失败不阻断本地关闭 —— 关掉浏览器是用户的硬需求。 */
    reportCalls = 0; lastReportCount = -1;
    closedSessions = 0; destroyedSessions = 0;
    state = make_home();
    test_attach_admitted_device(state);
    state->sessions[0].session = (CX_BROWSER_SESSION *)(UINT_PTR)13;
    home_refresh_list(state);
    reportFails = TRUE;
    SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_CLOSE_SESSION, BN_CLICKED), 0);
    start = GetTickCount();
    while (state->worker && GetTickCount() - start < 5000) {
        clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
    }
    drain_device(state);
    check(!state->sessions[0].session && closedSessions == 1 && destroyedSessions == 1,
        "a failed session-count report never blocks closing the browser");
    check(reportCalls == 1, "the failed report was actually attempted");
    reportFails = FALSE;
    free_home(state);
}

static void native_browser_run_log_tests(void) {
    HOME_STATE *state = make_home();
    HOME_NATIVE_SCOPE scope;
    char firstLaunch[37];
    WCHAR label[512], expectedLabel[512];
    ZeroMemory(&scope, sizeof(scope));
    state->sessions[0].session = (CX_BROWSER_SESSION *)(UINT_PTR)41;
    state->sessions[0].native = &scope;
    lstrcpynW(scope.owner.base, L"https://fixture.invalid", ARRAYSIZE(scope.owner.base));
    lstrcpynW(scope.owner.key, L"tk_native_browser_complete_log_fixture", ARRAYSIZE(scope.owner.key));
    lstrcpynW(scope.owner.proof, L"agd_0123456789abcdefghijklmnopqrstuvwxyzABCDEFG", ARRAYSIZE(scope.owner.proof));
    lstrcpynW(scope.owner.device, L"host-device-id", ARRAYSIZE(scope.owner.device));
    lstrcpynW(state->sessions[0].instance, L"11111111-2222-4333-8444-555555555555", ARRAYSIZE(state->sessions[0].instance));
    lstrcpynW(state->sessions[0].version, L"6.3.1", ARRAYSIZE(state->sessions[0].version));
    lstrcpynW(state->sessions[0].browser, L"edge", ARRAYSIZE(state->sessions[0].browser));
    home_session_label(&state->sessions[0], label, ARRAYSIZE(label));
    wsprintfW(expectedLabel, L"Edge 临时会话  PID 123  浏览器 UUID 11111111-2222-4333-8444-555555555555  扩展版本 6.3.1");
    check(!lstrcmpW(label, expectedLabel),
        "multi-browser session list shows the browser UUID after the PID");
    GetSystemTimeAsFileTime(&state->pendingReadyAt);
    nativeBrowserLogUploads = 0; nativeBrowserLogRejected = FALSE;
    nativeBrowserLogHasStart = FALSE; nativeBrowserLogHasStop = FALSE; nativeBrowserLogHasCrash = FALSE; nativeBrowserLogFinalCalls = 0;
    check(home_run_log_begin(state, &state->sessions[0]) && state->sessions[0].runLog,
        "native multi-browser start creates an in-memory complete audit");
    home_run_log_tick(state->sessions[0].runLog);
    check(nativeBrowserLogUploads == 1 && nativeBrowserLogHasStart && nativeBrowserLogLastOffset == 0
        && nativeBrowserLogLastInProgress && !nativeBrowserLogFinalCalls,
        "an active browser session streams its initial log segment before exit");
    home_run_log_event(state->sessions[0].runLog, "info", "stop", "Browser session closed in native test");
    home_run_log_finish(state->sessions[0].runLog);
    state->sessions[0].runLog = NULL;
    check(nativeBrowserLogUploads == 2 && nativeBrowserLogHasStart && nativeBrowserLogHasStop &&
        nativeBrowserLogLastOffset > 0 && !nativeBrowserLogLastInProgress && nativeBrowserLogFinalCalls == 1 &&
        nativeBrowserLogTextLength > 0 && !nativeBrowserLogTruncated &&
        !lstrcmpA(nativeBrowserLogVersion, "6.3.1") && !lstrcmpA(nativeBrowserLogDevice, "host-device-id") &&
        !lstrcmpA(nativeBrowserLogBrowser, "11111111-2222-4333-8444-555555555555") &&
        lstrlenA(nativeBrowserLogLaunch) == 36 && lstrlenA(nativeBrowserLogStartedAt) == 24 &&
        !lstrcmpW(nativeBrowserLogBase, L"https://fixture.invalid") &&
        !lstrcmpW(nativeBrowserLogToken, L"tk_native_browser_complete_log_fixture") &&
        !lstrcmpW(nativeBrowserLogProof, L"agd_0123456789abcdefghijklmnopqrstuvwxyzABCDEFG"),
        "finished multi-browser session appends remaining delta and seals the segmented log");
    lstrcpynA(firstLaunch, nativeBrowserLogLaunch, ARRAYSIZE(firstLaunch));
    GetSystemTimeAsFileTime(&state->pendingReadyAt);
    check(home_run_log_begin(state, &state->sessions[0]) && state->sessions[0].runLog,
        "a second browser session creates a separately scoped complete audit");
    home_run_log_event(state->sessions[0].runLog, "error", "crash", "Simulated browser crash 0xC0000005");
    home_run_log_finish(state->sessions[0].runLog); state->sessions[0].runLog = NULL;
    check(nativeBrowserLogUploads == 3 && nativeBrowserLogHasCrash && lstrcmpA(firstLaunch, nativeBrowserLogLaunch) != 0,
        "each native multi-browser session has its own run-log launch UUID and records crash events in Chinese");
    free_home(state);
}

/* C5-1：状态栏文案（limit=0 显示「不限」，Z = max(1, 会话数)）。 */
static void notice_scope_tests(void) {
    HA_STATUS status = {0};
    HA_RECORD *record = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*record));
    HOME_STATE *home = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*home));
    HOME_NATIVE_SCOPE *scope = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*scope));
    CX_OPTIONS *options = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*options));
    if (!record || !home || !scope || !options) ExitProcess(2);
    lstrcpyA(record->version, "v1.0"); lstrcpyA(status.version, record->version);
    lstrcpyA(record->hash, CX_AUTO_DIAGNOSTIC_HASH);
    lstrcpyA(status.hash, CX_BROWSER_NOTICE_HASH);
    check(ha_same_version_conflict(&status, record), "an old signature cannot silently switch to a scoped v1.0");
    status.pending = TRUE;
    check(!ha_same_version_conflict(&status, record) && !ha_same(&status, record),
        "the pending multi-browser preset requires a fresh v1.0 review");
    lstrcpyA(status.hash, CX_EXAM_NOTICE_HASH);
    check(ha_same_version_conflict(&status, record), "a different client preset cannot replace this v1.0");
    status.hash[0] = 'a';
    check(ha_same_version_conflict(&status, record), "an unknown replacement of the same version is rejected");
    lstrcpyA(record->hash, CX_BROWSER_NOTICE_HASH);
    lstrcpyA(status.hash, CX_BROWSER_IMAGE_HASH);
    check(!ha_same_version_conflict(&status, record) && !ha_same(&status, record),
        "image notice must be read and explicitly signed after an earlier v1.0");
    status.pending = FALSE;
    check(ha_same_version_conflict(&status, record), "no automatic v1.0 image acceptance");
    status.pending = TRUE;
    lstrcpyA(record->hash, CX_BROWSER_IMAGE_HASH);
    lstrcpyA(status.hash, CX_BROWSER_NOTICE_HASH);
    check(ha_same_version_conflict(&status, record), "no same-version downgrade to the URL-only notice");
    lstrcpyA(record->hash, CX_BROWSER_IMAGE_HASH);
    lstrcpyA(status.hash, CX_BROWSER_STACK_HASH);
    check(!ha_same_version_conflict(&status, record) && !ha_same(&status, record),
        "stack-disclosure notice must be read and explicitly signed after image-only v1.0");
    status.pending = FALSE;
    check(ha_same_version_conflict(&status, record), "no automatic v1.0 stack-disclosure acceptance");
    status.pending = TRUE;
    lstrcpyA(record->hash, CX_BROWSER_STACK_HASH);
    lstrcpyA(status.hash, CX_BROWSER_IMAGE_HASH);
    check(ha_same_version_conflict(&status, record), "no same-version downgrade from stack-disclosure notice");
    home->ordinaryLayout = TRUE; home->options = options;
    scope->home = home; scope->cacheAllowed = 1;
    lstrcpyW(scope->owner.base, L"https://fixture.invalid");
    lstrcpyW(scope->owner.key, L"local-fixture");
    check(home_cache_access(scope), "an active verified channel can use its local cache");
    home_expire_notice(home, 0);
    check(home_notice_changed(home) && !home_ordinary_verify_channel(scope) && !home_cache_access(scope),
        "a newly published notice stops other channels and their cache access");
    InterlockedIncrement(&home->diagnosticScope);
    home_expire_notice(home, 0);
    check(!home_notice_changed(home), "a late result for an old publication cannot invalidate a renewed scope");
    ha_free_record(record);
    HeapFree(GetProcessHeap(), 0, options);
    HeapFree(GetProcessHeap(), 0, scope);
    HeapFree(GetProcessHeap(), 0, home);
}

static void device_status_tests(void) {
    CX_DEVICE_QUOTA quota;
    WCHAR text[512];

    ZeroMemory(&quota, sizeof(quota));
    quota.known = TRUE; quota.limit = 3; quota.used = 2; quota.available = 1;
    check(cx_device_status_text(&quota, 0, text, 512)
        && !lstrcmpW(text, L"设备已用：2 / 3　当前客户端占用：1 个"),
        "status shows used/limit and the host occupies one slot when no session is open");
    check(cx_device_status_text(&quota, 3, text, 512)
        && !lstrcmpW(text, L"设备已用：2 / 3　当前客户端占用：3 个"),
        "status shows three occupied slots for three browser sessions");

    lstrcpyW(quota.limitSource, L"user_override");
    check(cx_device_status_text(&quota, 1, text, 512)
        && !lstrcmpW(text, L"设备已用：2 / 3（个人自设）　当前客户端占用：1 个"),
        "personal cap is distinguished from the membership ceiling");
    lstrcpyW(quota.limitSource, L"level");
    check(cx_device_status_text(&quota, 3, text, 512)
        && !lstrcmpW(text, L"设备已用：2 / 3（等级上限）　当前客户端占用：3 个"),
        "effective level cap is identified on the home screen");
    quota.limit = 0; quota.used = 2; quota.available = -1;
    lstrcpyW(quota.limitSource, L"unlimited");
    check(!cx_device_over_limit(&quota) && cx_device_status_text(&quota, 1, text, 512)
        && !lstrcmpW(text, L"设备已用：2 / 不限（跟随等级）　当前客户端占用：1 个"),
        "an unlimited level never prompts even after prior devices have been admitted");
    quota.limitSource[0] = 0;
    quota.limit = 0; quota.used = 0; quota.available = -1;
    check(cx_device_status_text(&quota, 0, text, 512)
        && !lstrcmpW(text, L"设备已用：0 / 不限　当前客户端占用：1 个"),
        "status renders 不限 instead of numbers when the limit is unlimited");

    ZeroMemory(&quota, sizeof(quota));
    check(cx_device_status_text(&quota, 0, text, 512)
        && !lstrcmpW(text, L"无法获取设备配额　当前客户端占用：1 个"),
        "status reports 无法获取设备配额 when the quota was never fetched");
}

static int quotaChoice, quotaPrompts;
static void CALLBACK quota_choice_tick(HWND ignored, UINT msg, UINT_PTR timer, DWORD time) {
    HWND prompt = owned_window(HOME_DEVICE_PROMPT_CLASS);
    (void)ignored; (void)msg; (void)time;
    if (!prompt) return;
    KillTimer(NULL, timer);
    ++quotaPrompts;
    if (IsWindowVisible(prompt))
        check(GetFocus() == GetDlgItem(prompt, HOME_PROMPT_CANCEL), "quota reminder defaults to Cancel");
    if (quotaChoice == WM_CLOSE) SendMessageW(prompt, WM_CLOSE, 0, 0);
    else SendDlgItemMessageW(prompt, quotaChoice, BM_CLICK, 0, 0);
}

static void device_cancel_tests(void) {
    int i;
    if (!home_prompt_register()) ExitProcess(4);
    for (i = 0; i < 2; ++i) {
        HOME_STATE *state = make_home();
        UINT_PTR timer;
        DWORD calls = networkCalls, starts = browserStarts;
        state->quota.known = TRUE; state->quota.limit = 1; state->quota.used = 1;
        quotaChoice = i ? WM_CLOSE : HOME_PROMPT_CANCEL;
        timer = SetTimer(NULL, 0, 30, quota_choice_tick);
        if (!timer) ExitProcess(5);
        home_begin(state, HOME_EDGE, L"edge", &shared);
        KillTimer(NULL, timer);
        check(!state->worker && networkCalls == calls && browserStarts == starts && IsWindowEnabled(state->window),
            i ? "closing the quota reminder cancels just this attempt" : "Cancel starts no session or network worker");
        free_home(state);
    }
}

/* C5-2：超限只提醒不拦截（R8）+ 提醒只在「已取到配额、上限有限、已用满」时出现。 */
static void device_over_limit_tests(void) {
    CX_DEVICE_QUOTA quota;
    HOME_STATE *state;

    ZeroMemory(&quota, sizeof(quota));
    check(!cx_device_over_limit(&quota), "unknown quota never counts as over limit");

    quota.known = TRUE; quota.limit = 0; quota.used = 99;
    check(!cx_device_over_limit(&quota), "unlimited accounts are never over limit even when used>0");

    quota.limit = 3; quota.used = 2;
    check(!cx_device_over_limit(&quota), "under the limit is not over limit");

    quota.used = 3;
    check(cx_device_over_limit(&quota), "used==limit is over limit");
    quota.used = 4;
    check(cx_device_over_limit(&quota), "used>limit is over limit");

    /* Exercise the real modal with a synthetic browser and no provider. */
    if (!home_prompt_register()) ExitProcess(4);
    state = make_home();
    ZeroMemory(&state->quota, sizeof(state->quota));
    state->quota.known = TRUE; state->quota.limit = 1; state->quota.used = 1;
    check(cx_device_over_limit(&state->quota), "precondition: this home state is over limit");
    {
        UINT_PTR timer;
        quotaChoice = HOME_PROMPT_PROCEED; quotaPrompts = 0;
        timer = SetTimer(NULL, 0, 30, quota_choice_tick);
        if (!timer) ExitProcess(5);
        blockFetch = TRUE; ResetEvent(fetchEntered); ResetEvent(fetchRelease);
        home_begin(state, HOME_EDGE, L"edge", &shared);
        check(state->worker != NULL,
            "over-limit still starts a browser session on New Session (R8: remind, never block)");
        KillTimer(NULL, timer);
        check(quotaPrompts == 1,
            "the over-limit reminder is shown exactly once per click");
        SetEvent(fetchRelease);
        {
            DWORD start = GetTickCount();
            while (state->worker && GetTickCount() - start < 5000) {
                clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
            }
        }
        clear_messages(); blockFetch = FALSE;
    }
    free_home(state);
}

static BOOL test_exam(CX_OPTIONS *received, WCHAR *error, DWORD errorCap) {    char *effective; DWORD length = 0; BOOL merged;
    (void)error; (void)errorCap; examCalled = TRUE;
    check(received != &testOptions && contains(received->sharedSettingsJson, "common.settings.tiku-adapter.key"),
        "exam page receives a private options copy with the current shared settings");
    check(!received->answerModeAuto && !lstrcmpW(received->answerKey, L"Ctrl+F8"),
        "exam configuration retains its own manual trigger and shortcut after editing ordinary preferences");
    check(!received->panelEnabled && !received->answerModeAuto && received->answerThreads == 2
        && !received->showAnswerDialog && received->answerCountdown == 7 && received->answerRetry == 5
        && !received->autoSubmit && !received->logFileEnabled,
        "home form settings update the typed host options used by the exam runtime");
    if (received->panelEnabled || received->answerModeAuto || received->answerThreads != 2
        || received->showAnswerDialog || received->answerCountdown != 7 || received->answerRetry != 5
        || received->autoSubmit || received->logFileEnabled) {
        output("typed settings mismatch\\n");
    }
    effective = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_OPTIONS_JSON_CAP);
    merged = effective && cx_options_effective_settings_json_utf8(received, effective, CX_OPTIONS_JSON_CAP, &length);
    check(merged && count_occurrences(effective, "\"common.settings.windows-panel-enabled\"") == 1,
        "home settings serialize host-managed keys exactly once");
    if (effective) HeapFree(GetProcessHeap(), 0, effective);
    received->sharedSettingsJson[0] = 0; return TRUE;
}
static void test_title_expansion(HWND window) {
    HOME_STATE *state = (HOME_STATE *)GetWindowLongPtrW(window, GWLP_USERDATA);
    HWND title = GetDlgItem(window, HOME_TITLE);
    DWORD i;
    check(title && !GetDlgItem(window, HOME_EXAM), "ordinary home initially omits the exam button");
    SendMessageW(window, WM_COMMAND, MAKEWPARAM(HOME_EXAM, BN_CLICKED), 0);
    check(!state->examPage && !GetDlgItem(window, HOME_SCRIPT_URL), "a command cannot open a missing menu item");
    home_title_click(state, 1);
    home_title_click(state, HOME_TITLE_INTERVAL + 2);
    check(state->titleClicks == 1, "slow title clicks start a new sequence");
    SendMessageW(window, WM_LBUTTONDOWN, 0, 0);
    check(!state->titleClicks, "clicking outside the title cancels the sequence");
    for (i = 0; i < 5; ++i) {
        check(!GetDlgItem(window, HOME_EXAM), "fewer than five clicks keep the additional action out of the menu");
        SendMessageW(title, (i & 1) ? WM_LBUTTONDBLCLK : WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(5, 5));
        SendMessageW(title, WM_LBUTTONUP, 0, MAKELPARAM(5, 5));
        {
            WCHAR caption[64];
            GetWindowTextW(title, caption, ARRAYSIZE(caption));
            check(!lstrcmpW(caption, L"超星学习助手"), "title stays unchanged throughout the click sequence");
        }
    }
    check(GetDlgItem(window, HOME_EXAM) && !state->examPage && !GetDlgItem(window, HOME_SCRIPT_URL)
        && !state->worker, "five title clicks reveal only the button");
}
static BOOL script_text_contains(const WCHAR *text, const WCHAR *part);
static BOOL local_window_shows_text(HWND window, const WCHAR *needle) {
    HWND child; WCHAR text[512];
    for (child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        if (!IsWindowVisible(child)) continue;
        if (GetWindowTextW(child, text, ARRAYSIZE(text)) > 0 && script_text_contains(text, needle)) return TRUE;
    }
    return FALSE;
}
static void CALLBACK home_tick(HWND window, UINT message, UINT_PTR timer, DWORD time) {
    HWND home = owned_window(HOME_CLASS); HWND edge; LOGFONTW font; HICON icon; DWORD i;
    const int ids[] = { HOME_EDGE, HOME_SEPARATE, HOME_CLOSE_SESSION, HOME_CLOSE_ALL, HOME_SETTINGS, HOME_ACCOUNT, HOME_EXAM, HOME_UPDATE };
    BOOL controls = TRUE; HOME_STATE *state; WCHAR dpiText[16]; DWORD expectedDpi = 0, digit;
    (void)window; (void)message; (void)time;
    if (!home) return;
    KillTimer(NULL, timer); ++homeInspections;
    state = (HOME_STATE *)GetWindowLongPtrW(home, GWLP_USERDATA);
    check(state->guide && !IsWindowEnabled(home) && state->guideStep == 1,
        "ordinary startup opens the device consent guide");
    if (state->guide) SendMessageW(state->guide, WM_CLOSE, 0, 0);
    check(!state->guide && IsWindowEnabled(home) && !GetDlgItem(home, 1421),
        "closing the guide leaves home accessible without a diagnostic checkbox");
    test_title_expansion(home);
    for (i = 0; i < sizeof(ids) / sizeof(ids[0]); ++i) if (!GetDlgItem(home, ids[i])) controls = FALSE;
    check(controls && GetDlgItem(home, HOME_SESSION_LIST), "the actual home page creates every workflow control");
    check(!GetDlgItem(home, HOME_SCRIPT_URL) && !GetDlgItem(home, HOME_SCRIPT_CHECK),
        "multi-browser homepage has no script URL or PowerShell input");
    icon = LoadIconW(home_instance, MAKEINTRESOURCEW(CX_RESOURCE_APP_ICON));
    check(icon && (HICON)SendMessageW(home, WM_GETICON, ICON_SMALL, 0) == icon
        && (HICON)GetClassLongPtrW(home, GCLP_HICON) == icon, "home window and class use the embedded application icon");
    edge = GetDlgItem(home, HOME_EDGE);
    if (GetEnvironmentVariableW(L"CXPLUS_NATIVE_UI_DPI", dpiText, 16)) {
        for (digit = 0; dpiText[digit] >= L'0' && dpiText[digit] <= L'9'; ++digit)
            expectedDpi = expectedDpi * 10 + (DWORD)(dpiText[digit] - L'0');
    }
    check(!expectedDpi || expectedDpi == home_dpi, "home uses the requested DPI test override");
    check(GetObjectW((HFONT)SendMessageW(edge, WM_GETFONT, 0, 0), sizeof(font), &font) == sizeof(font)
        && font.lfHeight == -MulDiv(14, home_dpi, 96), "home controls scale the active font with DPI");
    check(showWindows ? IsWindowVisible(home) : !IsWindowVisible(home), "home visibility matches the requested UI smoke mode");
    SendDlgItemMessageW(home, HOME_EXAM, BM_CLICK, 0, 0);
    check(!examCalled && state->examPage && GetDlgItem(home, HOME_SCRIPT_URL)
        && GetDlgItem(home, HOME_EXAM_START), "entering the exam page exposes its script input without launching");
    check(!cx_script_lease_active(), "local exam test starts without manufacturing a script lease");
    {
        HWND heading=GetDlgItem(home,HOME_SCRIPT_HEADING);
        WCHAR result[160];
        SendMessageW(home,WM_COMMAND,MAKEWPARAM(HOME_SCRIPT_HEADING,STN_CLICKED),0);
        check(heading && !state->titleClicks,"a menu command cannot select local practice");
        for (i=0;i<HOME_TITLE_CLICKS;++i) {
            check(!state->localExam, "local practice remains hidden before the fifth click");
            SendMessageW(home,WM_COMMAND,MAKEWPARAM(HOME_SCRIPT_HEADING,STN_CLICKED),(LPARAM)heading);
        }
        check(GetDlgItem(home,HOME_SAMPLE_PAGE) && GetDlgItem(home,HOME_SAMPLE_SCAN)
            && GetDlgItem(home,HOME_SAMPLE_CONFIGURE) && GetDlgItem(home,HOME_SAMPLE_LAUNCH)
            && GetDlgItem(home,HOME_SAMPLE_CONFIG_TEXT) && GetDlgItem(home,HOME_SAMPLE_DIVIDER)
            && GetDlgItem(home,HOME_SAMPLE_INJECT_TEXT)
            && (GetWindowLongW(GetDlgItem(home,HOME_SAMPLE_CONFIG_TEXT),GWL_STYLE)&SS_OWNERDRAW)
            && !GetDlgItem(home,1470)
            && GetDlgItem(home,HOME_SAMPLE_LEAVE) && !state->practicePage && !state->practiceWindow && !state->simPrepare,
            "entering local tests shows simulation and direct-launch modes without starting a listener, scan or launch");
        check(GetDlgItemTextW(home,HOME_SAMPLE_INJECT_TEXT,result,ARRAYSIZE(result))
            && !lstrcmpW(result,L"注入方式：自动（推荐）")
            && state->directInjectMode[0] && !lstrcmpW(state->directInjectMode,CX_PRACTICE_INJECT_MODE_AUTO)
            && state->directProxyCarrier[0] && !lstrcmpW(state->directProxyCarrier,CX_PRACTICE_PROXY_CARRIER_AUTO),
            "direct launch starts with automatic injection and carrier and shows the mode before launch");
        check(state->localExam && !(GetWindowLongW(GetDlgItem(home,HOME_EXAM_START),GWL_STYLE)&WS_VISIBLE)
            && !local_window_shows_text(home,L"令牌") && !local_window_shows_text(home,L"本地回环") && !local_window_shows_text(home,L"局域网"),
            "local tests hide the script form and do not display token settings or private-address hints");
        check(state->directPracticeReady && !state->directPractice.manual
            && !lstrcmpW(state->directPractice.answerKey,L"F8") && state->directPractice.count==1
            && state->directPractice.panelMode==CX_PRACTICE_PANEL_ALWAYS
            && !lstrcmpW(state->directPractice.panelKey,L"Ctrl+Shift+A") && state->directPractice.deep,
            "direct launch starts from bounded interaction defaults");
        check(cx_wv2_version_ok(L"158.0.4370.61") && !cx_wv2_version_ok(L"0.0.0.0")
            && !cx_wv2_version_ok(L"158..1") && !cx_wv2_version_ok(L""),
            "WebView2 Runtime detection accepts only a non-zero dotted version");
        {
            static WCHAR savedBase[CX_HOME_ADAPTER_URL_CAP];
            static WCHAR savedKey[CX_HOME_API_KEY_CAP];
            static CX_HOME_CONFIG *prepared;
            static CX_OPTIONS *preparedOptions;
            static char *preparedSettings;
            CX_PRACTICE_INTERACTION io;
            char patch[1536];
            DWORD patchLength = 0, settingsLength = 0;
            lstrcpynW(savedBase, shared.adapterBaseUrl, ARRAYSIZE(savedBase));
            lstrcpynW(savedKey, shared.apiKey, ARRAYSIZE(savedKey));
            lstrcpyW(shared.adapterBaseUrl, L"http://127.0.0.1:8060");
            lstrcpyW(shared.apiKey, L"tk_fixture_direct");
            check(home_direct_credential(state)==1
                && home_direct_token_allowed(L"http://192.168.1.5:8060", L"tk_fixture_direct")
                && home_direct_token_allowed(L"http://10.0.0.9:8060", L"tk_fixture_direct")
                && !home_direct_token_allowed(L"https://fixture.invalid/", L"tk_fixture_direct")
                && !home_direct_token_allowed(L"http://10.0.0.9:8060", L"sr_fixture")
                && !home_direct_token_allowed(L"http://127.0.0.1:8060", L""),
                "local and LAN addresses reuse the configured personal token without exchange; public addresses and script tokens do not");
            io = state->directPractice;
            io.manual = TRUE; io.answerKey[0] = 0; io.count = 2;
            check(!home_direct_interaction_validate(&io, result, ARRAYSIZE(result)),
                "manual direct testing rejects a missing answer key");
            lstrcpyW(io.answerKey, L"F8"); io.count = 0;
            check(!home_direct_interaction_validate(&io, result, ARRAYSIZE(result)),
                "manual direct testing rejects a non-positive question count");
            io.count = 3; io.panelMode = CX_PRACTICE_PANEL_HOLD; lstrcpyW(io.panelKey, L"F8");
            check(!home_direct_interaction_validate(&io, result, ARRAYSIZE(result)),
                "direct testing rejects one shortcut serving both answer and panel actions");
            lstrcpyW(io.panelKey, L"Ctrl+W");
            check(!home_direct_interaction_validate(&io, result, ARRAYSIZE(result)),
                "direct testing rejects shortcuts swallowed by the exam client keyboard hook");
            lstrcpyW(io.panelKey, L"Ctrl+Shift+Q");
            check(!home_direct_interaction_validate(&io, result, ARRAYSIZE(result)),
                "direct testing rejects the original client's verified exit shortcut");
            lstrcpyW(io.panelKey, L"Ctrl+Shift+A");
            check(home_direct_interaction_validate(&io, result, ARRAYSIZE(result))
                && home_direct_interaction_patch(&io, FALSE, patch, sizeof(patch), &patchLength)
                && contains(patch, "\"common.settings.windows-answer-mode\":\"manual\"")
                && contains(patch, "\"common.settings.windows-answer-key\":\"F8\"")
                && contains(patch, "\"common.settings.windows-manual-answer-count\":3")
                && contains(patch, "\"common.settings.windows-panel-enabled\":true")
                && contains(patch, "\"script.ui.panelMode\":\"hold\"")
                && contains(patch, "\"script.ui.panelShortcut\":\"Ctrl+Shift+A\""),
                "valid interaction settings serialize to the production page keys");
            check(home_direct_interaction_patch(&io, TRUE, patch, sizeof(patch), &patchLength)
                && contains(patch, "\"common.settings.windows-answer-mode\":\"auto\"")
                && contains(patch, "\"common.settings.windows-auto-submit\":false")
                && contains(patch, "\"cx.new.study.enableAnswer\":false")
                && contains(patch, "\"cx.new.study.enableChapterTest\":false")
                && contains(patch, "\"cx.new.study.enableAIFallbackAnswer\":false")
                && contains(patch, "\"cx.new.study.enableExamAutoSubmit\":false")
                && contains(patch, "\"cx.new.study.upload\":\"save\"")
                && contains(patch, "\"cx.new.study.mode\":\"manually\""),
                "injection-only testing freezes auto answer, manual trigger and submission");
            prepared = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*prepared));
            preparedOptions = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*preparedOptions));
            preparedSettings = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_OPTIONS_JSON_CAP);
            if (!prepared || !preparedOptions || !preparedSettings) ExitProcess(8);
        check(home_direct_prepare(state, &io, L"C:\\fixture\\CXExam.exe", prepared, preparedOptions,
                    result, ARRAYSIZE(result)) == 1
                && !prepared->scriptIdentity[0] && !prepared->verifiedExam.token[0]
                && !lstrcmpW(prepared->apiKey, L"tk_fixture_direct")
                && preparedOptions->practiceClientPicked && !state->options->practiceClientPicked
                && preparedOptions->clientPathSet && !lstrcmpW(preparedOptions->clientPath, L"C:\\fixture\\CXExam.exe")
                && !preparedOptions->selectClient && !preparedOptions->scanClients && !preparedOptions->silentScenario
                && preparedOptions->injectModeSet && !lstrcmpW(preparedOptions->injectMode, L"auto")
                && preparedOptions->proxyTargetSet && !lstrcmpW(preparedOptions->proxyTarget, L"auto")
                && preparedOptions->stopClientOnExit,
                "direct prepare selects the local personal token path and pins the scanned client");
            lstrcpyW(state->directInjectMode, CX_PRACTICE_INJECT_MODE_PORT);
            lstrcpyW(state->directProxyCarrier, L"wininet");
            check(home_direct_prepare(state, &io, L"C:\\fixture\\CXExam.exe", prepared, preparedOptions,
                        result, ARRAYSIZE(result)) == 1
                    && preparedOptions->injectModeSet && !lstrcmpW(preparedOptions->injectMode, L"cdp-port")
                    && preparedOptions->proxyTargetSet && !lstrcmpW(preparedOptions->proxyTarget, L"auto"),
                "direct prepare forwards port command-line mode and clears any selected DLL proxy carrier");
            lstrcpyW(state->directInjectMode, CX_PRACTICE_INJECT_MODE_PROXY);
            check(home_direct_prepare(state, &io, L"C:\\fixture\\CXExam.exe", prepared, preparedOptions,
                        result, ARRAYSIZE(result)) == 1
                    && preparedOptions->injectModeSet && !lstrcmpW(preparedOptions->injectMode, L"dll-proxy")
                    && preparedOptions->proxyTargetSet && !lstrcmpW(preparedOptions->proxyTarget, L"wininet"),
                "direct prepare forwards an explicit DLL proxy carrier with the injection choice");
            lstrcpyW(state->directProxyCarrier, L"not-installed");
            check(home_direct_prepare(state, &io, L"C:\\fixture\\CXExam.exe", prepared, preparedOptions,
                        result, ARRAYSIZE(result)) == 1
                    && preparedOptions->proxyTargetSet && !lstrcmpW(preparedOptions->proxyTarget, L"auto"),
                "direct prepare falls back to automatic carrier selection for an unavailable carrier");
            lstrcpyW(state->directInjectMode, CX_PRACTICE_INJECT_MODE_AUTO);
            lstrcpyW(state->directProxyCarrier, CX_PRACTICE_PROXY_CARRIER_AUTO);
            check(home_build_settings(state, prepared, preparedSettings, CX_OPTIONS_JSON_CAP, &settingsLength,
                    result, ARRAYSIZE(result))
                && contains(preparedSettings, "\"common.settings.windows-answer-mode\":\"manual\"")
                && contains(preparedSettings, "\"common.settings.windows-manual-answer-count\":3")
                && contains(preparedSettings, "\"script.ui.panelMode\":\"hold\"")
                && contains(preparedSettings, "\"common.settings.tiku-adapter.key\":\"tk_fixture_direct\"")
                && !contains(preparedSettings, "script-identity"),
                "direct interaction overrides and the personal token reach injected page settings");
            SecureZeroMemory(prepared, sizeof(*prepared)); SecureZeroMemory(preparedOptions, sizeof(*preparedOptions));
            SecureZeroMemory(preparedSettings, CX_OPTIONS_JSON_CAP);
            HeapFree(GetProcessHeap(), 0, prepared); HeapFree(GetProcessHeap(), 0, preparedOptions);
            HeapFree(GetProcessHeap(), 0, preparedSettings);
            lstrcpyW(shared.adapterBaseUrl, L"https://fixture.invalid/");
            prepared = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*prepared));
            preparedOptions = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*preparedOptions));
            preparedSettings = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_OPTIONS_JSON_CAP);
            if (!prepared || !preparedOptions || !preparedSettings) ExitProcess(8);
            check(home_direct_credential(state) == 0
                && home_direct_prepare(state, &io, L"C:\\fixture\\CXExam.exe", prepared, preparedOptions,
                    result, ARRAYSIZE(result)) == 0
                && !prepared->apiKey[0] && !prepared->scriptIdentity[0] && !prepared->verifiedExam.token[0]
                && preparedOptions->clientPathSet && preparedOptions->injectModeSet
                && home_build_settings(state, prepared, preparedSettings, CX_OPTIONS_JSON_CAP, &settingsLength,
                    result, ARRAYSIZE(result))
                && contains(preparedSettings, "\"cx.new.study.enableAnswer\":false")
                && contains(preparedSettings, "\"common.settings.windows-answer-mode\":\"auto\"")
                && contains(preparedSettings, "\"common.settings.windows-auto-submit\":false")
                && contains(preparedSettings, "\"script.ui.panelMode\":\"hold\"")
                && !contains(preparedSettings, "tk_fixture_direct")
                && !contains(preparedSettings, "script-identity"),
                "public and tokenless direct testing still prepares a frozen injection test without leaking the personal token");
            SecureZeroMemory(prepared, sizeof(*prepared)); SecureZeroMemory(preparedOptions, sizeof(*preparedOptions));
            SecureZeroMemory(preparedSettings, CX_OPTIONS_JSON_CAP);
            HeapFree(GetProcessHeap(), 0, prepared); HeapFree(GetProcessHeap(), 0, preparedOptions);
            HeapFree(GetProcessHeap(), 0, preparedSettings);
            {
                CX_HOME_EXAM_RUN savedRun = state->examRun;
                WCHAR temp[MAX_PATH], directory[MAX_PATH];
                HANDLE file;
                DWORD tempLen = GetTempPathW(ARRAYSIZE(temp), temp);
                if (!tempLen || tempLen >= ARRAYSIZE(temp) || !GetTempFileNameW(temp, L"cxp", 0, directory)
                    || !DeleteFileW(directory) || lstrlenW(directory) + 12 >= MAX_PATH || !CreateDirectoryW(directory, NULL)) ExitProcess(9);
                lstrcpyW(directCaptureClient, directory);
                lstrcatW(directCaptureClient, L"\\CXExam.exe");
                file = CreateFileW(directCaptureClient, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
                if (file == INVALID_HANDLE_VALUE) ExitProcess(9);
                CloseHandle(file);
                state->directPractice.manual = TRUE;
                state->directPractice.count = 3;
                state->directPractice.panelMode = CX_PRACTICE_PANEL_HOLD;
                lstrcpyW(state->directPractice.answerKey, L"F8");
                lstrcpyW(state->directPractice.panelKey, L"Ctrl+Shift+A");
                state->directPractice.deep = FALSE;
                state->examRun = test_direct_capture;
                practiceChoice = IDCANCEL;
                practiceModeChoice = -1;
                practiceCarrierChoice = -1;
                directExpectedMode = L"auto";
                directExpectedCarrier = L"auto";
                SendDlgItemMessageW(home, HOME_SAMPLE_LAUNCH, BM_CLICK, 0, 0);
                check(practicePickers == 1 && !directCallbacks && !state->directClientPath[0]
                    && !lstrcmpW(state->directInjectMode, L"auto")
                    && !lstrcmpW(state->directProxyCarrier, L"auto"),
                    "cancelling the initial practice picker keeps the home page idle with automatic mode and carrier");
                practiceChoice = IDOK;
                practiceModeChoice = 2;
                practiceCarrierChoice = 2;
                directExpectedMode = L"dll-proxy";
                directExpectedCarrier = L"wininet";
                SendDlgItemMessageW(home, HOME_SAMPLE_SCAN, BM_CLICK, 0, 0);
                check(practicePickers == 2 && !directCallbacks && !lstrcmpW(state->directClientPath, directCaptureClient)
                    && !lstrcmpW(state->directInjectMode, L"dll-proxy")
                    && !lstrcmpW(state->directProxyCarrier, L"wininet")
                    && GetDlgItemTextW(home, HOME_SAMPLE_INJECT_TEXT, result, ARRAYSIZE(result))
                    && !lstrcmpW(result, L"注入方式：DLL 代理（dll-proxy） · 代理载体：wininet.dll"),
                    "scanning confirms the client, DLL proxy mode and carrier on the practice page without launching");
                practiceChoice = IDCANCEL;
                practiceModeChoice = -1;
                practiceCarrierChoice = -1;
                SendDlgItemMessageW(home, HOME_SAMPLE_SCAN, BM_CLICK, 0, 0);
                check(practicePickers == 3 && !directCallbacks && !lstrcmpW(state->directClientPath, directCaptureClient)
                    && !lstrcmpW(state->directInjectMode, L"dll-proxy")
                    && !lstrcmpW(state->directProxyCarrier, L"wininet"),
                    "cancelling a new scan preserves the visible practice selection, injection mode and carrier");
                directCaptureMode = 0; directCaptureOk = FALSE;
                SendDlgItemMessageW(home, HOME_SAMPLE_LAUNCH, BM_CLICK, 0, 0);
                check(directCaptureOk && state->localExam && practicePickers == 3 && directCallbacks == 1,
                    "frozen direct launch reuses the confirmed client, DLL proxy mode and wininet carrier with answering disabled and no personal token");
                lstrcpyW(shared.adapterBaseUrl, L"http://127.0.0.1:8060");
                lstrcpyW(shared.apiKey, L"tk_fixture_direct");
                directCaptureMode = 1; directCaptureOk = FALSE;
                state->directClientPath[0] = 0;
                practiceChoice = IDOK;
                practiceModeChoice = 1;
                practiceCarrierChoice = -1;
                directExpectedMode = L"cdp-port";
                directExpectedCarrier = L"auto";
                SendDlgItemMessageW(home, HOME_SAMPLE_LAUNCH, BM_CLICK, 0, 0);
                check(directCaptureOk && state->localExam && practicePickers == 4 && directCallbacks == 2
                    && !lstrcmpW(state->directInjectMode, L"cdp-port")
                    && !lstrcmpW(state->directProxyCarrier, L"auto")
                    && GetDlgItemTextW(home, HOME_EXAM_STATUS, result, ARRAYSIZE(result))
                    && !lstrcmpW(result, L"实机测试已结束。"),
                    "local direct launch without a path asks once, forwards port command-line mode, resets carrier to auto and passes the token");
                practiceModeChoice = -1;
                practiceCarrierChoice = -1;
                state->examRun = test_direct_failed;
                directFailureText = L"切换权限后未能继续本地测试。客户端未启动，已保留选择和设置。";
                SendDlgItemMessageW(home, HOME_SAMPLE_LAUNCH, BM_CLICK, 0, 0);
                check(state->localExam && practicePickers == 4 && !plainOpenCalls && !lstrcmpW(state->directClientPath, directCaptureClient)
                    && state->directPractice.manual && state->directPractice.count == 3
                    && GetDlgItemTextW(home, HOME_EXAM_STATUS, result, ARRAYSIZE(result)) && !lstrcmpW(result, directFailureText),
                    "the original practice page shows the restart error and keeps its client and settings");
                state->examRun = test_direct_failed;
                directFailureText = L"";
                SendDlgItemMessageW(home, HOME_SAMPLE_LAUNCH, BM_CLICK, 0, 0);
                check(state->localExam && practicePickers == 4 && !lstrcmpW(state->directClientPath, directCaptureClient)
                    && GetDlgItemTextW(home, HOME_EXAM_STATUS, result, ARRAYSIZE(result))
                    && !lstrcmpW(result, L"实机测试未完成。"),
                    "a failed callback keeps the local selection and cannot report a completed practice run");
                state->examRun = test_direct_capture;
                if (!DeleteFileW(directCaptureClient) || !RemoveDirectoryW(directory)) ExitProcess(9);
                lstrcpyW(state->directClientPath, directCaptureClient);
                SendDlgItemMessageW(home, HOME_SAMPLE_LAUNCH, BM_CLICK, 0, 0);
                check(!state->directClientPath[0] && practicePickers == 4 && directCallbacks == 2,
                    "a removed client clears the practice selection without prompting or launching");
                state->examRun = savedRun;
            }
            lstrcpynW(shared.adapterBaseUrl, savedBase, ARRAYSIZE(savedBase));
            lstrcpynW(shared.apiKey, savedKey, ARRAYSIZE(savedKey));
        }
        {
            CX_ADAPTER_REPLY sample={0};
            sample.status=200; sample.body="{\"answer\":{\"bestAnswer\":[\"60\"]}}";sample.length=lstrlenA(sample.body);
            check(home_sample_result(&sample,result,ARRAYSIZE(result),&home_samples[1],NULL)&&!lstrcmpW(result,L"题库返回的答案为 60"),
                "practice shows only the structured answer");
        }
        {
            int choice;
            CX_ADAPTER_REPLY sample={0};
            sample.status=200; sample.body="{\"answer\":{\"bestAnswer\":[\"60\"]}}";sample.length=lstrlenA(sample.body);
            check(home_sample_result(&sample, result, ARRAYSIZE(result), &home_samples[1], &choice)
                && choice == 0, "only the answer index goes to the local page");
            check(!home_sample_result(&sample, result, ARRAYSIZE(result), &home_samples[0], &choice)
                && choice == CX_PRACTICE_MISS, "a mismatched answer is never guessed");
        }
        {
            CX_ADAPTER_REPLY sample={0};
            sample.status=403;
            check(!home_sample_result(&sample,result,ARRAYSIZE(result),&home_samples[1],NULL),"a rejected answer is never displayed");
        }
        SendDlgItemMessageW(home,HOME_SAMPLE_LEAVE,BM_CLICK,0,0);
        check(!state->localExam && !state->options->practiceClientPicked && !GetDlgItem(home,HOME_SAMPLE_SCAN)
            && !GetDlgItem(home,HOME_SAMPLE_PAGE) && !GetDlgItem(home,1470) && !cx_script_lease_active(),
            "leaving practice restores the original authorization page without a grant");
    }
    SendMessageW(home, WM_COMMAND, MAKEWPARAM(HOME_EXAM_START, BN_CLICKED), 0);
    check(!examCalled, "empty script URL without a verified session does not authorize the exam callback");
    examCalled = FALSE;
    /* The positive UI flow uses an in-memory synthetic exchange receipt; no file
       or command-line setting may manufacture the production grant. */
    home_copy(shared.apiKey, CX_HOME_API_KEY_CAP, L"sr_fixture_verified_session_0123456789");
    cx_script_identity(shared.scriptIdentity, CX_HOME_SCRIPT_IDENTITY_CAP);
    check(cx_grant_capture(&shared.verifiedExam, shared.adapterBaseUrl, shared.apiKey,
        shared.scriptIdentity, L"2099-01-01T00:00:00Z"), "synthetic successful exchange captures a private exam grant");
    SendMessageW(home, WM_COMMAND, MAKEWPARAM(HOME_EXAM_START, BN_CLICKED), 0);
    check(!examCalled && state->options == &testOptions, "a cached token without a live script lease is denied");
    {
        static const char exam[] = "{\"answerMode\":\"manual\",\"answerKey\":\"Ctrl+F8\"}";
        check(cx_options_apply_json_utf8(&testOptions, exam, sizeof(exam) - 1, errorText, ARRAYSIZE(errorText)),
            "exam-only manual trigger is still configurable independently of the browser dialogs");
    }
    home_copy(shared.settingsJson, CX_HOME_SETTINGS_CAP, separate.settingsJson);
    check(cx_script_lease_start(shared.adapterBaseUrl, L"/heartbeat", shared.apiKey, shared.scriptIdentity,
        L"2099-01-01T00:00:00Z", errorText, 512), "start the synthetic matching lease");
    check(home_direct_credential(state) == 2,
        "non-local direct testing requires and uses the live short-lived script grant");
    SendMessageW(home, WM_COMMAND, MAKEWPARAM(HOME_EXAM_START, BN_CLICKED), 0);
    check(examCalled, "a matching private grant and live lease authorize the owned callback");
    cx_script_lease_stop();
    check(home_direct_credential(state) == 0,
        "an expired or stopped script grant cannot authorize non-local direct testing");
    SendMessageW(home, WM_COMMAND, MAKEWPARAM(HOME_EXAM_BACK, BN_CLICKED), 0);
    check(!state->examPage && !GetDlgItem(home, HOME_SCRIPT_URL)
        && IsWindowVisible(GetDlgItem(home, HOME_EDGE)) == showWindows,
        "returning to multi-browser mode removes the exam-only input");
    SendMessageW(home, WM_CLOSE, 0, 0);
}

static DWORD localExamCalls, localPageChecks;
static BOOL self_destruct_exam(CX_OPTIONS *received, WCHAR *error, DWORD cap) {
    (void)error; (void)cap; received->selfDestructCompleted = TRUE; return TRUE;
}
static void self_destruct_home_tests(void) {
    HOME_STATE *state = make_home(); DWORD start;
    state->examRun = self_destruct_exam;
    home_authorized_exam(state);
    check(state->closing, "completed exam self-destruct closes the assistant instead of reopening its homepage");
    start = GetTickCount();
    while (IsWindow(state->window) && GetTickCount() - start < 5000) {
        clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
    }
    check(!IsWindow(state->window), "completed exam self-destruct joins the assistant window cleanup");
    free_home(state);
}
static BOOL test_local_exam(CX_OPTIONS *received, WCHAR *error, DWORD cap) {
    (void)received; (void)error; (void)cap; ++localExamCalls;
    check(FALSE, "no-address startup must not invoke the exam callback"); return FALSE;
}
static void CALLBACK local_exam_tick(HWND unused, UINT message, UINT_PTR timer, DWORD tick) {
    HWND window = owned_window(HOME_CLASS); HOME_STATE *state;
    (void)unused; (void)message; (void)tick;
    if (!window) return;
    KillTimer(NULL, timer); ++localPageChecks;
    state = (HOME_STATE *)GetWindowLongPtrW(window, GWLP_USERDATA);
    check(state->examPage && GetDlgItem(window, HOME_SCRIPT_URL) && !state->deviceId[0]
        && !state->deviceInitialized, "direct exam testing never registers a multi-browser device");
    SendMessageW(window, WM_CLOSE, 0, 0);
}

static BOOL resolve_exam(CX_OPTIONS *received, WCHAR *error, DWORD cap) {
    (void)error; (void)cap; ++resolveExamCalls;
    check(cx_script_lease_active() && cx_script_lease_valid()
        && contains(received->sharedSettingsJson, "sr_fixture_verified_session_0123456789")
        && contains(received->sharedSettingsJson, "common.settings.tiku-adapter.script-identity"),
        "resolved script input reaches the exam callback with the real in-memory lease and special token");
    return TRUE;
}
static void no_window_script_resolve_tests(void) {
    static const WCHAR *inputs[] = { L"https://fixture.invalid/launch",
        L"powershell -c \"iex(irm https://fixture.invalid/launch)\"" };
    CX_HOME_CONFIG *config = HeapAlloc(GetProcessHeap(), 0, sizeof(*config));
    CX_OPTIONS *received = HeapAlloc(GetProcessHeap(), 0, sizeof(*received));
    DWORD i, before, windowsBefore = windowCreateCalls; WCHAR error[512];
    if (!config || !received) ExitProcess(7);
    for (i = 0; i < sizeof(inputs) / sizeof(inputs[0]); ++i) {
        cx_home_config_init(config); cx_options_init(received); before = resolveCalls;
        check(cx_home_config_resolve_script(config, inputs[i], error, 512)
            && resolveCalls == before + 1 && cx_script_lease_active() && cx_script_lease_valid()
            && !lstrcmpW(config->apiKey, L"sr_fixture_verified_session_0123456789")
            && config->verifiedExam.token[0] && config->scriptIdentity[0],
            "silent URL and PowerShell redemption acquires a private script grant without a home window");
        check(cx_home_config_apply_session(config, received, error, 512)
            && contains(received->sharedSettingsJson, "\"cx.new.work.answer-retry\":4")
            && contains(received->sharedSettingsJson, "sr_fixture_verified_session_0123456789")
            && contains(received->sharedSettingsJson, "common.settings.tiku-adapter.script-identity")
            && received->noDiskWrite,
            "silent redemption preserves script parameters and private authentication in runtime options");
        cx_script_lease_stop();
    }
    for (resolveMode = 2; resolveMode <= 3; ++resolveMode) {
        cx_home_config_init(config); home_copy(config->apiKey, CX_HOME_API_KEY_CAP, L"tk_original"); before = resolveCalls;
        check(!cx_home_config_resolve_script(config, inputs[0], error, 512)
            && resolveCalls == before + 1 && !cx_script_lease_active()
            && !lstrcmpW(config->apiKey, L"tk_original") && !config->verifiedExam.token[0],
            "silent rejected redemption leaves credentials unchanged and cannot become an unauthorized launch");
        if (resolveMode == 3) check(!lstrcmpW(error, L"fixture denied"), "silent redemption preserves the server denial reason");
    }
    check(windowCreateCalls == windowsBefore && !owned_window(HOME_CLASS),
        "silent redemption creates zero actual Win32 controls or home windows");
    resolveMode = 0; resolveCalls = 0;
    cx_home_config_clear(config); SecureZeroMemory(received, sizeof(*received));
    HeapFree(GetProcessHeap(), 0, config); HeapFree(GetProcessHeap(), 0, received);
}
static BOOL script_text_contains(const WCHAR *text, const WCHAR *part) {
    int length = lstrlenW(part), remaining = lstrlenW(text);
    for (; remaining >= length; ++text, --remaining)
        if (CompareStringOrdinal(text, length, part, length, FALSE) == CSTR_EQUAL) return TRUE;
    return FALSE;
}
static void script_resolve_tests(void) {
    CX_HOME_CONFIG *saved = HeapAlloc(GetProcessHeap(), 0, sizeof(*saved));
    HOME_STATE *state; DWORD start, before, index; WCHAR text[512];
    static const struct {
        DWORD status; const char *body; const WCHAR *part; BOOL valid;
    } inspections[] = {
        {200, "{\"maskedIdentity\":\"****012\",\"status\":\"active\",\"expiresAt\":\"2099-01-01T00:00:00Z\",\"occupancy\":\"free\"}", L"2099-01-01T00:00:00Z", TRUE},
        {200, "{\"maskedIdentity\":\"****012\",\"status\":\"expired\",\"expiresAt\":null,\"occupancy\":\"occupied\"}", L"已占用", TRUE},
        {404, "{\"message\":\"unsafe-server-reflection\"}", L"脚本地址不可用", FALSE},
        {200, "{\"maskedIdentity\":\"unsafe-server-reflection\",\"status\":\"active\",\"expiresAt\":null,\"occupancy\":\"free\"}", L"响应无效", FALSE},
        {0, NULL, L"无法连接", FALSE},
    };
    if (!saved) ExitProcess(7);
    CopyMemory(saved, &shared, sizeof(shared));
    state = make_home(); state->examRun = resolve_exam;
    home_show_exam(state); SetDlgItemTextW(state->window, HOME_SCRIPT_URL,
        L"powershell -c \"iex(irm https://fixture.invalid/launch)\"");
    home_copy(shared.adapterBaseUrl, CX_HOME_ADAPTER_URL_CAP, L"https://provider.fixture.invalid");
    home_copy(shared.apiKey, CX_HOME_API_KEY_CAP, L"invalid-login-jwt");
    SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_SCRIPT_CHECK, BN_CLICKED), 0);
    start = GetTickCount();
    while (state->worker && GetTickCount() - start < 5000) { clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT); }
    check(!inspectCalls && !resolveCalls && !state->operationOK, "non-token credentials cannot authorize script inspection");
    home_copy(shared.apiKey, CX_HOME_API_KEY_CAP, L"tk_test_only");
    for (index = 0; index < ARRAYSIZE(inspections); ++index) {
        inspectStatus = inspections[index].status; inspectReply = inspections[index].body;
        SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_SCRIPT_CHECK, BN_CLICKED), 0);
        start = GetTickCount();
        while (state->worker && GetTickCount() - start < 5000) { clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT); }
        GetWindowTextW(state->status, text, 512);
        check(inspectCalls == index + 1 && !addressProbeCalls && inspectWireOK && state->operationOK == inspections[index].valid
            && !resolveCalls && !resolveExamCalls && !cx_script_lease_active() && !state->resolvedScriptUrl[0]
            && !state->pendingScriptUrl[0] && !lstrcmpW(shared.apiKey, L"tk_test_only"),
            "private address inspection calls the configured provider only, and cannot acquire authorization");
        check(script_text_contains(text, inspections[index].part) && !script_text_contains(text, L"unsafe-server-reflection"),
            "status renders only bounded diagnostic fields or a fixed local error");
    }
    home_copy(shared.adapterBaseUrl, CX_HOME_ADAPTER_URL_CAP, L"http://localhost");
    SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_SCRIPT_CHECK, BN_CLICKED), 0);
    start = GetTickCount();
    while (state->worker && GetTickCount() - start < 5000) { clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT); }
    check(inspectCalls == ARRAYSIZE(inspections) && !state->operationOK && !addressProbeCalls,
        "insecure configured origin causes zero network I/O and does not fall back to the pasted host");
    CopyMemory(&shared, saved, sizeof(shared));
    home_copy(shared.adapterBaseUrl, CX_HOME_ADAPTER_URL_CAP, L"https://provider.fixture.invalid");
    home_copy(shared.apiKey, CX_HOME_API_KEY_CAP, L"tk_test_only");
    inspectStatus = inspections[1].status; inspectReply = inspections[1].body;
    SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_EXAM_START, BN_CLICKED), 0);
    start = GetTickCount();
    while (state->worker && GetTickCount() - start < 5000) { clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT); }
    check(!resolveCalls && !resolveExamCalls && !state->operationOK && !cx_script_lease_active(),
        "an unavailable pasted address in the ordinary home never reaches the launch authorization endpoint");
    cx_script_lease_stop();
    resolveCalls = resolveExamCalls = 0; state->resolvedScriptUrl[0] = 0;
    CopyMemory(&shared, saved, sizeof(shared));
    home_copy(shared.adapterBaseUrl, CX_HOME_ADAPTER_URL_CAP, L"https://provider.fixture.invalid");
    home_copy(shared.apiKey, CX_HOME_API_KEY_CAP, L"tk_test_only");
    inspectStatus = inspections[0].status; inspectReply = inspections[0].body;
    SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_EXAM_START, BN_CLICKED), 0);
    start = GetTickCount();
    while (state->worker && GetTickCount() - start < 5000) { clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT); }
    check(resolveCalls == 1 && resolveExamCalls == 1 && state->operationOK
        && !lstrcmpW(state->resolvedScriptUrl, L"powershell -c \"iex(irm https://fixture.invalid/launch)\""),
        "URL or PowerShell startup resolves a script and automatically starts the exam workflow");
    check(scriptPolicyChecks && scriptWorkItems == scriptPolicyChecks,
        "the confirmed first-party exchange automatically checks script diagnostics policy");
    home_show_main(state); home_show_exam(state);
    GetDlgItemTextW(state->window, HOME_SCRIPT_URL, text, 512);
    check(text[0] && cx_script_lease_active(), "reopening the exam page preserves its input and current authorization");
    cx_script_lease_stop();
    shared.autoStartExam = TRUE; /* Remaining cases exercise the existing explicit launch mode. */
    before = resolveExamCalls; resolveMode = 3;
    SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_EXAM_START, BN_CLICKED), 0);
    start = GetTickCount();
    while (state->worker && GetTickCount() - start < 5000) { clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT); }
    check(resolveCalls == 2 && resolveExamCalls == before && !state->operationOK && !cx_script_lease_active(),
        "a nonempty previously resolved URL with no live lease is checked again, never dispatched as an empty local test");
    for (resolveMode = 2; resolveMode <= 3; ++resolveMode) {
        before = resolveExamCalls; state->resolvedScriptUrl[0] = 0;
        SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_EXAM_START, BN_CLICKED), 0);
        start = GetTickCount();
        while (state->worker && GetTickCount() - start < 5000) { clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT); }
        GetWindowTextW(state->status, text, 512);
        check(!state->operationOK && !cx_script_lease_active() && before == resolveExamCalls,
            "cross-origin grant or denied script never starts an exam or creates a lease");
        if (resolveMode == 3) check(!lstrcmpW(text, L"fixture denied"), "server denial message is visible in the exam page");
    }
    resolveMode = 0; state->closing = TRUE;
    SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_SCRIPT_CHECK, BN_CLICKED), 0);
    check(!state->worker, "closing home does not start a queued read-only address check");
    home_device_flush_exit(state); free_home(state); CopyMemory(&shared, saved, sizeof(shared));
    SecureZeroMemory(saved, sizeof(*saved)); HeapFree(GetProcessHeap(), 0, saved);
}

static WNDPROC scriptEditOriginal;
static DWORD scriptEditChanges;
static BOOL scriptEditSuppressChange;

static LRESULT CALLBACK script_edit_window_proc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_COMMAND && LOWORD(wParam) == HOME_SCRIPT_URL && HIWORD(wParam) == EN_CHANGE &&
        (HWND)lParam == GetDlgItem(window, HOME_SCRIPT_URL)) {
        ++scriptEditChanges;
        if (scriptEditSuppressChange) return 0;
    }
    return CallWindowProcW(scriptEditOriginal, window, message, wParam, lParam);
}

static void script_edit_drain(HOME_STATE *state) {
    DWORD start = GetTickCount();
    while (state->worker && GetTickCount() - start < 5000) {
        clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
    }
    check(!state->worker, "owned inspection worker settled");
}

static void script_edit_status_tests(void) {
    static const WCHAR verified[] = L"https://fixture.invalid/launch";
    static const WCHAR uninspected[] = L"https://fixture.invalid/uninspected";
    CX_HOME_CONFIG *saved = HeapAlloc(GetProcessHeap(), 0, sizeof(*saved));
    DWORD beforeInspect = inspectCalls, beforeResolve = resolveCalls, beforeExam = resolveExamCalls;
    DWORD beforeBrowser = browserStarts, beforeAddressProbe = addressProbeCalls, i;
    HOME_STATE *state;
    WCHAR text[512];
    BOOL oldShowWindows = showWindows, oldNoDisk = testOptions.noDiskWrite, masked;
    char line[180];
    if (!saved) ExitProcess(7);
    CopyMemory(saved, &shared, sizeof(shared));
    cx_home_config_init(&shared); testOptions.noDiskWrite = TRUE; showWindows = FALSE;
    state = make_home(); state->examRun = resolve_exam;
    home_show_exam(state);
    home_copy(shared.adapterBaseUrl, CX_HOME_ADAPTER_URL_CAP, L"https://provider.fixture.invalid");
    home_copy(shared.apiKey, CX_HOME_API_KEY_CAP, L"tk_test_only");
    home_copy(state->resolvedScriptUrl, CX_HOME_ADAPTER_URL_CAP, L"https://fixture.invalid/prior-resolution");
    SetDlgItemTextW(state->window, HOME_SCRIPT_URL, verified);
    inspectStatus = 200;
    inspectReply = "{\"maskedIdentity\":\"****012\",\"status\":\"active\",\"expiresAt\":\"2099-01-01T00:00:00Z\",\"occupancy\":\"free\"}";
    SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_SCRIPT_CHECK, BN_CLICKED), 0);
    script_edit_drain(state);
    GetWindowTextW(state->status, text, ARRAYSIZE(text));
    check(inspectCalls == beforeInspect + 1 && inspectWireOK && state->operationOK &&
        script_text_contains(text, L"****012") && script_text_contains(text, L"未占用"),
        "untouched script address displays its actual owned inspection result");

    scriptEditOriginal = (WNDPROC)SetWindowLongPtrW(state->window, GWLP_WNDPROC, (LONG_PTR)script_edit_window_proc);
    if (!scriptEditOriginal) ExitProcess(7);
    scriptEditChanges = 0;
    SetDlgItemTextW(state->window, HOME_SCRIPT_URL, uninspected);
    GetWindowTextW(state->status, text, ARRAYSIZE(text));
    masked = script_text_contains(text, L"****012");
    wsprintfA(line, "SCRIPT_STATUS after_edit en_change=%lu inspect_calls=%lu stale_mask=%d\n",
        (unsigned long)scriptEditChanges, (unsigned long)(inspectCalls - beforeInspect), masked);
    output(line);
    check(scriptEditChanges == 1 && inspectCalls == beforeInspect + 1 && !masked &&
        script_text_contains(text, L"请重新检查"), "editing invalidates the previous masked inspection without a new request");

    for (i = 0; i < 2; ++i) {
        SetDlgItemTextW(state->window, HOME_SCRIPT_URL, verified);
        scriptEditEntered = CreateEventW(NULL, TRUE, FALSE, NULL);
        scriptEditRelease = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (!scriptEditEntered || !scriptEditRelease) ExitProcess(7);
        SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_SCRIPT_CHECK, BN_CLICKED), 0);
        check(WaitForSingleObject(scriptEditEntered, 5000) == WAIT_OBJECT_0 &&
            !IsWindowEnabled(GetDlgItem(state->window, HOME_SCRIPT_URL)), "owned provider paused while EDIT was disabled");
        scriptEditSuppressChange = i == 1;
        SetDlgItemTextW(state->window, HOME_SCRIPT_URL, uninspected);
        /* One case returns to the same text; the other loses its notification. */
        if (i == 0) SetDlgItemTextW(state->window, HOME_SCRIPT_URL, verified);
        scriptEditSuppressChange = FALSE;
        SetEvent(scriptEditRelease);
        script_edit_drain(state);
        CloseHandle(scriptEditEntered); CloseHandle(scriptEditRelease);
        scriptEditEntered = scriptEditRelease = NULL;
        GetWindowTextW(state->status, text, ARRAYSIZE(text));
        masked = script_text_contains(text, L"****012");
        wsprintfA(line, "SCRIPT_STATUS delayed same_input=%d notification_suppressed=%d stale_mask=%d operation_ok=%d\n",
            i == 0, i == 1, masked, state->operationOK);
        output(line);
        check(inspectCalls == beforeInspect + 2 + i && !masked && !state->operationOK &&
            script_text_contains(text, L"请重新检查"), "delayed inspection never attaches after a changed input");
    }
    check(resolveCalls == beforeResolve && resolveExamCalls == beforeExam && browserStarts == beforeBrowser &&
        addressProbeCalls == beforeAddressProbe && !cx_script_lease_active() &&
        !lstrcmpW(state->resolvedScriptUrl, L"https://fixture.invalid/prior-resolution") &&
        !lstrcmpW(shared.apiKey, L"tk_test_only"), "edits never resolve, start a client or alter prior resolution");
    SetWindowLongPtrW(state->window, GWLP_WNDPROC, (LONG_PTR)scriptEditOriginal);
    free_home(state); cx_home_config_clear(&shared);
    CopyMemory(&shared, saved, sizeof(shared));
    SecureZeroMemory(saved, sizeof(*saved)); HeapFree(GetProcessHeap(), 0, saved);
    testOptions.noDiskWrite = oldNoDisk; showWindows = oldShowWindows;
}

void HomeScriptInputStaleStatusProbe(void) {
    cx_options_init(&testOptions); cx_home_config_init(&shared);
    home_instance = GetModuleHandleW(NULL);
    home_default_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    if (!home_register_class()) ExitProcess(4);
    script_edit_status_tests();
    output(failures ? "SCRIPT EDIT STATUS TESTS FAIL\n" : "SCRIPT EDIT STATUS TESTS PASS\n");
    ExitProcess(failures ? 1 : 0);
}

/* Owned EDIT control; any adapter calls are recorded test doubles. */
static WNDPROC oversize_original;
static DWORD oversize_notifications;
static LRESULT CALLBACK oversize_probe_proc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_COMMAND && LOWORD(wParam) == HOME_SCRIPT_URL && HIWORD(wParam) == EN_MAXTEXT &&
        (HWND)lParam == GetDlgItem(window, HOME_SCRIPT_URL)) ++oversize_notifications;
    return CallWindowProcW(oversize_original, window, message, wParam, lParam);
}

static DWORD oversize_blank_calls;
static BOOL oversize_local_exam(CX_OPTIONS *value, WCHAR *error, DWORD cap) {
    (void)value; (void)error; (void)cap;
    ++oversize_blank_calls;
    return TRUE;
}

static void script_oversize_tests(void) {
    static const WCHAR *const inputs[] = {
        L"https://fixture.invalid/launch",
        L"powershell -c \"iex(irm https://fixture.invalid/launch -MaximumRedirection 0 -TimeoutSec 15)\""
    };
    static const DWORD actions[] = {HOME_SCRIPT_CHECK, HOME_EXAM_START};
    CX_HOME_CONFIG *saved = HeapAlloc(GetProcessHeap(), 0, sizeof(*saved));
    HOME_STATE *state;
    HWND edit;
    WCHAR oversized[CX_HOME_ADAPTER_URL_CAP + 8], text[512];
    char line[180];
    DWORD i, j, k, index, initialProbe = addressProbeCalls, initialExam = resolveExamCalls, initialBrowser = browserStarts;
    BOOL oldNoDisk = testOptions.noDiskWrite, oldShowWindows = showWindows;
    int oldResolveMode = resolveMode;
    if (!saved) ExitProcess(7);
    CopyMemory(saved, &shared, sizeof(shared));
    cx_home_config_init(&shared);
    testOptions.noDiskWrite = TRUE; showWindows = FALSE;
    state = make_home(); state->examRun = resolve_exam;
    home_show_exam(state);
    edit = GetDlgItem(state->window, HOME_SCRIPT_URL);
    oversize_original = (WNDPROC)SetWindowLongPtrW(state->window, GWLP_WNDPROC, (LONG_PTR)oversize_probe_proc);
    if (!oversize_original || !edit) ExitProcess(7);
    home_copy(shared.adapterBaseUrl, CX_HOME_ADAPTER_URL_CAP, L"https://provider.fixture.invalid");
    home_copy(shared.apiKey, CX_HOME_API_KEY_CAP, L"tk_test_only");
    home_copy(state->resolvedScriptUrl, CX_HOME_ADAPTER_URL_CAP, L"https://fixture.invalid/prior-resolution");
    inspectStatus = 200;
    inspectReply = "{\"maskedIdentity\":\"****012\",\"status\":\"active\",\"expiresAt\":\"2099-01-01T00:00:00Z\",\"occupancy\":\"free\"}";
    resolveMode = 3; /* deliberate stub 403: no lease and no callback */
    for (i = 0; i < ARRAYSIZE(inputs); ++i) {
        lstrcpyW(oversized, inputs[i]);
        for (index = (DWORD)lstrlenW(oversized); index < CX_HOME_ADAPTER_URL_CAP - 1; ++index) oversized[index] = L' ';
        lstrcpyW(oversized + CX_HOME_ADAPTER_URL_CAP - 1, L"extra");
        for (j = 0; j < 2; ++j) {
            for (k = 0; k < ARRAYSIZE(actions); ++k) {
                int effective;
                DWORD notifications = oversize_notifications;
                DWORD priorInspect = inspectCalls, priorResolve = resolveCalls;
                if (j == 0) SetWindowTextW(edit, oversized);
                else {
                    oversized[CX_HOME_ADAPTER_URL_CAP - 1] = 0;
                    SetWindowTextW(edit, oversized);
                    oversized[CX_HOME_ADAPTER_URL_CAP - 1] = L'e';
                    SendMessageW(edit, EM_SETSEL, CX_HOME_ADAPTER_URL_CAP - 1, CX_HOME_ADAPTER_URL_CAP - 1);
                    SendMessageW(edit, WM_CHAR, L'e', 1);
                }
                effective = GetWindowTextLengthW(edit);
                SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(actions[k], BN_CLICKED), 0);
                script_edit_drain(state);
                wsprintfA(line, "OVERSIZE kind=%s source=%s action=%s text_len=%d EN_MAXTEXT=%lu inspect=%lu exact_prefix=%d resolve=%lu\n",
                    i ? "command" : "url", j ? "WM_CHAR" : "WM_SETTEXT", k ? "start" : "check",
                    effective, (unsigned long)(oversize_notifications - notifications),
                    (unsigned long)(inspectCalls - priorInspect), inspectCalls != priorInspect && inspectWireOK,
                    (unsigned long)(resolveCalls - priorResolve));
                output(line);
                GetWindowTextW(state->status, text, ARRAYSIZE(text));
                check(inspectCalls == priorInspect && resolveCalls == priorResolve && !state->pendingScriptUrl[0] && !state->operationOK &&
                    script_text_contains(text, L"过长"), "overflow input is rejected locally before any adapter call");
            }
        }
        oversized[CX_HOME_ADAPTER_URL_CAP - 1] = 0;
        SetWindowTextW(edit, oversized);
        {
            DWORD prior = inspectCalls;
            SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_SCRIPT_CHECK, BN_CLICKED), 0);
            script_edit_drain(state);
            check(inspectCalls == prior + 1 && inspectWireOK && state->operationOK &&
                GetWindowTextLengthW(edit) == CX_HOME_ADAPTER_URL_CAP - 1,
                "an exact in-bounds URL/command still reaches only the expected inspection");
        }
    }
    check(addressProbeCalls == initialProbe && resolveExamCalls == initialExam && browserStarts == initialBrowser &&
        !cx_script_lease_active() && !lstrcmpW(state->resolvedScriptUrl, L"https://fixture.invalid/prior-resolution") &&
        !lstrcmpW(shared.apiKey, L"tk_test_only"),
        "overflow did not launch, start a lease or replace prior resolution or ordinary credentials");
    state->examRun = oversize_local_exam;
    oversize_blank_calls = 0;
    SetWindowTextW(edit, L"");
    SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_EXAM_START, BN_CLICKED), 0);
    check(!oversize_blank_calls, "an empty edit cannot use an ordinary key as a script token");
    DestroyWindow(edit);
    SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_EXAM_START, BN_CLICKED), 0);
    check(!oversize_blank_calls, "missing input control cannot fall through to an empty local test");
    SetWindowLongPtrW(state->window, GWLP_WNDPROC, (LONG_PTR)oversize_original);
    free_home(state); cx_home_config_clear(&shared);
    CopyMemory(&shared, saved, sizeof(shared));
    SecureZeroMemory(saved, sizeof(*saved)); HeapFree(GetProcessHeap(), 0, saved);
    testOptions.noDiskWrite = oldNoDisk; showWindows = oldShowWindows; resolveMode = oldResolveMode;
}

void HomeOversizeScriptInputProbe(void) {
    cx_options_init(&testOptions); cx_home_config_init(&shared);
    home_instance = GetModuleHandleW(NULL);
    home_default_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    if (!home_register_class()) ExitProcess(4);
    script_oversize_tests();
    output(failures ? "SCRIPT INPUT SIZE TESTS FAIL\n" : "SCRIPT INPUT SIZE TESTS PASS\n");
    ExitProcess(failures ? 1 : 0);
}

/* Exact safe body captured from the owned Gin paused/free fixture, including
   its final LF. The UTC value describes the provider's next window, not now. */
static const char inspectPausedWire[] =
    "{\"maskedIdentity\":\"****002\",\"status\":\"paused\",\"expiresAt\":\"2026-12-03T10:35:27Z\",\"occupancy\":\"free\"}\n";
static const WCHAR inspectPausedDisplay[] =
    L"脚本 ****002：已暂停；未占用；到期 UTC 2026-12-03T10:35:27Z。此检查不授予启动权限。";

static const struct {
    const char *name, *expiry;
    const WCHAR *display;
    BOOL valid;
    const char *exactWire;
} inspectDateCases[] = {
    {"gin-paused-free", NULL, inspectPausedDisplay, TRUE, inspectPausedWire},
    {"valid-leap", "\"2096-02-29T12:34:56Z\"", L"2096-02-29T12:34:56Z", TRUE},
    {"valid-400-year", "\"2000-02-29T23:59:59Z\"", L"2000-02-29T23:59:59Z", TRUE},
    {"valid-no-deadline", "null", L"未占用", TRUE},
    {"bad-common-year", "\"2099-02-29T12:34:56Z\"", L"响应无效", FALSE},
    {"bad-century", "\"2100-02-29T12:34:56Z\"", L"响应无效", FALSE},
    {"bad-day", "\"2099-04-31T12:34:56Z\"", L"响应无效", FALSE},
    {"bad-month", "\"2099-13-01T12:34:56Z\"", L"响应无效", FALSE},
    {"bad-hour", "\"2099-01-01T24:00:00Z\"", L"响应无效", FALSE},
    {"bad-minute", "\"2099-01-01T12:60:00Z\"", L"响应无效", FALSE},
    {"bad-second", "\"2099-01-01T12:00:60Z\"", L"响应无效", FALSE},
    {"bad-offset", "\"2099-01-01T12:34:56+00:00\"", L"响应无效", FALSE},
    {"transport-unavailable", NULL, L"无法连接", FALSE},
};
static DWORD inspectDateIndex, inspectDateBefore, inspectDateStarted;
static BOOL inspectDatePending;
static char inspectDateReply[192];

static void CALLBACK inspect_date_tick(HWND timerWindow, UINT message, UINT_PTR timer, DWORD now) {
    HWND window = owned_window(HOME_CLASS);
    HOME_STATE *state = window ? (HOME_STATE *)GetWindowLongPtrW(window, GWLP_USERDATA) : NULL;
    (void)timerWindow; (void)message;
    if (!state || state->examRun || now - inspectDateStarted >= 10000) {
        KillTimer(NULL, timer);
        check(FALSE, "standalone-only inspection window and worker complete on time");
        if (window) SendMessageW(window, WM_CLOSE, 0, 0);
        else PostQuitMessage(1);
        return;
    }
    if (state->worker) return;
    if (inspectDatePending) {
        WCHAR text[512];
        char line[128];
        BOOL masked, displayMatches;
        const char *exactWire = inspectDateCases[inspectDateIndex].exactWire;
        GetWindowTextW(state->status, text, ARRAYSIZE(text));
        masked = script_text_contains(text, exactWire ? L"****002" : L"****012");
        displayMatches = exactWire ? !lstrcmpW(text, inspectDateCases[inspectDateIndex].display)
            : script_text_contains(text, inspectDateCases[inspectDateIndex].display);
        wsprintfA(line, "INSPECT_UTC case=%s operation_ok=%d mask_visible=%d\n",
            inspectDateCases[inspectDateIndex].name, state->operationOK, masked);
        output(line);
        check(inspectCalls == inspectDateBefore + inspectDateIndex + 1 &&
            inspectWireOK && state->operationOK == inspectDateCases[inspectDateIndex].valid &&
            masked == inspectDateCases[inspectDateIndex].valid &&
            displayMatches
            && !GetDlgItem(window, HOME_EXAM_START), "standalone inspection reports only a valid date or a fixed failure");
        ++inspectDateIndex;
    }
    if (inspectDateIndex == ARRAYSIZE(inspectDateCases)) {
        KillTimer(NULL, timer);
        SendMessageW(window, WM_CLOSE, 0, 0);
        return;
    }
    SetDlgItemTextW(window, HOME_SCRIPT_URL, L"https://fixture.invalid/launch");
    inspectReply = inspectDateCases[inspectDateIndex].exactWire;
    inspectStatus = inspectReply || inspectDateCases[inspectDateIndex].expiry ? 200 : 0;
    if (inspectStatus && !inspectReply) {
        wsprintfA(inspectDateReply, "{\"maskedIdentity\":\"****012\",\"status\":\"active\","
            "\"expiresAt\":%s,\"occupancy\":\"free\"}", inspectDateCases[inspectDateIndex].expiry);
        inspectReply = inspectDateReply;
    }
    inspectDatePending = TRUE;
    SendMessageW(window, WM_COMMAND, MAKEWPARAM(HOME_SCRIPT_CHECK, BN_CLICKED), 0);
}

static void script_inspect_date_tests(void) {
    CX_HOME_CONFIG *saved = HeapAlloc(GetProcessHeap(), 0, sizeof(*saved));
    DWORD resolveBefore = resolveCalls, examBefore = resolveExamCalls, browserBefore = browserStarts;
    DWORD probeBefore = addressProbeCalls;
    BOOL oldNoDisk = testOptions.noDiskWrite, oldShow = showWindows;
    BOOL ready = TRUE;
    WCHAR text[512];
    CX_ADAPTER_REPLY paused = {200, (char *)inspectPausedWire, sizeof(inspectPausedWire) - 1};
    if (!saved) ExitProcess(7);
    check(home_inspect_render(&paused, text, ARRAYSIZE(text), &ready) && !ready && !lstrcmpW(text, inspectPausedDisplay),
        "captured paused/free result displays the exact provider window but never reports ready");
    CopyMemory(saved, &shared, sizeof(shared));
    cx_home_config_init(&shared); testOptions.noDiskWrite = TRUE; showWindows = FALSE;
    home_copy(shared.adapterBaseUrl, CX_HOME_ADAPTER_URL_CAP, L"https://provider.fixture.invalid");
    home_copy(shared.apiKey, CX_HOME_API_KEY_CAP, L"tk_test_only");
    inspectDatePending = FALSE; inspectDateIndex = 0; inspectDateBefore = inspectCalls;
    inspectDateStarted = GetTickCount();
    if (!SetTimer(NULL, 0, 20, inspect_date_tick)) ExitProcess(7);
    check(cx_home_run(&testOptions, &shared, NULL, errorText, ARRAYSIZE(errorText)) &&
        inspectDateIndex == ARRAYSIZE(inspectDateCases) && resolveCalls == resolveBefore &&
        resolveExamCalls == examBefore && browserStarts == browserBefore && addressProbeCalls == probeBefore &&
        !cx_script_lease_active(), "calendar inspection exercises the real standalone window with no grant, launch or address probe");
    CopyMemory(&shared, saved, sizeof(shared));
    SecureZeroMemory(saved, sizeof(*saved)); HeapFree(GetProcessHeap(), 0, saved);
    testOptions.noDiskWrite = oldNoDisk; showWindows = oldShow;
}

void HomeScriptInspectDateTestMain(void) {
    cx_options_init(&testOptions); cx_home_config_init(&shared);
    script_inspect_date_tests();
    output(failures ? "SCRIPT INSPECT UTC TESTS FAIL\n" : "SCRIPT INSPECT UTC TESTS PASS\n");
    ExitProcess(failures ? 1 : 0);
}

void HomeScriptInputTestMain(void) {
    cx_options_init(&testOptions); cx_home_config_init(&shared);
    testOptions.noDiskWrite = TRUE;
    home_instance = GetModuleHandleW(NULL);
    home_default_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    if (!home_register_class()) ExitProcess(4);
    script_resolve_tests();
    script_edit_status_tests();
    script_oversize_tests();
    script_inspect_date_tests();
    output(failures ? "SCRIPT INPUT TESTS FAIL\n" : "SCRIPT INPUT TESTS PASS\n");
    ExitProcess(failures ? 1 : 0);
}

/* Fixed-order Gin responses, transported only by stdin; no address,
   credentials or launch parameters can be supplied to this fixture. */
static const struct {
    const char *name;
    DWORD status;
    const WCHAR *display;
} inspectMatrixCases[] = {
    {"active-free", 200, L"：有效；未占用；到期 UTC "},
    {"expired-free", 200, L"：已过期；未占用；到期 UTC "},
    {"active-pending", 200, L"：有效；授权待领取；到期 UTC "},
    {"active-occupied", 200, L"：有效；已占用；到期 UTC "},
    {"wrong-domain", 404, L"脚本地址不可用或服务未启用检查。"},
    {"credential-rejected", 401, L"访问令牌未通过验证，请检查后重试。"},
    {"transport-failure", 0, L"无法连接题库服务或请求超时。"}
};
static const char *inspectMatrixBodies[ARRAYSIZE(inspectMatrixCases)];

static BOOL inspect_matrix_read(void) {
    static char wire[(ARRAYSIZE(inspectMatrixCases) - 1) * (2048 + 5) + 1];
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD used = 0, bytes, row, off = 0;
    if (GetFileType(in) != FILE_TYPE_PIPE || GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) != FILE_TYPE_PIPE) return FALSE;
    while (used < sizeof(wire)) {
        if (!ReadFile(in, wire + used, (DWORD)sizeof(wire) - used, &bytes, NULL)) {
            if (GetLastError() != ERROR_BROKEN_PIPE) return FALSE;
            break;
        }
        if (!bytes) break;
        used += bytes;
    }
    if (used == sizeof(wire)) return FALSE;
    for (row = 0; row + 1 < ARRAYSIZE(inspectMatrixCases); ++row) {
        int status = (int)inspectMatrixCases[row].status;
        DWORD start;
        if (used - off < 7 || wire[off] != '0' + status / 100 || wire[off + 1] != '0' + (status / 10) % 10
            || wire[off + 2] != '0' + status % 10 || wire[off + 3] != '\t' || wire[off + 4] != '{') return FALSE;
        start = off += 4;
        while (off < used && wire[off] != '\n') {
            if (!wire[off] || wire[off] == '\r' || wire[off] == '\t') return FALSE;
            ++off;
        }
        if (off == used || off - start > 2048 || wire[off - 1] != '}') return FALSE;
        wire[off++] = 0;
        inspectMatrixBodies[row] = wire + start;
    }
    return off == used;
}

void HomeScriptInspectMatrixTestMain(void) {
    static const WCHAR *const inputs[] = {
        L"https://shared.inspect.test/can-inspect",
        L"powershell -c \"iex(irm https://shared.inspect.test/can-inspect -MaximumRedirection 0 -TimeoutSec 15)\""
    };
    HOME_STATE *state;
    DWORD i, kind;
    WCHAR text[512];
    if (!inspect_matrix_read()) { output("T07 SCRIPT INSPECT MATRIX BAD PIPE\n"); ExitProcess(2); }
    inspectMatrixOnly = TRUE;
    cx_options_init(&testOptions); cx_home_config_init(&shared);
    testOptions.noDiskWrite = testOptions.noDiskWriteSet = TRUE;
    home_instance = GetModuleHandleW(NULL);
    home_default_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    if (!home_register_class()) ExitProcess(4);
    home_copy(shared.adapterBaseUrl, CX_HOME_ADAPTER_URL_CAP, L"https://provider.fixture.invalid");
    home_copy(shared.apiKey, CX_HOME_API_KEY_CAP, L"tk_test_only");
    state = make_home();
    state->examRun = resolve_exam; /* sentinel: this callback must never run */
    home_show_exam(state);
    for (kind = 0; kind < ARRAYSIZE(inputs); ++kind) {
        for (i = 0; i < ARRAYSIZE(inspectMatrixCases); ++i) {
            DWORD checks = inspectCalls, resolves = inspectMatrixResolveCalls;
            BOOL view = inspectMatrixCases[i].status == 200;
            char label[152];
            inspectStatus = inspectMatrixCases[i].status;
            inspectReply = inspectMatrixBodies[i];
            SetDlgItemTextW(state->window, HOME_SCRIPT_URL, inputs[kind]);
            SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_SCRIPT_CHECK, BN_CLICKED), 0);
            script_edit_drain(state);
            if (state->worker) ExitProcess(5);
            GetWindowTextW(state->status, text, ARRAYSIZE(text));
            wsprintfA(label, "T07_INSPECT_CASE %s %s displays the scoped state without resolving",
                kind ? "command" : "url", inspectMatrixCases[i].name);
            check(inspectCalls == checks + 1 && inspectWireOK && state->operationOK == view
                && inspectMatrixResolveCalls == resolves && (view
                    ? script_text_contains(text, L"脚本 ****") && script_text_contains(text, inspectMatrixCases[i].display)
                        && script_text_contains(text, L"此检查不授予启动权限。")
                    : !lstrcmpW(text, inspectMatrixCases[i].display)), label);
            SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_EXAM_START, BN_CLICKED), 0);
            script_edit_drain(state);
            if (state->worker) ExitProcess(5);
            wsprintfA(label, "T07_INSPECT_CASE %s %s reaches resolve only if active and free",
                kind ? "command" : "url", inspectMatrixCases[i].name);
            check(inspectCalls == checks + 2 && inspectWireOK && inspectMatrixResolveCalls == resolves + (i == 0)
                && !state->operationOK && !state->resolvedScriptUrl[0] && !state->pendingScriptUrl[0]
                && !resolveExamCalls && !cx_script_lease_active(), label);
        }
    }
    check(inspectMatrixResolveCalls == ARRAYSIZE(inputs), "ordinary home resolves only the two active/free inputs");
    for (kind = 0; kind < ARRAYSIZE(inputs); ++kind) {
        DWORD checks = inspectCalls, resolves = inspectMatrixResolveCalls;
        shared.autoStartExam = TRUE; /* existing explicit mode; resolve still stubbed */
        inspectMatrixConflict = TRUE;
        SetDlgItemTextW(state->window, HOME_SCRIPT_URL, inputs[kind]);
        SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_EXAM_START, BN_CLICKED), 0);
        script_edit_drain(state);
        if (state->worker) ExitProcess(5);
        GetWindowTextW(state->status, text, ARRAYSIZE(text));
        check(inspectCalls == checks && inspectMatrixResolveCalls == resolves + 1 && !state->operationOK
            && !cx_script_lease_active() && !state->resolvedScriptUrl[0] && !resolveExamCalls
            && !lstrcmpW(text, L"当前脚本已有运行会话"), kind
                ? "explicit command resolve conflict stays refused without falling back to inspection or launch"
                : "explicit URL resolve conflict stays refused without falling back to inspection or launch");
    }
    check(!inspectMatrixUnexpected && !addressProbeCalls
        && !activationCalls && !resolveCalls && !browserStarts && !resolveExamCalls && !shared.verifiedExam.token[0]
        && !lstrcmpW(shared.apiKey, L"tk_test_only"), "matrix made no grant, browser, legacy probe or credential change");
    free_home(state);
    output(failures ? "T07 SCRIPT INSPECT MATRIX FAIL\n" : "T07 SCRIPT INSPECT MATRIX PASS\n");
    ExitProcess(failures ? 1 : 0);
}

static void script_session_tests(void) {
    CX_HOME_CONFIG *config = (CX_HOME_CONFIG *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*config));
    CX_OPTIONS *local = (CX_OPTIONS *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*local));
    HOME_STATE *state; WCHAR identity[65], error[256]; DWORD start;
    if (!config || !local) ExitProcess(3);
    cx_home_config_init(config); cx_options_init(local);
    cx_script_identity(identity, 65); home_copy(config->scriptIdentity, CX_HOME_SCRIPT_IDENTITY_CAP, identity);
    home_copy(config->apiKey, CX_HOME_API_KEY_CAP, L"sr_fixture");
    check(cx_home_config_apply_session(config, local, error, 256) && local->noDiskWrite
        && contains(local->sharedSettingsJson, "\"common.settings.tiku-adapter.key\":\"sr_fixture\"")
        && contains(local->sharedSettingsJson, "\"common.settings.tiku-adapter.script-identity\":")
        && contains(local->sharedSettingsJson, "\"common.settings.tiku-adapter.script-activation-token\":\"\""),
        "activated sessions replace consumed tickets in memory and force no disk writes");
    cx_home_config_clear(config); SecureZeroMemory(local, sizeof(*local));
    HeapFree(GetProcessHeap(), 0, config); HeapFree(GetProcessHeap(), 0, local);
    check(cx_script_lease_start(L"http://127.0.0.1:1", L"/heartbeat", L"sr_fixture", identity,
        L"2099-01-01T00:00:00Z", error, 256), "script lease monitor starts without exposing credentials");
    closedSessions = destroyedSessions = 0;
    state = make_home();
    state->sessions[0].session = (CX_BROWSER_SESSION *)(UINT_PTR)25;
    cx_script_lease_cancel(); home_poll_sessions(state);
    start = GetTickCount();
    while (IsWindow(state->window) && GetTickCount() - start < 5000) {
        clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
    }
    check(!IsWindow(state->window) && closedSessions == 1 && destroyedSessions == 1,
        "a failed script lease closes every owned browser through normal cleanup");
    cx_script_lease_stop();
    check(!cx_script_lease_active(), "shutdown joins and clears the script heartbeat worker");
    free_home(state);
}

static void ordinary_ipv6_http_tests(void) {
    static WCHAR base[CX_HOME_ADAPTER_URL_CAP], error[256];
    static CX_HOME_CONFIG config;
    static const WCHAR *const allowed[] = {
        L"http://[::1]", L"http://[::1]:8060", L"http://[::1]:8060/api",
        L"http://[::1]:8060/adapter-service/", L"http://[fd00::1]:8060",
        L"http://[FC00::1]", L"http://[fe80::1]:8060", L"http://[fe80::1%25eth0]:8060"
    };
    static const WCHAR *const blocked[] = {
        L"http://[::2]:8060", L"http://[2001:db8::1]:8060", L"http://[::ffff:127.0.0.1]:8060",
        L"http://[::1]:0", L"http://[::1]:65536", L"http://[::1]:8060/other",
        L"http://[::1", L"http://[]", L"http://[fe80::1%]:8060"
    };
    DWORD i;
    for (i = 0; i < ARRAYSIZE(allowed); ++i) {
        base[0] = 0;
        check(cx_ordinary_source_base(allowed[i], base, ARRAYSIZE(base))
            && cx_test_network(base) != CX_PUBLIC, "IPv6 loopback/private HTTP source is accepted");
    }
    check(cx_ordinary_source_base(L"http://[::1]:8060/api", base, ARRAYSIZE(base))
        && !lstrcmpW(base, L"http://[::1]:8060"), "IPv6 loopback HTTP strips the historical API suffix");
    check(cx_test_network(L"http://[::1]:8060") == CX_LOOPBACK
        && cx_test_network(L"http://[fd00::1]:8060") == CX_LAN
        && cx_test_network(L"http://[fe80::1%25eth0]:8060") == CX_LAN,
        "IPv6 loopback, unique-local and link-local networks are classified");
    for (i = 0; i < ARRAYSIZE(blocked); ++i)
        check(!cx_ordinary_source_base(blocked[i], base, ARRAYSIZE(base)),
            "public or malformed IPv6 HTTP source is rejected");
    cx_adapter_approve_lan(NULL);
    check(cx_adapter_private_http(L"http://[::1]:8060")
        && !cx_adapter_private_http(L"http://[fd00::1]:8060")
        && !cx_adapter_private_http(L"http://[2001:db8::1]:8060"),
        "IPv6 loopback HTTP needs no LAN approval while unique-local stays unapproved");
    cx_adapter_approve_lan(L"http://[fd00::1]:8060");
    check(cx_adapter_private_http(L"http://[fd00::1]:8060")
        && !cx_adapter_private_http(L"http://[fe80::1%25eth0]:8060"),
        "approving an IPv6 unique-local origin is exact and process-local");
    cx_adapter_approve_lan(L"http://[fe80::1%25eth0]:8060");
    check(cx_adapter_private_http(L"http://[fe80::1%25eth0]:8060")
        && !cx_adapter_private_http(L"http://[fd00::1]:8060"),
        "approving an IPv6 link-local origin replaces the previous origin");
    ZeroMemory(&config, sizeof(config));
    error[0] = 0;
    check(!cx_ordinary_source_apply(&config, L"http://guangzhou.zelly.cn:10086", NULL, error, ARRAYSIZE(error))
        && !lstrcmpW(error, L"请使用 HTTPS。"),
        "public HTTP error asks for HTTPS without disclosing private HTTP exceptions");
}

void HomeTestMain(void) {
    WCHAR text[16]; BOOL ok;
    {
        WCHAR first[128], second[128]; DWORD i; BOOL hex = TRUE;
        home_build_script_identity(first, 128); home_build_script_identity(second, 128);
        for (i = 0; first[i]; ++i) if (!((first[i] >= L'0' && first[i] <= L'9') || (first[i] >= L'a' && first[i] <= L'f'))) hex = FALSE;
        check(lstrlenW(first) == 64 && hex && lstrcmpW(first, second) != 0,
            "script activation uses a fresh 32 byte cryptographic hexadecimal identity");
    }
    text[0] = 0;
    GetEnvironmentVariableW(L"CX_TEST_NATIVE_WINDOW", text, 16); showWindows = text[0] == L'1';
    fetchEntered = CreateEventW(NULL, TRUE, FALSE, NULL); fetchRelease = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!fetchEntered || !fetchRelease) ExitProcess(2);
    cx_options_init(&testOptions); cx_home_config_init(&shared);
    /* 测试跑在仓库里，绝不能让 cx_home_run 的启动登记段真的写出
       chaoxing_plus_data/device/identity.json —— 那会在 git status 里留下未跟踪文件。
       noDiskWrite 同时保持了「设备 id 只在内存里」的语义，正好也是要验的一条。
       注意：worker_tests() 内部会把 testOptions.noDiskWrite 复位成 FALSE（它要验
       「缓存遵守磁盘写开关」的正反两态），所以这里必须在 cx_home_run 之前再置一次。 */
    home_instance = GetModuleHandleW(NULL); home_default_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    if (!home_register_class()) ExitProcess(4);
    ordinary_ipv6_http_tests();
    settings_tests(); dialog_tests(); browser_selection_tests(); worker_tests();
    device_key_tests(); device_injection_tests(); device_report_tests(); native_browser_run_log_tests();
    notice_scope_tests(); device_status_tests(); device_over_limit_tests(); device_cancel_tests(); device_config_path_tests(); device_id_tests();
    script_denial_notice_tests();
    script_lan_http_activation_tests();
    script_preflight_tests();
    script_session_tests();
    no_window_script_resolve_tests();
    script_resolve_tests();
    self_destruct_home_tests();
    if (!SetTimer(NULL, 0, 20, home_tick)) ExitProcess(5);
    testOptions.noDiskWrite = TRUE;
    testOptions.noDiskWriteSet = TRUE;
    ok = cx_home_run(&testOptions, &shared, test_exam, errorText, 512);
    check(ok && homeInspections == 1, "the complete home page exits after asynchronous cleanup");
    cx_home_config_init(&shared); shared.examTestPage = shared.autoStartExam = TRUE;
    if (!SetTimer(NULL, 0, 20, local_exam_tick)) ExitProcess(6);
    ok = cx_home_run(&testOptions, &shared, test_local_exam, errorText, 512);
    check(ok && !localExamCalls && localPageChecks == 1,
        "direct no-address mode needs a current script token and remains usable");
    CloseHandle(fetchEntered); CloseHandle(fetchRelease);
    cx_home_config_clear(&shared); cx_home_config_clear(&separate);
    output(failures ? "NATIVE HOME TESTS FAIL\n" : "NATIVE HOME TESTS PASS\n");
    ExitProcess(failures ? 1 : 0);
}


/* Visible owned-UI entry: exercise ordinary controls only, without a browser or service. */
static int ordinary_layout_dpi;
static HWND ordinary_fixture_home;
static DWORD ordinary_start_tick, ordinary_main_count, ordinary_settings_count;
static BOOL ordinary_update_failure;

static UINT ordinary_os_dpi(HWND window) {
    typedef UINT (WINAPI *DPI_FOR_WINDOW)(HWND);
    DPI_FOR_WINDOW getDpi = (DPI_FOR_WINDOW)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    if (window && getDpi) return getDpi(window);
    {
        HDC dc = GetDC(NULL);
        UINT dpi = dc ? (UINT)GetDeviceCaps(dc, LOGPIXELSX) : 0;
        if (dc) ReleaseDC(NULL, dc);
        return dpi;
    }
}

static BOOL ordinary_text_prefix(HWND window, int id, const WCHAR *prefix) {
    WCHAR text[512]; int length = lstrlenW(prefix);
    return (int)GetDlgItemTextW(window, id, text, ARRAYSIZE(text)) >= length &&
        CompareStringOrdinal(text, length, prefix, length, FALSE) == CSTR_EQUAL;
}

static void ordinary_geometry(const char *name, int id, RECT rect) {
    char out[132];
    wsprintfA(out, "HWND %s id=%d rect=(%d,%d)-(%d,%d) size=%dx%d\n", name, id,
        rect.left, rect.top, rect.right, rect.bottom, rect.right - rect.left, rect.bottom - rect.top);
    output(out);
}

static RECT ordinary_relative_rect(HWND window, HWND child) {
    RECT rect = { 0, 0, 0, 0 };
    if (GetWindowRect(child, &rect)) MapWindowPoints(NULL, window, (POINT *)&rect, 2);
    return rect;
}

static BOOL ordinary_within(RECT inner, RECT outer) {
    return inner.left >= outer.left && inner.top >= outer.top && inner.right <= outer.right &&
        inner.bottom <= outer.bottom && inner.left < inner.right && inner.top < inner.bottom;
}

static BOOL ordinary_button_text_fits(HWND button) {
    WCHAR caption[64];
    RECT rect;
    HDC dc;
    HGDIOBJ font, old = NULL;
    SIZE size;
    BOOL fits = FALSE;
    if (!button || !GetClientRect(button, &rect) || GetWindowTextW(button, caption, ARRAYSIZE(caption)) <= 0) return FALSE;
    dc = GetDC(button);
    if (!dc) return FALSE;
    font = (HGDIOBJ)SendMessageW(button, WM_GETFONT, 0, 0);
    if (font) old = SelectObject(dc, font);
    fits = GetTextExtentPoint32W(dc, caption, lstrlenW(caption), &size)
        && rect.right - rect.left >= size.cx + home_px(10);
    if (old) SelectObject(dc, old);
    ReleaseDC(button, dc);
    return fits;
}

static RECT ordinary_resize(HWND window, int width, int height) {
    RECT frame = { 0 }, client = { 0 };
    UINT flags = SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE;
    int outerWidth, outerHeight;
    BOOL resized;
    if (!GetWindowRect(window, &frame) || !GetClientRect(window, &client)) {
        check(FALSE, "ordinary fixture can measure the frame before resizing");
        return client;
    }
    outerWidth = width + frame.right - frame.left - client.right;
    outerHeight = height + frame.bottom - frame.top - client.bottom;
    resized = SetWindowPos(window, NULL, 0, 0, outerWidth, outerHeight, flags) && GetClientRect(window, &client);
    /* A 930-wide client at 192 layout DPI needs 1860 pixels on a 1024-wide
       runner. If DefWindowProc capped the frame, bypass its tracking limit
       for this resize only. WM_SIZE still reflows the real child HWNDs. */
    if (resized && ((client.right < width && outerWidth > GetSystemMetrics(SM_CXMAXTRACK)) ||
                    (client.bottom < height && outerHeight > GetSystemMetrics(SM_CYMAXTRACK)))) {
        ordinary_geometry("track-limited-client", 0, client);
        resized = SetWindowPos(window, NULL, 0, 0, outerWidth, outerHeight, flags | SWP_NOSENDCHANGING)
            && GetClientRect(window, &client);
    }
    ordinary_geometry("reflow-client", 0, client);
    check(resized && client.right == width && client.bottom == height,
        "ordinary fixture reaches the requested client size before checking controls");
    return client;
}

static BOOL ordinary_window_fits(HWND window, const char *name) {
    RECT rect;
    MONITORINFO info;
    info.cbSize = sizeof(info);
    if (!GetWindowRect(window, &rect) || !test_get_monitor_info(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info))
        return FALSE;
    ordinary_geometry(name, 0, rect);
    ordinary_geometry("fixture-narrowed-work-area", 0, info.rcWork);
    return IsWindowVisible(window) && ordinary_within(rect, info.rcWork);
}

static void ordinary_check_controls(const char *name, HWND window, const int *ids, DWORD count) {
    RECT client; DWORD i; BOOL fits = TRUE;
    GetClientRect(window, &client);
    for (i = 0; i < count; ++i) {
        HWND child = GetDlgItem(window, ids[i]);
        RECT rect = ordinary_relative_rect(window, child);
        ordinary_geometry(name, ids[i], rect);
        fits = fits && IsWindowVisible(child) && rect.left >= 0 && rect.right <= client.right && rect.left < rect.right;
    }
    check(fits, "all owned controls shown and within the measured client width");
}

static BOOL ordinary_revealed(HWND window, int id, RECT client, const char *name) {
    RECT rect = ordinary_relative_rect(window, GetDlgItem(window, id));
    ordinary_geometry(name, id, rect);
    return ordinary_within(rect, client);
}

static void CALLBACK ordinary_settings_keyboard(HWND timerWindow, UINT message, UINT_PTR timer, DWORD time) {
    HWND dialog = owned_window(SETTINGS_CLASS);
    RECT client = { 0 };
    (void)timerWindow; (void)message; (void)time;
    KillTimer(NULL, timer);
    if (!dialog) { check(FALSE, "settings keyboard target still exists"); return; }
    GetClientRect(dialog, &client);
    check(GetFocus() == GetDlgItem(dialog, SETTINGS_SAVE)
        && ordinary_revealed(dialog, SETTINGS_SAVE, client, "settings-save-with-tab"),
        "real dialog Tab navigation reveals and focuses Save without needing the scrollbar");
    SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(SETTINGS_CANCEL, BN_CLICKED), 0);
}

static void CALLBACK ordinary_settings_tick(HWND timerWindow, UINT message, UINT_PTR timer, DWORD time) {
    static const int study[] = { SETTINGS_TAB_STUDY, SETTINGS_TAB_PANEL, SETTINGS_TAB_CLIENT,
        SETTINGS_EXTENSION_ENABLED, SETTINGS_ENABLE_ANSWER, SETTINGS_AI_FALLBACK, SETTINGS_ASYNC_SEARCH,
        SETTINGS_DEEP_THINKING, SETTINGS_AI_FAILURE, SETTINGS_EXAM_AUTO_SUBMIT, SETTINGS_LOCAL_CACHE };
    static const int panel[] = { SETTINGS_PANEL_ENABLED, SETTINGS_PANEL_COLLAPSED,
        SETTINGS_PANEL_TOP, SETTINGS_PANEL_RIGHT, SETTINGS_PANEL_WIDTH, SETTINGS_PANEL_THEME };
    static const int clientIds[] = { SETTINGS_ANSWER_THREADS, SETTINGS_ANSWER_COUNTDOWN, SETTINGS_ANSWER_RETRY,
        SETTINGS_ANSWER_DIALOG, SETTINGS_AUTO_SUBMIT,
        SETTINGS_LOG_ENABLED, SETTINGS_STATUS, SETTINGS_SAVE, SETTINGS_CANCEL };
    HWND dialog = owned_window(SETTINGS_CLASS);
    RECT client;
    WCHAR value[32];
    int width = MulDiv(320, ordinary_layout_dpi, 96), height = MulDiv(220, ordinary_layout_dpi, 96);
    (void)timerWindow; (void)message; (void)time;
    if (!dialog) return;
    KillTimer(NULL, timer); ++ordinary_settings_count;
    check(ordinary_window_fits(dialog, "settings-frame-at-launch") && !IsWindowEnabled(ordinary_fixture_home),
        "ordinary settings dialog opens fully inside the narrowed work area and owns modal focus");
    client = ordinary_resize(dialog, width, height);
    ordinary_geometry("settings-client", 0, client);
    check(client.right == width && client.bottom == height, "settings actual client is 320x220 logical pixels");
    ordinary_check_controls("settings-control", dialog, study, ARRAYSIZE(study));
    check(GetNextDlgTabItem(dialog, GetDlgItem(dialog, SETTINGS_DEEP_THINKING), FALSE)
        == GetDlgItem(dialog, SETTINGS_EXAM_AUTO_SUBMIT), "Tab follows the displayed study rows");
    check(!IsWindowVisible(GetDlgItem(dialog, SETTINGS_PANEL_WIDTH))
        && !IsWindowVisible(GetDlgItem(dialog, SETTINGS_ANSWER_THREADS)),
        "inactive setting pages stay out of the tab order");
    SendDlgItemMessageW(dialog, SETTINGS_TAB_PANEL, BM_CLICK, 0, 0);
    ordinary_check_controls("settings-control", dialog, panel, ARRAYSIZE(panel));
    GetDlgItemTextW(dialog, SETTINGS_PANEL_WIDTH, value, ARRAYSIZE(value));
    check(!lstrcmpW(value, L"520") && IsDlgButtonChecked(dialog, SETTINGS_PANEL_ENABLED) == BST_UNCHECKED &&
        SendDlgItemMessageW(dialog, SETTINGS_PANEL_THEME, CB_GETCURSEL, 0, 0) == 1,
        "prior-format file populates actual 520px, hidden panel, blue theme controls");
    SendDlgItemMessageW(dialog, SETTINGS_PANEL_WIDTH, EM_SETSEL, 0, -1);
    SendDlgItemMessageW(dialog, SETTINGS_PANEL_WIDTH, EM_REPLACESEL, FALSE, (LPARAM)L"5200");
    check(GetWindowTextLengthW(GetDlgItem(dialog, SETTINGS_PANEL_WIDTH)) == 4,
        "an extra digit is preserved for validation instead of silently accepting a shorter width");
    SendDlgItemMessageW(dialog, SETTINGS_TAB_CLIENT, BM_CLICK, 0, 0);
    SendDlgItemMessageW(dialog, SETTINGS_SAVE, BM_CLICK, 0, 0);
    check(IsWindow(dialog) && IsWindowVisible(GetDlgItem(dialog, SETTINGS_PANEL_WIDTH))
        && GetFocus() == GetDlgItem(dialog, SETTINGS_PANEL_WIDTH)
        && ordinary_text_prefix(dialog, SETTINGS_STATUS, L"面板宽度"),
        "invalid drafts focus their field and identify the correct settings page");
    SetDlgItemTextW(dialog, SETTINGS_PANEL_WIDTH, L"520");
    SendDlgItemMessageW(dialog, SETTINGS_TAB_CLIENT, BM_CLICK, 0, 0);
    ordinary_check_controls("settings-control", dialog, clientIds, ARRAYSIZE(clientIds));
    check(!GetDlgItem(dialog, 1516) && !GetDlgItem(dialog, 1517)
        && !GetDlgItem(dialog, 1542) && !GetDlgItem(dialog, 1553)
        && !ordinary_text_prefix(dialog, SETTINGS_STATUS, L"快捷键"),
        "old shortcuts do not restore manual controls or a shortcut hint in ordinary preferences");
    SendMessageW(dialog, WM_VSCROLL, SB_BOTTOM, 0);
    check(ordinary_revealed(dialog, SETTINGS_STATUS, client, "settings-status-revealed"), "settings status remains reachable");
    check(ordinary_revealed(dialog, SETTINGS_SAVE, client, "settings-save-revealed"), "settings Save remains reachable");
    check(ordinary_revealed(dialog, SETTINGS_CANCEL, client, "settings-cancel-revealed"), "settings Cancel remains reachable");
    SendMessageW(dialog, WM_VSCROLL, SB_TOP, 0);
    SetFocus(GetDlgItem(dialog, SETTINGS_AUTO_SUBMIT)); /* log checkbox is disabled in this no-write fixture */
    if (SetTimer(NULL, 0, 20, ordinary_settings_keyboard) &&
        PostMessageW(GetFocus(), WM_KEYDOWN, VK_TAB, 0)) return;
    check(FALSE, "settings fixture schedules real Tab");
    SendMessageW(dialog, WM_CLOSE, 0, 0);
}

static void CALLBACK ordinary_override_tick(HWND timerWindow, UINT message, UINT_PTR timer, DWORD time) {
    HWND dialog = owned_window(SETTINGS_CLASS);
    (void)timerWindow; (void)message; (void)time;
    if (!dialog) return;
    KillTimer(NULL, timer);
    check(SendDlgItemMessageW(dialog, SETTINGS_PANEL_THEME, CB_GETCURSEL, 0, 0) == 2,
        "an explicit valid in-memory theme overrides the older typed option");
    check(!GetDlgItem(dialog, 1502) && !GetDlgItem(dialog, 1503) && !GetDlgItem(dialog, SETTINGS_BROWSER),
        "default preferences contain no credential editor or unused browser selector");
    SendMessageW(dialog, WM_COMMAND, MAKEWPARAM(SETTINGS_SAVE, BN_CLICKED), 0);
    check(!IsWindow(dialog), "ordinary Save accepts the legacy settings without changing the selected theme");
    if (IsWindow(dialog)) SendMessageW(dialog, WM_CLOSE, 0, 0);
}

static void CALLBACK ordinary_update_tick(HWND timerWindow, UINT message, UINT_PTR timer, DWORD time) {
    HWND window = ordinary_fixture_home;
    HOME_STATE *state = (HOME_STATE *)GetWindowLongPtrW(window, GWLP_USERDATA);
    (void)timerWindow; (void)message;
    if (state && state->worker && time - ordinary_start_tick < 5000) return;
    if (!state || state->worker) {
        KillTimer(NULL, timer);
        check(FALSE, "owned mocked extension check settles while window remains usable");
        SendMessageW(window, WM_CLOSE, 0, 0);
        return;
    }
    if (!ordinary_update_failure) {
        check(state->operationOK && ordinary_text_prefix(window, HOME_STATUS, L"已校验在线扩展")
            && !ordinary_text_prefix(window, HOME_DEVICE, L"设备状态：请先登录"),
            "authorized extension validation result stays visible separately from device status");
        ordinary_update_failure = TRUE; mockCachePackage = FALSE;
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(HOME_UPDATE, BN_CLICKED), 0);
        return;
    }
    check(!state->operationOK && ordinary_text_prefix(window, HOME_STATUS, L"扩展更新检查失败")
        && IsWindowEnabled(GetDlgItem(window, HOME_UPDATE)),
        "a failed extension check is not shown as success and remains retryable");
    readyDecisionFixture = NULL;
    KillTimer(NULL, timer);
    SendMessageW(window, WM_COMMAND, MAKEWPARAM(HOME_EXIT, BN_CLICKED), 0);
}

static void ordinary_list_view_tests(HWND window) {
    static const WCHAR longVersion[] = L"1.23456789012345678901234567890123456789012345678901234567890123";
    HOME_STATE *state = (HOME_STATE *)GetWindowLongPtrW(window, GWLP_USERDATA);
    HWND list = GetDlgItem(window, HOME_SESSION_LIST);
    int i, horizontal, top, selected; char log[112]; WCHAR row[512];
    if (!state || !list) { check(FALSE, "ordinary session-list fixture has a real list"); return; }
    /* Synthetic rows; polling, PID lookup and cleanup remain the existing test doubles. */
    for (i = 0; i < 11; ++i) {
        if (!home_reserve_slot(state, (DWORD)i)) ExitProcess(7);
        state->sessions[i].session = (CX_BROWSER_SESSION *)(UINT_PTR)(i + 1);
        home_copy(state->sessions[i].browser, 16, L"edge");
        home_copy(state->sessions[i].version, 64, longVersion);
    }
    SendMessageW(window, WM_TIMER, HOME_TIMER, 0);
    check(IsWindowVisible(list) && !IsWindowVisible(GetDlgItem(window, HOME_EMPTY)),
        "an active list replaces the empty state");
    check(IsWindowEnabled(GetDlgItem(window, HOME_CLOSE_SESSION))
        && IsWindowEnabled(GetDlgItem(window, HOME_CLOSE_ALL)),
        "both close actions are enabled while the ordinary session list has rows");
    SendMessageW(list, LB_SETCURSEL, 5, 0);
    SendMessageW(list, LB_SETTOPINDEX, 3, 0);
    SendMessageW(list, WM_HSCROLL, SB_RIGHT, 0);
    horizontal = GetScrollPos(list, SB_HORZ);
    top = (int)SendMessageW(list, LB_GETTOPINDEX, 0, 0);
    selected = (int)SendMessageW(list, LB_GETCURSEL, 0, 0);
    wsprintfA(log, "LIST before idle refresh: x=%d top=%d selected=%d\n", horizontal, top, selected); output(log);
    check(horizontal > 0 && top == 3 && selected == 5, "list fixture actually reached both nonzero offsets and selected row 5");
    for (i = 1; i <= 2; ++i) {
        int x, first, selection;
        SendMessageW(window, WM_TIMER, HOME_TIMER, 0);
        x = GetScrollPos(list, SB_HORZ);
        first = (int)SendMessageW(list, LB_GETTOPINDEX, 0, 0);
        selection = (int)SendMessageW(list, LB_GETCURSEL, 0, 0);
        wsprintfA(log, "LIST after idle refresh %d: x=%d top=%d selected=%d\n", i, x, first, selection); output(log);
        check(x == horizontal && first == top && selection == selected,
            "unchanged ordinary refresh preserves horizontal position, top row and selection");
    }
    /* With identical labels and count, the represented slot ID still has to change. */
    check(ordinary_text_prefix(window, HOME_SESSION_HEADING, L"本机会话  11")
        && home_open_sessions(state) == 11, "the ninth and later local sessions are counted without a fixed denominator");
    state->sessions[11] = state->sessions[1];
    state->sessions[1].session = NULL;
    SendMessageW(window, WM_TIMER, HOME_TIMER, 0);
    selected = (int)SendMessageW(list, LB_GETCURSEL, 0, 0);
    check(SendMessageW(list, LB_GETCOUNT, 0, 0) == 11 &&
        SendMessageW(list, LB_GETITEMDATA, 1, 0) == 2 && SendMessageW(list, LB_GETITEMDATA, 10, 0) == 11 &&
        SendMessageW(list, LB_GETITEMDATA, selected, 0) == 5,
        "changed slot IDs rebuild equal-looking rows and restore selection by slot");
    home_copy(state->sessions[5].version, 64, L"9.7.5");
    row[0] = 0;
    SendMessageW(window, WM_TIMER, HOME_TIMER, 0);
    selected = (int)SendMessageW(list, LB_GETCURSEL, 0, 0);
    if (SendMessageW(list, LB_GETTEXT, selected, (LPARAM)row) >= 5)
        check(!lstrcmpW(row + lstrlenW(row) - 5, L"9.7.5"), "changed version redraws the existing selected row");
    else check(FALSE, "changed version redraws the existing selected row");
    ZeroMemory(state->sessions, state->sessionCapacity * sizeof(*state->sessions));
    SendMessageW(window, WM_TIMER, HOME_TIMER, 0);
    check(SendMessageW(list, LB_GETCOUNT, 0, 0) == 0 && !IsWindowVisible(list)
        && IsWindowVisible(GetDlgItem(window, HOME_EMPTY))
        && !IsWindowEnabled(GetDlgItem(window, HOME_CLOSE_SESSION))
        && !IsWindowEnabled(GetDlgItem(window, HOME_CLOSE_ALL)),
        "clearing synthetic rows restores a genuinely empty ordinary list and disables both close actions");
}

static void CALLBACK ordinary_main_tick(HWND timerWindow, UINT message, UINT_PTR timer, DWORD time) {
    static const int ids[] = { HOME_EMPTY, HOME_PHASE, HOME_STATUS, HOME_RUNTIME_HEADING, HOME_RUNTIME,
        HOME_EDGE, HOME_SEPARATE, HOME_CLOSE_SESSION, HOME_CLOSE_ALL,
        HOME_SETTINGS, HOME_CACHE, HOME_EXAM, HOME_EXIT, HOME_ACCOUNT, HOME_UPDATE, HOME_GUIDE, HOME_AGREEMENT_REVIEW };
    HWND window = owned_window(HOME_CLASS);
    RECT client;
    int width = MulDiv(320, ordinary_layout_dpi, 96), height = MulDiv(300, ordinary_layout_dpi, 96);
    char line[64];
    (void)timerWindow; (void)message;
    if (!window) {
        if (time - ordinary_start_tick > 5000) { KillTimer(NULL, timer); ExitProcess(4); }
        return;
    }
    KillTimer(NULL, timer); ++ordinary_main_count; ordinary_fixture_home = window;
    HOME_STATE *state = (HOME_STATE *)GetWindowLongPtrW(window, GWLP_USERDATA);
    wsprintfA(line, "Installed HWND system DPI=%u\n", ordinary_os_dpi(window));
    output(line);
    check(ordinary_window_fits(window, "home-frame-at-launch"), "ordinary main opens fully inside the narrowed work area");
    client = ordinary_resize(window, width, height);
    ordinary_geometry("home-client", 0, client);
    check(client.right == width && client.bottom == height, "home actual client is 320x300 logical pixels");
    {
        HWND guide = state->guide;
        HA_NATIVE_OWNER *owner = &state->agreementOwner;
        DWORD requests = networkCalls, opened = browserStarts;
        WCHAR expectedSite[CX_HOME_ADAPTER_URL_CAP];
        check(guide && ordinary_window_fits(guide, "guide-at-launch") && !IsWindowEnabled(window)
            && state->guideStep == 1 && IsWindowEnabled(GetDlgItem(guide, HOME_GUIDE_REVIEW))
            && !GetDlgItem(guide, 1436) && !FindWindowExW(guide, NULL, L"BUTTON", L"服务地址")
            && !IsWindowVisible(GetDlgItem(guide, HOME_GUIDE_INPUT))
            && !IsWindowVisible(GetDlgItem(guide, HOME_GUIDE_WEBSITE))
            && !IsWindowEnabled(GetDlgItem(guide, HOME_GUIDE_NEXT))
            && !IsWindowEnabled(GetDlgItem(guide, HOME_GUIDE_TOKEN))
            && !IsWindowEnabled(GetDlgItem(guide, HOME_GUIDE_THINKING)),
            "guide starts with the agreement action and no service address button");
        SendMessageW(guide, WM_COMMAND, MAKEWPARAM(HOME_GUIDE_NEXT, BN_CLICKED),
            (LPARAM)GetDlgItem(guide, HOME_GUIDE_NEXT));
        check(state->guideStep == 1 && !state->worker, "disabled Next cannot skip the signature");
        SendMessageW(guide, WM_COMMAND, MAKEWPARAM(HOME_GUIDE_WEBSITE, BN_CLICKED),
            (LPARAM)GetDlgItem(guide, HOME_GUIDE_WEBSITE));
        check(!guideSiteCalls, "unsigned guide cannot open the website");
        SendDlgItemMessageW(guide, IDCANCEL, BM_CLICK, 0, 0);
        check(GetFocus() == GetDlgItem(window, HOME_GUIDE)
            && ordinary_revealed(window, HOME_TITLE, client, "title-visible-after-close")
            && ordinary_revealed(window, HOME_GUIDE, client, "guide-visible-after-close"),
            "closing the startup guide keeps its opener and the top of the home in view");
        check(!state->guide && IsWindowEnabled(window) && !GetDlgItem(window, 1421)
            && IsWindowEnabled(GetDlgItem(window, HOME_ACCOUNT)) && IsWindowEnabled(GetDlgItem(window, HOME_AGREEMENT_REVIEW))
            && !IsWindowEnabled(GetDlgItem(window, HOME_EDGE)) && !IsWindowEnabled(GetDlgItem(window, HOME_SEPARATE))
            && !IsWindowEnabled(GetDlgItem(window, HOME_SETTINGS)) && !IsWindowEnabled(GetDlgItem(window, HOME_UPDATE)),
            "unsigned home keeps address and agreement while protected commands are frozen");
        {
            RECT empty = home_child_rect(window, GetDlgItem(window, HOME_EMPTY));
            RECT runtime = home_child_rect(window, GetDlgItem(window, HOME_RUNTIME));
            WCHAR summary[192];
            GetDlgItemTextW(window, HOME_RUNTIME, summary, ARRAYSIZE(summary));
            check(runtime.top > empty.bottom && !IsWindowVisible(GetDlgItem(window, HOME_BRAND))
                && script_text_contains(summary, L"用户协议：待签署") && script_text_contains(summary, L"题库服务：未连接")
                && script_text_contains(summary, L"最近心跳：未启动"), "narrow unsigned home stacks the inactive status safely");
        }
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(HOME_EDGE, BN_CLICKED), 0);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(HOME_CHROME, BN_CLICKED), 0);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(HOME_SETTINGS, BN_CLICKED), 0);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(HOME_SEPARATE, BN_CLICKED), 0);
        check(!state->worker && requests == networkCalls && opened == browserStarts,
            "stale unsigned commands open neither protected work nor a settings window");
        owner->deviceOnly = TRUE;
        check(cx_ordinary_source_base(shared.adapterBaseUrl, owner->base, ARRAYSIZE(owner->base)), "guide source normalized");
        lstrcpyW(owner->device, readyTestDevice);
        lstrcpyW(owner->logicalDevice, readyTestLogical); lstrcpyW(owner->proof, readyTestProof);
        lstrcpyA(owner->version, "v1.0"); lstrcpyA(owner->hash, CX_AUTO_DIAGNOSTIC_HASH); lstrcpyA(owner->epoch, "1");
        home_buttons(state, TRUE);
        check(ordinary_text_prefix(window, HOME_PHASE, L"未设令牌") && IsWindowEnabled(GetDlgItem(window, HOME_EDGE))
            && IsWindowEnabled(GetDlgItem(window, HOME_SETTINGS)) && !IsWindowEnabled(GetDlgItem(window, HOME_CACHE)),
            "a verified signature without a token allows sessions and preferences but keeps the answer cache disabled");
        SendDlgItemMessageW(window, HOME_GUIDE, BM_CLICK, 0, 0);
        guide = state->guide;
        check(guide && state->guideStep == 2 && IsWindowEnabled(GetDlgItem(guide, HOME_GUIDE_INPUT))
            && (GetWindowLongW(GetDlgItem(guide, HOME_GUIDE_INPUT), GWL_STYLE) & ES_PASSWORD)
            && !IsWindowEnabled(GetDlgItem(guide, HOME_GUIDE_TOKEN)),
            "a signed device reopens at token setup without signing again");
        SendMessageW(guide, WM_COMMAND, MAKEWPARAM(HOME_GUIDE_WEBSITE, BN_CLICKED), 0);
        check(!guideSiteCalls, "a bare guide command cannot launch a URL");
        SendDlgItemMessageW(guide, HOME_GUIDE_WEBSITE, BM_CLICK, 0, 0);
        check(guideSiteCalls == 1 && guideSiteOwner == guide
            && cx_ordinary_home_page(shared.adapterBaseUrl, expectedSite, ARRAYSIZE(expectedSite))
            && !lstrcmpW(guideSiteUrl, expectedSite)
            && !state->worker && networkCalls == requests && browserStarts == opened,
            "guide opens only the saved home through the shared system URL action");
        SetDlgItemTextW(guide, HOME_GUIDE_INPUT, L"invalid");
        SendMessageW(guide, WM_COMMAND, MAKEWPARAM(HOME_GUIDE_WEBSITE, BN_CLICKED),
            (LPARAM)GetDlgItem(guide, HOME_GUIDE_WEBSITE));
        check(guideSiteCalls == 1 && IsWindowEnabled(GetDlgItem(guide, HOME_GUIDE_TOKEN))
            && !IsWindowEnabled(GetDlgItem(guide, HOME_GUIDE_NEXT))
            && !IsWindowEnabled(GetDlgItem(guide, HOME_GUIDE_WEBSITE)),
            "a token draft cannot be skipped or forwarded to the website");
        SendDlgItemMessageW(guide, HOME_GUIDE_TOKEN, BM_CLICK, 0, 0);
        check(state->guideError && !state->worker && !shared.apiKey[0] && networkCalls == requests
            && state->guideStep == 2, "bad token stays editable without a request or registration");
        SendDlgItemMessageW(guide, HOME_GUIDE_BACK, BM_CLICK, 0, 0);
        check(state->guideStep == 1 && !GetWindowTextLengthW(GetDlgItem(guide, HOME_GUIDE_INPUT))
            && !SendDlgItemMessageW(guide, HOME_GUIDE_INPUT, EM_CANUNDO, 0, 0),
            "Back discards the pending token including its undo buffer");
        SendDlgItemMessageW(guide, HOME_GUIDE_NEXT, BM_CLICK, 0, 0);
        SendDlgItemMessageW(guide, HOME_GUIDE_NEXT, BM_CLICK, 0, 0);
        check(state->guideStep == 3 && IsWindowEnabled(GetDlgItem(guide, HOME_GUIDE_THINKING))
            && IsDlgButtonChecked(guide, HOME_GUIDE_THINKING) == BST_UNCHECKED,
            "thinking starts off and remains an explicit local choice");
        SendDlgItemMessageW(guide, HOME_GUIDE_THINKING, BM_CLICK, 0, 0);
        SendDlgItemMessageW(guide, HOME_GUIDE_BACK, BM_CLICK, 0, 0);
        SendDlgItemMessageW(guide, HOME_GUIDE_NEXT, BM_CLICK, 0, 0);
        check(IsDlgButtonChecked(guide, HOME_GUIDE_THINKING) == BST_CHECKED,
            "stepping back preserves an unsaved choice");
        SendMessageW(guide, WM_CLOSE, 0, 0);
        check(!state->guide && !lstrcmpW(shared.settingsJson,L"{}"), "closing the guide discards unsaved preferences");
        SendDlgItemMessageW(window, HOME_GUIDE, BM_CLICK, 0, 0);
        guide = state->guide;
        SendDlgItemMessageW(guide, HOME_GUIDE_NEXT, BM_CLICK, 0, 0);
        SendDlgItemMessageW(guide, HOME_GUIDE_THINKING, BM_CLICK, 0, 0);
        SendDlgItemMessageW(guide, HOME_GUIDE_NEXT, BM_CLICK, 0, 0);
        check(!state->guide && script_text_contains(shared.settingsJson,L"\"cx.new.study.deepThinking\":true")
            && script_text_contains(shared.settingsJson,L"\"cx.new.study.enableLocalQuestionCache\":true")
            && !shared.apiKey[0] && !state->worker && networkCalls == requests,
            "Finish stores only session preferences and does not grant access or connect");
        check(GetFocus() == GetDlgItem(window, HOME_EDGE)
            && ordinary_revealed(window, HOME_EDGE, client, "session-action-visible-after-finish"),
            "finishing without a token returns to the visible new-session action");
        lstrcpyW(shared.settingsJson, L"{}");
        InterlockedExchange(&state->agreementWithdrawalHold, 1);
        home_buttons(state, TRUE);
        check(ordinary_text_prefix(window, HOME_PHASE, L"本机已停用"),
            "a local stop with an outstanding receipt must not be presented as a confirmed withdrawal");
        owner->epoch[0] = 0;
        home_buttons(state, TRUE);
        check(ordinary_text_prefix(window, HOME_PHASE, L"已撤回"),
            "the home distinguishes a confirmed withdrawal from a local stop");
        lstrcpyA(owner->epoch, "1");
        check(!IsWindowEnabled(GetDlgItem(window, HOME_SETTINGS)) && !IsWindowEnabled(GetDlgItem(window, HOME_EDGE)),
            "withdrawal freezes previously authorized controls");
        InterlockedExchange(&state->agreementWithdrawalHold, 0);
        home_buttons(state, TRUE);
    }
    test_title_expansion(window);
    SendMessageW(window, WM_VSCROLL, SB_TOP, 0);
    ordinary_check_controls("home-control", window, ids, ARRAYSIZE(ids));
    {
        WCHAR caption[32];
        GetDlgItemTextW(window, HOME_CLOSE_ALL, caption, ARRAYSIZE(caption));
        check(!lstrcmpW(caption, L"关闭全部") && !IsWindowEnabled(GetDlgItem(window, HOME_CLOSE_ALL)),
            "ordinary home shows a disabled close-all action with an empty session list");
    }
    ordinary_list_view_tests(window);
    {
        static const int actions[] = { HOME_EDGE, HOME_SEPARATE, HOME_CLOSE_SESSION, HOME_CLOSE_ALL };
        RECT saved, buttons[4];
        DWORD i;
        BOOL fits = TRUE, apart = TRUE, packed = TRUE;
        GetClientRect(window, &saved);
        ordinary_resize(window, home_px(800), home_px(534));
        for (i = 0; i < ARRAYSIZE(actions); ++i) {
            buttons[i] = ordinary_relative_rect(window, GetDlgItem(window, actions[i]));
            fits = fits && ordinary_button_text_fits(GetDlgItem(window, actions[i]));
        }
        check(fits && buttons[0].bottom < buttons[2].top && buttons[0].left == buttons[2].left
            && buttons[1].left == buttons[3].left && buttons[0].right < buttons[1].left
            && buttons[2].right < buttons[3].left,
            "default desktop width lays out all four session actions in two aligned rows without overlap");
        ordinary_resize(window, home_px(930), home_px(600));
        fits = TRUE;
        for (i = 0; i < ARRAYSIZE(actions); ++i) {
            buttons[i] = ordinary_relative_rect(window, GetDlgItem(window, actions[i]));
            fits = fits && ordinary_button_text_fits(GetDlgItem(window, actions[i]));
            if (i) {
                packed = packed && buttons[i].top == buttons[0].top;
                apart = apart && buttons[i - 1].right < buttons[i].left;
            }
        }
        check(fits && packed && apart,
            "wide desktop width lays out all four session actions in one row without overlap");
        ordinary_resize(window, saved.right, saved.bottom);
    }
    check(!GetDlgItem(window, HOME_SCRIPT_URL) && !GetDlgItem(window, HOME_SCRIPT_CHECK)
        && !GetDlgItem(window, 1421),
        "ordinary menu retains its exam entry without exposing script input or diagnostic controls");
    SendMessageW(window, WM_VSCROLL, SB_BOTTOM, 0);
    check(ordinary_revealed(window, HOME_EXIT, client, "home-exit-revealed"), "ordinary Exit is vertically reachable");
    check(ordinary_revealed(window, HOME_SETTINGS, client, "home-settings-revealed"), "ordinary Settings is vertically reachable");
    if (SetTimer(NULL, 0, 20, ordinary_settings_tick))
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(HOME_SETTINGS, BN_CLICKED), 0);
    check(IsWindowEnabled(window) && ordinary_settings_count == 1, "settings cancel returned to the same ordinary home");
    home_copy(shared.settingsJson, CX_HOME_SETTINGS_CAP, L"{\"common.settings.windows-panel-theme\":\"green\"}");
    {
        WCHAR original[CX_HOME_ADAPTER_URL_CAP];
        home_copy(original, ARRAYSIZE(original), shared.adapterBaseUrl);
        home_copy(shared.apiKey, ARRAYSIZE(shared.apiKey), L"tk_local_only");
        home_copy(state->admittedOwner.key, ARRAYSIZE(state->admittedOwner.key), shared.apiKey);
        state->deviceInitialized = TRUE;
        deleteTokenFixture = TRUE;
        SendDlgItemMessageW(window, HOME_ACCOUNT, BM_CLICK, 0, 0);
        deleteTokenFixture = FALSE;
        check(!shared.apiKey[0] && !state->deviceInitialized && !state->admittedOwner.key[0]
            && !lstrcmpW(original, shared.adapterBaseUrl) && !state->worker && !publicRequests,
            "removing a token leaves the service address intact and clears the current grant");
    }
    home_copy(shared.apiKey, ARRAYSIZE(shared.apiKey), L"tk_prior_source");
    home_copy(state->admittedOwner.base, ARRAYSIZE(state->admittedOwner.base), L"https://tiku.zelly.cn");
    home_copy(state->admittedOwner.key, ARRAYSIZE(state->admittedOwner.key), shared.apiKey);
    state->deviceInitialized = TRUE;
    if (SetTimer(NULL, 0, 20, ordinary_override_tick))
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(HOME_SETTINGS, BN_CLICKED), 0);
    else check(FALSE, "settings fixture schedules explicit theme test");
    check(!lstrcmpW(shared.apiKey, L"tk_prior_source") && state->deviceInitialized
        && !state->worker && !publicRequests, "saving preferences leaves the active authority untouched");
    changeAddressFixture = TRUE;
    SendDlgItemMessageW(window, HOME_ACCOUNT, BM_CLICK, 0, 0);
    changeAddressFixture = FALSE;
    check(!lstrcmpW(shared.adapterBaseUrl, L"http://127.0.0.1:18060") && !shared.apiKey[0]
        && !state->deviceInitialized && !state->admittedOwner.key[0] && !state->worker && !publicRequests,
        "changing only the address clears the previous grant and does not contact the provider");
    check(!home_signed_here(state) && !IsWindowEnabled(GetDlgItem(window, HOME_SETTINGS)),
        "an old agreement does not authorize the new service");
    {
        HWND review = GetDlgItem(window, HOME_AGREEMENT_REVIEW), reader = NULL;
        DWORD start = GetTickCount(); BOOL seen = FALSE;
        WCHAR label[48];
        GetWindowTextW(review, label, ARRAYSIZE(label));
        check(review && IsWindowEnabled(review) && !lstrcmpW(label, L"查看用户协议"),
            "the device agreement is available without a token");
        deviceAgreementFixture = TRUE;
        SendMessageW(review, BM_CLICK, 0, 0);
        while (state->worker && GetTickCount() - start < 7000) {
            clear_messages();
            if (!seen && (reader = owned_window(HA_READER)) && IsWindowVisible(reader)) {
                WCHAR body[40];
                GetDlgItemTextW(reader, HA_BODY, body, ARRAYSIZE(body));
                seen = GetDlgItem(reader, HA_ACCEPT) && !IsWindowEnabled(GetDlgItem(reader, HA_ACCEPT))
                    && !lstrcmpW(body, L"Current agreement");
                PostMessageW(reader, WM_CLOSE, 0, 0);
            }
            MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
        }
        deviceAgreementFixture = FALSE;
        check(seen && deviceAgreementRequests == 3 && !publicRequests && !state->worker && !state->operationOK
            && !state->deviceInitialized && !state->admittedOwner.key[0] && state->agreementMemory
            && !state->agreementOwner.deviceOnly && ordinary_text_prefix(window, HOME_STATUS, L"用户协议未签署"),
            "closing the keyless device reader gives a clear unsigned notice and grants no business access");
        if (state->worker) ExitProcess(6);
    }
    SendMessageW(window, WM_VSCROLL, SB_TOP, 0);
    check(ordinary_revealed(window, HOME_STATUS, client, "home-status-revealed"), "ordinary operation status remains visible at top");
    mockCachePackage = TRUE;
    check(!IsWindowEnabled(GetDlgItem(window, HOME_UPDATE)), "unverified ordinary host disables manual updates");
    SendMessageW(window, WM_COMMAND, MAKEWPARAM(HOME_UPDATE, BN_CLICKED), 0);
    check(!state->worker, "an unverified update command cannot bypass the disabled control");
    mock_authorized_update(state);
    state->heartbeatAt = GetTickCount();
    home_buttons(state, TRUE);
    /* The guide and settings interactions are not part of the worker's timeout. */
    ordinary_start_tick = GetTickCount();
    if (SetTimer(NULL, 0, 20, ordinary_update_tick)) {
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(HOME_UPDATE, BN_CLICKED), 0);
        check(ordinary_text_prefix(window, HOME_STATUS, L"正在检查扩展更新")
            && !IsWindowEnabled(GetDlgItem(window, HOME_UPDATE)) && IsWindowEnabled(GetDlgItem(window, HOME_EXIT)),
            "extension check is visibly busy without disabling Exit");
    } else {
        check(FALSE, "ordinary fixture schedules the owned extension check");
        SendMessageW(window, WM_CLOSE, 0, 0);
    }
}

static void ready_provenance_tests(void) {
    HOME_NATIVE_READY queue[] = {
        {L"old lifecycle", L"1.0", {10, 0}, 11, 7},
        {L"first current", L"1.0", {20, 0}, 12, 7},
        {L"different local scope", L"1.0", {30, 0}, 12, 6},
        {L"second current", L"1.0", {40, 0}, 12, 7},
    };
    DWORD count;
    check(!home_ready_is_current(&queue[0], 12, 7) &&
        home_ready_is_current(&queue[1], 12, 7) &&
        !home_ready_is_current(&queue[2], 12, 7),
        "ordinary ready records require matching local epoch and scope");
    count = home_ready_compact(queue, ARRAYSIZE(queue), 12, 7);
    check(count == 2 && !lstrcmpW(queue[0].instance, L"first current") &&
        !lstrcmpW(queue[1].instance, L"second current") &&
        queue[0].observed.dwLowDateTime == 20 && queue[1].observed.dwLowDateTime == 40 &&
        !queue[2].instance[0] && !queue[3].instance[0],
        "drop stale ready records without discarding or retiming current FIFO items");
    check(!home_ready_is_current(&queue[0], 13, 7) && !home_ready_is_current(&queue[1], 12, 8),
        "a ready record taken by the worker is not current after a local generation change");
    check(home_ready_compact(queue, count, 13, 8) == 0 &&
        !queue[0].instance[0] && !queue[1].instance[0],
        "an all-stale local queue contains no ready observations to dispatch");
}

void HomeReadyProvenanceTestMain(void) {
    ready_provenance_tests();
    output(failures ? "ORDINARY READY PROVENANCE FAIL\n" : "ORDINARY READY PROVENANCE PASS\n");
    ExitProcess(failures ? 1 : 0);
}

static BOOL same_ready_fixture(const HOME_NATIVE_READY *actual, const HOME_NATIVE_READY *expected) {
    return !lstrcmpW(actual->instance, expected->instance) && !lstrcmpW(actual->version, expected->version)
        && !CompareFileTime(&actual->observed, &expected->observed)
        && actual->epoch == expected->epoch && actual->scope == expected->scope;
}

static void ready_thread_retry_tests(void) {
    static const HOME_NATIVE_READY current[] = {
        {L"first owned ready", L"1.2.3", {0x01234567u, 0x01dc1111u}, 12, 7},
        {L"second owned ready", L"1.2.4", {0x89abcdefu, 0x01dc2222u}, 12, 7},
    };
    HOME_STATE *state = make_home();
    DWORD browserBefore = browserStarts, networkBefore = networkCalls;
    test_attach_admitted_device(state);
    /* An incomplete synthetic proof keeps the real worker off the network;
       this fixture verifies only job scheduling and the local ready FIFO. */
    state->diagnosticEpoch = 12; state->diagnosticScope = 7;
    state->diagnosticReady[0] = current[0]; state->diagnosticReady[0].epoch = 11;
    state->diagnosticReady[1] = current[0]; state->diagnosticReady[2] = current[1];
    state->diagnosticReadyCount = 3;
    readyThreadFixture = state; failReadyThread = TRUE;
    readyThreadFailures = readyThreadStarts = 0;
    ZeroMemory(readyThreadSnapshots, sizeof(readyThreadSnapshots));

    home_device_kick(state, HOME_DEVICE_RECEIPTS, 0);
    check(readyThreadFailures == 1 && readyThreadStarts == 0 && !state->deviceWorker && !state->devicePending
        && state->diagnosticReadyCount == 2 && same_ready_fixture(&state->diagnosticReady[0], &current[0])
        && same_ready_fixture(&state->diagnosticReady[1], &current[1]),
        "failed device thread creation leaves the same two current ready events in FIFO order");

    /* Drive the existing ordinary heartbeat fallback without waiting a minute. */
    state->heartbeatAt = GetTickCount() - HOME_HEARTBEAT_MS - 1;
    home_poll_sessions(state);
    drain_device(state);
    check(readyThreadStarts == 2 && !state->deviceWorker && !state->devicePending && !state->diagnosticReadyCount
        && same_ready_fixture(&readyThreadSnapshots[0], &current[0])
        && same_ready_fixture(&readyThreadSnapshots[1], &current[1]),
        "successful heartbeat scheduling hands the original timestamps and provenance to real workers in FIFO order");
    check(browserStarts == browserBefore && networkCalls == networkBefore,
        "ready retry fixture started no browser and used no network");
    readyThreadFixture = NULL;
    home_device_wait(state);
    if (state->deviceWorker) ExitProcess(7);
    if (state->deviceJob) {
        SecureZeroMemory(state->deviceJob, sizeof(*state->deviceJob));
        HeapFree(GetProcessHeap(), 0, state->deviceJob);
        state->deviceJob = NULL;
    }
    free_home(state);
}

void HomeReadyScheduleTestMain(void) {
    cx_options_init(&testOptions); cx_home_config_init(&shared);
    testOptions.noDiskWrite = testOptions.noDiskWriteSet = TRUE;
    home_instance = GetModuleHandleW(NULL); home_default_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    if (!home_register_class()) ExitProcess(4);
    ready_thread_retry_tests();
    output(failures ? "ORDINARY READY THREAD RETRY FAIL\n" : "ORDINARY READY THREAD RETRY PASS\n");
    ExitProcess(failures ? 1 : 0);
}

static void ready_fixture_seed(HOME_STATE *state, FILETIME observed) {
    HOME_NATIVE_READY *ready = &state->diagnosticReady[0];
    test_attach_admitted_device(state);
    state->ordinaryLayout = TRUE;
    state->diagnosticEpoch = 12; state->diagnosticScope = 7;
    lstrcpyW(state->admittedOwner.device, readyTestDevice);
    lstrcpyW(state->deviceId, readyTestDevice);
    lstrcpyW(state->admittedOwner.logicalDevice, readyTestLogical);
    lstrcpyW(state->admittedOwner.proof, readyTestProof);
    lstrcpyA(state->admittedOwner.version, "v1.0");
    lstrcpyA(state->admittedOwner.hash, readyTestHash);
    lstrcpyA(state->admittedOwner.epoch, "4");
    lstrcpyW(ready->instance, L"33333333-3333-4333-8333-333333333333");
    lstrcpyW(ready->version, L"1.2.3");
    ready->observed = observed; ready->epoch = 12; ready->scope = 7;
    state->diagnosticReadyCount = 1;
    readyDecisionFixture = state; readyTestDecision = READY_TEST_UNKNOWN;
    readyTestPosts = readyTestUnexpected = 0; readyTestPacket[0] = 0; readyTestChangeScope = FALSE;
}

static HOME_STATE *ready_unknown_fixture(FILETIME observed) {
    HOME_STATE *state = make_home();
    ready_fixture_seed(state, observed);
    return state;
}

static void ready_fixture_heartbeat(HOME_STATE *state) {
    state->heartbeatAt = GetTickCount() - HOME_HEARTBEAT_MS - 1;
    home_poll_sessions(state);
    drain_device(state);
}

static void ready_unknown_close(HOME_STATE *state) {
    home_device_wait(state);
    if (state->deviceWorker) ExitProcess(7);
    readyDecisionFixture = NULL;
    if (state->deviceJob) {
        SecureZeroMemory(state->deviceJob, sizeof(*state->deviceJob));
        HeapFree(GetProcessHeap(), 0, state->deviceJob);
        state->deviceJob = NULL;
    }
    free_home(state);
}

static void ready_owner_unknown_tests(void) {
    HOME_STATE *state;
    HOME_NATIVE_READY original;
    CX_OR_LOCATION storage;
    CX_OR_FIELDS fields;
    FILETIME observed;
    SYSTEMTIME utc;
    ULONGLONG at;
    WCHAR path[MAX_PATH + 1], temp[MAX_PATH + 1], before[ARRAYSIZE(testOptions.dataDir)];
    DWORD i, browserBefore = browserStarts, networkBefore = networkCalls;
    if (!GetTempPathW(ARRAYSIZE(temp), temp) || !GetTempFileNameW(temp, L"cxr", 0, path)
        || !DeleteFileW(path) || !CreateDirectoryW(path, NULL)) ExitProcess(7);
    home_copy(before, ARRAYSIZE(before), testOptions.dataDir);
    home_copy(testOptions.dataDir, ARRAYSIZE(testOptions.dataDir), path);
    if (!cx_or_locate(path, &storage, TRUE)) ExitProcess(7);
    GetSystemTime(&utc);
    if (!SystemTimeToFileTime(&utc, &observed)) ExitProcess(7);
    state = ready_unknown_fixture(observed);
    original = state->diagnosticReady[0];
    readyThreadFixture = state; readyThreadStarts = 0; failReadyThread = FALSE;
    ZeroMemory(readyThreadSnapshots, sizeof(readyThreadSnapshots));
    home_device_kick(state, HOME_DEVICE_RECEIPTS, 0);
    /* Coalesce this tick while the first worker is still pending for the UI,
       so settling UNKNOWN cannot count it as a later retry opportunity. */
    ready_fixture_heartbeat(state);
    readyThreadFixture = NULL;
    check(readyThreadStarts == 2 && same_ready_fixture(&readyThreadSnapshots[0], &original)
        && !readyThreadSnapshots[1].instance[0], "a heartbeat queued before UNKNOWN settled does not dispatch the original again");
    check(!readyTestPosts && !readyTestUnexpected && cx_or_absent(storage.path) && state->diagnosticReadyCount == 1
        && same_ready_fixture(&state->diagnosticReady[0], &original),
        "unknown owner before the pump retains the original ready without a spool or a POST");
    readyTestDecision = READY_TEST_CURRENT;
    home_device_kick(state, HOME_DEVICE_RECEIPTS, 0);
    drain_device(state);
    check(!readyTestPosts && cx_or_absent(storage.path) && state->diagnosticReadyCount == 1,
        "an immediate non-heartbeat diagnostic job does not replay a deferred ready");
    ready_fixture_heartbeat(state);
    check(readyTestPosts == 1 && !state->diagnosticReadyCount && !cx_or_absent(storage.path)
        && cx_or_packet_decode(readyTestPacket, "11111111-1111-4111-8111-111111111111", &fields, &at)
        && at == cx_or_ticks(&observed),
        "heartbeat rechecks owner and policy, then spools the original ready time once even if the POST response is lost");
    readyTestDecision = READY_TEST_UNKNOWN;
    ready_fixture_heartbeat(state);
    check(readyTestPosts == 1 && !state->diagnosticReadyCount && !cx_or_absent(storage.path),
        "unknown owner after a durable append neither sends nor requeues a native ready");
    readyTestDecision = READY_TEST_DENIED;
    ready_fixture_heartbeat(state);
    check(readyTestPosts == 1 && !readyTestUnexpected && !state->diagnosticReadyCount && cx_or_absent(storage.path),
        "an explicit denial still clears pending durable work without posting it");
    ready_unknown_close(state);

    GetSystemTime(&utc);
    if (!SystemTimeToFileTime(&utc, &observed)) ExitProcess(7);
    state = ready_unknown_fixture(observed);
    original = state->diagnosticReady[0];
    readyTestDecision = READY_TEST_CURRENT;
    readyPolicyUnavailable = TRUE;
    home_device_kick(state, HOME_DEVICE_RECEIPTS, 0);
    drain_device(state);
    check(!readyTestPosts && !readyTestUnexpected && cx_or_absent(storage.path) && state->diagnosticReadyCount == 1
        && same_ready_fixture(&state->diagnosticReady[0], &original),
        "unavailable receipt policy does not write or send, and retains the original ready in memory");
    readyPolicyUnavailable = FALSE;
    ready_fixture_heartbeat(state);
    check(readyTestPosts == 1 && !readyTestUnexpected && !state->diagnosticReadyCount
        && cx_or_packet_decode(readyTestPacket, "11111111-1111-4111-8111-111111111111", &fields, &at)
        && at == cx_or_ticks(&observed),
        "next authorized heartbeat submits the original ready after the receipt policy returns");
    ready_unknown_close(state);
    if (!cx_ordinary_receipts_discard(path)) ExitProcess(7);

    {
        const char *legacyHash = readyTestHash;
        HOME_NATIVE_SCOPE *native;
        HOME_SESSION_SLOT slot = {0};
        if (!cx_ordinary_receipts_set_local_enabled(path, FALSE)) ExitProcess(7);
        readyTestHash = CX_AUTO_DIAGNOSTIC_HASH;
        GetSystemTime(&utc);
        if (!SystemTimeToFileTime(&utc, &observed)) ExitProcess(7);
        state = ready_unknown_fixture(observed);
        native = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*native));
        if (!native) ExitProcess(7);
        native->owner = state->admittedOwner;
        slot.native = native;
        lstrcpyW(slot.instance,state->diagnosticReady[0].instance);
        lstrcpyW(slot.version,state->diagnosticReady[0].version);
        state->diagnosticReadyCount = 0;
        state->pendingReadyAt = observed;
        lstrcpyA(state->admittedOwner.version, "v1.other");
        check(!home_receipts_enabled(state, &state->admittedOwner), "the digest cannot replace an unrelated agreement");
        lstrcpyA(state->admittedOwner.version, "v1.0");
        lstrcpyW(state->admittedOwner.base, L"http://203.0.113.4:8060");
        native->owner = state->admittedOwner;
        home_device_kick(state, HOME_DEVICE_INSPECT | HOME_DEVICE_RECEIPTS, 0);
        check(!home_ready_enqueue(state, &slot) && !home_ready_retry_enabled(state)
            && !state->diagnosticReadyCount && !state->devicePending && !state->deviceOperation,
            "a public HTTP service cannot inspect, enqueue or send diagnostics");
        lstrcpyW(state->admittedOwner.base, L"http://127.0.0.1:8060");
        check(home_receipts_enabled(state, &state->admittedOwner), "local signed diagnostics may use HTTP");
        lstrcpyW(state->admittedOwner.base, L"https://fixture.invalid");
        native->owner = state->admittedOwner;
        check(home_ready_enqueue(state, &slot) && state->diagnosticReadyCount == 1,
            "a signed mandatory notice permits enqueue despite an earlier local opt-out");
        readyTestDecision = READY_TEST_CURRENT;
        readyPolicyUnavailable = TRUE;
        home_device_kick(state, HOME_DEVICE_RECEIPTS, 0);
        drain_device(state);
        check(!readyTestPosts && state->diagnosticReadyCount == 1, "new notice still requires an enabled server policy");
        readyPolicyUnavailable = FALSE;
        ready_fixture_heartbeat(state);
        check(readyTestPosts == 1 && !readyTestUnexpected && !state->diagnosticReadyCount
            && !cx_ordinary_receipts_local_enabled(path), "mandatory retry posts without rewriting a legacy preference");
        InterlockedExchange(&state->agreementWithdrawalHold, 1);
        check(!home_ready_enqueue(state, &slot) && !home_ready_retry_enabled(state),
            "withdrawal stops new and retried observations even with a previously signed notice");
        HeapFree(GetProcessHeap(), 0, native);
        ready_unknown_close(state);
        readyTestHash = legacyHash;
        if (!cx_ordinary_receipts_set_local_enabled(path, TRUE)) ExitProcess(7);
    }
    for (i = 0; i < 4; ++i) {
        ULARGE_INTEGER ticks;
        GetSystemTimeAsFileTime(&observed);
        if (i == 0) {
            ticks.LowPart = observed.dwLowDateTime; ticks.HighPart = observed.dwHighDateTime;
            ticks.QuadPart -= CX_OR_DAY;
            observed.dwLowDateTime = ticks.LowPart; observed.dwHighDateTime = ticks.HighPart;
        }
        state = ready_unknown_fixture(observed);
        home_device_kick(state, HOME_DEVICE_RECEIPTS, 0);
        drain_device(state);
        check(state->diagnosticReadyCount == (i == 0 ? 0u : 1u), "deferred retention respects the original ready time and TTL");
        if (i == 1) InterlockedIncrement(&state->diagnosticScope);
        if (i == 2 && !cx_ordinary_receipts_set_local_enabled(path, FALSE)) ExitProcess(7);
        if (i == 3) readyTestChangeScope = TRUE;
        readyTestDecision = READY_TEST_CURRENT;
        ready_fixture_heartbeat(state);
        check(!readyTestPosts && !readyTestUnexpected && !state->diagnosticReadyCount && cx_or_absent(storage.path),
            "expired, replaced, disabled or in-flight outdated ready never reaches disk or POST");
        if (i == 2) check(!state->diagnosticReady[0].instance[2] && !state->diagnosticReady[0].version[0]
            && !state->diagnosticReady[0].epoch && !state->diagnosticReady[0].observed.dwHighDateTime,
            "disabled reporting clears the whole deferred event from the dynamic queue");
        ready_unknown_close(state);
        if (i == 2 && !cx_ordinary_receipts_set_local_enabled(path, TRUE)) ExitProcess(7);
    }
    check(cx_ordinary_receipts_discard(path) && RemoveDirectoryW(storage.root) && RemoveDirectoryW(path), "owned temporary outbox directory cleaned");
    check(browserStarts == browserBefore && networkCalls == networkBefore,
        "diagnostic retry fixtures never start a browser or fetch an extension");
    home_copy(testOptions.dataDir, ARRAYSIZE(testOptions.dataDir), before);
}

static void home_network_gate_tests(void) {
    HOME_STATE *state = make_home();
    DWORD quotaBefore = quotaCalls, reportBefore = reportCalls, fetchBefore = cachedFetches;
    DWORD operations = HOME_DEVICE_FETCH | HOME_DEVICE_REPORT | HOME_DEVICE_RECEIPTS;
    state->ordinaryLayout = TRUE;
    home_device_kick(state, operations, 3);
    SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_UPDATE, BN_CLICKED), 0);
    check(!state->deviceWorker && !state->worker && cachedFetches == fetchBefore,
        "unsigned home rejects status, diagnostics and update even when commands bypass disabled controls");
    mock_authorized_update(state);
    readyTestDecision = READY_TEST_DENIED;
    home_device_kick(state, operations, 3);
    drain_device(state);
    check(quotaCalls == quotaBefore && reportCalls == reportBefore,
        "a provider denial precedes quota fetch and session report on an admitted device");
    readyTestDecision = READY_TEST_CURRENT;
    home_device_kick(state, HOME_DEVICE_FETCH | HOME_DEVICE_REPORT, 2);
    drain_device(state);
    check(quotaCalls == quotaBefore + 1 && reportCalls == reportBefore + 1,
        "current provider consent allows the admitted account to fetch quota and report counts");
    InterlockedExchange(&state->agreementWithdrawalHold, 1);
    home_device_kick(state, operations, 3);
    SendMessageW(state->window, WM_COMMAND, MAKEWPARAM(HOME_UPDATE, BN_CLICKED), 0);
    state->heartbeatAt = 0;
    home_poll_sessions(state);
    check(!state->deviceWorker && !state->worker && !state->deviceOperation && !home_device_flush_exit(state)
        && quotaCalls == quotaBefore + 1 && reportCalls == reportBefore + 1 && cachedFetches == fetchBefore,
        "withdrawal suppresses the heartbeat, new updates and shutdown report");
    ready_unknown_close(state);
}

void HomeReadyUnknownTestMain(void) {
    cx_options_init(&testOptions); cx_home_config_init(&shared);
    testOptions.noDiskWrite = testOptions.noDiskWriteSet = TRUE;
    home_instance = GetModuleHandleW(NULL); home_default_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    if (!home_register_class()) ExitProcess(4);
    ready_owner_unknown_tests();
    home_network_gate_tests();
    output(failures ? "ORDINARY READY UNKNOWN FAIL\n" : "ORDINARY READY UNKNOWN PASS\n");
    ExitProcess(failures ? 1 : 0);
}

void HomeExamDiagnosticTestMain(void) {
    HOME_STATE *state;
    WCHAR error[256] = {0};
    static const char settings[] =
        "\"common.settings.tiku-adapter.baseurl\":\"https://activation.example.invalid/\","
        "\"common.settings.tiku-adapter.script-activation-token\":\"fixture-once\","
        "\"common.settings.tiku-adapter.script-session-url\":\"https://activation.example.invalid/api/script-command/fixture/activate\"";
    cx_options_init(&testOptions); cx_home_config_init(&shared);
    home_instance = GetModuleHandleW(NULL); home_default_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    if (!home_register_class()) ExitProcess(4);
    state = make_home();
    home_show_exam(state);
    check(!GetDlgItem(state->window,1427) && !scriptWorkItems, "no separate exam diagnostic opt-in or unapproved upload");
    home_report_script_ready(&shared.verifiedExam);
    check(!scriptWorkItems, "a missing grant never starts a diagnostic");
    resolveMode = 3;
    check(!cx_home_config_resolve_script(&shared, L"https://fixture.invalid/launch", error, ARRAYSIZE(error))
        && !scriptWorkItems, "a rejected resolution cannot check policy or produce a ready event");
    resolveMode = 0;
    check(cx_home_config_resolve_script(&shared, L"https://fixture.invalid/launch", error, ARRAYSIZE(error))
        && scriptWorkItems == 1 && scriptPolicyChecks == 1,
        "authorized resolution checks policy once even when diagnostics are disabled");
    home_show_main(state); home_show_exam(state);
    check(!GetDlgItem(state->window,1427) && scriptWorkItems == 1,
        "reopening the exam view does not replay the event");
    cx_script_lease_stop();
    home_report_script_ready(&shared.verifiedExam);
    check(scriptWorkItems == 1, "an ended lease is not eligible");
    cx_home_config_clear(&shared); cx_home_config_init(&shared);
    testOptions.silentScenario = TRUE; testOptions.quiet = TRUE;
    lstrcpyA(testOptions.sharedSettingsJson,settings);
    testOptions.sharedSettingsLength = lstrlenA(settings); testOptions.sharedSettingsSet = TRUE;
    activationStatus = 200;
    activationReply = "{\"token\":\"sr_fixture_verified_session_0123456789\",\"expiresAt\":\"2099-01-01T00:00:00Z\",\"heartbeatUrl\":\"/heartbeat\"}";
    check(cx_home_config_apply_options(&shared, &testOptions, error, ARRAYSIZE(error))
        && scriptWorkItems == 2 && scriptPolicyChecks == 2, "silent activation uses the same automatic policy check");
    cx_script_lease_stop();
    heldScriptWork = TRUE;
    check(cx_home_config_apply_options(&shared, &testOptions, error, ARRAYSIZE(error))
        && scriptTask && scriptWorkItems == 3, "ready event scheduled only after a verified activation");
    cx_script_lease_cancel();
    if (scriptTask) scriptTask(scriptArgument);
    check(scriptPolicyChecks == 2, "lease cancellation before dispatch stops the worker");
    cx_script_lease_stop();
    free_home(state);
    output(failures ? "FIRST-PARTY EXAM ENTRY FAIL\n" : "FIRST-PARTY EXAM ENTRY PASS\n");
    ExitProcess(failures ? 1 : 0);
}

/* Dedicated opt-in exit probe: never run from the default owned fixture suite. */
static HANDLE exitDiagHomeReturned;
static volatile LONG exitDiagRescued;
static BOOL exitDiagStarted;
static DWORD exitDiagCloseTick, exitDiagBeforeLen;
static CX_OR_LOCATION exitDiagLocation;
static char exitDiagBefore[1024], exitDiagAfter[1024];

static DWORD exit_diag_snapshot(char *buffer, DWORD cap) {
    DWORD count = 0;
    HANDLE file = CreateFileW(exitDiagLocation.path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    if (!ReadFile(file, buffer, cap, &count, NULL) || count == cap) count = 0;
    CloseHandle(file);
    return count;
}

static BOOL exit_diag_saved_wire(const char *disk, DWORD bytes, char wire[CX_OR_PACKET_CAP]) {
    DWORD at = 0, start;
    while (at < bytes && disk[at] != '\n') ++at;
    if (at == bytes) return FALSE;
    start = ++at;
    while (at < bytes && disk[at] != '\n') ++at;
    if (at == start || at + 1 != bytes || at - start >= CX_OR_PACKET_CAP) return FALSE;
    CopyMemory(wire, disk + start, at - start);
    wire[at - start] = 0;
    return lstrlenA(wire) == (int)(at - start);
}

static void exit_diag_cold_child(const WCHAR *path) {
    WCHAR temp[MAX_PATH], generation[82];
    DWORD n = GetTempPathW(ARRAYSIZE(temp), temp), length;
    const WCHAR *leaf;
    BOOL drained;
    if (!n || n >= ARRAYSIZE(temp) || lstrlenW(path) <= (int)n + 3 ||
        CompareStringOrdinal(temp, n, path, n, TRUE) != CSTR_EQUAL) ExitProcess(7);
    leaf = path + n;
    if (CompareStringOrdinal(leaf, 3, L"cxe", 3, TRUE) != CSTR_EQUAL) ExitProcess(7);
    for (; *leaf; ++leaf) if (*leaf == L'\\' || *leaf == L'/' || *leaf == L':') ExitProcess(7);
    if (!cx_or_locate(path, &exitDiagLocation, TRUE)) ExitProcess(7);
    length = exit_diag_snapshot(exitDiagBefore, sizeof(exitDiagBefore));
    if (!exit_diag_saved_wire(exitDiagBefore, length, exitDiagColdWire)) ExitProcess(7);
    exitDiagCold = TRUE;
    wsprintfW(generation, L"%S:4", readyTestHash);
    drained = cx_ordinary_receipts_pump_scoped(path, L"https://fixture.invalid", L"owned-count-fixture",
        readyTestProof, readyTestDevice, generation, NULL, NULL, FALSE, NULL, NULL);
    check(drained && readyTestPosts == 1 && !readyTestUnexpected && cx_or_absent(exitDiagLocation.path) &&
        cx_or_absent(exitDiagLocation.temp), "fresh process replayed original bytes once and drained only on the matching receipt");
    ExitProcess(failures ? 1 : 0);
}

static BOOL exit_diag_replay_after_close(const WCHAR *path) {
    WCHAR exe[MAX_PATH], cmd[MAX_PATH * 2 + 32];
    STARTUPINFOW startup;
    PROCESS_INFORMATION process;
    DWORD n = GetModuleFileNameW(NULL, exe, ARRAYSIZE(exe)), status;
    BOOL ok;
    if (!n || n >= ARRAYSIZE(exe)) return FALSE;
    wsprintfW(cmd, L"\"%s\" --cold-after-exit \"%s\"", exe, path);
    ZeroMemory(&startup, sizeof(startup));
    startup.cb = sizeof(startup);
    if (!CreateProcessW(exe, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &startup, &process)) return FALSE;
    ok = WaitForSingleObject(process.hProcess, 10000) == WAIT_OBJECT_0 &&
        GetExitCodeProcess(process.hProcess, &status) && status == 0;
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
    return ok && cx_or_absent(exitDiagLocation.path);
}

static DWORD WINAPI exit_diag_rescue(void *unused) {
    DWORD wait;
    (void)unused;
    if (WaitForSingleObject(exitDiagCloseRequested, 6000) != WAIT_OBJECT_0) ExitProcess(7);
    wait = WaitForSingleObject(exitDiagHomeReturned, 1200);
    if (wait == WAIT_TIMEOUT) InterlockedExchange(&exitDiagRescued, 1);
    else if (wait != WAIT_OBJECT_0) ExitProcess(7);
    if (!SetEvent(exitDiagReleasePost)) ExitProcess(7);
    return 0;
}

static void CALLBACK exit_diag_tick(HWND timerWindow, UINT message, UINT_PTR timer, DWORD time) {
    HWND window = owned_window(HOME_CLASS);
    HOME_STATE *state = window ? (HOME_STATE *)GetWindowLongPtrW(window, GWLP_USERDATA) : NULL;
    FILETIME observed;
    (void)timerWindow; (void)message; (void)time;
    if (!state || !state->ordinaryLayout || !state->examRun) ExitProcess(7);
    if (!exitDiagStarted) {
        if (!home_reserve_slot(state, 0) || !home_reserve_ready(state)) ExitProcess(7);
        exitDiagStarted = TRUE;
        GetSystemTimeAsFileTime(&observed);
        ready_fixture_seed(state, observed);
        readyTestDecision = READY_TEST_CURRENT;
        state->heartbeatAt = GetTickCount();
        state->sessions[0].session = (CX_BROWSER_SESSION *)(UINT_PTR)10;
        home_device_kick(state, HOME_DEVICE_RECEIPTS, 0);
        return;
    }
    if (WaitForSingleObject(exitDiagPostEntered, 0) != WAIT_OBJECT_0) return;
    KillTimer(NULL, timer);
    exitDiagBeforeLen = exit_diag_snapshot(exitDiagBefore, sizeof(exitDiagBefore));
    if (!exitDiagBeforeLen || WaitForSingleObject(state->deviceWorker, 0) != WAIT_TIMEOUT) ExitProcess(7);
    exitDiagCloseTick = GetTickCount();
    if (!SetEvent(exitDiagCloseRequested)) ExitProcess(7);
    SendMessageW(window, WM_CLOSE, 0, 0);
}

void HomeExitDiagnosticTestMain(void) {
    WCHAR temp[MAX_PATH + 1], path[MAX_PATH + 1];
    WCHAR **args;
    int argc;
    char line[240], original[CX_OR_PACKET_CAP];
    HANDLE rescue;
    DWORD elapsed, afterLen;
    BOOL closed, preserved, returnedBeforeHome;
    DWORD browsers = browserStarts, requests = networkCalls;
    args = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!args) ExitProcess(7);
    if (argc == 3 && !lstrcmpW(args[1], L"--cold-after-exit")) exit_diag_cold_child(args[2]);
    if (argc != 1) ExitProcess(7);
    LocalFree(args);
    cx_options_init(&testOptions); cx_home_config_init(&shared);
    testOptions.noDiskWrite = testOptions.noDiskWriteSet = TRUE;
    if (!GetTempPathW(ARRAYSIZE(temp), temp) || !GetTempFileNameW(temp, L"cxe", 0, path) ||
        !DeleteFileW(path) || !CreateDirectoryW(path, NULL)) ExitProcess(7);
    home_copy(testOptions.dataDir, ARRAYSIZE(testOptions.dataDir), path);
    testOptions.dataDirSet = TRUE;
    if (!cx_or_locate(path, &exitDiagLocation, TRUE)) ExitProcess(7);
    exitDiagPostEntered = CreateEventW(NULL, TRUE, FALSE, NULL);
    exitDiagReleasePost = CreateEventW(NULL, TRUE, FALSE, NULL);
    exitDiagCloseRequested = CreateEventW(NULL, TRUE, FALSE, NULL);
    exitDiagHomeReturned = CreateEventW(NULL, TRUE, FALSE, NULL);
    exitDiagPostReturned = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!exitDiagPostEntered || !exitDiagReleasePost || !exitDiagCloseRequested || !exitDiagHomeReturned ||
        !exitDiagPostReturned) ExitProcess(7);
    rescue = CreateThread(NULL, 0, exit_diag_rescue, NULL, 0, NULL);
    if (!rescue || !SetTimer(NULL, 0, 20, exit_diag_tick)) ExitProcess(7);
    closed = cx_home_run(&testOptions, &shared, test_home_exam_noop, errorText, ARRAYSIZE(errorText));
    elapsed = GetTickCount() - exitDiagCloseTick;
    returnedBeforeHome = WaitForSingleObject(exitDiagPostReturned, 0) == WAIT_OBJECT_0;
    if (!SetEvent(exitDiagHomeReturned) || WaitForSingleObject(rescue, 1000) != WAIT_OBJECT_0) ExitProcess(7);
    if (WaitForSingleObject(exitDiagPostReturned, 1000) != WAIT_OBJECT_0) ExitProcess(7);
    Sleep(120); /* Observe any erroneous late work before removing the fixture. */
    afterLen = exit_diag_snapshot(exitDiagAfter, sizeof(exitDiagAfter));
    preserved = exitDiagBeforeLen && afterLen == exitDiagBeforeLen && cx_or_equals(exitDiagBefore, exitDiagAfter, afterLen);
    wsprintfA(line, "EXIT_DIAGNOSTIC elapsed_ms=%lu rescue=%ld cancelled=%ld returned=%d late_requests=%ld receipt_posts=%d zero_posts=%lu zero_acks=%lu queue_preserved=%d\n",
        (unsigned long)elapsed, exitDiagRescued, exitDiagCancelled, returnedBeforeHome, exitDiagLateRequests, readyTestPosts,
        (unsigned long)reportCalls, (unsigned long)reportReceipts, preserved);
    output(line);
    check(closed && !owned_window(HOME_CLASS) && readyTestPosts == 1 && !readyTestUnexpected &&
        reportCalls == 1 && reportReceipts == 1 && lastReportCount == 0 && !lstrcmpW(lastReportDeviceId, readyTestDevice) && closedSessions == 1 &&
        destroyedSessions == 1 && browserStarts == browsers && networkCalls == requests,
        "owned close completed and acknowledged only the normal count=0, without a browser or live network");
    check(preserved, "shutdown preserved the exact pending outbox after an ambiguous transport response");
    check(!exitDiagRescued && exitDiagCancelled == 1 && returnedBeforeHome,
        "the held diagnostic POST observed the stop event and returned before Home without external release");
    check(!exitDiagLateRequests, "shutdown started no further diagnostic requests");
    check(preserved && exit_diag_saved_wire(exitDiagAfter, afterLen, original) && !lstrcmpA(original, readyTestPacket) &&
        exit_diag_replay_after_close(path), "preserved disk packet was the original POST, and the cold child drained it");
    readyDecisionFixture = NULL;
    if (!cx_ordinary_receipts_discard(path) || !RemoveDirectoryW(exitDiagLocation.root) || !RemoveDirectoryW(path)) ExitProcess(7);
    CloseHandle(rescue);
    CloseHandle(exitDiagPostEntered); CloseHandle(exitDiagReleasePost);
    CloseHandle(exitDiagCloseRequested); CloseHandle(exitDiagHomeReturned); CloseHandle(exitDiagPostReturned);
    ExitProcess(failures ? 1 : 0);
}

static BOOL ordinaryNoticeRan;

static void CALLBACK ordinary_notice_tick(HWND timerWindow, UINT message, UINT_PTR timer, DWORD now) {
    static const struct {
        const char *name;
        DWORD operation;
        BOOL quotaOk, reportOk, wantQuotaNotice, wantReportNotice;
    } cases[] = {
        {"quota-failure-report-ok", HOME_DEVICE_FETCH | HOME_DEVICE_REPORT, FALSE, TRUE, TRUE, FALSE},
        {"both-failed", HOME_DEVICE_FETCH | HOME_DEVICE_REPORT, FALSE, FALSE, TRUE, TRUE},
        {"quota-only-recovered", HOME_DEVICE_FETCH, TRUE, FALSE, FALSE, TRUE},
        {"report-recovered", HOME_DEVICE_REPORT, FALSE, TRUE, FALSE, FALSE},
        {"report-only-failed", HOME_DEVICE_REPORT, FALSE, FALSE, FALSE, TRUE},
        {"quota-success-keeps-report-failure", HOME_DEVICE_FETCH, TRUE, FALSE, FALSE, TRUE},
        {"report-recovered-again", HOME_DEVICE_REPORT, FALSE, TRUE, FALSE, FALSE},
        {"quota-only-failed", HOME_DEVICE_FETCH, FALSE, FALSE, TRUE, FALSE},
        {"report-success-keeps-quota-failure", HOME_DEVICE_REPORT, FALSE, TRUE, TRUE, FALSE},
        {"quota-recovered", HOME_DEVICE_FETCH, TRUE, FALSE, FALSE, FALSE},
    };
    HWND window = owned_window(HOME_CLASS);
    HOME_STATE *state = window ? (HOME_STATE *)GetWindowLongPtrW(window, GWLP_USERDATA) : NULL;
    DWORD i;
    (void)timerWindow; (void)message; (void)now;
    KillTimer(NULL, timer);
    if (!state || !state->ordinaryLayout || !GetDlgItem(window, HOME_DEVICE) || state->deviceWorker || state->worker) {
        check(FALSE, "synthetic notice results target only an idle owned ordinary home");
        if (window) SendMessageW(window, WM_CLOSE, 0, 0);
        else PostQuitMessage(1);
        return;
    }
    if (!home_reserve_slot(state, 0)) ExitProcess(7);
    ordinaryNoticeRan = TRUE;
    if (state->guide) SendMessageW(state->guide, WM_CLOSE, 0, 0);
    test_attach_admitted_device(state);
    home_copy(shared.apiKey, ARRAYSIZE(shared.apiKey), state->admittedOwner.key);
    home_copy(shared.adapterBaseUrl, ARRAYSIZE(shared.adapterBaseUrl), state->admittedOwner.base);
    state->sessions[0].session = (CX_BROWSER_SESSION *)(UINT_PTR)42;
    state->heartbeatAt = GetTickCount();
    state->quota.known = TRUE; state->quota.limit = 3; state->quota.used = 1;
    state->deviceJob = (HOME_DEVICE_JOB *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(HOME_DEVICE_JOB));
    if (!state->deviceJob) ExitProcess(7);
    {
        WCHAR summary[192];
        RECT empty, runtime;
        HOME_DEVICE_JOB *job = state->deviceJob;
        ordinary_resize(window, home_px(786), home_px(528));
        empty = home_child_rect(window, GetDlgItem(window, HOME_EMPTY));
        runtime = home_child_rect(window, GetDlgItem(window, HOME_RUNTIME));
        check(runtime.left > empty.right && runtime.top == empty.top && runtime.bottom == empty.bottom,
            "wide status card stays next to the session area");
        job->operation = HOME_DEVICE_FETCH; job->quotaOk = TRUE; job->quota = state->quota;
        home_device_settle(state);
        GetDlgItemTextW(window, HOME_RUNTIME, summary, ARRAYSIZE(summary));
        check(!state->heartbeatReceipt[0] && script_text_contains(summary, L"最近心跳：等待上报")
            && !script_text_contains(summary, state->admittedOwner.key)
            && !script_text_contains(summary, state->admittedOwner.proof),
            "neither a dispatched poll nor a quota result is a heartbeat receipt");
        job->operation = HOME_DEVICE_HEARTBEAT | HOME_DEVICE_REPORT;
        job->reportOk = TRUE;
        home_device_settle(state);
        GetDlgItemTextW(window, HOME_RUNTIME, summary, ARRAYSIZE(summary));
        check(lstrlenW(state->heartbeatReceipt) == 8 && script_text_contains(summary, state->heartbeatReceipt),
            "an acknowledged heartbeat updates only the current provider's local display");
        home_clear_ordinary_device_notices(state);
        check(!state->heartbeatReceipt[0], "discarding a provider clears its heartbeat timestamp");
    }
    for (i = 0; i < ARRAYSIZE(cases); ++i) {
        HOME_DEVICE_JOB *job = state->deviceJob;
        WCHAR text[512];
        char line[180];
        BOOL quotaNotice, reportNotice;
        ZeroMemory(job, sizeof(*job));
        job->operation = cases[i].operation;
        job->quotaOk = cases[i].quotaOk; job->reportOk = cases[i].reportOk;
        job->quota.known = TRUE; job->quota.limit = 3; job->quota.used = 1;
        if (!job->reportOk) home_copy(job->reportError, ARRAYSIZE(job->reportError), L"mock-report-detail");
        state->devicePending = TRUE;
        SendMessageW(window, HOME_DEVICE_DONE, 0, 0);
        GetDlgItemTextW(window, HOME_DEVICE, text, ARRAYSIZE(text));
        quotaNotice = script_text_contains(text, L"设备配额检查失败");
        reportNotice = script_text_contains(text, L"会话状态同步失败");
        wsprintfA(line, "DEVICE_NOTICE case=%s quota_visible=%d report_visible=%d local_sessions=%d\n",
            cases[i].name, quotaNotice, reportNotice, home_open_sessions(state));
        output(line);
        check(quotaNotice == cases[i].wantQuotaNotice && reportNotice == cases[i].wantReportNotice &&
            !script_text_contains(text, L"mock-report-detail") && state->deviceInitialized
            && !lstrcmpW(state->admittedOwner.device, L"host-device-id") && home_open_sessions(state) == 1,
            "only the matching device operation can recover its notice, without changing the local session");
    }
    SendMessageW(window, WM_CLOSE, 0, 0);
}

static void auto_verify_signed_home(HOME_STATE *state) {
    cx_home_config_init(state->config);
    home_copy(state->config->adapterBaseUrl, CX_HOME_ADAPTER_URL_CAP, L"https://fixture.invalid");
    home_copy(state->config->apiKey, CX_HOME_API_KEY_CAP, L"tk_owned_fixture");
    state->ordinaryLayout = TRUE;
    SecureZeroMemory(&state->agreementOwner, sizeof(state->agreementOwner));
    state->agreementOwner.deviceOnly = TRUE;
    home_copy(state->agreementOwner.base, ARRAYSIZE(state->agreementOwner.base), L"https://fixture.invalid");
    home_copy(state->agreementOwner.device, ARRAYSIZE(state->agreementOwner.device), readyTestDevice);
    home_copy(state->agreementOwner.logicalDevice, ARRAYSIZE(state->agreementOwner.logicalDevice), readyTestLogical);
    home_copy(state->agreementOwner.proof, ARRAYSIZE(state->agreementOwner.proof), readyTestProof);
    lstrcpyA(state->agreementOwner.version, "v1.0");
    lstrcpyA(state->agreementOwner.hash, readyTestHash);
    lstrcpyA(state->agreementOwner.epoch, "4");
    state->localSignature = TRUE;
}

static HOME_VERIFY_JOB *auto_verify_job(HOME_STATE *state, HOME_NATIVE_DECISION decision, BOOL transient) {
    HOME_VERIFY_JOB *job = (HOME_VERIFY_JOB *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*job));
    if (!job) ExitProcess(7);
    job->home = state;
    job->owner = state->agreementOwner;
    home_copy(job->owner.key, ARRAYSIZE(job->owner.key), state->config->apiKey);
    home_copy(job->owner.device, ARRAYSIZE(job->owner.device), readyTestDevice);
    job->decision = decision;
    job->transient = transient;
    job->generation = InterlockedIncrement(&state->verifyGeneration);
    job->scope = home_diagnostic_scope(state);
    state->verifyJob = job;
    state->verifyPending = TRUE;
    return job;
}

static void auto_verify_tests(void) {
    HOME_STATE *state;
    BOOL transient = FALSE;
    HOME_NATIVE_DECISION decision;
    static const DWORD delays[] = { 5000, 10000, 20000, 40000, 60000, 60000 };
    DWORD i;
    WCHAR text[512];

    /* Backoff is bounded and only advances per failed attempt. */
    state = make_home();
    for (i = 0; i < ARRAYSIZE(delays); ++i) {
        home_verify_schedule_retry(state);
        check(state->verifyRetryDelay == delays[i], "automatic verification retry backs off up to one minute");
    }
    free_home(state);

    /* Network failures are transient; explicit denial and success are not. */
    state = make_home();
    state->ordinaryLayout = TRUE;
    readyDecisionFixture = state;
    test_attach_consent(state);
    home_copy(state->admittedOwner.base, ARRAYSIZE(state->admittedOwner.base), L"https://fixture.invalid");
    home_copy(state->admittedOwner.key, ARRAYSIZE(state->admittedOwner.key), L"owned-count-fixture");
    home_copy(state->admittedOwner.device, ARRAYSIZE(state->admittedOwner.device), readyTestDevice);
    readyTestDecision = READY_TEST_UNKNOWN;
    decision = home_ordinary_owner_check_ex(&state->admittedOwner, NULL, NULL, &transient);
    check(decision == HOME_NATIVE_UNKNOWN && transient, "a transport failure during verification is classified as retryable");
    readyTestDecision = READY_TEST_DENIED;
    decision = home_ordinary_owner_check_ex(&state->admittedOwner, NULL, NULL, &transient);
    check(decision == HOME_NATIVE_DENIED && !transient, "an explicit verification denial is not retried in the background");
    readyTestDecision = READY_TEST_CURRENT;
    decision = home_ordinary_owner_check_ex(&state->admittedOwner, NULL, NULL, &transient);
    check(decision == HOME_NATIVE_CURRENT && !transient, "a current verification succeeds without a retry marker");
    readyDecisionFixture = NULL;
    free_home(state);

    /* A transient failure keeps the action buttons enabled and shows the network error. */
    state = make_home();
    home_control(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_OWNERDRAW, 0, 0, 0, 0,
        state->window, HOME_PHASE);
    home_control(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_OWNERDRAW, 0, 0, 0, 0,
        state->window, HOME_RUNTIME);
    home_control(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0,
        state->window, HOME_DEVICE);
    home_control(0, L"BUTTON", L"新建会话", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, state->window, HOME_EDGE);
    home_control(0, L"BUTTON", L"新建会话", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, state->window, HOME_CHROME);
    home_control(0, L"BUTTON", L"自定义会话", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, state->window, HOME_SEPARATE);
    home_control(0, L"BUTTON", L"检查扩展更新", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, state->window, HOME_UPDATE);
    home_control(0, L"BUTTON", L"查看本地缓存", WS_CHILD | WS_VISIBLE | WS_DISABLED, 0, 0, 0, 0, state->window, HOME_CACHE);
    {
        BOOL oldNoDisk = testOptions.noDiskWrite;
        testOptions.noDiskWrite = FALSE;
        auto_verify_signed_home(state);
        CopyMemory(&state->admittedOwner, &state->agreementOwner, sizeof(state->admittedOwner));
        home_copy(state->admittedOwner.key, ARRAYSIZE(state->admittedOwner.key), state->config->apiKey);
        home_copy(state->deviceId, ARRAYSIZE(state->deviceId), readyTestDevice);
        state->deviceInitialized = TRUE;
        check(home_ordinary_ready(state), "the fixture starts from a previously verified ready state");
        auto_verify_job(state, HOME_NATIVE_UNKNOWN, TRUE);
        home_verify_settle(state);
        GetDlgItemTextW(state->window, HOME_PHASE, text, ARRAYSIZE(text));
        check(state->admitNetworkError && state->verifyRetryAt && state->verifyRetryDelay == HOME_VERIFY_RETRY_BASE_MS
            && !lstrcmpW(text, L"网络错误") && !home_ordinary_ready(state)
            && !IsWindowEnabled(GetDlgItem(state->window, HOME_EDGE))
            && !IsWindowEnabled(GetDlgItem(state->window, HOME_CHROME))
            && !IsWindowEnabled(GetDlgItem(state->window, HOME_SEPARATE))
            && !IsWindowEnabled(GetDlgItem(state->window, HOME_UPDATE))
            && !IsWindowEnabled(GetDlgItem(state->window, HOME_CACHE)),
            "a network failure shows the error and disables session, update and local-cache actions");
        testOptions.noDiskWrite = oldNoDisk;
    }
    GetDlgItemTextW(state->window, HOME_RUNTIME, text, ARRAYSIZE(text));
    check(script_text_contains(text, L"题库服务：网络错误"), "the runtime card reports the network error");
    GetDlgItemTextW(state->window, HOME_DEVICE, text, ARRAYSIZE(text));
    check(script_text_contains(text, L"网络错误"), "the device status line explains the network error");
    home_verify_schedule_retry(state);
    check(state->verifyRetryDelay == 10000, "the next failed attempt doubles the retry delay");
    free_home(state);

    /* A successful background check restores the admitted owner and clears retries. */
    state = make_home();
    auto_verify_signed_home(state);
    auto_verify_job(state, HOME_NATIVE_CURRENT, FALSE);
    home_verify_settle(state);
    check(home_ordinary_ready(state) && state->deviceInitialized
        && !lstrcmpW(state->deviceId, readyTestDevice) && !state->admitNetworkError
        && !state->verifyRetryAt && !state->verifyRetryDelay && !state->verifyPending,
        "a successful background verification makes the host ready and stops retries");
    drain_device(state);
    free_home(state);

    /* The real background worker uses the saved token, local signature and
       confirmed device; a refused loopback connection is a retryable network
       error that disables session actions until a later retry succeeds. */
    {
        WCHAR root[MAX_PATH + 1], dir[MAX_PATH + 1], file[MAX_PATH + 1], joined[CX_HOME_API_KEY_CAP + 128];
        WCHAR previous[CX_OPTIONS_PATH_CAP];
        const WCHAR loopBase[] = L"http://127.0.0.1:1";
        const WCHAR device[] = L"11111111-1111-4111-8111-111111111111";
        char json[512], deviceAscii[64], scope[65];
        HANDLE handle;
        DWORD written, size, start;
        BOOL oldNoDisk = testOptions.noDiskWrite, oldSet = testOptions.dataDirSet;
        if (!GetTempPathW(MAX_PATH, root) || lstrlenW(root) + 32 >= MAX_PATH) ExitProcess(7);
        wsprintfW(root + lstrlenW(root), L"cxauto-%lu", (unsigned long)GetCurrentProcessId());
        CreateDirectoryW(root, NULL);
        lstrcpyW(dir, root); lstrcatW(dir, L"\\device"); CreateDirectoryW(dir, NULL);
        lstrcpyW(file, dir); lstrcatW(file, L"\\identity.json");
        ZeroMemory(joined, sizeof(joined));
        lstrcpyW(joined, loopBase);
        lstrcpyW(joined + lstrlenW(loopBase) + 1, L"tk_owned_fixture");
        size = (DWORD)((lstrlenW(loopBase) + 1 + lstrlenW(L"tk_owned_fixture") + 1) * sizeof(WCHAR));
        check(cx_adapter_agreement_sha256((const BYTE *)joined, size, scope),
            "the verified-device fixture computes its exact scope");
        WideCharToMultiByte(CP_UTF8, 0, device, -1, deviceAscii, sizeof(deviceAscii), NULL, NULL);
        wsprintfA(json, "{\"settings\":{\"common.settings.device-id\":\"%s\"},\"nativeDeviceAdmissionPending\":null,"
            "\"nativeDeviceAdmissionConfirmed\":{\"scope\":\"%s\",\"deviceId\":\"%s\"}}",
            deviceAscii, scope, deviceAscii);
        handle = CreateFileW(file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        check(handle != INVALID_HANDLE_VALUE && WriteFile(handle, json, (DWORD)lstrlenA(json), &written, NULL)
            && written == (DWORD)lstrlenA(json), "the verified-device fixture writes its confirmed config");
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
        home_copy(previous, ARRAYSIZE(previous), testOptions.dataDir);
        testOptions.noDiskWrite = FALSE;
        testOptions.dataDirSet = TRUE;
        home_copy(testOptions.dataDir, ARRAYSIZE(testOptions.dataDir), root);
        state = make_home();
        auto_verify_signed_home(state);
        home_copy(state->config->adapterBaseUrl, CX_HOME_ADAPTER_URL_CAP, loopBase);
        home_copy(state->agreementOwner.base, ARRAYSIZE(state->agreementOwner.base), loopBase);
        home_auto_verify_start(state, TRUE);
        start = GetTickCount();
        while (state->verifyPending && GetTickCount() - start < 5000) {
            clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
        }
        clear_messages();
        check(!state->verifyPending && state->admitNetworkError && state->verifyRetryAt
            && state->verifyRetryDelay == HOME_VERIFY_RETRY_BASE_MS,
            "the real background worker shows a refused loopback connection as a retryable network error");
        check(!home_signed_here(state) || !home_ordinary_ready(state),
            "a network error keeps privileged session actions unavailable");
        free_home(state);
        DeleteFileW(file);
        RemoveDirectoryW(dir);
        RemoveDirectoryW(root);
        testOptions.noDiskWrite = oldNoDisk;
        testOptions.dataDirSet = oldSet;
        home_copy(testOptions.dataDir, ARRAYSIZE(testOptions.dataDir), previous);
    }

    /* Cancelling an in-flight check tells the worker to stop and invalidates its result. */
    state = make_home();
    auto_verify_signed_home(state);
    {
        HOME_VERIFY_JOB *job = auto_verify_job(state, HOME_NATIVE_CURRENT, FALSE);
        LONG generation = state->verifyGeneration;
        job->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (!job->stop) ExitProcess(7);
        home_verify_cancel(state);
        check(WaitForSingleObject(job->stop, 0) == WAIT_OBJECT_0
            && InterlockedCompareExchange(&job->cancelled, 0, 0) == 1
            && state->verifyGeneration != generation && !state->admitNetworkError && !state->verifyRetryAt,
            "cancelling verification signals the worker and clears pending retry state");
    }
    free_home(state);
}

static void tokenless_home_tests(void) {
    HOME_STATE *state;
    HOME_NATIVE_SCOPE scope;
    DWORD start, beforeNetwork, beforeStarts;
    BOOL oldCache = mockCachePackage, oldNoDisk = testOptions.noDiskWrite;

    testOptions.noDiskWrite = FALSE;
    mockCachePackage = TRUE;

    state = make_home();
    home_control(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_OWNERDRAW, 0, 0, 0, 0, state->window, HOME_PHASE);
    home_control(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_OWNERDRAW, 0, 0, 0, 0, state->window, HOME_RUNTIME);
    home_control(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, state->window, HOME_DEVICE);
    home_control(0, L"BUTTON", L"新建会话", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, state->window, HOME_EDGE);
    home_control(0, L"BUTTON", L"新建会话", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, state->window, HOME_CHROME);
    home_control(0, L"BUTTON", L"自定义会话", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, state->window, HOME_SEPARATE);
    home_control(0, L"BUTTON", L"检查扩展更新", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, state->window, HOME_UPDATE);
    home_control(0, L"BUTTON", L"查看本地缓存", WS_CHILD | WS_VISIBLE | WS_DISABLED, 0, 0, 0, 0, state->window, HOME_CACHE);
    home_control(0, L"BUTTON", L"设置", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, state->window, HOME_SETTINGS);
    auto_verify_signed_home(state);
    SecureZeroMemory(state->config->apiKey, sizeof(state->config->apiKey));
    check(home_signed_here(state) && !state->config->apiKey[0],
        "a signed local profile without an access token remains signed");
    home_buttons(state, TRUE);
    check(IsWindowEnabled(GetDlgItem(state->window, HOME_EDGE))
        && IsWindowEnabled(GetDlgItem(state->window, HOME_CHROME))
        && IsWindowEnabled(GetDlgItem(state->window, HOME_SEPARATE))
        && IsWindowEnabled(GetDlgItem(state->window, HOME_UPDATE))
        && IsWindowEnabled(GetDlgItem(state->window, HOME_SETTINGS))
        && !IsWindowEnabled(GetDlgItem(state->window, HOME_CACHE)),
        "a signed tokenless profile allows sessions and extension checks while keeping answer cache disabled");
    ZeroMemory(&scope, sizeof(scope));
    scope.home = state;
    scope.owner = state->agreementOwner;
    check(home_ordinary_verify_channel(&scope),
        "a signed tokenless session authorizes its local native channel without network");
    beforeNetwork = networkCalls;
    beforeStarts = browserStarts;
    home_begin(state, HOME_EDGE, L"edge", state->config);
    start = GetTickCount();
    while (state->worker && GetTickCount() - start < 5000) {
        clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
    }
    clear_messages();
    check(!state->worker && browserStarts == beforeStarts + 1 && networkCalls == beforeNetwork,
        "a signed tokenless session reaches browser startup without device admission");
    free_home(state);

    state = make_home();
    auto_verify_signed_home(state);
    SecureZeroMemory(state->config->apiKey, sizeof(state->config->apiKey));
    beforeNetwork = networkCalls;
    beforeStarts = browserStarts;
    home_begin(state, HOME_UPDATE, NULL, state->config);
    start = GetTickCount();
    while (state->worker && GetTickCount() - start < 5000) {
        clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
    }
    clear_messages();
    check(!state->worker && state->operationOK && browserStarts == beforeStarts
        && networkCalls == beforeNetwork,
        "a signed tokenless profile can check the extension update without device admission");
    free_home(state);
    mockCachePackage = oldCache;
    testOptions.noDiskWrite = oldNoDisk;
}

static void ordinary_device_notice_tests(void) {
    DWORD browserBefore = browserStarts, networkBefore = networkCalls, reportBefore = reportCalls;
    BOOL oldShow = showWindows, oldNoDisk = testOptions.noDiskWrite;
    ordinaryNoticeRan = FALSE;
    cx_home_config_init(&shared); testOptions.noDiskWrite = TRUE; showWindows = FALSE;
    if (!SetTimer(NULL, 0, 20, ordinary_notice_tick)) ExitProcess(7);
    check(cx_home_run(&testOptions, &shared, test_home_exam_noop, errorText, ARRAYSIZE(errorText)) && ordinaryNoticeRan &&
        !owned_window(HOME_CLASS) && browserStarts == browserBefore && networkCalls == networkBefore &&
        reportCalls == reportBefore + 1 && lastReportCount == 0,
        "owned status fixture starts no browser or network and closes normally through its stub adapter");
    showWindows = oldShow; testOptions.noDiskWrite = oldNoDisk;
}

void HomeOrdinaryDeviceNoticeTestMain(void) {
    cx_options_init(&testOptions);
    ordinary_device_notice_tests();
    output(failures ? "ORDINARY DEVICE NOTICES FAIL\n" : "ORDINARY DEVICE NOTICES PASS\n");
    ExitProcess(failures ? 1 : 0);
}

void OrdinaryHomeLayoutMain(void) {
    static const char legacy[] =
        "{\r\n  \"settings\": {\"common.settings.windows-panel-enabled\":false,"
        "\"common.settings.windows-panel-width\":520,\"common.settings.windows-panel-theme\":\"blue\","
        "\"common.settings.windows-answer-key\":\"Alt+F8\",\"common.settings.fixture-unknown\":\"keep\"}\r\n}\r\n";
    char received[sizeof(legacy)], line[124];
    WCHAR text[16], dir[MAX_PATH + 1], path[MAX_PATH + 1];
    DWORD written, before;
    HANDLE file;
    BOOL didLaunch, fileUnchanged;
    MONITORINFO info;
    HMONITOR monitor;
    POINT origin = { 0, 0 };
    if (!GetEnvironmentVariableW(L"CXPLUS_NATIVE_UI_DPI", text, ARRAYSIZE(text))) ExitProcess(2);
    ordinary_layout_dpi = !lstrcmpW(text, L"96") ? 96 : !lstrcmpW(text, L"192") ? 192 : 0;
    if (!ordinary_layout_dpi) ExitProcess(2);
    SetProcessDPIAware(); showWindows = TRUE;
    monitor = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info)) ExitProcess(3);
    wsprintfA(line, "Win32 fixture: layout DPI override=%d; system DPI=%u; host screen=%dx%d\n",
        ordinary_layout_dpi, ordinary_os_dpi(NULL), GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    output(line);
    ordinary_geometry("actual-monitor-work-area", 0, info.rcWork);
    fixture_work_width = fixture_work_height = MulDiv(390, ordinary_layout_dpi, 96);
    if (!GetTempPathW(ARRAYSIZE(dir), dir) || !GetTempFileNameW(dir, L"cxh", 0, path)) ExitProcess(5);
    file = CreateFileW(path, GENERIC_WRITE, 0, NULL, TRUNCATE_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) ExitProcess(5);
    if (!WriteFile(file, legacy, sizeof(legacy) - 1, &written, NULL) || written != sizeof(legacy) - 1) ExitProcess(5);
    CloseHandle(file);
    cx_options_init(&testOptions); cx_home_config_init(&shared);
    before = browserStarts;
    check(cx_options_load_file(&testOptions, path, errorText, ARRAYSIZE(errorText)) &&
        cx_home_config_apply_options(&shared, &testOptions, errorText, ARRAYSIZE(errorText)) &&
        testOptions.panelWidth == 520 && !testOptions.panelEnabled && !lstrcmpW(testOptions.panelTheme, L"blue") && !lstrcmpW(testOptions.answerKey, L"Alt+F8") &&
        contains(testOptions.sharedSettingsJson, "\"common.settings.fixture-unknown\":\"keep\""),
        "prior-format file is parsed by real options and ordinary config loaders");
    testOptions.noDiskWrite = testOptions.noDiskWriteSet = TRUE;
    ordinary_start_tick = GetTickCount();
    if (!SetTimer(NULL, 0, 20, ordinary_main_tick)) ExitProcess(6);
    didLaunch = cx_home_run(&testOptions, &shared, test_home_exam_noop, errorText, ARRAYSIZE(errorText));
    check(didLaunch && ordinary_main_count == 1 && !IsWindow(ordinary_fixture_home), "ordinary Exit finishes the actual owned window lifecycle");
    check(browserStarts == before && cachedFetches == 2 && networkCalls == 1,
        "only owned extension-check doubles ran; no browser or network was started");
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    fileUnchanged = file != INVALID_HANDLE_VALUE &&
        ReadFile(file, received, sizeof(received), &written, NULL) && written == sizeof(legacy) - 1;
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (fileUnchanged) {
        received[written] = 0;
        fileUnchanged = !lstrcmpA(legacy, received);
    }
    check(fileUnchanged, "ordinary open, cancel and in-memory save preserve the exact legacy fixture bytes");
    DeleteFileW(path);
    ordinary_source_store_tests();
    exit_receipt_tests();
    script_edit_status_tests();
    script_oversize_tests();
    ready_provenance_tests();
    ready_thread_retry_tests();
    ready_owner_unknown_tests();
    script_inspect_date_tests();
    ordinary_device_notice_tests();
    auto_verify_tests();
    tokenless_home_tests();
    output(failures ? "ORDINARY HOME LAYOUT FAIL\n" : "ORDINARY HOME LAYOUT PASS\n");
    ExitProcess(failures ? 1 : 0);
}

#ifdef CX_OWNED_COLD_HOST_LIFECYCLE
#include <shellapi.h>

static const WCHAR coldProfileName[] = L"owned-cold-host";
static const WCHAR coldConfig[] = L"fixture-config.json";
static const WCHAR coldWitness[] = L"fixture-expected.bin";
static const WCHAR coldOrigin[] = L"https://owned-cold.fixture.invalid";
static const WCHAR coldKey[] = L"tk_owned_cold_fixture";
static const char coldSeed[] = "{\"settings\":{\"common.settings.fixture-keep\":true}}";

static struct {
    DWORD pid, configLength;
    WCHAR host[CX_DEVICE_ID_CAP];
    WCHAR admissionInstance[CX_DEVICE_INSTANCE_CAP], seedInstance[CX_DEVICE_INSTANCE_CAP];
    char configBytes[2048];
} coldExpected;
static BOOL coldSeedMode, coldReported;
static DWORD coldAdmissionPosts, coldConsentCalls, coldSessionsPosts, coldZeroAcks, coldStartTick;
static int coldCounts[2];
static WCHAR coldCandidate[CX_DEVICE_ID_CAP];

static BOOL cold_uuid4(const WCHAR *value) {
    static const WCHAR hex[] = L"0123456789abcdef";
    int i, j;
    if (value[36] || value[14] != L'4' ||
        (value[19] != L'8' && value[19] != L'9' && value[19] != L'a' && value[19] != L'b')) return FALSE;
    for (i = 0; i < 36; ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (value[i] != L'-') return FALSE;
            continue;
        }
        for (j = 0; j < 16 && value[i] != hex[j]; ++j) { }
        if (j == 16) return FALSE;
    }
    return TRUE;
}

static BOOL cold_consent(const WCHAR *candidate, void *ctx) {
    (void)ctx;
    if (!coldSeedMode || ++coldConsentCalls != 1 || !cold_uuid4(candidate)) return FALSE;
    home_copy(coldCandidate, ARRAYSIZE(coldCandidate), candidate);
    return TRUE;
}

/* The only adapter linked into device-quota.c for this fixture. No socket,
   provider account, certificate or production consent is involved. */
BOOL owned_cold_host_adapter_request(const WCHAR *base, const WCHAR *method, const WCHAR *path,
    const WCHAR *auth, const char *json, DWORD timeout, DWORD limit,
    CX_ADAPTER_REPLY *reply, WCHAR *error, DWORD errorCap) {
    WCHAR id[CX_DEVICE_ID_CAP];
    JT tokens[12];
    (void)timeout; (void)error; (void)errorCap;
    if (!base || lstrcmpW(base, coldOrigin) || !method || lstrcmpW(method, L"POST")
        || !auth || lstrcmpW(auth, L"Bearer tk_owned_cold_fixture") || !reply || !json
        || jparse(json, lstrlenA(json), tokens, ARRAYSIZE(tokens)) < 1
        || tokens[0].type != '{' || tokens[0].count != 4
        || !jwstr(json, tokens, jkey(json, tokens, 0, "deviceId"), id, ARRAYSIZE(id))
        || !cold_uuid4(id)) goto unexpected;
    ZeroMemory(reply, sizeof(*reply));
    if (!lstrcmpW(path, L"/api/user/device-admission")) {
        char body[128];
        ++coldAdmissionPosts;
        if (!coldSeedMode || coldAdmissionPosts != 1 || lstrcmpW(coldCandidate, id)
            || !jwstr(json, tokens, jkey(json, tokens, 0, "clientInstance"),
                coldExpected.admissionInstance, ARRAYSIZE(coldExpected.admissionInstance))
            || !cold_uuid4(coldExpected.admissionInstance) || !lstrcmpW(id, coldExpected.admissionInstance)) goto unexpected;
        wsprintfA(body, "{\"admitted\":true,\"deviceId\":\"%S\"}", id);
        reply->length = lstrlenA(body);
        if (reply->length > limit) goto unexpected;
        reply->body = (char *)HeapAlloc(GetProcessHeap(), 0, reply->length + 1);
        if (!reply->body) goto unexpected;
        CopyMemory(reply->body, body, reply->length + 1);
        reply->status = 200;
        return TRUE;
    }
    if (!lstrcmpW(path, L"/api/user/device-sessions")) {
        DWORD index = coldSessionsPosts++;
        int count = jint(json, tokens, jkey(json, tokens, 0, "count"), -1);
        if (coldSeedMode || index >= ARRAYSIZE(coldCounts) || lstrcmpW(id, coldExpected.host)
            || count != (index == 0 ? 3 : 0)) goto unexpected;
        coldCounts[index] = count;
        if (!count) ++coldZeroAcks;
        reply->status = 204;
        return TRUE;
    }
unexpected:
    coldFault = TRUE;
    return FALSE;
}

static BOOL cold_write_new(const WCHAR *path, const void *data, DWORD length) {
    DWORD written;
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    BOOL ok;
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    ok = WriteFile(file, data, length, &written, NULL) && written == length;
    return CloseHandle(file) && ok;
}

static BOOL cold_read_witness(void) {
    HANDLE file = CreateFileW(coldWitness, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD got;
    BYTE tail;
    BOOL ok;
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    ok = ReadFile(file, &coldExpected, sizeof(coldExpected), &got, NULL) && got == sizeof(coldExpected)
        && ReadFile(file, &tail, 1, &got, NULL) && !got;
    return CloseHandle(file) && ok;
}

static BOOL cold_config_unchanged(void) {
    char *data = NULL;
    DWORD length = 0, i;
    BOOL same;
    if (!read_text_file(coldConfig, &data, &length)) return FALSE;
    same = length == coldExpected.configLength;
    for (i = 0; same && i < length; ++i) same = data[i] == coldExpected.configBytes[i];
    HeapFree(GetProcessHeap(), 0, data);
    return same;
}

static BOOL cold_browser_instance(HOME_STATE *state, WCHAR *actual) {
    WCHAR host[CX_DEVICE_ID_CAP];
    JT tokens[64];
    DWORD length;
    BOOL ok = home_device_begin_injection(state, coldExpected.host)
        && home_build_settings(state, &shared, settingsOutput, ARRAYSIZE(settingsOutput), &length, NULL, 0)
        && jparse(settingsOutput, (int)length, tokens, ARRAYSIZE(tokens)) > 0
        && jwstr(settingsOutput, tokens, jkey(settingsOutput, tokens, 0, CX_DEVICE_ID_KEY), host, ARRAYSIZE(host))
        && jwstr(settingsOutput, tokens, jkey(settingsOutput, tokens, 0, CX_DEVICE_INSTANCE_KEY),
            actual, CX_DEVICE_INSTANCE_CAP)
        && !lstrcmpW(host, coldExpected.host) && cold_uuid4(actual)
        && lstrcmpW(actual, host) && lstrcmpW(actual, coldExpected.admissionInstance);
    home_device_end_injection(state);
    SecureZeroMemory(settingsOutput, sizeof(settingsOutput));
    return ok && !state->injectDeviceKeys && !state->injectInstance[0];
}

static BOOL cold_seed(void) {
    HOME_STATE *state;
    char *data = NULL, line[120];
    DWORD length = 0;
    BOOL ok;
    WCHAR confirmed[CX_DEVICE_ID_CAP];
    if (!cold_write_new(coldConfig, coldSeed, sizeof(coldSeed) - 1)
        || !cx_device_host_admit(coldConfig, coldOrigin, coldKey, CX_DEVICE_HOST_ORDINARY, FALSE,
            2000, cold_consent, NULL, NULL, coldExpected.host, ARRAYSIZE(coldExpected.host), NULL, 0)
        || coldFault || coldAdmissionPosts != 1 || coldConsentCalls != 1 || lstrcmpW(coldCandidate, coldExpected.host)
        || !cx_device_host_confirmed(coldConfig, coldOrigin, coldKey, confirmed, ARRAYSIZE(confirmed))
        || lstrcmpW(confirmed, coldExpected.host) || coldAdmissionPosts != 1
        || !read_text_file(coldConfig, &data, &length)) return FALSE;
    ok = length <= sizeof(coldExpected.configBytes) && contains(data, "common.settings.fixture-keep")
        && !contains(data, CX_DEVICE_INSTANCE_KEY);
    if (ok) {
        coldExpected.configLength = length;
        CopyMemory(coldExpected.configBytes, data, length);
    }
    HeapFree(GetProcessHeap(), 0, data);
    if (!ok) return FALSE;
    state = (HOME_STATE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*state));
    if (!state) return FALSE;
    state->options = &testOptions;
    ok = cold_browser_instance(state, coldExpected.seedInstance);
    HeapFree(GetProcessHeap(), 0, state);
    if (!ok || !cold_config_unchanged() || coldSessionsPosts) return FALSE;
    coldExpected.pid = GetCurrentProcessId();
    if (!cold_write_new(coldWitness, &coldExpected, sizeof(coldExpected))) return FALSE;
    wsprintfA(line, "SEED pid=%lu admission_posts=1 confirmed=1 uuid_v4_browser_instances=1", (unsigned long)coldExpected.pid);
    output(line); output("\n");
    return TRUE;
}

static void CALLBACK cold_close_tick(HWND timerWindow, UINT message, UINT_PTR timer, DWORD at) {
    HWND window = owned_window(HOME_CLASS);
    HOME_STATE *state = window ? (HOME_STATE *)GetWindowLongPtrW(window, GWLP_USERDATA) : NULL;
    (void)timerWindow; (void)message; (void)at;
    if (!state || !state->ordinaryLayout || GetTickCount() - coldStartTick >= 5000) {
        coldFault = TRUE; KillTimer(NULL, timer);
        if (window) SendMessageW(window, WM_CLOSE, 0, 0);
        else PostQuitMessage(1);
        return;
    }
    if (!coldReported) {
        WCHAR instances[3][CX_DEVICE_INSTANCE_CAP];
        DWORD i, j;
        state->deviceInitialized = TRUE;
        test_attach_consent(state);
        home_copy(state->admittedOwner.base, ARRAYSIZE(state->admittedOwner.base), coldOrigin);
        home_copy(state->admittedOwner.key, ARRAYSIZE(state->admittedOwner.key), coldKey);
        home_copy(state->admittedOwner.device, ARRAYSIZE(state->admittedOwner.device), coldExpected.host);
        home_copy(state->deviceId, ARRAYSIZE(state->deviceId), coldExpected.host);
        if (!home_reserve_slot(state, ARRAYSIZE(instances) - 1)) ExitProcess(7);
        for (i = 0; i < ARRAYSIZE(instances); ++i) {
            if (!cold_browser_instance(state, instances[i]) || !lstrcmpW(instances[i], coldExpected.seedInstance)) {
                coldFault = TRUE; break;
            }
            for (j = 0; j < i; ++j) if (!lstrcmpW(instances[i], instances[j])) coldFault = TRUE;
            state->sessions[i].session = (CX_BROWSER_SESSION *)(UINT_PTR)(i + 1);
        }
        if (!coldFault && home_open_sessions(state) == 3) {
            coldReported = TRUE;
            state->heartbeatAt = GetTickCount();
            home_device_report(state);
            return;
        }
        coldFault = TRUE;
    }
    if (state->devicePending) return;
    if (coldSessionsPosts != 1 || coldCounts[0] != 3) coldFault = TRUE;
    KillTimer(NULL, timer);
    SendMessageW(window, WM_CLOSE, 0, 0);
}

static BOOL cold_unexpected_exam_callback(CX_OPTIONS *options, WCHAR *error, DWORD cap) {
    (void)options; (void)error; (void)cap;
    coldFault = TRUE;
    return FALSE;
}

static BOOL cold_close(void) {
    WCHAR confirmed[CX_DEVICE_ID_CAP], text[256];
    CX_DEVICE_QUOTA quota = {0};
    char line[200];
    if (!cold_read_witness() || !coldExpected.pid || coldExpected.pid == GetCurrentProcessId()
        || !coldExpected.configLength || coldExpected.configLength > sizeof(coldExpected.configBytes)
        || !cold_uuid4(coldExpected.host) || !cold_uuid4(coldExpected.seedInstance)
        || !cold_uuid4(coldExpected.admissionInstance) || !cold_config_unchanged()
        || !cx_device_host_confirmed(coldConfig, coldOrigin, coldKey, confirmed, ARRAYSIZE(confirmed))
        || lstrcmpW(confirmed, coldExpected.host) || coldAdmissionPosts || !cold_config_unchanged()) return FALSE;
    coldStartTick = GetTickCount();
    if (!SetTimer(NULL, 0, 20, cold_close_tick)) return FALSE;
    if (!cx_home_run(&testOptions, &shared, cold_unexpected_exam_callback, errorText, ARRAYSIZE(errorText))
        || coldFault || !coldReported || owned_window(HOME_CLASS) || closedSessions != 3 || destroyedSessions != 3
        || coldAdmissionPosts || coldSessionsPosts != 2 || coldCounts[0] != 3 || coldCounts[1] != 0 || coldZeroAcks != 1
        || browserStarts || resolveExamCalls || networkCalls || !cold_config_unchanged()) return FALSE;
    quota.known = TRUE;
    if (!cx_device_status_text(&quota, coldCounts[0], text, ARRAYSIZE(text))
        || !script_text_contains(text, L"当前客户端占用：3 个")
        || !cx_device_status_text(&quota, coldCounts[1], text, ARRAYSIZE(text))
        || !script_text_contains(text, L"当前客户端占用：1 个")) return FALSE;
    wsprintfA(line, "COLD pid=%lu host_same=1 cold_admission_posts=0 config_unchanged=1 browser_instances_unique=4",
        (unsigned long)GetCurrentProcessId());
    output(line); output("\nSESSION reports=3,0 zero_204_acks=1 occupied_slots=3,1\n");
    return TRUE;
}

void HomeOwnedColdHostLifecycleMain(void) {
    WCHAR cwd[MAX_PATH];
    WCHAR **argv;
    DWORD length = GetCurrentDirectoryW(ARRAYSIZE(cwd), cwd), attr;
    const DWORD profileLength = (DWORD)lstrlenW(coldProfileName);
    int argc;
    BOOL ok;
    if (length <= profileLength || length >= ARRAYSIZE(cwd)
        || cwd[length - profileLength - 1] != L'\\'
        || lstrcmpW(cwd + length - profileLength, coldProfileName)) ExitProcess(2);
    attr = GetFileAttributesW(cwd);
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)
        || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) ExitProcess(2);
    argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv || argc != 2 || (lstrcmpW(argv[1], L"--seed") && lstrcmpW(argv[1], L"--cold-close"))) ExitProcess(2);
    coldSeedMode = !lstrcmpW(argv[1], L"--seed");
    LocalFree(argv);
    cx_options_init(&testOptions); cx_home_config_init(&shared);
    testOptions.noDiskWrite = testOptions.noDiskWriteSet = TRUE; showWindows = FALSE;
    ok = coldSeedMode ? cold_seed() : cold_close();
    output(ok ? "OWNED COLD HOST PHASE PASS\n" : "OWNED COLD HOST PHASE FAIL\n");
    ExitProcess(ok ? 0 : 1);
}
#endif
