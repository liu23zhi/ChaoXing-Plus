/* Fixture executable only. Include the product unit to observe, not replace,
   its real WinHTTP operations in the untrusted negative control. The trusted
   path uses only the public consent surface with unmodified WinHTTP I/O. */
#include "../../../windows/native-source/adapter-account.c"
#include <stdio.h>
#include <string.h>

#ifndef _M_IX86
#error Build this fixture as native Windows x86.
#endif

typedef struct {
    CX_OWNED_RUN_GRANT grant;
    WCHAR origin[32];
#ifdef CX_T07_OWNED_CONSENT_PIPE
    INTERNET_PORT port;
    BOOL coldConsentPipe;
#endif
    unsigned currentChecks;
    unsigned reviewed;
} FIXTURE;

#ifdef CX_T07_D16_VISIBLE_PIPE
static BOOL d16PipeInput;
#endif

static BOOL fixture_pipe_available(HANDLE input, DWORD *available) {
    if (PeekNamedPipe(input, NULL, 0, NULL, available, NULL)) return TRUE;
#ifdef CX_T07_D16_VISIBLE_PIPE
    /* Wine can report an inherited Unix pipe as FILE_TYPE_PIPE while not
       supporting PeekNamedPipe for it. In the opt-in mode only, ReadFile may
       block; the process watchdog already bounds every stage and this read. */
    if (d16PipeInput && GetLastError() == ERROR_NOT_SUPPORTED && GetFileType(input) == FILE_TYPE_PIPE) {
        *available = 1;
        return TRUE;
    }
#endif
    return FALSE;
}

/* One bounded ASCII record per stage, only from the runner's private pipe.
   Reject partial records, embedded CR/NUL and text-mode stdin redirection. */
static BOOL read_record(HANDLE input, char *out, DWORD cap) {
    ULONGLONG started = GetTickCount64();
    DWORD len = 0;
    BOOL sawCR = FALSE;
    while (GetTickCount64() - started < 30000) {
        DWORD available, count;
        unsigned char ch;
        if (!fixture_pipe_available(input, &available)) return FALSE;
        if (!available) { Sleep(10); continue; }
        if (!ReadFile(input, &ch, 1, &count, NULL) || count != 1) return FALSE;
        if (ch == '\n') {
            out[len] = '\0';
            return len != 0;
        }
        if (sawCR) return FALSE;
        if (ch == '\r') { sawCR = TRUE; continue; }
        if (ch < 0x20 || ch > 0x7e || len + 1 >= cap) return FALSE;
        out[len++] = (char)ch;
    }
    return FALSE;
}

static BOOL read_grant(HANDLE input, FIXTURE *fixture) {
    char line[384], *fields[4], *end;
    WCHAR token[257], identity[65], expiry[41];
    unsigned port = 0, i;
    size_t n;
    BOOL ok = FALSE;
    if (!read_record(input, line, (DWORD)sizeof(line))) goto done;
    fields[0] = line;
    for (i = 0; i < 3; ++i) {
        end = strchr(fields[i], ' ');
        if (!end || end == fields[i]) goto done;
        *end = '\0'; fields[i + 1] = end + 1;
    }
    n = strlen(fields[0]);
    if (!n || n > 5) goto done;
    for (i = 0; i < n; ++i) {
        char ch = fields[0][i];
        if (ch < '0' || ch > '9') goto done;
        port = port * 10 + (unsigned)(ch - '0');
    }
    if (!port || port > 65535) goto done;
    n = strlen(fields[1]);
    if (n < 19 || n > 256 || memcmp(fields[1], "sr_", 3)) goto done;
    for (i = 3; i < n; ++i) {
        char ch = fields[1][i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
              (ch >= '0' && ch <= '9') || ch == '-' || ch == '_')) goto done;
    }
    if (strlen(fields[2]) != 64) goto done;
    for (i = 0; i < 64; ++i) if (!cx_exam_hex((WCHAR)fields[2][i])) goto done;
    n = strlen(fields[3]);
    if (n < 20 || n > 40 || strchr(fields[3], ' ')) goto done;
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, fields[1], -1, token, ARRAYSIZE(token)) ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, fields[2], -1, identity, ARRAYSIZE(identity)) ||
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, fields[3], -1, expiry, ARRAYSIZE(expiry))) goto done;
    if (swprintf_s(fixture->origin, ARRAYSIZE(fixture->origin), L"https://127.0.0.1:%u", port) < 0) goto done;
#ifdef CX_T07_OWNED_CONSENT_PIPE
    fixture->port = (INTERNET_PORT)port;
#endif
    ok = cx_grant_capture(&fixture->grant, fixture->origin, token, identity, expiry);
done:
    SecureZeroMemory(line, sizeof(line));
    SecureZeroMemory(token, sizeof(token));
    SecureZeroMemory(identity, sizeof(identity));
    SecureZeroMemory(expiry, sizeof(expiry));
    return ok;
}

static BOOL current_scope(void *context, const CX_OWNED_RUN_GRANT *grant) {
    FIXTURE *fixture = (FIXTURE *)context;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    ++fixture->currentChecks;
    return grant && !lstrcmpW(grant->service, fixture->origin) &&
        !lstrcmpW(grant->token, fixture->grant.token) &&
        !lstrcmpW(grant->identity, fixture->grant.identity) &&
        CompareFileTime(&grant->expires, &fixture->grant.expires) == 0 &&
        CompareFileTime(&grant->expires, &now) > 0;
}

static BOOL review_notice(void *context, const char *version, const WCHAR *body) {
    FIXTURE *fixture = (FIXTURE *)context;
    /* Pinned providers may still publish earlier notices. The production component
       verifies each version's exact SHA-256 before invoking this callback. */
    if (fixture->reviewed || !version || !body || !*body ||
        (strcmp(version, "v1.0") && strcmp(version, "v1.2-retention") && strcmp(version, "v1.3-extension")))
        return FALSE;
    ++fixture->reviewed;
    return TRUE;
}

typedef WINHTTP_STATUS_CALLBACK (WINAPI *SET_STATUS_CALLBACK)(
    HINTERNET, WINHTTP_STATUS_CALLBACK, DWORD, DWORD_PTR);
static SET_STATUS_CALLBACK set_status_callback;
static PFN_WinHttpOpenRequest real_open_request;
static PFN_WinHttpSendRequest real_send;
static PFN_WinHttpReceiveResponse real_receive;
static volatile LONG failure_flags;
static DWORD send_error;
static unsigned send_calls, receive_calls;
static BOOL callback_registered;

static void CALLBACK observe_status(HINTERNET request, DWORD_PTR context, DWORD status, LPVOID info, DWORD size) {
    (void)request; (void)context;
    if (status == WINHTTP_CALLBACK_STATUS_SECURE_FAILURE && info && size == sizeof(DWORD))
        InterlockedOr(&failure_flags, (LONG)*(DWORD *)info);
}

static HINTERNET WINAPI observe_open(HINTERNET connect, LPCWSTR verb, LPCWSTR path,
    LPCWSTR version, LPCWSTR referrer, LPCWSTR *accept, DWORD flags) {
    HINTERNET request = real_open_request(connect, verb, path, version, referrer, accept, flags);
    if (request) callback_registered = set_status_callback(request, observe_status,
        WINHTTP_CALLBACK_FLAG_SECURE_FAILURE, 0) != WINHTTP_INVALID_STATUS_CALLBACK;
    return request;
}

static BOOL WINAPI observe_send(HINTERNET request, LPCWSTR headers, DWORD headers_len,
    LPVOID body, DWORD body_len, DWORD total_len, DWORD_PTR context) {
    BOOL ok = real_send(request, headers, headers_len, body, body_len, total_len, context);
    send_error = ok ? ERROR_SUCCESS : GetLastError();
    ++send_calls;
    if (!ok) SetLastError(send_error);
    return ok;
}

static BOOL WINAPI observe_receive(HINTERNET request, LPVOID reserved) {
    ++receive_calls;
    return real_receive(request, reserved);
}

static BOOL untrusted_control(CX_OWNED_EXAM_CONSENT *consent, FIXTURE *fixture) {
    BOOL reviewed;
    if (!cx_load_http()) return FALSE;
    set_status_callback = (SET_STATUS_CALLBACK)GetProcAddress(g_http.module, "WinHttpSetStatusCallback");
    if (!set_status_callback) return FALSE;
    real_open_request = g_http.openRequest; g_http.openRequest = observe_open;
    real_send = g_http.send; g_http.send = observe_send;
    real_receive = g_http.receive; g_http.receive = observe_receive;
    reviewed = cx_owned_exam_consent_review(consent, fixture->origin, &fixture->grant,
        current_scope, review_notice, fixture);
    g_http.openRequest = real_open_request;
    g_http.send = real_send;
    g_http.receive = real_receive;
    /* A closed port, timeout or unexpected HTTP response must not pass. */
    return !reviewed && fixture->reviewed == 0 && callback_registered && send_calls == 1 &&
        receive_calls == 0 && send_error == ERROR_WINHTTP_SECURE_FAILURE &&
        (failure_flags & WINHTTP_CALLBACK_STATUS_FLAG_INVALID_CA) != 0;
}

static BOOL marker(const char *value) {
    return puts(value) != EOF && fflush(stdout) == 0;
}

#ifdef CX_T07_OWNED_CONSENT_PIPE
#include "owned-consent-pipe.inc"
#endif
#ifdef CX_T07_D16_VISIBLE_PIPE
#ifndef CX_T07_OWNED_CONSENT_PIPE
#error The visible D16 fixture requires the private consent pipe transport.
#endif
#include "../../../windows/native-source/owned-exam-launcher-diagnostic.inc"
#include "d16-visible-pipe.inc"
#endif

static BOOL denied_with_current(CX_OWNED_EXAM_CONSENT *consent, FIXTURE *fixture,
    const CX_OWNED_EXAM_READY *event) {
    unsigned before;
    if (!current_scope(fixture, &fixture->grant)) return FALSE;
    before = fixture->currentChecks;
    return !cx_owned_exam_consent_report_ready(consent, &fixture->grant, event) &&
        fixture->currentChecks > before && current_scope(fixture, &fixture->grant);
}

static BOOL trusted_lifecycle(HANDLE input, CX_OWNED_EXAM_CONSENT *consent, FIXTURE *fixture) {
    CX_OWNED_EXAM_READY ready = {0};
    char signal[16];
    ready.launch = L"81111111-1111-4111-8111-111111111111";
    ready.batch = L"82222222-2222-4222-8222-222222222222";
    ready.event = L"83333333-3333-4333-8333-333333333333";
#ifdef CX_T07_OWNED_CONSENT_PIPE
    /* A second independently consented synthetic installation has its own
       fixture event scope. Never accept caller-supplied event identifiers. */
    if (fixture->coldConsentPipe) {
        ready.launch = L"91111111-1111-4111-8111-111111111111";
        ready.batch = L"92222222-2222-4222-8222-222222222222";
        ready.event = L"93333333-3333-4333-8333-333333333333";
    }
#endif
    GetSystemTimeAsFileTime(&ready.observed);
#ifdef CX_T07_OWNED_CONSENT_PIPE
    if (ownedPipe.fixture && cx_owned_exam_consent_report_ready(consent, &fixture->grant, &ready)) return FALSE;
#endif
    if (!cx_owned_exam_consent_review(consent, fixture->origin, &fixture->grant,
            current_scope, review_notice, fixture) || fixture->reviewed != 1) {
        fputs("T07_FIXTURE_REVIEW_FAILED\n", stderr); return FALSE;
    }
    if (cx_owned_exam_consent_report_ready(consent, &fixture->grant, &ready)) {
        fputs("T07_FIXTURE_UNCONSENTED_RECORD_FAILED\n", stderr); return FALSE;
    }
#ifdef CX_T07_OWNED_CONSENT_PIPE
    if (ownedPipe.fixture && !pipe_wait_for_accept(input)) {
        fputs("T07_FIXTURE_ACCEPT_SIGNAL_INVALID\n", stderr); return FALSE;
    }
#endif
    if (!cx_owned_exam_consent_accept(consent, &fixture->grant, L"86666666-6666-4666-8666-666666666666") ||
        !cx_owned_exam_consent_report_ready(consent, &fixture->grant, &ready)) {
        fputs("T07_FIXTURE_EXPLICIT_ACCEPT_OR_RECEIPT_FAILED\n", stderr); return FALSE;
    }
    if (!marker("T07_READY_FOR_OWNER_WITHDRAWAL") || !read_record(input, signal, sizeof(signal)) ||
        strcmp(signal, "OWNER_WITHDRAWN")) {
        fputs("T07_FIXTURE_OWNER_SIGNAL_INVALID\n", stderr); return FALSE;
    }
    if (!denied_with_current(consent, fixture, &ready)) {
        fputs("T07_FIXTURE_REPLAY_NOT_DENIED_WITH_CURRENT_GRANT\n", stderr); return FALSE;
    }
    ready.batch = L"84444444-4444-4444-8444-444444444444";
    ready.event = L"85555555-5555-4555-8555-555555555555";
    GetSystemTimeAsFileTime(&ready.observed);
    if (!denied_with_current(consent, fixture, &ready)) {
        fputs("T07_FIXTURE_FRESH_EVENT_NOT_DENIED_WITH_CURRENT_GRANT\n", stderr); return FALSE;
    }
    return TRUE;
}

int wmain(int argc, WCHAR **argv) {
    FIXTURE fixture = {0};
    CX_OWNED_EXAM_CONSENT *consent = NULL;
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    int status = 2;
    BOOL untrusted, ok, pipeMode = FALSE;
#ifdef CX_T07_D16_VISIBLE_PIPE
    HANDLE d16Done = NULL, d16Deadline = NULL;
    const BOOL d16Mode = argc == 2 && !lstrcmpW(argv[1], L"--d16-visible-pipe");
#endif
#ifdef CX_T07_OWNED_CONSENT_PIPE
    fixture.coldConsentPipe = argc == 2 && !lstrcmpW(argv[1], L"--consent-pipe-cold");
    pipeMode = fixture.coldConsentPipe || (argc == 2 && !lstrcmpW(argv[1], L"--consent-pipe"));
#endif
#ifdef CX_T07_D16_VISIBLE_PIPE
    if (d16Mode) {
        pipeMode = TRUE;
        d16Done = CreateEventW(NULL, TRUE, FALSE, NULL);
        d16Deadline = d16Done ? CreateThread(NULL, 0, d16_deadline, d16Done, 0, NULL) : NULL;
        if (!d16Deadline) { fputs("T07_D16_DEADLINE_FAILED\n", stderr); goto done; }
        d16PipeInput = TRUE;
    }
#endif
    if (argc != 2 || (!pipeMode && lstrcmpW(argv[1], L"--expect-untrusted") && lstrcmpW(argv[1], L"--trusted"))) {
        fputs("T07_FIXTURE_MODE_INVALID\n", stderr); goto done;
    }
    if (GetFileType(input) != FILE_TYPE_PIPE || !read_grant(input, &fixture)) {
        fputs("T07_FIXTURE_INPUT_INVALID\n", stderr); goto done;
    }
#ifdef CX_T07_D16_VISIBLE_PIPE
    if (!d16Mode)
#endif
    {
        consent = cx_owned_exam_consent_new();
        if (!consent) goto done;
    }
#ifdef CX_T07_OWNED_CONSENT_PIPE
    if (pipeMode && !install_consent_pipe(input, &fixture)) {
        fputs("T07_FIXTURE_PIPE_SETUP_FAILED\n", stderr); goto done;
    }
#endif
#ifdef CX_T07_D16_VISIBLE_PIPE
    if (d16Mode) {
        status = d16_visible_lifecycle(input, &fixture) && marker("T07_D16_WITHDRAWN") ? 0 : 1;
        goto done;
    }
#endif
    untrusted = !lstrcmpW(argv[1], L"--expect-untrusted");
    ok = untrusted ? untrusted_control(consent, &fixture) : trusted_lifecycle(input, consent, &fixture);
    if (!ok && untrusted) fputs("T07_FIXTURE_INVALID_CA_NOT_OBSERVED\n", stderr);
    if (!cx_owned_exam_consent_destroy(&consent)) ok = FALSE;
#ifdef CX_T07_OWNED_CONSENT_PIPE
    if (ok && pipeMode && !pipe_completed()) {
        fputs("T07_FIXTURE_PIPE_COUNTS_MISMATCH\n", stderr); ok = FALSE;
    }
#endif
    status = ok && marker(untrusted ? "T07_UNTRUSTED_OK" : "T07_OWNER_WITHDRAWAL_OK") ? 0 : 1;
done:
    if (consent) (void)cx_owned_exam_consent_destroy(&consent);
#ifdef CX_T07_OWNED_CONSENT_PIPE
    SecureZeroMemory(&ownedPipe, sizeof(ownedPipe));
#endif
    SecureZeroMemory(&fixture, sizeof(fixture));
#ifdef CX_T07_D16_VISIBLE_PIPE
    if (d16Deadline) {
        SetEvent(d16Done);
        WaitForSingleObject(d16Deadline, INFINITE);
        CloseHandle(d16Deadline);
    }
    if (d16Done) CloseHandle(d16Done);
#endif
    return status;
}
