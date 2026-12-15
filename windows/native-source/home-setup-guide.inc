/* Ordinary Windows home only. The guide drives the existing reader, token
   editor and admission worker. Closing it never implies a user decision. */
#define HOME_GUIDE_CLASS L"CXPlusNativeGuide"
#define GUIDE_PROGRESS 1440
#define GUIDE_HEADING 1443
#define GUIDE_NOTE 1444
#define GUIDE_WIDTH 550
#define GUIDE_HEIGHT 324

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
    if (step == 1) {
        heading = signedHere ? L"本机已签署用户协议" : L"先阅读并签署用户协议";
        text = L"协议按本机设备 ID 签署，无需访问令牌。签署后会按协议自动回传必要的诊断日志，可随时在主页撤回同意。";
        note = signedHere ? L"你可以再次查看协议，或继续设置访问令牌。" : L"未签署前，访问令牌、答题设置和联网功能暂不可用。";
    } else if (step == 2) {
        heading = L"设置个人访问令牌";
        text = L"登录题库网站，进入「我的令牌」，复制个人访问令牌。点击下方按钮，粘贴令牌并保存。";
        note = ready ? L"令牌已验证，可以新建浏览器会话。" :
            home->config->apiKey[0] ? L"令牌尚未通过验证，请核对后重新保存。" : L"可以稍后设置。搜题和查询题库状态需要有效的访问令牌。";
    } else {
        heading = L"选择答题偏好";
        text = L"深度思考可能调用多轮 AI 和联网搜索，等待时间更长，费用也可能更高。";
        if (!home->guidePreferencesReady) home->guidePreferencesReady = home_guide_read_preferences(home);
        note = home->guidePreferencesReady ? L"点击「完成」后应用于本次运行中新建的会话。" : L"无法读取答题设置，请关闭向导后重试。";
    }
    SetDlgItemTextW(hwnd, GUIDE_HEADING, heading);
    SetDlgItemTextW(hwnd, HOME_GUIDE_TEXT, text);
    SetDlgItemTextW(hwnd, GUIDE_NOTE, busy ? (home->operation == HOME_AGREEMENT_REVIEW
        ? L"正在核对本机协议，请在协议窗口中完成操作。" : L"正在验证访问令牌和设备…")
        : notice && notice[0] ? notice : note);
    SetDlgItemTextW(hwnd, HOME_GUIDE_REVIEW, signedHere ? L"查看用户协议" : L"查看并签署用户协议");
    SetDlgItemTextW(hwnd, HOME_GUIDE_NEXT, step == 3 ? L"完成" : step == 2 && !ready ? L"稍后设置" : L"下一步");
    guide_action(hwnd, HOME_GUIDE_REVIEW, step == 1, !busy);
    guide_action(hwnd, HOME_GUIDE_SOURCE, step == 1, !busy && !home->devicePending);
    guide_action(hwnd, HOME_GUIDE_TOKEN, step == 2, !busy && signedHere && !home->devicePending);
    guide_action(hwnd, HOME_GUIDE_THINKING, step == 3, !busy && signedHere && home->guidePreferencesReady);
    guide_action(hwnd, HOME_GUIDE_CACHE, step == 3, !busy && signedHere && home->guidePreferencesReady);
    EnableWindow(GetDlgItem(hwnd, HOME_GUIDE_BACK), !busy && step > 1);
    EnableWindow(GetDlgItem(hwnd, HOME_GUIDE_NEXT), !busy && signedHere && (step < 3 || home->guidePreferencesReady));
    InvalidateRect(hwnd, NULL, TRUE);
}

static void home_guide_focus(HOME_STATE *home) {
    int id = home->guideStep == 1 ? HOME_GUIDE_REVIEW : home->guideStep == 2 ? HOME_GUIDE_TOKEN : HOME_GUIDE_THINKING;
    HWND control = GetDlgItem(home->guide, id);
    SetFocus(IsWindowEnabled(control) ? control : GetDlgItem(home->guide, IDCANCEL));
}

static void home_guide_after_work(HOME_STATE *home, BOOL success) {
    if (!home->guide || home->closing) return;
    home->guideStep = home_ordinary_ready(home) ? 3 : home_signed_here(home) ? 2 : 1;
    home_guide_render(home, success ? NULL : home->error);
    home_guide_focus(home);
}

static int guide_px(HOME_STATE *home, int value) { return MulDiv(value, home->guideDpi, 96); }

static LRESULT CALLBACK home_guide_proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    HOME_STATE *home = (HOME_STATE *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (message == WM_NCCREATE) {
        home = (HOME_STATE *)((CREATESTRUCTW *)lParam)->lpCreateParams;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)home);
    }
    if (!home) return DefWindowProcW(hwnd, message, wParam, lParam);
    if (message == WM_CTLCOLORSTATIC) {
        int id = GetDlgCtrlID((HWND)lParam);
        HDC dc = (HDC)wParam;
        SetBkMode(dc, TRANSPARENT);
        if (id >= GUIDE_PROGRESS && id < GUIDE_PROGRESS + 3)
            SetTextColor(dc, GetSysColor(id == GUIDE_PROGRESS + (int)home->guideStep - 1 ? COLOR_HIGHLIGHT : COLOR_GRAYTEXT));
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    }
    if (message == WM_PAINT) {
        PAINTSTRUCT paint; RECT line;
        HDC dc = BeginPaint(hwnd, &paint);
        DWORD i;
        for (i = 0; i < 3; ++i) {
            SetRect(&line, guide_px(home, 24 + 170 * i), guide_px(home, 45), guide_px(home, 186 + 170 * i), guide_px(home, 48));
            FillRect(dc, &line, GetSysColorBrush(i + 1 <= home->guideStep ? COLOR_HIGHLIGHT : COLOR_3DFACE));
        }
        EndPaint(hwnd, &paint);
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
        home->guidePreferencesReady = FALSE;
        if (!home->closing && IsWindow(home->window)) {
            EnableWindow(home->window, TRUE);
            SetActiveWindow(home->window);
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
        if (id == HOME_GUIDE_SOURCE || id == HOME_GUIDE_TOKEN) {
            if (id == HOME_GUIDE_TOKEN && !home_signed_here(home)) return 0;
            if (home_edit_source(home, TRUE) && home->guide && !home->worker) {
                if (home_ordinary_ready(home)) home->guideStep = 3;
                home_guide_render(home, NULL);
            }
            if (home->guide && !home->worker) home_guide_focus(home);
            return 0;
        }
        if (id == HOME_GUIDE_BACK && home->guideStep > 1) --home->guideStep;
        else if (id == HOME_GUIDE_NEXT && home_signed_here(home)) {
            if (home->guideStep == 3) {
                if (!home_guide_finish(home)) {
                    home_guide_render(home, L"无法保存答题偏好，请检查设置后重试。");
                    return 0;
                }
                DestroyWindow(hwnd);
                home_status(home, L"答题偏好已更新。");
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

static void home_guide_open(HOME_STATE *home) {
    WNDCLASSW cls = {0};
    MONITORINFO monitor; RECT anchor, frame = {0}, work;
    int width, height, x, y;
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
    home->guideDpi = min((int)home_dpi, min((work.right-work.left-width)*96/GUIDE_WIDTH, (work.bottom-work.top-height)*96/GUIDE_HEIGHT));
    if (!home->guideDpi || home->guideDpi > home_dpi) return;
    width += guide_px(home, GUIDE_WIDTH); height += guide_px(home, GUIDE_HEIGHT);
    x = max(work.left, min((anchor.left + anchor.right - width)/2, work.right-width));
    y = max(work.top, min((anchor.top + anchor.bottom - height)/2, work.bottom-height));
    home->guideStep = home_ordinary_ready(home) ? 3 : home_signed_here(home) ? 2 : 1;
    home->guide = CreateWindowExW(ex, HOME_GUIDE_CLASS, L"超星学习助手 · 设置向导", style,
        x, y, width, height, home->window, NULL, home_instance, home);
    if (!home->guide) return;
    home_set_icon(home->guide);
    home->guideFont = CreateFontW(-guide_px(home, 15), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    home->guideHeading = CreateFontW(-guide_px(home, 21), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
        OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    if (!home->guideFont || !home->guideHeading ||
        !guide_control(home, GUIDE_PROGRESS,   L"1   用户协议", SS_CENTER, 24, 15, 162, 24, FALSE) ||
        !guide_control(home, GUIDE_PROGRESS+1, L"2   访问令牌", SS_CENTER, 194, 15, 162, 24, FALSE) ||
        !guide_control(home, GUIDE_PROGRESS+2, L"3   答题偏好", SS_CENTER, 364, 15, 162, 24, FALSE) ||
        !guide_control(home, GUIDE_HEADING, L"", 0, 24, 68, 502, 34, FALSE) ||
        !guide_control(home, HOME_GUIDE_TEXT, L"", 0, 24, 110, 502, 52, FALSE) ||
        !guide_control(home, HOME_GUIDE_REVIEW, L"", BS_PUSHBUTTON, 24, 170, 200, 36, TRUE) ||
        !guide_control(home, HOME_GUIDE_SOURCE, L"服务地址", BS_PUSHBUTTON, 234, 170, 120, 36, TRUE) ||
        !guide_control(home, HOME_GUIDE_TOKEN, L"设置访问令牌", BS_PUSHBUTTON, 24, 170, 200, 36, TRUE) ||
        !guide_control(home, HOME_GUIDE_THINKING, L"开启深度思考", BS_AUTOCHECKBOX, 24, 170, 200, 36, TRUE) ||
        !guide_control(home, HOME_GUIDE_CACHE, L"启用本地题目缓存", BS_AUTOCHECKBOX, 234, 170, 240, 36, TRUE) ||
        !guide_control(home, GUIDE_NOTE, L"", 0, 24, 217, 502, 48, FALSE) ||
        !guide_control(home, IDCANCEL, L"关闭向导", 0, 24, 269, 108, 35, TRUE) ||
        !guide_control(home, HOME_GUIDE_BACK, L"上一步", 0, 296, 269, 108, 35, TRUE) ||
        !guide_control(home, HOME_GUIDE_NEXT, L"下一步", 0, 418, 269, 108, 35, TRUE)) {
        DestroyWindow(home->guide); return;
    }
    home_guide_render(home, NULL);
    EnableWindow(home->window, FALSE);
    ShowWindow(home->guide, SW_SHOW);
    UpdateWindow(home->guide);
    home_guide_focus(home);
}
