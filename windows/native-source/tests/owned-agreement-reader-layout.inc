/* Included in the first-party agreement matrix. Use real controls on the
   reader's private thread, without a provider or a browser process. */
static DWORD WINAPI owned_layout_reader(void *argument) {
    HOME_STATE *state = (HOME_STATE *)argument;
    WCHAR banner[950], body[1024];
    int i;
    lstrcpyW(banner, L"请阅读当前用户协议 · 版本 v1.0\r\n来源：https://fixture.invalid/");
    for (i = lstrlenW(banner); i < 900; ++i) banner[i] = L'a';
    lstrcpyW(banner + i, L"/source-end");
    for (i = 0; i < 1000; ++i) body[i] = i % 8 == 7 ? L'\n' : L'x';
    lstrcpyW(body + i, L"body-end");
    return ha_reader(state, banner, body, TRUE, FALSE);
}

static DWORD WINAPI owned_reverse_reader(void *argument) {
    /* Only this reader's private input queue sees Shift. No system input. */
    BYTE keys[256] = {0};
    keys[VK_SHIFT] = 0x80;
    if (!SetKeyboardState(keys)) return 2;
    return owned_layout_reader(argument);
}

static BOOL owned_reader_focus(DWORD tid, HWND target) {
    GUITHREADINFO info = { sizeof(info) };
    DWORD start = GetTickCount();
    do {
        if (GetGUIThreadInfo(tid, &info) && info.hwndFocus == target) return TRUE;
        Sleep(10);
    } while (GetTickCount() - start < 1500);
    return FALSE;
}

static BOOL owned_reader_key(HWND target, WPARAM key) {
    return target && PostMessageW(target, WM_KEYDOWN, key, 1) && PostMessageW(target, WM_KEYUP, key, 0xc0000001);
}

/* A read-only EDIT requests WM_CTLCOLORSTATIC, including when scrolling
   into recycled pixels. Test the real reader's brush and DC settings. */
static BOOL owned_reader_opaque(HWND edit) {
    HDC dc;
    HBRUSH brush;
    BOOL ok;
    if (!edit || !(GetWindowLongW(edit, GWL_STYLE) & ES_READONLY)) return FALSE;
    dc = CreateCompatibleDC(NULL);
    if (!dc) return FALSE;
    SetBkMode(dc, TRANSPARENT);
    SetBkColor(dc, GetSysColor(COLOR_WINDOW) ^ 0x00ffffff);
    brush = (HBRUSH)SendMessageW(GetParent(edit), WM_CTLCOLORSTATIC, (WPARAM)dc, (LPARAM)edit);
    ok = brush == GetSysColorBrush(COLOR_WINDOW) && GetBkMode(dc) == OPAQUE &&
        GetBkColor(dc) == GetSysColor(COLOR_WINDOW);
    DeleteDC(dc);
    return ok;
}

static BOOL owned_reader_page_to_end(HWND body) {
    SCROLLINFO scroll = { sizeof(scroll), SIF_RANGE | SIF_PAGE | SIF_POS };
    DWORD start = GetTickCount();
    while (GetScrollInfo(body, SB_VERT, &scroll) && scroll.nPage && GetTickCount() - start < 4000) {
        if (scroll.nPos + (int)scroll.nPage - 1 >= scroll.nMax) return scroll.nPos > 0;
        if (!owned_reader_key(body, VK_NEXT)) break;
        Sleep(25);
    }
    return FALSE;
}

static void owned_reader_keyboard(DWORD tid, HWND body, HWND accept) {
    HWND cancel = GetDlgItem(readerWindow, HA_CANCEL), source = GetDlgItem(readerWindow, HA_READER_SOURCE);
    SCROLLINFO scroll = { sizeof(scroll), SIF_RANGE | SIF_PAGE | SIF_POS };
    DWORD start, from = 0, to = 0;
    WCHAR first[96], text[96];
    check(owned_reader_focus(tid, cancel) && owned_reader_key(cancel, VK_TAB) && owned_reader_focus(tid, source)
        && owned_reader_key(source, VK_TAB) && owned_reader_focus(tid, body), "Tab reaches the read-only body via the long source");
    SendMessageW(body, EM_GETSEL, (WPARAM)&from, (LPARAM)&to);
    check(GetScrollInfo(body, SB_VERT, &scroll) && scroll.nPos == 0 && !from && !to && !IsWindowEnabled(accept),
        "focus alone neither selects the document nor jumps to the bottom");
    check(owned_reader_key(body, VK_TAB) && owned_reader_focus(tid, cancel)
        && owned_reader_key(cancel, VK_TAB) && owned_reader_focus(tid, source)
        && owned_reader_key(source, VK_TAB) && owned_reader_focus(tid, body), "Tab leaves the body and skips disabled consent");
    check(owned_reader_page_to_end(body), "Page Down reaches the last visible line");
    check(owned_reader_opaque(body), "scrolled agreement text repaints with an opaque window background");
    SendMessageW(readerWindow, WM_TIMER, 1, 0);
    GetDlgItemTextW(readerWindow, HA_READER_PROGRESS, first, ARRAYSIZE(first));
    Sleep(1100);
    GetDlgItemTextW(readerWindow, HA_READER_PROGRESS, text, ARRAYSIZE(text));
    check(first[0] && text[0] && lstrcmpW(text, first) && !IsWindowEnabled(accept),
        "remaining seconds update without granting early consent");
    Sleep(4200);
    check(IsWindowEnabled(accept) && owned_reader_key(body, VK_TAB) && owned_reader_focus(tid, cancel)
        && owned_reader_key(cancel, VK_TAB) && owned_reader_focus(tid, accept),
        "Tab can reach enabled consent after five seconds without activating it");
    check(owned_reader_key(accept, VK_TAB) && owned_reader_focus(tid, source)
        && owned_reader_key(source, VK_TAB) && owned_reader_focus(tid, body)
        && owned_reader_key(body, VK_PRIOR), "keyboard returns to the document and scrolls up");
    start = GetTickCount();
    while (IsWindowEnabled(accept) && GetTickCount() - start < 1000) Sleep(15);
    check(!IsWindowEnabled(accept), "Page Up disables consent immediately");
    check(owned_reader_page_to_end(body), "Page Down returns to the end");
    SendMessageW(readerWindow, WM_TIMER, 1, 0);
    GetDlgItemTextW(readerWindow, HA_READER_PROGRESS, text, ARRAYSIZE(text));
    check(!lstrcmpW(first, text) && !IsWindowEnabled(accept), "leaving the bottom resets the countdown");
    check(owned_reader_key(body, VK_ESCAPE), "Escape cancels the focused reader");
}

static void owned_agreement_reader_layout_tests(HOME_STATE *state) {
    static const struct { int width, height; DWORD dpi; } cases[] = {
        {800, 560, 144}, {390, 550, 144}, {480, 640, 168}
    };
    static const int ids[] = {HA_READER_HEADING, HA_READER_SOURCE, HA_BODY, HA_READER_PROGRESS, HA_CANCEL, HA_ACCEPT};
    int oldWidth = fixture_work_width, oldHeight = fixture_work_height;
    DWORD oldDpi = home_dpi, i, j, k;
    for (i = 0; i < ARRAYSIZE(cases); ++i) {
        DWORD tid, code = 99, started = GetTickCount();
        HANDLE thread;
        fixture_work_width = cases[i].width;
        fixture_work_height = cases[i].height;
        home_dpi = cases[i].dpi;
        readerWindow = NULL;
        thread = CreateThread(NULL, 0, i == 2 ? owned_reverse_reader : owned_layout_reader, state, 0, &tid);
        if (!thread) { check(FALSE, "agreement layout thread"); break; }
        while (!readerWindow && GetTickCount() - started < 4000) {
            EnumThreadWindows(tid, owned_reader_window, 0);
            Sleep(25);
        }
        if (readerWindow) {
            MONITORINFO monitor = { sizeof(monitor) };
            RECT frame, client = {0}, children[ARRAYSIZE(ids)], overlap;
            WCHAR text[1280];
            HWND body = GetDlgItem(readerWindow, HA_BODY);
            HWND accept = GetDlgItem(readerWindow, HA_ACCEPT);
            BOOL fits = test_get_monitor_info(MonitorFromWindow(readerWindow, MONITOR_DEFAULTTONEAREST), &monitor)
                && GetWindowRect(readerWindow, &frame) && GetClientRect(readerWindow, &client)
                && frame.left >= monitor.rcWork.left && frame.right <= monitor.rcWork.right
                && frame.top >= monitor.rcWork.top && frame.bottom <= monitor.rcWork.bottom;
            for (j = 0; fits && j < ARRAYSIZE(ids); ++j) {
                RECT *rect = &children[j];
                if (!GetWindowRect(GetDlgItem(readerWindow, ids[j]), rect)) { fits = FALSE; break; }
                MapWindowPoints(NULL, readerWindow, (POINT *)rect, 2);
                if (IsRectEmpty(rect) || rect->left < 0 || rect->top < 0 ||
                    rect->right > client.right || rect->bottom > client.bottom) fits = FALSE;
                for (k = 0; k < j; ++k) if (IntersectRect(&overlap, rect, &children[k])) fits = FALSE;
            }
            check(fits, "agreement source, body, countdown and both actions fit without overlap");
            check(owned_reader_opaque(body) && owned_reader_opaque(GetDlgItem(readerWindow, HA_READER_SOURCE)),
                "both scrollable reader fields use opaque text and the system window brush");
            j = (DWORD)GetDlgItemTextW(readerWindow, HA_READER_SOURCE, text, ARRAYSIZE(text));
            check(j > 850 && !lstrcmpW(text + j - 11, L"/source-end"), "long agreement source remains intact");
            j = (DWORD)GetWindowTextW(body, text, ARRAYSIZE(text));
            check(j > 1000 && !lstrcmpW(text + j - 8, L"body-end"), "agreement body remains intact");
            if (i == 1) owned_reader_keyboard(tid, body, accept);
            else {
                if (i == 2) {
                    HWND cancel = GetDlgItem(readerWindow, HA_CANCEL);
                    check(owned_reader_focus(tid, cancel) && owned_reader_key(cancel, VK_TAB) &&
                        owned_reader_focus(tid, body) && owned_reader_key(body, VK_TAB) &&
                        owned_reader_focus(tid, GetDlgItem(readerWindow, HA_READER_SOURCE)),
                        "Shift+Tab moves backwards through the document and source");
                }
                SendMessageW(readerWindow, WM_CLOSE, 0, 0);
            }
        } else InterlockedExchange(&state->agreementCancelled, 1);
        if (WaitForSingleObject(thread, 5000) != WAIT_OBJECT_0) ExitProcess(1);
        GetExitCodeThread(thread, &code);
        CloseHandle(thread);
        check(readerWindow && code == 0, "reader close cancels without consent");
        InterlockedExchange(&state->agreementCancelled, 0);
    }
    home_dpi = oldDpi;
    fixture_work_width = oldWidth;
    fixture_work_height = oldHeight;
}
