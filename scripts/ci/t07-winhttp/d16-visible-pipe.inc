/* A private display driver for the fixture's own modal launcher and notice.
   Pipe commands only gate clicks; they never call the consent or send APIs.
   Use per-HWND messages, not system-wide input or a foreign process. */
typedef struct {
    DWORD uiThread;
    HWND parent, found;
    UINT control;
    const WCHAR *title;
} D16_WINDOW;

static BOOL CALLBACK d16_find_window(HWND window, LPARAM argument) {
    D16_WINDOW *search = (D16_WINDOW *)argument;
    DWORD pid = 0;
    WCHAR title[96];
    const DWORD thread = GetWindowThreadProcessId(window, &pid);
    if (thread != search->uiThread || pid != GetCurrentProcessId() || !IsWindowVisible(window) ||
        GetWindow(window, GW_OWNER) != search->parent || !GetDlgItem(window, search->control) ||
        !GetWindowTextW(window, title, ARRAYSIZE(title)) || lstrcmpW(title, search->title)) return TRUE;
    search->found = window;
    return FALSE;
}

static HWND d16_wait_window(D16_WINDOW *search) {
    const ULONGLONG started = GetTickCount64();
    search->found = NULL;
    /* Review can wait on three private pipe replies before showing the notice. */
    while (GetTickCount64() - started < 8000) {
        EnumThreadWindows(search->uiThread, d16_find_window, (LPARAM)search);
        if (search->found) break;
        Sleep(10);
    }
    return search->found;
}

static BOOL d16_message(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    DWORD_PTR result;
    DWORD pid = 0;
    return GetWindowThreadProcessId(window, &pid) != 0 && pid == GetCurrentProcessId() &&
        SendMessageTimeoutW(window, message, wp, lp, SMTO_BLOCK | SMTO_ABORTIFHUNG, 15000, &result) != 0;
}

static HWND d16_button(HWND window, UINT id) {
    HWND child = GetDlgItem(window, id);
    return child && GetParent(child) == window && IsWindowVisible(child) && IsWindowEnabled(child) &&
        IsWindowEnabled(window) ? child : NULL;
}

static BOOL d16_click(HWND window, UINT id, BOOL queue) {
    HWND child = d16_button(window, id);
    DWORD pid = 0;
    return child && GetWindowThreadProcessId(child, &pid) != 0 && pid == GetCurrentProcessId() &&
        (queue ? PostMessageW(child, BM_CLICK, 0, 0) : d16_message(child, BM_CLICK, 0, 0));
}

static BOOL d16_disabled_send(HWND window) {
    HWND send = GetDlgItem(window, XLD_SEND);
    /* Even an explicit command carrying the real child must fail closed. */
    return send && IsWindowVisible(send) && !IsWindowEnabled(send) &&
        d16_message(window, WM_COMMAND, MAKEWPARAM(XLD_SEND, BN_CLICKED), (LPARAM)send);
}

static BOOL d16_text(HWND window, UINT id, WCHAR *text, WPARAM count) {
    text[0] = 0;
    return d16_message(GetDlgItem(window, id), WM_GETTEXT, count, (LPARAM)text) && *text;
}

static BOOL d16_status(HWND window, const WCHAR *expected) {
    WCHAR text[128];
    return d16_text(window, XLD_STATE, text, ARRAYSIZE(text)) && !lstrcmpW(text, expected);
}

static BOOL d16_wait_reviewed(HWND window) {
    const ULONGLONG started = GetTickCount64();
    while (GetTickCount64() - started < 2000) {
        if (d16_button(window, XLD_ACCEPT) &&
            d16_status(window, L"已核对告知。若愿意参与，请选择「明确同意」。")) return TRUE;
        Sleep(10);
    }
    return FALSE;
}

static BOOL d16_counts(unsigned reads, unsigned decisions, unsigned packets) {
    return ownedPipe.sent[PIPE_ENROLL] == reads && ownedPipe.sent[PIPE_STATUS] == reads &&
        ownedPipe.sent[PIPE_NOTICE] == reads && ownedPipe.sent[PIPE_DECISION] == decisions &&
        ownedPipe.sent[PIPE_POLICY] == packets && ownedPipe.sent[PIPE_BATCH] == packets;
}

static BOOL d16_expect(HANDLE input, const char *expected) {
    char signal[16];
    return read_record(input, signal, sizeof(signal)) && !strcmp(signal, expected);
}

typedef struct {
    HANDLE input;
    DWORD uiThread;
} D16_DRIVER;

static DWORD WINAPI d16_drive(void *argument) {
    const D16_DRIVER *driver = (const D16_DRIVER *)argument;
    D16_WINDOW search = {driver->uiThread, NULL, NULL, XLD_REVIEW, L"第一方启动器诊断（隔离验收）"};
    HWND launcher = d16_wait_window(&search), notice = NULL, edit;
    WCHAR body[64];
    const char *failed = "START";

    if (!launcher || d16_button(launcher, XLD_ACCEPT) || d16_button(launcher, XLD_WITHDRAW) ||
        !d16_disabled_send(launcher) || !d16_counts(0, 0, 0)) goto done;

    failed = "REVIEW";
    if (!d16_click(launcher, XLD_REVIEW, TRUE)) goto done;
    search.parent = launcher;
    search.control = CX_EXAM_CONSENT_NOTICE_ID;
    search.title = L"诊断数据同意";
    notice = d16_wait_window(&search);
    if (!notice || !(edit = GetDlgItem(notice, CX_EXAM_CONSENT_NOTICE_ID)) || !IsWindowVisible(edit) ||
        !(GetWindowLongPtrW(edit, GWL_STYLE) & ES_READONLY) ||
        !d16_text(notice, CX_EXAM_CONSENT_NOTICE_ID, body, ARRAYSIZE(body)) ||
        !d16_click(notice, CX_EXAM_CONSENT_ACCEPT_ID, FALSE)) goto done;
    notice = NULL;
    if (!d16_wait_reviewed(launcher) || !d16_disabled_send(launcher) || !d16_counts(1, 0, 0) ||
        !marker("T07_D16_REVIEWED") || !d16_expect(driver->input, "ACCEPT")) goto done;

    failed = "CONSENT";
    if (!d16_click(launcher, XLD_ACCEPT, FALSE) ||
        !d16_status(launcher, L"服务端已确认同意；尚未发送。仅可手动发送一条固定就绪诊断。") ||
        !d16_button(launcher, XLD_SEND) || !d16_button(launcher, XLD_WITHDRAW) || !d16_counts(1, 1, 0) ||
        !marker("T07_D16_CONSENTED") || !d16_expect(driver->input, "SEND")) goto done;

    failed = "READY";
    /* The relay returns one ambiguous reply before the exact receipt.
       The original and byte-identical retry still mean one click
       and one logical event; no second user intent can reach the relay. */
    if (!d16_click(launcher, XLD_SEND, FALSE) || !d16_status(launcher, L"已收到一条就绪诊断的回执。本次运行不会再发送。") ||
        !d16_disabled_send(launcher) || !d16_counts(1, 1, 2) ||
        !marker("T07_D16_READY_RECEIVED") || !d16_expect(driver->input, "WITHDRAW")) goto done;

    failed = "WITHDRAW";
    if (!d16_click(launcher, XLD_WITHDRAW, FALSE) || !d16_status(launcher, L"本机已停传，服务端已确认撤回。") ||
        d16_button(launcher, XLD_WITHDRAW) || !d16_disabled_send(launcher) || !d16_counts(1, 2, 2)) goto done;
    failed = NULL;
done:
    if (notice && IsWindow(notice)) PostMessageW(notice, WM_CLOSE, 0, 0);
    if (launcher && IsWindow(launcher) && !PostMessageW(launcher, WM_CLOSE, 0, 0)) failed = "CLOSE";
    if (failed) fprintf(stderr, "T07_D16_STAGE_FAILED %s\n", failed);
    return failed ? 1 : 0;
}

static DWORD WINAPI d16_deadline(void *done) {
    /* Never wait for a modal window, pipe or CRT lock to fail the fixture. */
    if (WaitForSingleObject((HANDLE)done, 45000) != WAIT_OBJECT_0)
        TerminateProcess(GetCurrentProcess(), 124);
    return 0;
}

static BOOL d16_visible_lifecycle(HANDLE input, FIXTURE *fixture) {
    D16_DRIVER driver = {input, GetCurrentThreadId()};
    HANDLE thread = CreateThread(NULL, 0, d16_drive, &driver, 0, NULL);
    DWORD result = 1;
    BOOL shown;
    if (!thread) return FALSE;
    shown = cx_owned_exam_launcher_diagnostic(NULL, fixture->origin, &fixture->grant, current_scope, fixture);
    if (WaitForSingleObject(thread, INFINITE) == WAIT_OBJECT_0) GetExitCodeThread(thread, &result);
    CloseHandle(thread);
    return shown && result == 0;
}
