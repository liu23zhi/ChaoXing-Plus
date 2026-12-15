/* Local practice is a separate screen. It never manufactures an exam
   lease, changes the user's script, or passes a credential to another app. */
#include <commdlg.h>

#define HOME_SAMPLE_FIRST 1460
#define HOME_SAMPLE_CHECK 1463
#define HOME_SAMPLE_NEXT 1464
#define HOME_SAMPLE_QUERY 1465
#define HOME_SAMPLE_CLIENT 1466
#define HOME_SAMPLE_LEAVE 1467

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
        "{\"question\":\"水的化学式是什么？\",\"options\":[\"CO2\",\"O2\",\"H2O\"],\"type\":0}"}
};

static BOOL home_local_sample_ready(HOME_STATE *home) {
    const HA_NATIVE_OWNER *owner = &home->admittedOwner;
    return home->localExam && home->examPage && home->ordinaryLayout && !home->closing
        && !cx_script_lease_active() && !home->config->scriptIdentity[0] && !home->config->autoStartExam
        && home->deviceInitialized && !home_notice_changed(home) && !home_agreement_withdrawal_held(home)
        && cx_ordinary_personal_token(owner->key) && home_ordinary_config_matches(owner,home->config)
        && cx_test_network(owner->base) != CX_PUBLIC;
}

static BOOL home_sample_result(const CX_ADAPTER_REPLY *reply, WCHAR *out, DWORD cap) {
    JT tokens[512];
    WCHAR answer[128];
    int obj, best;
    if (reply->status != 200 || !ha_object(reply,tokens,ARRAYSIZE(tokens))
        || jkey(reply->body,tokens,0,"error") >= 0) return FALSE;
    obj = jkey(reply->body,tokens,0,"answer");
    best = jkey(reply->body,tokens,obj,"bestAnswer");
    if (best >= 0 && tokens[best].type=='[' && tokens[best].count) {
        if (!jwstr(reply->body,tokens,best+1,answer,ARRAYSIZE(answer))) return FALSE;
    } else if (!jwstr(reply->body,tokens,jkey(reply->body,tokens,obj,"answerText"),answer,ARRAYSIZE(answer))) return FALSE;
    if (!answer[0]) return FALSE;
    for (obj=0;answer[obj];++obj) if (answer[obj]<32 || answer[obj]==127) return FALSE;
    home_copy(out,cap,L"题库返回的答案为 ");
    home_append(out,cap,answer);
    return TRUE;
}

static BOOL home_sample_search(HOME_STATE *home) {
    const HA_NATIVE_OWNER *owner=&home->admittedOwner;
    CX_ADAPTER_REPLY reply={0};
    BOOL ok=FALSE;
    home_copy(home->error,ARRAYSIZE(home->error),L"请先在多浏览器中签收当前协议并验证本机或局域网题库的个人访问令牌。");
    if (!home_local_sample_ready(home) || home->sampleIndex>=ARRAYSIZE(home_samples) ||
        !home_ordinary_owner_current(home) || ha_cancelled(home)) {
        if (home_notice_changed(home))
            home_copy(home->error,ARRAYSIZE(home->error),L"协议已更新，请返回多浏览器重新签署。未发送题目。");
        return FALSE;
    }
    if (cx_adapter_practice_question(owner->base,owner->key,owner->device,home_samples[home->sampleIndex].payload,&reply)
        && !ha_cancelled(home)) {
        ok=home_sample_result(&reply,home->error,ARRAYSIZE(home->error));
        if (!ok) home_copy(home->error,ARRAYSIZE(home->error),reply.status==403
            ? L"当前授权不可用，请返回多浏览器重新核对协议和设备。"
            : L"未获取到答案，请确认服务端已启用本地题库并收录该题。");
    } else home_copy(home->error,ARRAYSIZE(home->error),L"测试请求未完成，请检查本机或局域网服务。");
    ha_release(&reply);
    return ok;
}

/* The user picks a local program. No downloaded path, command, token,
   browser option or automatic input is accepted here. */
static void home_local_open_client(HWND parent) {
    OPENFILENAMEW picker={0};
    WCHAR path[MAX_PATH]={0}, drive[4]={0}, folder[MAX_PATH];
    STARTUPINFOW start={0}; PROCESS_INFORMATION process={0};
    picker.lStructSize=sizeof(picker); picker.hwndOwner=parent;
    picker.lpstrTitle=L"选择已安装的考试客户端";
    picker.lpstrFilter=L"考试客户端 (*.exe)\0*.exe\0\0";
    picker.lpstrFile=path; picker.nMaxFile=ARRAYSIZE(path);
    picker.Flags=OFN_FILEMUSTEXIST|OFN_PATHMUSTEXIST|OFN_NOCHANGEDIR|OFN_DONTADDTORECENT|OFN_NODEREFERENCELINKS;
    if (!GetOpenFileNameW(&picker)) return;
    if (!picker.nFileOffset || picker.nFileOffset>=ARRAYSIZE(folder)) return;
    lstrcpynW(folder,path,picker.nFileOffset+1);
    lstrcpynW(drive,path,4); start.cb=sizeof(start);
    if (path[1]!=L':' || path[2]!=L'\\' || GetDriveTypeW(drive)!=DRIVE_FIXED
        || lstrlenW(path)<5 || lstrcmpiW(path+lstrlenW(path)-4,L".exe")
        || !CreateProcessW(path,NULL,NULL,NULL,FALSE,0,NULL,folder,&start,&process)) {
        MessageBoxW(parent,L"无法打开所选本机程序。请检查安装目录和启动权限。",L"本地测试",MB_OK|MB_ICONWARNING);
        return;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
}

static void home_local_layout(HOME_STATE *home, int margin, int width) {
    HWND window=home->window;
    HOME_VIEW *view=&home->scriptView;
    int y, i;
    static const HOME_CELL actions[]={{HOME_SAMPLE_CHECK,0,0,1,FALSE}, {HOME_SAMPLE_NEXT,0,0,1,FALSE}, {HOME_SAMPLE_QUERY,0,0,1,FALSE}};
    static const HOME_CELL bottom[]={{HOME_SAMPLE_LEAVE,0,0,1,FALSE},{HOME_SAMPLE_CLIENT,0,0,1,FALSE}};
    y=home_view_text(window,view,HOME_SCRIPT_HEADING,margin,margin,width,home_px(32))+home_px(6);
    y=home_view_text(window,view,HOME_SCRIPT_DESCRIPTION,margin,y,width,home_px(22))+home_px(14);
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
        ? L"测试只查询服务端的本地题库，可能产生费用。打开客户端只启动所选程序，不传递令牌。"
        : L"联网测试需要返回多浏览器，验证本机或局域网题库的个人令牌。打开客户端不会传递令牌。");
    home_status(state,L"选择答案后可在本机判分。");
    home_reveal_control(state->window,&state->scriptView,GetDlgItem(state->window,HOME_SCRIPT_LABEL));
}

static void home_set_local_exam(HOME_STATE *state, BOOL active) {
    static const int original[] = { HOME_SCRIPT_URL,HOME_SCRIPT_CHECK,HOME_EXAM_BACK,HOME_EXAM_START };
    static const WCHAR *const actions[]={L"检查答案",L"下一题",L"题库答题测试",L"打开本机客户端",L"返回脚本授权"};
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
                0,0,0,0,window,HOME_SAMPLE_CHECK+i),i==0?CX_UI_PRIMARY:CX_UI_SECONDARY);
        SetWindowTextW(window,L"考试客户端 · 本地测试");
        SetDlgItemTextW(window,HOME_SCRIPT_HEADING,L"本地模拟答题");
        SetDlgItemTextW(window,HOME_SCRIPT_DESCRIPTION,L"使用内置示例练习，不提交试卷或消耗脚本。");
        home_sample_render(state);
        SetFocus(GetDlgItem(window,HOME_SAMPLE_FIRST));
    } else {
        for (i=HOME_SAMPLE_FIRST;i<=HOME_SAMPLE_LEAVE;++i) DestroyWindow(GetDlgItem(window,i));
        SetWindowTextW(window,L"考试客户端 · 脚本授权");
        SetDlgItemTextW(window,HOME_SCRIPT_HEADING,L"考试客户端");
        SetDlgItemTextW(window,HOME_SCRIPT_LABEL,L"脚本地址或命令");
        SetDlgItemTextW(window,HOME_SCRIPT_DESCRIPTION,L"检查地址只会读取脚本状态。点击启动后才会获取运行授权。");
        SetDlgItemTextW(window,HOME_SCRIPT_NOTICE,L"诊断回传按创建脚本时签收的协议和管理员策略自动执行，不包含题目、答案或页面内容。");
        home_status(state,L"请使用创建时已签署协议的脚本指令。启动时将核验短期访问令牌。");
        SetFocus(GetDlgItem(window,HOME_SCRIPT_URL));
    }
}
