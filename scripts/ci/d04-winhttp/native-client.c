/* Owned loopback integration test. Include the production home translation unit
 * to exercise its private admission and diagnostic worker. No transport, cache,
 * clock, policy, proof, receipt parser or certificate validator is replaced.
 * Only the browser-ready input is synthetic: no third-party process is run. */
#include "../../../windows/native-source/home.c"
#include "../../../windows/native-source/ordinary-channel.inc"
#include <shellapi.h>
#include <winhttp.h>

#ifndef _M_IX86
#error Build this integration client as native Windows x86.
#endif
#define CI_ORIGIN L"https://127.0.0.1:37441"
#define CI_TOKEN L"d04-ci-synthetic-owner-only"
static HOME_STATE ci_home;
static CX_OPTIONS ci_options;
static CX_HOME_CONFIG ci_config;
static HOME_NATIVE_SCOPE ci_scope;
static enum { CI_NO_DIALOG, CI_ACCEPT, CI_WITHDRAW } ci_action;
static DWORD ci_first, ci_clicks;
static HWND ci_active;
static BOOL ci_scrolled;
static volatile LONG ci_tls_failure;

static void require(BOOL ok, const char *stage) {
    DWORD wrote;
    const char *prefix = ok ? "PASS " : "FAIL ";
    HANDLE log = GetStdHandle(ok ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE);
    WriteFile(log, prefix, 5, &wrote, NULL);
    WriteFile(log, stage, lstrlenA(stage), &wrote, NULL);
    WriteFile(log, "\r\n", 2, &wrote, NULL);
    if (!ok) ExitProcess(1);
}

/* This fixture never opens external applications. */
BOOL cx_open_local_client_file(HWND owner, const WCHAR *path, WCHAR *error, DWORD cap) {
    (void)owner; (void)path; (void)error; (void)cap;
    require(FALSE, "unexpected request to open a local client");
    return FALSE;
}

/* home.c also contains the practice picker. None of its selection services
 * belong to the ordinary device/receipt path, even on a failed admission. */
static void unexpected_picker(void) {
    require(FALSE, "unexpected local client picker call");
}
DWORD cx_selection_carrier_count(void) {
    unexpected_picker();
    return 0;
}
const WCHAR *cx_selection_carrier_name(DWORD index) {
    (void)index;
    unexpected_picker();
    return NULL;
}
BOOL cx_selection_client_caps(const WCHAR *path, DWORD *modes, DWORD *choices, DWORD *reasons) {
    (void)path; (void)modes; (void)choices; (void)reasons;
    unexpected_picker();
    return FALSE;
}
void cx_selection_reason_text(DWORD reasons, WCHAR *out, DWORD cap) {
    (void)reasons; (void)out; (void)cap;
    unexpected_picker();
}

/* Negative-specific read-only observer; a dead listener or a generic network
 * error must never pass as distrust. Also exercise the actual product probe. */
static void CALLBACK observe_tls(HINTERNET request, DWORD_PTR context, DWORD status, void *value, DWORD size) {
    (void)request; (void)context;
    if (status == WINHTTP_CALLBACK_STATUS_SECURE_FAILURE && value && size == sizeof(DWORD))
        InterlockedOr(&ci_tls_failure, (LONG)*(DWORD *)value);
}
static void expect_untrusted(void) {
    CX_ADAPTER_REPLY reply = {0};
    HINTERNET h, c, r;
    DWORD failure = 0;
    BOOL sent, got;
    got = cx_adapter_ordinary_device_probe(CI_ORIGIN, L"Bearer d04-ci-untrusted-only",
        L"11111111-2222-4333-8444-555555555551", FALSE, &reply);
    require(!got && !reply.status && !reply.body, "production WinHTTP probe returned no HTTP response before trust");
    h = WinHttpOpen(L"D04 owned TLS witness", WINHTTP_ACCESS_TYPE_NO_PROXY, NULL, NULL, 0);
    require(h && WinHttpSetTimeouts(h, 4000, 4000, 4000, 4000)
        && WinHttpSetStatusCallback(h, observe_tls, WINHTTP_CALLBACK_FLAG_SECURE_FAILURE, 0) != WINHTTP_INVALID_STATUS_CALLBACK,
        "WinHTTP certificate failure observer installed");
    c = WinHttpConnect(h, L"127.0.0.1", 37441, 0);
    r = c ? WinHttpOpenRequest(c, L"GET", L"/api/search/health", NULL, NULL, NULL, WINHTTP_FLAG_SECURE) : NULL;
    require(r != NULL, "owned HTTPS request opened");
    sent = WinHttpSendRequest(r, NULL, 0, NULL, 0, 0, 1) && WinHttpReceiveResponse(r, NULL);
    if (!sent) failure = GetLastError();
    WinHttpCloseHandle(r); WinHttpCloseHandle(c); WinHttpCloseHandle(h);
    require(!sent && failure == ERROR_WINHTTP_SECURE_FAILURE &&
        (ci_tls_failure & WINHTTP_CALLBACK_STATUS_FLAG_INVALID_CA) != 0,
        "Schannel specifically rejected the untrusted issuer (not timeout/refusal)");
}

/* Drive only our own thread's exact native reader. Accept only the reviewed
 * text (Edit control uses CRLF for the original LF document), after the real
 * disabled button becomes enabled. No key strokes to system/global windows. */
static BOOL reviewed_edit(HWND edit) {
    int n = GetWindowTextLengthW(edit), i, at = 0;
    WCHAR *s;
    char digest[65];
    BOOL ok;
    if (n <= 0 || n > HA_DOC_MAX * 2) return FALSE;
    s = HeapAlloc(GetProcessHeap(), 0, (n + 1) * sizeof(*s));
    if (!s) return FALSE;
    ok = GetWindowTextW(edit, s, n + 1) == n;
    for (i = 0; ok && i < n; ++i) {
        if (s[i] == L'\r' && s[i + 1] == L'\n') continue;
        s[at++] = s[i];
    }
    s[at] = 0;
    ok = ok && ha_hash_text(s, digest) && !lstrcmpA(digest, CX_D04_HASH);
    HeapFree(GetProcessHeap(), 0, s);
    return ok;
}
static BOOL CALLBACK drive_dialog(HWND hwnd, LPARAM ignored) {
    WCHAR type[64], label[40];
    HWND button, edit;
    (void)ignored;
    if (!IsWindowVisible(hwnd) || !GetClassNameW(hwnd, type, ARRAYSIZE(type)) || lstrcmpW(type, HA_READER)) return TRUE;
    button = GetDlgItem(hwnd, HA_ACCEPT); edit = GetDlgItem(hwnd, HA_BODY);
    if (!button || !edit || !GetWindowTextW(button, label, ARRAYSIZE(label))) { PostMessageW(hwnd, WM_CLOSE, 0, 0); return FALSE; }
    if (ci_action == CI_ACCEPT && !lstrcmpW(label, L"同意并继续")) {
        if (ci_active != hwnd) {
            ci_active = hwnd; ci_first = GetTickCount();
            require(!IsWindowEnabled(button) && reviewed_edit(edit), "native reader initially disabled and displays the exact reviewed v1.1 body");
            SendMessageW(edit, EM_SETSEL, GetWindowTextLengthW(edit), GetWindowTextLengthW(edit));
            SendMessageW(edit, EM_SCROLLCARET, 0, 0);
            SendMessageW(edit, WM_VSCROLL, SB_BOTTOM, 0);
            ci_scrolled = TRUE;
        }
        if (GetTickCount() - ci_first > 15000) { PostMessageW(hwnd, WM_CLOSE, 0, 0); return FALSE; }
        if (!IsWindowEnabled(button)) return FALSE;
    } else if (!(ci_action == CI_WITHDRAW && !lstrcmpW(label, L"撤回同意") && IsWindowEnabled(button))) {
        PostMessageW(hwnd, WM_CLOSE, 0, 0); return FALSE;
    }
    ++ci_clicks; ci_action = CI_NO_DIALOG;
    SendMessageW(hwnd, WM_COMMAND, MAKEWPARAM(HA_ACCEPT, BN_CLICKED), (LPARAM)button);
    return FALSE;
}
static void CALLBACK drive_tick(HWND window, UINT message, UINT_PTR timer, DWORD now) {
    (void)window; (void)message; (void)timer; (void)now;
    EnumThreadWindows(GetCurrentThreadId(), drive_dialog, 0);
}

/* The runner provides an empty short scratch directory. Never use the real
 * executable's configured directory, browser profile, or a synthetic grant. */
static void prepare_dir(const WCHAR *dir) {
    WCHAR full[MAX_PATH], pattern[MAX_PATH];
    WIN32_FIND_DATAW info;
    HANDLE find;
    DWORD len = GetFullPathNameW(dir, ARRAYSIZE(full), full, NULL), attr;
    BOOL empty = TRUE;
    require(len >= 4 && len <= 85 && !lstrcmpW(full, dir) && full[1] == L':' && full[2] == L'\\',
        "short absolute local scratch path");
    attr = GetFileAttributesW(full);
    require(attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) && !(attr & FILE_ATTRIBUTE_REPARSE_POINT),
        "scratch is an existing ordinary directory");
    wsprintfW(pattern, L"%s\\*", full);
    find = FindFirstFileW(pattern, &info);
    if (find == INVALID_HANDLE_VALUE) empty = GetLastError() == ERROR_FILE_NOT_FOUND;
    else {
        do { if (lstrcmpW(info.cFileName,L".") && lstrcmpW(info.cFileName,L"..")) empty = FALSE; }
        while (FindNextFileW(find, &info));
        empty = empty && GetLastError() == ERROR_NO_MORE_FILES;
        FindClose(find);
    }
    require(empty, "fresh profile contains no existing local agreement or registration");
    home_copy(ci_options.dataDir, ARRAYSIZE(ci_options.dataDir), full);
    ci_options.dataDirSet = TRUE;
    wsprintfW(ci_options.configPath, L"%s\\c.json", full);
    ci_options.configPathSet = TRUE;
}

static BOOL outbox_one(CX_OR_LOCATION *loc, const WCHAR *device) {
    char text[sizeof(CX_OR_HEADER) + 66 + CX_OR_PACKET_CAP], dev[129];
    DWORD n = 0, i;
    BOOL ok;
    CX_OR_FIELDS fields;
    ULONGLONG at;
    HANDLE f = CreateFileW(loc->path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    ok = ReadFile(f, text, sizeof(text), &n, NULL); CloseHandle(f);
    if (!ok || n >= sizeof(text) || n < sizeof(CX_OR_HEADER) + 65 || text[n-1] != '\n'
        || !cx_or_equals(text, CX_OR_HEADER, sizeof(CX_OR_HEADER)-1) || !cx_or_absent(loc->temp)) return FALSE;
    i = sizeof(CX_OR_HEADER)-1;
    for (; i < sizeof(CX_OR_HEADER)-1+64; ++i) if (!ha_hex(text[i])) return FALSE;
    if (text[i++] != '\n' || !cx_or_ascii(device, dev, ARRAYSIZE(dev))) return FALSE;
    text[n-1] = 0;
    return cx_or_packet_decode(text+i, dev, &fields, &at);
}

/* Submit the same inputs that ordinary home settles after a browser launch.
 * The ready event itself is synthetic, but actual home worker owner/policy/
 * notice checks and receipt producer, durable outbox and sends run unchanged. */
static BOOL queue_ready(void) {
    HOME_SESSION_SLOT slot = {0};
    BOOL queued;
    slot.native = &ci_scope;
    require(cx_device_instance_new(slot.instance, ARRAYSIZE(slot.instance)), "new owned browser-ready instance");
    lstrcpyW(slot.version, L"1.2.3");
    GetSystemTimeAsFileTime(&ci_home.pendingReadyAt);
    InterlockedIncrement(&ci_home.readyGeneration);
    queued = home_ready_enqueue(&ci_home, &slot);
    SecureZeroMemory(&ci_home.pendingReadyAt, sizeof(ci_home.pendingReadyAt));
    return queued;
}

static void work(BOOL ready, BOOL inspect) {
    BOOL withdrawn = home_agreement_withdrawal_held(&ci_home);
    if (ready) require(queue_ready() == !withdrawn, "owned ready obeys the current withdrawal fence");
    home_device_kick(&ci_home, HOME_DEVICE_RECEIPTS | (inspect ? HOME_DEVICE_INSPECT : 0), 0);
    if (withdrawn) {
        require(!ci_home.deviceWorker && !ci_home.devicePending && !ci_home.deviceOperation
            && !ci_home.diagnosticReadyCount, "withdrawal rejected new work before the worker or queue");
        return;
    }
    require(ci_home.deviceWorker && WaitForSingleObject(ci_home.deviceWorker, 120000) == WAIT_OBJECT_0,
        "real host diagnostic worker completed");
    home_device_wait(&ci_home);
}

/* Local-only assertion against the same queue producer used by probe().
 * No transport or diagnostic worker is started with this synthetic owner. */
static void ready_probe(const WCHAR *dir) {
    const HOME_NATIVE_READY *first, *second;
    require(home_reserve_ready(&ci_home), "local ready storage");
    first = &ci_home.diagnosticReady[0]; second = &ci_home.diagnosticReady[1];
    cx_options_init(&ci_options); prepare_dir(dir);
    ci_home.options = &ci_options;
    ci_home.diagnosticEpoch = 7; ci_home.diagnosticScope = 11;
    lstrcpyW(ci_home.admittedOwner.base, CI_ORIGIN);
    lstrcpyW(ci_home.admittedOwner.key, CI_TOKEN);
    lstrcpyW(ci_home.admittedOwner.device, L"11111111-2222-4333-8444-555555555551");
    lstrcpyW(ci_home.admittedOwner.logicalDevice, L"11111111-2222-4333-8444-555555555552");
    lstrcpyW(ci_home.admittedOwner.proof, L"agd_0000000000000000000000000000000000000000000");
    lstrcpyA(ci_home.admittedOwner.version, CX_D04_VERSION);
    lstrcpyA(ci_home.admittedOwner.hash, CX_D04_HASH);
    lstrcpyA(ci_home.admittedOwner.epoch, "1");
    ci_scope.home = &ci_home; ci_scope.owner = ci_home.admittedOwner;
    require(queue_ready() && ci_home.diagnosticReadyCount == 1
        && home_ready_is_current(first, 7, 11) && cx_or_fresh(cx_or_ticks(&first->observed)),
        "first owned ready carries fresh time and current epoch and scope");
    require(queue_ready() && ci_home.diagnosticReadyCount == 2
        && home_ready_is_current(second, 7, 11) && cx_or_fresh(cx_or_ticks(&second->observed))
        && lstrcmpW(first->instance, second->instance) != 0, "second owned ready kept a distinct browser instance");
    InterlockedExchange(&ci_scope.revoked, 1);
    require(!queue_ready() && ci_home.diagnosticReadyCount == 2, "revoked scope did not enqueue another owned ready");
    home_free_tables(&ci_home);
    SecureZeroMemory(&ci_scope, sizeof(ci_scope)); SecureZeroMemory(&ci_home, sizeof(ci_home));
}

static void probe(const WCHAR *dir) {
    UINT_PTR timer;
    CX_OR_LOCATION location;
    WCHAR firstDevice[37], firstLogical[37];
    cx_options_init(&ci_options); cx_home_config_init(&ci_config); prepare_dir(dir);
    home_copy(ci_config.adapterBaseUrl, ARRAYSIZE(ci_config.adapterBaseUrl), CI_ORIGIN);
    home_copy(ci_config.apiKey, ARRAYSIZE(ci_config.apiKey), CI_TOKEN);
    ci_home.options = &ci_options; ci_home.config = &ci_config;
    require(home_reserve_slot(&ci_home, 0) && home_reserve_ready(&ci_home), "owned session and receipt storage");
    ci_home.ordinaryLayout = TRUE; ci_home.pendingConfig = ci_config; ci_home.operation = HOME_EDGE;
    home_instance = GetModuleHandleW(NULL); home_default_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    ci_action = CI_ACCEPT;
    timer = SetTimer(NULL, 0, 100, drive_tick);
    require(timer != 0 && cx_d04_provider_matches(CI_ORIGIN), "owned native reader and exact provider pin");
    require(home_ordinary_device_admit(&ci_home) && ci_home.pendingAdmitted && ci_home.pendingOwner.d04Bound
        && ci_home.pendingOwner.d04Notice == 1 && ci_clicks == 1 && ci_scrolled
        && !lstrcmpA(ci_home.pendingOwner.version, CX_D04_VERSION) && !lstrcmpA(ci_home.pendingOwner.hash, CX_D04_HASH)
        && !lstrcmpA(ci_home.pendingOwner.epoch, "1"), "fresh explicit consent and exact D04 admission receipt");
    lstrcpyW(firstDevice, ci_home.pendingOwner.device); lstrcpyW(firstLogical, ci_home.pendingOwner.logicalDevice);
    /* Repeat from disk, not from the in-memory owner. Startup is not a write. */
    SecureZeroMemory(&ci_home.pendingOwner, sizeof(ci_home.pendingOwner));
    ci_home.pendingAdmitted = FALSE; ci_home.operation = HOME_ORDINARY_ADMIT;
    require(home_ordinary_device_admit(&ci_home) && ci_home.pendingAdmitted && ci_home.pendingOwner.d04Bound
        && ci_home.pendingOwner.d04Notice == 1 && !lstrcmpA(ci_home.pendingOwner.epoch,"1")
        && !lstrcmpW(ci_home.pendingOwner.device, firstDevice) && !lstrcmpW(ci_home.pendingOwner.logicalDevice, firstLogical)
        && ci_clicks == 1, "same installation/slot revalidated from disk without another consent or admission");
    if (!home_ready_same_scope(&ci_home.admittedOwner, &ci_home.pendingOwner))
        InterlockedIncrement(&ci_home.diagnosticScope);
    ci_home.admittedOwner = ci_home.pendingOwner;
    ci_scope.home = &ci_home; ci_scope.owner = ci_home.admittedOwner;
    lstrcpyW(ci_home.deviceId, ci_home.admittedOwner.device); ci_home.deviceInitialized = TRUE;
    ci_home.pendingAdmitted = FALSE; SecureZeroMemory(&ci_home.pendingOwner, sizeof(ci_home.pendingOwner));
    require(cx_or_locate(ci_options.dataDir, &location, TRUE) && cx_or_absent(location.path) && cx_or_absent(location.temp), "clean atomic outbox");
    work(FALSE, TRUE);
    work(TRUE, FALSE);
    require(outbox_one(&location, firstDevice), "unknown first receipt retained exactly one complete native packet and no staging file");
    work(FALSE, FALSE);
    require(cx_or_absent(location.path) && cx_or_absent(location.temp), "matching replay receipt retired the native packet");
    ci_home.sessions[0].native = &ci_scope;
    ci_action = CI_WITHDRAW;
    require(home_ordinary_withdraw(&ci_home) && ci_clicks == 2 && home_agreement_withdrawal_held(&ci_home)
        && ci_scope.revoked && !home_ordinary_verify_channel(&ci_scope), "same-device explicit native withdrawal confirmed and active scope revoked");
    work(TRUE, FALSE); work(FALSE, TRUE);
    require(cx_or_absent(location.path) && cx_or_absent(location.temp), "post-withdraw ready and inspect produced no local packet");
    KillTimer(NULL, timer);
    if (ci_home.deviceJob) { SecureZeroMemory(ci_home.deviceJob, sizeof(*ci_home.deviceJob)); HeapFree(GetProcessHeap(), 0, ci_home.deviceJob); }
    home_free_tables(&ci_home);
    SecureZeroMemory(&ci_config, sizeof(ci_config)); SecureZeroMemory(&ci_scope, sizeof(ci_scope)); SecureZeroMemory(&ci_home, sizeof(ci_home));
}

void D04ClientMain(void) {
    int argc = 0;
    WCHAR **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc == 2 && !lstrcmpW(argv[1], L"--expect-untrusted")) expect_untrusted();
    else if (argv && argc == 3 && !lstrcmpW(argv[1], L"--probe")) probe(argv[2]);
    else if (argv && argc == 3 && !lstrcmpW(argv[1], L"--ready-probe")) ready_probe(argv[2]);
    else require(FALSE, "usage: client.exe --expect-untrusted | (--probe | --ready-probe) EMPTY_SHORT_ABSOLUTE_DIR");
    LocalFree(argv); ExitProcess(0);
}
