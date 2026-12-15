#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include "account-window.h"
#include "ordinary-source.h"
#include "resource.h"

#define ACCOUNT_CLASS L"CXPlusNativeAccount"
#define ACCOUNT_WIDTH 536
#define ACCOUNT_HEIGHT 280
#define ACCOUNT_ADDRESS 1607
#define ACCOUNT_TOKEN 1608
#define ACCOUNT_STATUS 1609
#define ACCOUNT_DELETE 1610
#define ACCOUNT_SITE 1611
#define ACCOUNT_HINT 1612

static const WCHAR tokenHint[] = L"如需更新，请输入新令牌。";

typedef struct ACCOUNT_WINDOW {
    HWND window, base, key, status;
    CX_HOME_CONFIG *config;
    CX_ACCOUNT_SITE_OPENER openSite;
    DWORD dpi;
    HFONT font;
    BOOL accepted, signedHere;
    /* One extra character detects a paste beyond the configuration capacity. */
    WCHAR address[CX_HOME_ADAPTER_URL_CAP + 1], token[CX_HOME_API_KEY_CAP + 1];
} ACCOUNT_WINDOW;

static DWORD aw_ui_dpi(void) {
    WCHAR text[16]; DWORD length, value = 0, i; HDC screen;
    typedef UINT (WINAPI *DPI_FOR_SYSTEM)(void);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    DPI_FOR_SYSTEM getForSystem = user32 ? (DPI_FOR_SYSTEM)GetProcAddress(user32, "GetDpiForSystem") : NULL;
    length = GetEnvironmentVariableW(L"CXPLUS_NATIVE_UI_DPI", text, 16);
    if (length && length < 16) {
        for (i = 0; i < length; i++) {
            if (text[i] < L'0' || text[i] > L'9') { value = 0; break; }
            value = value * 10 + (DWORD)(text[i] - L'0'); if (value > 480) { value = 0; break; }
        }
        if (value >= 96) return value;
    }
    value = getForSystem ? getForSystem() : 0;
    if (!value) { screen = GetDC(NULL); if (screen) { value = (DWORD)GetDeviceCaps(screen, LOGPIXELSX); ReleaseDC(NULL, screen); } }
    return value ? value : 96;
}
static int aw_scale(const ACCOUNT_WINDOW *state, int value) { return MulDiv(value, (int)state->dpi, 96); }

static BOOL aw_frame(ACCOUNT_WINDOW *state, HWND parent, DWORD style, DWORD exStyle, RECT *bounds) {
    MONITORINFO monitor;
    RECT anchor, work, border = {0, 0, 0, 0};
    int width, height, horizontal, vertical;
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromWindow(parent, MONITOR_DEFAULTTOPRIMARY), &monitor) ||
        !AdjustWindowRectEx(&border, style, FALSE, exStyle)) return FALSE;
    work = monitor.rcWork;
    if (!parent || IsIconic(parent) || !GetWindowRect(parent, &anchor)) anchor = work;
    horizontal = border.right - border.left;
    vertical = border.bottom - border.top;
    /* Keep all buttons reachable even with a large system font on a small display. */
    width = work.right - work.left - horizontal;
    height = work.bottom - work.top - vertical;
    if (width <= 0 || height <= 0) return FALSE;
    state->dpi = min(state->dpi, (DWORD)min(width * 96 / ACCOUNT_WIDTH, height * 96 / ACCOUNT_HEIGHT));
    if (!state->dpi) return FALSE;
    width = aw_scale(state, ACCOUNT_WIDTH) + horizontal;
    height = aw_scale(state, ACCOUNT_HEIGHT) + vertical;
    bounds->left = max(work.left, min((anchor.left + anchor.right - width) / 2, work.right - width));
    bounds->top = max(work.top, min((anchor.top + anchor.bottom - height) / 2, work.bottom - height));
    bounds->right = bounds->left + width;
    bounds->bottom = bounds->top + height;
    return TRUE;
}

static HWND aw_control(ACCOUNT_WINDOW *state, const WCHAR *className, const WCHAR *text, DWORD style,
    int x, int y, int width, int height, int id) {
    HWND control = CreateWindowExW(!lstrcmpW(className, L"EDIT") ? WS_EX_CLIENTEDGE : 0,
        className, text, WS_CHILD | WS_VISIBLE | style, aw_scale(state, x), aw_scale(state, y),
        aw_scale(state, width), aw_scale(state, height), state->window, (HMENU)(INT_PTR)id,
        GetModuleHandleW(NULL), NULL);
    if (control) SendMessageW(control, WM_SETFONT, (WPARAM)state->font, TRUE);
    return control;
}

static BOOL aw_controls(ACCOUNT_WINDOW *state) {
    if (!aw_control(state, L"STATIC", L"服务地址", 0, 24, 14, 488, 24, 0)) return FALSE;
    state->base = aw_control(state, L"EDIT", state->config->adapterBaseUrl,
        WS_TABSTOP | ES_AUTOHSCROLL, 24, 40, 488, 32, ACCOUNT_ADDRESS);
    if (!state->base || !aw_control(state, L"STATIC", L"访问令牌", 0, 24, 80, 488, 24, 0)) return FALSE;
    state->key = aw_control(state, L"EDIT", L"", WS_TABSTOP | ES_PASSWORD | ES_AUTOHSCROLL,
        24, 106, 488, 32, ACCOUNT_TOKEN);
    if (!state->key) return FALSE;
    EnableWindow(state->key, state->signedHere);
    SendMessageW(state->base, EM_SETLIMITTEXT, CX_HOME_ADAPTER_URL_CAP, 0);
    SendMessageW(state->key, EM_SETLIMITTEXT, CX_HOME_API_KEY_CAP, 0);
    if (!aw_control(state, L"STATIC", state->signedHere ? L"留空则继续使用原令牌。" : L"请先查看并签署用户协议。",
        SS_NOPREFIX, 24, 146, 488, 24, ACCOUNT_HINT)) return FALSE;
    state->status = aw_control(state, L"STATIC", state->signedHere ? tokenHint : L"签署后即可设置访问令牌。", SS_NOPREFIX,
        24, 172, 488, 54, ACCOUNT_STATUS);
    return state->status &&
        aw_control(state, L"BUTTON", L"删除已保存的令牌", WS_TABSTOP | (state->signedHere && state->config->apiKey[0] ? 0 : WS_DISABLED),
            24, 228, 162, 34, ACCOUNT_DELETE) &&
        aw_control(state, L"BUTTON", L"跳转到网站", WS_TABSTOP | (state->signedHere ? 0 : WS_DISABLED), 196, 228, 112, 34, ACCOUNT_SITE) &&
        aw_control(state, L"BUTTON", L"保存", WS_TABSTOP | BS_DEFPUSHBUTTON, 332, 228, 84, 34, IDOK) &&
        aw_control(state, L"BUTTON", L"取消", WS_TABSTOP, 428, 228, 84, 34, IDCANCEL);
}

static void aw_delete_token(ACCOUNT_WINDOW *state) {
    if (!state->signedHere || !state->config->apiKey[0]) return;
    if (MessageBoxW(state->window,
        L"确认删除本次运行中保存的访问令牌吗？\r\n网站上的令牌不会被撤销。未保存的修改将被丢弃。",
        L"删除已保存的令牌", MB_OKCANCEL | MB_DEFBUTTON2 | MB_ICONWARNING) != IDOK) return;
    SecureZeroMemory(state->config->apiKey, sizeof(state->config->apiKey));
    state->accepted = TRUE;
    DestroyWindow(state->window);
}

/* Strip the saved API path entirely. Only the validated HTTPS origin or
   explicit local HTTP exception can reach the system URL handler. */
static BOOL aw_home_page(const WCHAR *saved, WCHAR *url, DWORD cap) {
    DWORD start, i;
    if (!cx_ordinary_source_base(saved, url, cap)) return FALSE;
    start = CompareStringOrdinal(url, 8, L"https://", 8, TRUE) == CSTR_EQUAL ? 8 : 7;
    for (i = start; url[i] && url[i] != L'/'; ++i) {
        WCHAR ch = url[i];
        if (!((ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') ||
            (ch >= L'0' && ch <= L'9') || ch == L'.' || ch == L'-' || ch == L':' ||
            ch == L'[' || ch == L']')) return FALSE;
    }
    if (i == start || i + 2 > cap) return FALSE;
    url[i] = L'/'; url[i + 1] = 0;
    return TRUE;
}

static void aw_visit(ACCOUNT_WINDOW *state) {
    const WCHAR *saved = state->config->adapterBaseUrl;
    if (!state->signedHere) return;
    if (GetWindowTextLengthW(state->key) || GetWindowTextLengthW(state->base) >= CX_HOME_ADAPTER_URL_CAP ||
        GetWindowTextW(state->base, state->address, ARRAYSIZE(state->address)) != lstrlenW(saved) ||
        CompareStringOrdinal(state->address, -1, saved, -1, FALSE) != CSTR_EQUAL) {
        SetWindowTextW(state->status, L"请先保存或取消修改，再跳转到网站。");
        return;
    }
    if (!aw_home_page(saved, state->address, ARRAYSIZE(state->address))) {
        SetWindowTextW(state->status, L"请先保存有效的服务地址。");
        return;
    }
    if (!state->openSite(state->window, state->address))
        SetWindowTextW(state->status, L"无法打开网站，请检查默认浏览器设置。");
    else SetWindowTextW(state->status, tokenHint);
}

static void aw_apply(ACCOUNT_WINDOW *state) {
    WCHAR error[256] = {0};
    int tokenLength = GetWindowTextLengthW(state->key);
    if (tokenLength && (!state->signedHere || !cx_ordinary_same_input(state->base, state->config))) {
        SetWindowTextW(state->status, L"签署后即可设置访问令牌。");
        return;
    }
    if (GetWindowTextLengthW(state->base) >= CX_HOME_ADAPTER_URL_CAP ||
        tokenLength >= CX_HOME_API_KEY_CAP) {
        SetWindowTextW(state->status, L"输入内容过长，请检查后重试。");
        return;
    }
    if (!GetWindowTextW(state->base, state->address, ARRAYSIZE(state->address))) state->address[0] = 0;
    if (GetWindowTextW(state->key, state->token, ARRAYSIZE(state->token)) == tokenLength) {
        state->accepted = cx_ordinary_source_apply(state->config, state->address,
            tokenLength ? state->token : NULL, error, ARRAYSIZE(error));
    }
    SecureZeroMemory(state->token, sizeof(state->token));
    if (state->accepted) DestroyWindow(state->window);
    else SetWindowTextW(state->status, error[0] ? error : L"无法应用设置，请检查服务地址和访问令牌。");
}

static LRESULT CALLBACK aw_proc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    ACCOUNT_WINDOW *state = (ACCOUNT_WINDOW *)GetWindowLongPtrW(window, GWLP_USERDATA);
    if (message == WM_NCCREATE) {
        state = (ACCOUNT_WINDOW *)((CREATESTRUCTW *)lParam)->lpCreateParams;
        state->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, (LONG_PTR)state);
    }
    if (!state) return DefWindowProcW(window, message, wParam, lParam);
    switch (message) {
    case WM_CTLCOLORSTATIC:
        SetBkMode((HDC)wParam, TRANSPARENT);
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    case WM_COMMAND: {
        int action = LOWORD(wParam);
        if (action == IDOK) aw_apply(state);
        else if (action == IDCANCEL) DestroyWindow(window);
        else if (action == ACCOUNT_DELETE) aw_delete_token(state);
        else if (action == ACCOUNT_SITE && HIWORD(wParam) == BN_CLICKED &&
            (HWND)lParam == GetDlgItem(window, ACCOUNT_SITE)) aw_visit(state);
        else if (state->status && HIWORD(wParam) == EN_CHANGE &&
            (action == ACCOUNT_ADDRESS || action == ACCOUNT_TOKEN)) {
            BOOL allowed = state->signedHere && cx_ordinary_same_input(state->base, state->config);
            if (action == ACCOUNT_ADDRESS) {
                cx_ordinary_token_field(state->key, allowed);
                SetDlgItemTextW(window, ACCOUNT_HINT, allowed ? L"留空则继续使用原令牌。" : L"请先查看并签署用户协议。");
            }
            SetWindowTextW(state->status, allowed ? tokenHint : L"签署后即可设置访问令牌。");
        }
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        if (state->key) {
            SetWindowTextW(state->key, L"");
            SendMessageW(state->key, EM_EMPTYUNDOBUFFER, 0, 0);
        }
        /* Cross-thread SendMessage can destroy this HWND inside GetMessage. */
        PostThreadMessageW(GetCurrentThreadId(), WM_NULL, 0, 0);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

static BOOL aw_open_site(HWND owner, const WCHAR *homePage) {
    return (INT_PTR)ShellExecuteW(owner, L"open", homePage, NULL, NULL, SW_SHOWNORMAL) > 32;
}

BOOL cx_account_window(HWND parent, CX_HOME_CONFIG *config, BOOL signedHere) {
    return cx_account_window_with_opener(parent, config, signedHere, aw_open_site);
}

BOOL cx_account_window_with_opener(HWND parent, CX_HOME_CONFIG *config, BOOL signedHere, CX_ACCOUNT_SITE_OPENER openSite) {
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    const DWORD exStyle = WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT;
    ACCOUNT_WINDOW *state;
    WNDCLASSEXW klass;
    MSG message;
    HICON icon;
    BOOL accepted, sawQuit = FALSE, ownerEnabled;
    int quitCode = 0, result;
    RECT bounds;
    if (!config || !openSite || config->examTestPage || config->autoStartExam || config->scriptIdentity[0]) return FALSE;
    state = (ACCOUNT_WINDOW *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*state));
    if (!state) return FALSE;
    state->config = config;
    state->signedHere = signedHere;
    state->openSite = openSite;
    state->dpi = aw_ui_dpi();
    if (!aw_frame(state, parent, style, exStyle, &bounds)) goto done;
    state->font = CreateFontW(-aw_scale(state, 16), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    if (!state->font) goto done;
    ZeroMemory(&klass, sizeof(klass));
    klass.cbSize = sizeof(klass);
    klass.lpfnWndProc = aw_proc;
    klass.hInstance = GetModuleHandleW(NULL);
    klass.lpszClassName = ACCOUNT_CLASS;
    klass.hCursor = LoadCursorW(NULL, IDC_ARROW);
    klass.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    icon = LoadIconW(klass.hInstance, MAKEINTRESOURCEW(CX_RESOURCE_APP_ICON));
    klass.hIcon = icon; klass.hIconSm = icon;
    if (!RegisterClassExW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) goto done;
    if (!CreateWindowExW(exStyle, ACCOUNT_CLASS, L"超星学习助手 - 服务地址与访问令牌", style,
        bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top,
        parent, NULL, klass.hInstance, state)) goto done;
    SendMessageW(state->window, WM_SETICON, ICON_BIG, (LPARAM)icon);
    SendMessageW(state->window, WM_SETICON, ICON_SMALL, (LPARAM)icon);
    if (!aw_controls(state)) goto done;
    ownerEnabled = parent && IsWindowEnabled(parent);
    if (ownerEnabled) EnableWindow(parent, FALSE);
    ShowWindow(state->window, SW_SHOW);
    if (!IsWindowVisible(state->window)) ShowWindow(state->window, SW_SHOW);
    UpdateWindow(state->window);
    SetFocus(state->base);
    while (IsWindow(state->window)) {
        result = GetMessageW(&message, NULL, 0, 0);
        if (result <= 0) {
            if (!result) { sawQuit = TRUE; quitCode = (int)message.wParam; }
            DestroyWindow(state->window);
            break;
        }
        if (!IsDialogMessageW(state->window, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    if (ownerEnabled && IsWindow(parent)) {
        EnableWindow(parent, TRUE);
        if (!sawQuit) SetForegroundWindow(parent);
    }
done:
    if (state->window && IsWindow(state->window)) DestroyWindow(state->window);
    accepted = state->accepted;
    if (state->font) DeleteObject(state->font);
    SecureZeroMemory(state, sizeof(*state));
    HeapFree(GetProcessHeap(), 0, state);
    if (sawQuit) PostQuitMessage(quitCode);
    return accepted;
}
