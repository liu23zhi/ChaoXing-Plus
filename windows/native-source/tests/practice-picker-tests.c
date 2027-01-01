/* First-party HWND regression. Only synthetic empty files in our private
   fixture directory are enumerated. There is no program-launch API here. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#include <commdlg.h>
#include <stdio.h>
#include <wchar.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s (win32=%lu)\n", \
    __LINE__, #expr, GetLastError()); ExitProcess(1); } } while (0)

static WCHAR ownedRoot[MAX_PATH], quick[MAX_PATH], manual[MAX_PATH], other[MAX_PATH], linked[MAX_PATH];
static WCHAR browsePath[MAX_PATH], returned[MAX_PATH], returnedMode[16], returnedCarrier[16];
static volatile LONG active, fullRuns, browseCalls, enumerations, fixedChecks, rootChecks;
static DWORD threadID;
static HWND ownedParent;
static int scenario;
enum { PICK, CLOSE_SCAN, SMALL_BUFFER, QUIT_SCAN };

static BOOL WINAPI fixture_browse(LPOPENFILENAMEW ofn) {
    CHECK(ofn->hwndOwner && !lstrcmpW(ofn->lpstrFilter + lstrlenW(ofn->lpstrFilter) + 1, L"CXExam.exe"));
    CHECK((ofn->Flags & OFN_NODEREFERENCELINKS) && (ofn->Flags & OFN_NOCHANGEDIR));
    lstrcpynW(ofn->lpstrFile, browsePath, ofn->nMaxFile);
    InterlockedIncrement(&browseCalls);
    return TRUE;
}
static DWORD WINAPI fixture_attributes(LPCWSTR path) {
    if (!lstrcmpiW(path, linked)) return FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY;
    return GetFileAttributesW(path);
}
static void fixture_link(WIN32_FIND_DATAW *item) {
    if (!lstrcmpiW(item->cFileName, L"linked")) item->dwFileAttributes |= FILE_ATTRIBUTE_REPARSE_POINT;
}
static HANDLE WINAPI fixture_first(LPCWSTR pattern, FINDEX_INFO_LEVELS level, LPVOID result,
                                   FINDEX_SEARCH_OPS search, LPVOID filter, DWORD flags) {
    HANDLE handle;
    DWORD n = (DWORD)lstrlenW(ownedRoot);
    CHECK(n && !wcsncmp(pattern, ownedRoot, n) && pattern[n] == L'\\' && !wcsstr(pattern, L"\\linked\\"));
    InterlockedIncrement(&enumerations);
    handle = FindFirstFileExW(pattern, level, result, search, filter, flags);
    if (handle != INVALID_HANDLE_VALUE) fixture_link((WIN32_FIND_DATAW *)result);
    return handle;
}
static BOOL WINAPI fixture_next(HANDLE handle, LPWIN32_FIND_DATAW result) {
    if (!FindNextFileW(handle, result)) return FALSE;
    fixture_link(result);
    return TRUE;
}
static HRESULT WINAPI fixture_folder(HWND parent, int folder, HANDLE token, DWORD flags, WCHAR *out) {
    CHECK(!parent && !token && (folder & CSIDL_FLAG_DONT_VERIFY) && flags == SHGFP_TYPE_CURRENT);
    InterlockedIncrement(&rootChecks);
    folder &= ~CSIDL_FLAG_DONT_VERIFY;
    if (folder == CSIDL_DESKTOPDIRECTORY || folder == CSIDL_PROGRAM_FILES) {
        lstrcpyW(out, ownedRoot);
        lstrcatW(out, L"\\Desktop");
    } else if (folder == CSIDL_COMMON_DESKTOPDIRECTORY) lstrcpyW(out, L"\\\\fixture.invalid\\Desktop");
    else return S_FALSE;
    return S_OK;
}
static DWORD WINAPI fixture_environment(LPCWSTR name, WCHAR *out, DWORD count) {
    CHECK(!lstrcmpW(name, L"ProgramW6432")); (void)out; (void)count; return 0;
}
static BOOL fakeDrives;
static DWORD WINAPI fixture_drives(void) {
    CHECK(fakeDrives);
    return (1UL << 24) | (1UL << 25);
}
static UINT WINAPI fixture_drive_type(LPCWSTR path) {
    if (fakeDrives) {
        CHECK(path[0] == L'Y' || path[0] == L'Z');
        InterlockedIncrement(&fixedChecks);
        return path[0] == L'Y' ? DRIVE_REMOTE : DRIVE_REMOVABLE;
    }
    return GetDriveTypeW(path);
}
#define GetLogicalDrives fixture_drives
#define GetDriveTypeW fixture_drive_type
#define SHGetFolderPathW fixture_folder
#define GetEnvironmentVariableW fixture_environment
#define GetOpenFileNameW fixture_browse
#define GetFileAttributesW fixture_attributes
#define FindFirstFileExW fixture_first
#define FindNextFileW fixture_next
/* Deterministic carrier catalog; production uses the real selection/assets modules. */
static const WCHAR *const fixture_carriers[] = { L"winmm", L"wininet", L"crypt32", L"iphlpapi", L"oleacc" };
DWORD cx_selection_carrier_count(void) { return ARRAYSIZE(fixture_carriers); }
const WCHAR *cx_selection_carrier_name(DWORD index) {
    return index < ARRAYSIZE(fixture_carriers) ? fixture_carriers[index] : NULL;
}
#include "../practice-picker.inc"
#undef FindNextFileW
#undef FindFirstFileExW
#undef GetFileAttributesW
#undef GetOpenFileNameW
#undef GetEnvironmentVariableW
#undef SHGetFolderPathW
#undef GetDriveTypeW
#undef GetLogicalDrives

static DWORD fixtureCapsCalls;
BOOL cx_selection_client_caps(const WCHAR *clientPath, DWORD *injectDisabledMask,
                              DWORD *carrierDisabledMask, DWORD *reasons) {
    DWORD inject = 0, carrier = 0, why = 0;
    ++fixtureCapsCalls;
    if (clientPath && !lstrcmpiW(clientPath, quick)) {
        /* Packed x86 fixture: port command line is swallowed; winmm.dll and
           crypt32.dll cannot carry the proxy, while wininet.dll can. */
        inject = 0x2u;
        carrier = (1u << 1) | (1u << 3);
        why = CX_SELECTION_REASON_PORT_PACKED;
    }
    if (injectDisabledMask) *injectDisabledMask = inject;
    if (carrierDisabledMask) *carrierDisabledMask = carrier;
    if (reasons) *reasons = why;
    return TRUE;
}

void cx_selection_reason_text(DWORD reasons, WCHAR *out, DWORD cap) {
    if (!out || !cap) return;
    out[0] = 0;
    if (reasons & CX_SELECTION_REASON_PORT_PACKED)
        lstrcpynW(out, L"端口注入不可用：客户端已加壳，命令行调试开关会被忽略", (int)cap);
}

static void empty_file(const WCHAR *path) {
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(file != INVALID_HANDLE_VALUE && CloseHandle(file));
}

static void fixture_roots(PP_SEARCH *search) {
    InterlockedIncrement(&active);
    if (search->full) {
        InterlockedIncrement(&fullRuns);
        fakeDrives = TRUE;
        pp_local_roots(search);
        fakeDrives = FALSE;
        pp_root(search, ownedRoot, L"", MAX_PATH);
        /* Deterministic cancellation without crawling any actual drive. */
        while (!search->stop) Sleep(5);
    } else pp_local_roots(search);
    InterlockedDecrement(&active);
}

static BOOL CALLBACK picker_window(HWND window, LPARAM parameter) {
    WCHAR name[64];
    if (GetWindow(window, GW_OWNER) == ownedParent && IsWindowVisible(window)
        && GetClassNameW(window, name, ARRAYSIZE(name)) && !lstrcmpW(name, PP_CLASS)) {
        *(HWND *)parameter = window;
        return FALSE;
    }
    return TRUE;
}
static void wait_for_text(HWND window, DWORD id, const WCHAR *needle) {
    WCHAR text[200];
    DWORD start = GetTickCount();
    while (GetTickCount() - start < 5000) {
        if (GetDlgItemTextW(window, id, text, ARRAYSIZE(text)) && wcsstr(text, needle)) return;
        Sleep(15);
    }
    CHECK(FALSE);
}
static void click(HWND window, int id) {
    HWND button = GetDlgItem(window, id);
    CHECK(IsWindowVisible(button) && IsWindowEnabled(button) && PostMessageW(button, BM_CLICK, 0, 0));
}

static DWORD WINAPI inspect(LPVOID ignored) {
    HWND window = NULL, list, inject, carrier;
    WCHAR actual[MAX_PATH], label[96], reason[384];
    DWORD start = GetTickCount();
    LONG before = fullRuns;
    BOOL proxyPreset = scenario == SMALL_BUFFER || scenario == QUIT_SCAN;
    (void)ignored;
    while (!window && GetTickCount() - start < 5000) {
        EnumThreadWindows(threadID, picker_window, (LPARAM)&window);
        if (!window) Sleep(10);
    }
    CHECK(window && !IsWindowEnabled(ownedParent));
    list = GetDlgItem(window, PP_RESULTS);
    inject = GetDlgItem(window, PP_INJECT);
    carrier = GetDlgItem(window, PP_CARRIER);
    CHECK(inject && IsWindowVisible(inject) && IsWindowEnabled(inject));
    CHECK(carrier && IsWindowVisible(carrier));
    CHECK(SendMessageW(inject, CB_GETCOUNT, 0, 0) == 3);
    CHECK(SendMessageW(inject, CB_GETCURSEL, 0, 0) == (scenario == PICK ? 0 : scenario == CLOSE_SCAN ? 1 : 2));
    CHECK(SendMessageW(inject, CB_GETLBTEXT, 0, (LPARAM)label) > 0 && !wcscmp(label, L"自动（推荐）"));
    CHECK(SendMessageW(inject, CB_GETLBTEXT, 1, (LPARAM)label) > 0 && !wcscmp(label, L"端口命令行（cdp-port）"));
    CHECK(SendMessageW(inject, CB_GETLBTEXT, 2, (LPARAM)label) > 0 && !wcscmp(label, L"DLL 代理（dll-proxy）"));
    CHECK(IsWindowEnabled(carrier) == proxyPreset);
    CHECK(SendMessageW(carrier, CB_GETCOUNT, 0, 0) == (proxyPreset ? 6 : 1));
    CHECK(SendMessageW(carrier, CB_GETCURSEL, 0, 0) == (scenario == SMALL_BUFFER ? 2 : scenario == QUIT_SCAN ? 3 : 0));
    CHECK(SendMessageW(carrier, CB_GETLBTEXT, 0, (LPARAM)label) > 0 && !wcscmp(label, L"自动（按导入表）"));
    if (proxyPreset) {
        CHECK(SendMessageW(carrier, CB_GETLBTEXT, 1, (LPARAM)label) > 0 && !wcscmp(label, L"winmm.dll"));
        CHECK(SendMessageW(carrier, CB_GETLBTEXT, 2, (LPARAM)label) > 0 && !wcscmp(label, L"wininet.dll"));
        CHECK(SendMessageW(carrier, CB_GETLBTEXT, 5, (LPARAM)label) > 0 && !wcscmp(label, L"oleacc.dll"));
    }
    if (scenario == PICK) {
        CHECK(SendMessageW(inject, CB_SETCURSEL, 1, 0) == 1);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(PP_INJECT, CBN_SELCHANGE), (LPARAM)inject);
        CHECK(!IsWindowEnabled(carrier) && SendMessageW(carrier, CB_GETCOUNT, 0, 0) == 1
            && SendMessageW(carrier, CB_GETCURSEL, 0, 0) == 0);
        CHECK(SendMessageW(inject, CB_SETCURSEL, 2, 0) == 2);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(PP_INJECT, CBN_SELCHANGE), (LPARAM)inject);
        CHECK(IsWindowEnabled(carrier) && SendMessageW(carrier, CB_GETCOUNT, 0, 0) == 6
            && SendMessageW(carrier, CB_GETCURSEL, 0, 0) == 0);
        CHECK(SendMessageW(carrier, CB_SETCURSEL, 2, 0) == 2);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(PP_CARRIER, CBN_SELCHANGE), (LPARAM)carrier);
        CHECK(SendMessageW(inject, CB_SETCURSEL, 1, 0) == 1);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(PP_INJECT, CBN_SELCHANGE), (LPARAM)inject);
        CHECK(!IsWindowEnabled(carrier) && SendMessageW(carrier, CB_GETCOUNT, 0, 0) == 1);
        CHECK(SendMessageW(inject, CB_SETCURSEL, 2, 0) == 2);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(PP_INJECT, CBN_SELCHANGE), (LPARAM)inject);
        CHECK(IsWindowEnabled(carrier) && SendMessageW(carrier, CB_GETCURSEL, 0, 0) == 0);
        CHECK(SendMessageW(carrier, CB_SETCURSEL, 3, 0) == 3);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(PP_CARRIER, CBN_SELCHANGE), (LPARAM)carrier);
        CHECK(SendMessageW(inject, CB_SETCURSEL, 1, 0) == 1);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(PP_INJECT, CBN_SELCHANGE), (LPARAM)inject);
    }
    wait_for_text(window, PP_PROGRESS, L"常用位置查找完成");
    CHECK(GetDlgItemTextW(window, IDOK, actual, ARRAYSIZE(actual))
        && !lstrcmpW(actual, scenario == PICK ? L"确认并启动" : L"确认选择"));
    CHECK(fullRuns == before && SendMessageW(list, LB_GETCOUNT, 0, 0) == 1);
    CHECK(SendMessageW(list, LB_GETTEXT, 0, (LPARAM)actual) > 0 && !lstrcmpW(actual, quick));
    CHECK(!IsWindowEnabled(GetDlgItem(window, IDOK)) && !returned[0]);
    click(window, PP_SCAN);
    wait_for_text(window, PP_PROGRESS, L"正在扫描本机固定盘");
    start = GetTickCount();
    while (SendMessageW(list, LB_GETCOUNT, 0, 0) != 2 && GetTickCount() - start < 5000) Sleep(20);
    CHECK(fullRuns == before + 1 && active == 1 && !returned[0]);
    CHECK(SendMessageW(list, LB_GETCOUNT, 0, 0) == 2);
    if (scenario == CLOSE_SCAN) { CHECK(PostMessageW(window, WM_CLOSE, 0, 0)); return 0; }
    if (scenario == QUIT_SCAN) { CHECK(PostThreadMessageW(threadID, WM_QUIT, 19, 0)); return 0; }
    click(window, PP_SCAN);
    wait_for_text(window, PP_PROGRESS, L"扫描已停止");
    CHECK(!active && IsWindow(window) && !returned[0]);
    CHECK(SendMessageW(list, LB_SETCURSEL, 0, 0) == 0);
    SendMessageW(window, WM_COMMAND, MAKEWPARAM(PP_RESULTS, LBN_SELCHANGE), (LPARAM)list);
    CHECK(IsWindowEnabled(GetDlgItem(window, IDOK)) && !returned[0]);
    if (scenario == PICK) {
        /* Selecting the packed fixture hides cdp-port and non-imported carriers.
           The previously selected cdp-port falls back to auto. */
        CHECK(SendMessageW(inject, CB_GETCURSEL, 0, 0) == 0);
        CHECK(!IsWindowEnabled(carrier) && SendMessageW(carrier, CB_GETCOUNT, 0, 0) == 1
            && SendMessageW(carrier, CB_GETCURSEL, 0, 0) == 0);
        CHECK(SendMessageW(inject, CB_GETLBTEXT, 0, (LPARAM)label) > 0 && !wcscmp(label, L"自动（推荐）"));
        CHECK(SendMessageW(inject, CB_GETLBTEXT, 1, (LPARAM)label) > 0
            && !wcscmp(label, L"端口命令行（cdp-port）（不可用）"));
        CHECK(SendMessageW(inject, CB_GETLBTEXT, 2, (LPARAM)label) > 0
            && !wcscmp(label, L"DLL 代理（dll-proxy）"));
        CHECK(GetDlgItemTextW(window, PP_REASON, reason, ARRAYSIZE(reason))
            && !wcscmp(reason, L"端口注入不可用：客户端已加壳，命令行调试开关会被忽略"));
        CHECK(SendMessageW(inject, CB_SETCURSEL, 1, 0) == 1);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(PP_INJECT, CBN_SELCHANGE), (LPARAM)inject);
        CHECK(SendMessageW(inject, CB_GETCURSEL, 0, 0) == 0);
        CHECK(SendMessageW(inject, CB_SETCURSEL, 2, 0) == 2);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(PP_INJECT, CBN_SELCHANGE), (LPARAM)inject);
        CHECK(IsWindowEnabled(carrier) && SendMessageW(carrier, CB_GETCOUNT, 0, 0) == 6
            && SendMessageW(carrier, CB_GETCURSEL, 0, 0) == 0);
        CHECK(SendMessageW(carrier, CB_GETLBTEXT, 1, (LPARAM)label) > 0 && !wcscmp(label, L"winmm.dll（不可用）"));
        CHECK(SendMessageW(carrier, CB_GETLBTEXT, 2, (LPARAM)label) > 0 && !wcscmp(label, L"wininet.dll"));
        CHECK(SendMessageW(carrier, CB_GETLBTEXT, 3, (LPARAM)label) > 0 && !wcscmp(label, L"crypt32.dll（不可用）"));
        CHECK(SendMessageW(carrier, CB_SETCURSEL, 1, 0) == 1);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(PP_CARRIER, CBN_SELCHANGE), (LPARAM)carrier);
        CHECK(SendMessageW(carrier, CB_GETCURSEL, 0, 0) == 0);
        CHECK(SendMessageW(inject, CB_SETCURSEL, 0, 0) == 0);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(PP_INJECT, CBN_SELCHANGE), (LPARAM)inject);
        CHECK(!IsWindowEnabled(carrier) && SendMessageW(carrier, CB_GETCOUNT, 0, 0) == 1);
        CHECK(SendMessageW(inject, CB_SETCURSEL, 2, 0) == 2);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(PP_INJECT, CBN_SELCHANGE), (LPARAM)inject);
        CHECK(IsWindowEnabled(carrier) && SendMessageW(carrier, CB_GETCOUNT, 0, 0) == 6
            && SendMessageW(carrier, CB_GETCURSEL, 0, 0) == 0);
        CHECK(SendMessageW(carrier, CB_GETCURSEL, 0, 0) == 0);
        CHECK(SendMessageW(carrier, CB_SETCURSEL, 2, 0) == 2);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(PP_CARRIER, CBN_SELCHANGE), (LPARAM)carrier);
    }
    lstrcpyW(browsePath, other);
    click(window, PP_BROWSE);
    wait_for_text(window, PP_PROGRESS, L"请选择本机固定盘");
    CHECK(!IsWindowEnabled(GetDlgItem(window, IDOK)) && !returned[0]
        && SendMessageW(list, LB_GETCURSEL, 0, 0) == LB_ERR);
    lstrcpyW(browsePath, manual);
    click(window, PP_BROWSE);
    wait_for_text(window, PP_PROGRESS, L"请核对所选程序");
    CHECK(IsWindowEnabled(GetDlgItem(window, IDOK)) && SendMessageW(list, LB_GETCOUNT, 0, 0) == 2);
    CHECK(!returned[0] && IsWindow(window));
    if (scenario == SMALL_BUFFER) {
        click(window, IDOK);
        wait_for_text(window, PP_PROGRESS, L"长度合适");
        CHECK(!returned[0]);
        click(window, IDCANCEL);
        return 0;
    }
    CHECK(DeleteFileW(manual));
    click(window, IDOK);
    wait_for_text(window, PP_PROGRESS, L"已移动");
    CHECK(!returned[0] && !IsWindowEnabled(GetDlgItem(window, IDOK)));
    empty_file(manual);
    click(window, PP_BROWSE);
    wait_for_text(window, PP_PROGRESS, L"请核对所选程序");
    click(window, IDOK);
    return 0;
}

int wmain(void) {
    WCHAR temp[MAX_PATH], desktop[MAX_PATH], outside[MAX_PATH], hidden[MAX_PATH], longPath[MAX_PATH + 4];
    MSG event;
    DWORD n = GetTempPathW(ARRAYSIZE(temp), temp);
    CHECK(n > 3 && n + 96 < MAX_PATH && temp[1] == L':' && temp[2] == L'\\');
    lstrcpynW(longPath, temp, 4);
    CHECK(GetDriveTypeW(longPath) == DRIVE_FIXED);
    CHECK(swprintf_s(ownedRoot, ARRAYSIZE(ownedRoot), L"%lspicker-owned-%lu-%lu", temp,
        GetCurrentProcessId(), GetTickCount()) > 0);
    CHECK(CreateDirectoryW(ownedRoot, NULL));
#define FILE_IN_TREE(name, tail) CHECK(swprintf_s(name, ARRAYSIZE(name), L"%ls\\" tail, ownedRoot) > 0)
    FILE_IN_TREE(desktop, L"Desktop"); FILE_IN_TREE(outside, L"Other");
    FILE_IN_TREE(quick, L"Desktop\\CXExam.exe"); FILE_IN_TREE(other, L"Desktop\\CXExam.exe.lnk");
    FILE_IN_TREE(manual, L"Other\\cxexam.EXE"); FILE_IN_TREE(linked, L"linked");
    FILE_IN_TREE(hidden, L"linked\\CXExam.exe");
#undef FILE_IN_TREE
    CHECK(CreateDirectoryW(desktop, NULL) && CreateDirectoryW(outside, NULL) && CreateDirectoryW(linked, NULL));
    empty_file(quick); empty_file(other); empty_file(manual); empty_file(hidden);
    CHECK(!pp_usable(FILE_ATTRIBUTE_OFFLINE) && !pp_usable(FILE_ATTRIBUTE_REPARSE_POINT));
    CHECK(home_practice_client_path(quick) && home_practice_client_path(manual) &&
        !home_practice_client_path(other) && !home_practice_client_path(hidden) &&
        !home_practice_client_path(L"\\\\fixture.invalid\\CXExam.exe") &&
        !home_practice_client_path(L"\\\\?\\C:\\CXExam.exe") && !home_practice_client_path(L".\\CXExam.exe"));
    CHECK(swprintf_s(longPath, ARRAYSIZE(longPath), L"%ls\\..\\Other\\cxexam.EXE", desktop) > 0);
    CHECK(!home_practice_client_path(longPath));
    FillMemory(longPath, sizeof(longPath), 'a'); longPath[MAX_PATH] = 0;
    CHECK(!home_practice_client_path(longPath));
    CHECK(!home_practice_picker(NULL, returned, ARRAYSIZE(returned), returnedMode, ARRAYSIZE(returnedMode),
            returnedCarrier, ARRAYSIZE(returnedCarrier), FALSE) && !returned[0] && !enumerations);
    puts("PASS only fixed local exact paths; other files, links, dot segments, namespace and oversize rejected");
    ownedParent = CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, 900, 600, NULL, NULL, GetModuleHandleW(NULL), NULL);
    CHECK(ownedParent);
    CHECK(!pp_choose(ownedParent, returned, ARRAYSIZE(returned), returnedMode, 4,
            returnedCarrier, ARRAYSIZE(returnedCarrier), fixture_roots, FALSE)
        && !returned[0] && !enumerations);
    CHECK(!pp_choose(ownedParent, returned, ARRAYSIZE(returned), returnedMode, ARRAYSIZE(returnedMode),
            returnedCarrier, 8, fixture_roots, FALSE)
        && !returned[0] && !enumerations);
    threadID = GetCurrentThreadId();
    for (scenario = PICK; scenario <= QUIT_SCAN; ++scenario) {
        HANDLE worker = CreateThread(NULL, 0, inspect, NULL, 0, NULL);
        BOOL ok;
        const WCHAR *initialMode, *initialCarrier;
        CHECK(worker);
        if (scenario == PICK) { initialMode = L"auto"; initialCarrier = L"auto"; }
        else if (scenario == CLOSE_SCAN) { initialMode = L"cdp-port"; initialCarrier = L"wininet"; }
        else if (scenario == SMALL_BUFFER) { initialMode = L"dll-proxy"; initialCarrier = L"wininet"; }
        else { initialMode = L"dll-proxy"; initialCarrier = L"crypt32"; }
        lstrcpyW(returnedMode, initialMode);
        lstrcpyW(returnedCarrier, initialCarrier);
        ok = pp_choose(ownedParent, returned, scenario == SMALL_BUFFER ? 4 : ARRAYSIZE(returned),
            returnedMode, ARRAYSIZE(returnedMode), returnedCarrier, ARRAYSIZE(returnedCarrier),
            fixture_roots, scenario == PICK);
        CHECK(WaitForSingleObject(worker, 3000) == WAIT_OBJECT_0);
        CloseHandle(worker);
        CHECK(ok == (scenario == PICK) && !active && IsWindowEnabled(ownedParent));
        CHECK(ok ? !lstrcmpW(returned, manual) : !returned[0]);
        CHECK(ok ? !lstrcmpW(returnedMode, L"dll-proxy")
            : !lstrcmpW(returnedMode, initialMode));
        CHECK(ok ? !lstrcmpW(returnedCarrier, L"wininet")
            : !lstrcmpW(returnedCarrier, initialCarrier));
        if (scenario == QUIT_SCAN) {
            /* PostQuitMessage can leave earlier posted window messages ahead
               of WM_QUIT. Pump them in the same order as the owner. */
            DWORD start = GetTickCount();
            for (;;) {
                CHECK(GetTickCount() - start < 3000 && PeekMessageW(&event, NULL, 0, 0, PM_REMOVE));
                if (event.message == WM_QUIT) break;
                TranslateMessage(&event);
                DispatchMessageW(&event);
            }
            CHECK(event.wParam == 19);
        }
    }
    CHECK(browseCalls == 5 && fullRuns == 4 && enumerations > 0 && rootChecks == 20 && fixedChecks == 8);
    CHECK(fixtureCapsCalls > 0);
    DestroyWindow(ownedParent);
    CHECK(DeleteFileW(quick) && DeleteFileW(manual) && DeleteFileW(other) && DeleteFileW(hidden));
    CHECK(RemoveDirectoryW(desktop) && RemoveDirectoryW(outside) && RemoveDirectoryW(linked) && RemoveDirectoryW(ownedRoot));
    puts("PASS quick roots, de-duplication, explicit full scan, progress, stop, manual browse and reconfirmation");
    puts("PASS injection mode and proxy carrier choices, enablement, preselect, confirm and cancel preservation");
    puts("PASS unavailable modes/carriers are marked, grayed, blocked and unavailable selection falls back to auto");
    puts("PASS short mode/carrier output buffers rejected without changing outputs");
    puts("PASS close, short output buffer, WM_QUIT restore owner with no worker or returned path");
    return 0;
}
