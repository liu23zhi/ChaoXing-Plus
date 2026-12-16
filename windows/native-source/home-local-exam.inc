/* Local practice is a separate screen. It never manufactures an exam
   lease, changes the user's script, or passes a credential to another app. */
#include "practice-picker.inc"
#include "practice-page.inc"

#define HOME_SAMPLE_FIRST 1460
#define HOME_SAMPLE_CHECK 1463
#define HOME_SAMPLE_NEXT 1464
#define HOME_SAMPLE_QUERY 1465
#define HOME_SAMPLE_CLIENT 1466
#define HOME_SAMPLE_LEAVE 1467
#define HOME_SAMPLE_PAGE 1468
#define HOME_SAMPLE_SETUP 1469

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

static BOOL home_sample_can_verify(HOME_STATE *home) {
    return home_profile_signed(home) && !home->deviceInitialized && home->config->apiKey[0]
        && cx_test_network(home->config->adapterBaseUrl) != CX_PUBLIC;
}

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
    home_copy(home->error, ARRAYSIZE(home->error), L"请在多浏览器中签署当前协议并验证本机或局域网题库的个人访问令牌。");
    if (!home_local_sample_ready(home) || index >= ARRAYSIZE(home_samples) ||
        !home_ordinary_owner_current(home) || ha_cancelled(home)) {
        if (home_notice_changed(home))
            home_copy(home->error, ARRAYSIZE(home->error), L"协议已更新，请返回多浏览器重新签署。未发送题目。");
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
                ? L"当前授权不可用，请返回多浏览器重新核对协议和设备。"
                : L"未获取到匹配的答案，请核对本地题库中的示例题。");
        }
    } else {
        home->pageAnswer = CX_PRACTICE_BUSY;
        home_copy(home->error, ARRAYSIZE(home->error), L"测试请求未完成，请检查本机或局域网服务。");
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

static void home_open_practice_page(HOME_STATE *home) {
    BOOL linked = home_local_sample_ready(home);
    WCHAR error[128];
    CX_PRACTICE_PAGE *page;
    if (!home->localExam || home->closing || home->worker || home->pagePrompt || cx_script_lease_active()) return;
    page = cx_practice_start(home->window, linked, home_sample_deep(home));
    if (!page) {
        home_status(home, L"无法打开内置模拟页，请检查程序资源和本机回环网络。");
        return;
    }
    if (!cx_ordinary_open_website(home->window, page->url)) {
        cx_website_failure(error, GetLastError());
        cx_practice_stop(&page);
        home_status(home, error);
        return;
    }
    if (home->closing || !home->localExam || home->worker) { cx_practice_stop(&page); return; }
    cx_practice_stop(&home->practicePage);
    home->practicePage = page;
    home_status(home, linked ? L"模拟页已打开。选择题库联测后，请在本窗口确认查询。"
        : L"离线模拟页已打开，可以在浏览器中调整脚本交互设置。");
}

/* This is a normal local launch, with no parameters or session handoff. */
static void home_local_open_client(HOME_STATE *home) {
    WCHAR path[MAX_PATH], folder[MAX_PATH];
    DWORD n;
    STARTUPINFOW start = {0};
    PROCESS_INFORMATION process = {0};
    if (home->pagePrompt || home->closing || home->worker || !home_practice_picker(home->window, path, ARRAYSIZE(path))
        || home->closing || home->worker || !home->localExam || !home_practice_client_path(path)) return;
    n = (DWORD)lstrlenW(path);
    while (n && path[n-1] != L'\\') --n;
    if (n < 3 || n >= ARRAYSIZE(folder)) return;
    CopyMemory(folder, path, n * sizeof(WCHAR));
    folder[n] = 0;
    start.cb = sizeof(start);
    if (!CreateProcessW(path, NULL, NULL, NULL, FALSE, 0, NULL, folder, &start, &process)) {
        WCHAR message[128];
        wsprintfW(message, L"无法打开所选客户端，请检查安装目录和启动权限（Windows 错误 %lu）。", GetLastError());
        home_status(home, message);
        return;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    home_status(home, L"已单独打开所选客户端。交互测试请在模拟页进行。");
}

static void home_local_layout(HOME_STATE *home, int margin, int width) {
    HWND window=home->window;
    HOME_VIEW *view=&home->scriptView;
    int y, i;
    static const HOME_CELL actions[]={{HOME_SAMPLE_CHECK,0,0,1,FALSE}, {HOME_SAMPLE_NEXT,0,0,1,FALSE}, {HOME_SAMPLE_QUERY,0,0,1,FALSE}};
    static const HOME_CELL launch[]={{HOME_SAMPLE_PAGE,0,0,1,FALSE},{HOME_SAMPLE_CLIENT,0,0,1,FALSE}};
    static const HOME_CELL bottom[]={{HOME_SAMPLE_SETUP,0,0,1,FALSE},{HOME_SAMPLE_LEAVE,0,0,1,FALSE}};
    y=home_view_text(window,view,HOME_SCRIPT_HEADING,margin,margin,width,home_px(32))+home_px(6);
    y=home_view_text(window,view,HOME_SCRIPT_DESCRIPTION,margin,y,width,home_px(22))+home_px(14);
    y=home_view_grid(window,view,margin,y,width,width>=home_px(420)?2:1,home_px(40),launch,ARRAYSIZE(launch))+home_px(8);
    y=home_view_text(window,view,HOME_SCRIPT_LABEL,margin,y,width,home_px(24))+home_px(4);
    for(i=0;i<3;++i) {
        if (width>=home_px(300)) home_place(window,view,HOME_SAMPLE_FIRST+i,margin+i*(width/3),y,width/3,home_px(30));
        else { home_place(window,view,HOME_SAMPLE_FIRST+i,margin,y,width,home_px(28));y+=home_px(28); }
    }
    y+=home_px(width>=home_px(300)?40:10);
    if (width>=home_px(268) && width<home_px(370)) {
        y=home_view_grid(window,view,margin,y,width,2,home_px(36),actions,2);
        y=home_view_grid(window,view,margin,y,width,1,home_px(36),actions+2,1);
    } else y=home_view_grid(window,view,margin,y,width,width>=home_px(370)?3:1,home_px(36),actions,ARRAYSIZE(actions));
    y=home_view_text(window,view,HOME_EXAM_STATUS,margin,y+home_px(4),width,home_px(24))+home_px(6);
    y=home_view_text(window,view,HOME_SCRIPT_NOTICE,margin,y,width,home_px(30))+home_px(12);
    y=home_view_grid(window,view,margin,y,width,width>=home_px(300)?2:1,home_px(36),bottom,ARRAYSIZE(bottom));
    view->height=y+margin;
    home_scroll_to(window,view,view->offset);
}

static void home_sample_render(HOME_STATE *state) {
    WCHAR label[120]; DWORD i;
    const HOME_SAMPLE *sample=&home_samples[state->sampleIndex];
    wsprintfW(label,L"%u / %u    %s",state->sampleIndex+1,(UINT)ARRAYSIZE(home_samples),sample->question);
    SetDlgItemTextW(state->window,HOME_SCRIPT_LABEL,label);
    for (i=0;i<3;++i) {
        SetDlgItemTextW(state->window,HOME_SAMPLE_FIRST+i,sample->choices[i]);
        CheckDlgButton(state->window,HOME_SAMPLE_FIRST+i,BST_UNCHECKED);
    }
    EnableWindow(GetDlgItem(state->window,HOME_SAMPLE_QUERY),home_local_sample_ready(state));
    SetDlgItemTextW(state->window,HOME_SCRIPT_NOTICE,home_local_sample_ready(state)
        ? L"已验证个人令牌，可直接联测本地题库。查询可能计费，退出本地测试后停止连接。"
        : L"离线模拟可用。题库联测需要先签署协议，再验证本机或局域网服务的个人访问令牌。");
    SetDlgItemTextW(state->window, HOME_SAMPLE_SETUP, home_sample_can_verify(state)
        ? L"验证已配置的令牌" : L"服务与令牌");
    home_status(state,L"选择答案后可在本机判分。");
    home_reveal_control(state->window,&state->scriptView,GetDlgItem(state->window,HOME_SCRIPT_LABEL));
}

static void home_set_local_exam(HOME_STATE *state, BOOL active) {
    static const int original[] = { HOME_SCRIPT_URL,HOME_SCRIPT_CHECK,HOME_EXAM_BACK,HOME_EXAM_START };
    static const WCHAR *const actions[]={L"检查答案",L"下一题",L"题库答题测试",L"选择并打开 CXExam.exe",L"返回脚本授权",L"启动模拟页",L"服务与令牌"};
    DWORD i; HWND window=state->window;
    if (!state->examPage || !state->ordinaryLayout || state->closing || state->worker || cx_script_lease_active()
        || state->config->scriptIdentity[0] || state->config->autoStartExam || state->localExam==active) return;
    state->titleClicks=0; state->localExam=active; state->sampleIndex=0;
    state->scriptView.offset=0;
    for(i=0;i<ARRAYSIZE(original);++i) ShowWindow(GetDlgItem(window,original[i]),active?SW_HIDE:SW_SHOWNA);
    if (active) {
        for (i=0;i<3;++i)
            home_control(0,L"BUTTON",L"",WS_CHILD|WS_VISIBLE|BS_AUTORADIOBUTTON|(i==0?WS_GROUP:0),0,0,0,0,window,HOME_SAMPLE_FIRST+i);
        for (i=0;i<ARRAYSIZE(actions);++i)
            cx_ui_button(home_control(0,L"BUTTON",actions[i],WS_CHILD|WS_VISIBLE|BS_PUSHBUTTON|(i==0?WS_GROUP:0),
                0,0,0,0,window,HOME_SAMPLE_CHECK+i),HOME_SAMPLE_CHECK+i==HOME_SAMPLE_PAGE?CX_UI_PRIMARY:CX_UI_SECONDARY);
        SetWindowTextW(window,L"考试客户端 · 本地测试");
        SetDlgItemTextW(window,HOME_SCRIPT_HEADING,L"考试客户端 · 本地测试");
        SetDlgItemTextW(window,HOME_SCRIPT_DESCRIPTION,L"在模拟页调试脚本交互设置、悬浮窗和示例答题。打开本机客户端只启动程序，不传递令牌。");
        SetWindowPos(window, NULL, 0, 0, home_px(740), home_px(464), SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);
        home_fit_work_area(window, NULL);
        home_sample_render(state);
        SetFocus(GetDlgItem(window,HOME_SAMPLE_PAGE));
    } else {
        cx_practice_stop(&state->practicePage);
        for (i=HOME_SAMPLE_FIRST;i<=HOME_SAMPLE_SETUP;++i) DestroyWindow(GetDlgItem(window,i));
        SetWindowPos(window,NULL,0,0,home_px(706),home_px(392),SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);
        home_fit_work_area(window, NULL);
        SetWindowTextW(window,L"考试客户端 · 脚本授权");
        SetDlgItemTextW(window,HOME_SCRIPT_HEADING,L"考试客户端");
        SetDlgItemTextW(window,HOME_SCRIPT_LABEL,L"脚本地址或命令");
        SetDlgItemTextW(window,HOME_SCRIPT_DESCRIPTION,L"检查地址只会读取脚本状态。点击启动后才会获取运行授权。");
        SetDlgItemTextW(window,HOME_SCRIPT_NOTICE,L"诊断回传按创建脚本时签收的协议和管理员策略自动执行，不包含题目、答案或页面内容。");
        home_status(state,L"请使用创建时已签署协议的脚本指令。启动时将核验短期访问令牌。");
        SetFocus(GetDlgItem(window,HOME_SCRIPT_URL));
    }
}
