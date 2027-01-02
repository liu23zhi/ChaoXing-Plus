/* Direct real-client testing: interaction settings, credential policy and
   launch preparation. Settings are session-local and only injected into the
   selected CXExam process. */
#ifndef CX_PRACTICE_DIRECT_INC
#define CX_PRACTICE_DIRECT_INC

#include "practice-interaction.h"

/* Public services never receive a long-lived personal token from this local
   test path. A literal loopback or private-LAN address may use the
   personal access token already configured under "服务与令牌"; everything
   else may still run an injection-only test with answering frozen. */
static BOOL home_direct_token_allowed(const WCHAR *base, const WCHAR *token) {
    return cx_test_network(base) != CX_PUBLIC && cx_ordinary_personal_token(token);
}

static int home_direct_credential(const HOME_STATE *state) {
    const CX_HOME_CONFIG *config;
    if (!state || !state->config) return 0;
    config = state->config;
    if (cx_script_lease_current_grant(&config->verifiedExam)
        && cx_grant_matches(&config->verifiedExam, config->adapterBaseUrl,
            config->apiKey, config->scriptIdentity))
        return 2; /* active short-lived script grant */
    if (home_direct_token_allowed(config->adapterBaseUrl, config->apiKey))
        return 1; /* local/LAN direct personal token, no exchange */
    return 0;
}

static void home_direct_interaction_defaults(const HOME_STATE *state, CX_PRACTICE_INTERACTION *io) {
    if (!io) return;
    ZeroMemory(io, sizeof(*io));
    io->manual = state && state->options ? !state->options->answerModeAuto : FALSE;
    lstrcpynW(io->answerKey, (state && state->options && state->options->answerKey[0])
        ? state->options->answerKey : CX_PRACTICE_DEFAULT_ANSWER_KEY, ARRAYSIZE(io->answerKey));
    io->count = 1;
    io->panelMode = (state && state->options && !state->options->panelEnabled)
        ? CX_PRACTICE_PANEL_NEVER : CX_PRACTICE_PANEL_ALWAYS;
    lstrcpynW(io->panelKey, CX_PRACTICE_DEFAULT_PANEL_KEY, ARRAYSIZE(io->panelKey));
    io->deep = state ? home_sample_deep((HOME_STATE *)state) : TRUE;
}

static void home_direct_interaction_summary(const CX_PRACTICE_INTERACTION *io, WCHAR *out, DWORD cap) {
        static const WCHAR *const panels[] = { L"面板一直显示", L"面板按键切换", L"面板一直不显示" };
    WCHAR number[16];
    if (!out || !cap) return;
    out[0] = 0;
    if (!io) return;
    if (io->manual) {
        home_copy(out, cap, L"手动答题（");
        home_append(out, cap, io->answerKey[0] ? io->answerKey : L"未设置按键");
        home_append(out, cap, L"，每次 ");
        wsprintfW(number, L"%d", io->count);
        home_append(out, cap, number);
        home_append(out, cap, L" 题）");
    } else home_copy(out, cap, L"自动答题");
    home_append(out, cap, L" · ");
    home_append(out, cap, panels[io->panelMode >= CX_PRACTICE_PANEL_ALWAYS && io->panelMode <= CX_PRACTICE_PANEL_NEVER
        ? io->panelMode : CX_PRACTICE_PANEL_ALWAYS]);
    if (io->panelMode == CX_PRACTICE_PANEL_HOLD && io->panelKey[0]) {
        home_append(out, cap, L"（");
        home_append(out, cap, io->panelKey);
        home_append(out, cap, L"）");
    }
    home_append(out, cap, io->deep ? L" · 深度思考开启" : L" · 深度思考关闭");
}

static BOOL home_direct_interaction_validate(const CX_PRACTICE_INTERACTION *io, WCHAR *error, DWORD errorCap) {
    if (error && errorCap) error[0] = 0;
    if (!io) return FALSE;
    if (io->panelMode < CX_PRACTICE_PANEL_ALWAYS || io->panelMode > CX_PRACTICE_PANEL_NEVER) {
        home_copy(error, errorCap, L"请选择面板显示模式。"); return FALSE;
    }
    if (io->count < 1 || io->count > CX_PRACTICE_MAX_MANUAL_COUNT) {
        home_copy(error, errorCap, L"一次答几题请输入 1 至 100 的整数。"); return FALSE;
    }
    if (io->manual) {
        if (!io->answerKey[0]) { home_copy(error, errorCap, L"请填写手动答题按键。"); return FALSE; }
        if (!cx_options_shortcut_allowed(io->answerKey)) {
            home_copy(error, errorCap, L"答题按键无效、会被客户端拦截，或可能触发客户端退出，请换一个组合。"); return FALSE;
        }
    }
    if (io->panelMode == CX_PRACTICE_PANEL_HOLD) {
        if (!io->panelKey[0]) { home_copy(error, errorCap, L"请填写显示面板按键。"); return FALSE; }
        if (!cx_options_shortcut_allowed(io->panelKey)) {
            home_copy(error, errorCap, L"显示面板按键无效、会被客户端拦截，或可能触发客户端退出，请换一个组合。"); return FALSE;
        }
        if (io->manual && !lstrcmpiW(io->answerKey, io->panelKey)) {
            home_copy(error, errorCap, L"答题按键与显示面板按键不能相同。"); return FALSE;
        }
    }
    return TRUE;
}

static BOOL home_direct_json_raw(char *out, DWORD cap, DWORD *at, const char *text) {
    while (text && *text) { if (!home_json_append_char(out, cap, at, *text++)) return FALSE; }
    return TRUE;
}

static BOOL home_direct_pair_raw(char *out, DWORD cap, DWORD *at, const char *key, const char *raw, BOOL *first) {
    if (!*first && !home_json_append_char(out, cap, at, ',')) return FALSE;
    *first = FALSE;
    if (!home_json_append_char(out, cap, at, '"') || !home_direct_json_raw(out, cap, at, key)
        || !home_json_append_char(out, cap, at, '"') || !home_json_append_char(out, cap, at, ':')) return FALSE;
    return home_direct_json_raw(out, cap, at, raw);
}

static BOOL home_direct_interaction_patch(const CX_PRACTICE_INTERACTION *io, BOOL frozen,
    char *out, DWORD cap, DWORD *length) {
    static const WCHAR *const panelModes[] = { L"always", L"hold", L"never" };
    char digits[16];
    BOOL first = TRUE;
    DWORD at = 0;
    if (!io || !out || cap < 64) return FALSE;
    wsprintfA(digits, "%d", io->count < 1 ? 1 : io->count > CX_PRACTICE_MAX_MANUAL_COUNT ? CX_PRACTICE_MAX_MANUAL_COUNT : io->count);
    if (!home_json_append_char(out, cap, &at, '{')
        || !home_json_append_pair(out, cap, &at, "common.settings.windows-answer-mode",
            frozen ? L"auto" : io->manual ? L"manual" : L"auto", &first)
        || !home_json_append_pair(out, cap, &at, "common.settings.windows-answer-key",
            io->answerKey, &first)
        || !home_direct_pair_raw(out, cap, &at, "common.settings.windows-manual-answer-count", digits, &first)
        || !home_direct_pair_raw(out, cap, &at, "common.settings.windows-panel-enabled",
            io->panelMode == CX_PRACTICE_PANEL_NEVER ? "false" : "true", &first)
        || !home_direct_pair_raw(out, cap, &at, "common.settings.windows-panel-collapsed", "false", &first)
        || !home_json_append_pair(out, cap, &at, "script.ui.panelMode",
            panelModes[io->panelMode < 0 || io->panelMode > 2 ? 0 : io->panelMode], &first)
        || !home_json_append_pair(out, cap, &at, "script.ui.panelShortcut",
            io->panelMode == CX_PRACTICE_PANEL_HOLD ? io->panelKey : L"", &first)
        || !home_direct_pair_raw(out, cap, &at, "cx.new.study.deepThinking", io->deep ? "true" : "false", &first)
        || (frozen && (
            !home_direct_pair_raw(out, cap, &at, "common.settings.windows-auto-submit", "false", &first)
            || !home_direct_pair_raw(out, cap, &at, "cx.new.study.enableAnswer", "false", &first)
            || !home_direct_pair_raw(out, cap, &at, "cx.new.study.enableChapterTest", "false", &first)
            || !home_direct_pair_raw(out, cap, &at, "cx.new.study.enableAIFallbackAnswer", "false", &first)
            || !home_direct_pair_raw(out, cap, &at, "cx.new.study.enableExamAutoSubmit", "false", &first)
            || !home_direct_pair_raw(out, cap, &at, "cx.new.study.enableRandomFallbackAnswer", "false", &first)
            || !home_json_append_pair(out, cap, &at, "cx.new.study.upload", L"save", &first)
            || !home_json_append_pair(out, cap, &at, "cx.new.study.mode", L"manually", &first)))
        || !home_json_append_char(out, cap, &at, '}')) return FALSE;
    if (length) *length = at;
    return TRUE;
}

/* Merge the interaction override into a copied config's settingsJson so it
   wins over older saved preferences while leaving the user's persisted
   configuration untouched. */
static BOOL home_direct_merge_settings(const CX_HOME_CONFIG *source, const char *patch,
    CX_HOME_CONFIG *destination, WCHAR *error, DWORD errorCap) {
    char *base = NULL, *merged = NULL;
    DWORD capacity = CX_HOME_SETTINGS_CAP * 3U + 32U, baseLength = 0, mergedLength = 0;
    int converted;
    BOOL ok = FALSE;
    if (!source || !patch || !destination) return FALSE;
    base = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, capacity);
    merged = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, capacity);
    if (!base || !merged) { home_copy(error, errorCap, L"直接启动设置内存不足。"); goto done; }
    converted = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS,
        source->settingsJson[0] ? source->settingsJson : L"{}", -1, base, (int)capacity - 1, NULL, NULL);
    if (converted <= 1) { home_copy(error, errorCap, L"当前交互偏好无效，未能准备直接启动。"); goto done; }
    baseLength = (DWORD)converted - 1;
    if (!cx_config_merge_settings(base, baseLength, patch, (DWORD)lstrlenA(patch),
        merged, capacity, &mergedLength, error, errorCap)) goto done;
    converted = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, merged, (int)mergedLength,
        destination->settingsJson, CX_HOME_SETTINGS_CAP - 1);
    if (converted <= 0) { home_copy(error, errorCap, L"直接启动交互设置超出长度限制。"); goto done; }
    destination->settingsJson[converted] = 0;
    ok = TRUE;
done:
    if (base) { SecureZeroMemory(base, capacity); HeapFree(GetProcessHeap(), 0, base); }
    if (merged) { SecureZeroMemory(merged, capacity); HeapFree(GetProcessHeap(), 0, merged); }
    return ok;
}

/* Pure preparation step (exercised by native tests): decides which credential
   applies, merges interaction settings and fills copies for the launch.
   Returns -1 on preparation failure; 0 for an injection-only test with the
   answering path frozen; 1 for a direct local/LAN personal token; 2 for an
   active short-lived script grant. */
static int home_direct_prepare(const HOME_STATE *state, const CX_PRACTICE_INTERACTION *io,
    const WCHAR *clientPath, CX_HOME_CONFIG *launchConfig, CX_OPTIONS *launchOptions,
    WCHAR *error, DWORD errorCap) {
    char patch[2048];
    DWORD patchLength = 0;
    int credential;
    BOOL frozen;
    const WCHAR *injectMode, *proxyCarrier;
    if (error && errorCap) error[0] = 0;
    if (!state || !state->config || !state->options || !io || !clientPath || !clientPath[0]
        || !launchConfig || !launchOptions) return -1;
    credential = home_direct_credential(state);
    frozen = credential == 0;
    if (!home_direct_interaction_validate(io, error, errorCap)) return -1;
    if (!home_direct_interaction_patch(io, frozen, patch, sizeof(patch), &patchLength)) {
        home_copy(error, errorCap, L"交互设置生成失败，请重试。"); return -1;
    }
    CopyMemory(launchConfig, state->config, sizeof(*launchConfig));
    if (!home_direct_merge_settings(state->config, patch, launchConfig, error, errorCap)) return -1;
    if (credential != 2) {
        /* Never keep a script grant on the local/direct and frozen paths. */
        SecureZeroMemory(&launchConfig->verifiedExam, sizeof(launchConfig->verifiedExam));
        SecureZeroMemory(launchConfig->scriptIdentity, sizeof(launchConfig->scriptIdentity));
    }
    if (credential == 0) {
        /* Frozen injection test: no personal token reaches the selected app. */
        SecureZeroMemory(launchConfig->apiKey, sizeof(launchConfig->apiKey));
    }
    CopyMemory(launchOptions, state->options, sizeof(*launchOptions));
    home_copy(launchOptions->clientPath, CX_OPTIONS_PATH_CAP, clientPath);
    launchOptions->clientPathSet = TRUE;
    launchOptions->practiceClientPicked = TRUE;
    launchOptions->clientFirstSet = FALSE;
    launchOptions->clientFirst = FALSE;
    launchOptions->scanClientsSet = FALSE;
    launchOptions->scanClients = FALSE;
    launchOptions->selectClientSet = FALSE;
    launchOptions->selectClient = FALSE;
    launchOptions->clientIndexSet = FALSE;
    launchOptions->listClientsSet = FALSE;
    launchOptions->listClients = FALSE;
    launchOptions->silentScenarioSet = FALSE;
    launchOptions->silentScenario = FALSE;
    launchOptions->stopClientOnExitSet = TRUE;
    launchOptions->stopClientOnExit = TRUE;
    injectMode = pp_inject_mode_valid(state->directInjectMode)
        ? state->directInjectMode : CX_PRACTICE_INJECT_MODE_AUTO;
    proxyCarrier = pp_inject_mode_index(injectMode) == 2 && pp_proxy_carrier_valid(state->directProxyCarrier)
        ? state->directProxyCarrier : CX_PRACTICE_PROXY_CARRIER_AUTO;
    lstrcpynW(launchOptions->injectMode, injectMode, CX_OPTIONS_SHORT_CAP);
    launchOptions->injectModeSet = TRUE;
    lstrcpynW(launchOptions->proxyTarget, proxyCarrier, ARRAYSIZE(launchOptions->proxyTarget));
    launchOptions->proxyTargetSet = TRUE;
    return credential;
}

/* ---- Native interaction settings dialog ---- */
#define CX_DS_CLASS L"CXPlusDirectSettings"
#define CX_DS_THREAD_DONE (WM_APP + 41)
enum {
    CX_DS_TITLE = 4310, CX_DS_DESC, CX_DS_MODE_LABEL, CX_DS_MODE,
    CX_DS_KEY_LABEL, CX_DS_KEY, CX_DS_KEY_HINT, CX_DS_COUNT_LABEL, CX_DS_COUNT,
    CX_DS_COUNT_HINT, CX_DS_PANEL_LABEL, CX_DS_PANEL, CX_DS_PANEL_KEY_LABEL,
    CX_DS_PANEL_KEY, CX_DS_PANEL_KEY_HINT, CX_DS_DEEP, CX_DS_STATUS, CX_DS_SAVE, CX_DS_CANCEL
};

typedef struct CX_DIRECT_DIALOG {
    HWND window, mode, key, count, panel, panelKey, deep, status;
    HFONT heading, normal;
    UINT dpi;
    CX_PRACTICE_INTERACTION *io;
    BOOL accepted;
} CX_DIRECT_DIALOG;

static int cx_ds_px(const CX_DIRECT_DIALOG *d, int value) { return MulDiv(value, (int)d->dpi, 96); }

static void cx_ds_status(CX_DIRECT_DIALOG *d, const WCHAR *text) {
    SetDlgItemTextW(d->window, CX_DS_STATUS, text ? text : L"");
}

static void cx_ds_sync(CX_DIRECT_DIALOG *d) {
    BOOL manual = SendMessageW(d->mode, CB_GETCURSEL, 0, 0) == 1;
    BOOL hold = SendMessageW(d->panel, CB_GETCURSEL, 0, 0) == 1;
    EnableWindow(d->key, manual);
    EnableWindow(d->count, manual);
    EnableWindow(d->panelKey, hold);
}

static LRESULT CALLBACK cx_ds_proc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    CX_DIRECT_DIALOG *d = (CX_DIRECT_DIALOG *)GetWindowLongPtrW(window, GWLP_USERDATA);
    if (message == WM_NCCREATE) {
        d = (CX_DIRECT_DIALOG *)((CREATESTRUCTW *)lp)->lpCreateParams;
        d->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, (LONG_PTR)d);
    }
    if (!d) return DefWindowProcW(window, message, wp, lp);
    if (message == WM_CTLCOLORSTATIC) {
        int id = GetDlgCtrlID((HWND)lp);
        return (LRESULT)cx_ui_static((HDC)wp, id == CX_DS_TITLE ? CX_UI_TEXT :
            id == CX_DS_STATUS ? CX_UI_ERROR : CX_UI_MUTED);
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wp) == IDCANCEL)) {
        DestroyWindow(window); return 0;
    }
    if (message == WM_COMMAND) {
        WORD id = LOWORD(wp), code = HIWORD(wp);
        if (id == CX_DS_SAVE && code == BN_CLICKED) {
            CX_PRACTICE_INTERACTION next;
            WCHAR error[192] = {0}, text[32] = {0};
            BOOL manual, hold;
            int i, index = 0;
            ZeroMemory(&next, sizeof(next));
            manual = SendMessageW(d->mode, CB_GETCURSEL, 0, 0) == 1;
            hold = SendMessageW(d->panel, CB_GETCURSEL, 0, 0) == 1;
            next.manual = manual;
            next.panelMode = (int)SendMessageW(d->panel, CB_GETCURSEL, 0, 0);
            if (next.panelMode < 0 || next.panelMode > 2) next.panelMode = 0;
            GetWindowTextW(d->key, next.answerKey, ARRAYSIZE(next.answerKey));
            GetWindowTextW(d->panelKey, next.panelKey, ARRAYSIZE(next.panelKey));
            GetWindowTextW(d->count, text, ARRAYSIZE(text));
            next.count = 0;
            while (text[0] == L' ' || text[0] == L'\t') CopyMemory(text, text + 1, (lstrlenW(text)) * sizeof(WCHAR) + sizeof(WCHAR));
            for (i = 0; text[i]; ++i) {
                if (text[i] < L'0' || text[i] > L'9') { index = -1; break; }
                if (i >= 4) { index = -1; break; }
                next.count = next.count * 10 + (int)(text[i] - L'0');
            }
            if (index == -1) next.count = 0;
            next.deep = IsDlgButtonChecked(window, CX_DS_DEEP) == BST_CHECKED;
            (void)manual; (void)hold;
            if (!home_direct_interaction_validate(&next, error, ARRAYSIZE(error))) {
                cx_ds_status(d, error);
                if (!next.manual || !next.answerKey[0] || !cx_options_shortcut_allowed(next.answerKey)) SetFocus(d->key);
                else if (next.count < 1 || next.count > CX_PRACTICE_MAX_MANUAL_COUNT) { SetFocus(d->count); SendMessageW(d->count, EM_SETSEL, 0, -1); }
                else SetFocus(d->panelKey);
                return 0;
            }
            *d->io = next;
            d->accepted = TRUE;
            DestroyWindow(window);
            return 0;
        }
        if ((id == CX_DS_MODE || id == CX_DS_PANEL) && code == CBN_SELCHANGE) {
            cx_ds_sync(d);
            return 0;
        }
    }
    if (message == WM_DESTROY) {
        /* Wake the modal loop without posting WM_QUIT into the owner's loop:
           cancelling this dialog must never close the home window. */
        PostThreadMessageW(GetCurrentThreadId(), CX_DS_THREAD_DONE, 0, 0);
        return 0;
    }
    return DefWindowProcW(window, message, wp, lp);
}

static HWND cx_ds_control(CX_DIRECT_DIALOG *d, const WCHAR *type, const WCHAR *text, DWORD style,
    int x, int y, int w, int h, int id, int role) {
    DWORD exStyle = lstrcmpiW(type, L"EDIT") == 0 ? WS_EX_CLIENTEDGE : 0;
    HWND item = CreateWindowExW(exStyle, type, text, style | WS_CHILD | WS_VISIBLE,
        cx_ds_px(d, x), cx_ds_px(d, y), cx_ds_px(d, w), cx_ds_px(d, h), d->window,
        (HMENU)(INT_PTR)id, home_instance, NULL);
    if (item) {
        SendMessageW(item, WM_SETFONT, (WPARAM)(id == CX_DS_TITLE ? d->heading : d->normal), TRUE);
        if (role) cx_ui_button(item, role);
    }
    return item;
}

static BOOL cx_ds_controls(CX_DIRECT_DIALOG *d) {
    d->heading = cx_ui_font(d->dpi, 21, TRUE);
    d->normal = cx_ui_font(d->dpi, 15, FALSE);
    if (!d->heading || !d->normal) return FALSE;
    d->mode = cx_ds_control(d, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
        150, 86, 190, 120, CX_DS_MODE, 0);
    d->key = cx_ds_control(d, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL,
        150, 122, 190, 28, CX_DS_KEY, 0);
    d->count = cx_ds_control(d, L"EDIT", L"", WS_TABSTOP | ES_NUMBER | ES_AUTOHSCROLL,
        150, 158, 90, 28, CX_DS_COUNT, 0);
    d->panel = cx_ds_control(d, L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | WS_VSCROLL,
        150, 194, 190, 120, CX_DS_PANEL, 0);
    d->panelKey = cx_ds_control(d, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL,
        150, 230, 190, 28, CX_DS_PANEL_KEY, 0);
    d->deep = cx_ds_control(d, L"BUTTON", L"深度思考", WS_TABSTOP | BS_AUTOCHECKBOX,
        150, 272, 190, 26, CX_DS_DEEP, 0);
    d->status = cx_ds_control(d, L"STATIC", L"", SS_NOPREFIX | SS_EDITCONTROL,
        24, 308, 640, 28, CX_DS_STATUS, 0);
    if (!d->mode || !d->key || !d->count || !d->panel || !d->panelKey || !d->deep || !d->status) return FALSE;
    if (cx_ui_edit) { cx_ui_edit(d->key, d->dpi); cx_ui_edit(d->count, d->dpi); cx_ui_edit(d->panelKey, d->dpi); }
    SendMessageW(d->count, EM_SETLIMITTEXT, 4, 0);
    return cx_ds_control(d, L"STATIC", L"直接启动 · 交互设置", SS_NOPREFIX, 24, 14, 640, 32, CX_DS_TITLE, 0)
        && cx_ds_control(d, L"STATIC", L"配置会注入本次直接启动的考试客户端，不修改已保存的答题与面板设置。",
            SS_NOPREFIX | SS_EDITCONTROL, 24, 48, 640, 24, CX_DS_DESC, 0)
        && cx_ds_control(d, L"STATIC", L"答题模式", SS_CENTERIMAGE, 24, 86, 118, 28, CX_DS_MODE_LABEL, 0)
        && cx_ds_control(d, L"STATIC", L"答题按键", SS_CENTERIMAGE, 24, 122, 118, 28, CX_DS_KEY_LABEL, 0)
        && cx_ds_control(d, L"STATIC", L"例如 F8 或 Ctrl+Shift+7", SS_CENTERIMAGE, 352, 122, 300, 28, CX_DS_KEY_HINT, 0)
        && cx_ds_control(d, L"STATIC", L"一次答几题", SS_CENTERIMAGE, 24, 158, 118, 28, CX_DS_COUNT_LABEL, 0)
        && cx_ds_control(d, L"STATIC", L"1 至 100", SS_CENTERIMAGE, 252, 158, 120, 28, CX_DS_COUNT_HINT, 0)
        && cx_ds_control(d, L"STATIC", L"面板显示", SS_CENTERIMAGE, 24, 194, 118, 28, CX_DS_PANEL_LABEL, 0)
        && cx_ds_control(d, L"STATIC", L"面板切换按键", SS_CENTERIMAGE, 24, 230, 118, 28, CX_DS_PANEL_KEY_LABEL, 0)
        && cx_ds_control(d, L"STATIC", L"短按切换，长按紧急隐藏，如 Ctrl+Shift+A", SS_CENTERIMAGE, 352, 230, 300, 28, CX_DS_PANEL_KEY_HINT, 0)
        && cx_ds_control(d, L"BUTTON", L"取消", WS_TABSTOP, 444, 352, 96, 36, IDCANCEL, CX_UI_QUIET)
        && cx_ds_control(d, L"BUTTON", L"保存设置", WS_TABSTOP, 550, 352, 114, 36, CX_DS_SAVE, CX_UI_PRIMARY);
}

static BOOL home_direct_settings_dialog(HWND owner, CX_PRACTICE_INTERACTION *io) {
    CX_DIRECT_DIALOG d;
    WNDCLASSW wc;
    MONITORINFO monitor;
    RECT anchor, frame;
    MSG message;
    HDC dc;
    int width, height, left, top, result = 1;
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    static const WCHAR *const modes[] = { L"自动答题", L"手动答题" };
    static const WCHAR *const panels[] = { L"一直显示", L"按键切换", L"一直不显示" };
    if (!IsWindow(owner) || !IsWindowEnabled(owner) || !GetWindowRect(owner, &anchor) || !io) return FALSE;
    ZeroMemory(&d, sizeof(d));
    ZeroMemory(&message, sizeof(message));
    d.io = io;
    dc = GetDC(owner);
    d.dpi = dc ? (UINT)GetDeviceCaps(dc, LOGPIXELSY) : 96;
    if (dc) ReleaseDC(owner, dc);
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor)) return FALSE;
    wc.lpfnWndProc = cx_ds_proc;
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = cx_ds_proc;
    wc.hInstance = home_instance;
    wc.hIcon = LoadIconW(home_instance, MAKEINTRESOURCEW(CX_RESOURCE_APP_ICON));
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    wc.lpszClassName = CX_DS_CLASS;
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return FALSE;
    frame.left = 0; frame.top = 0; frame.right = cx_ds_px(&d, 700); frame.bottom = cx_ds_px(&d, 408);
    AdjustWindowRect(&frame, style, FALSE);
    width = frame.right - frame.left; height = frame.bottom - frame.top;
    left = max(monitor.rcWork.left, min(monitor.rcWork.right - width, (anchor.left + anchor.right - width) / 2));
    top = max(monitor.rcWork.top, min(monitor.rcWork.bottom - height, (anchor.top + anchor.bottom - height) / 2));
    if (!CreateWindowExW(WS_EX_DLGMODALFRAME, wc.lpszClassName, L"直接启动 · 交互设置", style,
        left, top, width, height, owner, NULL, wc.hInstance, &d)) return FALSE;
    if (!cx_ds_controls(&d)) { DestroyWindow(d.window); goto cleanup; }
    SendMessageW(d.mode, CB_ADDSTRING, 0, (LPARAM)modes[0]);
    SendMessageW(d.mode, CB_ADDSTRING, 0, (LPARAM)modes[1]);
    SendMessageW(d.mode, CB_SETCURSEL, io->manual ? 1 : 0, 0);
    SendMessageW(d.panel, CB_ADDSTRING, 0, (LPARAM)panels[0]);
    SendMessageW(d.panel, CB_ADDSTRING, 0, (LPARAM)panels[1]);
    SendMessageW(d.panel, CB_ADDSTRING, 0, (LPARAM)panels[2]);
    SendMessageW(d.panel, CB_SETCURSEL, io->panelMode >= 0 && io->panelMode <= 2 ? io->panelMode : 0, 0);
    SetDlgItemTextW(d.window, CX_DS_KEY, io->answerKey);
    SetDlgItemTextW(d.window, CX_DS_PANEL_KEY, io->panelKey);
    {
        WCHAR count[16];
        wsprintfW(count, L"%d", io->count);
        SetDlgItemTextW(d.window, CX_DS_COUNT, count);
    }
    CheckDlgButton(d.window, CX_DS_DEEP, io->deep ? BST_CHECKED : BST_UNCHECKED);
    cx_ds_sync(&d);
    EnableWindow(owner, FALSE);
    ShowWindow(d.window, SW_SHOW);
    SetFocus(d.mode);
    while (d.window && (result = GetMessageW(&message, NULL, 0, 0)) > 0) {
        if (message.message == CX_DS_THREAD_DONE) break;
        if (d.window && IsDialogMessageW(d.window, &message)) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (IsWindow(owner)) { EnableWindow(owner, TRUE); SetForegroundWindow(owner); }
    if (result == 0) PostQuitMessage((int)message.wParam);
cleanup:
    if (d.heading) DeleteObject(d.heading);
    if (d.normal) DeleteObject(d.normal);
    return d.accepted;
}

#endif
