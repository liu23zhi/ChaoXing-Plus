/* Ordinary Windows home only. The guide drives the existing reader, token
   editor and admission worker. Closing it never implies a user decision. */
#define HOME_GUIDE_CLASS L"CXPlusNativeGuide"
#define GUIDE_PROGRESS 1440
#define GUIDE_HEADING 1443
#define GUIDE_NOTE 1444
#define GUIDE_WIDTH 560
#define GUIDE_MIN_WIDTH 350
#define GUIDE_HEIGHT 350

static BOOL home_guide_read_preferences(HOME_STATE *home) {
    char *json = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_OPTIONS_JSON_CAP);
    JT *tokens = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 8192 * sizeof(JT));
    DWORD size = 0;
    int deep, cache;
    BOOL ok = FALSE;
    if (!json || !tokens || !home_build_settings(home, home->config, json, CX_OPTIONS_JSON_CAP, &size, NULL, 0)
        || jparse(json, (int)size, tokens, 8192) < 1 || tokens[0].type != '{') goto done;
    deep = jkey(json, tokens, 0, "cx.new.study.deepThinking");
    cache = jkey(json, tokens, 0, "cx.new.study.enableLocalQuestionCache");
    CheckDlgButton(home->guide, HOME_GUIDE_THINKING, deep >= 0 && tokens[deep].type == 'p'
        && jeq(json, tokens, deep, "true") ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(home->guide, HOME_GUIDE_CACHE,
        cache < 0 || jeq(json, tokens, cache, "true") ? BST_CHECKED : BST_UNCHECKED);
    ok = TRUE;
done:
    if (tokens) HeapFree(GetProcessHeap(), 0, tokens);
    if (json) { SecureZeroMemory(json, CX_OPTIONS_JSON_CAP); HeapFree(GetProcessHeap(), 0, json); }
    return ok;
}

/* Only patch the user's two choices, preserving explicit startup options,
   the saved address, and the process-local token. */
static BOOL home_guide_finish(HOME_STATE *home) {
    char patch[160] = {0};
    BOOL first = TRUE, ok = FALSE;
    DWORD at = 0;
    CX_HOME_CONFIG *candidate;
    if (!home_signed_here(home) || !home->guidePreferencesReady || home->guideStep != 3) return FALSE;
    if (!home_json_append_char(patch, ARRAYSIZE(patch), &at, '{')
        || !settings_patch_bool(patch, ARRAYSIZE(patch), &at, &first, L"cx.new.study.deepThinking",
            IsDlgButtonChecked(home->guide, HOME_GUIDE_THINKING) == BST_CHECKED)
        || !settings_patch_bool(patch, ARRAYSIZE(patch), &at, &first, L"cx.new.study.enableLocalQuestionCache",
            IsDlgButtonChecked(home->guide, HOME_GUIDE_CACHE) == BST_CHECKED)
        || !home_json_append_char(patch, ARRAYSIZE(patch), &at, '}')) return FALSE;
    candidate = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*candidate));
    if (!candidate) return FALSE;
    settings_copy(candidate, home->config);
    if (settings_merge_patch(home, candidate, patch, at, NULL, 0) && home_signed_here(home)) {
        home_copy(home->config->settingsJson, CX_HOME_SETTINGS_CAP, candidate->settingsJson);
        ok = TRUE;
    }
    cx_home_config_clear(candidate);
    HeapFree(GetProcessHeap(), 0, candidate);
    return ok;
}

static void guide_action(HWND hwnd, int id, BOOL show, BOOL enabled) {
    HWND child = GetDlgItem(hwnd, id);
    EnableWindow(child, show && enabled);
    ShowWindow(child, show ? SW_SHOWNA : SW_HIDE);
}

static int guide_px(HOME_STATE *home, int value) { return MulDiv(value, home->guideDpi, 96); }

static void home_guide_clear_token(HWND hwnd) {
    HWND edit = GetDlgItem(hwnd, HOME_GUIDE_INPUT);
    if (!edit) return;
    if (GetWindowTextLengthW(edit)) SetWindowTextW(edit, L"");
    SendMessageW(edit, EM_EMPTYUNDOBUFFER, 0, 0);
    cx_ui_edit_error(edit, FALSE);
}

static void home_guide_token_actions(HOME_STATE *home) {
    HWND hwnd = home->guide;
    BOOL available = home->guideStep == 2 && !home->worker && home_signed_here(home);
    BOOL filled = GetWindowTextLengthW(GetDlgItem(hwnd, HOME_GUIDE_INPUT)) > 0;
    EnableWindow(GetDlgItem(hwnd, HOME_GUIDE_TOKEN), available && !home->devicePending &&
        (filled || (home->config->apiKey[0] && !home_ordinary_ready(home))));
    EnableWindow(GetDlgItem(hwnd, HOME_GUIDE_WEBSITE), available && !filled);
    if (home->guideStep == 2)
        EnableWindow(GetDlgItem(hwnd, HOME_GUIDE_NEXT), available && !filled);
}

static void home_guide_render(HOME_STATE *home, const WCHAR *notice) {
    HWND hwnd = home->guide;
    BOOL signedHere, ready, busy;
    DWORD step;
    const WCHAR *heading, *text, *note;
    if (!hwnd || home->closing) return;
    busy = home->worker != NULL;
    signedHere = home_signed_here(home);
    ready = signedHere && home_ordinary_ready(home);
    if (!signedHere) {
        home->guideStep = 1;
        home->guidePreferencesReady = FALSE;
    }
    step = home->guideStep;
    if (step != 2) home_guide_clear_token(hwnd);
    if (step == 1) {
        heading = signedHere ? L"本机已签署用户协议"
            : home->agreementNeedsCheck ? L"核对本机用户协议" : L"先阅读并签署用户协议";
        text = L"协议按本机设备 ID 签署，无需访问令牌。签署后会按协议自动回传必要的诊断日志，你可以随时在主页撤回同意。";
        note = signedHere ? L"可再次查看协议，或继续设置访问令牌。"
            : home->agreementNeedsCheck ? L"本机记录尚未确认，点击「查看用户协议」联网核对签收状态。"
            : L"未签署前，访问令牌、答题设置和联网功能暂不可用。";
    } else if (step == 2) {
        heading = L"设置访问令牌";
        text = L"从题库网站的「我的令牌」复制个人访问令牌，粘贴到下方。";
        note = ready ? L"已验证。留空则继续使用原令牌。如需更新，请输入新令牌。"
            : home->admitNetworkError ? L"网络错误，正在后台重试。也可点击「验证并继续」立即重试。"
            : home->config->apiKey[0] ? L"令牌还未通过验证。可重试或输入新令牌。"
            : L"可以稍后设置。搜题和查询题库状态需要有效的访问令牌。";
    } else {
        heading = L"选择答题偏好";
        text = L"开启深度思考可能会调用多轮 AI 和联网搜索，增加等待时间和费用。";
        if (!home->guidePreferencesReady) home->guidePreferencesReady = home_guide_read_preferences(home);
        note = !home->guidePreferencesReady ? L"无法读取答题偏好，请关闭向导后重试。"
            : !home->config->apiKey[0] ? L"未配置访问令牌：可正常使用，答题功能已停用。"
            : ready ? L"完成后，偏好将应用于本次运行中新建的会话。"
            : L"可先保存偏好。新建会话前，请在「服务与令牌」中完成验证。";
    }
    home->guideError = !busy && notice && notice[0];
    {
        RECT client;
        GetClientRect(hwnd, &client);
        SetWindowPos(GetDlgItem(hwnd, GUIDE_HEADING), NULL, 0, 0, client.right - guide_px(home, step == 2 ? 154 : 48),
            guide_px(home, 33), SWP_NOZORDER | SWP_NOMOVE | SWP_NOACTIVATE);
    }
    SetDlgItemTextW(hwnd, GUIDE_HEADING, heading);
    SetDlgItemTextW(hwnd, HOME_GUIDE_TEXT, text);
    SetDlgItemTextW(hwnd, GUIDE_NOTE, busy ? (home->operation == HOME_AGREEMENT_REVIEW
        ? L"正在核对本机协议，请在协议窗口中完成操作。" : L"正在验证访问令牌和设备…")
        : home->guideError ? notice : note);
    SetDlgItemTextW(hwnd, HOME_GUIDE_REVIEW, signedHere || home->agreementNeedsCheck ? L"查看用户协议" : L"查看并签署用户协议");
    SetDlgItemTextW(hwnd, HOME_GUIDE_NEXT, step == 3 ? L"完成" : step == 2 && !ready ? L"稍后设置" : L"下一步");
    cx_ui_button(GetDlgItem(hwnd, HOME_GUIDE_REVIEW), signedHere ? CX_UI_SECONDARY : CX_UI_PRIMARY);
    cx_ui_button(GetDlgItem(hwnd, HOME_GUIDE_NEXT), step == 2 && !ready ? CX_UI_SECONDARY : CX_UI_PRIMARY);
    guide_action(hwnd, HOME_GUIDE_REVIEW, step == 1, !busy);
    guide_action(hwnd, HOME_GUIDE_INPUT, step == 2, !busy && signedHere);
    guide_action(hwnd, HOME_GUIDE_TOKEN, step == 2, !busy && signedHere && !home->devicePending);
    guide_action(hwnd, HOME_GUIDE_WEBSITE, step == 2, !busy && signedHere);
    guide_action(hwnd, HOME_GUIDE_THINKING, step == 3, !busy && signedHere && home->guidePreferencesReady);
    guide_action(hwnd, HOME_GUIDE_CACHE, step == 3, !busy && signedHere && home->guidePreferencesReady);
    guide_action(hwnd, HOME_GUIDE_BACK, step > 1, !busy);
    guide_action(hwnd, HOME_GUIDE_NEXT, step > 1 || signedHere, !busy && signedHere && (step < 3 || home->guidePreferencesReady));
    if (step == 2) {
        cx_ui_edit_error(GetDlgItem(hwnd, HOME_GUIDE_INPUT), home->guideError);
        home_guide_token_actions(home);
    }
    InvalidateRect(hwnd, NULL, TRUE);
}

static void home_guide_focus(HOME_STATE *home) {
    int id = home->guideStep == 1 ? HOME_GUIDE_REVIEW : home->guideStep == 2 ? HOME_GUIDE_INPUT : HOME_GUIDE_THINKING;
    HWND control = GetDlgItem(home->guide, id);
    SetFocus(IsWindowEnabled(control) ? control : GetDlgItem(home->guide, IDCANCEL));
}

static void home_guide_after_work(HOME_STATE *home, BOOL success) {
    if (!home->guide || home->closing) return;
    home->guideStep = home_ordinary_ready(home) ? 3 : home_signed_here(home) ? 2 : 1;
    home_guide_render(home, success ? NULL : home->error);
    home_guide_focus(home);
}

static void home_guide_verify(HOME_STATE *home) {
    HWND edit = GetDlgItem(home->guide, HOME_GUIDE_INPUT);
    int n = GetWindowTextLengthW(edit);
    WCHAR error[256] = {0};
    CX_HOME_CONFIG *candidate;
    WCHAR *token;
    BOOL ok = FALSE;
    if (home->guideStep != 2 || !home_signed_here(home) || home->devicePending || home->worker ||
        (!n && (!home->config->apiKey[0] || home_ordinary_ready(home)))) return;
    if (n >= CX_HOME_API_KEY_CAP) {
        home_guide_render(home, L"访问令牌过长，请检查复制的内容。");
        SetFocus(edit);
        return;
    }
    candidate = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*candidate));
    token = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_HOME_API_KEY_CAP * sizeof(WCHAR));
    if (candidate && token && (!n || GetWindowTextW(edit, token, CX_HOME_API_KEY_CAP) == n)) {
        settings_copy(candidate, home->config);
        if (cx_ordinary_source_apply(candidate, home->config->adapterBaseUrl, n ? token : NULL, error, ARRAYSIZE(error))) {
            if (ha_memory_only(home)) home_copy(error, ARRAYSIZE(error), L"本次运行无法登记设备，请在普通模式下验证令牌。");
            else {
                home_guide_clear_token(home->guide);
                ok = home_apply_source(home, candidate, FALSE);
            }
        }
    }
    if (token) {
        SecureZeroMemory(token, CX_HOME_API_KEY_CAP * sizeof(WCHAR));
        HeapFree(GetProcessHeap(), 0, token);
    }
    if (candidate) {
        cx_home_config_clear(candidate);
        HeapFree(GetProcessHeap(), 0, candidate);
    }
    if (!home->guide || home->worker) return;
    if (ok && home_ordinary_ready(home)) {
        home_guide_after_work(home, TRUE);
    } else {
        home_guide_render(home, error[0] ? error : L"暂时无法验证，请重试。");
        SetFocus(edit);
        SendMessageW(edit, EM_SETSEL, 0, -1);
    }
}

static void home_guide_paint(HOME_STATE *home, HWND hwnd) {
    PAINTSTRUCT paint;
    HDC dc = BeginPaint(hwnd, &paint);
    RECT bounds, step;
    int i, gap = guide_px(home, 8), margin = guide_px(home, 24);
    BOOL contrast = cx_ui_contrast();
    GetClientRect(hwnd, &bounds);
    for (i = 0; i < 3; ++i) {
        if (!GetWindowRect(GetDlgItem(hwnd, GUIDE_PROGRESS + i), &step)) continue;
        MapWindowPoints(NULL, hwnd, (POINT *)&step, 2);
        step.top = guide_px(home, 53); step.bottom = guide_px(home, 56);
        cx_ui_fill(dc, &step, i < (int)home->guideStep
            ? (contrast ? GetSysColor(COLOR_HIGHLIGHT) : CX_UI_ACCENT)
            : (contrast ? GetSysColor(COLOR_GRAYTEXT) : CX_UI_LINE));
    }
    SetRect(&step, margin, bounds.bottom - guide_px(home, 79),
        bounds.right - margin, bounds.bottom - guide_px(home, 79) + max(1, gap / 8));
    cx_ui_fill(dc, &step, contrast ? GetSysColor(COLOR_GRAYTEXT) : CX_UI_LINE);
    EndPaint(hwnd, &paint);
}

static LRESULT CALLBACK home_guide_proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    HOME_STATE *home = (HOME_STATE *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (message == WM_NCCREATE) {
        home = (HOME_STATE *)((CREATESTRUCTW *)lParam)->lpCreateParams;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)home);
    }
    if (!home) return DefWindowProcW(hwnd, message, wParam, lParam);
    if (message == WM_CTLCOLORSTATIC || message == WM_CTLCOLORBTN) {
        int id = GetDlgCtrlID((HWND)lParam);
        COLORREF color = CX_UI_TEXT;
        if (id >= GUIDE_PROGRESS && id < GUIDE_PROGRESS + 3)
            color = id == GUIDE_PROGRESS + (int)home->guideStep - 1 ? CX_UI_ACCENT : CX_UI_MUTED;
        else if (id == GUIDE_NOTE) color = home->guideError ? CX_UI_ERROR : CX_UI_MUTED;
        return (LRESULT)cx_ui_static((HDC)wParam, color);
    }
    if (message == WM_PAINT) { home_guide_paint(home, hwnd); return 0; }
    if (message == WM_COMMAND && LOWORD(wParam) == HOME_GUIDE_INPUT && HIWORD(wParam) == EN_CHANGE
        && home->guideStep == 2 && home->guide == hwnd) {
        if (home->guideError) home_guide_render(home, NULL);
        else home_guide_token_actions(home);
        return 0;
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wParam) == IDCANCEL)) {
        if (home->editingSource) return 0;
        if (home->worker) InterlockedExchange(&home->agreementCancelled, 1);
        DestroyWindow(hwnd);
        return 0;
    }
    if (message == WM_DESTROY) {
        home->guide = NULL;
        home_guide_clear_token(hwnd);
        home->guidePreferencesReady = FALSE;
        if (!home->closing && IsWindow(home->window)) {
            EnableWindow(home->window, TRUE);
            SetActiveWindow(home->window);
            home_restore_focus(home, home->guideReturn);
            home->guideReturn = NULL;
        }
    }
    if (message == WM_NCDESTROY) {
        if (home->guideFont) DeleteObject(home->guideFont);
        if (home->guideHeading) DeleteObject(home->guideHeading);
        home->guideFont = home->guideHeading = NULL;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
    }
    if (message == WM_COMMAND && HIWORD(wParam) == BN_CLICKED) {
        int id = LOWORD(wParam);
        HWND source = GetDlgItem(hwnd, id);
        if (home->worker || home->editingSource || home->closing || home->guide != hwnd ||
            !source || (HWND)lParam != source || !IsWindowEnabled(source) || !(GetWindowLongW(source, GWL_STYLE) & WS_VISIBLE))
            return 0;
        if (id == HOME_GUIDE_REVIEW && home->guideStep == 1) {
            home_begin(home, HOME_AGREEMENT_REVIEW, NULL, home->config);
            return 0;
        }
        if (id == HOME_GUIDE_TOKEN) {
            home_guide_verify(home);
            return 0;
        }
        if (id == HOME_GUIDE_WEBSITE && home->guideStep == 2 && home_signed_here(home)) {
            WCHAR url[CX_HOME_ADAPTER_URL_CAP];
            if (GetWindowTextLengthW(GetDlgItem(hwnd, HOME_GUIDE_INPUT))) return 0;
            if (!cx_ordinary_home_page(home->config->adapterBaseUrl, url, ARRAYSIZE(url)))
                home_guide_render(home, L"请先保存有效的服务地址。");
            else if (!cx_ordinary_open_website(hwnd, url)) {
                WCHAR failure[128];
                cx_website_failure(failure, GetLastError());
                home_guide_render(home, failure);
            } else if (home->guideError) home_guide_render(home, NULL);
            return 0;
        }
        if (id == HOME_GUIDE_BACK && home->guideStep > 1) --home->guideStep;
        else if (id == HOME_GUIDE_NEXT && home_signed_here(home)) {
            if (home->guideStep == 3) {
                if (!home_guide_finish(home)) {
                    home_guide_render(home, L"无法保存答题偏好，请检查设置后重试。");
                    return 0;
                }
                home->guideReturn = GetDlgItem(home->window, home_session_ready(home) ? HOME_EDGE : HOME_ACCOUNT);
                /* Finish wrapping the status before WM_DESTROY scrolls to the next action. */
                home_status(home, L"答题偏好已保存，将用于本次运行中新建的会话。");
                DestroyWindow(hwnd);
                return 0;
            }
            ++home->guideStep;
        } else return 0;
        home_guide_render(home, NULL);
        home_guide_focus(home);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

static BOOL guide_control(HOME_STATE *home, int id, const WCHAR *label, DWORD style,
    int x, int y, int width, int height, BOOL button) {
    HWND child = CreateWindowExW(0, button ? L"BUTTON" : L"STATIC", label, WS_CHILD | WS_VISIBLE |
        (button ? WS_TABSTOP : SS_NOPREFIX | SS_EDITCONTROL) | style, guide_px(home, x), guide_px(home, y),
        guide_px(home, width), guide_px(home, height), home->guide, (HMENU)(INT_PTR)id, home_instance, NULL);
    if (!child) return FALSE;
    SendMessageW(child, WM_SETFONT, (WPARAM)(id == GUIDE_HEADING ? home->guideHeading : home->guideFont), FALSE);
    return TRUE;
}

/* The guide is a first-signature prompt. A missing business token alone is
   not a reason to interrupt startup. Unknown decisions require a manual check. */
static BOOL home_guide_on_start(HOME_STATE *home) {
    return home->ordinaryLayout && !home->options->quiet && !home->options->silentScenario &&
        !home->agreementNeedsCheck && !home_signed_here(home) && !home_agreement_subject(home)->epoch[0];
}

static void home_guide_open(HOME_STATE *home) {
    WNDCLASSW cls = {0};
    MONITORINFO monitor; RECT anchor, frame = {0}, work;
    int width, height, x, y, logicalWidth, content, tabWidth;
    HWND input;
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    const DWORD ex = WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT;
    if (!home->ordinaryLayout || home->examPage || home->guide || home->worker || home->editingSource ||
        home->closing || cx_script_lease_active()) return;
    if (home_open_sessions(home)) {
        home_status(home, L"请先关闭普通会话，再打开设置向导。");
        return;
    }
    cls.lpfnWndProc = home_guide_proc; cls.hInstance = home_instance; cls.hIcon = home_icon();
    cls.hCursor = LoadCursorW(NULL, IDC_ARROW); cls.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    cls.lpszClassName = HOME_GUIDE_CLASS;
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
    monitor.cbSize = sizeof(monitor);
    if (!GetWindowRect(home->window, &anchor) || !AdjustWindowRectEx(&frame, style, FALSE, ex)
        || !GetMonitorInfoW(MonitorFromWindow(home->window, MONITOR_DEFAULTTONEAREST), &monitor)) return;
    work = monitor.rcWork;
    width = frame.right - frame.left; height = frame.bottom - frame.top;
    if (work.right-work.left <= width || work.bottom-work.top <= height) return;
    home->guideDpi = min((int)home_dpi, min((work.right-work.left-width)*96/GUIDE_MIN_WIDTH, (work.bottom-work.top-height)*96/GUIDE_HEIGHT));
    if (!home->guideDpi || home->guideDpi > home_dpi) return;
    logicalWidth = min(GUIDE_WIDTH, (work.right-work.left-width)*96 / (int)home->guideDpi);
    content = logicalWidth - 48;
    tabWidth = (content - 16) / 3;
    width += guide_px(home, logicalWidth); height += guide_px(home, GUIDE_HEIGHT);
    x = max(work.left, min((anchor.left + anchor.right - width)/2, work.right-width));
    y = max(work.top, min((anchor.top + anchor.bottom - height)/2, work.bottom-height));
    home->guideStep = home_ordinary_ready(home) ? 3 : home_signed_here(home) ? 2 : 1;
    home->guide = CreateWindowExW(ex, HOME_GUIDE_CLASS, L"超星学习助手 · 设置向导", style,
        x, y, width, height, home->window, NULL, home_instance, home);
    if (!home->guide) return;
    home_set_icon(home->guide);
    home->guideReturn = GetDlgItem(home->window, HOME_GUIDE);
    home->guideFont = cx_ui_font(home->guideDpi, 15, FALSE);
    home->guideHeading = cx_ui_font(home->guideDpi, 22, TRUE);
    if (!home->guideFont || !home->guideHeading ||
        !guide_control(home, GUIDE_PROGRESS, L"1  用户协议", SS_CENTER, 24, 21, tabWidth, 25, FALSE) ||
        !guide_control(home, GUIDE_PROGRESS+1, L"2  访问令牌", SS_CENTER, 32 + tabWidth, 21, tabWidth, 25, FALSE) ||
        !guide_control(home, GUIDE_PROGRESS+2, L"3  答题偏好", SS_CENTER, 40 + tabWidth * 2, 21, content - 16 - tabWidth * 2, 25, FALSE) ||
        !guide_control(home, GUIDE_HEADING, L"", 0, 24, 76, content, 33, FALSE) ||
        !guide_control(home, HOME_GUIDE_TEXT, L"", 0, 24, 118, content, 64, FALSE) ||
        !guide_control(home, HOME_GUIDE_REVIEW, L"", BS_PUSHBUTTON, 24, 179, 202, 38, TRUE) ||
        !guide_control(home, HOME_GUIDE_WEBSITE, L"跳转到网站", BS_PUSHBUTTON, logicalWidth-122, 74, 98, 36, TRUE)) {
        DestroyWindow(home->guide); return;
    }
    /* A masked draft is never initialized with an existing token. */
    input = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_TABSTOP | ES_PASSWORD | ES_AUTOHSCROLL,
        guide_px(home, 24), guide_px(home, 174), guide_px(home, content - 130), guide_px(home, 40),
        home->guide, (HMENU)(INT_PTR)HOME_GUIDE_INPUT, home_instance, NULL);
    if (!input) { DestroyWindow(home->guide); return; }
    SendMessageW(input, WM_SETFONT, (WPARAM)home->guideFont, FALSE);
    SendMessageW(input, EM_SETLIMITTEXT, CX_HOME_API_KEY_CAP, 0);
    cx_ui_edit(input, home->guideDpi);
    if (!guide_control(home, HOME_GUIDE_TOKEN, L"验证并继续", BS_PUSHBUTTON, logicalWidth-144, 174, 120, 40, TRUE) ||
        !guide_control(home, HOME_GUIDE_THINKING, L"开启深度思考", BS_AUTOCHECKBOX, 24, 177, content/2-5, 34, TRUE) ||
        !guide_control(home, HOME_GUIDE_CACHE, L"本地题目缓存", BS_AUTOCHECKBOX, 24 + content/2 + 5, 177, content/2-5, 34, TRUE) ||
        !guide_control(home, GUIDE_NOTE, L"", 0, 24, 224, content, 44, FALSE) ||
        !guide_control(home, HOME_GUIDE_BACK, L"上一步", 0, logicalWidth - 217, 289, 88, 38, TRUE) ||
        !guide_control(home, HOME_GUIDE_NEXT, L"下一步", 0, logicalWidth - 119, 289, 95, 38, TRUE) ||
        !guide_control(home, IDCANCEL, L"关闭向导", 0, 24, 289, 92, 38, TRUE)) {
        DestroyWindow(home->guide); return;
    }
    cx_ui_button(GetDlgItem(home->guide, HOME_GUIDE_TOKEN), CX_UI_PRIMARY);
    cx_ui_button(GetDlgItem(home->guide, HOME_GUIDE_WEBSITE), CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(home->guide, HOME_GUIDE_BACK), CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(home->guide, IDCANCEL), CX_UI_QUIET);
    home_guide_render(home, NULL);
    EnableWindow(home->window, FALSE);
    ShowWindow(home->guide, SW_SHOW);
    UpdateWindow(home->guide);
    home_guide_focus(home);
}
