/* Read-only native view. No host authorization message, service call or
   writable handle is needed to display an already admitted local cache. */
#include "ordinary-cache-reader.inc"
#define QC_VIEW_CLASS L"CXPlusLocalQuestionCache"
#define QC_VIEW_HEADING 1760
#define QC_VIEW_NOTE 1761
#define QC_VIEW_LIST 1762
#define QC_VIEW_DETAIL 1763
#define QC_VIEW_SEARCH_LABEL 1764
#define QC_VIEW_SEARCH 1765
#define QC_VIEW_CLEAR 1766

typedef struct QC_VIEW {
    HOME_STATE *home;
    HWND window, list, detail, close, search, clear;
    HFONT title, body;
    UINT dpi;
    QC_VIEW_DATA data;
} QC_VIEW;

static BOOL qc_view_verified(HOME_STATE *home) {
    DWORD i;
    if (!home || !home->options || !home->config || !home->ordinaryLayout || home->examPage || home->worker ||
        home->closing || home->deviceQuotaFailed || home->deviceReportFailed ||
        (home->operation == HOME_ORDINARY_ADMIT && !home->operationOK) || ha_cancelled(home) || ha_memory_only(home) ||
        !home_ordinary_ready(home) || !home_same_receipt(&home->admittedOwner, home_agreement_subject(home)) ||
        !home_ready_same_wide(home->deviceId, home->admittedOwner.device) || !ha_device(home->deviceId) ||
        !cx_ordinary_personal_token(home->admittedOwner.key))
        return FALSE;
    for (i = 0; i < home->sessionCapacity; ++i) {
        HOME_NATIVE_SCOPE *scope = home->sessions[i].native;
        if (scope && home_ready_same_scope(&home->admittedOwner, &scope->owner) &&
            (InterlockedCompareExchange(&scope->revoked, 0, 0) ||
             !InterlockedCompareExchange(&scope->cacheAllowed, 0, 0)))
            return FALSE;
    }
    return TRUE;
}

static BOOL qc_view_preference(HOME_STATE *home) {
    char *json = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_OPTIONS_JSON_CAP);
    JT *tokens = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 8192 * sizeof(JT));
    DWORD size = 0;
    BOOL enabled = FALSE;
    if (json && tokens && home_build_settings(home, home->config, json, CX_OPTIONS_JSON_CAP, &size, NULL, 0) &&
        jparse(json, (int)size, tokens, 8192) > 0 && tokens[0].type == '{') {
        int key = jkey(json, tokens, 0, "cx.new.study.enableLocalQuestionCache");
        enabled = key < 0 || (tokens[key].type == 'p' && jeq(json, tokens, key, "true"));
    }
    qc_view_free(json, CX_OPTIONS_JSON_CAP);
    qc_view_free(tokens, 8192 * sizeof(JT));
    return enabled;
}

static void home_cache_button(HOME_STATE *home, BOOL enabled, BOOL reload) {
    HWND button = GetDlgItem(home->window, HOME_CACHE);
    if (!button) return;
    if (reload) home->cachePreference = enabled && home->options && home->config && qc_view_preference(home);
    enabled = enabled && home->cachePreference && qc_view_verified(home);
    if (!!IsWindowEnabled(button) != !!enabled) {
        EnableWindow(button, enabled);
        home_refresh_runtime(home);
    }
}

static BOOL qc_view_load(HOME_STATE *home, QC_VIEW_DATA *data) {
    WCHAR suffix[128], path[CX_OPTIONS_PATH_CAP];
    CX_QUESTION_CACHE *packet;
    BOOL ok = FALSE;
    if (!qc_view_verified(home) || !qc_view_preference(home) || !home_cache_binding(&home->admittedOwner, suffix, NULL))
        return FALSE;
    SetLastError(ERROR_SUCCESS);
    if (!cx_ordinary_data_path(home->options, path, ARRAYSIZE(path), suffix, FALSE)) {
        DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
    }
    packet = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*packet));
    if (!packet) return FALSE;
    lstrcpyA(packet->revision, CX_QC_EMPTY);
    /* Writes replace an immutable file atomically. The shared-delete read
       handle sees a single version even during a concurrent commit. */
    if (home_cache_read(path, packet)) ok = !packet->length || qc_view_unpack(&home->admittedOwner, packet, data);
    qc_view_free(packet, sizeof(*packet));
    if (!ok || !qc_view_verified(home)) {
        qc_view_clear(data);
        return FALSE;
    }
    return TRUE;
}

static int qc_px(QC_VIEW *v, int n) {
    return MulDiv(n, (int)v->dpi, 96);
}

static void qc_view_layout(QC_VIEW *v) {
    RECT area;
    int width, margin, gap, y, body, footer, button, list;
    if (!v->close || !GetClientRect(v->window, &area) || IsIconic(v->window)) return;
    margin = qc_px(v, area.right >= qc_px(v, 480) ? 20 : 12);
    gap = qc_px(v, 10);
    button = qc_px(v, 36);
    width = max(1, area.right - 2 * margin);
    footer = area.bottom - margin - button;
    y = margin;
    if (width >= qc_px(v, 332)) {
        MoveWindow(GetDlgItem(v->window, QC_VIEW_HEADING), margin, y, qc_px(v, 160), qc_px(v, 30), TRUE);
        MoveWindow(GetDlgItem(v->window, QC_VIEW_NOTE), margin + qc_px(v, 162), y + qc_px(v, 5), width - qc_px(v, 162),
                   qc_px(v, 22), TRUE);
        y += qc_px(v, 40);
    } else {
        MoveWindow(GetDlgItem(v->window, QC_VIEW_HEADING), margin, y, width, qc_px(v, 30), TRUE);
        y += qc_px(v, 32);
        MoveWindow(GetDlgItem(v->window, QC_VIEW_NOTE), margin, y, width, qc_px(v, 22), TRUE);
        y += qc_px(v, 32);
    }
    if (v->data.count) {
        BOOL wide = width >= qc_px(v, 480);
        int label = qc_px(v, wide ? 118 : 42), clear = qc_px(v, 92), search = width - label;
        SetDlgItemTextW(v->window, QC_VIEW_SEARCH_LABEL, wide ? L"搜索题目或答案" : L"筛选");
        if (width < qc_px(v, 332))
            MoveWindow(v->clear, margin, footer, min(clear, (width - gap) / 2), button, TRUE);
        else {
            search -= clear + gap;
            MoveWindow(v->clear, margin + width - clear, y, clear, button, TRUE);
        }
        MoveWindow(GetDlgItem(v->window, QC_VIEW_SEARCH_LABEL), margin, y, label, button, TRUE);
        MoveWindow(v->search, margin + label, y, max(1, search), button, TRUE);
        y += button + gap;
    }
    body = max(1, footer - gap - y);
    if (!v->data.count) {
        ShowWindow(v->list, SW_HIDE);
        MoveWindow(v->detail, margin, y, width, body, TRUE);
    } else if (width >= qc_px(v, 552) || (width >= qc_px(v, 332) && body < qc_px(v, 210))) {
        list = width * 37 / 100;
        MoveWindow(v->list, margin, y, list, body, TRUE);
        MoveWindow(v->detail, margin + list + gap, y, width - list - gap, body, TRUE);
    } else {
        list = min(qc_px(v, 144), body / 3);
        MoveWindow(v->list, margin, y, width, list, TRUE);
        MoveWindow(v->detail, margin, y + list + gap, width, max(1, body - list - gap), TRUE);
    }
    {
        RECT text;
        if (GetClientRect(v->detail, &text) && text.bottom > qc_px(v, 62)) {
            InflateRect(&text, -qc_px(v, 10), -qc_px(v, 8));
            SendMessageW(v->detail, EM_SETRECT, 0, (LPARAM)&text);
        }
    }
    MoveWindow(v->close, margin + width - min(width, qc_px(v, 92)), footer, min(width, qc_px(v, 92)), button, TRUE);
}

static void qc_view_fonts(QC_VIEW *v) {
    HFONT oldTitle = v->title, oldBody = v->body;
    int id;
    v->title = cx_ui_font(v->dpi, 20, TRUE);
    v->body = cx_ui_font(v->dpi, 15, FALSE);
    for (id = QC_VIEW_HEADING; id <= QC_VIEW_CLEAR; ++id)
        SendDlgItemMessageW(v->window, id, WM_SETFONT, (WPARAM)(id == QC_VIEW_HEADING ? v->title : v->body), TRUE);
    SendMessageW(v->close, WM_SETFONT, (WPARAM)v->body, TRUE);
    cx_ui_edit(v->search, v->dpi);
    SendMessageW(v->list, LB_SETITEMHEIGHT, 0, qc_px(v, 30));
    SendMessageW(v->detail, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(qc_px(v, 10), qc_px(v, 10)));
    if (oldTitle) DeleteObject(oldTitle);
    if (oldBody) DeleteObject(oldBody);
}

static int qc_view_selected(QC_VIEW *v) {
    LRESULT index = SendMessageW(v->list, LB_GETCURSEL, 0, 0);
    LRESULT row = index == LB_ERR ? LB_ERR : SendMessageW(v->list, LB_GETITEMDATA, index, 0);
    return row >= 0 && row < v->data.count ? (int)row : -1;
}

static void qc_view_select(QC_VIEW *v) {
    int row = qc_view_selected(v);
    const WCHAR *text = row >= 0 ? v->data.row[row]
        : v->data.count ? L"没有匹配的题目。请更换关键词或清除筛选。" : L"当前服务和令牌下暂无本地缓存。";
    SetWindowTextW(v->detail, text);
    SendMessageW(v->detail, EM_SETSEL, 0, 0);
    SendMessageW(v->detail, EM_SCROLLCARET, 0, 0);
}

/* Filter the authenticated in-memory snapshot. List positions change on
   every keystroke; the item data always points at the original row index. */
static BOOL qc_view_filter(QC_VIEW *v) {
    WCHAR query[129] = {0}, line[192];
    int i, count = 0, selected = qc_view_selected(v);
    LRESULT next = 0;
    BOOL ok = TRUE;
    GetWindowTextW(v->search, query, ARRAYSIZE(query));
    SendMessageW(v->list, WM_SETREDRAW, FALSE, 0);
    SendMessageW(v->list, LB_RESETCONTENT, 0, 0);
    for (i = 0; i < v->data.count; ++i) {
        const WCHAR *title = v->data.title[i];
        LRESULT index;
        int n;
        if (*query && FindNLSStringEx(LOCALE_NAME_INVARIANT, FIND_FROMSTART | NORM_IGNORECASE,
                v->data.row[i], -1, query, -1, NULL, NULL, NULL, 0) < 0) continue;
        n = wsprintfW(line, L"%d. ", i + 1);
        while (*title && *title != L'\r' && *title != L'\n' && n < 184) line[n++] = *title++;
        if (n == 184 && line[n - 1] >= 0xd800 && line[n - 1] <= 0xdbff) --n;
        if (*title && *title != L'\r' && *title != L'\n') line[n++] = L'…';
        line[n] = 0;
        index = SendMessageW(v->list, LB_ADDSTRING, 0, (LPARAM)line);
        if (index < 0 || SendMessageW(v->list, LB_SETITEMDATA, index, (LPARAM)i) == LB_ERR) {
            ok = FALSE;
            break;
        }
        if (selected == i) next = index;
        ++count;
    }
    if (ok && count) SendMessageW(v->list, LB_SETCURSEL, next, 0);
    SendMessageW(v->list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(v->list, NULL, TRUE);
    EnableWindow(v->clear, query[0] != 0);
    if (*query) wsprintfW(line, L"只读  ·  %d / %d 条", count, v->data.count);
    else wsprintfW(line, L"只读  ·  共 %d 条", v->data.count);
    SetDlgItemTextW(v->window, QC_VIEW_NOTE, line);
    if (ok) qc_view_select(v);
    SecureZeroMemory(line, sizeof(line));
    SecureZeroMemory(query, sizeof(query));
    return ok;
}

static BOOL qc_view_controls(QC_VIEW *v) {
    DWORD style = WS_VISIBLE | WS_CHILD;
    HWND window = v->window;
    if (!home_control(0, L"STATIC", L"本地题目缓存", style | SS_NOPREFIX, 0, 0, 0, 0, window, QC_VIEW_HEADING) ||
        !home_control(0, L"STATIC", L"只读  ·  共 0 条", style | SS_NOPREFIX, 0, 0, 0, 0, window, QC_VIEW_NOTE))
        return FALSE;
    if (v->data.count) {
        if (!home_control(0, L"STATIC", L"筛选", style | SS_CENTERIMAGE, 0, 0, 0, 0, window, QC_VIEW_SEARCH_LABEL))
            return FALSE;
        v->search = home_control(WS_EX_CLIENTEDGE, L"EDIT", L"", style | ES_AUTOHSCROLL,
                                 0, 0, 0, 0, window, QC_VIEW_SEARCH);
        v->clear = home_control(0, L"BUTTON", L"清除筛选", style | BS_PUSHBUTTON, 0, 0, 0, 0, window, QC_VIEW_CLEAR);
        if (!v->search || !v->clear) return FALSE;
        SendMessageW(v->search, EM_SETLIMITTEXT, 128, 0);
        cx_ui_button(v->clear, CX_UI_SECONDARY);
    }
    v->list = home_control(WS_EX_CLIENTEDGE, L"LISTBOX", L"", style | WS_VSCROLL | LBS_NOINTEGRALHEIGHT |
                           LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_HASSTRINGS, 0, 0, 0, 0, window, QC_VIEW_LIST);
    v->detail =
        home_control(WS_EX_CLIENTEDGE, L"EDIT", L"", style | WS_VSCROLL | ES_AUTOVSCROLL | ES_MULTILINE | ES_READONLY,
                     0, 0, 0, 0, window, QC_VIEW_DETAIL);
    v->close = home_control(0, L"BUTTON", L"关闭", style | BS_PUSHBUTTON, 0, 0, 0, 0, window, IDCANCEL);
    if (!v->list || !v->detail || !v->close) return FALSE;
    cx_ui_button(v->close, CX_UI_SECONDARY);
    qc_view_fonts(v);
    SendMessageW(v->detail, EM_SETLIMITTEXT, 2 * QC_VIEW_MAX_BYTES + QC_VIEW_MAX_ROWS * 96, 0);
    if (v->data.count) {
        if (!qc_view_filter(v)) return FALSE;
    } else qc_view_select(v);
    qc_view_layout(v);
    return TRUE;
}

static LRESULT CALLBACK qc_view_proc(HWND window, UINT message, WPARAM w, LPARAM l) {
    QC_VIEW *v = (QC_VIEW *)GetWindowLongPtrW(window, GWLP_USERDATA);
    if (message == WM_NCCREATE) {
        v = (QC_VIEW *)((CREATESTRUCTW *)l)->lpCreateParams;
        v->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, (LONG_PTR)v);
        home_set_icon(window);
    }
    if (!v) return DefWindowProcW(window, message, w, l);
    switch (message) {
    case WM_SIZE:
        qc_view_layout(v);
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *info = (MINMAXINFO *)l;
        info->ptMinTrackSize.x = qc_px(v, 232);
        info->ptMinTrackSize.y = qc_px(v, 274);
        return 0;
    }
    case WM_DPICHANGED: {
        RECT *frame = (RECT *)l;
        v->dpi = HIWORD(w);
        qc_view_fonts(v);
        SetWindowPos(window, NULL, frame->left, frame->top, frame->right - frame->left, frame->bottom - frame->top,
                     SWP_NOACTIVATE | SWP_NOZORDER);
        home_fit_work_area(window, window);
        qc_view_layout(v);
        return 0;
    }
    case WM_DRAWITEM:
        if (w == QC_VIEW_LIST && home_draw_list_row((DRAWITEMSTRUCT *)l, v->dpi)) return TRUE;
        break;
    case WM_CTLCOLORSTATIC:
        return (LRESULT)cx_ui_window_text((HDC)w, GetDlgCtrlID((HWND)l) == QC_VIEW_NOTE ? CX_UI_MUTED : CX_UI_TEXT,
                                          (HWND)l == v->detail ? OPAQUE : TRANSPARENT);
    case WM_COMMAND:
        if (LOWORD(w) == IDCANCEL) {
            DestroyWindow(window);
        } else if (v->search && LOWORD(w) == QC_VIEW_SEARCH && (HWND)l == v->search && HIWORD(w) == EN_CHANGE) {
            if (!qc_view_verified(v->home) || !qc_view_filter(v)) DestroyWindow(window);
        } else if (v->search && LOWORD(w) == QC_VIEW_CLEAR && (HWND)l == v->clear && HIWORD(w) == BN_CLICKED) {
            SetFocus(v->search);
            SetWindowTextW(v->search, L"");
            SendMessageW(v->search, EM_EMPTYUNDOBUFFER, 0, 0);
        } else if (LOWORD(w) == QC_VIEW_LIST && (HWND)l == v->list && HIWORD(w) == LBN_SELCHANGE) {
            if (qc_view_verified(v->home)) qc_view_select(v);
            else DestroyWindow(window);
        }
        return 0;
    case WM_TIMER:
        if (!qc_view_verified(v->home)) DestroyWindow(window);
        return 0;
    case WM_CLOSE:
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        KillTimer(window, 1);
        if (v->search) {
            HWND edit = v->search;
            v->search = NULL;
            SetWindowTextW(edit, L"");
            SendMessageW(edit, EM_EMPTYUNDOBUFFER, 0, 0);
        }
        if (v->detail) SetWindowTextW(v->detail, L"");
        if (v->list) SendMessageW(v->list, LB_RESETCONTENT, 0, 0);
        return 0;
    case WM_NCDESTROY:
        if (v->body) DeleteObject(v->body);
        if (v->title) DeleteObject(v->title);
        v->body = v->title = NULL;
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
        break;
    }
    return DefWindowProcW(window, message, w, l);
}

static BOOL qc_view_create(QC_VIEW *v, HWND owner) {
    WNDCLASSEXW klass = {0};
    RECT parent;
    int width = qc_px(v, 780), height = qc_px(v, 536);
    klass.cbSize = sizeof(klass);
    klass.hInstance = home_instance;
    klass.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    klass.hCursor = LoadCursorW(NULL, IDC_ARROW);
    klass.lpfnWndProc = qc_view_proc;
    klass.lpszClassName = QC_VIEW_CLASS;
    if (!RegisterClassExW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return FALSE;
    if (!GetWindowRect(owner, &parent)) return FALSE;
    if (!CreateWindowExW(WS_EX_CONTROLPARENT | WS_EX_DLGMODALFRAME, QC_VIEW_CLASS, L"查看本地缓存",
                         WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_CLIPCHILDREN,
                         (parent.left + parent.right - width) / 2, (parent.top + parent.bottom - height) / 2, width,
                         height, owner, NULL, home_instance, v))
        return FALSE;
    home_fit_work_area(v->window, owner);
    if (!qc_view_controls(v) || !SetTimer(v->window, 1, 300, NULL)) {
        DestroyWindow(v->window);
        return FALSE;
    }
    return TRUE;
}

static void home_cache_view(HOME_STATE *home) {
    QC_VIEW *v;
    HWND owner = home->window;
    MSG msg = {0};
    int got = 1;
    if (home->editingSource || home->guide || !IsWindowEnabled(owner) || !qc_view_verified(home)) return;
    v = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*v));
    if (!v) return;
    v->home = home;
    v->dpi = home_dpi;
    if (!qc_view_load(home, &v->data) || !qc_view_create(v, owner)) {
        home_status(home, L"无法读取当前本地缓存，请检查缓存文件及服务设置。");
    } else {
        EnableWindow(owner, FALSE);
        ShowWindow(v->window, SW_SHOW);
        SetFocus(v->data.count ? v->search : v->close);
        while (IsWindow(v->window) && (got = GetMessageW(&msg, NULL, 0, 0)) > 0) {
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_TAB && IsChild(v->window, msg.hwnd)) {
                HWND next = GetNextDlgTabItem(v->window, msg.hwnd, GetKeyState(VK_SHIFT) < 0);
                if (next) SetFocus(next);
            } else
                home_dispatch(v->window, NULL, &msg);
        }
        if (IsWindow(v->window)) DestroyWindow(v->window);
        if (!got) PostQuitMessage((int)msg.wParam);
        if (IsWindow(owner)) {
            EnableWindow(owner, TRUE);
            SetActiveWindow(owner);
            home_restore_focus(home, GetDlgItem(owner, HOME_CACHE));
        }
    }
    qc_view_clear(&v->data);
    qc_view_free(v, sizeof(*v));
}
