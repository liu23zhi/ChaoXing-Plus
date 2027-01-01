#include "../account-window.h"
#include "../ordinary-ui.h"
#include "../ordinary-website.h"

static CX_HOME_CONFIG config;
static WCHAR scenario[64], original[CX_HOME_ADAPTER_URL_CAP], local[CX_HOME_ADAPTER_URL_CAP], other[CX_HOME_ADAPTER_URL_CAP];
static const WCHAR previous[] = L"tk_existing-process-only";
static const WCHAR replacement[] = L"tk_new-for-test";
static DWORD mainThread, dpi = 96;
static HWND owner, found;
static WCHAR expectedSite[CX_HOME_ADAPTER_URL_CAP];
static LONG opened;

static void out(const char *value) {
    DWORD n;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), value, (DWORD)lstrlenA(value), &n, NULL);
}
static void check(BOOL condition, const char *message) {
    out(condition ? "PASS " : "FAIL "); out(message); out("\r\n");
    if (!condition) ExitProcess(1);
}
static BOOL is_case(const WCHAR *value) { return !lstrcmpW(scenario, value); }
static BOOL CALLBACK find_window(HWND window, LPARAM unused) {
    WCHAR name[64]; DWORD pid; (void)unused;
    GetWindowThreadProcessId(window, &pid);
    if (pid == GetCurrentProcessId() && GetClassNameW(window, name, ARRAYSIZE(name)) &&
        !lstrcmpW(name, L"CXPlusNativeAccount") && IsWindowVisible(window)) {
        found = window; return FALSE;
    }
    return TRUE;
}
static BOOL wait_focus(HWND target) {
    GUITHREADINFO info; DWORD started = GetTickCount();
    info.cbSize = sizeof(info);
    do {
        if (GetGUIThreadInfo(mainThread, &info) && info.hwndFocus == target) return TRUE;
        Sleep(10);
    } while (GetTickCount() - started < 3000);
    return FALSE;
}
/* Exercise the production COM call without activating the user's browser. */
static DWORD desktopCalls, shortcutCalls;
static BOOL WINAPI test_shortcut(SHELLEXECUTEINFOW *action) {
    check(action && action->cbSize == sizeof(*action) && action->hwnd == found
        && action->lpFile && !lstrcmpW(action->lpFile, expectedSite)
        && !action->lpVerb && !action->lpParameters && !action->lpDirectory && !action->lpClass
        && action->fMask == (SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI) && action->nShow == SW_SHOWNORMAL,
        "default URL action uses the owner's window and just the canonical site");
    ++shortcutCalls;
    if (shortcutCalls == 1 && is_case(L"website-local")) {
        SetLastError(ERROR_NO_ASSOCIATION);
        return FALSE;
    }
    return TRUE;
}
static HRESULT STDMETHODCALLTYPE test_desktop_execute(IShellDispatch2 *shell, BSTR url,
    VARIANT args, VARIANT directory, VARIANT verb, VARIANT show) {
    check(shell && url && !lstrcmpW(url, expectedSite) && SysStringLen(url) == (UINT)lstrlenW(expectedSite)
        && V_VT(&args) == VT_EMPTY && V_VT(&directory) == VT_EMPTY
        && V_VT(&verb) == VT_EMPTY && V_VT(&show) == VT_EMPTY,
        "desktop receives the exact home URL and no program, parameters or custom action");
    return ++desktopCalls == 1 ? S_OK : E_FAIL;
}
static void check_desktop_request(void) {
    IShellDispatch2Vtbl methods = {0};
    IShellDispatch2 shell;
    methods.ShellExecute = test_desktop_execute;
    shell.lpVtbl = &methods;
    check(!cx_desktop_open_home(NULL, expectedSite)
        && !cx_desktop_open_home(&shell, L"https://name@invalid.test/")
        && !cx_desktop_open_home(&shell, L"https://example.invalid/path/")
        && !cx_desktop_open_home(&shell, L"https://example.invalid/?key=sentinel")
        && !cx_desktop_open_home(&shell, L"http://remote.invalid/")
        && !cx_desktop_open_home(&shell, L"file:///example")
        && !desktopCalls, "missing desktop and non-home URLs cannot trigger dispatch");
    check(cx_desktop_open_home(&shell, expectedSite) && desktopCalls == 1,
        "explicit URL action is delivered once through the desktop");
    check(!cx_desktop_open_home(&shell, expectedSite) && desktopCalls == 2,
        "desktop failure is returned without a second attempt");
    check(!cx_user_open_home(NULL, L"file:///example", test_shortcut)
        && !cx_user_open_home(NULL, L"http://remote.invalid/", test_shortcut)
        && !cx_user_open_home(NULL, L"https://name@invalid.test/", test_shortcut)
        && !cx_user_open_home(NULL, L"https://example.invalid/api/", test_shortcut)
        && !cx_user_open_home(NULL, L"https://example.invalid/?key=sentinel", test_shortcut)
        && !shortcutCalls, "shortcut validation cannot dispatch a custom scheme, credentials or path");
}

/* Intercept the exact argument to the system browser. No real URL handler
   or network service participates in these window tests. */
static BOOL record_site(HWND window, const WCHAR *url) {
    check(window == found && expectedSite[0] && !lstrcmpW(expectedSite, url), "only saved origin and slash passed to browser");
    InterlockedIncrement(&opened);
    return cx_user_open_home(window, url, test_shortcut);
}
static void confirm_delete(HWND button, int choice) {
    HWND prompt = NULL;
    DWORD started = GetTickCount();
    check(PostMessageW(button, BM_CLICK, 0, 0), "request deletion");
    do {
        prompt = FindWindowW(L"#32770", L"删除已保存的令牌");
        if (prompt && GetWindow(prompt, GW_OWNER) == found && IsWindowVisible(prompt)) break;
        Sleep(10);
    } while (GetTickCount() - started < 5000);
    check(prompt && GetWindow(prompt, GW_OWNER) == found && GetDlgItem(prompt, IDOK) && GetDlgItem(prompt, IDCANCEL) &&
        wait_focus(GetDlgItem(prompt, IDCANCEL)), "confirmation defaults to Cancel");
    check(PostMessageW(GetDlgItem(prompt, choice), BM_CLICK, 0, 0), "answer confirmation");
    started = GetTickCount();
    while (IsWindow(prompt) && GetTickCount() - started < 5000) Sleep(10);
    check(!IsWindow(prompt), "confirmation dismissed");
}
static void check_feedback_color(BOOL invalid) {
    HWND status = GetDlgItem(found, 1609);
    HDC dc = GetDC(status);
    HBRUSH brush = (HBRUSH)SendMessageW(found, WM_CTLCOLORSTATIC, (WPARAM)dc, (LPARAM)status);
    COLORREF expected = cx_ui_contrast() ? GetSysColor(COLOR_WINDOWTEXT) : invalid ? CX_UI_ERROR : CX_UI_MUTED;
    check(brush == GetSysColorBrush(COLOR_WINDOW) && GetTextColor(dc) == expected,
        "feedback uses validation colors or the high-contrast system palette");
    ReleaseDC(status, dc);
}
static void check_layout(HWND window) {
    HWND child;
    MONITORINFO monitor = {0};
    RECT frame = {0}, client = {0}, previousRect[11], overlap;
    WCHAR text[256], name[32]; char info[128]; LOGFONTW font;
    int availableWidth, availableHeight, expectedWidth, expectedHeight, edits = 0, buttons = 0, count = 0, i;
    monitor.cbSize = sizeof(monitor);
    check(GetWindowRect(window, &frame) && GetClientRect(window, &client) &&
        GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor) &&
        frame.left >= monitor.rcWork.left && frame.top >= monitor.rcWork.top &&
        frame.right <= monitor.rcWork.right && frame.bottom <= monitor.rcWork.bottom, "window fits the work area");
    availableWidth = monitor.rcWork.right - monitor.rcWork.left - (frame.right - frame.left - client.right);
    availableHeight = monitor.rcWork.bottom - monitor.rcWork.top - (frame.bottom - frame.top - client.bottom);
    wsprintfA(info, "INFO requested DPI=%lu client=%ldx%ld\r\n", dpi, client.right, client.bottom);
    out(info);
    dpi = min(dpi, (DWORD)min(availableWidth * 96 / 552, availableHeight * 96 / 336));
    expectedWidth = MulDiv(552, (int)dpi, 96); expectedHeight = MulDiv(336, (int)dpi, 96);
    check(client.right == expectedWidth && client.bottom == expectedHeight, "client dimensions scale with DPI");
    for (child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        RECT bounds;
        int id = GetDlgCtrlID(child);
        int pixels = id == 1613 ? 21 : (id == 1609 || id == 1612) ? 14 : 15;
        HFONT face = (HFONT)SendMessageW(child, WM_GETFONT, 0, 0);
        check(count < (int)ARRAYSIZE(previousRect) && GetWindowRect(child, &bounds), "child bounds available");
        MapWindowPoints(NULL, window, (POINT *)&bounds, 2);
        check(IsWindowVisible(child) && bounds.left >= 0 && bounds.top >= 0 &&
            bounds.right <= client.right && bounds.bottom <= client.bottom, "control is visible inside the window");
        for (i = 0; i < count; ++i) if (IntersectRect(&overlap, &previousRect[i], &bounds))
            check(FALSE, "controls must not overlap");
        previousRect[count++] = bounds;
        GetClassNameW(child, name, ARRAYSIZE(name));
        if (!lstrcmpiW(name, L"EDIT") || !lstrcmpiW(name, L"BUTTON"))
            check((GetWindowLongPtrW(child, GWL_STYLE) & WS_TABSTOP) != 0, "interactive control supports Tab");
        check(GetObjectW(face, sizeof(font), &font) == sizeof(font) &&
            font.lfHeight == -MulDiv(pixels, (int)dpi, 96), "font scales with DPI");
        if (id == 1613 || id == 1614 || id == 1615)
            check(font.lfWeight == FW_BOLD, "title and field labels keep their emphasis");
        if (!lstrcmpiW(name, L"EDIT")) {
            LRESULT margins = SendMessageW(child, EM_GETMARGINS, 0, 0);
            ++edits;
            check(LOWORD(margins) == MulDiv(8, (int)dpi, 96) && HIWORD(margins) == LOWORD(margins),
                "editor padding scales evenly");
        }
        else {
            HDC dc = GetDC(child);
            HGDIOBJ old = SelectObject(dc, face);
            SIZE size;
            int length = GetWindowTextW(child, text, ARRAYSIZE(text));
            if (!lstrcmpiW(name, L"BUTTON")) {
                ++buttons;
                check(bounds.bottom - bounds.top == MulDiv(38, (int)dpi, 96), "action target scales with DPI");
            }
            check(length > 0 && GetTextExtentPoint32W(dc, text, length, &size) &&
                size.cx <= bounds.right - bounds.left && size.cy <= bounds.bottom - bounds.top,
                "label or button text fits");
            SelectObject(dc, old); ReleaseDC(child, dc);
        }
    }
    check(edits == 2 && buttons == 4 && count == 11, "only two editors and four actions");
    check(FindWindowExW(window, NULL, L"STATIC", L"服务与令牌") &&
        FindWindowExW(window, NULL, L"STATIC", L"服务地址") &&
        FindWindowExW(window, NULL, L"STATIC", L"访问令牌") &&
        FindWindowExW(window, NULL, L"STATIC", is_case(L"unsigned") ? L"请先查看并签署用户协议。" : L"留空则继续使用原令牌。") &&
        FindWindowExW(window, NULL, L"STATIC", is_case(L"unsigned") ? L"签署后即可设置访问令牌。" : L"如需更新，请输入新令牌。"),
        "token hints explain keeping or replacing the token");
}
static void reject(HWND button) {
    HWND status = GetDlgItem(found, 1609);
    WCHAR message[256]; RECT area, text; char info[128];
    HDC dc; HGDIOBJ old;
    SetWindowTextW(status, L"");
    SendMessageW(button, BM_CLICK, 0, 0);
    check(IsWindow(found) && GetWindowTextW(status, message, ARRAYSIZE(message)) > 0 &&
        !lstrcmpW(config.apiKey, previous) && !lstrcmpW(config.adapterBaseUrl, original),
        "invalid input is explained without changing configuration");
    check_feedback_color(TRUE);
    dc = GetDC(status);
    old = SelectObject(dc, (HFONT)SendMessageW(status, WM_GETFONT, 0, 0));
    GetClientRect(status, &area); text = area;
    DrawTextW(dc, message, -1, &text, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    wsprintfA(info, "INFO feedback text=%ldx%ld available=%ldx%ld\r\n", text.right, text.bottom, area.right, area.bottom);
    out(info);
    check(text.right > 0 && text.bottom > 0 && text.right <= area.right && text.bottom <= area.bottom,
        "validation feedback fits in the window");
    SelectObject(dc, old); ReleaseDC(status, dc);
}
static void check_selection(HWND field) {
    LRESULT selection;
    check(wait_focus(field), "focus is on the field ready for editing");
    selection = SendMessageW(field, EM_GETSEL, 0, 0);
    check(!LOWORD(selection) && HIWORD(selection) == GetWindowTextLengthW(field),
        "the current field can be replaced by typing");
}

static DWORD WINAPI inspect_window(LPVOID unused) {
    HWND base, key, save, cancel, remove, site;
    static WCHAR text[CX_HOME_API_KEY_CAP + 2];
    DWORD i, started = GetTickCount(); (void)unused;
    while (!found && GetTickCount() - started < 10000) { EnumWindows(find_window, 0); if (!found) Sleep(10); }
    check(found && !IsWindowEnabled(owner), "service window visible with owner disabled");
    check(SendMessageW(found, WM_GETICON, ICON_BIG, 0) && SendMessageW(found, WM_GETICON, ICON_SMALL, 0) &&
        GetClassLongPtrW(found, GCLP_HICON) && GetClassLongPtrW(found, GCLP_HICONSM), "window and class icons bound");
    check_layout(found);
    check_feedback_color(FALSE);
    base = FindWindowExW(found, NULL, L"EDIT", NULL);
    key = FindWindowExW(found, base, L"EDIT", NULL);
    save = FindWindowExW(found, NULL, L"BUTTON", L"保存");
    cancel = FindWindowExW(found, NULL, L"BUTTON", L"取消");
    remove = FindWindowExW(found, NULL, L"BUTTON", L"删除已保存的令牌");
    site = FindWindowExW(found, NULL, L"BUTTON", L"跳转到网站");
    check(base && key && save && cancel && remove && site && GetDlgItem(found, IDOK) == save && GetDlgItem(found, IDCANCEL) == cancel,
        "Save and Cancel use the standard dialog commands");
    check(GetWindowTextW(base, text, ARRAYSIZE(text)) && !lstrcmpW(text, original) &&
        !(GetWindowLongPtrW(base, GWL_STYLE) & ES_PASSWORD), "current address is editable in plain text");
    check(!GetWindowTextLengthW(key) && (GetWindowLongPtrW(key, GWL_STYLE) & ES_PASSWORD),
        "token field is masked and never prefilled");
    check(SendMessageW(base, EM_GETLIMITTEXT, 0, 0) == CX_HOME_ADAPTER_URL_CAP &&
        SendMessageW(key, EM_GETLIMITTEXT, 0, 0) == CX_HOME_API_KEY_CAP, "input limits include overflow sentinels");
    check_selection(is_case(L"no-token") ? key : base);
    if (is_case(L"unsigned")) {
        check(IsWindowEnabled(base) && !IsWindowEnabled(key) && !IsWindowEnabled(remove) && !IsWindowEnabled(site),
            "before consent only the address can be edited");
        SendMessageW(found, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(site), BN_CLICKED), (LPARAM)site);
        SendMessageW(found, WM_COMMAND, MAKEWPARAM(GetDlgCtrlID(remove), BN_CLICKED), (LPARAM)remove);
        check(!opened && !lstrcmpW(config.apiKey, previous), "blocked controls reject stale commands");
        check(GetNextDlgTabItem(found, base, FALSE) == save, "Tab skips all three unconfirmed controls");
        SetWindowTextW(key, replacement); reject(save);
        check(!GetWindowTextLengthW(key) && !SendMessageW(key, EM_CANUNDO, 0, 0),
            "a stale unsigned token is discarded without an undo record");
        SetWindowTextW(key, L""); SetWindowTextW(base, local);
        SendMessageW(save, BM_CLICK, 0, 0);
        return 0;
    }
    check(IsWindowEnabled(key) && IsWindowEnabled(site), "signed user can enter a token and visit the site");
    check(IsWindowEnabled(remove) == !is_case(L"no-token"), "deletion requires a saved token");
    check(GetNextDlgTabItem(found, base, FALSE) == key &&
        GetNextDlgTabItem(found, key, FALSE) == (is_case(L"no-token") ? site : remove) &&
        GetNextDlgTabItem(found, remove, FALSE) == site && GetNextDlgTabItem(found, site, FALSE) == save &&
        GetNextDlgTabItem(found, save, FALSE) == cancel &&
        GetNextDlgTabItem(found, cancel, FALSE) == base, "tab order follows the visual layout");
    if (is_case(L"forget")) {
        SetWindowTextW(base, other); SetWindowTextW(key, replacement);
        confirm_delete(remove, IDCANCEL);
        check(IsWindowEnabled(found) && !lstrcmpW(config.apiKey, previous) && !lstrcmpW(config.adapterBaseUrl, original) &&
            GetWindowTextW(base, text, ARRAYSIZE(text)) && !lstrcmpW(text, other) &&
            GetWindowTextW(key, text, ARRAYSIZE(text)) && !lstrcmpW(text, replacement),
            "canceling token deletion keeps the saved and unsaved values");
        confirm_delete(remove, IDOK);
    } else if (is_case(L"no-token")) {
        SetWindowTextW(key, replacement);
        SendMessageW(key, EM_SETSEL, 0, 0);
        SendMessageW(key, WM_CHAR, 1, 0); /* Ctrl+A inside the focused password editor. */
        check_selection(key);
        check(!IsWindowEnabled(remove), "a pending token does not enable deletion");
        SendMessageW(cancel, BM_CLICK, 0, 0);
    } else if (is_case(L"website") || is_case(L"website-local") || is_case(L"website-invalid")) {
        check(!opened, "no automatic browser launch");
        SendMessageW(found, WM_COMMAND, GetDlgCtrlID(site), 0);
        check(!opened, "a bare window command cannot launch the browser");
        SetWindowTextW(base, other); reject(site);
        SetWindowTextW(base, original); SetWindowTextW(key, replacement); reject(site);
        check(!opened, "unsaved changes block website navigation");
        SetWindowTextW(key, L"");
        if (is_case(L"website-invalid")) {
            reject(site);
            check(!opened, "malformed saved address is not sent to the browser");
        } else {
            SendMessageW(site, BM_CLICK, 0, 0);
            check(opened == 1 && shortcutCalls == 1 && IsWindow(found), "one explicit website action keeps the editor open");
            if (is_case(L"website-local")) {
                check(GetDlgItemTextW(found, 1609, text, ARRAYSIZE(text))
                    && !lstrcmpW(text, L"无法打开网站，请在 Windows 中设置默认浏览器。"),
                    "missing association is reported with no second automatic dispatch");
                check_feedback_color(TRUE);
                SendMessageW(site, BM_CLICK, 0, 0);
                check(opened == 2 && shortcutCalls == 2 && IsWindow(found), "explicit retry dispatches the same loopback origin once");
                check_feedback_color(FALSE);
            }
        }
        SendMessageW(cancel, BM_CLICK, 0, 0);
    } else if (is_case(L"invalid")) {
        SetWindowTextW(key, L" "); reject(save);
        check_selection(key);
        SetWindowTextW(key, L"invalid"); check_feedback_color(FALSE); reject(save);
        SetWindowTextW(key, L"tk_"); reject(save);
        SetWindowTextW(key, L"tk_invalid whitespace"); reject(save);
        SetWindowTextW(key, replacement);
        SetWindowTextW(base, L""); reject(save);
        check_selection(base);
        SetWindowTextW(base, L"https://name@invalid.test"); reject(save);
        check_selection(base);
        SetWindowTextW(base, local); SetWindowTextW(key, replacement); reject(save);
        lstrcpyW(text, local); lstrcatW(text, L"/tenant/service/api/");
        SetWindowTextW(key, L""); SetWindowTextW(base, text); reject(save);
        SetWindowTextW(base, other); SetWindowTextW(key, previous); reject(save);
        lstrcpyW(text, other);
        for (i = (DWORD)lstrlenW(text); i < CX_HOME_ADAPTER_URL_CAP; ++i) text[i] = L'a';
        text[i] = 0; SetWindowTextW(base, text); reject(save);
        SetWindowTextW(base, original);
        lstrcpyW(text, L"tk_");
        for (i = 3; i < CX_HOME_API_KEY_CAP; ++i) text[i] = L'a';
        text[i] = 0; SetWindowTextW(key, text); reject(save);
        SendMessageW(cancel, BM_CLICK, 0, 0);
    } else if (is_case(L"accept") || is_case(L"accept-local") || is_case(L"replace")) {
        if (is_case(L"replace")) {
            /* Deleting a draft via an ordinary editable operation can leave
               the value in the undo buffer even while the field is empty. */
            SendMessageW(key, EM_REPLACESEL, TRUE, (LPARAM)replacement);
            SendMessageW(key, EM_SETSEL, 0, -1);
            SendMessageW(key, EM_REPLACESEL, TRUE, (LPARAM)L"");
            SetWindowTextW(base, other);
            check(!IsWindowEnabled(key) && !GetWindowTextLengthW(key) && !SendMessageW(key, EM_CANUNDO, 0, 0),
                "an erased draft cannot be recovered on a different service");
            SetWindowTextW(base, original);
            SetWindowTextW(key, replacement);
            SetWindowTextW(base, other);
            check(!IsWindowEnabled(key) && !GetWindowTextLengthW(key),
                "an address outside the signed scope clears and freezes the draft token");
            check(!SendMessageW(key, EM_CANUNDO, 0, 0), "no undo operation can restore the prior draft token");
            SetWindowTextW(key, replacement); reject(save);
            SetWindowTextW(key, L"");
            SetWindowTextW(base, original);
            check(IsWindowEnabled(key), "returning to the signed service restores token editing");
        }
        SetWindowTextW(key, replacement);
        SendMessageW(save, BM_CLICK, 0, 0);
    } else if (is_case(L"save-same")) {
        lstrcpyW(text, original); lstrcatW(text, L"/api/");
        SetWindowTextW(base, text);
        SendMessageW(save, BM_CLICK, 0, 0);
    } else if (is_case(L"save-address")) {
        SetWindowTextW(base, local);
        SendMessageW(save, BM_CLICK, 0, 0);
    } else if (is_case(L"keyboard-token") || is_case(L"keyboard-empty")) {
        check(wait_focus(base) && PostMessageW(base, WM_KEYDOWN, VK_TAB, 0) && wait_focus(key), "Tab reaches token field");
        if (is_case(L"keyboard-empty")) {
            SetWindowTextW(base, local);
            check(!IsWindowEnabled(key), "a new address cannot use the confirmed source's token control");
            PostMessageW(base, WM_KEYDOWN, VK_RETURN, 0);
        } else {
            SetWindowTextW(key, replacement);
            PostMessageW(key, WM_KEYDOWN, VK_RETURN, 0);
        }
    } else if (is_case(L"keyboard-address") || is_case(L"keyboard-both")) {
        check(wait_focus(base), "focus begins on service address");
        if (is_case(L"keyboard-both")) {
            lstrcpyW(text, original); lstrcatW(text, L"/api/");
            SetWindowTextW(base, text);
            check(IsWindowEnabled(key), "the equivalent signed base with /api still allows an updated token");
            SetWindowTextW(key, replacement);
        } else SetWindowTextW(base, local);
        PostMessageW(base, WM_KEYDOWN, VK_RETURN, 0);
    } else {
        SetWindowTextW(base, local); SetWindowTextW(key, replacement);
        if (is_case(L"cancel")) SendMessageW(cancel, BM_CLICK, 0, 0);
        else if (is_case(L"escape")) PostMessageW(base, WM_KEYDOWN, VK_ESCAPE, 0);
        else if (is_case(L"close")) SendMessageW(found, WM_CLOSE, 0, 0);
        else if (is_case(L"quit")) check(PostThreadMessageW(mainThread, WM_QUIT, 17, 0), "WM_QUIT posted");
        else check(FALSE, "unknown fixture scenario");
    }
    return 0;
}

static DWORD WINAPI inspect_reopened(LPVOID unused) {
    DWORD started = GetTickCount();
    HWND key;
    (void)unused;
    while (!found && GetTickCount() - started < 10000) { EnumWindows(find_window, 0); if (!found) Sleep(10); }
    check(found && !IsWindowEnabled(owner), "reopening still uses a modal owned window");
    key = GetDlgItem(found, 1608);
    check(key && !GetWindowTextLengthW(key) && !SendMessageW(key, EM_CANUNDO, 0, 0),
        "reopening never recovers typed or saved token text");
    check_selection(config.apiKey[0] ? GetDlgItem(found, 1607) : key);
    PostMessageW(found, WM_KEYDOWN, VK_ESCAPE, 0);
    return 0;
}

void WinMainCRTStartup(void) {
    WCHAR dpiText[16]; DWORD i; HANDLE inspector; MSG message; BOOL accepted, sawQuit = FALSE;
    i = GetEnvironmentVariableW(L"CX_ADAPTER_TEST_BASE", original, ARRAYSIZE(original));
    check(i > 0 && i < 128, "fixture address set");
    lstrcpyW(other, original); lstrcatW(other, L"/secondary");
    i = GetEnvironmentVariableW(L"CX_ACCOUNT_TEST_LOCAL", local, ARRAYSIZE(local));
    check(i > 0 && i < 128, "fixture loopback address set");
    GetEnvironmentVariableW(L"CX_ACCOUNT_TEST_SCENARIO", scenario, ARRAYSIZE(scenario));
    i = GetEnvironmentVariableW(L"CXPLUS_NATIVE_UI_DPI", dpiText, ARRAYSIZE(dpiText));
    if (i && i < ARRAYSIZE(dpiText)) {
        dpi = 0;
        for (i = 0; dpiText[i]; ++i) dpi = dpi * 10 + (DWORD)(dpiText[i] - L'0');
    }
    config.examTestPage = TRUE;
    check(!cx_account_window(NULL, &config, TRUE), "ordinary editor unavailable in exam mode");
    config.examTestPage = FALSE;
    if (is_case(L"accept-local")) lstrcpyW(original, local);
    if (is_case(L"website") || is_case(L"website-local")) {
        if (is_case(L"website-local")) lstrcpyW(original, local);
        lstrcpyW(expectedSite, original); lstrcatW(expectedSite, L"/");
        check_desktop_request();
        lstrcatW(original, is_case(L"website-local") ? L"/api/" : L"/tenant/service/api/");
    } else if (is_case(L"website-invalid")) {
        lstrcpyW(original, L"https://name@invalid.test/app?token=sentinel");
    }
    lstrcpyW(config.adapterBaseUrl, original);
    if (!is_case(L"no-token")) lstrcpyW(config.apiKey, previous);
    mainThread = GetCurrentThreadId();
    owner = CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, 1, 1, NULL, NULL, GetModuleHandleW(NULL), NULL);
    check(owner != NULL, "owner HWND created");
    inspector = CreateThread(NULL, 0, inspect_window, NULL, 0, NULL);
    check(inspector != NULL, "UI inspector created");
    accepted = cx_account_window_with_opener(owner, &config, !is_case(L"unsigned"), record_site);
    WaitForSingleObject(inspector, INFINITE); CloseHandle(inspector);
    check(IsWindowEnabled(owner), "modal owner restored");
    if (is_case(L"accept") || is_case(L"accept-local") || is_case(L"no-token")) {
        found = NULL;
        inspector = CreateThread(NULL, 0, inspect_reopened, NULL, 0, NULL);
        check(inspector != NULL, "reopen inspector created");
        check(!cx_account_window_with_opener(owner, &config, TRUE, record_site), "Escape cancels the reopened editor");
        WaitForSingleObject(inspector, INFINITE); CloseHandle(inspector);
        check(IsWindowEnabled(owner), "owner restored after reopening");
    }
    DestroyWindow(owner);
    if (is_case(L"forget") || is_case(L"no-token"))
        check(accepted == is_case(L"forget") && !config.apiKey[0] && !lstrcmpW(config.adapterBaseUrl, original),
            "only confirmed deletion clears the existing token and never applies pending edits");
    else if (is_case(L"accept") || is_case(L"accept-local") || is_case(L"keyboard-token"))
        check(accepted && !lstrcmpW(config.apiKey, replacement) && !lstrcmpW(config.adapterBaseUrl, original), "token applied");
    else if (is_case(L"replace") || is_case(L"keyboard-both"))
        check(accepted && !lstrcmpW(config.apiKey, replacement) && !lstrcmpW(config.adapterBaseUrl, original),
            "only an equivalent signed service accepts the new token");
    else if (is_case(L"unsigned") || is_case(L"save-address") || is_case(L"keyboard-address") || is_case(L"keyboard-empty"))
        check(accepted && !config.apiKey[0] && !lstrcmpW(config.adapterBaseUrl, local), "address changed without a token");
    else if (is_case(L"save-same"))
        check(accepted && !lstrcmpW(config.apiKey, previous) && !lstrcmpW(config.adapterBaseUrl, original), "same service keeps existing token");
    else check(!accepted && !lstrcmpW(config.apiKey, previous) && !lstrcmpW(config.adapterBaseUrl, original),
        "dismissal leaves settings unchanged");
    if (is_case(L"quit")) {
        while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE)) if (message.message == WM_QUIT) { sawQuit = TRUE; break; }
        check(sawQuit && message.wParam == 17, "modal loop preserves WM_QUIT and exit code");
    }
    out("NATIVE ACCOUNT WINDOW TESTS PASS\r\n"); ExitProcess(0);
}
