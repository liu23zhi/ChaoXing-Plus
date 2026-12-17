/* The six double-click shortcuts only ask Windows to open a local application.
   No launch profile, script, account, or exam session participates. */
#ifndef CX_LOCAL_CLIENT_OPEN_INC
#define CX_LOCAL_CLIENT_OPEN_INC

static CX_SELECTION_STATUS local_choose(CX_DISCOVERY_RESULT *found, const CX_DISCOVERY_OPTIONS *initial,
    WCHAR *path, WCHAR *error, DWORD cap, BOOL debug) {
    const WCHAR *notice = NULL;
    for (;;) {
        CX_DISCOVERY_OPTIONS scan = *initial;
        CX_DISCOVERY_RESULT refreshed = {0};
        CX_SCAN_PROGRESS *progress = NULL;
        BOOL ok, cancelled;
        WCHAR progressError[256] = {0};
        CX_SELECTION_STATUS selected = cx_select_local_client(found, initial->hostIs32Bit, notice,
            path, CX_DISCOVERY_MAX_PATH, error, cap);
        if (selected != CX_SELECTION_SCAN_ALL) return selected;
        if (debug) h_print(L"正在按选择请求全盘查找客户端。\r\n");
        if (!cx_scan_progress_begin(&progress, error, cap)) return CX_SELECTION_ERROR;
        scan.mode = CX_DISCOVERY_SCAN_ALL;
        cx_scan_progress_bind(&scan, progress);
        ok = cx_discovery_scan(&scan, &refreshed, error, cap);
        cancelled = cx_scan_progress_end(progress, progressError, ARRAYSIZE(progressError));
        if (!ok || cancelled || refreshed.cancelled) {
            cx_discovery_free(&refreshed);
            if (!ok) return CX_SELECTION_ERROR;
            notice = L"已取消全盘扫描，保留原来的列表。";
            continue;
        }
        cx_discovery_free(found);
        *found = refreshed;
        notice = NULL;
        if (debug) h_print_candidates(found);
    }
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

static int local_open_client(int argc, WCHAR **argv) {
    CX_DISCOVERY_OPTIONS search = {0};
    CX_DISCOVERY_RESULT found = {0};
    SYSTEM_INFO info;
    WCHAR error[512] = {0};
    WCHAR *path;
    BOOL choose, common, debug = argc == 2 && h_same(argv[1], L"--console");
    int code = 4;
    if (argc != 1 && !debug) return 2;
    choose = h_same(argv[0], L"choose");
    common = h_same(argv[0], L"common");
    if (!choose && !common && !h_same(argv[0], L"auto")) return 2;

    path = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_DISCOVERY_MAX_PATH * sizeof(WCHAR));
    if (!path) return 4;
    GetNativeSystemInfo(&info);
    search.hostIs32Bit = info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL;
    search.mode = choose || common ? CX_DISCOVERY_SCAN_COMMON : CX_DISCOVERY_SCAN_FALLBACK_ALL;
    search.enumerateAll = choose;
    search.noScanCache = search.noDiskWrite = TRUE;
    if (debug) h_print(choose ? L"正在查找本机考试客户端，请在窗口中选择。\r\n"
        : common ? L"只检查常用目录，不进行全盘扫描。\r\n" : L"先检查常用目录，找不到时再全盘扫描。\r\n");
    if (!cx_discovery_scan(&search, &found, error, ARRAYSIZE(error))) goto done;
    if (debug) {
        if (found.fallbackScanned) h_print(L"常用目录没有匹配项，已进行全盘查找。\r\n");
        h_print_candidates(&found);
    }
    if (choose) {
        CX_SELECTION_STATUS selected = local_choose(&found, &search, path, error, ARRAYSIZE(error), debug);
        if (selected == CX_SELECTION_CANCELLED) {
            code = 3;
            if (debug) h_print(L"已取消选择，未启动客户端。\r\n");
            goto done;
        }
        if (selected != CX_SELECTION_SELECTED) goto done;
    } else {
        if (!found.count || found.recommendedIndex >= found.count) {
            code = 1;
            if (debug) h_print(L"未找到匹配的 CXExam.exe，客户端未启动。\r\n");
            goto done;
        }
        if (!h_copy(path, CX_DISCOVERY_MAX_PATH, found.items[found.recommendedIndex].path)) goto done;
    }

    if (debug) { h_print(L"正在打开 "); h_print(path); h_print(L"\r\n"); }
    if (!cx_open_local_client_file(NULL, path, error, ARRAYSIZE(error))) goto done;
    code = 0;
    if (debug) h_print(L"Windows 已接受打开请求。\r\n");
done:
    if (code == 4 && debug) {
        h_print(error[0] ? error : L"未能打开客户端。");
        h_print(L"\r\n");
    }
    cx_discovery_free(&found);
    HeapFree(GetProcessHeap(), 0, path);
    return code;
}
#endif
