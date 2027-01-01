/* Exercise the real host launch/cleanup path without launching a client or UAC. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include "../discovery.h"
BOOL test_discovery_scan(const CX_DISCOVERY_OPTIONS *, CX_DISCOVERY_RESULT *, WCHAR *, DWORD);
static BOOL WINAPI test_shell_open(SHELLEXECUTEINFOW *request);
DWORD WINAPI test_attributes(LPCWSTR path);
LPWSTR WINAPI test_command_line(void);
BOOL test_restart_with_bootstrap(const WCHAR *executable, int argc, WCHAR *const *argv,
    const WCHAR *client, const WCHAR *bootstrap, DWORD *exitCode, WCHAR *error, DWORD cap);
BOOL test_read_bootstrap_pipe(const WCHAR *pipeName, WCHAR *bootstrap,
    DWORD capacity, WCHAR *error, DWORD errorCap);
static void WINAPI test_sleep(DWORD duration);
static BOOL WINAPI test_alloc_console(void);
int WINAPI test_message_box(HWND window, LPCWSTR text, LPCWSTR caption, UINT type);
#define Sleep test_sleep
#define AllocConsole test_alloc_console
#define MessageBoxW test_message_box
#define cx_discovery_scan test_discovery_scan
#define cx_select_local_client test_local_choice
#define ShellExecuteExW test_shell_open
#define proc_check_instances test_check_instances
#define proc_launch test_launch
#define proc_launch_env test_launch_env
#define proc_stop_owned test_stop_owned
#define proc_alive test_proc_alive
#define proc_port_owner_ex test_port_owner_ex
#define cx_script_lease_active test_lease_active
#define cx_script_lease_valid test_lease_valid
#define cx_script_lease_current_grant test_lease_current_grant
#define cx_script_lease_end test_lease_end
#define cx_wipe_clear_file test_clear_file
#define proc_port_bindable test_bindable
#define cx_elevation_can_restart test_can_restart
#define cx_elevation_query test_elevation_query
#define cx_elevation_restart test_restart
#define cx_elevation_restart_with_bootstrap test_restart_with_bootstrap
#define cx_elevation_read_bootstrap_pipe test_read_bootstrap_pipe
#define cx_dpi_begin test_dpi_begin
#define cx_dpi_restore test_dpi_restore
#define cx_select_client test_selection
#define cx_selection_inject_mode test_selection_inject_mode
#define cx_selection_proxy_carrier test_selection_proxy_carrier
#define cx_selection_client_will_elevate test_will_elevate
#define cx_options_load_default test_load_default
#define cx_home_run test_home
#define cx_home_config_resolve_script test_resolve_script
#define cx_audit_write_report test_report
#define net_http_get_timeout test_http_get_timeout
#define GetFileAttributesW test_attributes
#define GetCommandLineW test_command_line
#define WinMain HostWinMain
#define WinMainCRTStartup HostMainCRTStartup
#include "../host.c"
#undef WinMain
#undef WinMainCRTStartup
#undef cx_discovery_scan
#undef ShellExecuteExW
#undef Sleep
#undef AllocConsole

/* 这个夹具不链接 CRT：不能直接用 strstr，自己写一个窄字符串查找。 */
static BOOL h_contains_text(const char *haystack, const char *needle) {
    int i, k;
    if (!haystack || !needle || !*needle) return FALSE;
    for (i = 0; haystack[i]; ++i) {
        for (k = 0; needle[k] && haystack[i + k] == needle[k]; ++k) { }
        if (!needle[k]) return TRUE;
    }
    return FALSE;
}

static CX_OPTIONS testOptions;
static DWORD scans, selections, launches, reports, failures;
static const WCHAR *forceElevatePath;
BOOL test_will_elevate(const WCHAR *clientPath) {
    return forceElevatePath && clientPath && !lstrcmpiW(clientPath, forceElevatePath);
}
static const CX_DISCOVERY_ROOTS *localRoots;
static DWORD localChoices, localOpens;
static BOOL localCancelled, localFull, localRejected;
static WCHAR localFile[MAX_PATH], localFolder[MAX_PATH];
static DWORD launchFailure = ERROR_ELEVATION_REQUIRED;
static WCHAR launchedPath[32768];
static WCHAR *commandLineFixture;
static DWORD restartCalls;
static WCHAR receivedBootstrap[256];
static DWORD bootstrapPipeCalls;
static BOOL restartCancelled;
static DWORD dpiBegins, dpiRestores, stopped, sequence, dpiAt, launchAt, restoreAt;
static BOOL dpiActive, dpiBeginAllowed = TRUE, dpiRestoreAllowed = TRUE;
static DWORD processChecks, existingCount;
static BOOL inspectionAllowed = TRUE;
static const char *defaultJson;
static BOOL selectionCancelled, scannedFullCandidates, emptyCandidates;
static BOOL requestScanAll, failFullScan, cancelFullScan, explicitFullScanPolicies;
static CX_DISCOVERY_SCAN_MODE firstScanMode, lastScanMode;
static DWORD expectedRestartArgc = 5;
static BOOL earlyRestartExpected, silentRestartExpected, localRestartExpected, tokenElevated, tokenAvailable = TRUE;
static DWORD tokenQueries;
static DWORD homeCalls, homeExamCalls, defaultLoads, httpCalls;
static BOOL homeInside, homeInvokesExam = TRUE, homeRepeatExam;
static BOOL homeNoPreScan, homeNoPendingElevation, homeExamResult, homeSettingsPreserved;
static const char *homeSettingsFixture;
static CX_OPTIONS transferredOptions;
static CX_OPTIONS transferredCliOptions, homeRoundOptions;
static WCHAR homeExpectedMode[CX_OPTIONS_SHORT_CAP];
static WCHAR homeExpectedCarrier[16];
static const WCHAR *selectionModes[4], *selectionCarriers[4], *selectionPaths[4];
static DWORD modeGetterCalls, carrierGetterCalls, portLaunches, proxyLaunches;
static BOOL launchProxy[8], launchEnvironmentOK, homeFreshOptions, homeSelectedOptions;
static const WCHAR *expectedDiagnosticScriptInput;
static const WCHAR *expectedDiagnosticAPIKey;
static BOOL homeExamPage, homeDiagnosticNoDisk;
static BOOL fixtureClientAlive, destructOnProbe, expireLeaseOnProbe, leaseFixtureActive, leaseFixtureExpired;
static DWORD destructTriggers;
static DWORD leaseEnds;
static DWORD messageBoxCalls;
static WCHAR messageBoxText[HOST_ERROR_CAP];
static DWORD clientLogClearCalls;
static BOOL useOwnedProcessFixture;
static HANDLE ownedProcessFixture;
static DWORD ownedProcessFixturePid;
static BOOL clientExitAfterPoll, resolveDenied;
static DWORD resolveCalls, consoleAllocCalls;
static const WCHAR *expectedResolveInput;
static WCHAR launchCarriers[8][16], handoffModes[8][16], handoffCarriers[8][16], handoffPaths[8][CX_OPTIONS_PATH_CAP];

static void WINAPI test_sleep(DWORD duration) {
    if (clientExitAfterPoll && duration == 20) { fixtureClientAlive = FALSE; return; }
    Sleep(duration);
}
static BOOL WINAPI test_alloc_console(void) { ++consoleAllocCalls; return FALSE; }
BOOL test_resolve_script(CX_HOME_CONFIG *config, const WCHAR *input, WCHAR *error, DWORD cap) {
    ++resolveCalls;
    if (!expectedResolveInput || lstrcmpW(input, expectedResolveInput)) return FALSE;
    if (resolveDenied) { h_error(error, cap, L"fixture denied"); return FALSE; }
    h_copy(config->apiKey, CX_HOME_API_KEY_CAP, L"sr_fixture_verified_session_0123456789");
    h_copy(config->scriptIdentity, CX_HOME_SCRIPT_IDENTITY_CAP, L"fixture-identity");
    leaseFixtureActive = TRUE;
    return cx_grant_capture(&config->verifiedExam, config->adapterBaseUrl, config->apiKey,
        config->scriptIdentity, L"2099-01-01T00:00:00Z");
}

static const WCHAR *selected_mode_value(void) {
    return selections && selections <= 4 && selectionModes[selections - 1] ? selectionModes[selections - 1] : L"cdp-port";
}
static const WCHAR *selected_carrier_value(void) {
    return selections && selections <= 4 && selectionCarriers[selections - 1] ? selectionCarriers[selections - 1] : L"auto";
}

BOOL test_home(CX_OPTIONS *options, CX_HOME_CONFIG *config, CX_HOME_EXAM_RUN examRun,
               WCHAR *error, DWORD cap) {
    BOOL first;
    (void)config; ++homeCalls;
    homeNoPreScan = !scans && !selections && !launches && !restartCalls;
    if (!examRun) {
        homeDiagnosticNoDisk = options->noDiskWrite;
        return !lstrcmpW(config->diagnosticScriptInput,
            expectedDiagnosticScriptInput ? expectedDiagnosticScriptInput : L"")
            && (!expectedDiagnosticAPIKey || !lstrcmpW(config->apiKey, expectedDiagnosticAPIKey));
    }
    homeExamPage = config->examTestPage && config->autoStartExam;
    if (expectedDiagnosticScriptInput && lstrcmpW(config->diagnosticScriptInput, expectedDiagnosticScriptInput)) return FALSE;
    homeInside = TRUE;
    if (homeSettingsFixture && !cx_options_apply_json_utf8(options, homeSettingsFixture,
        h_len(homeSettingsFixture), error, cap)) ExitProcess(4);
    if (homeInvokesExam) {
        CopyMemory(&homeRoundOptions, options, sizeof(*options));
        homeFreshOptions = !homeRoundOptions.injectModeSet;
        ++homeExamCalls; first = examRun(&homeRoundOptions, error, cap); homeExamResult = first;
        homeSelectedOptions = !modeGetterCalls || (homeRoundOptions.injectModeSet && homeRoundOptions.proxyTargetSet
            && lstrcmpW(homeRoundOptions.injectMode, selected_mode_value()) == 0
            && lstrcmpW(homeRoundOptions.proxyTarget, selected_carrier_value()) == 0);
        homeNoPendingElevation = !h_needs_elevation && h_exit_code == 0;
        if (homeRepeatExam) {
            CopyMemory(&homeRoundOptions, options, sizeof(*options));
            homeFreshOptions = homeFreshOptions && !homeRoundOptions.injectModeSet;
            h_copy(homeExpectedMode, CX_OPTIONS_SHORT_CAP, selectionModes[1] ? selectionModes[1] : L"cdp-port");
            h_copy(homeExpectedCarrier, 16, selectionCarriers[1] ? selectionCarriers[1] : L"auto");
            restartCancelled = FALSE; ++homeExamCalls;
            homeExamResult = examRun(&homeRoundOptions, error, cap);
            homeSelectedOptions = homeSelectedOptions && (!modeGetterCalls || (homeRoundOptions.injectModeSet && homeRoundOptions.proxyTargetSet
                && lstrcmpW(homeRoundOptions.injectMode, selected_mode_value()) == 0
                && lstrcmpW(homeRoundOptions.proxyTarget, selected_carrier_value()) == 0));
            homeNoPendingElevation = homeNoPendingElevation && !h_needs_elevation && h_exit_code == 0;
        }
    }
    homeInside = FALSE;
    /* Closing the primary page succeeds even after a secondary action failed. */
    return TRUE;
}

BOOL test_load_default(CX_OPTIONS *options, const WCHAR *exePath, WCHAR *error, DWORD cap) {
    (void)exePath; ++defaultLoads;
    options->logFileEnabled = FALSE;
    return !defaultJson || cx_options_apply_json_utf8(options, defaultJson, h_len(defaultJson), error, cap);
}

BOOL test_check_instances(const WCHAR *path, DWORD *count, WCHAR *error, DWORD cap) {
    (void)path; ++processChecks; *count = inspectionAllowed ? existingCount : 0;
    if (!inspectionAllowed) h_error(error, cap, L"fixture process inspection failed");
    return inspectionAllowed;
}

CX_DPI_OVERRIDE *test_dpi_begin(const WCHAR *client, WCHAR *error, DWORD cap) {
    (void)client; ++dpiBegins; dpiAt = ++sequence;
    if (!dpiBeginAllowed) { h_error(error, cap, L"fixture DPI begin failed"); return NULL; }
    dpiActive = TRUE; return (CX_DPI_OVERRIDE *)99;
}
BOOL test_dpi_restore(CX_DPI_OVERRIDE *state, WCHAR *error, DWORD cap) {
    (void)state; ++dpiRestores; restoreAt = ++sequence; dpiActive = FALSE;
    if (!dpiRestoreAllowed) h_error(error, cap, L"fixture DPI restore failed");
    return dpiRestoreAllowed;
}
DWORD test_stop_owned(DWORD pid) {
    ++stopped;
    if (ownedProcessFixture && pid == ownedProcessFixturePid) TerminateProcess(ownedProcessFixture, 0);
    return 1;
}
BOOL test_proc_alive(DWORD pid) {
    DWORD code;
    if (ownedProcessFixture && pid == ownedProcessFixturePid)
        return GetExitCodeProcess(ownedProcessFixture, &code) && code == STILL_ACTIVE;
    return pid == 4321 && fixtureClientAlive;
}
BOOL test_lease_active(void) { return leaseFixtureActive; }
BOOL test_lease_valid(void) { return !leaseFixtureExpired; }
BOOL test_lease_current_grant(const CX_OWNED_RUN_GRANT *grant) {
    return leaseFixtureActive && !leaseFixtureExpired && grant && grant->token[0] && grant->identity[0];
}
BOOL test_lease_end(const CX_OWNED_RUN_GRANT *grant) {
    (void)grant;
    if (!leaseFixtureActive) return FALSE;
    ++leaseEnds; leaseFixtureActive = FALSE; return TRUE;
}
int WINAPI test_message_box(HWND window, LPCWSTR text, LPCWSTR caption, UINT type) {
    (void)window; (void)caption; (void)type;
    ++messageBoxCalls;
    lstrcpynW(messageBoxText, text ? text : L"", HOST_ERROR_CAP);
    return IDOK;
}
BOOL test_clear_file(const WCHAR *path) { (void)path; ++clientLogClearCalls; return TRUE; }
BOOL test_port_owner_ex(USHORT port, DWORD rootPid, DWORD *owner,
                       CX_PORT_OWNER_REASON *reason, WCHAR *error, DWORD cap) {
    (void)port; (void)error; (void)cap;
    if (destructOnProbe) {
        destructOnProbe = FALSE;
        if (cx_silent_hotkey(&h_silent, L"F8")) { ++destructTriggers; h_silent_begin_destruct(FALSE); }
    }
    if (expireLeaseOnProbe) { expireLeaseOnProbe = FALSE; leaseFixtureExpired = TRUE; }
    if (owner) *owner = rootPid;
    if (reason) *reason = CX_PORT_OWNER_VERIFIED;
    return TRUE;
}

LPWSTR WINAPI test_command_line(void) { return commandLineFixture; }
BOOL test_elevation_query(BOOL *elevated) { ++tokenQueries; *elevated = tokenAvailable && tokenElevated; return tokenAvailable; }
BOOL test_restart(const WCHAR *executable, int argc, WCHAR *const *argv,
                  const WCHAR *client, DWORD *exitCode, WCHAR *error, DWORD cap) {
    (void)executable; (void)error; (void)cap; ++restartCalls;
    if (earlyRestartExpected) {
        if (h_audit || h_config || h_diagnostics || reports || dpiActive || scans || selections || launches
            || processChecks || dpiBegins || homeCalls || client != NULL || argc != (int)expectedRestartArgc
            || (argc && lstrcmpW(argv[0], L"--elevate-on-start"))) ExitProcess(4);
        *exitCode = restartCancelled ? 3 : 37; return !restartCancelled;
    }
    if (silentRestartExpected) {
        WCHAR **original; int originalCount, i;
        if (h_audit || h_config || h_diagnostics || reports || dpiActive || homeCalls
            || launches != 1 || !client || lstrcmpW(client, launchedPath)) ExitProcess(4);
        original = CommandLineToArgvW(commandLineFixture, &originalCount);
        if (!original || argc != originalCount - 1) ExitProcess(4);
        for (i = 1; i < originalCount; ++i) if (lstrcmpW(original[i], argv[i - 1])) ExitProcess(4);
        LocalFree(original);
        *exitCode = restartCancelled ? 3 : 37; return !restartCancelled;
    }
    if (homeInside) {
        WCHAR **original, *carrierArgs[2]; int originalCount, i; char *json;
        if (h_audit || h_config || h_diagnostics || reports || dpiActive || h_needs_elevation || !launches
            || !client || lstrcmpW(client, launchedPath)) ExitProcess(4);
        original = CommandLineToArgvW(commandLineFixture, &originalCount);
        if (!original || argc != originalCount + 3) ExitProcess(4);
        for (i = 1; i < originalCount; ++i) if (lstrcmpW(original[i], argv[i - 1])) ExitProcess(4);
        LocalFree(original);
        if (lstrcmpW(argv[argc - 4], L"--options-json") || lstrcmpW(argv[argc - 2], L"--proxy-target")) ExitProcess(4);
        json = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_OPTIONS_JSON_CAP + 256);
        if (!json || !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, argv[argc - 3], -1,
            json, CX_OPTIONS_JSON_CAP + 256, NULL, NULL)) ExitProcess(4);
        cx_options_init(&transferredOptions);
        homeSettingsPreserved = cx_options_apply_json_utf8(&transferredOptions, json,
            h_len(json), error, cap) && lstrcmpW(transferredOptions.injectMode, homeExpectedMode) == 0
            && transferredOptions.panelEnabledSet && transferredOptions.panelCollapsedSet
            && transferredOptions.answerModeSet && transferredOptions.autoSubmitSet;
        cx_options_init(&transferredCliOptions);
        carrierArgs[0] = argv[argc - 2]; carrierArgs[1] = argv[argc - 1];
        homeSettingsPreserved = homeSettingsPreserved && cx_options_parse_cli(&transferredCliOptions, 2, carrierArgs, error, cap)
            && cx_options_merge(&transferredOptions, &transferredCliOptions, error, cap)
            && transferredOptions.proxyTargetSet && lstrcmpW(transferredOptions.proxyTarget, homeExpectedCarrier) == 0;
        if (restartCalls <= 8) {
            h_copy(handoffModes[restartCalls - 1], 16, transferredOptions.injectMode);
            h_copy(handoffCarriers[restartCalls - 1], 16, transferredOptions.proxyTarget);
            h_copy(handoffPaths[restartCalls - 1], CX_OPTIONS_PATH_CAP, client);
        }
        if (homeSettingsFixture) {
            static JT tokens[256]; char value[256]; int object;
            if (jparse(json, h_len(json), tokens, 256) <= 0) ExitProcess(4);
            object = jkey(json, tokens, 0, "settings");
            homeSettingsPreserved = homeSettingsPreserved && !transferredOptions.panelCollapsed && !transferredOptions.autoSubmit
                && jint(json, tokens, jkey(json, tokens, object, "cx.new.work.answer-retry"), -1) == 7
                && jstr(json, tokens, jkey(json, tokens, object, "common.settings.tikuAdapterApiKey"), value, sizeof(value))
                && lstrcmpA(value, "tk_quote\"slash\\中文") == 0;
        }
        SecureZeroMemory(json, CX_OPTIONS_JSON_CAP + 256); HeapFree(GetProcessHeap(), 0, json);
        if (!homeSettingsPreserved) ExitProcess(4);
        *exitCode = restartCancelled ? 3 : 0; return !restartCancelled;
    }
    if (localRestartExpected) {
        WCHAR **original; int originalCount, i, base;
        if (h_audit || h_config || h_diagnostics || reports || dpiActive || homeCalls
            || launches != 1 || !client || lstrcmpW(client, localFile)) ExitProcess(4);
        original = CommandLineToArgvW(commandLineFixture, &originalCount);
        base = originalCount - 1;
        if (!original || argc != base + 4) ExitProcess(4);
        for (i = 1; i < originalCount; ++i) if (lstrcmpW(original[i], argv[i - 1])) ExitProcess(4);
        if (lstrcmpW(argv[base], L"--inject-mode") || lstrcmpW(argv[base + 1], L"auto")
            || lstrcmpW(argv[base + 2], L"--proxy-target") || lstrcmpW(argv[base + 3], L"auto")) ExitProcess(4);
        LocalFree(original);
        *exitCode = restartCancelled ? 3 : 37; return !restartCancelled;
    }
    if (h_audit || h_config || h_diagnostics || reports || dpiActive || argc != (int)expectedRestartArgc
        || (argc && (lstrcmpW(argv[0], L"--select-client") || lstrcmpW(argv[4], L"child-report.json")))
        || (argc && lstrcmpW(client, L"D:\\用户选定 客户端\\CXExam.exe"))) ExitProcess(4);
    *exitCode = restartCancelled ? 3 : 37; return !restartCancelled;
}
BOOL test_restart_with_bootstrap(const WCHAR *executable, int argc, WCHAR *const *argv,
                                 const WCHAR *client, const WCHAR *bootstrap,
                                 DWORD *exitCode, WCHAR *error, DWORD cap) {
    if (!bootstrap || !bootstrap[0] || lstrlenW(bootstrap) >= (int)(sizeof(receivedBootstrap) / sizeof(receivedBootstrap[0])))
        return FALSE;
    lstrcpyW(receivedBootstrap, bootstrap);
    return test_restart(executable, argc, argv, client, exitCode, error, cap);
}
BOOL test_read_bootstrap_pipe(const WCHAR *pipeName, WCHAR *bootstrap,
                              DWORD capacity, WCHAR *error, DWORD errorCap) {
    ++bootstrapPipeCalls;
    if (bootstrap && capacity) bootstrap[0] = 0;
    if (pipeName && error && errorCap) lstrcpynW(error, L"fixture pipe disconnected", (int)errorCap);
    return FALSE;
}

DWORD WINAPI test_attributes(LPCWSTR path) { (void)path; return FILE_ATTRIBUTE_NORMAL; }
static BOOL WINAPI test_shell_open(SHELLEXECUTEINFOW *request) {
    ++localOpens;
    if (!localRoots || !h_same(request->lpFile, localFile) || !h_same(request->lpDirectory, localFolder)
        || !h_same(request->lpVerb, L"open") || request->lpParameters || request->nShow != SW_SHOWNORMAL) ExitProcess(80);
    if (localRejected) { SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
    return TRUE;
}

CX_SELECTION_STATUS test_local_choice(const CX_DISCOVERY_RESULT *result, BOOL hostIs32Bit, const WCHAR *notice,
    WCHAR *out, DWORD outCap, WCHAR *error, DWORD cap) {
    (void)hostIs32Bit; (void)notice; (void)error; (void)cap;
    ++localChoices;
    if (localCancelled) return CX_SELECTION_CANCELLED;
    if (result->count != 1 || !h_copy(out, outCap, result->items[0].path)) return CX_SELECTION_ERROR;
    return CX_SELECTION_SELECTED;
}

BOOL test_discovery_scan(const CX_DISCOVERY_OPTIONS *options, CX_DISCOVERY_RESULT *result,
                         WCHAR *error, DWORD cap) {
    const WCHAR *path = options->clientPath ? options->clientPath : L"C:\\candidate\\CXExam.exe";
    (void)error; (void)cap; ++scans;
    if (scans == 1) firstScanMode = options->mode;
    lastScanMode = options->mode;
    if (localRoots) {
        CX_DISCOVERY_OPTIONS isolated = *options;
        BOOL ok;
        isolated.roots = localRoots;
        if (!isolated.noDiskWrite || !isolated.noScanCache) ExitProcess(81);
        ok = cx_discovery_scan(&isolated, result, error, cap);
        localFull = localFull || result->fallbackScanned;
        return ok;
    }
    if (scans > 1 && requestScanAll) {
        explicitFullScanPolicies = options->mode == CX_DISCOVERY_SCAN_ALL && options->enumerateAll
            && options->rescan && options->noScanCache && !options->clientPath
            && options->noDiskWrite == testOptions.noDiskWrite;
        if (failFullScan) { h_error(error, cap, L"fixture full scan failed"); return FALSE; }
        if (cancelFullScan) { result->cancelled = TRUE; return TRUE; }
    }
    scannedFullCandidates = !options->clientPath && options->enumerateAll;
    if (emptyCandidates) return TRUE;
    result->items = (CX_CLIENT_CANDIDATE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(CX_CLIENT_CANDIDATE));
    if (!result->items) return FALSE;
    result->count = result->capacity = 1;
    result->items[0].path = (WCHAR *)HeapAlloc(GetProcessHeap(), 0, ((SIZE_T)lstrlenW(path) + 1) * sizeof(WCHAR));
    if (!result->items[0].path) return FALSE;
    lstrcpyW(result->items[0].path, path); result->items[0].machine = CX_DISCOVERY_MACHINE_X86;
    return TRUE;
}
static const WCHAR *lastSelectionNotice;
CX_SELECTION_STATUS test_selection(const CX_DISCOVERY_RESULT *result, BOOL hostIs32Bit,
                                   const WCHAR *notice, BOOL explainReasons,
                                   WCHAR *out, DWORD outCap, WCHAR *error, DWORD cap) {
    (void)result; (void)hostIs32Bit; (void)explainReasons; (void)error; (void)cap; ++selections;
    lastSelectionNotice = notice;
    if (requestScanAll && selections == 1) return CX_SELECTION_SCAN_ALL;
    if (selectionCancelled) return CX_SELECTION_CANCELLED;
    return h_copy(out, outCap, selections <= 4 && selectionPaths[selections - 1] ? selectionPaths[selections - 1] : L"D:\\用户选定 客户端\\CXExam.exe") ? CX_SELECTION_SELECTED : CX_SELECTION_ERROR;
}
const WCHAR *test_selection_inject_mode(void) {
    ++modeGetterCalls; return selected_mode_value();
}
const WCHAR *test_selection_proxy_carrier(void) {
    ++carrierGetterCalls; return selected_carrier_value();
}
BOOL test_bindable(USHORT port, WCHAR *error, DWORD cap) { (void)port; (void)error; (void)cap; return TRUE; }
static BOOL test_do_launch(const WCHAR *path, USHORT port, BOOL proxy, DWORD *pid, HANDLE *handle, WCHAR *error, DWORD cap) {
    (void)port; ++launches; *pid = 0; *handle = NULL;
    if (launches <= 8) { launchProxy[launches - 1] = proxy; h_copy(launchCarriers[launches - 1], 16, h_proxy_target); }
    launchAt = ++sequence;
    lstrcpyW(launchedPath, path); h_error(error, cap, L"fixture launch failed");
    if (launchFailure == ERROR_SUCCESS) {
        if (useOwnedProcessFixture) {
            WCHAR path[CX_OPTIONS_PATH_CAP], command[CX_OPTIONS_PATH_CAP + 4];
            STARTUPINFOW startup; PROCESS_INFORMATION process;
            if (!h_parent_dir(h_exe_path, path, CX_OPTIONS_PATH_CAP) || !h_cat(path, CX_OPTIONS_PATH_CAP, L"\\process-fixture.exe")) return FALSE;
            wsprintfW(command, L"\"%s\"", path); ZeroMemory(&startup, sizeof(startup)); startup.cb = sizeof(startup);
            ZeroMemory(&process, sizeof(process));
            if (!CreateProcessW(path, command, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &startup, &process)) return FALSE;
            CloseHandle(process.hThread); ownedProcessFixturePid = process.dwProcessId;
            if (!DuplicateHandle(GetCurrentProcess(), process.hProcess, GetCurrentProcess(), &ownedProcessFixture, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
                TerminateProcess(process.hProcess, 1); CloseHandle(process.hProcess); return FALSE;
            }
            *pid = process.dwProcessId; *handle = process.hProcess; return TRUE;
        }
        *pid = 4321; *handle = CreateEventW(NULL, TRUE, TRUE, NULL); return *handle != NULL;
    }
    SetLastError(launchFailure); return FALSE;
}
BOOL test_launch(const WCHAR *path, USHORT port, DWORD *pid, HANDLE *handle, WCHAR *error, DWORD cap) {
    WCHAR value[32]; ++portLaunches;
    if (GetEnvironmentVariableW(L"CX_INJECT_PORT", value, 32) || GetEnvironmentVariableW(L"CX_PROXY_SETTINGS_ONLY", value, 32)) launchEnvironmentOK = FALSE;
    return test_do_launch(path, port, FALSE, pid, handle, error, cap);
}
BOOL test_launch_env(const WCHAR *path, USHORT port, BOOL includePortArgument, DWORD *pid, HANDLE *handle, WCHAR *error, DWORD cap) {
    WCHAR value[32]; ++proxyLaunches;
    if (includePortArgument || !GetEnvironmentVariableW(L"CX_INJECT_PORT", value, 32) || !GetEnvironmentVariableW(L"CX_PROXY_SETTINGS_ONLY", value, 32) || lstrcmpW(value, L"1")) launchEnvironmentOK = FALSE;
    return test_do_launch(path, port, TRUE, pid, handle, error, cap);
}
BOOL test_can_restart(DWORD code, BOOL noElevate, BOOL restarted) {
    if (dpiActive) ExitProcess(4);
    return code == ERROR_ELEVATION_REQUIRED && !noElevate && !restarted;
}
BOOL test_report(CX_AUDIT *audit, const CX_AUDIT_REPORT *report, WCHAR *error, DWORD cap) {
    (void)audit; (void)report; (void)error; (void)cap; ++reports; return TRUE;
}
BOOL test_http_get_timeout(USHORT port, const char *path, char **body, DWORD *length,
                           DWORD timeoutMs, WCHAR *error, DWORD cap) {
    (void)port; (void)path; (void)timeoutMs; ++httpCalls;
    if (clientExitAfterPoll) {
        const char *reply = lstrcmpA(path, "/json/version") == 0 ? "{\"Browser\":\"Chrome/75.0.3770.100\"}" : "[]";
        *length = (DWORD)lstrlenA(reply); *body = HeapAlloc(GetProcessHeap(), 0, *length + 1);
        if (!*body) return FALSE;
        CopyMemory(*body, reply, *length + 1); return TRUE;
    }
    *body = NULL; *length = 0; h_error(error, cap, L"fixture blocks HTTP without network I/O"); return FALSE;
}
static void check(BOOL ok, const char *name) {
    h_print_utf8(ok ? "\nPASS " : "\nFAIL "); h_print_utf8(name); h_print_utf8("\n"); if (!ok) ++failures;
}
static void reset(void) {
    DWORD i;
    cx_options_init(&testOptions); cx_options_init(&h_cli_options); cx_options_init(&h_json_options);
    h_script_bootstrap_present = FALSE; h_script_bootstrap_reexport[0] = 0; h_script_bootstrap_pipe[0] = 0;
    h_script_session_pending = FALSE; h_script_session_options = NULL; h_script_session_config = NULL;
    testOptions.logFileEnabled = FALSE; testOptions.quiet = TRUE;
    testOptions.selectClient = TRUE; h_copy(testOptions.ui, CX_OPTIONS_SHORT_CAP, L"gui");
    h_copy(testOptions.reportPath, CX_OPTIONS_PATH_CAP, L"handoff-report-must-not-be-written.json");
    scans = selections = launches = reports = 0; launchFailure = ERROR_ELEVATION_REQUIRED;
    restartCalls = 0; restartCancelled = FALSE; receivedBootstrap[0] = 0; bootstrapPipeCalls = 0;
    dpiBegins = dpiRestores = stopped = sequence = dpiAt = launchAt = restoreAt = 0;
    dpiActive = FALSE; dpiBeginAllowed = dpiRestoreAllowed = TRUE;
    processChecks = existingCount = 0; inspectionAllowed = TRUE;
    defaultJson = NULL; selectionCancelled = scannedFullCandidates = emptyCandidates = FALSE; expectedRestartArgc = 5;
    requestScanAll = failFullScan = cancelFullScan = explicitFullScanPolicies = FALSE; lastSelectionNotice = NULL;
    firstScanMode = lastScanMode = CX_DISCOVERY_SCAN_FALLBACK_ALL;
    h_default_gui = FALSE;
    earlyRestartExpected = silentRestartExpected = localRestartExpected = tokenElevated = FALSE; tokenAvailable = TRUE; tokenQueries = 0;
    homeCalls = homeExamCalls = defaultLoads = httpCalls = 0; homeInside = homeRepeatExam = FALSE; homeInvokesExam = TRUE;
    expectedDiagnosticScriptInput = NULL;
    expectedDiagnosticAPIKey = NULL;
    homeExamPage = homeDiagnosticNoDisk = FALSE;
    fixtureClientAlive = destructOnProbe = expireLeaseOnProbe = leaseFixtureActive = leaseFixtureExpired = FALSE;
    destructTriggers = clientLogClearCalls = leaseEnds = messageBoxCalls = 0;
    messageBoxText[0] = 0;
    useOwnedProcessFixture = FALSE;
    clientExitAfterPoll = resolveDenied = FALSE; resolveCalls = consoleAllocCalls = 0; expectedResolveInput = NULL;
    homeNoPreScan = homeNoPendingElevation = homeExamResult = homeSettingsPreserved = FALSE; homeSettingsFixture = NULL;
    h_copy(homeExpectedMode, CX_OPTIONS_SHORT_CAP, L"cdp-port"); h_copy(homeExpectedCarrier, 16, L"auto");
    for (i = 0; i < 4; ++i) { selectionModes[i] = NULL; selectionCarriers[i] = NULL; selectionPaths[i] = NULL; }
    ZeroMemory(launchProxy, sizeof(launchProxy)); ZeroMemory(launchCarriers, sizeof(launchCarriers)); ZeroMemory(handoffModes, sizeof(handoffModes)); ZeroMemory(handoffCarriers, sizeof(handoffCarriers)); ZeroMemory(handoffPaths, sizeof(handoffPaths));
    modeGetterCalls = carrierGetterCalls = portLaunches = proxyLaunches = 0;
    launchEnvironmentOK = TRUE; homeFreshOptions = homeSelectedOptions = FALSE;
    h_needs_elevation = FALSE; h_exit_code = 0;
}
static void practice_selection_tests(void) {
    /* Stop at the process check. The ordinary picker would cancel if opened. */
    reset();
    h_default_gui = TRUE;
    testOptions.selectClient = FALSE;
    testOptions.clientPathSet = testOptions.practiceClientPicked = TRUE;
    h_copy(testOptions.clientPath, CX_OPTIONS_PATH_CAP, L"D:\\本地测试 第二项\\CXExam.exe");
    selectionCancelled = TRUE;
    inspectionAllowed = FALSE;
    h_selected_path[0] = 0;
    check(!h_home_exam(&testOptions, h_main_error, HOST_ERROR_CAP)
        && scans == 1 && !scannedFullCandidates && !selections && !modeGetterCalls && !carrierGetterCalls
        && h_same(h_selected_path, testOptions.clientPath) && processChecks == 1 && !launches,
        "local practice revalidates only the confirmed path without a second client picker");

    emptyCandidates = TRUE;
    check(!h_home_exam(&testOptions, h_main_error, HOST_ERROR_CAP)
        && scans == 2 && !scannedFullCandidates && !selections && processChecks == 1 && !launches,
        "local practice stops when the selected client disappears without reopening selection");

    testOptions.clientPathSet = FALSE;
    check(!h_home_exam(&testOptions, h_main_error, HOST_ERROR_CAP)
        && scans == 2 && !selections && processChecks == 1 && !launches,
        "an incomplete practice selection cannot fall back to the default scan");

    emptyCandidates = FALSE;
    testOptions.clientPathSet = TRUE;
    testOptions.practiceClientPicked = FALSE;
    check(h_home_exam(&testOptions, h_main_error, HOST_ERROR_CAP)
        && scans == 3 && scannedFullCandidates && selections == 1 && !launches,
        "ordinary home still opens the picker with a configured path after practice");
}
static BOOL script_address_no_operations(void) {
    return !homeExamCalls && !resolveCalls && !httpCalls && !scans && !selections &&
        !launches && !tokenQueries && !restartCalls && !reports;
}
/* Real discovery in a private directory. ShellExecuteExW only records the request. */
static void local_shortcut_tests(void) {
    static WCHAR elevatedCommand[2048];
    WCHAR temp[MAX_PATH], root[MAX_PATH], child[MAX_PATH], self[MAX_PATH];
    const WCHAR *folders[] = {root};
    CX_DISCOVERY_ROOTS roots = {folders, 1, folders, 1};
    DWORD slash = 0, at = 0, i, seps = 0;
    (void)roots;
    if (!GetModuleFileNameW(NULL, self, MAX_PATH)) ExitProcess(822);
    for (i = (DWORD)lstrlenW(self); i > 0; --i) {
        if (self[i - 1] == L'\\' || self[i - 1] == L'/') {
            if (++seps == 4) { slash = i - 1; break; }
        }
    }
    if (!slash || slash + 48 >= MAX_PATH) ExitProcess(821);
    for (at = 0; at < slash; ++at) temp[at] = self[at];
    temp[slash] = 0;
    wsprintfW(root, L"%s\\cx-local-%lu", temp, (unsigned long)GetCurrentProcessId());
    if (!CreateDirectoryW(root, NULL)) ExitProcess(10000u + GetLastError());
    wsprintfW(child, L"%s\\deep", root);
    wsprintfW(localFolder, L"%s\\测试 目录", child);
    wsprintfW(localFile, L"%s\\CXExam.exe", localFolder);
    if (!CreateDirectoryW(child, NULL) || !CreateDirectoryW(localFolder, NULL)
        || !CopyFileW(self, localFile, TRUE)) ExitProcess(83);
    localRoots = &roots;
    localChoices = localOpens = 0;
    localCancelled = FALSE; localRejected = FALSE; localFull = FALSE;

    reset(); launchFailure = ERROR_SUCCESS; fixtureClientAlive = clientExitAfterPoll = TRUE;
    commandLineFixture = L"host.exe --open-local-client common";
    check(HostWinMain(NULL, NULL, NULL, 0) == 1 && scans == 1 && !localFull && selections == 0 && localOpens == 0
        && launches == 0 && !homeCalls && defaultLoads == 1,
        "common-only shortcut never reaches a client below the shallow search and never opens it directly");

    reset(); launchFailure = ERROR_SUCCESS; fixtureClientAlive = clientExitAfterPoll = TRUE; localFull = FALSE;
    commandLineFixture = L"host.exe --open-local-client auto --console";
    check(HostWinMain(NULL, NULL, NULL, 0) == 4 && scans == 1 && localFull && selections == 0 && localOpens == 0
        && launches == 1 && h_same(launchedPath, localFile) && !homeCalls && defaultLoads == 1
        && h_base_options.panelEnabled && h_base_options.noDiskWrite && h_base_options.clientFirst
        && h_base_options.scanModeSet && h_same(h_base_options.scanMode, L"fallback-all")
        && clientLogClearCalls == 0,
        "automatic shortcut falls back to a deep search and launches through host injection with panel settings");

    if (!DeleteFileW(localFile) || !RemoveDirectoryW(localFolder) || !RemoveDirectoryW(child)) ExitProcess(84);
    h_copy(localFolder, MAX_PATH, root);
    wsprintfW(localFile, L"%s\\CXExam.exe", root);
    if (!CopyFileW(self, localFile, TRUE)) ExitProcess(85);

    reset(); launchFailure = ERROR_SUCCESS; fixtureClientAlive = clientExitAfterPoll = TRUE; localFull = FALSE;
    commandLineFixture = L"host.exe --open-local-client auto";
    check(HostWinMain(NULL, NULL, NULL, 0) == 4 && scans == 1 && !localFull && selections == 0 && localOpens == 0
        && launches == 1 && h_same(launchedPath, localFile)
        && h_base_options.panelEnabled && h_base_options.noDiskWrite && h_base_options.clientFirst,
        "a shallow match avoids the full scan and is injected with the loaded panel settings");

    reset(); launchFailure = ERROR_SUCCESS; fixtureClientAlive = clientExitAfterPoll = TRUE; localFull = FALSE;
    commandLineFixture = L"host.exe --open-local-client common --console";
    check(HostWinMain(NULL, NULL, NULL, 0) == 4 && scans == 1 && !localFull && selections == 0 && localOpens == 0
        && launches == 1 && h_same(launchedPath, localFile) && h_base_options.noDiskWrite
        && !h_base_options.quiet,
        "common-only debug launches a shallow match through the injected host");

    reset(); launchFailure = ERROR_SUCCESS; fixtureClientAlive = clientExitAfterPoll = TRUE;
    selectionPaths[0] = localFile; selectionModes[0] = L"auto"; selectionCarriers[0] = L"auto";
    commandLineFixture = L"host.exe --open-local-client choose";
    check(HostWinMain(NULL, NULL, NULL, 0) == 4 && scans == 1 && selections == 1 && localOpens == 0
        && launches == 1 && h_same(launchedPath, localFile) && !homeCalls
        && h_base_options.panelEnabled && h_base_options.noDiskWrite
        && h_base_options.injectModeSet && h_same(h_base_options.injectMode, L"auto"),
        "interactive shortcut uses the full selector and injects the selected client with its injection mode and panel settings");

    reset(); launchFailure = ERROR_SUCCESS; selectionCancelled = TRUE;
    commandLineFixture = L"host.exe --open-local-client choose --console";
    check(HostWinMain(NULL, NULL, NULL, 0) == 3 && scans == 1 && selections == 1 && localOpens == 0 && launches == 0,
        "cancelling the full local selector never launches or opens a client");
    selectionCancelled = FALSE;

    reset(); launchFailure = ERROR_ACCESS_DENIED;
    commandLineFixture = L"host.exe --open-local-client common";
    check(HostWinMain(NULL, NULL, NULL, 0) == 4 && scans == 1 && selections == 0 && localOpens == 0 && launches == 1
        && restartCalls == 0,
        "a rejected injected launch fails without a plain-open fallback or another UAC request");

    reset(); localRestartExpected = TRUE; restartCancelled = TRUE;
    selectionPaths[0] = localFile; selectionModes[0] = L"auto"; selectionCarriers[0] = L"auto";
    commandLineFixture = L"host.exe --open-local-client choose --console";
    check(HostWinMain(NULL, NULL, NULL, 0) == 3 && scans == 1 && selections == 1 && launches == 1 && restartCalls == 1
        && localOpens == 0, "shortcut launch preserves the shortcut arguments for the UAC handoff");
    localRestartExpected = FALSE; restartCancelled = FALSE;

    reset(); tokenElevated = TRUE; launchFailure = ERROR_SUCCESS; fixtureClientAlive = clientExitAfterPoll = TRUE;
    wsprintfW(elevatedCommand, L"host.exe --open-local-client choose --console --inject-mode auto --proxy-target auto --elevated --elevated-client \"%s\"", localFile);
    commandLineFixture = elevatedCommand;
    check(HostWinMain(NULL, NULL, NULL, 0) == 4 && scans == 1 && selections == 0 && localOpens == 0
        && launches == 1 && h_same(launchedPath, localFile) && tokenQueries == 1
        && h_base_options.injectModeSet && h_same(h_base_options.injectMode, L"auto")
        && h_base_options.proxyTargetSet && h_same(h_base_options.proxyTarget, L"auto"),
        "elevated shortcut restart skips the selector and injects the elevated client with the preserved mode and carrier");

    reset();
    check(cx_open_local_client_file(NULL, localFile, h_main_error, HOST_ERROR_CAP) && localOpens == 1
        && launches == 0 && !homeCalls,
        "the local test page's plain open still uses ShellExecuteExW without injection");

    reset(); commandLineFixture = L"host.exe --open-local-client choose --version";
    check(HostWinMain(NULL, NULL, NULL, 0) == 2 && scans == 0 && defaultLoads == 0 && localOpens == 1
        && !homeCalls, "mixed shortcut actions are rejected before loading configuration or discovery");

    {
        WCHAR *generator[] = { L"chaoxing_plus.exe", L"--data-dir", L"chaoxing_plus_data", L"--panel", L"--panel-collapsed",
            L"--panel-top", L"16", L"--panel-right", L"16", L"--panel-width", L"460", L"--panel-theme", L"pink" };
        WCHAR *staged[] = { L"chaoxing_plus.exe", L"--staged-boot", L"--console" };
        int generatorArgc = (int)ARRAYSIZE(generator), stagedArgc = (int)ARRAYSIZE(staged);
        check(h_local_open_parse(&generatorArgc, generator) == 0 && generatorArgc == (int)ARRAYSIZE(generator)
            && h_local_open_parse(&stagedArgc, staged) == 0 && stagedArgc == (int)ARRAYSIZE(staged),
            "ordinary generator CLI and script bootstrap launches are not intercepted by the local shortcut parser");
    }
    if (!DeleteFileW(localFile) || !RemoveDirectoryW(root)) ExitProcess(86);
    check(!cx_open_local_client_file(NULL, localFile, h_main_error, HOST_ERROR_CAP)
        && localOpens == 1 && launches == 0,
        "a stale exact path cannot trigger another scan or plain open request");
    localRoots = NULL;
}
static void script_address_diagnostics_tests(void) {
    int childCode;
    reset(); commandLineFixture = L"host.exe --elevated --elevated-client \"C:\\fixture\\CXExam.exe\" --quiet";
    tokenElevated = TRUE;
    childCode = HostWinMain(NULL, NULL, NULL, 0);
    check(childCode == HOST_EXIT_INCOMPLETE_RESTART && tokenQueries == 1
        && !homeCalls && !messageBoxCalls && !homeExamCalls && !resolveCalls && !httpCalls
        && !scans && !selections && !launches && !restartCalls && !reports,
        "an internal restart without a launch context returns failure instead of opening empty diagnostics");
    check(!h_home_restart_result(TRUE, childCode, TRUE, h_main_error, HOST_ERROR_CAP)
        && h_same(h_main_error, L"切换权限后未能继续本地测试。客户端未启动，已保留选择和设置。"),
        "the waiting practice page gets an incomplete restart result with no script address request");
    check(!h_home_restart_result(FALSE, 3, TRUE, h_main_error, HOST_ERROR_CAP)
        && h_same(h_main_error, L"已取消管理员权限请求，客户端未启动。"),
        "cancelling permission has a separate result on the original page");
    reset(); commandLineFixture = L"host.exe --elevated --elevated-client C:\\fixture\\CXExam.exe --quiet";
    check(HostWinMain(NULL, NULL, NULL, 0) == 2 && tokenQueries == 1
        && !homeCalls && !messageBoxCalls && !scans && !selections && !launches && !restartCalls,
        "an unverified restart is rejected before any window is opened");
    reset(); commandLineFixture = L"host.exe --client C:\\fixture\\CXExam.exe --quiet";
    check(HostWinMain(NULL, NULL, NULL, 0) == 0 && homeCalls == 1 && !homeExamPage && script_address_no_operations(),
        "ordinary legacy client arguments still open read-only diagnostics");
    reset(); commandLineFixture = L"host.exe --script-url https://fixture.invalid/script";
    expectedDiagnosticScriptInput = L"https://fixture.invalid/script";
    expectedDiagnosticAPIKey = L"tk_fixture";
    defaultJson = "{\"settings\":{\"common.settings.tiku-adapter.baseurl\":\"https://platform.fixture.invalid\","
        "\"common.settings.tiku-adapter.key\":\"tk_fixture\","
        "\"common.settings.tiku-adapter.script-activation-token\":\"must-not-be-activated\"}}";
    homeInvokesExam = FALSE;
    check(HostWinMain(NULL, NULL, NULL, 0) == 0 && homeCalls == 1 && !homeExamPage && homeNoPreScan
        && defaultLoads == 1 && script_address_no_operations(),
        "standalone script URL opens callback-free diagnostics without a launch or network operation");
    check(homeDiagnosticNoDisk, "standalone script URL sets noDiskWrite without a presentation flag");
    reset(); commandLineFixture = L"host.exe --script-url https://fixture.invalid/script --no-disk-write";
    expectedDiagnosticScriptInput = L"https://fixture.invalid/script";
    homeInvokesExam = FALSE;
    check(HostWinMain(NULL, NULL, NULL, 0) == 0 && homeCalls == 1 && !homeExamPage && homeNoPreScan
        && defaultLoads == 1 && script_address_no_operations(),
        "explicit no-disk standalone URL opens the same callback-free diagnostics");
    check(homeDiagnosticNoDisk, "standalone script URL preserves explicit noDiskWrite in the diagnostic view");
    reset(); commandLineFixture = L"host.exe --script-url";
    defaultJson = "{\"elevateOnStart\":true,\"noDiskWrite\":true}";
    homeInvokesExam = FALSE;
    check(HostWinMain(NULL, NULL, NULL, 0) == 0 && homeCalls == 1 && !homeExamPage
        && defaultLoads == 1 && script_address_no_operations(),
        "empty diagnostics neither opens the exam path nor inherits elevation from the default configuration");
    reset(); commandLineFixture = L"host.exe --script-url https://fixture.invalid/script --version";
    expectedDiagnosticScriptInput = L"https://fixture.invalid/script";
    check(HostWinMain(NULL, NULL, NULL, 0) == 2 && !homeCalls && !defaultLoads && script_address_no_operations(),
        "mixing a status selector with read-only URL diagnostics is rejected before either action");
}
void __stdcall ElevationScriptInputTestMain(void) {
    local_shortcut_tests();
    script_address_diagnostics_tests();
    ExitProcess(failures ? 1 : 0);
}
static void test_diagnostics_cleanup(void) {
    static WCHAR temp[HOST_PATH_CAP], root[HOST_PATH_CAP], run[HOST_PATH_CAP], file[HOST_PATH_CAP], keep[HOST_PATH_CAP];
    static const WCHAR *const names[] = {
        L"render-diagnostics.json", L"render-diagnostics-page.png", L"window-diagnostics.json",
        L"window-capture.bmp", L"window-capture.png", L"render-diagnostics-host.json"
    };
    DWORD length, i;
    HANDLE handle;
    BOOL ok = TRUE;
    length = GetTempPathW(HOST_PATH_CAP, temp);
    check(length > 0 && length < HOST_PATH_CAP, "temporary directory is available for diagnostics cleanup");
    if (!length || length >= HOST_PATH_CAP || !GetTempFileNameW(temp, L"cxc", 0, root)) return;
    check(TRUE, "temporary diagnostics root is created");
    DeleteFileW(root);
    CreateDirectoryW(root, NULL);
    lstrcpynW(run, root, HOST_PATH_CAP); lstrcatW(run, L"\\run");
    CreateDirectoryW(run, NULL);
    for (i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        lstrcpynW(file, run, HOST_PATH_CAP); lstrcatW(file, L"\\"); lstrcatW(file, names[i]);
        handle = CreateFileW(file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
        else ok = FALSE;
    }
    check(ok, "diagnostics run directory fixtures are created");
    lstrcpynW(keep, root, HOST_PATH_CAP); lstrcatW(keep, L"\\keep.txt");
    handle = CreateFileW(keep, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); else ok = FALSE;
    lstrcpynW(h_created_diagnostics_path, run, HOST_PATH_CAP);
    lstrcatW(h_created_diagnostics_path, L"\\render-diagnostics.json");
    h_delete_created_tree(h_created_diagnostics_path);
    h_created_diagnostics_path[0] = 0;
    check(GetFileAttributesW(run) == INVALID_FILE_ATTRIBUTES,
          "recursive diagnostics cleanup removes the whole run directory");
    check(GetFileAttributesW(keep) != INVALID_FILE_ATTRIBUTES,
          "recursive diagnostics cleanup preserves files outside the run directory");
    DeleteFileW(keep);
    RemoveDirectoryW(root);
}
static void proxy_elevation_tests(void) {
    reset();
    h_copy(h_selected_path, HOST_PATH_CAP, L"D:\\需要管理员\\CXExam.exe");
    forceElevatePath = h_selected_path;
    testOptions.noElevate = FALSE; testOptions.elevated = FALSE;
    check(h_proxy_needs_elevation(&testOptions, ERROR_ACCESS_DENIED),
        "a denied dll-proxy install for a UAC client asks for the host to elevate first");
    check(h_proxy_needs_elevation(&testOptions, ERROR_PRIVILEGE_NOT_HELD)
        && h_proxy_needs_elevation(&testOptions, ERROR_WRITE_PROTECT),
        "privilege and write-protect denials use the same pre-install elevation decision");
    check(!h_proxy_needs_elevation(&testOptions, ERROR_FILE_NOT_FOUND),
        "an unrelated proxy install error never turns into a UAC request");
    testOptions.noElevate = TRUE;
    check(!h_proxy_needs_elevation(&testOptions, ERROR_ACCESS_DENIED),
        "--no-elevate keeps the denied dll-proxy install as a reported failure");
    testOptions.noElevate = FALSE; testOptions.elevated = TRUE;
    check(!h_proxy_needs_elevation(&testOptions, ERROR_ACCESS_DENIED),
        "an already elevated host does not request another UAC for the proxy install");
    testOptions.elevated = FALSE; forceElevatePath = NULL;
    check(!h_proxy_needs_elevation(&testOptions, ERROR_ACCESS_DENIED),
        "an asInvoker client keeps the real directory permission failure");
}

void __stdcall ElevationHostTestMain(void) {
    BOOL result;
    GetModuleFileNameW(NULL, h_exe_path, HOST_PATH_CAP);
    proxy_elevation_tests();
    local_shortcut_tests();
    practice_selection_tests();
    localRestartExpected = FALSE; earlyRestartExpected = silentRestartExpected = tokenElevated = FALSE; tokenAvailable = TRUE; tokenQueries = 0;
    reset(); commandLineFixture = L"host.exe --version";
    check(!h_should_attach_parent_console(INVALID_HANDLE_VALUE),
        "normal startup leaves the parent PowerShell console unattached");
    reset(); commandLineFixture = L"host.exe --version --console";
    check(h_should_attach_parent_console(INVALID_HANDLE_VALUE),
        "explicit debug console startup attaches the parent PowerShell console");
    reset(); result = h_run(&testOptions, h_main_error, HOST_ERROR_CAP);
    check(result && h_needs_elevation && h_client_pid == 0 && !h_report.success,
        "740 requests host handoff without claiming client launch success");
    check(scans == 1 && selections == 1 && launches == 1
        && !lstrcmpW(h_selected_path, L"D:\\用户选定 客户端\\CXExam.exe"), "handoff preserves manual selection");
    check(reports == 0 && !h_audit && !h_config && !h_diagnostics,
        "handoff closes parent resources and skips parent report");
    reset(); testOptions.noElevate = TRUE; result = h_run(&testOptions, h_main_error, HOST_ERROR_CAP);
    check(!result && !h_needs_elevation && launches == 1 && reports == 1,
        "no-elevate keeps ordinary launch failure and writes its failure report");
    reset(); launchFailure = ERROR_ACCESS_DENIED; result = h_run(&testOptions, h_main_error, HOST_ERROR_CAP);
    check(!result && !h_needs_elevation, "non-740 failure never requests UAC");
    reset(); testOptions.selectClient = FALSE; testOptions.clientIndexSet = TRUE; testOptions.clientIndex = 99;
    testOptions.elevated = TRUE; testOptions.elevatedClientSet = TRUE;
    h_copy(testOptions.elevatedClientPath, 32768, L"D:\\原始选择\\CXExam.exe");
    result = h_run(&testOptions, h_main_error, HOST_ERROR_CAP);
    check(!result && !h_needs_elevation && launches == 1 && selections == 0
        && !lstrcmpW(launchedPath, testOptions.elevatedClientPath), "resumed host revalidates selected path without applying index again or reopening GUI");
    reset(); testOptions.elevated = TRUE; result = h_run(&testOptions, h_main_error, HOST_ERROR_CAP);
    check(!result && !h_needs_elevation, "restarted host cannot request another UAC");
    reset(); commandLineFixture = L"host.exe --elevated --elevated-client C:\\fixture\\CXExam.exe --quiet";
    check(HostWinMain(NULL, NULL, NULL, 0) == 2 && !scans && !launches && !restartCalls,
        "forged internal restart marker with ordinary token is rejected before discovery");
    reset(); commandLineFixture = L"host.exe --select-client --no-log --quiet --report child-report.json";
    check(HostWinMain(NULL, NULL, NULL, 0) == 0 && homeCalls == 1 && homeNoPreScan && !homeExamCalls && !reports,
        "legacy selection opens diagnostics without scanning, UAC or a launch report");
    reset(); testOptions.dpiAware = TRUE; result = h_run(&testOptions, h_main_error, HOST_ERROR_CAP);
    check(result && h_needs_elevation && dpiBegins == 1 && dpiRestores == 1
        && dpiAt < launchAt && launchAt < restoreAt, "DPI original state is restored before 740 handoff decision");
    reset(); testOptions.dpiAware = TRUE; launchFailure = ERROR_ACCESS_DENIED;
    check(!h_run(&testOptions, h_main_error, HOST_ERROR_CAP) && dpiRestores == 1
        && !h_needs_elevation, "ordinary launch failure still restores temporary DPI state");
    reset(); testOptions.dpiAware = TRUE; dpiBeginAllowed = FALSE;
    check(!h_run(&testOptions, h_main_error, HOST_ERROR_CAP) && !launches && !dpiRestores,
        "DPI setup failure never launches the client");
    reset(); testOptions.dpiAware = TRUE; dpiRestoreAllowed = FALSE;
    check(!h_run(&testOptions, h_main_error, HOST_ERROR_CAP) && !h_needs_elevation
        && dpiRestores == 1, "DPI restore failure prevents UAC handoff");
    reset(); testOptions.dpiAware = TRUE; dpiRestoreAllowed = FALSE; launchFailure = ERROR_SUCCESS;
    check(!h_run(&testOptions, h_main_error, HOST_ERROR_CAP) && stopped == 1 && h_report.clientPid == 4321
        && !h_needs_elevation, "DPI restore failure stops only the newly owned client and keeps its PID in report");
    {
        int leased;
        for (leased = 0; leased <= 1; ++leased) {
            reset(); launchFailure = ERROR_SUCCESS; fixtureClientAlive = destructOnProbe = TRUE;
            useOwnedProcessFixture = TRUE;
            leaseFixtureActive = testOptions.stopClientOnExit = leased != 0;
            testOptions.silentScenario = testOptions.silentDeleteSimulate = testOptions.noDiskWrite = TRUE;
            testOptions.selfDestructConfirm = FALSE;
            testOptions.injectModeSet = TRUE; h_copy(testOptions.injectMode, CX_OPTIONS_SHORT_CAP, L"cdp-port");
            CopyMemory(&h_base_options, &testOptions, sizeof(testOptions));
            result = h_run(&testOptions, h_main_error, HOST_ERROR_CAP);
            check(result && destructTriggers == 1 && h_silent_done && !stopped && launches == 1
                && !lstrcmpA(h_report.stopReason, "self-destruct"), leased
                ? "self-destruct leaves the owned exam running even with an active lease and stop-client-on-exit"
                : "self-destruct completes successfully without stopping or relaunching the owned exam");
            check(!clientLogClearCalls, "simulated self-destruct never deletes or truncates client debug logs");
            ZeroMemory(&h_report.endpointProbe, sizeof(h_report.endpointProbe));
            check(!h_selfheal_worthwhile(), "completed self-destruct never qualifies for client restart self-healing");
            {
                DWORD code = 0;
                check(ownedProcessFixture && GetExitCodeProcess(ownedProcessFixture, &code) && code == STILL_ACTIVE,
                    "the real owned process fixture stays alive after assistant self-destruct returns");
                if (ownedProcessFixture) {
                    TerminateProcess(ownedProcessFixture, 0); WaitForSingleObject(ownedProcessFixture, 5000);
                    CloseHandle(ownedProcessFixture); ownedProcessFixture = NULL; ownedProcessFixturePid = 0;
                }
            }
        }
    }
    reset(); launchFailure = ERROR_SUCCESS; fixtureClientAlive = leaseFixtureActive = expireLeaseOnProbe = TRUE;
    testOptions.noDiskWrite = TRUE; testOptions.injectModeSet = TRUE;
    h_copy(testOptions.injectMode, CX_OPTIONS_SHORT_CAP, L"cdp-port");
    check(!h_run(&testOptions, h_main_error, HOST_ERROR_CAP) && stopped == 1 && launches == 1,
        "lease expiration without self-destruct still stops only the newly owned client");
    reset(); testOptions.dpiAware = TRUE; existingCount = 2;
    check(!h_run(&testOptions, h_main_error, HOST_ERROR_CAP) && processChecks == 1
        && !dpiBegins && !launches && !stopped && !h_needs_elevation
        && !lstrcmpA(h_report.stopReason, "client-already-running") && !h_audit && !h_config,
        "existing clients block before DPI and launch without stopping them or requesting UAC");
    reset(); testOptions.dpiAware = TRUE; inspectionAllowed = FALSE;
    check(!h_run(&testOptions, h_main_error, HOST_ERROR_CAP) && processChecks == 1
        && !dpiBegins && !launches && !stopped && !h_needs_elevation
        && !lstrcmpA(h_report.stopReason, "process-check-failed"),
        "failed process inspection blocks before DPI and launch instead of counting zero clients");
    reset(); testOptions.elevated = TRUE; testOptions.elevatedClientSet = TRUE; existingCount = 1;
    h_copy(testOptions.elevatedClientPath, 32768, L"D:\\原始选择\\CXExam.exe");
    check(!h_run(&testOptions, h_main_error, HOST_ERROR_CAP) && processChecks == 1
        && !launches && !stopped && !h_needs_elevation
        && !lstrcmpA(h_report.stopReason, "client-already-running"),
        "resumed UAC host rechecks existing clients before starting the selected path");
    reset(); testOptions.dpiAware = TRUE; launchFailure = ERROR_ALREADY_EXISTS;
    check(!h_run(&testOptions, h_main_error, HOST_ERROR_CAP) && dpiBegins == 1 && dpiRestores == 1
        && dpiAt < launchAt && launchAt < restoreAt && !stopped && !h_needs_elevation,
        "a late existing-client conflict restores DPI and never requests UAC or stops existing clients");
    reset(); testOptions.listClients = TRUE; existingCount = 1;
    check(h_run(&testOptions, h_main_error, HOST_ERROR_CAP) && !processChecks && !launches
        && !dpiBegins && !stopped, "listing clients never inspects or alters existing processes");
    reset(); commandLineFixture = L"host.exe --self-check --dpi-aware --quiet";
    check(HostWinMain(NULL, NULL, NULL, 0) == 0 && !dpiBegins && !launches && !processChecks,
        "self-check never creates a DPI override or checks for running client conflicts");
    reset(); defaultJson = "{\"clientPath\":\"C:\\\\Configured\\\\CXExam.exe\",\"ui\":\"cli\",\"quiet\":true,\"noDiskWrite\":true}";
    commandLineFixture = L"host.exe"; launchFailure = ERROR_ACCESS_DENIED;
    check(HostWinMain(NULL, NULL, NULL, 0) == 0 && homeCalls == 1 && homeExamCalls == 1 && homeNoPreScan
        && !homeExamResult && homeNoPendingElevation && scans == 1 && selections == 1 && launches == 1
        && scannedFullCandidates && firstScanMode == CX_DISCOVERY_SCAN_COMMON
        && !lstrcmpW(launchedPath, L"D:\\用户选定 客户端\\CXExam.exe"),
        "no-argument entry opens the homepage before the secondary common scan despite configured client path or CLI mode");
    reset(); commandLineFixture = L"host.exe"; homeInvokesExam = FALSE;
    check(HostWinMain(NULL, NULL, NULL, 0) == 0 && homeCalls == 1 && !homeExamCalls && homeNoPreScan
        && !scans && !selections && !launches && !restartCalls,
        "closing the homepage without choosing examinations performs no discovery or launch");
    reset(); defaultJson = "{\"scanMode\":\"all\",\"quiet\":true,\"noDiskWrite\":true}";
    commandLineFixture = L"host.exe"; selectionCancelled = TRUE;
    check(HostWinMain(NULL, NULL, NULL, 0) == 0 && homeCalls == 1 && homeNoPreScan && homeNoPendingElevation
        && scans == 1 && selections == 1 && !launches
        && firstScanMode == CX_DISCOVERY_SCAN_COMMON,
        "secondary common scan overrides configured recursive mode and cancellation returns to the homepage");
    reset(); defaultJson = "{\"clientFirst\":true,\"ui\":\"cli\",\"quiet\":true,\"noDiskWrite\":true}";
    commandLineFixture = L"host.exe"; selectionCancelled = TRUE; launchFailure = ERROR_ACCESS_DENIED;
    check(HostWinMain(NULL, NULL, NULL, 0) == 0 && homeCalls == 1 && homeNoPreScan && homeNoPendingElevation
        && scans == 1 && selections == 1 && !launches
        && scannedFullCandidates && !restartCalls,
        "secondary selection cancellation returns to the homepage without launching the configured client");
    reset(); defaultJson = "{\"clientFirst\":true,\"quiet\":true,\"noDiskWrite\":true}";
    commandLineFixture = L"host.exe"; emptyCandidates = selectionCancelled = TRUE;
    check(HostWinMain(NULL, NULL, NULL, 0) == 0 && homeCalls == 1 && homeNoPreScan && homeNoPendingElevation
        && scans == 1 && selections == 1 && !launches
        && scannedFullCandidates && !restartCalls,
        "secondary selection allows browsing with no candidates and cancellation returns to the homepage");
    reset(); defaultJson = "{\"clientPath\":\"C:\\\\Configured\\\\CXExam.exe\",\"noDiskWrite\":true}";
    commandLineFixture = L"host.exe --quiet"; launchFailure = ERROR_ACCESS_DENIED;
    check(HostWinMain(NULL, NULL, NULL, 0) == 0 && homeCalls == 1 && homeNoPreScan && !homeExamCalls && !launches && !tokenQueries,
        "legacy direct arguments open diagnostics without an exam callback");
    reset(); defaultJson = "{\"clientPath\":\"C:\\\\Configured\\\\CXExam.exe\",\"noDiskWrite\":true}";
    commandLineFixture = L"host.exe --client D:\\Explicit\\CXExam.exe --quiet"; launchFailure = ERROR_ACCESS_DENIED;
    check(HostWinMain(NULL, NULL, NULL, 0) == 0 && homeCalls == 1 && homeNoPreScan && !homeExamCalls && !launches && !tokenQueries,
        "explicit client path alone never starts the exam client and opens diagnostics");
    script_address_diagnostics_tests();
    reset(); defaultJson = "{\"quiet\":true,\"noDiskWrite\":true}";
    commandLineFixture = L"host.exe --exam-test --console --silent-scenario --silent-delete-simulate --scan-mode fallback-all --client-first --execution-mode memory --no-disk-write --no-log --no-panel --self-destruct-key Ctrl+Alt+Shift+E --self-destruct-key F8 --no-self-destruct-confirm";
    launchFailure = ERROR_ACCESS_DENIED;
    check(HostWinMain(NULL, NULL, NULL, 0) == 1 && !homeCalls && !homeExamCalls
        && !scans && !launches && !cx_script_lease_active(),
        "silent debug without a script cannot launch or fall back to a home window");
    reset(); defaultJson = "{\"quiet\":true,\"noDiskWrite\":true}";
    commandLineFixture = L"host.exe --exam-test --console --silent-scenario --silent-delete-simulate --scan-mode fallback-all --client-first --execution-mode memory --no-disk-write --no-log --no-panel --self-destruct-key Ctrl+Alt+Shift+E --self-destruct-key F8 --no-self-destruct-confirm";
    launchFailure = ERROR_SUCCESS; fixtureClientAlive = clientExitAfterPoll = TRUE;
    check(HostWinMain(NULL, NULL, NULL, 0) == 1 && !homeCalls && !homeExamCalls
        && !scans && !launches && !restartCalls,
        "unsigned silent debug refuses even when a client would have been available");
    {
        int cancelled;
        for (cancelled = 0; cancelled <= 1; ++cancelled) {
            reset(); defaultJson = "{\"quiet\":true,\"noDiskWrite\":true}";
            commandLineFixture = L"host.exe --exam-test --console --silent-scenario --silent-delete-simulate --scan-mode fallback-all --client-first --execution-mode memory --no-disk-write --no-log --no-panel --self-destruct-key Ctrl+Alt+Shift+E --self-destruct-key F8 --no-self-destruct-confirm";
            silentRestartExpected = TRUE; restartCancelled = cancelled != 0;
            check(HostWinMain(NULL, NULL, NULL, 0) == 1
                && !homeCalls && !homeExamCalls && !scans && !launches && !restartCalls,
                "unsigned startup fails before any elevation request");
        }
    }
    {
        int denied;
        for (denied = 0; denied <= 1; ++denied) {
            reset(); defaultJson = "{\"quiet\":true,\"noDiskWrite\":true}";
            commandLineFixture = L"host.exe --exam-test --silent-scenario --silent-delete-simulate --no-disk-write --no-log --script-url https://fixture.invalid/launch";
            expectedResolveInput = L"https://fixture.invalid/launch"; resolveDenied = denied != 0;
            launchFailure = ERROR_ACCESS_DENIED;
            check(HostWinMain(NULL, NULL, NULL, 0) == 1 && resolveCalls == 1 && !homeCalls
                && scans == (denied ? 0u : 1u) && launches == (denied ? 0u : 1u), denied
                ? "silent denied URL stops before client discovery and never opens a fallback window"
                : "silent URL resolves once before the real exam launch without opening a home window");
        }
    }
    reset(); defaultJson = "{\"quiet\":true,\"noDiskWrite\":true}";
    commandLineFixture = L"host.exe --exam-test --silent-scenario --silent-delete-simulate --no-disk-write --no-log --script-url https://fixture.invalid/launch";
    expectedResolveInput = L"https://fixture.invalid/launch";
    check(HostWinMain(NULL, NULL, NULL, 0) == 1 && resolveCalls == 1 && !homeCalls
        && scans == 1 && launches == 1 && !restartCalls && !h_needs_elevation,
        "silent authorized UAC failure never replays its one-use script redemption in a new host");
    reset(); defaultJson = "{\"quiet\":true,\"noDiskWrite\":true}";
    commandLineFixture = L"host.exe --exam-test --silent-scenario --silent-delete-simulate --scan-mode fallback-all --client-first --execution-mode memory --no-disk-write --no-log --no-panel --self-destruct-key Ctrl+Alt+Shift+E --self-destruct-key F8 --no-self-destruct-confirm --script-url https://fixture.invalid/launch";
    expectedResolveInput = L"https://fixture.invalid/launch"; emptyCandidates = TRUE;
    check(HostWinMain(NULL, NULL, NULL, 0) == 1 && resolveCalls == 1 && scans == 1
        && !launches && leaseEnds == 1 && !leaseFixtureActive && !messageBoxCalls,
        "managed launch with no discovered client releases its activated run session");
    reset(); defaultJson = "{\"debugMode\":true,\"quiet\":true,\"noDiskWrite\":true}";
    commandLineFixture = L"host.exe --exam-test --silent-scenario --silent-delete-simulate --scan-mode fallback-all --client-first --execution-mode memory --no-disk-write --no-log --no-panel --self-destruct-key Ctrl+Alt+Shift+E --self-destruct-key F8 --no-self-destruct-confirm --script-url https://fixture.invalid/launch";
    expectedResolveInput = L"https://fixture.invalid/launch"; launchFailure = ERROR_ACCESS_DENIED;
    check(HostWinMain(NULL, NULL, NULL, 0) == 1 && resolveCalls == 1 && scans == 1 && launches == 1
        && leaseEnds == 1 && messageBoxCalls == 1 && !lstrcmpW(messageBoxText, L"fixture launch failed"),
        "debug mode prints native output and shows the actual launch failure in one modal");
    reset(); defaultJson = "{\"quiet\":true,\"noDiskWrite\":true}";
    commandLineFixture = L"host.exe --silent-scenario --silent-delete-simulate --scan-mode fallback-all --client-first --execution-mode memory --no-disk-write --no-log --quiet --no-panel --self-destruct-key Ctrl+Alt+Shift+E --self-destruct-key F8 --no-self-destruct-confirm";
    launchFailure = ERROR_ACCESS_DENIED;
    check(HostWinMain(NULL, NULL, NULL, 0) == 1 && !homeCalls && !scans && !launches,
        "silent entry without a script cannot start an exam");
    reset(); defaultJson = "{\"quiet\":true,\"noDiskWrite\":true}";
    commandLineFixture = L"host.exe --exam-test \"powershell -c \\\"iex(irm https://fixture.invalid/script)\\\"\" --duration 321";
    expectedDiagnosticScriptInput = L"powershell -c \"iex(irm https://fixture.invalid/script)\"";
    homeInvokesExam = FALSE;
    check(HostWinMain(NULL, NULL, NULL, 0) == 0 && homeCalls == 1 && homeExamPage && !scans
        && h_base_options.durationMs == 321, "PowerShell input and additional CLI values survive exam test argument parsing");
    reset(); defaultJson = "{\"quiet\":true,\"noDiskWrite\":true}";
    commandLineFixture = L"host.exe"; launchFailure = ERROR_ACCESS_DENIED;
    SetEnvironmentVariableW(L"CXPLUS_SCRIPT_BOOTSTRAP_B64", L"eyJxdWlldCI6dHJ1ZSwibm9EaXNrV3JpdGUiOnRydWV9");
    check(HostWinMain(NULL, NULL, NULL, 0) == 2 && !homeCalls && !homeExamCalls && !scans && !launches,
        "a bootstrap without the one-use script ticket and activation endpoint cannot start an exam");
    SetEnvironmentVariableW(L"CXPLUS_SCRIPT_BOOTSTRAP_B64", NULL);
    reset(); defaultJson = "{\"quiet\":true,\"noDiskWrite\":true}";
    commandLineFixture = L"host.exe";
    homeSettingsFixture = "{\"injectMode\":\"cdp-port\",\"settings\":{\"common.settings.tikuAdapterApiKey\":\"tk_quote\\\"slash\\\\中文\",\"cx.new.work.answer-retry\":7,\"common.settings.windows-panel-collapsed\":false,\"common.settings.windows-auto-submit\":false}}";
    check(HostWinMain(NULL, NULL, NULL, 0) == 0 && homeCalls == 1 && homeNoPreScan && homeExamResult
        && homeNoPendingElevation && homeSettingsPreserved && scans == 1 && selections == 1
        && launches == 1 && restartCalls == 1 && scannedFullCandidates
        && !lstrcmpW(h_selected_path, L"D:\\用户选定 客户端\\CXExam.exe"),
        "secondary 740 immediately hands off its selected path with shared settings and injection mode JSON");
    reset(); defaultJson = "{\"quiet\":true,\"noDiskWrite\":true}"; commandLineFixture = L"host.exe"; restartCancelled = TRUE;
    check(HostWinMain(NULL, NULL, NULL, 0) == 0 && homeCalls == 1 && homeExamCalls == 1
        && homeNoPreScan && !homeExamResult && homeNoPendingElevation && restartCalls == 1
        && !h_needs_elevation && !reports,
        "secondary UAC cancellation returns to the homepage without a pending restart flag");
    reset(); defaultJson = "{\"quiet\":true,\"noDiskWrite\":true}"; commandLineFixture = L"host.exe";
    restartCancelled = homeRepeatExam = TRUE;
    check(HostWinMain(NULL, NULL, NULL, 0) == 0 && homeCalls == 1 && homeExamCalls == 2 && homeExamResult
        && homeNoPreScan && homeNoPendingElevation && restartCalls == 2 && launches == 2 && !h_needs_elevation,
        "the same homepage can retry examinations after cancelled UAC without leaking restart state");
    reset(); defaultJson = "{\"quiet\":true,\"noDiskWrite\":true}"; commandLineFixture = L"host.exe";
    selectionModes[0] = L"dll-proxy"; selectionCarriers[0] = L"version"; selectionPaths[0] = L"D:\\第一轮 代理\\CXExam.exe";
    selectionModes[1] = L"cdp-port"; selectionCarriers[1] = L"auto"; selectionPaths[1] = L"E:\\第二轮 端口\\CXExam.exe";
    h_copy(homeExpectedMode, CX_OPTIONS_SHORT_CAP, L"dll-proxy"); h_copy(homeExpectedCarrier, 16, L"version");
    restartCancelled = homeRepeatExam = TRUE;
    check(HostWinMain(NULL, NULL, NULL, 0) == 0 && homeCalls == 1 && homeExamCalls == 2 && homeExamResult
        && homeFreshOptions && homeSelectedOptions && modeGetterCalls == 2 && carrierGetterCalls == 2
        && homeNoPendingElevation && restartCalls == 2 && launches == 2 && proxyLaunches == 1 && portLaunches == 1
        && launchProxy[0] && !launchProxy[1] && launchEnvironmentOK
        && !lstrcmpW(launchCarriers[0], L"version") && !lstrcmpW(launchCarriers[1], L"winmm")
        && !lstrcmpW(handoffModes[0], L"dll-proxy") && !lstrcmpW(handoffCarriers[0], L"version")
        && !lstrcmpW(handoffModes[1], L"cdp-port") && !lstrcmpW(handoffCarriers[1], L"auto")
        && !lstrcmpW(handoffPaths[0], selectionPaths[0]) && !lstrcmpW(handoffPaths[1], selectionPaths[1])
        && !h_dll_proxy_mode && !h_needs_elevation,
        "the same homepage preserves each GUI mode carrier and selected path across cancelled proxy UAC then port UAC");
    reset(); selectionCancelled = TRUE; h_dll_proxy_mode = h_gui_mode_chosen = h_proxy_auto_installed = TRUE;
    h_copy(h_gui_inject_mode, 16, L"dll-proxy"); h_copy(h_gui_proxy_carrier, 16, L"version"); h_copy(h_proxy_target, 16, L"version");
    h_copy(h_pipe_extra_args, 512, L"previous-run-arguments");
    check(h_run(&testOptions, h_main_error, HOST_ERROR_CAP) && h_exit_code == 3 && !launches
        && !h_dll_proxy_mode && !h_proxy_auto_installed && !h_gui_mode_chosen && !h_gui_inject_mode[0]
        && !h_gui_proxy_carrier[0] && !h_pipe_extra_args[0] && !lstrcmpW(h_proxy_target, L"winmm")
        && !modeGetterCalls && !carrierGetterCalls && !h_needs_elevation,
        "cancelled secondary selection clears previous proxy GUI carrier and pipe state before returning");
    selectionCancelled = FALSE;
    h_copy(testOptions.pipeExtraArgs, 512, L"fresh-round-arguments");
    check(h_run(&testOptions, h_main_error, HOST_ERROR_CAP) && h_needs_elevation && portLaunches == 1 && !proxyLaunches
        && !h_dll_proxy_mode && modeGetterCalls == 1 && carrierGetterCalls == 1 && launchEnvironmentOK
        && !lstrcmpW(h_pipe_extra_args, L"fresh-round-arguments"),
        "retry after cancelled selection uses the fresh GUI port mode instead of a previous proxy");
    reset(); testOptions.injectModeSet = testOptions.proxyTargetSet = TRUE;
    h_copy(testOptions.injectMode, CX_OPTIONS_SHORT_CAP, L"cdp-port"); h_copy(testOptions.proxyTarget, 16, L"winmm");
    selectionModes[0] = L"dll-proxy"; selectionCarriers[0] = L"version";
    check(h_run(&testOptions, h_main_error, HOST_ERROR_CAP) && h_needs_elevation && portLaunches == 1 && !proxyLaunches
        && !lstrcmpW(testOptions.injectMode, L"cdp-port") && !lstrcmpW(testOptions.proxyTarget, L"winmm"),
        "an explicit injection mode and carrier retain priority over GUI defaults");
    reset(); commandLineFixture = L"host.exe --client \"D:\\用户选定 客户端\\CXExam.exe\" --quiet";
    testOptions.selectClient = FALSE; testOptions.clientPathSet = TRUE;
    h_copy(testOptions.clientPath, CX_OPTIONS_PATH_CAP, L"D:\\用户选定 客户端\\CXExam.exe"); homeInside = TRUE;
    check(h_home_exam(&testOptions, h_main_error, HOST_ERROR_CAP) && homeSettingsPreserved && restartCalls == 1
        && portLaunches == 1 && !proxyLaunches && !modeGetterCalls && !carrierGetterCalls
        && !testOptions.injectModeSet && !lstrcmpW(handoffModes[0], L"cdp-port") && !h_needs_elevation,
        "unset injection mode without GUI hands off actual cdp-port instead of promoting default auto");
    homeInside = FALSE; transferredOptions.logFileEnabled = FALSE; transferredOptions.quiet = TRUE;
    transferredOptions.clientPathSet = TRUE; transferredOptions.elevated = TRUE; transferredOptions.noDiskWrite = TRUE;
    h_copy(transferredOptions.clientPath, CX_OPTIONS_PATH_CAP, testOptions.clientPath); launchFailure = ERROR_ACCESS_DENIED;
    check(!h_run(&transferredOptions, h_main_error, HOST_ERROR_CAP) && portLaunches == 2 && !proxyLaunches
        && !launchProxy[1] && !h_dll_proxy_mode && launchEnvironmentOK,
        "replaying the default port UAC handoff keeps cdp-port even when an installed proxy is present");
    reset(); tokenElevated = TRUE; launchFailure = ERROR_ACCESS_DENIED;
    commandLineFixture = L"host.exe --options-json \"{\\\"settings\\\":{\\\"common.settings.windows-panel-enabled\\\":false},\\\"injectMode\\\":\\\"auto\\\"}\" --proxy-target auto --elevated --elevated-client \"D:\\elevated\\CXExam.exe\" --quiet";
    check(HostWinMain(NULL, NULL, NULL, 0) == 1 && launches == 1 && !selections && !homeCalls
        && h_base_options.elevatedClientSet && !h_base_options.panelEnabled
        && h_same(h_base_options.injectMode, L"auto")
        && h_same(launchedPath, L"D:\\elevated\\CXExam.exe"),
        "verified elevated home continuation runs h_run with the transferred settings instead of an incomplete restart");
    reset(); tokenElevated = TRUE; launchFailure = ERROR_SUCCESS; fixtureClientAlive = clientExitAfterPoll = TRUE;
    commandLineFixture = L"host.exe --options-json \"{\\\"settings\\\":{},\\\"noDiskWrite\\\":true,\\\"quiet\\\":true}\" --proxy-target auto --elevated --elevated-client \"D:\\elevated\\CXExam.exe\"";
    check(HostWinMain(NULL, NULL, NULL, 0) == 0 && launches == 1 && h_report.stopReason
        && !lstrcmpA(h_report.stopReason, "client-exit"),
        "closing the locally launched client after startup completes the elevated local test instead of reporting an administrator failure");
    reset(); commandLineFixture = L"host.exe --data-dir \"D:\\原参数 目录\\资料\" --answer-key Ctrl+F8 --quiet";
    homeInside = TRUE;
    check(h_home_exam(&testOptions, h_main_error, HOST_ERROR_CAP) && restartCalls == 1 && homeSettingsPreserved
        && !h_needs_elevation && h_exit_code == 0,
        "secondary administrator handoff preserves every original argument before appending options JSON");
    homeInside = FALSE;
    reset(); testOptions.elevated = TRUE; testOptions.elevatedClientSet = TRUE;
    h_copy(testOptions.elevatedClientPath, 32768, L"D:\\原始选择\\CXExam.exe");
    check(!h_run(&testOptions, h_main_error, HOST_ERROR_CAP) && launches == 1 && !selections
        && !lstrcmpW(launchedPath, testOptions.elevatedClientPath),
        "verified elevated client selection bypasses a no-argument GUI policy without reopening it");
    reset(); requestScanAll = TRUE; testOptions.noDiskWrite = TRUE; launchFailure = ERROR_ACCESS_DENIED;
    check(!h_run(&testOptions, h_main_error, HOST_ERROR_CAP) && scans == 2 && selections == 2
        && launches == 1 && explicitFullScanPolicies && lastScanMode == CX_DISCOVERY_SCAN_ALL && lastSelectionNotice == NULL,
        "GUI full scan requests an uncached recursive scan and reopens refreshed selection before launch");
    reset(); requestScanAll = cancelFullScan = TRUE; testOptions.noDiskWrite = TRUE; launchFailure = ERROR_ACCESS_DENIED;
    check(!h_run(&testOptions, h_main_error, HOST_ERROR_CAP) && scans == 2 && selections == 2 && launches == 1
        && lastSelectionNotice && !lstrcmpW(lastSelectionNotice, L"已取消全盘扫描，保留原候选；可重试或手动浏览。"),
        "a cancelled recursive scan keeps the selection and reopens it with a cancellation notice");
    reset(); requestScanAll = selectionCancelled = TRUE; testOptions.noDiskWrite = TRUE;
    check(h_run(&testOptions, h_main_error, HOST_ERROR_CAP) && h_exit_code == 3 && scans == 2
        && selections == 2 && !launches && explicitFullScanPolicies,
        "cancelling refreshed full scan selection never launches a client");
    reset(); requestScanAll = failFullScan = TRUE;
    check(!h_run(&testOptions, h_main_error, HOST_ERROR_CAP) && scans == 2 && selections == 1
        && !launches && explicitFullScanPolicies,
        "failed requested full scan stops before any client launch");
    reset(); commandLineFixture = L"host.exe --elevate-on-start";
    earlyRestartExpected = TRUE; expectedRestartArgc = 1;
    check(HostWinMain(NULL, NULL, NULL, 0) == 37 && restartCalls == 1 && tokenQueries == 1
        && !scans && !selections && !launches && !reports && h_default_gui,
        "early elevation hands off before scanning GUI audit or launch and preserves standalone GUI policy");
    reset(); commandLineFixture = L"host.exe --elevate-on-start";
    earlyRestartExpected = restartCancelled = TRUE; expectedRestartArgc = 1;
    check(HostWinMain(NULL, NULL, NULL, 0) == 3 && restartCalls == 1 && !scans && !reports,
        "early UAC cancellation exits three without scanning or writing a parent report");
    reset(); commandLineFixture = L"host.exe";
    defaultJson = "{\"elevateOnStart\":true,\"noDiskWrite\":true}";
    earlyRestartExpected = TRUE; expectedRestartArgc = 0;
    check(HostWinMain(NULL, NULL, NULL, 0) == 37 && restartCalls == 1 && !scans && !reports && h_default_gui,
        "configured early elevation preserves a truly empty argument list and GUI policy");
    reset(); commandLineFixture = L"host.exe --elevate-on-start";
    tokenElevated = TRUE; launchFailure = ERROR_ACCESS_DENIED;
    check(HostWinMain(NULL, NULL, NULL, 0) == 0 && homeCalls == 1 && homeNoPreScan && homeNoPendingElevation
        && !restartCalls && tokenQueries == 1
        && scans == 1 && selections == 1 && launches == 1 && firstScanMode == CX_DISCOVERY_SCAN_COMMON,
        "already elevated standalone startup opens the homepage before secondary selection without another UAC");
    reset(); commandLineFixture = L"host.exe --elevate-on-start --elevated";
    tokenElevated = TRUE; launchFailure = ERROR_ACCESS_DENIED;
    check(HostWinMain(NULL, NULL, NULL, 0) == 0 && homeCalls == 1 && homeNoPreScan && homeNoPendingElevation
        && !restartCalls && tokenQueries == 1
        && scans == 1 && selections == 1 && launches == 1 && firstScanMode == CX_DISCOVERY_SCAN_COMMON,
        "verified early restart opens the homepage instead of silently choosing a client");
    reset(); commandLineFixture = L"host.exe --elevate-on-start --elevated";
    check(HostWinMain(NULL, NULL, NULL, 0) == 2 && !restartCalls && !scans && !launches && tokenQueries == 1,
        "a forged early restart marker cannot replace the administrator token");
    reset(); commandLineFixture = L"host.exe --elevate-on-start"; tokenAvailable = FALSE;
    check(HostWinMain(NULL, NULL, NULL, 0) == 1 && !restartCalls && !scans && !launches,
        "unknown early elevation token fails before scanning or launching");
    reset(); commandLineFixture = L"host.exe --elevate-on-start --no-elevate";
    check(HostWinMain(NULL, NULL, NULL, 0) == 2 && !restartCalls && !scans && !tokenQueries,
        "conflicting early elevation flags fail before inspecting the token");
    {
        WCHAR *readOnly[] = {
            L"host.exe --elevate-on-start --help", L"host.exe --elevate-on-start --capabilities",
            L"host.exe --elevate-on-start --self-check", L"host.exe --elevate-on-start --print-effective-config",
            L"host.exe --elevate-on-start --list-clients --no-disk-write",
            L"host.exe --elevate-on-start --attach 38100 --duration 1 --no-disk-write --quiet"
        };
        DWORD i; BOOL noEarlyUac = TRUE;
        for (i = 0; i < sizeof(readOnly) / sizeof(readOnly[0]); ++i) {
            reset(); commandLineFixture = readOnly[i];
            HostWinMain(NULL, NULL, NULL, 0);
            if (restartCalls || tokenQueries || selections || launches || (i < 5 && reports)) noEarlyUac = FALSE;
        }
        check(noEarlyUac, "read-only and explicit attach actions never request early elevation");
    }
    /* 静默脚本会话的激活被推到客户端启动之后：先验证「打开一次」与「不重复打开」，
       再验证提权重启会把同一份启动配置交给子进程。 */
    {
        CX_HOME_CONFIG *deferred = (CX_HOME_CONFIG *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*deferred));
        check(deferred != NULL, "deferred script session fixture is allocated");
        if (deferred) {
            cx_home_config_init(deferred);
            reset();
            h_script_session_config = deferred;
            h_script_session_options = &testOptions;
            h_script_session_pending = TRUE;
            check(!h_open_pending_script_session(h_main_error, HOST_ERROR_CAP) && !h_script_session_pending,
                "an empty deferred session cannot use ordinary credentials");
            check(h_open_pending_script_session(h_main_error, HOST_ERROR_CAP) && !h_script_session_pending,
                "an opened script session is never activated a second time");
            h_script_session_config = NULL;
            h_script_session_options = NULL;
            check(h_open_pending_script_session(h_main_error, HOST_ERROR_CAP),
                "without a pending session the host performs no activation");
            cx_home_config_clear(deferred);
            HeapFree(GetProcessHeap(), 0, deferred);
        }
    }
    {
        /* 真实调用点：延后激活之后 h_open_pending_script_session 必须重算页面配置快照，
           否则注入给页面的设置仍是激活前的（页面显示“缺少题库 key”）。 */
        DWORD configLength = 0;
        const char *snapshot;
        CX_HOME_CONFIG *noop = (CX_HOME_CONFIG *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*noop));
        reset();
        testOptions.noDiskWrite = TRUE;
        check(noop != NULL, "deferred session fixture is allocated for the snapshot check");
        if (noop) cx_home_config_init(noop);
        lstrcpyA(testOptions.sharedSettingsJson, "\"common.settings.tiku-adapter.key\":\"\"");
        testOptions.sharedSettingsLength = (DWORD)lstrlenA(testOptions.sharedSettingsJson);
        testOptions.sharedSettingsSet = TRUE;
        check(h_config_begin(&testOptions, h_main_error, HOST_ERROR_CAP) && h_config != NULL,
            "page configuration snapshot can be created for the deferred activation case");
        if (noop && h_config) {
            snapshot = h_config_json(&configLength);
            check(snapshot != NULL && !h_contains_text(snapshot, "sr_fixture"),
                "the snapshot taken before activation carries no session credential");
            /* 模拟激活把会话令牌合并进 options，然后走真实调用点。 */
            lstrcpyA(testOptions.sharedSettingsJson,
                "\"common.settings.tiku-adapter.key\":\"sr_fixture\",\"common.settings.tiku-adapter.script-identity\":\"fixture-identity\"");
            testOptions.sharedSettingsLength = (DWORD)lstrlenA(testOptions.sharedSettingsJson);
            expectedResolveInput = L"https://fixture.invalid/launch";
            check(test_resolve_script(noop, expectedResolveInput, h_main_error, HOST_ERROR_CAP),
                "a synthetic issued grant is bound to this session");
            h_script_session_config = noop;
            h_script_session_options = &testOptions;
            h_script_session_pending = TRUE;
            check(h_open_pending_script_session(h_main_error, HOST_ERROR_CAP) && !h_script_session_pending,
                "opening a deferred script session succeeds and clears the pending flag");
            snapshot = h_config_json(&configLength);
            check(snapshot != NULL && h_contains_text(snapshot, "sr_fixture")
                && h_contains_text(snapshot, "fixture-identity"),
                "the deferred activation refreshes the page snapshot with the session credential and identity");
            {
                /* 注入表达式必须带最新的会话凭据，同时保留只存在于缓存快照里的键。
                   另外快照长度与 live 长度必须各用各的：混用会把表达式截断成非法 JSON，
                   页面拿不到任何设置（表现为缺题库 key、面板设置也不生效）。 */
                char *expression = NULL;
                DWORD expressionLength = 0;
                lstrcpyA(testOptions.sharedSettingsJson, "\"common.settings.tiku-adapter.key\":\"\"");
                testOptions.sharedSettingsLength = (DWORD)lstrlenA(testOptions.sharedSettingsJson);
                check(h_config_refresh(&testOptions, h_main_error, HOST_ERROR_CAP),
                    "the cached snapshot can be rolled back to an empty credential for the injection check");
                if (h_config) {
                    /* 模拟磁盘热更新带来的“只存在于快照里”的键。 */
                    lstrcpyA(h_config->current,
                        "{\"common.settings.disk-only\":\"kept\",\"common.settings.tiku-adapter.key\":\"\"}");
                    h_config->currentLength = (DWORD)lstrlenA(h_config->current);
                }
                lstrcpyA(testOptions.sharedSettingsJson,
                    "\"common.settings.tiku-adapter.key\":\"sr_injected\",\"common.settings.tiku-adapter.script-identity\":\"injected-identity\"");
                testOptions.sharedSettingsLength = (DWORD)lstrlenA(testOptions.sharedSettingsJson);
                check(h_build_page_config(&testOptions, "/*style*/", 9, &expression, &expressionLength,
                          h_main_error, HOST_ERROR_CAP) && expression != NULL
                      && h_contains_text(expression, "sr_injected")
                      && h_contains_text(expression, "injected-identity"),
                    "the injected page expression always carries the live session credential");
                check(expression != NULL && h_contains_text(expression, "common.settings.disk-only"),
                    "the injected page expression keeps keys that only exist in the cached snapshot");
                /* 表达式里的配置 JSON 必须是完整合法 JSON：长度与缓冲区错配会截断成非法 JSON，
                   页面会直接拿不到任何设置（表现为缺题库 key、面板设置也不生效）。 */
                if (expression) {
                    static char configText[CX_OPTIONS_JSON_CAP * 2];
                    const char marker[] = ";window.__CX_WIN_INSTANCE__=";
                    DWORD prefixLength = (DWORD)(sizeof("window.__CX_WIN_CONFIG_JSON__=") - 1);
                    DWORD markerAt = 0, i, end = 0;
                    JT *tokens = (JT *)HeapAlloc(GetProcessHeap(), 0, sizeof(JT) * 1024);
                    for (i = 0; expression[i] && i + sizeof(marker) - 1 <= expressionLength; ++i) {
                        DWORD k;
                        for (k = 0; marker[k] && expression[i + k] == marker[k]; ++k) { }
                        if (!marker[k]) { markerAt = i; break; }
                    }
                    if (markerAt > prefixLength && markerAt - prefixLength < sizeof(configText)) {
                        end = markerAt - prefixLength;
                        CopyMemory(configText, expression + prefixLength, end);
                        configText[end] = 0;
                    }
                    check(tokens != NULL && end > 2 && jparse(configText, (int)end, tokens, 1024) > 0,
                        "the injected page config is complete JSON instead of a truncated prefix");
                    if (tokens) HeapFree(GetProcessHeap(), 0, tokens);
                }
                if (expression) HeapFree(GetProcessHeap(), 0, expression);
            }
            h_script_session_config = NULL;
            h_script_session_options = NULL;
        }
        h_config_close();
        if (noop) { cx_home_config_clear(noop); HeapFree(GetProcessHeap(), 0, noop); }
    }
    reset(); commandLineFixture = L"host.exe"; earlyRestartExpected = TRUE; expectedRestartArgc = 0;
    h_script_bootstrap_present = TRUE;
    lstrcpynW(h_script_bootstrap_reexport, L"synthetic-one-time-activation-ticket",
              (int)(sizeof(h_script_bootstrap_reexport) / sizeof(h_script_bootstrap_reexport[0])));
    {
        DWORD childCode = 1;
        check(h_restart_elevated(L"C:\\host.exe", 0, NULL, NULL, &childCode,
              h_main_error, HOST_ERROR_CAP)
              && !lstrcmpW(receivedBootstrap, L"synthetic-one-time-activation-ticket")
              && !h_script_bootstrap_reexport[0],
            "host elevation handoff passes the pending activation ticket through the dedicated transport and clears its copy");
    }
    reset();
    lstrcpyW(h_script_bootstrap_pipe, L"\\\\.\\pipe\\chaoxing-plus-bootstrap-fixture");
    h_main_error[0] = 0;
    check(!h_load_script_bootstrap(&testOptions, h_main_error, HOST_ERROR_CAP)
          && bootstrapPipeCalls == 1 && messageBoxCalls == 1 && !h_script_bootstrap_present,
        "a marked UAC bootstrap handoff fails closed and displays an error when the pipe has no configuration");
    h_print_utf8(failures ? "NATIVE ELEVATION HOST TESTS FAIL\n" : "NATIVE ELEVATION HOST TESTS PASS\n");
    ExitProcess(failures ? 1 : 0);
}
