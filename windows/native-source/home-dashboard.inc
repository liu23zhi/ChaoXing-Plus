/* Ordinary home. Status and the highlighted action come from the same
   enablement decision as the command buttons, never from a cached token. */
static int home_open_sessions(const HOME_STATE *state);

static BOOL home_over_capacity(const HOME_STATE *state) {
    return state->ordinaryLayout && state->quota.known && state->quota.limit > 0
        && (state->quota.largeUsed[0] || state->quota.used > state->quota.limit)
        && home_open_sessions(state) > 1;
}

typedef struct HOME_RUNTIME_ROW {
    const WCHAR *name, *value;
    COLORREF color;
} HOME_RUNTIME_ROW;

/* Presentation only. Reading the summary must never probe the server,
   reveal the endpoint or credential, or turn a disk receipt into a grant. */
static void home_runtime_rows(HOME_STATE *state, HOME_RUNTIME_ROW rows[4]) {
    BOOL held = home_agreement_withdrawal_held(state);
    BOOL expired = home_notice_changed(state);
    BOOL signedHere = home_signed_here(state);
    BOOL ready = home_ordinary_ready(state);
    BOOL failed = state->deviceQuotaFailed || state->deviceReportFailed;
    rows[0].name = L"用户协议";
    rows[0].value = held ? (home_agreement_subject(state)->epoch[0] ? L"本机已停用" : L"已撤回")
        : expired ? L"需重新签署" : signedHere ? (state->localSignature ? L"本机已签" : L"已签署")
        : state->agreementNeedsCheck ? L"待核实" : L"待签署";
    rows[0].color = signedHere ? CX_UI_SUCCESS : CX_UI_ACCENT;
    rows[1].name = L"题库服务";
    rows[1].value = !signedHere ? L"未连接" : !state->config->apiKey[0] ? L"未设令牌（答题停用）"
        : ready ? (failed ? L"同步异常" : L"已验证") : state->admitNetworkError ? L"网络错误" : L"待验证";
    rows[1].color = ready ? (failed ? CX_UI_ERROR : CX_UI_SUCCESS)
        : state->admitNetworkError ? CX_UI_ERROR : CX_UI_MUTED;
    rows[2].name = L"最近心跳";
    rows[2].value = !ready ? L"未启动" : state->deviceReportFailed ? L"上报失败"
        : state->heartbeatReceipt[0] ? state->heartbeatReceipt : L"等待上报";
    rows[2].color = ready && state->deviceReportFailed ? CX_UI_ERROR : CX_UI_TEXT;
    rows[3].name = L"本地缓存";
    rows[3].value = !ready ? L"未解锁" : state->options->noDiskWrite || state->options->executionModeMemory
        ? L"不写入磁盘" : IsWindowEnabled(GetDlgItem(state->window, HOME_CACHE)) ? L"可查看"
        : !state->worker && !state->cachePreference ? L"未开启" : L"暂不可用";
    rows[3].color = CX_UI_TEXT;
}

static void home_refresh_runtime(HOME_STATE *state) {
    HOME_RUNTIME_ROW rows[4];
    WCHAR current[160], caption[160] = {0};
    HWND control = GetDlgItem(state->window, HOME_RUNTIME);
    DWORD i;
    if (!control || state->examPage) return;
    home_runtime_rows(state, rows);
    /* Keep the complete plain text for the system accessibility API. */
    for (i = 0; i < ARRAYSIZE(rows); ++i) {
        if (i) home_append(caption, ARRAYSIZE(caption), L"\r\n");
        home_append(caption, ARRAYSIZE(caption), rows[i].name);
        home_append(caption, ARRAYSIZE(caption), L"：");
        home_append(caption, ARRAYSIZE(caption), rows[i].value);
    }
    if (!GetWindowTextW(control, current, ARRAYSIZE(current)) || lstrcmpW(current, caption)) {
        SetWindowTextW(control, caption);
        InvalidateRect(control, NULL, FALSE);
    }
}

static void home_runtime_card(HOME_STATE *state, HDC dc, const RECT *rect, BOOL contrast) {
    HOME_RUNTIME_ROW rows[4];
    int width = rect->right, cols = width >= home_px(384) ? 2 : 1;
    int n = ARRAYSIZE(rows) / cols, pad = home_px(8), i;
    COLORREF text = GetSysColor(COLOR_WINDOWTEXT);
    COLORREF border = contrast ? text : CX_UI_LINE;
    home_runtime_rows(state, rows);
    cx_ui_round(dc, rect, GetSysColor(COLOR_WINDOW), border, home_px(12));
    for (i = 0; i < (int)ARRAYSIZE(rows); ++i) {
        int r = i / cols, c = i % cols;
        int top = pad + (rect->bottom - 2 * pad) * r / n;
        int bottom = pad + (rect->bottom - 2 * pad) * (r + 1) / n;
        RECT cell;
        SetRect(&cell, width * c / cols + home_px(14), top, width * (c + 1) / cols - home_px(14), bottom);
        if (r && !contrast) {
            RECT divider = {cell.left, cell.top, cell.right, cell.top + max(1, home_px(1))};
            cx_ui_fill(dc, &divider, RGB(233, 239, 242));
        }
        SetTextColor(dc, contrast ? text : CX_UI_MUTED);
        DrawTextW(dc, rows[i].name, -1, &cell, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        cell.left += home_px(59);
        SetTextColor(dc, contrast ? text : rows[i].color);
        DrawTextW(dc, rows[i].value, -1, &cell, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    }
}

/* A small terminal mark is drawn locally at the current DPI. */
static void home_brand(HDC dc, const RECT *rect, BOOL contrast) {
    COLORREF ink = contrast ? GetSysColor(COLOR_WINDOWTEXT) : CX_UI_ACCENT;
    COLORREF paper = contrast ? GetSysColor(COLOR_WINDOW) : RGB(249, 229, 239);
    RECT inner = *rect;
    HPEN pen = CreatePen(PS_SOLID, max(1, home_px(2)), ink);
    HGDIOBJ old;
    cx_ui_round(dc, rect, paper, paper, home_px(10));
    InflateRect(&inner, -home_px(8), -home_px(9));
    cx_ui_round(dc, &inner, paper, ink, home_px(3));
    if (!pen) return;
    old = SelectObject(dc, pen);
    MoveToEx(dc, home_px(13), home_px(14), NULL);
    LineTo(dc, home_px(17), home_px(18));
    LineTo(dc, home_px(13), home_px(22));
    MoveToEx(dc, home_px(18), home_px(22), NULL);
    LineTo(dc, home_px(24), home_px(22));
    SelectObject(dc, old);
    DeleteObject(pen);
}

static void home_stage(HOME_STATE *state, BOOL enabled, BOOL signedHere, BOOL ready) {
    HWND window = state->window;
    const WCHAR *label;
    BOOL over = enabled && ready && home_over_capacity(state);
    if (!state->ordinaryLayout || state->examPage || !GetDlgItem(window, HOME_PHASE)) return;
    label = !enabled ? L"处理中" : home_agreement_withdrawal_held(state)
        ? (home_agreement_subject(state)->epoch[0] ? L"本机已停用" : L"已撤回")
        : !signedHere ? (state->agreementNeedsCheck && !home_notice_changed(state) ? L"待核实" : L"待签署")
        : over ? L"名额超限" : ready && (state->deviceQuotaFailed || state->deviceReportFailed) ? L"同步异常"
        : !state->config->apiKey[0] ? L"未设令牌" : ready ? L"已就绪"
        : state->admitNetworkError ? L"网络错误" : L"待验证";
    SetDlgItemTextW(window, HOME_PHASE, label);
    InvalidateRect(GetDlgItem(window, HOME_PHASE), NULL, FALSE);
    cx_ui_button(GetDlgItem(window, HOME_AGREEMENT_REVIEW), !signedHere ? CX_UI_PRIMARY : CX_UI_SECONDARY);
    home_refresh_runtime(state);
    cx_ui_button(GetDlgItem(window, HOME_GUIDE), signedHere && !ready && state->config->apiKey[0] ? CX_UI_PRIMARY : CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_ACCOUNT), signedHere && !state->config->apiKey[0] ? CX_UI_PRIMARY : CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_EDGE), ready && !over ? CX_UI_PRIMARY : CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_CLOSE_SESSION), over ? CX_UI_PRIMARY : CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_CLOSE_ALL), CX_UI_SECONDARY);
}

static void home_style_main(HOME_STATE *state) {
    HWND window = state->window;
    if (state->titleFont) SendDlgItemMessageW(window, HOME_TITLE, WM_SETFONT, (WPARAM)state->titleFont, FALSE);
    if (state->sectionFont) {
        SendDlgItemMessageW(window, HOME_SESSION_HEADING, WM_SETFONT, (WPARAM)state->sectionFont, FALSE);
        SendDlgItemMessageW(window, HOME_RUNTIME_HEADING, WM_SETFONT, (WPARAM)state->sectionFont, FALSE);
        SendDlgItemMessageW(window, HOME_TOOLS_HEADING, WM_SETFONT, (WPARAM)state->sectionFont, FALSE);
    }
    cx_ui_button(GetDlgItem(window, HOME_GUIDE), CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_SEPARATE), CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_CLOSE_SESSION), CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_CLOSE_ALL), CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_SETTINGS), CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_CACHE), CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_UPDATE), CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_D04_INSPECT), CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_NATIVE_WITHDRAW), CX_UI_DANGER);
    cx_ui_button(GetDlgItem(window, HOME_EXIT), CX_UI_QUIET);
}

/* Keep the list box in charge of selection, scrolling and accessible text.
   Draw only the row surface and vertically centre the native string. */
static BOOL home_draw_list_row(DRAWITEMSTRUCT *item, UINT dpi) {
    WCHAR text[512];
    RECT row, label;
    HDC dc;
    LRESULT n;
    BOOL selected, contrast;
    COLORREF ink, paper;
    int saved, pad = MulDiv(10, (int)dpi, 96);
    if (!item || item->CtlType != ODT_LISTBOX || !item->hwndItem) return FALSE;
    if (item->itemID == (UINT)-1) return TRUE;
    n = SendMessageW(item->hwndItem, LB_GETTEXTLEN, item->itemID, 0);
    if (n < 0 || n >= (LRESULT)ARRAYSIZE(text) || SendMessageW(item->hwndItem, LB_GETTEXT, item->itemID, (LPARAM)text) != n)
        return FALSE;
    selected = (item->itemState & ODS_SELECTED) != 0;
    contrast = cx_ui_contrast();
    paper = selected ? (contrast ? GetSysColor(COLOR_HIGHLIGHT) : CX_UI_TINT) : GetSysColor(COLOR_WINDOW);
    ink = contrast ? GetSysColor(selected ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT) : selected ? CX_UI_ACCENT : CX_UI_TEXT;
    dc = item->hDC;
    saved = SaveDC(dc);
    row = item->rcItem;
    cx_ui_fill(dc, &row, paper);
    if (selected && !contrast) {
        RECT bar = row;
        bar.right = bar.left + MulDiv(3, (int)dpi, 96);
        cx_ui_fill(dc, &bar, CX_UI_ACCENT);
    }
    label = row;
    InflateRect(&label, -pad, 0);
    SetTextColor(dc, ink);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, text, (int)n, &label, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    if ((item->itemState & (ODS_FOCUS | ODS_NOFOCUSRECT)) == ODS_FOCUS) DrawFocusRect(dc, &row);
    if (saved) RestoreDC(dc, saved);
    SecureZeroMemory(text, sizeof(text));
    return TRUE;
}

static BOOL home_draw_summary(HOME_STATE *state, DRAWITEMSTRUCT *item) {
    RECT bounds, text;
    HDC dc;
    int saved;
    BOOL contrast;
    COLORREF foreground, muted, fill;
    if (item && item->CtlID == HOME_SESSION_LIST) return home_draw_list_row(item, home_dpi);
    if (!item || item->CtlType != ODT_STATIC || (item->CtlID != HOME_PHASE && item->CtlID != HOME_EMPTY &&
        item->CtlID != HOME_BRAND && item->CtlID != HOME_RUNTIME)) return FALSE;
    dc = item->hDC;
    saved = SaveDC(dc);
    bounds = item->rcItem;
    contrast = cx_ui_contrast();
    foreground = contrast ? GetSysColor(COLOR_WINDOWTEXT) : CX_UI_TEXT;
    muted = contrast ? foreground : CX_UI_MUTED;
    fill = contrast ? GetSysColor(COLOR_WINDOW) : CX_UI_SOFT;
    FillRect(dc, &bounds, GetSysColorBrush(COLOR_WINDOW));
    SetBkMode(dc, TRANSPARENT);
    if (state->font) SelectObject(dc, state->font);
    if (item->CtlID == HOME_BRAND) {
        home_brand(dc, &bounds, contrast);
    } else if (item->CtlID == HOME_RUNTIME) {
        home_runtime_card(state, dc, &bounds, contrast);
    } else if (item->CtlID == HOME_PHASE) {
        WCHAR label[32];
        BOOL ready, error;
        GetWindowTextW(item->hwndItem, label, ARRAYSIZE(label));
        ready = lstrcmpW(label, L"已就绪") == 0;
        error = lstrcmpW(label, L"网络错误") == 0;
        if (!contrast) {
            fill = ready ? RGB(231, 248, 240) : error ? RGB(253, 236, 236) : CX_UI_TINT;
            foreground = ready ? CX_UI_SUCCESS : error ? CX_UI_ERROR : CX_UI_ACCENT;
        }
        cx_ui_round(dc, &bounds, fill, contrast ? foreground : fill, home_px(14));
        if (ready) {
            RECT dot = {home_px(11),home_px(11),home_px(17),home_px(17)};
            cx_ui_round(dc, &dot, foreground, foreground, home_px(3));
            bounds.left += home_px(12);
        }
        SetTextColor(dc, foreground);
        DrawTextW(dc, label, -1, &bounds, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    } else {
        int centre = (bounds.top + bounds.bottom) / 2;
        int iconX = (bounds.left + bounds.right) / 2;
        BOOL spacious = bounds.bottom - bounds.top >= home_px(106);
        cx_ui_round(dc, &bounds, fill, contrast ? foreground : CX_UI_LINE, home_px(10));
        if (spacious) {
            RECT glyph;
            COLORREF ink = contrast ? foreground : CX_UI_ACCENT;
            int y = centre - home_px(36);
            SetRect(&glyph, iconX-home_px(16), y, iconX+home_px(16), y+home_px(23));
            cx_ui_round(dc, &glyph, GetSysColor(COLOR_WINDOW), ink, home_px(4));
            SetRect(&glyph, glyph.left, y+home_px(7), glyph.right, y+home_px(7)+max(1,home_px(1)));
            cx_ui_fill(dc, &glyph, ink);
            centre += home_px(14);
        }
        SetRect(&text, bounds.left, centre - home_px(24), bounds.right, centre);
        if (state->sectionFont) SelectObject(dc, state->sectionFont);
        SetTextColor(dc, foreground);
        DrawTextW(dc, L"暂无会话", -1, &text, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        if (state->font) SelectObject(dc, state->font);
        SetTextColor(dc, muted);
        SetRect(&text, bounds.left + home_px(6), centre + home_px(4), bounds.right - home_px(6), bounds.bottom);
        DrawTextW(dc, !home_signed_here(state) ? L"请先查看并签署用户协议。"
            : !home_session_ready(state) ? (state->admitNetworkError ? L"网络错误：暂时无法连接题库服务，正在后台重试。" : L"验证令牌后即可新建会话。")
            : bounds.right > home_px(440) ? L"新建会话优先使用 Edge，未安装时使用 Chrome。" : L"新建会话优先使用 Edge。",
            -1, &text, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
    }
    if (saved) RestoreDC(dc, saved);
    return TRUE;
}

static void home_layout_main(HOME_STATE *state) {
    static const HOME_CELL sessions[] = {
        HOME_BUTTON(HOME_EDGE), HOME_BUTTON(HOME_SEPARATE), HOME_BUTTON(HOME_CLOSE_SESSION), HOME_BUTTON(HOME_CLOSE_ALL)
    };
    static const HOME_CELL tools[] = {
        HOME_BUTTON(HOME_ACCOUNT), HOME_BUTTON(HOME_SETTINGS), HOME_BUTTON(HOME_CACHE), HOME_BUTTON(HOME_UPDATE)
    };
    static const HOME_CELL policy[] = {
        HOME_BUTTON(HOME_AGREEMENT_REVIEW), HOME_BUTTON(HOME_NATIVE_WITHDRAW)
    };
    HWND window = state->window;
    HOME_VIEW *view = &state->view;
    RECT client;
    int width = home_view_width(window), margin = home_px(width >= home_px(528) ? 24 : 14), gap = home_px(8), y = margin;
    int cols, listHeight, footer, extras = 0, brand, sessionsWidth, aside;
    WCHAR device[512];
    HWND focus = GetFocus();
    BOOL compact, keepFocus = FALSE;
    if (!state->ordinaryLayout || state->examPage || !state->list || !state->status || IsIconic(window)
        || width <= 2 * margin || !GetClientRect(window, &client)) return;
    if (focus && GetParent(focus) == window && IsWindowVisible(focus)) {
        RECT old = home_child_rect(window, focus);
        keepFocus = old.top >= 0 && old.bottom <= client.bottom;
    }
    width -= 2 * margin;
    compact = width < home_px(400);
    cols = width >= home_px(426) ? 3 : width >= home_px(278) ? 2 : 1;
    if (GetDlgItem(window, HOME_D04_INSPECT)) ++extras;
    if (GetDlgItem(window, HOME_EXAM)) ++extras;
    brand = width >= home_px(448) ? home_px(48) : 0;
    home_place(window, view, HOME_BRAND, margin, y, home_px(36), home_px(36));
    ShowWindow(GetDlgItem(window, HOME_BRAND), brand ? SW_SHOWNA : SW_HIDE);
    home_place(window, view, HOME_TITLE, margin + brand, y, min(width,home_px(154)), home_px(36));
    if (width < home_px(246)) y += home_px(38);
    home_place(window, view, HOME_PHASE, margin + brand + (width < home_px(246) ? 0 : home_px(158)),
        y + home_px(4), home_px(86), home_px(28));
    /* The guide is the first Tab stop. Keep it beside or just below the
       heading so Esc from the startup wizard doesn't scroll past the status. */
    if (!compact) {
        home_place(window, view, HOME_GUIDE, margin + width - home_px(138), y, home_px(138), home_px(36));
    } else if (width < home_px(246) && width >= home_px(198)) {
        home_place(window, view, HOME_GUIDE, margin + home_px(94), y, width - home_px(94), home_px(36));
    } else {
        y += home_px(43);
        home_place(window, view, HOME_GUIDE, margin, y, width, home_px(36));
    }
    /* Wrap at the boundary between the two counts on narrow screens. */
    if (GetDlgItemTextW(window, HOME_DEVICE, device, ARRAYSIZE(device))) {
        int i;
        for (i = 0; state->deviceText[i]; ++i) {
            if (state->deviceText[i] == L'　' && (device[i] == L'　' || device[i] == L'\n')) {
                WCHAR separator = width < home_px(388) ? L'\n' : L'　';
                if (device[i] != separator) {
                    device[i] = separator;
                    SetDlgItemTextW(window, HOME_DEVICE, device);
                }
                break;
            }
            if (state->deviceText[i] != device[i]) break;
        }
    }
    y = home_view_text(window, view, HOME_DEVICE, margin, y + home_px(45), width, home_px(22)) + home_px(2);
    y = home_view_text(window, view, HOME_STATUS, margin, y, width, home_px(22)) + home_px(14);
    aside = width >= home_px(710) ? min(home_px(252), width * 29 / 100) : 0;
    sessionsWidth = aside ? width - aside - home_px(20) : width;
    if (aside)
        home_place(window, view, HOME_RUNTIME_HEADING, margin + width - aside, y, aside, home_px(36));
    if (aside || width >= home_px(580)) {
        int actions = min(sessionsWidth - home_px(146), home_px(472));
        int sessionColumns = actions >= home_px(424) ? 4 : 2;
        home_place(window, view, HOME_SESSION_HEADING, margin, y, sessionsWidth - actions - gap, home_px(36));
        y = home_view_grid(window, view, margin + sessionsWidth - actions, y, actions, sessionColumns, home_px(36), sessions, ARRAYSIZE(sessions));
    } else {
        home_place(window, view, HOME_SESSION_HEADING, margin, y, width, home_px(28));
        y = home_view_grid(window, view, margin, y + home_px(34), width, cols >= 2 ? 2 : 1, home_px(36), sessions, ARRAYSIZE(sessions));
    }
    y += home_px(4);
    listHeight = aside ? max(home_px(120), min(home_px(248), client.bottom-y-home_px(extras ? 234 : 188)))
        : home_px(106);
    home_place(window, view, HOME_SESSION_LIST, margin, y, sessionsWidth, listHeight);
    home_place(window, view, HOME_EMPTY, margin, y, sessionsWidth, listHeight);
    if (aside) {
        home_place(window, view, HOME_RUNTIME, margin + width - aside, y, aside, listHeight);
        y += listHeight;
    } else {
        y += listHeight + home_px(16);
        home_place(window, view, HOME_RUNTIME_HEADING, margin, y, width, home_px(26));
        y += home_px(32);
        listHeight = home_px(width >= home_px(384) ? 72 : 120);
        home_place(window, view, HOME_RUNTIME, margin, y, width, listHeight);
        y += listHeight;
    }
    y += home_px(19);
    home_place(window, view, HOME_TOOLS_HEADING, margin, y, width, home_px(26));
    y = home_view_grid(window, view, margin, y + home_px(34), width, width >= home_px(570) ? 4 : min(2, cols), home_px(38),
        tools, ARRAYSIZE(tools));
    if (extras) {
        HOME_CELL other[2] = { HOME_BUTTON(HOME_D04_INSPECT), HOME_BUTTON(HOME_EXAM) };
        y = home_view_grid(window, view, margin, y, width, min(2, cols), home_px(36),
            other + (GetDlgItem(window, HOME_D04_INSPECT) ? 0 : 1), (DWORD)extras);
    }
    y += home_px(12);
    footer = width >= home_px(384) ? min(home_px(304),width-home_px(90)) : width;
    y = home_view_grid(window, view, margin, y, footer, min(2, cols), home_px(36), policy, ARRAYSIZE(policy));
    if (footer == width) y += home_px(42);
    home_place(window, view, HOME_EXIT, margin + width - home_px(80), y - home_px(36) - gap, home_px(80), home_px(36));
    view->height = y + margin - gap;
    home_scroll_to(window, view, view->offset);
    /* Status updates can add a line. Preserve a visible keyboard target
       without undoing manual scrolls away from that target. */
    if (keepFocus) home_reveal_control(window, view, focus);
    /* A second quota line moves all controls below it. Discard the old
       label pixels after a resize or a transition to/from excess usage. */
    RedrawWindow(window, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_ERASE);
}
