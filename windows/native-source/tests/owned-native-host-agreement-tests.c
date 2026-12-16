/* Owned fixture: real Windows host gate and reader, with a bounded synthetic provider.
 * The existing process/package stubs do not open a browser or call a site. */
#include "../adapter-account.h"
#include "../device-quota.h"

struct HOME_STATE;
static BOOL fixture_agreement_request(const WCHAR *, const WCHAR *, const WCHAR *, const WCHAR *,
    const WCHAR *, const char *, DWORD, CX_ADAPTER_REPLY *);
static BOOL fixture_agreement_reader(struct HOME_STATE *, const WCHAR *, const WCHAR *, BOOL, BOOL);
static BOOL fixture_withdraw_confirm(struct HOME_STATE *);
static BOOL matrixActive, matrixFull;
/* Discovery must find the two mock paths even on a pristine test machine.
   The existing test_browser_start never executes either path. */
static DWORD WINAPI fixture_matrix_attributes(const WCHAR *path) {
    if (matrixActive && (!lstrcmpW(path, L"C:\\owned-matrix\\Microsoft\\Edge\\Application\\msedge.exe") ||
        !lstrcmpW(path, L"C:\\owned-matrix\\Google\\Chrome\\Application\\chrome.exe"))) return FILE_ATTRIBUTE_NORMAL;
    return GetFileAttributesW(path);
}
static BOOL fixture_matrix_probe(const WCHAR *, const WCHAR *, const WCHAR *, BOOL, CX_ADAPTER_REPLY *);
static BOOL fixture_matrix_admit(const WCHAR *, const WCHAR *, const WCHAR *, CX_DEVICE_HOST_MODE, BOOL,
    DWORD, CX_DEVICE_HOST_CONSENT, void *, const CX_DEVICE_D04_OPS *, WCHAR *, DWORD, WCHAR *, DWORD);
#define CX_OWNED_AGREEMENT_DEVICE_PROBE matrixActive
#define GetFileAttributesW fixture_matrix_attributes
#define cx_device_host_admit fixture_matrix_admit
#define CX_HOME_AGREEMENT_WITHDRAW_CONFIRM fixture_withdraw_confirm
#define CX_HOME_AGREEMENT_REQUEST fixture_agreement_request
#define CX_HOME_AGREEMENT_READER fixture_agreement_reader
#include "home-tests.c"
#undef cx_device_host_admit
#undef GetFileAttributesW
#undef CX_OWNED_AGREEMENT_DEVICE_PROBE

typedef struct PROJECT_PROOF {
    WCHAR device[37], proof[48], base[120];
    int owner, accepted, epoch;
} PROJECT_PROOF;
static PROJECT_PROOF fixtureProofs[10];
static unsigned int fixtureRequests;
static int enrolls, submits, receipts, reads, prompts, readonlyViews, rebinds, version = 1;
static BOOL approve, rebind, offline, badBody, badReceipt, rotateAfterReader;
static int statusAttempts, bodyAttempts, transientStatus, transientBody;
static BOOL unknownConsent, cancelOnRead, advanceEpochAfterReader, badDecisionEpoch, legacyDecisionRead;
static BOOL withdrawApprove, withdrawEpochChange;
static int withdrawPrompts;
static volatile LONG *cancelFlag;
static const char *fixtureSummary = "fixture";
static const char *fixtureBody[3] = {"", "owned first exact agreement", "owned second exact agreement"};

static BOOL fixture_reply(CX_ADAPTER_REPLY *r, DWORD status, const char *body, DWORD limit) {
    r->status = status; r->length = lstrlenA(body);
    if (r->length > limit) return FALSE;
    r->body = (char *)HeapAlloc(GetProcessHeap(), 0, r->length + 1);
    if (!r->body) return FALSE;
    lstrcpyA(r->body, body); return TRUE;
}
static BOOL fixture_agreement_request(const WCHAR *base, const WCHAR *method, const WCHAR *path,
    const WCHAR *authorization, const WCHAR *credential, const char *data, DWORD limit, CX_ADAPTER_REPLY *reply) {
    char json[512], hash[65], id[37], proofAscii[48];
    PROJECT_PROOF *p; int i, owner = 0;
    ++fixtureRequests;
    ZeroMemory(reply, sizeof(*reply));
    if (offline) return FALSE;
    if (authorization && (!lstrcmpW(authorization, L"Bearer owned-a")
        || !lstrcmpW(authorization, L"Bearer owned-a-rotated"))) owner = 1;
    if (authorization && !lstrcmpW(authorization, L"Bearer owned-b")) owner = 2;
    if (!lstrcmpW(path, L"api/agreements/devices") && !lstrcmpW(method, L"POST")) {
        if (credential || authorization || data || enrolls >= 9) return FALSE;
        p = &fixtureProofs[enrolls++];
        wsprintfW(p->device, L"11111111-2222-4333-8444-55555555555%d", enrolls);
        lstrcpyW(p->proof, L"agd_aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa0");
        p->proof[46] = (WCHAR)(L'0' + enrolls);
        lstrcpynW(p->base, base, ARRAYSIZE(p->base));
        WideCharToMultiByte(CP_UTF8, 0, p->device, -1, id, ARRAYSIZE(id), NULL, NULL);
        WideCharToMultiByte(CP_UTF8, 0, p->proof, -1, proofAscii, ARRAYSIZE(proofAscii), NULL, NULL);
        wsprintfA(json, "{\"deviceId\":\"%s\",\"deviceCredential\":\"%s\"}", id, proofAscii);
        return fixture_reply(reply, 201, json, limit);
    }
    for (i = 0; i < enrolls; ++i) if (credential && !lstrcmpW(fixtureProofs[i].proof, credential)) break;
    if ((authorization && !owner) || i == enrolls || lstrcmpW(base, fixtureProofs[i].base)
        || (fixtureProofs[i].owner && fixtureProofs[i].owner != owner)) return fixture_reply(reply, 401, "{}", limit);
    p = &fixtureProofs[i];
    if (!cx_adapter_agreement_sha256((const BYTE *)fixtureBody[version], (DWORD)lstrlenA(fixtureBody[version]), hash)) return FALSE;
    WideCharToMultiByte(CP_UTF8, 0, p->device, -1, id, ARRAYSIZE(id), NULL, NULL);
    if ((!lstrcmpW(path, L"api/agreements/status") || !lstrcmpW(path, L"api/agreements/decisions"))
        && !lstrcmpW(method, L"GET") && !data) {
        ++statusAttempts;
        if (transientStatus > 0) {
            --transientStatus;
            if (cancelOnRead && cancelFlag) InterlockedExchange(cancelFlag, 1);
            return FALSE;
        }
        if (!lstrcmpW(path, L"api/agreements/decisions")) {
            char epoch[17];
            if (legacyDecisionRead) return fixture_reply(reply, 404, "{}", limit);
            if (badDecisionEpoch) lstrcpyA(epoch, "null");
            else wsprintfA(epoch, "%d", p->epoch);
            wsprintfA(json, "{\"deviceId\":\"%s\",\"version\":\"v%d\",\"content_hash\":\"%s\",\"epoch\":%s,\"accepted\":%s}",
                id, version, hash, epoch, p->accepted == version ? "true" : "false");
            return fixture_reply(reply, 200, json, limit);
        }
        wsprintfA(json, "{\"deviceId\":\"%s\",\"version\":\"v%d\",\"content_hash\":\"%s\",\"needsAcceptance\":%s}",
            id, version, hash, p->accepted == version ? "false" : "true");
        return fixture_reply(reply, 200, json, limit);
    }
    if (!lstrcmpW(path, version == 1 ? L"api/agreements/current?version=v1" : L"api/agreements/current?version=v2")
        && !lstrcmpW(method, L"GET") && !data) {
        ++bodyAttempts;
        if (transientBody > 0) { --transientBody; return fixture_reply(reply, 503, "{}", limit); }
        ++reads;
        wsprintfA(json, "{\"type\":\"user_agreement\",\"version\":\"v%d\",\"summary\":\"%s\","
            "\"content_hash\":\"%s\",\"needsAcceptance\":%s,\"publishedAt\":\"2026-11-27T00:00:01Z\",\"body\":\"%s\"}",
            version, fixtureSummary, hash, p->accepted == version ? "false" : "true", badBody ? "wrong bytes" : fixtureBody[version]);
        return fixture_reply(reply, 200, json, limit);
    }
    if (!lstrcmpW(path, L"api/agreements/decisions") && !lstrcmpW(method, L"POST") && data) {
        JT t[64]; char action[12], requestId[37], observedHash[65], observedVersion[49], expectedVersion[49];
        int epoch;
        wsprintfA(expectedVersion, "v%d", version);
        if (jparse(data, lstrlenA(data), t, ARRAYSIZE(t)) <= 0
            || !jstr(data, t, jkey(data, t, 0, "version"), observedVersion, ARRAYSIZE(observedVersion))
            || !jstr(data, t, jkey(data, t, 0, "content_hash"), observedHash, ARRAYSIZE(observedHash))
            || !jstr(data, t, jkey(data, t, 0, "request_id"), requestId, ARRAYSIZE(requestId))
            || !jstr(data, t, jkey(data, t, 0, "action"), action, ARRAYSIZE(action))
            || lstrcmpA(expectedVersion, observedVersion) || lstrcmpA(hash, observedHash)) return FALSE;
        epoch = jint(data, t, jkey(data, t, 0, "epoch"), -1);
        if (lstrcmpA(action, "accept") && lstrcmpA(action, "withdraw")) return FALSE;
        ++submits;
        if (unknownConsent) return FALSE;
        if (epoch != p->epoch) return fixture_reply(reply, 409, "{}", limit);
        if (!badReceipt) {
            p->owner = owner; p->accepted = !lstrcmpA(action, "accept") ? version : 0;
            ++p->epoch; ++receipts;
        }
        wsprintfA(json, "{\"accepted\":%s,\"deviceId\":\"%s\",\"version\":\"v%d\",\"content_hash\":\"%s\","
            "\"epoch\":%d,\"request_id\":\"%s\",\"decidedAt\":\"2026-11-27T00:00:02Z\"}",
            lstrcmpA(action, "accept") ? "false" : "true", id, badReceipt ? 9 : version, hash, p->epoch, requestId);
        return fixture_reply(reply, 200, json, limit);
    }
    if (!lstrcmpW(path, L"api/agreements/consents") && !lstrcmpW(method, L"POST")
        && data && !lstrcmpA(data, version == 1 ? "{\"version\":\"v1\"}" : "{\"version\":\"v2\"}")) {
        ++submits;
        if (unknownConsent) return FALSE;
        if (!badReceipt) { p->owner = owner; p->accepted = version; ++p->epoch; ++receipts; }
        wsprintfA(json, "{\"accepted\":true,\"deviceId\":\"%s\",\"version\":\"v%d\",\"acceptedAt\":\"2026-11-27T00:00:02Z\"}",
            id, badReceipt ? 9 : version);
        return fixture_reply(reply, 200, json, limit);
    }
    return FALSE;
}
static BOOL fixture_agreement_reader(struct HOME_STATE *home, const WCHAR *header, const WCHAR *body, BOOL consent, BOOL isRebind) {
    (void)home; (void)header; (void)body;
    if (isRebind) { ++rebinds; return rebind; }
    if (consent) {
        ++prompts;
        if (approve && rotateAfterReader) version = 2;
        if (approve && advanceEpochAfterReader && enrolls > 0) ++fixtureProofs[enrolls - 1].epoch;
        return approve;
    }
    ++readonlyViews; return FALSE;
}
static PROJECT_PROOF *fixture_current_proof(const HA_NATIVE_OWNER *owner) {
    int i;
    for (i = 0; i < enrolls; ++i)
        if (!lstrcmpW(fixtureProofs[i].proof, owner->proof)) return &fixtureProofs[i];
    return NULL;
}
static BOOL fixture_withdraw_confirm(HOME_STATE *home) {
    PROJECT_PROOF *p = fixture_current_proof(home_agreement_subject(home));
    ++withdrawPrompts;
    if (withdrawApprove && withdrawEpochChange && p) ++p->epoch;
    return withdrawApprove;
}
/* Only the matrix owns this synthetic business registration. Keep the real
   home consent callback and both post-admission probes in the launch path. */
static const WCHAR matrixDevice[] = L"11111111-2222-4333-8444-555555555555";
static int matrixAdmissions, matrixQuota, matrixHealth;
static BOOL fixture_matrix_admit(const WCHAR *path, const WCHAR *base, const WCHAR *key,
    CX_DEVICE_HOST_MODE mode, BOOL diskless, DWORD timeout, CX_DEVICE_HOST_CONSENT verify,
    void *context, const CX_DEVICE_D04_OPS *d04, WCHAR *out, DWORD cap, WCHAR *error, DWORD errorCap) {
    HOME_STATE *home = (HOME_STATE *)context;
    WCHAR expected[CX_OPTIONS_PATH_CAP];
    if (!matrixActive) return cx_device_host_admit(path,base,key,mode,diskless,timeout,verify,context,d04,out,cap,error,errorCap);
    if (mode != CX_DEVICE_HOST_ORDINARY || diskless || !verify || cap < ARRAYSIZE(matrixDevice)
        || !cx_device_config_path(testOptions.dataDir, FALSE, expected, ARRAYSIZE(expected))
        || lstrcmpW(path, expected) || !lstrcmpiW(path, testOptions.configPath) || !verify(matrixDevice, context)
        || lstrcmpW(home->pendingOwner.base, base) || lstrcmpW(home->pendingOwner.key, key)
        || lstrcmpW(home->pendingOwner.device, matrixDevice)) return FALSE;
    ++matrixAdmissions;
    lstrcpyW(out, matrixDevice);
    return TRUE;
}
static BOOL fixture_matrix_probe(const WCHAR *base, const WCHAR *auth, const WCHAR *device,
    BOOL quota, CX_ADAPTER_REPLY *reply) {
    if (offline || lstrcmpW(base, L"https://127.0.0.1:1") || lstrcmpW(device, matrixDevice)
        || (lstrcmpW(auth,L"Bearer owned-a") && lstrcmpW(auth,L"Bearer owned-a-rotated"))) return FALSE;
    if (quota) ++matrixQuota; else ++matrixHealth;
    if (!quota && matrixFull)
        return ready_test_reply(reply, 403, "{\"code\":\"DEVICE_LIMIT_EXCEEDED\",\"reason\":\"limit-exceeded\",\"limit\":10,\"used\":11}");
    return ready_test_reply(reply, 200, quota
        ? "{\"schemaReady\":true,\"devices\":[{\"deviceId\":\"11111111-2222-4333-8444-555555555555\"}]}" : NULL);
}

/* Earlier clients kept an account-scoped DPAPI cache, plus a fallback
   anchor for revalidating a token rotation against the same account. */
static BOOL matrix_legacy_cache(HOME_STATE *home) {
    WCHAR source[128], scope[65], path[HA_PATH_CAP], anchor[HA_PATH_CAP], account[HA_PATH_CAP];
    DWORD n;
    char digest[65];
    HA_RECORD *r = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*r));
    BOOL exists = FALSE, ok = FALSE;
    if (!r || !cx_adapter_agreement_base(shared.adapterBaseUrl,source,ARRAYSIZE(source))) goto done;
    n = (DWORD)lstrlenW(source) + 1;
    lstrcpyW(source + n, matrixDevice);
    if (!cx_adapter_agreement_sha256((const BYTE *)source,(n + ARRAYSIZE(matrixDevice)) * sizeof(WCHAR),digest)
        || !MultiByteToWideChar(CP_UTF8,0,digest,-1,scope,ARRAYSIZE(scope))
        || !ha_path(home,scope,"device",path) || !ha_load(path,scope,r,&exists) || !exists
        || !ha_cached_body(r) || lstrcmpW(r->proof,fixtureProofs[0].proof)
        || !ha_hash_text(shared.apiKey,r->tokenHash)
        || !ha_path(home,scope,r->tokenHash,account) || !ha_path(home,scope,NULL,anchor)
        || !ha_store(home,account,scope,r) || !ha_store(home,anchor,scope,r) || !DeleteFileW(path)) goto done;
    fixtureProofs[0].owner = 1;
    ok = TRUE;
done:
    ha_free_record(r);
    return ok;
}

static void ordinary(HOME_STATE *home, DWORD op) {
    DWORD begin = GetTickCount();
    home_begin(home, op, op == HOME_EDGE ? L"edge" : L"chrome", &shared);
    while (home->worker && GetTickCount() - begin < 7000) {
        clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
    }
    clear_messages();
    check(!home->worker, "ordinary worker returned (native browser remains stubbed)");
}
static HOME_STATE *make_profile(void) {
    HOME_STATE *state = make_home();
    home_copy(state->deviceId, CX_DEVICE_ID_CAP, matrixDevice);
    return state;
}

static HWND readerWindow;
static BOOL CALLBACK owned_reader_window(HWND window, LPARAM unused) {
    WCHAR klass[64];
    (void)unused;
    if (GetClassNameW(window, klass, ARRAYSIZE(klass)) && !lstrcmpW(klass, HA_READER) && GetDlgItem(window, HA_ACCEPT)) {
        readerWindow = window; return FALSE;
    }
    return TRUE;
}
static DWORD WINAPI owned_reader(void *state) {
    WCHAR text[1024]; DWORD i;
    for (i = 0; i < ARRAYSIZE(text) - 1; ++i) text[i] = i % 8 == 7 ? L'\n' : L'x';
    text[i] = 0;
    return ha_reader((HOME_STATE *)state, L"Owned test of real native HTML-free text reader", text, TRUE, FALSE);
}
static void owned_real_reader_tests(HOME_STATE *state) {
    DWORD id, result = 99, start = GetTickCount();
    HANDLE thread = CreateThread(NULL, 0, owned_reader, state, 0, &id);
    HWND edit, accept;
    readerWindow = NULL;
    if (!thread) { check(FALSE, "owned reader thread"); return; }
    while (!readerWindow && GetTickCount() - start < 3000) {
        EnumThreadWindows(id, owned_reader_window, 0); Sleep(25);
    }
    if (!readerWindow) {
        check(FALSE, "owned native agreement reader visible");
        InterlockedExchange(&state->agreementCancelled, 1);
        WaitForSingleObject(thread, 2000); CloseHandle(thread); return;
    }
    edit = GetDlgItem(readerWindow, HA_BODY); accept = GetDlgItem(readerWindow, HA_ACCEPT);
    check(edit && accept && !IsWindowEnabled(accept), "native reader starts with consent disabled");
    SendMessageW(readerWindow, WM_COMMAND, MAKEWPARAM(HA_ACCEPT, BN_CLICKED), (LPARAM)accept);
    check(IsWindow(readerWindow), "pre-bottom click cannot confirm");
    SendMessageW(edit, EM_SETSEL, (WPARAM)-1, -1);
    SendMessageW(edit, EM_SETSEL, GetWindowTextLengthW(edit), GetWindowTextLengthW(edit));
    SendMessageW(edit, EM_SCROLLCARET, 0, 0);
    SendMessageW(edit, WM_VSCROLL, SB_BOTTOM, 0);
    Sleep(4700);
    SendMessageW(readerWindow, WM_COMMAND, MAKEWPARAM(HA_ACCEPT, BN_CLICKED), (LPARAM)accept);
    check(IsWindow(readerWindow) && !IsWindowEnabled(accept), "bottom reached but under 5s cannot confirm");
    Sleep(550);
    check(IsWindowEnabled(accept), "real bottom scroll and 5s make confirm available");
    SendMessageW(readerWindow, WM_COMMAND, MAKEWPARAM(HA_ACCEPT, BN_CLICKED), (LPARAM)accept);
    if (WaitForSingleObject(thread, 1500) != WAIT_OBJECT_0) {
        PostMessageW(readerWindow, WM_CLOSE, 0, 0); WaitForSingleObject(thread, 1500);
    }
    (void)GetExitCodeThread(thread, &result);
    check(result == 1, "real native reader accepts only explicit timely action");
    CloseHandle(thread);

    readerWindow = NULL; result = 99; start = GetTickCount();
    thread = CreateThread(NULL, 0, owned_reader, state, 0, &id);
    if (!thread) { check(FALSE, "owned cancel reader thread"); return; }
    while (!readerWindow && GetTickCount() - start < 3000) {
        EnumThreadWindows(id, owned_reader_window, 0); Sleep(25);
    }
    if (readerWindow) SendMessageW(readerWindow, WM_CLOSE, 0, 0);
    else InterlockedExchange(&state->agreementCancelled, 1);
    WaitForSingleObject(thread, 1500);
    (void)GetExitCodeThread(thread, &result);
    check(readerWindow && result == 0, "closing real native reader is not consent");
    CloseHandle(thread);
}

static DWORD WINAPI owned_withdraw_reader(void *state) {
    return ha_reader_show((HOME_STATE *)state, L"Owned native decision controls", L"Fixture text", FALSE, FALSE, TRUE);
}

static void owned_real_withdraw_confirmation(HOME_STATE *state) {
    DWORD i;
    for (i = 0; i < 2; ++i) {
        DWORD id, result = 99, start = GetTickCount();
        HANDLE thread = CreateThread(NULL, 0, owned_withdraw_reader, state, 0, &id);
        readerWindow = NULL;
        if (!thread) { check(FALSE, "owned withdrawal confirmation thread"); return; }
        while (!readerWindow && GetTickCount() - start < 3000) {
            EnumThreadWindows(id, owned_reader_window, 0); Sleep(25);
        }
        if (!readerWindow) InterlockedExchange(&state->agreementCancelled, 1);
        else if (!i) SendMessageW(readerWindow, WM_CLOSE, 0, 0);
        else {
            HWND accept = GetDlgItem(readerWindow, HA_ACCEPT), cancel = GetDlgItem(readerWindow, HA_CANCEL);
            WCHAR text[40];
            check(accept && IsWindowEnabled(accept) && GetWindowTextW(accept, text, ARRAYSIZE(text))
                && !lstrcmpW(text, L"撤回同意"), "real withdrawal confirmation distinctly names the action");
            SendMessageW(readerWindow, WM_COMMAND, MAKEWPARAM(HA_ACCEPT, BN_CLICKED), (LPARAM)cancel);
            check(IsWindow(readerWindow), "wrong native control cannot confirm withdrawal");
            SendMessageW(readerWindow, WM_COMMAND, MAKEWPARAM(HA_ACCEPT, BN_CLICKED), (LPARAM)accept);
        }
        if (WaitForSingleObject(thread, 1500) != WAIT_OBJECT_0) {
            InterlockedExchange(&state->agreementCancelled, 1);
            WaitForSingleObject(thread, 1500);
        }
        (void)GetExitCodeThread(thread, &result);
        check(readerWindow && result == i, i ? "explicit real native button confirms withdrawal"
            : "closing real native withdrawal dialog is cancellation");
        CloseHandle(thread);
        InterlockedExchange(&state->agreementCancelled, 0);
    }
}

#include "owned-agreement-reader-layout.inc"

void HomeOwnedAgreementMatrixMain(void) {
    HOME_STATE *state;
    matrixActive = TRUE;
    if (!SetEnvironmentVariableW(L"LOCALAPPDATA", L"C:\\owned-matrix")) ExitProcess(2);
    fetchEntered = CreateEventW(NULL, TRUE, FALSE, NULL);
    fetchRelease = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!fetchEntered || !fetchRelease) ExitProcess(2);
    cx_options_init(&testOptions); cx_home_config_init(&shared);
    testOptions.configPathSet = testOptions.dataDirSet = TRUE;
    lstrcpyW(testOptions.configPath, L"startup-only.json");
    {
        WCHAR temp[MAX_PATH];
        DWORD n = GetTempPathW(ARRAYSIZE(temp), temp);
        if (!n || n >= ARRAYSIZE(temp) || !GetTempFileNameW(temp, L"cxm", 0, testOptions.dataDir)
            || !DeleteFileW(testOptions.dataDir) || !CreateDirectoryW(testOptions.dataDir, NULL)) ExitProcess(2);
    }
    home_copy(shared.adapterBaseUrl, CX_HOME_ADAPTER_URL_CAP, L"https://127.0.0.1:1/");
    home_copy(shared.apiKey, CX_HOME_API_KEY_CAP, L"owned-a");
    home_instance = GetModuleHandleW(NULL); home_default_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    if (!home_register_class()) ExitProcess(3);
    mockCachePackage = TRUE;
    state = make_profile();
    ordinary(state, HOME_EDGE);
    check(enrolls == 1 && prompts == 1 && submits == 0 && browserStarts == 0,
        "fresh unknown/closed reader blocks launch and sends no consent");
    approve = TRUE;
    ordinary(state, HOME_CHROME);
    check(enrolls == 1 && submits == 1 && receipts == 1 && browserStarts == 1,
        "same exact proof -> explicit receipt plus current status admits Chrome");
    {
        HOME_NATIVE_SCOPE *scope = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*scope));
        int oldQuota = matrixQuota, oldHealth = matrixHealth;
        if (!scope) ExitProcess(4);
        scope->home = state; scope->owner = state->admittedOwner;
        matrixFull = TRUE;
        check(!home_ordinary_verify_channel(scope) && !scope->revoked && !scope->cacheAllowed,
            "over-quota business access and cache are denied without revoking the session");
        check(!home_ordinary_window_ready(state, &scope->owner), "opening an over-quota window needs explicit confirmation");
        state->quotaAcknowledged = TRUE;
        check(home_ordinary_window_ready(state, &scope->owner) && !home_ordinary_verify_channel(scope),
            "opening a local window is separate from server permission");
        state->quotaAcknowledged = matrixFull = FALSE;
        check(home_ordinary_verify_channel(scope) && scope->cacheAllowed,
            "a live verification recovers after the reported count drops");
        check(matrixQuota == oldQuota + 5 && matrixHealth == oldHealth + 5, "each retry rechecks the service");
        HeapFree(GetProcessHeap(), 0, scope);
    }
    check(matrix_legacy_cache(state), "old account-bound consent and verified DPAPI cache installed");
    free_home(state);
    state = make_profile(); // new HOME_STATE, same host and disk
    home_copy(shared.apiKey, CX_HOME_API_KEY_CAP, L"owned-a-rotated");
    ordinary(state, HOME_EDGE);
    check(enrolls == 1 && submits == 1 && browserStarts == 2,
        "same host and source, rotated same-account token revalidates receipt for Edge");
    free_home(state); state = make_profile();
    home_copy(shared.apiKey, CX_HOME_API_KEY_CAP, L"owned-b");
    ordinary(state, HOME_EDGE);
    check(enrolls == 1 && rebinds == 1 && browserStarts == 2,
        "different account cannot inherit previous host consent");
    rebind = TRUE; approve = FALSE;
    ordinary(state, HOME_EDGE);
    check(enrolls == 2 && submits == 1 && browserStarts == 2 && fixtureProofs[0].owner == 1
        && fixtureProofs[0].accepted == 1 && !fixtureProofs[1].owner && !fixtureProofs[1].accepted,
        "explicit re-enrollment is not consent for the new account");
    free_home(state); state = make_profile();
    home_copy(shared.apiKey, CX_HOME_API_KEY_CAP, L"owned-a");
    approve = TRUE; offline = TRUE;
    ordinary(state, HOME_EDGE);
    check(browserStarts == 2 && readonlyViews > 0, "offline with verified historical body is display-only");
    offline = FALSE; version = 2; badBody = TRUE;
    ordinary(state, HOME_EDGE);
    check(submits == 1 && browserStarts == 2, "malformed v2 body cannot replace cache or start");
    badBody = FALSE; badReceipt = TRUE;
    ordinary(state, HOME_EDGE);
    check(submits == 2 && receipts == 1 && browserStarts == 2,
        "wrong v2 receipt can never count as authorization");
    badReceipt = FALSE;
    ordinary(state, HOME_EDGE);
    check(submits == 3 && receipts == 2 && browserStarts == 3 && !fixtureProofs[1].owner
        && fixtureProofs[1].accepted == 2 && fixtureProofs[0].owner == 1 && fixtureProofs[0].accepted == 1,
        "verified v2 receipt and live status admit");
    free_home(state); state = make_profile();
    home_copy(shared.adapterBaseUrl, CX_HOME_ADAPTER_URL_CAP, L"https://127.0.0.1:2/");
    approve = FALSE;
    ordinary(state, HOME_CHROME);
    check(enrolls == 3 && browserStarts == 3 && reads >= 4, "another HTTPS service never uses old proof or consent");
    home_copy(shared.adapterBaseUrl, CX_HOME_ADAPTER_URL_CAP, L"https://127.0.0.1:3/");
    approve = TRUE; version = 1; rotateAfterReader = TRUE;
    ordinary(state, HOME_EDGE);
    check(enrolls == 4 && submits == 3 && browserStarts == 3, "release advances after reading: no stale submit or start");
    check(matrixAdmissions == 3 && matrixQuota == 8 && matrixHealth == 8,
        "only signed launches reach business admission, quota and health probes");
    {
        CX_ADAPTER_REPLY rejected = {0};
        check(!cx_adapter_agreement_request(L"http://127.0.0.2:1", L"POST", L"api/agreements/devices",
            NULL, NULL, NULL, HA_SMALL_LIMIT, &rejected) && rejected.status == 0,
            "native agreement transport cannot send a proof over non-loopback HTTP");
        check(!cx_adapter_agreement_request(L"https://127.0.0.1:1", L"POST", L"api/other",
            NULL, NULL, NULL, HA_SMALL_LIMIT, &rejected) && rejected.status == 0,
            "native agreement transport is limited to the four agreement endpoints");
    }
    owned_real_reader_tests(state);
    owned_agreement_reader_layout_tests(state);
    free_home(state);
    CloseHandle(fetchEntered); CloseHandle(fetchRelease);
    SecureZeroMemory(&shared, sizeof(shared));
    ExitProcess(failures ? 1 : 0);
}

/* First-use policy: actual native agreement gate, owned synthetic provider,
 * captured reader, and RAM cache only. Never launches a real browser. */
void HomeOwnedAgreementOnlineFirstMain(void) {
    static const WCHAR candidate[] = L"11111111-2222-4333-8444-555555555550";
    HA_NATIVE_OWNER owner = {0};
    HOME_STATE *state;
    int priorViews;
    cx_options_init(&testOptions);
    cx_home_config_init(&shared);
    testOptions.noDiskWrite = TRUE;
    home_instance = GetModuleHandleW(NULL);
    home_default_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    if (!home_register_class()) ExitProcess(3);
    state = make_home();
    state->ordinaryLayout = TRUE;
    home_copy(state->pendingConfig.adapterBaseUrl, CX_HOME_ADAPTER_URL_CAP, L"https://127.0.0.1:1/");
    home_copy(state->pendingConfig.apiKey, CX_HOME_API_KEY_CAP, L"owned-a");

    offline = TRUE;
    check(!home_agreement_admit_for(state, candidate, &owner)
        && !state->agreementMemory && !prompts && !readonlyViews && !submits && !owner.version[0],
        "cold offline rejects without showing any agreement or creating consent");
    check(!lstrcmpW(state->error, L"无法在线核对当前用户协议，普通浏览器会话未启动。首次请联网获取当前协议并签署。"),
        "cold offline instructs the user to fetch and sign the current agreement online");

    offline = FALSE;
    check(!home_agreement_admit_for(state, candidate, &owner)
        && enrolls == 1 && reads == 1 && prompts == 1 && !submits && !owner.version[0],
        "even after fetching current agreement online, no explicit approval means no consent or admission");
    approve = TRUE;
    check(home_agreement_admit_for(state, candidate, &owner)
        && prompts == 2 && submits == 1 && receipts == 1 && !lstrcmpA(owner.version, "v1"),
        "first admission needs explicit approval, exact online receipt and current status");

    offline = TRUE;
    SecureZeroMemory(&owner, sizeof(owner));
    priorViews = readonlyViews;
    check(!home_agreement_admit_for(state, candidate, &owner)
        && readonlyViews == priorViews + 1 && submits == 1 && receipts == 1 && !owner.version[0],
        "previously verified fetched text is read-only and cannot replace live authorization");
    ha_free_record(state->agreementMemory);
    state->agreementMemory = NULL;
    free_home(state);
    ExitProcess(failures ? 1 : 0);
}

/* Actual native gate with only the first-party fixture provider/reader stubbed. */
static DWORD WINAPI owned_release_cache_lock(void *file) {
    Sleep(220);
    CloseHandle((HANDLE)file);
    return 0;
}
static void owned_agreement_cache_backoff(HOME_STATE *state, const WCHAR *candidate, HA_NATIVE_OWNER *owner) {
    WCHAR base[CX_HOME_ADAPTER_URL_CAP], input[CX_HOME_ADAPTER_URL_CAP + CX_DEVICE_ID_CAP + 2];
    WCHAR scope[65], path[HA_PATH_CAP] = {0}, anchor[HA_PATH_CAP] = {0}, temp[MAX_PATH], device[CX_OPTIONS_PATH_CAP];
    char hash[65];
    DWORD len, begin;
    HANDLE file, thread;
    int oldPrompts, oldSubmits;
    testOptions.noDiskWrite = FALSE;
    testOptions.dataDirSet = TRUE;
    len = GetTempPathW(ARRAYSIZE(temp), temp);
    if (!len || len >= ARRAYSIZE(temp) || !GetTempFileNameW(temp, L"cxA", 0, testOptions.dataDir)
        || !DeleteFileW(testOptions.dataDir) || !CreateDirectoryW(testOptions.dataDir, NULL)
        || !cx_device_config_path(testOptions.dataDir, TRUE, device, ARRAYSIZE(device))) {
        check(FALSE, "owned cache temporary profile"); return;
    }
    if (!cx_adapter_agreement_base(state->pendingConfig.adapterBaseUrl, base, ARRAYSIZE(base))) {
        check(FALSE, "owned disk cache base"); goto done;
    }
    lstrcpyW(input, base); len = (DWORD)lstrlenW(input) + 1;
    lstrcpyW(input + len, candidate); len += (DWORD)lstrlenW(candidate) + 1;
    if (!cx_adapter_agreement_sha256((BYTE *)input, len * sizeof(WCHAR), hash)
        || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, hash, -1, scope, ARRAYSIZE(scope))
        || !ha_path(state, scope, "device", path) || !ha_path(state, scope, NULL, anchor)) {
        check(FALSE, "owned device cache path"); goto done;
    }
    /* A user-triggered verification without a registration receipt must
       present the agreement before any other network feature. */
    {
        char seed[160];
        DWORD written = 0;
        DWORD bytes = wsprintfA(seed, "{\"settings\":{\"common.settings.device-id\":\"%S\"}}", candidate);
        file = CreateFileW(device, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file == INVALID_HANDLE_VALUE) { check(FALSE, "owned startup settings file"); goto done; }
        if (!WriteFile(file, seed, bytes, &written, NULL) || written != bytes) {
            CloseHandle(file); check(FALSE, "owned startup settings seed"); goto done;
        }
        CloseHandle(file);
        shared = state->pendingConfig;
        oldPrompts = prompts; oldSubmits = submits;
        approve = FALSE;
        begin = GetTickCount();
        home_initialize_device(state);
        while (state->worker && GetTickCount() - begin < 6000) {
            clear_messages(); MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
        }
        if (state->worker) ExitProcess(7);
        check(prompts == oldPrompts + 1 && submits == oldSubmits && !state->deviceInitialized
            && !state->operationOK && !cachedFetches && !quotaCalls && !reportCalls && !browserStarts,
            "explicit verification without a confirmed registration prompts before any ordinary network feature");
        state->pendingConfig = shared;
        approve = TRUE;
    }
    if (!home_agreement_admit_for(state, candidate, owner)) {
        check(FALSE, "owned disk cache seed"); goto done;
    }
    check(TRUE, "owned disk cache seed");
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) { check(FALSE, "owned device cache file lock"); goto done; }
    thread = CreateThread(NULL, 0, owned_release_cache_lock, file, 0, NULL);
    if (!thread) { CloseHandle(file); check(FALSE, "owned cache unlock thread"); goto done; }
    oldPrompts = prompts; oldSubmits = submits;
    begin = GetTickCount();
    check(home_agreement_admit_for(state, candidate, owner)
        && GetTickCount() - begin >= 200 && prompts == oldPrompts && submits == oldSubmits,
        "real temporary cache sharing violation is retried without showing or resubmitting consent");
    WaitForSingleObject(thread, 2000); CloseHandle(thread);
done:
    if (path[0]) DeleteFileW(path);
    if (anchor[0]) DeleteFileW(anchor);
    DeleteFileW(device);
    wsprintfW(device, L"%s\\device", testOptions.dataDir); RemoveDirectoryW(device);
    wsprintfW(device, L"%s\\agreements", testOptions.dataDir); RemoveDirectoryW(device);
    RemoveDirectoryW(testOptions.dataDir);
}

/* Use the real agreement reader path and mock only its provider and
   confirmation controls. No bearer is needed to consent or withdraw. */
static void owned_device_consent_without_key(void) {
    const WCHAR *keys[] = {L"owned-a", L"owned-a-rotated", L"owned-b"};
    HOME_STATE *state;
    PROJECT_PROOF *subject;
    WCHAR candidate[CX_DEVICE_ID_CAP];
    int firstEnroll = enrolls, firstSubmit = submits, firstPrompt = prompts, views;
    DWORD i;
    cx_options_init(&testOptions); cx_home_config_init(&shared);
    testOptions.noDiskWrite = TRUE;
    state = make_home();
    state->ordinaryLayout = TRUE;
    state->operation = HOME_AGREEMENT_REVIEW;
    home_copy(state->pendingConfig.adapterBaseUrl, CX_HOME_ADAPTER_URL_CAP, L"https://device.fixture.invalid");
    approve = TRUE;
    check(home_review_agreement(state) && state->pendingOwner.deviceOnly && !state->pendingOwner.key[0]
        && !state->deviceInitialized && !state->pendingAdmitted && !state->admittedOwner.key[0]
        && enrolls == firstEnroll + 1 && submits == firstSubmit + 1 && prompts == firstPrompt + 1,
        "ordinary consent is device-only and does not admit a business device");
    subject = fixture_current_proof(&state->pendingOwner);
    if (!subject) ExitProcess(9);
    check(!subject->owner && subject->accepted == version, "the server decision carries no account identity");
    home_copy(candidate, ARRAYSIZE(candidate), state->pendingOwner.device);
    CopyMemory(&state->agreementOwner, &state->pendingOwner, sizeof(state->agreementOwner));
    views = readonlyViews;
    check(home_review_agreement(state) && readonlyViews == views + 1 && submits == firstSubmit + 1,
        "an accepted device can view the current body again without another signature");
    state->operation = HOME_ORDINARY_ADMIT;
    check(!home_ordinary_candidate(candidate, state) && !state->pendingAdmitted,
        "a signed device without a token cannot authorize business access");
    home_copy(state->pendingConfig.apiKey, CX_HOME_API_KEY_CAP, L"unrecognized");
    check(!home_ordinary_candidate(candidate, state) && !state->pendingAdmitted,
        "an unrecognized token is rejected separately from valid device consent");
    for (i = 0; i < ARRAYSIZE(keys); ++i) {
        home_copy(state->pendingConfig.apiKey, CX_HOME_API_KEY_CAP, keys[i]);
        check(home_ordinary_candidate(candidate, state) && state->pendingOwner.deviceOnly
            && !lstrcmpW(state->pendingOwner.key, keys[i]) && !lstrcmpW(state->pendingOwner.proof, subject->proof)
            && !subject->owner && !state->pendingAdmitted && enrolls == firstEnroll + 1 && submits == firstSubmit + 1,
            "changing the bearer rechecks business eligibility without copying or repeating the device signature");
    }
    SecureZeroMemory(state->pendingConfig.apiKey, sizeof(state->pendingConfig.apiKey));
    withdrawApprove = TRUE; withdrawEpochChange = FALSE;
    check(home_ordinary_withdraw(state) && !subject->accepted && !subject->owner && submits == firstSubmit + 2
        && home_agreement_withdrawal_held(state), "the device can withdraw after the token was removed");
    ha_free_record(state->agreementMemory);
    state->agreementMemory = NULL;
    free_home(state);
}

#include "owned-agreement-restart-tests.inc"
#include "owned-question-cache-tests.inc"

void HomeOwnedAgreementBackoffMain(void) {
    static const WCHAR candidate[] = L"11111111-2222-4333-8444-555555555550";
    HA_NATIVE_OWNER owner = {0};
    HOME_STATE *state;
    DWORD begin, elapsed;
    int oldStatus, oldAttempts, oldPrompts, oldViews, oldSubmits;
    PROJECT_PROOF *withdrawProof;
    BOOL recovered;
    cx_options_init(&testOptions);
    cx_home_config_init(&shared);
    testOptions.noDiskWrite = TRUE;
    home_instance = GetModuleHandleW(NULL);
    home_default_font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    if (!home_register_class()) ExitProcess(3);
    state = make_home();
    state->ordinaryLayout = TRUE;
    home_copy(state->pendingConfig.adapterBaseUrl, CX_HOME_ADAPTER_URL_CAP, L"https://127.0.0.1:1/");
    home_copy(state->pendingConfig.apiKey, CX_HOME_API_KEY_CAP, L"owned-a");

    transientStatus = 1; transientBody = 1; approve = TRUE;
    begin = GetTickCount();
    recovered = home_agreement_admit_for(state, candidate, &owner);
    check(recovered
        && statusAttempts == 4 && bodyAttempts == 2 && prompts == 1 && enrolls == 1 && submits == 1
        && receipts == 1 && !lstrcmpA(owner.version, "v1"),
        "status transport and body 503 recover within the same gate; one explicit consent, one enrollment");
    elapsed = GetTickCount() - begin;
    check(elapsed >= 200 && elapsed < 4000, "recovered reads use a bounded nonzero delay");
    if (!recovered) {
        transientStatus = transientBody = 0;
        check(home_agreement_admit_for(state, candidate, &owner), "seed old body independently of recovery assertion");
    }

    /* Summary is metadata, not covered by the agreement body hash. The
       identical release bytes must not make an altered summary reviewed. */
    {
        HA_RECORD *record = state->agreementMemory;
        HA_STATUS accepted = {0}; BOOL reviewed = FALSE; int i;
        lstrcpyA(accepted.version,owner.version); lstrcpyA(accepted.hash,owner.hash);
        for (i = 0; i < 2 && record; ++i) {
            fixtureSummary = i ? CX_D04_SUMMARY " " : CX_D04_SUMMARY;
            reviewed = FALSE;
#ifdef HA_D04_METADATA_CHECK
            check(ha_current(state,NULL,owner.base,L"Bearer owned-a",record,&accepted,&reviewed)
#else
            check(ha_current(state,NULL,owner.base,L"Bearer owned-a",record,&accepted)
#endif
                && reviewed == !i,i ? "altering only the summary keeps ordinary notice valid but never authorizes status"
                    : "reviewed UTF-8 summary is verified on the online document, independently of cached bytes");
        }
        fixtureSummary = "fixture";
    }
    /* Equal epochs on different releases, or a different registration instance,
       cannot satisfy a previously recorded grant. */
    {
        WCHAR first[65], next[65], other[65];
        HA_NATIVE_OWNER *alternate = (HA_NATIVE_OWNER *)HeapAlloc(GetProcessHeap(),0,sizeof(owner));
        if (!alternate) ExitProcess(3);
        CopyMemory(alternate,&owner,sizeof(owner));
        alternate->hash[0] = owner.hash[0] == 'a' ? 'b' : 'a';
#ifdef CX_DEVICE_D04_INSTANCE_PIN
        check(home_d04_subject(&owner,candidate,first) && home_d04_subject(alternate,candidate,next)
            && home_d04_subject(&owner,L"11111111-2222-4333-8444-555555555559",other)
#else
        check(home_d04_subject(&owner,first) && home_d04_subject(alternate,next) && home_d04_subject(&owner,other)
#endif
            && lstrcmpW(first,next) && lstrcmpW(first,other),
            "prior D04 subject cannot cross reviewed release bytes or admission instance");
        SecureZeroMemory(alternate,sizeof(owner)); HeapFree(GetProcessHeap(),0,alternate);
    }
    version = 2; transientBody = 9;
    oldAttempts = bodyAttempts; oldPrompts = prompts; oldViews = readonlyViews;
    ZeroMemory(&owner, sizeof(owner));
    check(!home_agreement_admit_for(state, candidate, &owner)
        && bodyAttempts - oldAttempts == 3 && prompts == oldPrompts && readonlyViews == oldViews + 1
        && submits == 1 && state->agreementMemory && !lstrcmpA(state->agreementMemory->version, "v1"),
        "body retry exhausts after three attempts; old verified text remains read-only, no new consent");

    transientBody = 0; badBody = TRUE; oldAttempts = bodyAttempts; oldPrompts = prompts;
    check(!home_agreement_admit_for(state, candidate, &owner)
        && bodyAttempts - oldAttempts == 1 && prompts == oldPrompts && submits == 1,
        "permanent digest mismatch is never retried and cannot show a consent prompt");

    badBody = FALSE; unknownConsent = TRUE;
    check(!home_agreement_admit_for(state, candidate, &owner) && submits == 2 && receipts == 1,
        "unknown consent POST result is not retried");
    unknownConsent = FALSE;

    transientStatus = 9; cancelOnRead = TRUE; cancelFlag = &state->agreementCancelled; oldStatus = statusAttempts;
    begin = GetTickCount();
    check(!home_agreement_admit_for(state, candidate, &owner)
        && statusAttempts - oldStatus == 1 && !owner.version[0] && submits == 2
        && GetTickCount() - begin < 500, "cancelled read never waits out the budget, retries or grants");
    cancelFlag = NULL;
    transientStatus = 0;
    InterlockedExchange(&state->agreementCancelled, 0);
    owned_agreement_cache_backoff(state, candidate, &owner);
    fixtureProofs[enrolls - 1].accepted = 0;
    advanceEpochAfterReader = TRUE;
    oldAttempts = submits;
    check(!home_agreement_admit_for(state, candidate, &owner) && submits == oldAttempts,
        "same version after another decision changed epoch does not rebind the user's old click");
    advanceEpochAfterReader = FALSE;
    badDecisionEpoch = TRUE;
    oldPrompts = prompts;
    check(!home_agreement_admit_for(state, candidate, &owner) && prompts == oldPrompts,
        "malformed decision epoch fails closed, not a legacy fallback");
    badDecisionEpoch = FALSE;

    /* In-memory verified setup gives this harness only the exact synthetic
       owner; the production operation requires a writable/confirmed host. */
    testOptions.noDiskWrite = TRUE;
    check(home_agreement_admit_for(state, candidate, &owner) && owner.epoch[0],
        "explicit decision establishes the exact native owner and revision");
    legacyDecisionRead = TRUE;
    oldSubmits = submits;
    check(home_agreement_admit_for(state, candidate, &owner) && !owner.epoch[0] && submits == oldSubmits,
        "legacy 404 fallback revalidates already accepted consent without a write");
    legacyDecisionRead = FALSE;
    check(home_agreement_admit_for(state, candidate, &owner) && owner.epoch[0],
        "modern server revalidation retains a current decision epoch");
    testOptions.noDiskWrite = FALSE;
    state->deviceInitialized = TRUE;
    CopyMemory(&state->admittedOwner, &owner, sizeof(owner));
    withdrawProof = fixture_current_proof(&owner);
    check(withdrawProof != NULL, "test found the exact native consent proof");
    if (!withdrawProof) ExitProcess(1);
    home_copy(state->deviceId, ARRAYSIZE(state->deviceId), L"11111111-2222-4333-8444-555555555559");
    check(!home_ordinary_withdraw(state) && submits == oldSubmits && !withdrawPrompts,
        "withdrawal does not use another or unconfirmed native device");
    home_copy(state->deviceId, ARRAYSIZE(state->deviceId), candidate);
    check(!home_ordinary_withdraw(state) && submits == oldSubmits && withdrawPrompts == 1
        && !home_agreement_withdrawal_held(state), "native cancel sends no decision and preserves current local state");

    withdrawApprove = TRUE;
    withdrawEpochChange = TRUE;
    check(!home_ordinary_withdraw(state) && submits == oldSubmits + 1 && withdrawPrompts == 2
        && home_agreement_withdrawal_held(state) && withdrawProof->accepted == version,
        "a stale native withdrawal does not retry or stay authorized after an ambiguous decision");
    testOptions.noDiskWrite = TRUE;
    check(!home_agreement_admit_for(state, candidate, &owner) && submits == oldSubmits + 1,
        "stale pending local withdrawal cannot be undone by reading old accepted authorization");
    testOptions.noDiskWrite = FALSE;
    withdrawEpochChange = FALSE;
    check(home_ordinary_withdraw(state) && submits == oldSubmits + 2 && withdrawPrompts == 3
        && !withdrawProof->accepted && home_agreement_withdrawal_held(state),
        "confirmed native withdrawal sends once, verifies pending status and holds diagnostics");
    check(!home_ordinary_withdraw(state) && submits == oldSubmits + 2 && withdrawPrompts == 3,
        "already withdrawn current device does not send a duplicate decision");
    testOptions.noDiskWrite = TRUE;
    approve = FALSE;
    check(!home_agreement_admit_for(state, candidate, &owner) && submits == oldSubmits + 2,
        "declining the fresh read after withdrawal still denies");
    approve = TRUE;
    check(home_agreement_admit_for(state, candidate, &owner) && submits == oldSubmits + 3
        && !home_agreement_withdrawal_held(state), "explicit new reading and matching current decision lifts local hold");
    owned_real_withdraw_confirmation(state);
    ha_free_record(state->agreementMemory);
    state->agreementMemory = NULL;
    free_home(state);
    owned_device_consent_without_key();
    owned_agreement_restart_tests();
    owned_question_cache_tests();
    ExitProcess(failures ? 1 : 0);
}
