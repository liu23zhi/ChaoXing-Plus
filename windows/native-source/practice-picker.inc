/* Ordinary local practice only. This picker has no launch, network, account
   or persistence interface. Its outputs are one explicitly chosen path, the
   injection mode and, for dll-proxy, the proxy carrier; cancelling leaves
   every output unchanged. */
#ifndef CX_PRACTICE_PICKER_INC
#define CX_PRACTICE_PICKER_INC
#include <commdlg.h>
#include <shlobj.h>
#include "ordinary-ui.h"
#include "resource.h"
#include "practice-interaction.h"
#include "selection.h"

#define PP_CLASS L"CXPlusPracticePicker"
#define CX_PRACTICE_NAME L"CXExam.exe"
enum {
    PP_TITLE = 4101, PP_DESCRIPTION, PP_RESULTS, PP_PROGRESS, PP_BROWSE, PP_SCAN,
    PP_INJECT_LABEL, PP_INJECT, PP_CARRIER_LABEL, PP_CARRIER, PP_REASON
};

static const WCHAR *const pp_inject_modes[] = {
    CX_PRACTICE_INJECT_MODE_AUTO, CX_PRACTICE_INJECT_MODE_PORT, CX_PRACTICE_INJECT_MODE_PROXY
};
static const WCHAR *const pp_inject_labels[] = {
    L"自动（推荐）", L"端口命令行（cdp-port）", L"DLL 代理（dll-proxy）"
};

static BOOL pp_inject_mode_valid(const WCHAR *mode) {
    int i;
    if (!mode) return FALSE;
    for (i = 0; i < (int)ARRAYSIZE(pp_inject_modes); ++i)
        if (!lstrcmpiW(mode, pp_inject_modes[i])) return TRUE;
    return FALSE;
}

static int pp_inject_mode_index(const WCHAR *mode) {
    int i;
    if (mode) for (i = 0; i < (int)ARRAYSIZE(pp_inject_modes); ++i)
        if (!lstrcmpiW(mode, pp_inject_modes[i])) return i;
    return 0;
}

static const WCHAR *pp_inject_label(const WCHAR *mode) {
    return pp_inject_labels[pp_inject_mode_index(mode)];
}

static BOOL pp_proxy_carrier_valid(const WCHAR *carrier) {
    DWORD i, count;
    if (!carrier || !carrier[0]) return FALSE;
    if (!lstrcmpiW(carrier, CX_PRACTICE_PROXY_CARRIER_AUTO)) return TRUE;
    count = cx_selection_carrier_count();
    for (i = 0; i < count; ++i) {
        const WCHAR *name = cx_selection_carrier_name(i);
        if (name && !lstrcmpiW(carrier, name)) return TRUE;
    }
    return FALSE;
}

static void pp_proxy_carrier_text(const WCHAR *carrier, WCHAR *out, DWORD cap) {
    if (!out || !cap) return;
    if (!carrier || !carrier[0] || !lstrcmpiW(carrier, CX_PRACTICE_PROXY_CARRIER_AUTO)) {
        lstrcpynW(out, L"自动（按导入表）", (int)cap);
        return;
    }
    lstrcpynW(out, carrier, (int)cap);
    if ((DWORD)lstrlenW(out) + 4 < cap) lstrcatW(out, L".dll");
}

typedef struct PP_MATCH {
    struct PP_MATCH *next;
    WCHAR path[MAX_PATH];
} PP_MATCH;

typedef struct PP_SEARCH {
    SRWLOCK lock;
    PP_MATCH *pending;
    volatile LONG stop, visited, skipped;
    BOOL full;
} PP_SEARCH;
typedef void (*PP_ROOTS)(PP_SEARCH *);

typedef struct PP_WINDOW {
    HWND window, list, inject, carrier, reason;
    HFONT heading, normal;
    HANDLE worker;
    PP_SEARCH search;
    PP_ROOTS roots;
    UINT dpi;
    int extent;
    BOOL accepted, warning;
    WCHAR *out;
    DWORD cap;
    WCHAR *modeOut;
    DWORD modeCap;
    WCHAR *carrierOut;
    DWORD carrierCap;
    WCHAR injectMode[CX_PRACTICE_INJECT_MODE_CAP];
    WCHAR proxyCarrier[CX_PRACTICE_PROXY_CARRIER_CAP];
    DWORD injectDisabledMask, carrierDisabledMask, statusReasons;
    int lastInjectIndex, lastCarrierIndex;
} PP_WINDOW;

static BOOL pp_usable(DWORD attributes) {
    DWORD skip = FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_OFFLINE;
#ifdef FILE_ATTRIBUTE_RECALL_ON_OPEN
    skip |= FILE_ATTRIBUTE_RECALL_ON_OPEN;
#endif
#ifdef FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS
    skip |= FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
#endif
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & skip);
}

/* Validate prefixes before asking Windows about their children. Never allow
   UNC, namespace prefixes, drive-relative names, streams or dot components. */
static BOOL pp_checked_path(const WCHAR *path, BOOL directory) {
    WCHAR prefix[MAX_PATH];
    DWORD n, i, start, attributes;
    if (!path || (n = (DWORD)lstrlenW(path)) < 3 || n >= MAX_PATH ||
        !((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) ||
        path[1] != L':' || path[2] != L'\\') return FALSE;
    lstrcpynW(prefix, path, 4);
    if (GetDriveTypeW(prefix) != DRIVE_FIXED) return FALSE;
    if (n == 3) return directory;
    for (start = i = 3; i <= n; ++i) {
        WCHAR ch = path[i];
        if (ch && ch != L'\\') {
            if (ch < 32 || ch == L'/' || ch == L':' || ch == L'*' || ch == L'?' ||
                ch == L'<' || ch == L'>' || ch == L'"' || ch == L'|') return FALSE;
            continue;
        }
        if (start == i || path[i-1] == L'.' || path[i-1] == L' ') return FALSE;
        if (!directory && i == n && CompareStringOrdinal(path + start, -1, CX_PRACTICE_NAME, -1, TRUE) != CSTR_EQUAL)
            return FALSE;
        lstrcpynW(prefix, path, (int)i + 1);
        attributes = GetFileAttributesW(prefix);
        if (!pp_usable(attributes) || !!(attributes & FILE_ATTRIBUTE_DIRECTORY) != (directory || i < n))
            return FALSE;
        start = i + 1;
    }
    return TRUE;
}

static BOOL home_practice_client_path(const WCHAR *path) {
    return pp_checked_path(path, FALSE);
}

static void pp_match(PP_SEARCH *search, const WCHAR *path) {
    PP_MATCH *match = (PP_MATCH *)HeapAlloc(GetProcessHeap(), 0, sizeof(*match));
    if (!match) { InterlockedIncrement(&search->skipped); return; }
    lstrcpyW(match->path, path);
    AcquireSRWLockExclusive(&search->lock);
    match->next = search->pending;
    search->pending = match;
    ReleaseSRWLockExclusive(&search->lock);
}

/* Reuse one bounded path down the tree. Keep the current directory open
   without delete sharing while enumerating, and never traverse a reparse point. */
static void pp_walk(PP_SEARCH *search, WCHAR *path, DWORD length, DWORD levels) {
    WIN32_FIND_DATAW item;
    BY_HANDLE_FILE_INFORMATION info;
    HANDLE directory, cursor;
    DWORD offset = length + (path[length-1] != L'\\');
    if (search->stop) return;
    if (offset + 1 >= MAX_PATH) { InterlockedIncrement(&search->skipped); return; }
    directory = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
        NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (directory == INVALID_HANDLE_VALUE) { InterlockedIncrement(&search->skipped); return; }
    if (!GetFileInformationByHandle(directory, &info) || !pp_usable(info.dwFileAttributes) ||
        !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) goto done;
    if (!(InterlockedIncrement(&search->visited) % 64)) Sleep(1);
    path[offset-1] = L'\\';
    path[offset] = L'*';
    path[offset+1] = 0;
    cursor = FindFirstFileExW(path, FindExInfoBasic, &item, FindExSearchNameMatch, NULL, 0);
    if (cursor == INVALID_HANDLE_VALUE) {
        if (GetLastError() != ERROR_FILE_NOT_FOUND) InterlockedIncrement(&search->skipped);
        goto done;
    }
    do {
        DWORD n;
        BOOL folder = (item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (search->stop) break;
        if (!pp_usable(item.dwFileAttributes)) continue;
        if (folder) {
            if (!levels || !lstrcmpW(item.cFileName, L".") || !lstrcmpW(item.cFileName, L"..")) continue;
        } else if (CompareStringOrdinal(item.cFileName, -1, CX_PRACTICE_NAME, -1, TRUE) != CSTR_EQUAL) continue;
        n = (DWORD)lstrlenW(item.cFileName);
        if (offset + n >= MAX_PATH) { InterlockedIncrement(&search->skipped); continue; }
        lstrcpyW(path + offset, item.cFileName);
        if (folder) pp_walk(search, path, offset + n, levels - 1);
        else pp_match(search, path);
    } while (FindNextFileW(cursor, &item));
    FindClose(cursor);
done:
    path[length] = 0;
    CloseHandle(directory);
}

static void pp_root(PP_SEARCH *search, const WCHAR *base, const WCHAR *suffix, DWORD levels) {
    WCHAR path[MAX_PATH];
    DWORD n = (DWORD)lstrlenW(base);
    if (search->stop || !n) return;
    if (n + (DWORD)lstrlenW(suffix) >= MAX_PATH) { InterlockedIncrement(&search->skipped); return; }
    lstrcpyW(path, base);
    while (n > 3 && path[n-1] == L'\\') path[--n] = 0;
    lstrcatW(path, suffix);
    if (pp_checked_path(path, TRUE)) pp_walk(search, path, (DWORD)lstrlenW(path), levels);
}

static void pp_local_roots(PP_SEARCH *search) {
    WCHAR path[MAX_PATH], previous[MAX_PATH] = {0};
    DWORD i, n;
    static const int folders[] = {CSIDL_DESKTOPDIRECTORY, CSIDL_COMMON_DESKTOPDIRECTORY,
        CSIDL_PROGRAM_FILES, CSIDL_PROGRAM_FILESX86, CSIDL_LOCAL_APPDATA};
    if (search->full) {
        DWORD drives = GetLogicalDrives();
        WCHAR root[] = L"A:\\";
        for (i = 0; i < 26 && !search->stop; ++i) if (drives & (1UL << i)) {
            root[0] = (WCHAR)(L'A' + i);
            pp_root(search, root, L"", MAX_PATH);
        }
        return;
    }
    /* DONT_VERIFY allows a redirected desktop to be rejected as a path
       without asking the shell to open it or resolve a shortcut. */
    for (i = 0; i < ARRAYSIZE(folders) && !search->stop; ++i) {
        if (SHGetFolderPathW(NULL, folders[i] | CSIDL_FLAG_DONT_VERIFY, NULL,
            SHGFP_TYPE_CURRENT, path) != S_OK || !path[0]) continue;
        if (folders[i] == CSIDL_LOCAL_APPDATA) {
            pp_root(search, path, L"\\Programs", 3);
            pp_root(search, path, L"\\CXExam", 2);
        } else if (CompareStringOrdinal(previous, -1, path, -1, TRUE) != CSTR_EQUAL) {
            pp_root(search, path, L"", i < 2 ? 2 : 3);
            lstrcpyW(previous, path);
        }
    }
    n = GetEnvironmentVariableW(L"ProgramW6432", path, ARRAYSIZE(path));
    if (n && n < ARRAYSIZE(path) && CompareStringOrdinal(previous, -1, path, -1, TRUE) != CSTR_EQUAL)
        pp_root(search, path, L"", 3);
}

static DWORD WINAPI pp_search_worker(void *opaque) {
    PP_WINDOW *p = (PP_WINDOW *)opaque;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    p->roots(&p->search);
    return 0;
}

static int pp_px(const PP_WINDOW *p, int pixels) { return MulDiv(pixels, (int)p->dpi, 96); }

static void pp_notice(PP_WINDOW *p, const WCHAR *text, BOOL warning) {
    p->warning = warning;
    SetDlgItemTextW(p->window, PP_PROGRESS, text);
}

static void pp_apply_caps(PP_WINDOW *p);

static BOOL pp_row(PP_WINDOW *p, const WCHAR *path, BOOL select) {
    LRESULT row = SendMessageW(p->list, LB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)path);
    if (row == LB_ERR) {
        SIZE extent;
        HDC dc;
        HGDIOBJ font;
        row = SendMessageW(p->list, LB_ADDSTRING, 0, (LPARAM)path);
        if (row < 0) { InterlockedIncrement(&p->search.skipped); return FALSE; }
        dc = GetDC(p->list);
        font = SelectObject(dc, p->normal);
        if (GetTextExtentPoint32W(dc, path, lstrlenW(path), &extent) && extent.cx > p->extent) {
            p->extent = extent.cx;
            SendMessageW(p->list, LB_SETHORIZONTALEXTENT, p->extent + pp_px(p, 16), 0);
        }
        SelectObject(dc, font);
        ReleaseDC(p->list, dc);
    }
    if (select) {
        if (SendMessageW(p->list, LB_SETCURSEL, row, 0) == LB_ERR) return FALSE;
        EnableWindow(GetDlgItem(p->window, IDOK), TRUE);
        pp_apply_caps(p);
    }
    return TRUE;
}

/* The worker owns no HWND and posts no pointer-bearing messages. Drain
   pending paths on the UI thread, including on cancellation or WM_QUIT. */
static void pp_drain(PP_WINDOW *p, BOOL show) {
    PP_MATCH *item, *next;
    AcquireSRWLockExclusive(&p->search.lock);
    item = p->search.pending;
    p->search.pending = NULL;
    ReleaseSRWLockExclusive(&p->search.lock);
    for (; item; item = next) {
        next = item->next;
        if (show) pp_row(p, item->path, FALSE);
        HeapFree(GetProcessHeap(), 0, item);
    }
}

static void pp_stop(PP_WINDOW *p) {
    if (p->worker) {
        InterlockedExchange(&p->search.stop, TRUE);
        CancelSynchronousIo(p->worker);
        WaitForSingleObject(p->worker, INFINITE);
        CloseHandle(p->worker);
        p->worker = NULL;
    }
}

static void pp_progress(PP_WINDOW *p) {
    WCHAR notice[160];
    LONG found;
    const WCHAR *phase;
    if (p->worker && WaitForSingleObject(p->worker, 0) == WAIT_OBJECT_0) {
        CloseHandle(p->worker);
        p->worker = NULL;
    }
    pp_drain(p, TRUE);
    found = (LONG)SendMessageW(p->list, LB_GETCOUNT, 0, 0);
    phase = p->worker ? (p->search.full ? L"正在扫描本机固定盘" : L"正在查找常用位置")
        : p->search.stop ? L"扫描已停止" : p->search.full ? L"全盘扫描完成" : L"常用位置查找完成";
    wsprintfW(notice, L"%s，已检查 %ld 个文件夹，找到 %ld 个程序。%s", phase,
        p->search.visited, found, p->search.skipped ? L"已跳过无法访问或路径过长的项目。"
        : !p->worker && !found ? L"可手动浏览安装目录。" : L"");
    pp_notice(p, notice, FALSE);
    SetDlgItemTextW(p->window, PP_SCAN, p->worker && p->search.full ? L"停止扫描" : L"全盘扫描");
    if (!p->worker) KillTimer(p->window, 1);
}

static void pp_begin(PP_WINDOW *p, BOOL full) {
    pp_stop(p);
    pp_drain(p, TRUE);
    p->search.stop = p->search.visited = p->search.skipped = 0;
    p->search.full = full;
    if (SetTimer(p->window, 1, 150, NULL))
        p->worker = CreateThread(NULL, 0, pp_search_worker, p, 0, NULL);
    if (!p->worker) {
        KillTimer(p->window, 1);
        SetDlgItemTextW(p->window, PP_SCAN, L"全盘扫描");
        pp_notice(p, L"暂时无法查找本机程序，请手动浏览安装目录。", TRUE);
    } else pp_progress(p);
}

static void pp_browse(PP_WINDOW *p) {
    OPENFILENAMEW dialog = {0};
    WCHAR chosen[MAX_PATH] = {0};
    pp_stop(p);
    pp_progress(p);
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = p->window;
    dialog.lpstrTitle = L"选择本机的 CXExam.exe";
    dialog.lpstrFilter = L"考试客户端 (CXExam.exe)\0CXExam.exe\0\0";
    dialog.lpstrFile = chosen;
    dialog.nMaxFile = ARRAYSIZE(chosen);
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR |
        OFN_DONTADDTORECENT | OFN_NODEREFERENCELINKS | OFN_NONETWORKBUTTON;
    if (!GetOpenFileNameW(&dialog)) {
        if (CommDlgExtendedError()) pp_notice(p, L"无法选择该文件，请检查目录和路径长度。", TRUE);
        return;
    }
    SendMessageW(p->list, LB_SETCURSEL, (WPARAM)-1, 0);
    EnableWindow(GetDlgItem(p->window, IDOK), FALSE);
    pp_apply_caps(p);
    if (!home_practice_client_path(chosen)) {
        pp_notice(p, L"请选择本机固定盘安装目录中的 CXExam.exe，不能使用链接。", TRUE);
        return;
    }
    if (pp_row(p, chosen, TRUE)) pp_notice(p, L"请核对所选程序的安装目录后再确认。", FALSE);
    else pp_notice(p, L"无法选中该文件，请重新浏览安装目录。", TRUE);
}

/* Rebuild the mode list with unavailable entries marked, then keep only an
   allowed selection (auto is always available). */
static void pp_fill_inject_modes(PP_WINDOW *p, int selected) {
    WCHAR text[96];
    int i;
    if (selected < 0 || selected >= (int)ARRAYSIZE(pp_inject_modes)) selected = 0;
    if (selected > 0 && (p->injectDisabledMask & (1u << selected))) selected = 0;
    SendMessageW(p->inject, CB_RESETCONTENT, 0, 0);
    for (i = 0; i < (int)ARRAYSIZE(pp_inject_labels); ++i) {
        BOOL disabled = i > 0 && (p->injectDisabledMask & (1u << i)) != 0;
        wsprintfW(text, disabled ? L"%s（不可用）" : L"%s", pp_inject_labels[i]);
        SendMessageW(p->inject, CB_ADDSTRING, 0, (LPARAM)text);
    }
    SendMessageW(p->inject, CB_SETCURSEL, (WPARAM)selected, 0);
    p->lastInjectIndex = selected;
    lstrcpynW(p->injectMode, pp_inject_modes[selected], CX_PRACTICE_INJECT_MODE_CAP);
    InvalidateRect(p->inject, NULL, TRUE);
}

static void pp_store_carrier(PP_WINDOW *p, LRESULT option) {
    const WCHAR *name = option > 0 ? cx_selection_carrier_name((DWORD)option - 1) : NULL;
    lstrcpynW(p->proxyCarrier, name && name[0] ? name : CX_PRACTICE_PROXY_CARRIER_AUTO,
        CX_PRACTICE_PROXY_CARRIER_CAP);
}

/* 代理载体只对 dll-proxy 有意义。preferred 为 NULL 时回到自动；
   首次打开传入当前选择，以便重新打开时保留已确认且仍可用的载体。 */
static void pp_fill_carriers(PP_WINDOW *p, BOOL includeCarriers, const WCHAR *preferred) {
    WCHAR text[96];
    LRESULT selected = 0, option = 1;
    DWORD i, count = includeCarriers ? cx_selection_carrier_count() : 0;
    SendMessageW(p->carrier, CB_RESETCONTENT, 0, 0);
    SendMessageW(p->carrier, CB_ADDSTRING, 0, (LPARAM)L"自动（按导入表）");
    for (i = 0; i < count; ++i) {
        const WCHAR *name = cx_selection_carrier_name(i);
        BOOL disabled;
        if (!name || !name[0]) continue;
        disabled = (p->carrierDisabledMask & (1u << option)) != 0;
        lstrcpynW(text, name, ARRAYSIZE(text));
        lstrcatW(text, disabled ? L".dll（不可用）" : L".dll");
        SendMessageW(p->carrier, CB_ADDSTRING, 0, (LPARAM)text);
        if (preferred && !disabled && !lstrcmpiW(preferred, name)) selected = option;
        ++option;
    }
    SendMessageW(p->carrier, CB_SETCURSEL, (WPARAM)selected, 0);
    p->lastCarrierIndex = (int)selected;
    pp_store_carrier(p, selected);
    EnableWindow(p->carrier, includeCarriers);
    InvalidateRect(p->carrier, NULL, TRUE);
}

/* Ask the shared selection module which choices this client supports. The
   probe only reads PE headers, workload imports and directory permissions. */
static void pp_apply_caps(PP_WINDOW *p) {
    WCHAR path[MAX_PATH], reason[384];
    LRESULT row = SendMessageW(p->list, LB_GETCURSEL, 0, 0);
    LRESULT size = SendMessageW(p->list, LB_GETTEXTLEN, row, 0);
    int selected = (int)SendMessageW(p->inject, CB_GETCURSEL, 0, 0);
    p->injectDisabledMask = 0;
    p->carrierDisabledMask = 0;
    p->statusReasons = 0;
    if (row != LB_ERR && size > 0 && size < MAX_PATH
        && SendMessageW(p->list, LB_GETTEXT, row, (LPARAM)path) == size) {
        cx_selection_client_caps(path, &p->injectDisabledMask, &p->carrierDisabledMask, &p->statusReasons);
    }
    if (selected < 0) selected = p->lastInjectIndex;
    pp_fill_inject_modes(p, selected);
    pp_fill_carriers(p, p->lastInjectIndex == 2, p->lastInjectIndex == 2 ? p->proxyCarrier : NULL);
    if (p->reason) {
        reason[0] = 0;
        if (p->statusReasons) cx_selection_reason_text(p->statusReasons, reason, ARRAYSIZE(reason));
        SetWindowTextW(p->reason, reason);
    }
}

static void pp_confirm(PP_WINDOW *p) {
    WCHAR chosen[MAX_PATH];
    const WCHAR *mode, *carrier = CX_PRACTICE_PROXY_CARRIER_AUTO;
    LRESULT modeIndex, carrierIndex = 0;
    LRESULT row = SendMessageW(p->list, LB_GETCURSEL, 0, 0);
    LRESULT size = SendMessageW(p->list, LB_GETTEXTLEN, row, 0);
    if (row < 0 || size <= 0 || size >= MAX_PATH || (DWORD)size >= p->cap ||
        SendMessageW(p->list, LB_GETTEXT, row, (LPARAM)chosen) != size) {
        pp_notice(p, L"请选择有效且长度合适的程序路径。", TRUE);
        return;
    }
    modeIndex = SendMessageW(p->inject, CB_GETCURSEL, 0, 0);
    if (modeIndex < 0 || modeIndex >= (LRESULT)ARRAYSIZE(pp_inject_modes)) {
        pp_notice(p, L"请选择注入方式。", TRUE);
        return;
    }
    if (modeIndex > 0 && (p->injectDisabledMask & (1u << modeIndex))) {
        pp_notice(p, L"该注入方式对当前客户端不可用，请选择其它方式。", TRUE);
        return;
    }
    mode = pp_inject_modes[modeIndex];
    if (!p->modeOut || (DWORD)lstrlenW(mode) >= p->modeCap) {
        pp_notice(p, L"注入方式结果缓冲区长度不足。", TRUE);
        return;
    }
    if (modeIndex == 2) {
        carrierIndex = SendMessageW(p->carrier, CB_GETCURSEL, 0, 0);
        if (carrierIndex < 0 || carrierIndex > (LRESULT)cx_selection_carrier_count()) {
            pp_notice(p, L"请选择可用的代理载体。", TRUE);
            return;
        }
        if (carrierIndex > 0 && (p->carrierDisabledMask & (1u << carrierIndex))) {
            pp_notice(p, L"该代理载体对当前客户端不可用，请选择其它载体。", TRUE);
            return;
        }
        if (carrierIndex > 0) {
            carrier = cx_selection_carrier_name((DWORD)carrierIndex - 1);
            if (!carrier) {
                pp_notice(p, L"代理载体不可用，请重新选择。", TRUE);
                return;
            }
        }
    }
    if (!p->carrierOut || (DWORD)lstrlenW(carrier) >= p->carrierCap) {
        pp_notice(p, L"代理载体结果缓冲区长度不足。", TRUE);
        return;
    }
    pp_stop(p);
    if (!home_practice_client_path(chosen)) {
        SendMessageW(p->list, LB_DELETESTRING, row, 0);
        EnableWindow(GetDlgItem(p->window, IDOK), FALSE);
        pp_apply_caps(p);
        pp_progress(p);
        pp_notice(p, L"所选程序已移动或路径无效，请重新选择。", TRUE);
        return;
    }
    lstrcpyW(p->out, chosen);
    lstrcpyW(p->modeOut, mode);
    lstrcpyW(p->carrierOut, carrier);
    p->accepted = TRUE;
    DestroyWindow(p->window);
}

static HWND pp_control(PP_WINDOW *p, const WCHAR *type, const WCHAR *text, DWORD style,
                       int x, int y, int w, int h, int id, int role) {
    HWND item = CreateWindowExW(0, type, text, style | WS_CHILD | WS_VISIBLE,
        pp_px(p,x), pp_px(p,y), pp_px(p,w), pp_px(p,h), p->window,
        (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    if (item) {
        SendMessageW(item, WM_SETFONT, (WPARAM)(id == PP_TITLE ? p->heading : p->normal), TRUE);
        if (role) cx_ui_button(item, role);
    }
    return item;
}

static BOOL pp_controls(PP_WINDOW *p, BOOL forLaunch) {
    p->heading = cx_ui_font(p->dpi, 21, TRUE);
    p->normal = cx_ui_font(p->dpi, 15, FALSE);
    if (!p->heading || !p->normal) return FALSE;
    p->list = pp_control(p, L"LISTBOX", L"", WS_BORDER | WS_HSCROLL | WS_VSCROLL | WS_TABSTOP |
        LBS_NOINTEGRALHEIGHT | LBS_NOTIFY, 24, 86, 632, 144, PP_RESULTS, 0);
    p->reason = pp_control(p, L"STATIC", L"", SS_NOPREFIX | SS_EDITCONTROL,
        24, 236, 632, 38, PP_REASON, 0);
    p->inject = pp_control(p, L"COMBOBOX", L"",
        WS_TABSTOP | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL,
        104, 278, 180, 200, PP_INJECT, 0);
    p->carrier = pp_control(p, L"COMBOBOX", L"",
        WS_TABSTOP | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL,
        396, 278, 230, 200, PP_CARRIER, 0);
    if (p->inject) SendMessageW(p->inject, CB_SETDROPPEDWIDTH, (WPARAM)pp_px(p, 300), 0);
    if (p->carrier) SendMessageW(p->carrier, CB_SETDROPPEDWIDTH, (WPARAM)pp_px(p, 300), 0);
    return p->list && p->reason && p->inject && p->carrier &&
        pp_control(p, L"STATIC", L"选择已安装的客户端", SS_CENTERIMAGE, 24, 16, 632, 32, PP_TITLE, 0) &&
        pp_control(p, L"STATIC", forLaunch
            ? L"请核对 CXExam.exe 的安装目录。确认后将按本地测试页的设置和所选注入方式启动。"
            : L"请核对 CXExam.exe 的安装目录。确认后返回本地测试页，不会立即启动。",
            SS_NOPREFIX, 24, 52, 632, 26, PP_DESCRIPTION, 0) &&
        pp_control(p, L"STATIC", L"注入方式：", SS_CENTERIMAGE, 24, 278, 80, 28, PP_INJECT_LABEL, 0) &&
        pp_control(p, L"STATIC", L"代理载体：", SS_CENTERIMAGE, 300, 278, 94, 28, PP_CARRIER_LABEL, 0) &&
        pp_control(p, L"STATIC", L"", SS_NOPREFIX, 24, 318, 632, 42, PP_PROGRESS, 0) &&
        pp_control(p, L"BUTTON", L"手动浏览…", WS_TABSTOP, 24, 372, 118, 38, PP_BROWSE, CX_UI_SECONDARY) &&
        pp_control(p, L"BUTTON", L"全盘扫描", WS_TABSTOP, 154, 372, 118, 38, PP_SCAN, CX_UI_SECONDARY) &&
        pp_control(p, L"BUTTON", L"取消", WS_TABSTOP, 430, 372, 88, 38, IDCANCEL, CX_UI_QUIET) &&
        pp_control(p, L"BUTTON", forLaunch ? L"确认并启动" : L"确认选择", WS_TABSTOP | WS_DISABLED, 530, 372, 126, 38, IDOK, CX_UI_PRIMARY);
}

static LRESULT CALLBACK pp_window_proc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    PP_WINDOW *p = (PP_WINDOW *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (message == WM_NCCREATE) {
        p = (PP_WINDOW *)((CREATESTRUCTW *)lp)->lpCreateParams;
        p->window = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)p);
    }
    if (!p) return DefWindowProcW(hwnd, message, wp, lp);
    if (message == WM_CTLCOLORSTATIC) {
        int id = GetDlgCtrlID((HWND)lp);
        return (LRESULT)cx_ui_static((HDC)wp, id == PP_TITLE || id == PP_REASON ? CX_UI_TEXT :
            id == PP_PROGRESS && p->warning ? CX_UI_ERROR : CX_UI_MUTED);
    }
    if (message == WM_MEASUREITEM) {
        MEASUREITEMSTRUCT *measure = (MEASUREITEMSTRUCT *)lp;
        if (measure && (measure->CtlID == PP_INJECT || measure->CtlID == PP_CARRIER)) {
            measure->itemHeight = (UINT)pp_px(p, 22);
            return TRUE;
        }
    }
    if (message == WM_DRAWITEM) {
        DRAWITEMSTRUCT *draw = (DRAWITEMSTRUCT *)lp;
        if (draw && (draw->CtlID == PP_INJECT || draw->CtlID == PP_CARRIER)) {
            WCHAR text[128];
            DWORD mask = draw->CtlID == PP_INJECT ? p->injectDisabledMask : p->carrierDisabledMask;
            BOOL disabled = (draw->itemState & ODS_DISABLED) != 0
                || (draw->itemID != (UINT)-1 && draw->itemID < 32 && (mask & (1u << draw->itemID)) != 0);
            HGDIOBJ previous;
            RECT textRect;
            text[0] = 0;
            if (draw->itemID != (UINT)-1)
                SendMessageW(draw->hwndItem, CB_GETLBTEXT, draw->itemID, (LPARAM)text);
            FillRect(draw->hDC, &draw->rcItem, (HBRUSH)(COLOR_WINDOW + 1));
            if ((draw->itemState & ODS_SELECTED) && !disabled)
                FillRect(draw->hDC, &draw->rcItem, (HBRUSH)(COLOR_HIGHLIGHT + 1));
            SetBkMode(draw->hDC, TRANSPARENT);
            SetTextColor(draw->hDC, disabled ? GetSysColor(COLOR_GRAYTEXT)
                : (draw->itemState & ODS_SELECTED) ? GetSysColor(COLOR_HIGHLIGHTTEXT) : GetSysColor(COLOR_WINDOWTEXT));
            previous = p->normal ? SelectObject(draw->hDC, p->normal) : NULL;
            textRect = draw->rcItem;
            textRect.left += pp_px(p, 6);
            DrawTextW(draw->hDC, text, -1, &textRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            if (draw->itemState & ODS_FOCUS) DrawFocusRect(draw->hDC, &draw->rcItem);
            if (previous) SelectObject(draw->hDC, previous);
            return TRUE;
        }
    }
    if (message == WM_TIMER && wp == 1) {
        if (p->worker) pp_progress(p);
        return 0;
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (message == WM_COMMAND) {
        WORD id = LOWORD(wp);
        if (!lp || (HWND)lp != GetDlgItem(hwnd, id) || !IsWindowEnabled((HWND)lp)) return 0;
        if (id == PP_INJECT && HIWORD(wp) == CBN_SELCHANGE) {
            LRESULT pick = SendMessageW(p->inject, CB_GETCURSEL, 0, 0);
            if (pick < 0 || pick >= (LRESULT)ARRAYSIZE(pp_inject_modes)
                || (pick > 0 && (p->injectDisabledMask & (1u << pick)))) {
                MessageBeep(MB_ICONWARNING);
                SendMessageW(p->inject, CB_SETCURSEL, (WPARAM)p->lastInjectIndex, 0);
                return 0;
            }
            p->lastInjectIndex = (int)pick;
            lstrcpynW(p->injectMode, pp_inject_modes[pick], CX_PRACTICE_INJECT_MODE_CAP);
            InvalidateRect(p->inject, NULL, TRUE);
            pp_fill_carriers(p, pick == 2, NULL);
        } else if (id == PP_CARRIER && HIWORD(wp) == CBN_SELCHANGE) {
            LRESULT pick = SendMessageW(p->carrier, CB_GETCURSEL, 0, 0);
            if (pick < 0 || pick > (LRESULT)cx_selection_carrier_count()
                || (pick > 0 && (p->carrierDisabledMask & (1u << pick)))) {
                MessageBeep(MB_ICONWARNING);
                SendMessageW(p->carrier, CB_SETCURSEL, (WPARAM)p->lastCarrierIndex, 0);
                return 0;
            }
            p->lastCarrierIndex = (int)pick;
            pp_store_carrier(p, pick);
            InvalidateRect(p->carrier, NULL, TRUE);
        } else if (id == PP_RESULTS && HIWORD(wp) == LBN_SELCHANGE) {
            EnableWindow(GetDlgItem(hwnd, IDOK), SendMessageW(p->list, LB_GETCURSEL, 0, 0) >= 0);
            pp_apply_caps(p);
        } else if (HIWORD(wp) == BN_CLICKED) {
            if (id == PP_SCAN) {
                if (p->worker && p->search.full) { pp_stop(p); pp_progress(p); }
                else pp_begin(p, TRUE);
            } else if (id == PP_BROWSE) pp_browse(p);
            else if (id == IDOK) pp_confirm(p);
        }
        return 0;
    }
    if (message == WM_NCDESTROY) {
        pp_stop(p);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        p->window = NULL;
        if (InSendMessage()) PostThreadMessageW(GetCurrentThreadId(), WM_NULL, 0, 0);
    }
    return DefWindowProcW(hwnd, message, wp, lp);
}

static BOOL pp_choose(HWND owner, WCHAR *out, DWORD cap, WCHAR *injectModeOut, DWORD injectModeCap,
                      WCHAR *proxyCarrierOut, DWORD proxyCarrierCap, PP_ROOTS roots, BOOL forLaunch) {
    PP_WINDOW p = {0};
    WNDCLASSW wc = {0};
    MONITORINFO monitor = {0};
    RECT frame = {0}, anchor;
    MSG event = {0};
    HDC dc;
    int width, height, left, top, result = 1;
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    if (!out || !cap || !injectModeOut || injectModeCap < CX_PRACTICE_INJECT_MODE_CAP
        || !proxyCarrierOut || proxyCarrierCap < CX_PRACTICE_PROXY_CARRIER_CAP) return FALSE;
    out[0] = 0;
    if (!IsWindow(owner) || !IsWindowEnabled(owner) || !GetWindowRect(owner, &anchor)) return FALSE;
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor)) return FALSE;
    p.out = out; p.cap = cap; p.roots = roots;
    p.modeOut = injectModeOut; p.modeCap = injectModeCap;
    p.carrierOut = proxyCarrierOut; p.carrierCap = proxyCarrierCap;
    lstrcpynW(p.injectMode, pp_inject_mode_valid(injectModeOut)
        ? injectModeOut : CX_PRACTICE_INJECT_MODE_AUTO, CX_PRACTICE_INJECT_MODE_CAP);
    InitializeSRWLock(&p.search.lock);
    dc = GetDC(owner);
    p.dpi = dc ? (UINT)GetDeviceCaps(dc, LOGPIXELSY) : 96;
    if (dc) ReleaseDC(owner, dc);
    wc.lpfnWndProc = pp_window_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(CX_RESOURCE_APP_ICON));
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    wc.lpszClassName = PP_CLASS;
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return FALSE;
    do {
        SetRect(&frame, 0, 0, pp_px(&p, 680), pp_px(&p, 438));
        if (!AdjustWindowRect(&frame, style, FALSE)) return FALSE;
        width = frame.right - frame.left;
        height = frame.bottom - frame.top;
        if (p.dpi <= 64 || (width <= monitor.rcWork.right - monitor.rcWork.left &&
            height <= monitor.rcWork.bottom - monitor.rcWork.top)) break;
        p.dpi -= 4;
    } while (TRUE);
    left = max(monitor.rcWork.left, min(monitor.rcWork.right - width, (anchor.left + anchor.right - width) / 2));
    top = max(monitor.rcWork.top, min(monitor.rcWork.bottom - height, (anchor.top + anchor.bottom - height) / 2));
    if (!CreateWindowExW(WS_EX_DLGMODALFRAME, wc.lpszClassName, L"选择本机客户端", style,
        left, top, width, height, owner, NULL, wc.hInstance, &p)) return FALSE;
    if (pp_controls(&p, forLaunch)) {
        int injectIndex;
        injectIndex = pp_inject_mode_index(p.injectMode);
        pp_fill_inject_modes(&p, injectIndex);
        pp_fill_carriers(&p, p.lastInjectIndex == 2, proxyCarrierOut);
        EnableWindow(owner, FALSE);
        ShowWindow(p.window, SW_SHOW);
        SetFocus(p.list);
        pp_begin(&p, FALSE);
        while (p.window && (result = GetMessageW(&event, NULL, 0, 0)) > 0) {
            if (p.window && IsDialogMessageW(p.window, &event)) continue;
            TranslateMessage(&event);
            DispatchMessageW(&event);
        }
        if (IsWindow(owner)) { EnableWindow(owner, TRUE); SetActiveWindow(owner); }
    }
    pp_stop(&p);
    pp_drain(&p, FALSE);
    if (p.window) DestroyWindow(p.window);
    if (p.heading) DeleteObject(p.heading);
    if (p.normal) DeleteObject(p.normal);
    if (result == 0) PostQuitMessage((int)event.wParam);
    return p.accepted;
}

static BOOL home_practice_picker(HWND owner, WCHAR *path, DWORD cap, WCHAR *injectMode, DWORD injectModeCap,
                                 WCHAR *proxyCarrier, DWORD proxyCarrierCap, BOOL forLaunch) {
    return pp_choose(owner, path, cap, injectMode, injectModeCap, proxyCarrier, proxyCarrierCap, pp_local_roots, forLaunch);
}
#endif
