/* Ordinary home. Status and the highlighted action come from the same
   enablement decision as the command buttons, never from a cached token. */
static int home_open_sessions(const HOME_STATE *state);

static BOOL home_over_capacity(const HOME_STATE *state) {
    return state->ordinaryLayout && state->quota.known && state->quota.limit > 0
        && (state->quota.largeUsed[0] || state->quota.used > state->quota.limit)
        && home_open_sessions(state) > 1;
}

static void home_stage(HOME_STATE *state, BOOL enabled, BOOL signedHere, BOOL ready) {
    HWND window = state->window;
    const WCHAR *label;
    BOOL over = enabled && ready && home_over_capacity(state);
    if (!state->ordinaryLayout || state->examPage || !GetDlgItem(window, HOME_PHASE)) return;
    label = !enabled ? L"处理中" : home_agreement_withdrawal_held(state)
        ? (home_agreement_subject(state)->epoch[0] ? L"本机已停用" : L"已撤回")
        : !signedHere ? (state->agreementNeedsCheck && !home_notice_changed(state) ? L"待核实" : L"待签署")
        : over ? L"名额超限" : ready ? L"已就绪" : !state->config->apiKey[0] ? L"未设令牌" : L"待验证";
    SetDlgItemTextW(window, HOME_PHASE, label);
    InvalidateRect(GetDlgItem(window, HOME_PHASE), NULL, FALSE);
    cx_ui_button(GetDlgItem(window, HOME_AGREEMENT_REVIEW), !signedHere ? CX_UI_PRIMARY : CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_ACCOUNT), signedHere && !ready ? CX_UI_PRIMARY : CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_EDGE), ready && !over ? CX_UI_PRIMARY : CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_CLOSE_SESSION), over ? CX_UI_PRIMARY : CX_UI_SECONDARY);
}

static void home_style_main(HOME_STATE *state) {
    HWND window = state->window;
    if (state->titleFont) SendDlgItemMessageW(window, HOME_TITLE, WM_SETFONT, (WPARAM)state->titleFont, FALSE);
    if (state->sectionFont) {
        SendDlgItemMessageW(window, HOME_SESSION_HEADING, WM_SETFONT, (WPARAM)state->sectionFont, FALSE);
        SendDlgItemMessageW(window, HOME_TOOLS_HEADING, WM_SETFONT, (WPARAM)state->sectionFont, FALSE);
    }
    cx_ui_button(GetDlgItem(window, HOME_GUIDE), CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_SEPARATE), CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_CLOSE_SESSION), CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_SETTINGS), CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_CACHE), CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_UPDATE), CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_D04_INSPECT), CX_UI_SECONDARY);
    cx_ui_button(GetDlgItem(window, HOME_NATIVE_WITHDRAW), CX_UI_DANGER);
    cx_ui_button(GetDlgItem(window, HOME_EXIT), CX_UI_QUIET);
}

static BOOL home_draw_summary(HOME_STATE *state, DRAWITEMSTRUCT *item) {
    RECT bounds, text;
    HDC dc;
    int saved;
    BOOL contrast;
    COLORREF foreground, muted, fill;
    if (!item || item->CtlType != ODT_STATIC || (item->CtlID != HOME_PHASE && item->CtlID != HOME_EMPTY)) return FALSE;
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
    if (item->CtlID == HOME_PHASE) {
        WCHAR label[32];
        BOOL ready;
        GetWindowTextW(item->hwndItem, label, ARRAYSIZE(label));
        ready = lstrcmpW(label, L"已就绪") == 0;
        if (!contrast) {
            fill = ready ? RGB(231, 248, 240) : CX_UI_TINT;
            foreground = ready ? CX_UI_SUCCESS : CX_UI_ACCENT;
        }
        cx_ui_round(dc, &bounds, fill, contrast ? foreground : fill, home_px(14));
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
        DrawTextW(dc, bounds.right > home_px(440)
            ? L"新建会话优先使用 Edge，未安装时使用 Chrome。" : L"新建会话优先使用 Edge。",
            -1, &text, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
    }
    if (saved) RestoreDC(dc, saved);
    return TRUE;
}

static void home_layout_main(HOME_STATE *state) {
    static const HOME_CELL sessions[] = {
        HOME_BUTTON(HOME_EDGE), HOME_BUTTON(HOME_SEPARATE), HOME_BUTTON(HOME_CLOSE_SESSION)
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
    int cols, listHeight, footer, extras = 0;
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
    home_place(window, view, HOME_TITLE, margin, y, min(width,home_px(154)), home_px(36));
    if (width < home_px(246)) y += home_px(38);
    home_place(window, view, HOME_PHASE, margin + (width < home_px(246) ? 0 : home_px(158)),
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
    y = home_view_text(window, view, HOME_DEVICE, margin, y + home_px(45), width, home_px(22)) + home_px(2);
    y = home_view_text(window, view, HOME_STATUS, margin, y, width, home_px(22)) + home_px(14);
    if (width >= home_px(580)) {
        int actions = min(width - home_px(165), home_px(422));
        home_place(window, view, HOME_SESSION_HEADING, margin, y, width - actions - gap, home_px(36));
        y = home_view_grid(window, view, margin + width - actions, y, actions, 3, home_px(36), sessions, ARRAYSIZE(sessions));
    } else {
        home_place(window, view, HOME_SESSION_HEADING, margin, y, width, home_px(28));
        y = home_view_grid(window, view, margin, y + home_px(34), width, cols, home_px(36), sessions, ARRAYSIZE(sessions));
    }
    y += home_px(4);
    listHeight = width >= home_px(580) ? max(home_px(106),min(home_px(248),client.bottom-y-home_px(extras ? 234 : 188)))
        : home_px(86);
    home_place(window, view, HOME_SESSION_LIST, margin, y, width, listHeight);
    home_place(window, view, HOME_EMPTY, margin, y, width, listHeight);
    y += listHeight + home_px(19);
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
