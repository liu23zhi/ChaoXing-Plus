#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "account-window.h"
#include "ordinary-source.h"
#include "ordinary-website.h"
#include "ordinary-ui.h"
#include "ordinary-edit.h"
#include "resource.h"

#define ACCOUNT_CLASS L"CXPlusNativeAccount"
#define ACCOUNT_WIDTH 552
#define ACCOUNT_HEIGHT 336
#define ACCOUNT_ADDRESS 1607
#define ACCOUNT_TOKEN 1608
#define ACCOUNT_STATUS 1609
#define ACCOUNT_DELETE 1610
#define ACCOUNT_SITE 1611
#define ACCOUNT_HINT 1612
#define ACCOUNT_TITLE 1613
#define ACCOUNT_ADDRESS_LABEL 1614
#define ACCOUNT_TOKEN_LABEL 1615

static const WCHAR tokenHint[] = L"如需更新，请输入新令牌。";

typedef struct ACCOUNT_WINDOW {
    HWND window, base, key, status;
    CX_HOME_CONFIG *config;
    CX_ACCOUNT_SITE_OPENER openSite;
    DWORD dpi;
    HFONT font, titleFont, labelFont, noteFont;
    BOOL accepted, signedHere, validationError;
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
    BOOL edit = !lstrcmpW(className, L"EDIT");
    HFONT face = state->font;
    HWND control = CreateWindowExW(edit ? WS_EX_CLIENTEDGE : 0,
        className, text, WS_CHILD | WS_VISIBLE | style, aw_scale(state, x), aw_scale(state, y),
        aw_scale(state, width), aw_scale(state, height), state->window, (HMENU)(INT_PTR)id,
        GetModuleHandleW(NULL), NULL);
    if (!control) return NULL;
    if (id == ACCOUNT_TITLE) face = state->titleFont;
    else if (id == ACCOUNT_TOKEN_LABEL || id == ACCOUNT_ADDRESS_LABEL) face = state->labelFont;
    else if (id == ACCOUNT_HINT || id == ACCOUNT_STATUS) face = state->noteFont;
    SendMessageW(control, WM_SETFONT, (WPARAM)face, TRUE);
    if (edit) {
        cx_ui_edit(control, state->dpi);
    } else if (!lstrcmpW(className, L"BUTTON")) {
        cx_ui_button(control, id == IDOK ? CX_UI_PRIMARY : id == ACCOUNT_DELETE ? CX_UI_DANGER
            : id == ACCOUNT_SITE ? CX_UI_QUIET : CX_UI_SECONDARY);
    }
    return control;
}

static BOOL aw_controls(ACCOUNT_WINDOW *state) {
    if (!aw_control(state, L"STATIC", L"服务与令牌", SS_CENTERIMAGE, 24, 18, 504, 32, ACCOUNT_TITLE) ||
        !aw_control(state, L"STATIC", L"服务地址", SS_CENTERIMAGE, 24, 60, 504, 24, ACCOUNT_ADDRESS_LABEL)) return FALSE;
    state->base = aw_control(state, L"EDIT", state->config->adapterBaseUrl,
        WS_TABSTOP | ES_AUTOHSCROLL, 24, 90, 504, 34, ACCOUNT_ADDRESS);
    if (!state->base || !aw_control(state, L"STATIC", L"访问令牌", SS_CENTERIMAGE,
        24, 140, 108, 24, ACCOUNT_TOKEN_LABEL)) return FALSE;
    if (!aw_control(state, L"STATIC", state->signedHere ? L"留空则继续使用原令牌。" : L"请先查看并签署用户协议。",
        SS_NOPREFIX | SS_RIGHT | SS_CENTERIMAGE, 144, 140, 384, 24, ACCOUNT_HINT)) return FALSE;
    state->key = aw_control(state, L"EDIT", L"", WS_TABSTOP | ES_PASSWORD | ES_AUTOHSCROLL,
        24, 170, 504, 34, ACCOUNT_TOKEN);
    if (!state->key) return FALSE;
    EnableWindow(state->key, state->signedHere);
    SendMessageW(state->base, EM_SETLIMITTEXT, CX_HOME_ADAPTER_URL_CAP, 0);
    SendMessageW(state->key, EM_SETLIMITTEXT, CX_HOME_API_KEY_CAP, 0);
    state->status = aw_control(state, L"STATIC", state->signedHere ? tokenHint : L"签署后即可设置访问令牌。",
        SS_NOPREFIX | SS_EDITCONTROL, 24, 214, 504, 48, ACCOUNT_STATUS);
    return state->status &&
        aw_control(state, L"BUTTON", L"删除已保存的令牌", WS_TABSTOP | (state->signedHere && state->config->apiKey[0] ? 0 : WS_DISABLED),
            24, 274, 152, 38, ACCOUNT_DELETE) &&
        aw_control(state, L"BUTTON", L"跳转到网站", WS_TABSTOP | (state->signedHere ? 0 : WS_DISABLED), 184, 274, 120, 38, ACCOUNT_SITE) &&
        aw_control(state, L"BUTTON", L"保存", WS_TABSTOP | BS_DEFPUSHBUTTON, 334, 274, 92, 38, IDOK) &&
        aw_control(state, L"BUTTON", L"取消", WS_TABSTOP, 436, 274, 92, 38, IDCANCEL);
}

static void aw_focus(HWND field) {
    SetFocus(field);
    SendMessageW(field, EM_SETSEL, 0, -1);
}

static void aw_feedback(ACCOUNT_WINDOW *state, const WCHAR *text, HWND invalid) {
    state->validationError = invalid != NULL;
    cx_ui_edit_error(state->base, invalid == state->base);
    cx_ui_edit_error(state->key, invalid == state->key);
    SetWindowTextW(state->status, text);
    if (invalid == state->base || invalid == state->key) aw_focus(invalid);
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

static void aw_visit(ACCOUNT_WINDOW *state) {
    const WCHAR *saved = state->config->adapterBaseUrl;
    if (!state->signedHere) return;
    if (GetWindowTextLengthW(state->key) || GetWindowTextLengthW(state->base) >= CX_HOME_ADAPTER_URL_CAP ||
        GetWindowTextW(state->base, state->address, ARRAYSIZE(state->address)) != lstrlenW(saved) ||
        CompareStringOrdinal(state->address, -1, saved, -1, FALSE) != CSTR_EQUAL) {
        aw_feedback(state, L"请先保存或取消修改，再跳转到网站。",
            IsWindowEnabled(state->key) && GetWindowTextLengthW(state->key) ? state->key : state->base);
        return;
    }
    if (!cx_ordinary_home_page(saved, state->address, ARRAYSIZE(state->address))) {
        aw_feedback(state, L"请先保存有效的服务地址。", state->base);
        return;
    }
    if (!state->openSite(state->window, state->address)) {
        WCHAR failure[128];
        cx_website_failure(failure, GetLastError());
        aw_feedback(state, failure, GetDlgItem(state->window, ACCOUNT_SITE));
    } else aw_feedback(state, tokenHint, NULL);
}

static void aw_apply(ACCOUNT_WINDOW *state) {
    WCHAR error[256] = {0};
    int tokenLength = GetWindowTextLengthW(state->key);
    if (tokenLength && (!state->signedHere || !cx_ordinary_same_input(state->base, state->config))) {
        cx_ordinary_token_field(state->key, FALSE);
        aw_feedback(state, L"签署后即可设置访问令牌。", state->base);
        return;
    }
    if (GetWindowTextLengthW(state->base) >= CX_HOME_ADAPTER_URL_CAP ||
        tokenLength >= CX_HOME_API_KEY_CAP) {
        aw_feedback(state, L"输入内容过长，请检查后重试。",
            tokenLength >= CX_HOME_API_KEY_CAP ? state->key : state->base);
        return;
    }
    if (!GetWindowTextW(state->base, state->address, ARRAYSIZE(state->address))) state->address[0] = 0;
    if (GetWindowTextW(state->key, state->token, ARRAYSIZE(state->token)) == tokenLength) {
        state->accepted = cx_ordinary_source_apply(state->config, state->address,
            tokenLength ? state->token : NULL, error, ARRAYSIZE(error));
    }
    SecureZeroMemory(state->token, sizeof(state->token));
    if (state->accepted) DestroyWindow(state->window);
    else aw_feedback(state, error[0] ? error : L"无法应用设置，请检查服务地址和访问令牌。",
        tokenLength ? state->key : state->base);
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
    case WM_CTLCOLORSTATIC: {
        int id = GetDlgCtrlID((HWND)lParam);
        COLORREF color = CX_UI_TEXT;
        if (id == ACCOUNT_TOKEN) break; /* Keep the system disabled edit colors. */
        if (id == ACCOUNT_HINT) color = CX_UI_MUTED;
        if (id == ACCOUNT_STATUS) color = state->validationError ? CX_UI_ERROR : CX_UI_MUTED;
        return (LRESULT)cx_ui_static((HDC)wParam, color);
    }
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
                if (!allowed && GetFocus() == state->key) SetFocus(state->base);
                cx_ordinary_token_field(state->key, allowed);
                SetDlgItemTextW(window, ACCOUNT_HINT, allowed ? L"留空则继续使用原令牌。" : L"请先查看并签署用户协议。");
            }
            aw_feedback(state, allowed ? tokenHint : L"签署后即可设置访问令牌。", NULL);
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

BOOL cx_ordinary_open_website(HWND owner, const WCHAR *homePage) {
    IShellDispatch2 *shell = NULL;
    HRESULT init;
    BOOL opened;
    DWORD failure;
    if (!IsWindow(owner)) { SetLastError(ERROR_INVALID_WINDOW_HANDLE); return FALSE; }
    init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE) { SetLastError((DWORD)init); return FALSE; }
    /* Select exactly one handler before dispatch. Never retry a rejected or
       cancelled action with a different security context. */
    if (cx_user_shell_context()) opened = cx_user_open_home(owner, homePage, ShellExecuteExW);
    else {
        shell = cx_desktop_shell();
        opened = shell && cx_desktop_open_home(shell, homePage);
    }
    failure = GetLastError();
    if (shell) shell->lpVtbl->Release(shell);
    if (SUCCEEDED(init)) CoUninitialize();
    if (!opened) SetLastError(failure);
    return opened;
}

BOOL cx_account_window(HWND parent, CX_HOME_CONFIG *config, BOOL signedHere) {
    return cx_account_window_with_opener(parent, config, signedHere, cx_ordinary_open_website);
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
    state->font = cx_ui_font(state->dpi, 15, FALSE);
    state->titleFont = cx_ui_font(state->dpi, 21, TRUE);
    state->labelFont = cx_ui_font(state->dpi, 15, TRUE);
    state->noteFont = cx_ui_font(state->dpi, 14, FALSE);
    if (!state->font || !state->titleFont || !state->labelFont || !state->noteFont) goto done;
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
    aw_focus(signedHere && !config->apiKey[0] ? state->key : state->base);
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
    if (state->noteFont) DeleteObject(state->noteFont);
    if (state->labelFont) DeleteObject(state->labelFont);
    if (state->titleFont) DeleteObject(state->titleFont);
    if (state->font) DeleteObject(state->font);
    SecureZeroMemory(state, sizeof(*state));
    HeapFree(GetProcessHeap(), 0, state);
    if (sawQuit) PostQuitMessage(quitCode);
    return accepted;
}
