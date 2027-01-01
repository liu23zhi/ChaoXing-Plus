/* Captured from the project's registerOrdinaryQuestionCache with the synthetic
   qc_service/qc_token in this fixture, then cleared in the same worker. */
static const char qc_view_fixture[] =
    "rfJV7en0yvPpbQGsY9v-lFtb6nfSbUs7ozOSJ4xb9qT_mdtAq6JxEiYeCiqtmJoDM3RJ2eKTf9JcHtwBpW1gtYBmpG"
    "MBH_RslviqpCMeUpxyufBeWlkjn0EO2YKaNExZaVHKWnW0Q_Y9JiVq8Xc7Kia5_NUsetNX_8Jf90xtyxJArqfLmOn5"
    "TQIrOK4ABC-t292Y2VXOd4ha3bJYg3y4AJuJpUijTN-PaFyh3zW3o3jaBgLLyIIECtbKkNH6dccTvr7BJEyJuZegeJ"
    "8XgIh-EeR2tFYwve_gMDXlJabsz1JNPt4BZNSOynyBbz5PIg3EXkLrPCJM5oMKye-Z99IqwofSUKnzZZiJuRrCg_74"
    "gPNcQ30O5jPcekjXA7ZjUswRkbOfcxQ";
static const char qc_view_cleared[] =
    "oQFldONIH2sBUrO04CZLYNACFc3Lf2K6fhq5tV7_YQi5YObhzRhZlccJIvC-zZr6osKgOtwCExHeHfLGmVXk_FZRLr"
    "fJTfBp7q5IGP7e4FUK8XFRIctPpaZRig";

static BOOL qc_view_bounds(QC_VIEW *view) {
    static const int controls[] = {QC_VIEW_HEADING, QC_VIEW_NOTE, QC_VIEW_SEARCH_LABEL, QC_VIEW_SEARCH,
                                  QC_VIEW_CLEAR, QC_VIEW_LIST, QC_VIEW_DETAIL, IDCANCEL};
    RECT client, rects[ARRAYSIZE(controls)], overlap;
    DWORD i, j;
    if (!GetClientRect(view->window, &client)) return FALSE;
    for (i = 0; i < ARRAYSIZE(controls); ++i) {
        HWND control = GetDlgItem(view->window, controls[i]);
        if (!control) return FALSE;
        rects[i] = home_child_rect(view->window, control);
        if (rects[i].left < 0 || rects[i].top < 0 || rects[i].right > client.right || rects[i].bottom > client.bottom ||
            rects[i].right <= rects[i].left || rects[i].bottom <= rects[i].top)
            return FALSE;
        for (j = 0; j < i; ++j)
            if (IntersectRect(&overlap, &rects[i], &rects[j])) return FALSE;
    }
    return TRUE;
}

static void owned_cache_view_tests(const WCHAR *dir, const WCHAR *path, CX_QUESTION_CACHE *pair) {
    static const WCHAR id[] = L"10345678-1234-4234-8234-123456789abc";
    static const WCHAR proof[] = L"agd_0123456789abcdefghijklmnopqrstuvwxyzABCDEFG";
    static const struct {
        UINT dpi;
        int width, height;
    } sizes[] = {{96, 780, 536}, {144, 390, 550}, {168, 480, 640}, {192, 800, 560}};
    QC_TEST_HOST *host = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*host));
    QC_VIEW *v = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*v));
    HOME_STATE *home;
    HA_NATIVE_OWNER *owner;
    WCHAR text[256];
    char digest[65], cleared[65];
    HWND button;
    DWORD i, requests = networkCalls, starts = browserStarts;
    if (!host || !v) ExitProcess(36);
    qc_test_init(host, dir);
    home = &host->home;
    owner = &home->admittedOwner;
    home->config = &home->pendingConfig;
    cx_home_config_init(home->config);
    home->window = CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPED, 0, 0, 800, 600, NULL, NULL, home_instance, NULL);
    button = home_control(0, L"BUTTON", L"查看本地缓存", WS_CHILD | WS_DISABLED, 0, 0, 0, 0, home->window, HOME_CACHE);
    if (!home->window || !button) ExitProcess(36);
    home_copy(home->config->adapterBaseUrl, CX_HOME_ADAPTER_URL_CAP, qc_service);
    home_copy(home->config->apiKey, CX_HOME_API_KEY_CAP, qc_token);
    v->home = home;
    home_cache_button(home, TRUE, TRUE);
    check(!IsWindowEnabled(button) && !qc_view_load(home, &v->data),
          "a configured credential alone cannot open the local cache");
    *owner = host->scope.owner;
    lstrcpyW(owner->device, id);
    lstrcpyW(owner->logicalDevice, id);
    lstrcpyW(home->deviceId, id);
    lstrcpyW(owner->proof, proof);
    lstrcpyA(owner->version, "v1.0");
    lstrcpyA(owner->hash, CX_AUTO_DIAGNOSTIC_HASH);
    lstrcpyA(owner->epoch, "1");
    home->deviceInitialized = TRUE;
    home_cache_button(home, TRUE, TRUE);
    check(IsWindowEnabled(button) && !home->sessions && qc_view_load(home, &v->data) && !v->data.count &&
              GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES,
          "an admitted host can view an empty partition without a browser or creating a file");
    /* Mirror HOME_OPERATION_DONE after signing without a token and then
       verifying a personal token. Only the admitted owner keeps the key. */
    owner->deviceOnly = TRUE;
    lstrcpyA(owner->hash, CX_BROWSER_NOTICE_HASH);
    home->agreementOwner = *owner;
    SecureZeroMemory(home->agreementOwner.key, sizeof(home->agreementOwner.key));
    home_cache_button(home, TRUE, TRUE);
    check(IsWindowEnabled(button) && !home_ready_same_scope(owner, &home->agreementOwner) &&
              qc_view_load(home, &v->data) && !v->data.count,
          "a device-only signature and separate business verification allow local viewing");
    home->deviceInitialized = FALSE;
    check(!qc_view_load(home, &v->data), "the same device receipt without admission is insufficient");
    home->deviceInitialized = TRUE;
    lstrcpyA(home->agreementOwner.epoch, "2");
    check(!qc_view_load(home, &v->data), "a newer receipt needs matching business verification");
    lstrcpyA(home->agreementOwner.epoch, "1");
    home->deviceQuotaFailed = TRUE;
    home_cache_button(home, TRUE, FALSE);
    check(!IsWindowEnabled(button) && !qc_view_load(home, &v->data), "failed verification disables the reader");
    home->deviceQuotaFailed = FALSE;
    home->options->noDiskWrite = TRUE;
    check(!qc_view_load(home, &v->data), "no-disk mode cannot read persistent questions");
    home->options->noDiskWrite = FALSE;
    home->examPage = TRUE;
    check(!qc_view_load(home, &v->data), "exam mode does not expose the ordinary cache reader");
    home->examPage = FALSE;
    lstrcpyW(home->config->settingsJson, L"{\"cx.new.study.enableLocalQuestionCache\":false}");
    home_cache_button(home, TRUE, TRUE);
    check(!IsWindowEnabled(button) && !qc_view_load(home, &v->data),
          "disabled local caching hides the saved questions");
    lstrcpyW(home->config->settingsJson, L"{\"cx.new.study.enableLocalQuestionCache\":true}");
    home_cache_button(home, TRUE, TRUE);
    if (!cx_adapter_agreement_sha256((const BYTE *)qc_view_fixture, sizeof(qc_view_fixture) - 1, digest) ||
        !cx_adapter_agreement_sha256((const BYTE *)qc_view_cleared, sizeof(qc_view_cleared) - 1, cleared) ||
        !qc_test_call(host, pair, CX_QC_EMPTY, qc_view_fixture, digest, ""))
        ExitProcess(37);
    check(IsWindowEnabled(button) && qc_view_load(home, &v->data) && v->data.count == 2,
          "BCrypt authenticated a WebCrypto snapshot from the same verified service and token");
    if (v->data.count != 2) ExitProcess(38);
    check(script_text_contains(v->data.row[0], L"中文缓存题目") &&
              script_text_contains(v->data.row[0], L"第一行\r\n第二行 \xd83d\xde42") &&
              script_text_contains(v->data.row[0], L"深度思考") && script_text_contains(v->data.row[0], L"离线夹具") &&
              !script_text_contains(v->data.row[0], qc_token) && !script_text_contains(v->data.row[0], proof),
          "Chinese, surrogate pairs, multiline answers and mode survive without exposing credentials");
    for (i = 0; i < ARRAYSIZE(sizes); ++i) {
        v->dpi = sizes[i].dpi;
        if (!qc_view_create(v, home->window)) ExitProcess(39);
        SetWindowPos(v->window, NULL, 0, 0, sizes[i].width, sizes[i].height,
                     SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER);
        check(qc_view_bounds(v) && SendMessageW(v->list, LB_GETCOUNT, 0, 0) == 2 &&
                  (GetWindowLongW(v->detail, GWL_STYLE) & ES_READONLY),
              "read-only cache controls fit desktop and narrow high-DPI frames");
        SendMessageW(v->list, LB_SETCURSEL, 1, 0);
        SendMessageW(v->window, WM_COMMAND, MAKEWPARAM(QC_VIEW_LIST, LBN_SELCHANGE), (LPARAM)v->list);
        GetWindowTextW(v->detail, text, ARRAYSIZE(text));
        check(script_text_contains(text, L"样例二") && script_text_contains(text, L"第二条答案") &&
                  script_text_contains(text, L"苹果") && script_text_contains(text, L"橙子"),
              "selecting a row updates the answer without another request");
        SetWindowTextW(v->search, L"第二条答案");
        GetWindowTextW(v->detail, text, ARRAYSIZE(text));
        check(SendMessageW(v->list, LB_GETCOUNT, 0, 0) == 1 && qc_view_selected(v) == 1 &&
                  script_text_contains(text, L"样例二") && IsWindowEnabled(v->clear),
              "filtering by answer preserves source row rather than the visible list position");
        SetWindowTextW(v->search, L"橙子");
        check(qc_view_selected(v) == 1, "local filtering includes options");
        SendMessageW(v->clear, BM_CLICK, 0, 0);
        check(!GetWindowTextLengthW(v->search) && !SendMessageW(v->search, EM_CANUNDO, 0, 0) &&
                  !IsWindowEnabled(v->clear) && SendMessageW(v->list, LB_GETCOUNT, 0, 0) == 2 &&
                  qc_view_selected(v) == 1,
              "clearing a filter restores the selected item without retaining search history");
        SetWindowTextW(v->search, L"no such cached question");
        GetWindowTextW(v->detail, text, ARRAYSIZE(text));
        check(SendMessageW(v->list, LB_GETCOUNT, 0, 0) == 0 && script_text_contains(text, L"没有匹配") &&
                  !script_text_contains(text, L"第二条答案"), "empty results never display the previous answer");
        SetWindowTextW(v->search, L"中文缓存");
        GetWindowTextW(v->detail, text, ARRAYSIZE(text));
        check(qc_view_selected(v) == 0 && script_text_contains(text, L"第一行"),
              "editing a search after no matches restores only the matching question");
        if (i == 0) {
            WCHAR *longText = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 70001 * sizeof(WCHAR));
            int j;
            if (!longText) ExitProcess(39);
            for (j = 0; j < 70000; ++j)
                longText[j] = j % 38 == 37 ? L' ' : L'字';
            check(SetWindowTextW(v->detail, longText) && GetWindowTextLengthW(v->detail) == 70000,
                  "a long answer is readable beyond the default 64 KiB control boundary");
            qc_view_free(longText, 70001 * sizeof(WCHAR));
            SendMessageW(v->window, WM_COMMAND, IDCANCEL, 0);
        } else {
            home->agreementWithdrawalHold = 1;
            SendMessageW(v->window, WM_TIMER, 1, 0);
            home->agreementWithdrawalHold = 0;
        }
        check(!IsWindow(v->window), "cancel or withdrawal closes the cache viewer");
    }
    qc_view_clear(&v->data);
    check(qc_test_call(host, pair, CX_QC_EMPTY, "", digest, qc_view_fixture),
          "viewing does not overwrite the sealed cache");
    lstrcpyW(home->config->apiKey, L"tk_changed");
    check(!qc_view_load(home, &v->data), "a changed credential requires new verification");
    lstrcpyW(owner->key, L"tk_changed");
    check(!qc_view_unpack(owner, pair + 1, &v->data) && !v->data.text,
          "a mismatched partition key reveals no plaintext");
    lstrcpyW(home->config->apiKey, qc_token);
    lstrcpyW(owner->key, qc_token);
    pair[1].payload[20] = pair[1].payload[20] == 'Z' ? 'A' : 'Z';
    check(!qc_view_unpack(owner, pair + 1, &v->data) && !v->data.text,
          "a modified authenticated packet reveals no plaintext");
    check(qc_test_call(host, pair, digest, qc_view_cleared, cleared, "") && qc_view_load(home, &v->data) &&
              !v->data.count,
          "a cleared generation displays no historical answers");
    check(requests == networkCalls && starts == browserStarts, "cache viewer triggered no network or browser startup");
    DestroyWindow(home->window);
    qc_view_clear(&v->data);
    qc_view_free(v, sizeof(*v));
    qc_view_free(host, sizeof(*host));
    if (!DeleteFileW(path)) ExitProcess(40);
}
