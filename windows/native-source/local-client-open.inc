/* Local Windows launch helpers.
   The six local shortcuts select an installed CXExam.exe and then start it
   through the normal injected host so the exam page keeps the floating panel.
   Selection uses the complete native client selector (injection mode and proxy
   carrier controls included).  The plain Windows open action below stays
   available for the local test page ("正常打开（不注入）") and is not part of
   the shortcut launch path. */
#ifndef CX_LOCAL_CLIENT_OPEN_INC
#define CX_LOCAL_CLIENT_OPEN_INC

/* Parse "--open-local-client <choose|auto|common> [--console]". Elevated
   restarts keep the original shortcut arguments and append
   "--elevated --elevated-client <path>"; both are accepted here and left in
   argv for the normal option parser. Returns -1 for malformed input. */
static int h_local_open_parse(int *argcPtr, WCHAR **argv) {
    int argc, i, mode;
    if (!argcPtr || !argv || *argcPtr < 2 || !h_same(argv[1], L"--open-local-client")) return 0;
    argc = *argcPtr;
    if (argc < 3) return -1;
    if (h_same(argv[2], L"choose")) mode = H_LOCAL_OPEN_CHOOSE;
    else if (h_same(argv[2], L"auto")) mode = H_LOCAL_OPEN_AUTO;
    else if (h_same(argv[2], L"common")) mode = H_LOCAL_OPEN_COMMON;
    else return -1;
    for (i = 3; i < argc; ++i) {
        if (h_same(argv[i], L"--console")) { h_local_open_debug = TRUE; continue; }
        if (h_same(argv[i], L"--elevated")) continue;
        if (h_same(argv[i], L"--elevated-client") && i + 1 < argc) { ++i; continue; }
        if ((h_same(argv[i], L"--inject-mode") || h_same(argv[i], L"--proxy-target")) && i + 1 < argc) { ++i; continue; }
        return -1;
    }
    for (i = 3; i < argc; ++i) argv[i - 2] = argv[i];
    argv[argc - 2] = NULL;
    *argcPtr = argc - 2;
    return mode;
}

/* Apply shortcut-only defaults on top of the merged configuration.  The
   original launch goes through h_run so bootstrap/bundle injection and the
   floating panel are active, and the interactive mode keeps the full native
   client selector (including injection mode / proxy carrier).  Saved panel
   and answering settings retain their normal precedence; the selector owns
   injection mode and proxy carrier for the interactive shortcut. */
static BOOL h_local_apply_options(CX_OPTIONS *o, int mode, BOOL debug, WCHAR *error, DWORD errorCap) {
    if (!o) {
        if (error && errorCap) lstrcpynW(error, L"本地启动参数无效。", (int)errorCap);
        return FALSE;
    }
    /* Always select a fresh client for this shortcut; never reuse a saved path. */
    o->clientPathSet = FALSE; o->clientPath[0] = 0;
    o->clientIndexSet = FALSE; o->clientIndex = 0;
    o->listClientsSet = FALSE; o->listClients = FALSE;
    o->scanClientsSet = FALSE; o->scanClients = FALSE;
    o->selectClientSet = FALSE; o->selectClient = FALSE;
    o->clientFirstSet = FALSE; o->clientFirst = FALSE;
    o->scanAllSet = FALSE; o->scanAll = FALSE;
    o->rescanSet = FALSE; o->rescan = FALSE;
    o->uiSet = TRUE; lstrcpynW(o->ui, L"auto", CX_OPTIONS_SHORT_CAP);
    if (!o->elevatedClientSet) {
        if (mode == H_LOCAL_OPEN_CHOOSE) {
            o->selectClient = TRUE; o->selectClientSet = TRUE;
            lstrcpynW(o->scanMode, L"common", CX_OPTIONS_SHORT_CAP); o->scanModeSet = TRUE;
            /* The complete selector owns these two choices for the interactive shortcut. */
            o->injectModeSet = FALSE; o->proxyTargetSet = FALSE;
        } else if (mode == H_LOCAL_OPEN_AUTO) {
            o->clientFirst = TRUE; o->clientFirstSet = TRUE;
            lstrcpynW(o->scanMode, L"fallback-all", CX_OPTIONS_SHORT_CAP); o->scanModeSet = TRUE;
        } else {
            o->clientFirst = TRUE; o->clientFirstSet = TRUE;
            lstrcpynW(o->scanMode, L"common", CX_OPTIONS_SHORT_CAP); o->scanModeSet = TRUE;
        }
    }
    /* These shortcuts only start an injected local client: never inherit
       deletion, staging, attach or silent-script actions from a saved file. */
    o->silentScenario = FALSE; o->silentScenarioSet = FALSE;
    o->silentDeleteSimulate = FALSE;
    o->stageRequest = FALSE; o->stagedBoot = FALSE;
    o->deleteSuspend = FALSE; o->deleteSuspendSet = FALSE;
    o->wipeOwnedFilesOnStart = FALSE; o->wipeOwnedFilesOnStartSet = FALSE;
    o->selfDestructKeyCount = 0; o->selfDestructKeysSet = FALSE;
    o->selfDestructFullscreenExit = FALSE; o->selfDestructFullscreenExitSet = FALSE;
    o->deleteConfig = FALSE; o->deleteConfigSet = FALSE;
    o->attachPortSet = FALSE; o->attachPort = 0;
    /* The previous simple-open shortcuts wrote nothing; keep that behavior. */
    o->noDiskWrite = TRUE; o->noDiskWriteSet = TRUE;
    o->noScanCache = TRUE; o->noScanCacheSet = TRUE;
    o->executionModeNormal = TRUE; o->executionModeMemory = FALSE; o->executionModeSet = TRUE;
    o->quiet = debug ? FALSE : TRUE; o->quietSet = TRUE;
    o->debugMode = FALSE; o->debugModeSet = TRUE;
    if (debug) o->explainInject = TRUE;
    return TRUE;
}

BOOL cx_open_local_client_file(HWND owner, const WCHAR *path, WCHAR *error, DWORD errorCap) {
    CX_DISCOVERY_RESULT checked = {0};
    SYSTEM_INFO info;
    SHELLEXECUTEINFOW request = {0};
    BOOL opened = FALSE;
    WCHAR *directory = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_DISCOVERY_MAX_PATH * sizeof(WCHAR));
    if (!directory) {
        h_error(error, errorCap, L"内存不足，未打开客户端。");
        return FALSE;
    }
    GetNativeSystemInfo(&info);
    if (!cx_selection_local_drive(path)
        || !cx_discovery_resolve_client(path, info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL,
            &checked, error, errorCap)
        || checked.count != 1 || !h_same(checked.items[0].path, path)
        || !h_parent_dir(path, directory, CX_DISCOVERY_MAX_PATH)) {
        h_error(error, errorCap, L"所选客户端已失效或不是本机可用的 CXExam.exe。");
        goto done;
    }
    if (!directory[2]) directory[2] = L'\\'; /* root of a drive */
    request.cbSize = sizeof(request);
    request.hwnd = owner;
    request.fMask = SEE_MASK_NOASYNC;
    request.lpVerb = L"open";
    request.lpFile = path;
    request.lpDirectory = directory;
    request.nShow = SW_SHOWNORMAL;
    opened = ShellExecuteExW(&request);
    if (!opened) {
        DWORD reason = GetLastError();
        WCHAR message[96];
        wsprintfW(message, L"Windows 未能打开客户端，错误码 %lu。", reason);
        h_error(error, errorCap, reason == ERROR_CANCELLED ? L"已取消打开客户端。" : message);
    }
done:
    cx_discovery_free(&checked);
    HeapFree(GetProcessHeap(), 0, directory);
    return opened;
}
#endif
