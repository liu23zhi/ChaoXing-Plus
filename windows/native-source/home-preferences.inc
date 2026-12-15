/* One set of real controls per dialog. Pages only change visibility and
   layout, so drafts survive tab changes without touching the host config. */
static const HOME_CELL settings_study[] = {
    HOME_BUTTON(SETTINGS_EXTENSION_ENABLED), HOME_BUTTON(SETTINGS_ENABLE_ANSWER),
    HOME_BUTTON(SETTINGS_AI_FALLBACK), HOME_BUTTON(SETTINGS_DEEP_THINKING),
    HOME_BUTTON(SETTINGS_EXAM_AUTO_SUBMIT), HOME_BUTTON(SETTINGS_LOCAL_CACHE)
};
static const HOME_CELL settings_search[] = {
    HOME_COMBO(SETTINGS_ASYNC_SEARCH, SETTINGS_SEARCH_LABEL, 84, 1),
    HOME_COMBO(SETTINGS_AI_FAILURE, SETTINGS_FAILURE_LABEL, 84, 1)
};
static const HOME_CELL settings_panel[] = {
    HOME_BUTTON(SETTINGS_PANEL_ENABLED), HOME_BUTTON(SETTINGS_PANEL_COLLAPSED),
    HOME_EDIT(SETTINGS_PANEL_TOP, SETTINGS_TOP_LABEL, 84, 1),
    HOME_EDIT(SETTINGS_PANEL_RIGHT, SETTINGS_RIGHT_LABEL, 84, 1),
    HOME_EDIT(SETTINGS_PANEL_WIDTH, SETTINGS_WIDTH_LABEL, 84, 1),
    HOME_COMBO(SETTINGS_PANEL_THEME, SETTINGS_THEME_LABEL, 84, 1)
};
static const HOME_CELL settings_client[] = {
    HOME_COMBO(SETTINGS_ANSWER_MODE, SETTINGS_MODE_LABEL, 98, 1),
    HOME_EDIT(SETTINGS_ANSWER_KEY, SETTINGS_SHORTCUT_LABEL, 98, 1),
    HOME_EDIT(SETTINGS_ANSWER_THREADS, SETTINGS_THREADS_LABEL, 98, 1),
    HOME_EDIT(SETTINGS_ANSWER_COUNTDOWN, SETTINGS_COUNTDOWN_LABEL, 98, 1),
    HOME_EDIT(SETTINGS_ANSWER_RETRY, SETTINGS_RETRY_LABEL, 98, 1),
    HOME_BUTTON(SETTINGS_ANSWER_DIALOG), HOME_BUTTON(SETTINGS_AUTO_SUBMIT), HOME_BUTTON(SETTINGS_LOG_ENABLED)
};

static void settings_set_status(SETTINGS_STATE *state, const WCHAR *text);
static void settings_layout(SETTINGS_STATE *state);

static void settings_hint(SETTINGS_STATE *state) {
    BOOL changed = state->invalid;
    if (state->invalidField) cx_ui_edit_error(state->invalidField, FALSE);
    state->invalidField = NULL;
    state->invalid = FALSE;
    SetWindowTextW(state->status, state->page == SETTINGS_TAB_STUDY
        ? L"开启深度思考可能增加等待时间和费用。"
        : state->page == SETTINGS_TAB_PANEL ? L"位置和宽度以像素为单位，面板宽度可设为 320 至 800。"
        : state->home->options->noDiskWrite ? L"当前运行模式不写入本地日志。"
        : L"快捷键可组合 Ctrl、Alt、Shift 或 Win，例如 Ctrl+Shift+S。");
    if (changed) settings_layout(state);
}

static void settings_layout(SETTINGS_STATE *state) {
    static const HOME_CELL tabs[] = {
        HOME_BUTTON(SETTINGS_TAB_STUDY), HOME_BUTTON(SETTINGS_TAB_PANEL), HOME_BUTTON(SETTINGS_TAB_CLIENT)
    };
    static const HOME_CELL browser[] = { HOME_COMBO(SETTINGS_BROWSER, SETTINGS_BROWSER_LABEL, 84, 1) };
    static const HOME_CELL actions[] = { HOME_BUTTON(SETTINGS_SAVE), HOME_BUTTON(SETTINGS_CANCEL) };
    HWND window = state->window; HOME_VIEW *view = &state->view;
    int width = home_view_width(window), margin = home_px(width < home_px(480) ? 14 : 24), y = margin;
    int actionWidth, columns;
    RECT client;
    if (!state->status || !state->page || IsIconic(window) || width <= 2 * margin || !GetClientRect(window, &client)) return;
    width -= 2 * margin;
    columns = width >= home_px(494) ? 2 : 1;
    y = home_view_text(window, view, SETTINGS_TITLE, margin, y, width, home_px(30)) + home_px(4);
    y = home_view_text(window, view, SETTINGS_SCOPE, margin, y, width, home_px(22)) + home_px(12);
    if (state->browser) y = home_view_grid(window, view, margin, y, width, 1, home_px(32), browser, ARRAYSIZE(browser));
    y = home_view_grid(window, view, margin, y, width, width >= home_px(225) ? 3 : 1, home_px(36), tabs, ARRAYSIZE(tabs));
    y += home_px(10);
    if (state->page == SETTINGS_TAB_STUDY) {
        int boxes = width >= home_px(462) ? 3 : width >= home_px(292) ? 2 : 1;
        y = home_view_grid(window, view, margin, y, width, boxes, home_px(32), settings_study, ARRAYSIZE(settings_study));
        y = home_view_grid(window, view, margin, y, width, columns, home_px(32), settings_search, ARRAYSIZE(settings_search));
    } else if (state->page == SETTINGS_TAB_PANEL) {
        y = home_view_grid(window, view, margin, y, width, columns, home_px(32), settings_panel, ARRAYSIZE(settings_panel));
    } else {
        y = home_view_grid(window, view, margin, y, width, columns, home_px(32), settings_client, ARRAYSIZE(settings_client));
    }
    if (state->invalidField) {
        RECT field = home_child_rect(window, state->invalidField);
        HWND child;
        int under = field.bottom + view->offset + home_px(3);
        int extra = home_view_text(window, view, SETTINGS_STATUS, margin, under, width, home_px(22)) - under + home_px(4);
        /* Keep the message beside the bad row even when the footer is offscreen. */
        for (child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
            RECT pos;
            if (!(GetWindowLongW(child, GWL_STYLE) & WS_VISIBLE) || child == state->status) continue;
            pos = home_child_rect(window, child);
            if (pos.top >= field.bottom)
                SetWindowPos(child, NULL, pos.left, pos.top + extra, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        y += extra;
    } else {
        y = home_view_text(window, view, SETTINGS_STATUS, margin, y + home_px(4), width, home_px(24)) + home_px(8);
    }
    actionWidth = min(width, home_px(232));
    y = max(y, client.bottom - margin - home_px(38));
    y = home_view_grid(window, view, margin + width - actionWidth, y, actionWidth, width < home_px(206) ? 1 : 2,
        home_px(38), actions, ARRAYSIZE(actions));
    view->height = y + margin - home_px(8);
    home_scroll_to(window, view, view->offset);
}

static void settings_show_cells(HWND window, const HOME_CELL *cells, DWORD count, BOOL active) {
    DWORD i;
    for (i = 0; i < count; ++i) {
        int show = active ? SW_SHOWNA : SW_HIDE;
        if (cells[i].label) ShowWindow(GetDlgItem(window, cells[i].label), show);
        ShowWindow(GetDlgItem(window, cells[i].control), show);
    }
}

static void settings_switch_page(SETTINGS_STATE *state, int page) {
    int tab;
    HWND window = state->window;
    if (page == state->page) return;
    state->page = page;
    settings_show_cells(window, settings_study, ARRAYSIZE(settings_study), page == SETTINGS_TAB_STUDY);
    settings_show_cells(window, settings_search, ARRAYSIZE(settings_search), page == SETTINGS_TAB_STUDY);
    settings_show_cells(window, settings_panel, ARRAYSIZE(settings_panel), page == SETTINGS_TAB_PANEL);
    settings_show_cells(window, settings_client, ARRAYSIZE(settings_client), page == SETTINGS_TAB_CLIENT);
    for (tab = SETTINGS_TAB_STUDY; tab <= SETTINGS_TAB_CLIENT; ++tab)
        cx_ui_button(GetDlgItem(window, tab), tab == page ? CX_UI_SELECTED : CX_UI_SECONDARY);
    settings_hint(state);
    state->view.offset = 0;
    settings_layout(state);
    InvalidateRect(window, NULL, TRUE);
}

static BOOL settings_error(SETTINGS_STATE *state, int page, HWND field, const WCHAR *text) {
    settings_switch_page(state, page);
    if (state->invalidField) cx_ui_edit_error(state->invalidField, FALSE);
    state->invalidField = field;
    cx_ui_edit_error(field, TRUE);
    settings_set_status(state, text);
    SetFocus(field);
    SendMessageW(field, EM_SETSEL, 0, -1);
    home_reveal_control(state->window, &state->view, field);
    return FALSE;
}

static HWND settings_check(HWND parent, int id, const WCHAR *label) {
    return home_control(0, L"BUTTON", label, WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 0, 0, 0, parent, id);
}

static HWND settings_combo(HWND parent, int id, int labelId, const WCHAR *label,
    const WCHAR *first, const WCHAR *second, const WCHAR *third) {
    HWND combo;
    if (!home_control(0, L"STATIC", label, WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, parent, labelId)) return NULL;
    combo = home_control(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, 0, 0, 0, 0, parent, id);
    if (!combo || SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)first) != 0 ||
        SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)second) != 1 ||
        (third && SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)third) != 2)) return NULL;
    SendMessageW(combo, CB_SETITEMHEIGHT, (WPARAM)-1, home_px(26));
    return combo;
}

static HWND settings_edit(HWND parent, int id, int labelId, const WCHAR *label, int limit) {
    HWND field;
    if (!home_control(0, L"STATIC", label, WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, parent, labelId)) return NULL;
    field = home_control(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 0, 0, parent, id);
    if (field) {
        /* Keep one excess character. A paste such as "10" into the thread
           field must fail validation, not silently become "1". */
        SendMessageW(field, EM_SETLIMITTEXT, limit + 1, 0);
        cx_ui_edit(field, home_dpi);
    }
    return field;
}

/* Native Tab order follows the rows on each page. A missing field must not
   silently replace an existing preference with an unchecked default. */
static BOOL settings_create_fields(SETTINGS_STATE *state) {
    HWND w = state->window;
    if (!state->persist) {
        state->browser = settings_combo(w, SETTINGS_BROWSER, SETTINGS_BROWSER_LABEL, L"浏览器",
            L"Microsoft Edge", L"Google Chrome", NULL);
        if (!state->browser) return FALSE;
        SendMessageW(state->browser, CB_SETCURSEL, !lstrcmpiW(state->browserKind, L"chrome") ? 1 : 0, 0);
    }
    if (!home_control(0, L"BUTTON", L"答题设置", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, w, SETTINGS_TAB_STUDY) ||
        !home_control(0, L"BUTTON", L"悬浮面板", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, w, SETTINGS_TAB_PANEL) ||
        !home_control(0, L"BUTTON", L"客户端", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, w, SETTINGS_TAB_CLIENT)) return FALSE;

    state->extensionEnabled = settings_check(w, SETTINGS_EXTENSION_ENABLED, L"启用浏览器扩展");
    state->enableAnswer = settings_check(w, SETTINGS_ENABLE_ANSWER, L"自动答题");
    state->aiFallback = settings_check(w, SETTINGS_AI_FALLBACK, L"AI 兜底搜题");
    state->deepThinking = settings_check(w, SETTINGS_DEEP_THINKING, L"深度思考");
    state->examAutoSubmit = settings_check(w, SETTINGS_EXAM_AUTO_SUBMIT, L"考试自动交卷");
    state->localCache = settings_check(w, SETTINGS_LOCAL_CACHE, L"本地题目缓存");
    state->asyncSearch = settings_combo(w, SETTINGS_ASYNC_SEARCH, SETTINGS_SEARCH_LABEL, L"搜题方式",
        L"异步搜题", L"同步搜题", NULL);
    state->aiFailure = settings_combo(w, SETTINGS_AI_FAILURE, SETTINGS_FAILURE_LABEL, L"AI 失败后",
        L"停留在当前页", L"跳过并继续", NULL);

    state->panelEnabled = settings_check(w, SETTINGS_PANEL_ENABLED, L"显示面板");
    state->panelCollapsed = settings_check(w, SETTINGS_PANEL_COLLAPSED, L"默认折叠");
    state->panelTop = settings_edit(w, SETTINGS_PANEL_TOP, SETTINGS_TOP_LABEL, L"距顶部", 5);
    state->panelRight = settings_edit(w, SETTINGS_PANEL_RIGHT, SETTINGS_RIGHT_LABEL, L"距右侧", 5);
    state->panelWidth = settings_edit(w, SETTINGS_PANEL_WIDTH, SETTINGS_WIDTH_LABEL, L"宽度", 3);
    state->panelTheme = settings_combo(w, SETTINGS_PANEL_THEME, SETTINGS_THEME_LABEL, L"主题",
        L"粉色", L"蓝色", L"绿色");

    state->answerMode = settings_combo(w, SETTINGS_ANSWER_MODE, SETTINGS_MODE_LABEL, L"答题方式",
        L"自动答题", L"快捷键答题", NULL);
    state->answerKey = settings_edit(w, SETTINGS_ANSWER_KEY, SETTINGS_SHORTCUT_LABEL, L"答题快捷键", CX_OPTIONS_SHORT_CAP - 1);
    state->answerThreads = settings_edit(w, SETTINGS_ANSWER_THREADS, SETTINGS_THREADS_LABEL, L"线程数", 1);
    state->answerCountdown = settings_edit(w, SETTINGS_ANSWER_COUNTDOWN, SETTINGS_COUNTDOWN_LABEL, L"倒计时 / 秒", 4);
    state->answerRetry = settings_edit(w, SETTINGS_ANSWER_RETRY, SETTINGS_RETRY_LABEL, L"重试次数", 2);
    state->answerDialog = settings_check(w, SETTINGS_ANSWER_DIALOG, L"显示答题弹窗");
    state->autoSubmit = settings_check(w, SETTINGS_AUTO_SUBMIT, L"自动提交");
    state->logEnabled = settings_check(w, SETTINGS_LOG_ENABLED, L"保存本地运行日志");

    return state->extensionEnabled && state->enableAnswer && state->aiFallback && state->deepThinking
        && state->examAutoSubmit && state->localCache && state->asyncSearch && state->aiFailure
        && state->panelEnabled && state->panelCollapsed && state->panelTop && state->panelRight
        && state->panelWidth && state->panelTheme && state->answerMode && state->answerKey
        && state->answerThreads && state->answerCountdown && state->answerRetry && state->answerDialog
        && state->autoSubmit && state->logEnabled;
}
