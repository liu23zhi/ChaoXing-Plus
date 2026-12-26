/* Local practice provides a simulation and a client test. The independent
   Windows open action takes just the selected file and applies no settings. */
#ifndef CX_HOME_LOCAL_EXAM_INC
#define CX_HOME_LOCAL_EXAM_INC

#include "practice-picker.inc"
#include "practice-page.inc"
#include "practice-webview2.inc"

#define HOME_SAMPLE_PAGE 1468
#define HOME_SAMPLE_SCAN 1466
#define HOME_SAMPLE_CONFIGURE 1460
#define HOME_SAMPLE_LAUNCH 1463
#define HOME_SAMPLE_LEAVE 1467
#define HOME_SAMPLE_SIM_HEADING 1461
#define HOME_SAMPLE_SIM_DESC 1462
#define HOME_SAMPLE_DIRECT_HEADING 1464
#define HOME_SAMPLE_CLIENT_TEXT 1471
#define HOME_SAMPLE_CONFIG_TEXT 1469
#define HOME_SAMPLE_DIVIDER 1472
#define HOME_SAMPLE_INJECT_TEXT 1473

typedef struct HOME_SAMPLE {
    const WCHAR *question, *choices[3];
    int correct;
    const char *payload;
} HOME_SAMPLE;

static const HOME_SAMPLE home_samples[] = {
    {L"下列哪个数是质数？", {L"9",L"11",L"15"}, 1,
        "{\"question\":\"下列哪个数是质数？\",\"options\":[\"9\",\"11\",\"15\"],\"type\":0}"},
    {L"一小时等于多少分钟？", {L"60",L"90",L"100"}, 0,
        "{\"question\":\"一小时等于多少分钟？\",\"options\":[\"60\",\"90\",\"100\"],\"type\":0}"},
    {L"水的化学式是什么？", {L"CO2",L"O2",L"H2O"}, 2,
        "{\"question\":\"水的化学式是什么？\",\"options\":[\"CO2\",\"O2\",\"H2O\"],\"type\":0}"},
    {L"7 × 8 等于多少？", {L"48",L"54",L"56"}, 2,
        "{\"question\":\"7 × 8 等于多少？\",\"options\":[\"48\",\"54\",\"56\"],\"type\":0}"},
    {L"地球的天然卫星是哪一个？", {L"月球",L"火星",L"太阳"}, 0,
        "{\"question\":\"地球的天然卫星是哪一个？\",\"options\":[\"月球\",\"火星\",\"太阳\"],\"type\":0}"},
    {L"一个三角形有几条边？", {L"2",L"3",L"4"}, 1,
        "{\"question\":\"一个三角形有几条边？\",\"options\":[\"2\",\"3\",\"4\"],\"type\":0}"}
};
C_ASSERT(ARRAYSIZE(home_samples) == CX_PRACTICE_COUNT);

static BOOL home_local_sample_ready(HOME_STATE *home) {
    const HA_NATIVE_OWNER *owner = &home->admittedOwner;
    return home->localExam && home->examPage && home->ordinaryLayout && !home->closing
        && !cx_script_lease_active() && !home->config->scriptIdentity[0] && !home->config->autoStartExam
        && !home->config->verifiedExam.token[0] && home->deviceInitialized && !home_notice_changed(home) && !home_agreement_withdrawal_held(home)
        && cx_ordinary_personal_token(owner->key) && home_ordinary_config_matches(owner,home->config)
        && cx_test_network(owner->base) != CX_PUBLIC;
}

static BOOL home_sample_result(const CX_ADAPTER_REPLY *reply, WCHAR *out, DWORD cap, const HOME_SAMPLE *sample, int *choice) {
    JT tokens[512];
    WCHAR answer[128];
    int obj, best, i;
    if (choice) *choice = CX_PRACTICE_MISS;
    if (reply->status != 200 || !ha_object(reply,tokens,ARRAYSIZE(tokens))
        || jkey(reply->body,tokens,0,"error") >= 0) return FALSE;
    obj = jkey(reply->body,tokens,0,"answer");
    best = jkey(reply->body,tokens,obj,"bestAnswer");
    if (best >= 0 && tokens[best].type=='[' && tokens[best].count) {
        if (tokens[best].count != 1 || !jwstr(reply->body,tokens,best+1,answer,ARRAYSIZE(answer))) return FALSE;
    } else if (!jwstr(reply->body,tokens,jkey(reply->body,tokens,obj,"answerText"),answer,ARRAYSIZE(answer))) return FALSE;
    if (!answer[0]) return FALSE;
    for (obj=0;answer[obj];++obj) if (answer[obj]<32 || answer[obj]==127) return FALSE;
    /* The browser gets one option number, never text returned by the service. */
    if (sample && choice) {
        for (i = 0; i < 3; ++i) {
            if (!lstrcmpW(answer, sample->choices[i]) || (answer[0] == L'A'+i && !answer[1])) {
                *choice = i;
                break;
            }
        }
        if (*choice == CX_PRACTICE_MISS) return FALSE;
    }
    home_copy(out,cap,L"题库返回的答案为 ");
    home_append(out,cap,answer);
    return TRUE;
}

static BOOL home_sample_search(HOME_STATE *home) {
    const HA_NATIVE_OWNER *owner = &home->admittedOwner;
    CX_ADAPTER_REPLY reply = {0};
    DWORD index = home->pageQuery ? home->pageIndex : home->sampleIndex;
    const char *payload;
    char withPreference[384];
    BOOL ok = FALSE;
    home->pageAnswer = CX_PRACTICE_DENIED;
    home_copy(home->error, ARRAYSIZE(home->error), L"当前联测条件尚未满足，请确认协议、服务配置和设备状态。");
    if (!home_local_sample_ready(home) || index >= ARRAYSIZE(home_samples) ||
        !home_ordinary_owner_current(home) || ha_cancelled(home)) {
        if (home_notice_changed(home))
            home_copy(home->error, ARRAYSIZE(home->error), L"协议已更新，请返回重新签署。未发送题目。");
        return FALSE;
    }
    payload = home_samples[index].payload;
    if (home->pageQuery) {
        int n = lstrlenA(payload);
        if (n <= 0 || n > (int)sizeof(withPreference)-32 || payload[n-1] != '}') return FALSE;
        CopyMemory(withPreference, payload, n-1);
        lstrcpyA(withPreference+n-1, home->pageDeep ? ",\"deepThinking\":true}" : ",\"deepThinking\":false}");
        payload = withPreference;
    }
    if (cx_adapter_practice_question(owner->base, owner->key, owner->device, payload, &reply)
        && !ha_cancelled(home) && !home_notice_changed(home)) {
        ok = home_sample_result(&reply, home->error, ARRAYSIZE(home->error), &home_samples[index], &home->pageAnswer);
        if (!ok) {
            if (reply.status == 401 || reply.status == 403) home->pageAnswer = CX_PRACTICE_DENIED;
            else if (reply.status != 200 && reply.status != 404) home->pageAnswer = CX_PRACTICE_BUSY;
            home_copy(home->error, ARRAYSIZE(home->error), home->pageAnswer == CX_PRACTICE_DENIED
                ? L"当前授权不可用，请返回检查服务配置、协议与设备状态。"
                : L"未获取到匹配的答案，请核对题库中的示例题。");
        }
    } else {
        home->pageAnswer = CX_PRACTICE_BUSY;
        home_copy(home->error, ARRAYSIZE(home->error), L"测试请求未完成，请检查服务连接。");
    }
    ha_release(&reply);
    return ok;
}

static BOOL home_sample_deep(HOME_STATE *state) {
    char *data = HeapAlloc(GetProcessHeap(), 0, CX_OPTIONS_JSON_CAP);
    JT *tokens = HeapAlloc(GetProcessHeap(), 0, 8192*sizeof(JT));
    DWORD n = 0;
    BOOL deep = TRUE;
    if (data && tokens && home_build_settings(state, state->config, data, CX_OPTIONS_JSON_CAP, &n, NULL, 0)
        && jparse(data, (int)n, tokens, 8192) > 0 && tokens[0].type == '{') {
        int field = jkey(data, tokens, 0, "cx.new.study.deepThinking");
        if (field >= 0 && tokens[field].type == 'p') deep = jeq(data, tokens, field, "true");
    }
    if (data) { SecureZeroMemory(data, CX_OPTIONS_JSON_CAP); HeapFree(GetProcessHeap(), 0, data); }
    if (tokens) HeapFree(GetProcessHeap(), 0, tokens);
    return deep;
}

#include "practice-direct.inc"

typedef struct HOME_SIM_PREPARE {
    HWND owner;
    HANDLE thread, stop;
    WCHAR dataDir[CX_OPTIONS_PATH_CAP];
    WCHAR error[256];
} HOME_SIM_PREPARE;

static DWORD WINAPI home_sim_prepare_worker(void *context) {
    HOME_SIM_PREPARE *job = (HOME_SIM_PREPARE *)context;
    BOOL ok = cx_wv2_ensure_runtime(job->stop, job->dataDir, job->error, ARRAYSIZE(job->error));
    if (job->stop && WaitForSingleObject(job->stop, 0) == WAIT_OBJECT_0) ok = FALSE;
    PostMessageW(job->owner, HOME_SIM_PREPARE_DONE, ok ? 1 : 0, 0);
    return 0;
}

static BOOL home_sim_prepare_start(HOME_STATE *state) {
    HOME_SIM_PREPARE *job = (HOME_SIM_PREPARE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*job));
    if (!job) return FALSE;
    job->owner = state->window;
    home_copy(job->dataDir, ARRAYSIZE(job->dataDir), state->options->dataDir);
    job->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!job->stop || !(job->thread = CreateThread(NULL, 0, home_sim_prepare_worker, job, 0, NULL))) {
        if (job->stop) CloseHandle(job->stop);
        HeapFree(GetProcessHeap(), 0, job);
        return FALSE;
    }
    state->simPrepare = job;
    return TRUE;
}

static void home_practice_close(HOME_STATE *state) {
    HOME_SIM_PREPARE *job;
    if (!state) return;
    if (state->practiceWindow && IsWindow(state->practiceWindow))
        DestroyWindow(state->practiceWindow);
    state->practiceWindow = NULL;
    if (state->practicePage) cx_practice_stop(&state->practicePage);
    job = state->simPrepare;
    state->simPrepare = NULL;
    if (job) {
        if (job->stop) SetEvent(job->stop);
        if (job->thread) {
            if (WaitForSingleObject(job->thread, 20000) == WAIT_OBJECT_0) {
                CloseHandle(job->thread);
                if (job->stop) CloseHandle(job->stop);
                HeapFree(GetProcessHeap(), 0, job);
            }
            return; /* timed-out worker owns its memory and exits with the process */
        }
        if (job->stop) CloseHandle(job->stop);
        HeapFree(GetProcessHeap(), 0, job);
    }
}

static BOOL home_draw_local_panel(HOME_STATE *state, DRAWITEMSTRUCT *item) {
    RECT bounds;
    HDC dc;
    int saved;
    BOOL contrast;
    if (!item || item->CtlType != ODT_STATIC) return FALSE;
    if (item->CtlID != HOME_SAMPLE_CONFIG_TEXT && item->CtlID != HOME_SAMPLE_DIVIDER) return FALSE;
    dc = item->hDC;
    saved = SaveDC(dc);
    bounds = item->rcItem;
    contrast = cx_ui_contrast();
    FillRect(dc, &bounds, GetSysColorBrush(COLOR_WINDOW));
    if (item->CtlID == HOME_SAMPLE_CONFIG_TEXT) {
        WCHAR text[640];
        RECT line;
        cx_ui_round(dc, &bounds, contrast ? GetSysColor(COLOR_WINDOW) : CX_UI_SOFT,
            contrast ? CX_UI_TEXT : CX_UI_LINE, home_px(8));
        GetWindowTextW(item->hwndItem, text, ARRAYSIZE(text));
        if (state->font) SelectObject(dc, state->font);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, contrast ? GetSysColor(COLOR_WINDOWTEXT) : CX_UI_TEXT);
        line = bounds;
        line.left += home_px(14);
        line.right -= home_px(14);
        DrawTextW(dc, text, -1, &line, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    } else {
        RECT line = bounds;
        line.top = (bounds.top + bounds.bottom - max(1, home_px(1))) / 2;
        line.bottom = line.top + max(1, home_px(1));
        cx_ui_fill(dc, &line, contrast ? GetSysColor(COLOR_GRAYTEXT) : CX_UI_LINE);
    }
    if (saved) RestoreDC(dc, saved);
    return TRUE;
}

static void home_local_layout(HOME_STATE *home, int margin, int width) {
    HWND window = home->window;
    HOME_VIEW *view = &home->scriptView;
    static const HOME_CELL directActions[] = {
        {HOME_SAMPLE_SCAN, 0, 0, 1, FALSE}, {HOME_SAMPLE_CONFIGURE, 0, 0, 1, FALSE}
    };
    int y, button, gap = home_px(10);
    y = home_view_text(window, view, HOME_SCRIPT_HEADING, margin, margin, width, home_px(32)) + home_px(6);
    y = home_view_text(window, view, HOME_SCRIPT_DESCRIPTION, margin, y, width, home_px(34)) + home_px(16);
    y = home_view_text(window, view, HOME_SAMPLE_SIM_HEADING, margin, y, width, home_px(24)) + home_px(4);
    y = home_view_text(window, view, HOME_SAMPLE_SIM_DESC, margin, y, width, home_px(38)) + home_px(10);
    button = min(width, home_px(190));
    home_place(window, view, HOME_SAMPLE_PAGE, margin, y, button, home_px(42));
    y += home_px(54);
    y = home_view_text(window, view, HOME_SAMPLE_DIRECT_HEADING, margin, y, width, home_px(24)) + home_px(6);
    y = home_view_text(window, view, HOME_SAMPLE_CLIENT_TEXT, margin, y, width, home_px(28)) + home_px(4);
    y = home_view_text(window, view, HOME_SAMPLE_INJECT_TEXT, margin, y, width, home_px(26)) + home_px(6);
    y = home_view_grid(window, view, margin, y, width, width >= home_px(400) ? 2 : 1, home_px(40),
        directActions, ARRAYSIZE(directActions)) + home_px(2);
    y = home_view_text(window, view, HOME_SAMPLE_CONFIG_TEXT, margin, y, width, home_px(44)) + home_px(10);
    button = min(width, home_px(150));
    home_place(window, view, HOME_SAMPLE_LAUNCH, margin, y, button, home_px(42));
    y += home_px(42) + gap;
    y = home_view_text(window, view, HOME_EXAM_STATUS, margin, y, width, home_px(34)) + home_px(4);
    home_place(window, view, HOME_SAMPLE_DIVIDER, margin, y, width, max(1, home_px(1)));
    y += max(1, home_px(1)) + home_px(14);
    y = home_view_text(window, view, HOME_SCRIPT_NOTICE, margin, y, width, home_px(34)) + home_px(10);
    button = min(width, home_px(150));
    home_place(window, view, HOME_SAMPLE_LEAVE, margin, y, button, home_px(38));
    y += home_px(38) + gap;
    view->height = y + margin;
    home_scroll_to(window, view, view->offset);
}

static void home_local_refresh(HOME_STATE *state) {
    WCHAR line[640], summary[320];
    if (!state || !state->localExam) return;
    if (state->directClientPath[0]) {
        wsprintfW(line, L"客户端：%s", state->directClientPath);
        SetDlgItemTextW(state->window, HOME_SAMPLE_CLIENT_TEXT, line);
    } else {
        SetDlgItemTextW(state->window, HOME_SAMPLE_CLIENT_TEXT, L"客户端：尚未选择 CXExam.exe");
    }
    if (pp_inject_mode_index(state->directInjectMode) == 2) {
        WCHAR carrier[48];
        pp_proxy_carrier_text(state->directProxyCarrier, carrier, ARRAYSIZE(carrier));
        wsprintfW(line, L"注入方式：%s · 代理载体：%s", pp_inject_label(state->directInjectMode), carrier);
    } else {
        wsprintfW(line, L"注入方式：%s", pp_inject_label(state->directInjectMode));
    }
    SetDlgItemTextW(state->window, HOME_SAMPLE_INJECT_TEXT, line);
    home_direct_interaction_summary(&state->directPractice, summary, ARRAYSIZE(summary));
    if (home_direct_credential(state) == 0)
        home_append(summary, ARRAYSIZE(summary), L" · 注入时冻结答题");
    wsprintfW(line, L"交互设置：%s", summary);
    SetDlgItemTextW(state->window, HOME_SAMPLE_CONFIG_TEXT, line);
    InvalidateRect(GetDlgItem(state->window, HOME_SAMPLE_CONFIG_TEXT), NULL, TRUE);
    home_script_layout(state);
}

static HWND home_local_static(HOME_STATE *state, const WCHAR *text, DWORD style, int id, BOOL heading) {
    HWND control = home_control(0, L"STATIC", text, WS_CHILD | WS_VISIBLE | style | SS_EDITCONTROL,
        0, 0, 0, 0, state->window, id);
    if (control && heading && state->sectionFont) SendMessageW(control, WM_SETFONT, (WPARAM)state->sectionFont, FALSE);
    return control;
}

static void home_local_create(HOME_STATE *state) {
    HWND window = state->window, button;
    DWORD i;
    static const struct { int id; const WCHAR *text; int role; } buttons[] = {
        {HOME_SAMPLE_PAGE, L"打开模拟页", CX_UI_PRIMARY},
        {HOME_SAMPLE_SCAN, L"扫描 CXExam.exe", CX_UI_SECONDARY},
        {HOME_SAMPLE_CONFIGURE, L"修改交互设置…", CX_UI_SECONDARY},
        {HOME_SAMPLE_LAUNCH, L"注入并启动", CX_UI_PRIMARY},
        {HOME_SAMPLE_LEAVE, L"返回脚本授权", CX_UI_SECONDARY}
    };
    home_local_static(state, L"模拟页", SS_NOPREFIX, HOME_SAMPLE_SIM_HEADING, TRUE);
    home_local_static(state, L"在程序内运行，不依赖浏览器。首次使用时会按需准备 WebView2 Runtime。可在页内调整答题模式、按键、面板显示和深度思考。",
        SS_NOPREFIX, HOME_SAMPLE_SIM_DESC, FALSE);
    home_local_static(state, L"直接启动", SS_NOPREFIX, HOME_SAMPLE_DIRECT_HEADING, TRUE);
    home_local_static(state, L"客户端：尚未选择 CXExam.exe", SS_NOPREFIX, HOME_SAMPLE_CLIENT_TEXT, FALSE);
    home_local_static(state, L"注入方式：自动（推荐）", SS_NOPREFIX, HOME_SAMPLE_INJECT_TEXT, FALSE);
    home_control(0, L"STATIC", L"交互设置：自动答题 · 面板一直显示 · 深度思考开启",
        WS_CHILD | WS_VISIBLE | SS_OWNERDRAW | SS_NOPREFIX, 0, 0, 0, 0, window, HOME_SAMPLE_CONFIG_TEXT);
    home_control(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_OWNERDRAW, 0, 0, 0, 0, window, HOME_SAMPLE_DIVIDER);
    for (i = 0; i < ARRAYSIZE(buttons); ++i) {
        button = home_control(0, L"BUTTON", buttons[i].text, WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, window, buttons[i].id);
        cx_ui_button(button, buttons[i].role);
    }
}

static void home_local_destroy(HOME_STATE *state) {
    static const int ids[] = {
        HOME_SAMPLE_SIM_HEADING, HOME_SAMPLE_SIM_DESC, HOME_SAMPLE_DIRECT_HEADING,
        HOME_SAMPLE_CLIENT_TEXT, HOME_SAMPLE_INJECT_TEXT, HOME_SAMPLE_CONFIG_TEXT, HOME_SAMPLE_DIVIDER, HOME_SAMPLE_PAGE,
        HOME_SAMPLE_SCAN, HOME_SAMPLE_CONFIGURE, HOME_SAMPLE_LAUNCH, HOME_SAMPLE_LEAVE
    };
    DWORD i;
    for (i = 0; i < ARRAYSIZE(ids); ++i) {
        HWND control = GetDlgItem(state->window, ids[i]);
        if (control) DestroyWindow(control);
    }
}

static void home_practice_reap(HOME_STATE *state) {
    if (state->practiceWindow && !IsWindow(state->practiceWindow)) {
        state->practiceWindow = NULL;
        if (state->practicePage) cx_practice_stop(&state->practicePage);
    }
}

static void home_open_practice_window(HOME_STATE *state) {
    BOOL linked;
    CX_PRACTICE_PAGE *page;
    CX_SIM_WINDOW *sim;
    WCHAR error[256] = {0};
    if (!state->localExam || state->closing || state->pagePrompt) return;
    if (state->options && state->options->noDiskWrite) {
        home_status(state, L"当前处于不落盘模式（--no-disk-write），模拟页需要写入 WebView2 缓存，已跳过。");
        return;
    }
    home_practice_reap(state);
    if (state->practiceWindow && IsWindow(state->practiceWindow)) {
        SetForegroundWindow(state->practiceWindow);
        return;
    }
    state->practiceWindow = NULL;
    linked = home_local_sample_ready(state);
    page = cx_practice_start(state->window, linked, home_sample_deep(state));
    if (!page) {
        home_status(state, L"无法创建本地模拟页，请关闭占用本地端口的程序后重试。");
        return;
    }
    sim = cx_sim_window_open(state->window, page, state->options->dataDir, &state->practiceWindow, error, ARRAYSIZE(error));
    if (!sim) {
        cx_practice_stop(&page);
        state->practiceWindow = NULL;
        home_status(state, error[0] ? error : L"无法打开模拟页。");
        return;
    }
    state->practicePage = page;
    home_status(state, linked ? L"模拟页已打开。可在页内开启题库联测，查询前需要确认。"
        : L"模拟页已打开，可在页内调整交互设置并测试。");
}

static void home_open_practice_page(HOME_STATE *state) {
    if (!state->localExam || state->closing || state->worker || state->pagePrompt || cx_script_lease_active()) return;
    if (state->options && state->options->noDiskWrite) {
        home_status(state, L"当前处于不落盘模式（--no-disk-write），模拟页需要写入 WebView2 缓存，已跳过。");
        return;
    }
    home_practice_reap(state);
    if (state->practiceWindow && IsWindow(state->practiceWindow)) {
        SetForegroundWindow(state->practiceWindow);
        return;
    }
    state->practiceWindow = NULL;
    if (state->simPrepare) {
        home_status(state, L"正在准备 WebView2 Runtime，请稍候…");
        return;
    }
    if (!cx_wv2_runtime_installed()) {
        if (!home_sim_prepare_start(state)) {
            home_status(state, L"无法准备 WebView2 Runtime，请稍后重试。");
            return;
        }
        home_status(state, L"首次打开模拟页正在按需准备 WebView2 Runtime，请稍候…");
        return;
    }
    home_open_practice_window(state);
}

static void home_sim_prepare_done(HOME_STATE *state, BOOL ok) {
    HOME_SIM_PREPARE *job = state->simPrepare;
    WCHAR error[256] = {0};
    if (!job) return;
    state->simPrepare = NULL;
    if (job->thread) { WaitForSingleObject(job->thread, INFINITE); CloseHandle(job->thread); }
    if (job->stop) CloseHandle(job->stop);
    if (!ok) home_copy(error, ARRAYSIZE(error), job->error);
    HeapFree(GetProcessHeap(), 0, job);
    if (state->closing || !state->localExam) return;
    if (!ok) {
        home_status(state, error[0] ? error : L"WebView2 Runtime 准备未完成，请稍后重试。");
        return;
    }
    home_open_practice_window(state);
}

static void home_sim_window_closed(HOME_STATE *state, LONG pageId) {
    if (state->practicePage && state->practicePage->id == pageId) {
        cx_practice_stop(&state->practicePage);
        state->practiceWindow = NULL;
        if (state->localExam && !state->closing)
            home_status(state, L"模拟页已关闭。");
    }
}

static void home_direct_scan(HOME_STATE *state, BOOL forLaunch) {
    WCHAR path[MAX_PATH];
    if (!state->localExam || state->closing || state->worker || state->pagePrompt) return;
    if (!home_practice_picker(state->window, path, ARRAYSIZE(path),
            state->directInjectMode, ARRAYSIZE(state->directInjectMode),
            state->directProxyCarrier, ARRAYSIZE(state->directProxyCarrier), forLaunch)) {
        home_status(state, state->directClientPath[0] ? L"已取消，保留原先选择的客户端。" : L"未选择客户端，可随时重新扫描。");
        return;
    }
    if (!state->localExam || state->closing) return;
    if (!home_practice_client_path(path)) {
        home_status(state, L"所选程序路径无效，请重新选择本机 CXExam.exe。");
        return;
    }
    home_copy(state->directClientPath, ARRAYSIZE(state->directClientPath), path);
    if (!forLaunch) home_status(state, L"已选择客户端。");
    home_local_refresh(state);
}

static void home_direct_configure(HOME_STATE *state) {
    if (!state->localExam || state->closing || state->worker || state->pagePrompt) return;
    if (home_direct_settings_dialog(state->window, &state->directPractice)) {
        home_status(state, L"交互设置已更新，将在下一次直接启动时注入。");
        home_local_refresh(state);
    }
}

static void home_direct_execute(HOME_STATE *state, CX_HOME_CONFIG *launchConfig, CX_OPTIONS *launchOptions, int credential) {
    char *settings;
    DWORD length = 0;
    BOOL completed;
    if (!state->examRun || state->closing) return;
    if (credential == 2 && !cx_script_lease_valid()) {
        home_status(state, L"脚本短期授权已失效，请返回脚本授权重新获取。");
        return;
    }
    settings = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_OPTIONS_JSON_CAP);
    if (!settings) { home_status(state, L"直接启动内存不足。"); return; }
    state->error[0] = 0;
    if (!home_build_settings(state, launchConfig, settings, CX_OPTIONS_JSON_CAP, &length, state->error, 512)) {
        home_status(state, state->error[0] ? state->error : L"无法生成直接启动设置。");
        goto done;
    }
    if (length >= 2 && !home_apply_typed_settings(launchOptions, settings, length, state->error, 512)) {
        home_status(state, state->error[0] ? state->error : L"直接启动设置无效。");
        goto done;
    }
    if (state->closing || (credential == 2 && !cx_script_lease_valid())) {
        home_status(state, L"脚本短期授权已失效，请返回脚本授权重新获取。");
        goto done;
    }
    ShowWindow(state->window, SW_HIDE);
    completed = state->examRun(launchOptions, state->error, 512);
    if (launchOptions->selfDestructCompleted) {
        SendMessageW(state->window, WM_CLOSE, 0, 0);
        goto done;
    }
    ShowWindow(state->window, SW_SHOW);
    SetForegroundWindow(state->window);
    home_status(state, state->error[0] ? state->error : completed ? L"实机测试已结束。" : L"实机测试未完成。");
    if (state->localExam) home_local_refresh(state);
done:
    if (settings) { SecureZeroMemory(settings, CX_OPTIONS_JSON_CAP); HeapFree(GetProcessHeap(), 0, settings); }
}

static void home_direct_launch(HOME_STATE *state) {
    CX_HOME_CONFIG *launchConfig = NULL;
    CX_OPTIONS *launchOptions = NULL;
    WCHAR error[512] = {0};
    int credential;
    if (!state->localExam || state->closing || state->worker || state->pagePrompt) return;
    if (!state->directClientPath[0]) {
        home_direct_scan(state, TRUE);
        if (!state->directClientPath[0] || state->closing || !state->localExam) return;
    }
    if (!home_practice_client_path(state->directClientPath)) {
        SecureZeroMemory(state->directClientPath, sizeof(state->directClientPath));
        home_status(state, L"所选客户端已不可用，请重新扫描 CXExam.exe。");
        home_local_refresh(state);
        return;
    }
    if (!home_direct_interaction_validate(&state->directPractice, error, ARRAYSIZE(error))) {
        home_status(state, error);
        return;
    }
    launchConfig = (CX_HOME_CONFIG *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*launchConfig));
    launchOptions = (CX_OPTIONS *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*launchOptions));
    if (!launchConfig || !launchOptions) {
        home_status(state, L"直接启动内存不足。");
        goto done;
    }
    credential = home_direct_prepare(state, &state->directPractice, state->directClientPath,
        launchConfig, launchOptions, error, ARRAYSIZE(error));
    if (credential < 0) {
        home_status(state, error[0] ? error : L"当前无法准备直接启动。");
        goto done;
    }
    home_practice_close(state); /* only one local test surface at a time */
    home_direct_execute(state, launchConfig, launchOptions, credential);
done:
    if (launchConfig) { SecureZeroMemory(launchConfig, sizeof(*launchConfig)); HeapFree(GetProcessHeap(), 0, launchConfig); }
    if (launchOptions) { SecureZeroMemory(launchOptions, sizeof(*launchOptions)); HeapFree(GetProcessHeap(), 0, launchOptions); }
}

static void home_set_local_exam(HOME_STATE *state, BOOL active) {
    HWND window = state->window;
    if (!state->examPage || !state->ordinaryLayout || state->closing || state->worker || cx_script_lease_active()
        || state->config->scriptIdentity[0] || state->config->autoStartExam || state->localExam == active) return;
    state->titleClicks = 0; state->localExam = active; state->sampleIndex = 0;
    state->scriptView.offset = 0;
    if (active) {
        if (!pp_inject_mode_valid(state->directInjectMode))
            lstrcpynW(state->directInjectMode, CX_PRACTICE_INJECT_MODE_AUTO, ARRAYSIZE(state->directInjectMode));
        if (!pp_proxy_carrier_valid(state->directProxyCarrier))
            lstrcpynW(state->directProxyCarrier, CX_PRACTICE_PROXY_CARRIER_AUTO, ARRAYSIZE(state->directProxyCarrier));
        if (!state->directPracticeReady) {
            home_direct_interaction_defaults(state, &state->directPractice);
            state->directPracticeReady = TRUE;
        }
        if (!state->directPractice.answerKey[0])
            lstrcpynW(state->directPractice.answerKey, CX_PRACTICE_DEFAULT_ANSWER_KEY, ARRAYSIZE(state->directPractice.answerKey));
        if (!state->directPractice.panelKey[0])
            lstrcpynW(state->directPractice.panelKey, CX_PRACTICE_DEFAULT_PANEL_KEY, ARRAYSIZE(state->directPractice.panelKey));
        if (state->directPractice.count < 1 || state->directPractice.count > CX_PRACTICE_MAX_MANUAL_COUNT)
            state->directPractice.count = 1;
        { static const int original[] = { HOME_SCRIPT_LABEL, HOME_SCRIPT_URL, HOME_SCRIPT_CHECK, HOME_EXAM_BACK, HOME_EXAM_START };
          DWORD i; for (i = 0; i < ARRAYSIZE(original); ++i) ShowWindow(GetDlgItem(window, original[i]), SW_HIDE); }
        SetWindowTextW(window, L"考试客户端 · 本地测试");
        SetDlgItemTextW(window, HOME_SCRIPT_HEADING, L"考试客户端 · 本地测试");
        SetDlgItemTextW(window, HOME_SCRIPT_DESCRIPTION,
            L"在程序内打开模拟页验证悬浮面板和答题，或扫描本机 CXExam.exe 并注入交互设置进行实机测试。");
        SetDlgItemTextW(window, HOME_SCRIPT_NOTICE,
            L"模拟页关闭后即停止本地服务。直接启动的注入方式和交互设置仅用于本次实机测试，不修改已保存的配置。");
        SetWindowPos(window, NULL, 0, 0, home_px(760), home_px(680), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        home_fit_work_area(window, NULL);
        home_local_create(state);
        home_local_refresh(state);
        home_status(state, L"选择「打开模拟页」在程序内验证，或选择「注入并启动」进行实机测试。");
        SetFocus(GetDlgItem(window, HOME_SAMPLE_PAGE));
    } else {
        home_practice_close(state);
        home_local_destroy(state);
        { static const int original[] = { HOME_SCRIPT_LABEL, HOME_SCRIPT_URL, HOME_SCRIPT_CHECK, HOME_EXAM_BACK, HOME_EXAM_START };
          DWORD i; for (i = 0; i < ARRAYSIZE(original); ++i) ShowWindow(GetDlgItem(window, original[i]), SW_SHOWNA); }
        SetWindowPos(window, NULL, 0, 0, home_px(706), home_px(392), SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        home_fit_work_area(window, NULL);
        SetWindowTextW(window, L"考试客户端 · 脚本授权");
        SetDlgItemTextW(window, HOME_SCRIPT_HEADING, L"考试客户端");
        SetDlgItemTextW(window, HOME_SCRIPT_DESCRIPTION, L"检查地址只会读取脚本状态。点击启动后才会获取运行授权。");
        SetDlgItemTextW(window, HOME_SCRIPT_LABEL, L"脚本地址或命令");
        SetDlgItemTextW(window, HOME_SCRIPT_NOTICE, L"诊断回传按创建脚本时签收的协议和管理员策略自动执行，不包含题目、答案或页面内容。");
        home_status(state, L"请使用创建时已签署协议的脚本指令。启动时将核验短期访问令牌。");
        SetFocus(GetDlgItem(window, HOME_SCRIPT_URL));
    }
}

#endif
