/* Test-only WinHTTP calls: no sockets, real grants, profiles, or installation. */
#include <stdio.h>
#include <string.h>
#include "../adapter-account.c"

#define CHECK(ok) do { if (!(ok)) { fprintf(stderr, "diagnostic async check failed at line %d\n", __LINE__); ExitProcess(1); } } while (0)
#define REQUEST ((HINTERNET)(UINT_PTR)3)
#define CONNECTION ((HINTERNET)(UINT_PTR)2)
#define SESSION ((HINTERNET)(UINT_PTR)1)
#define CX_MOCK_FLAGS (WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION)
static const WCHAR origin[] = L"https://owned.fixture.invalid:18443";
static const WCHAR auth[] = L"Bearer synthetic-ordinary";
static const WCHAR proof[] = L"agd_0123456789abcdefghijklmnopqrstuvwxyzABCDEFG";
static const char packet[] = "{\"synthetic\":true}";
static const char answer[] = "{\"ok\":true}";
enum { ACCEPT, CANCEL_SEND, CANCEL_HEADERS, CANCEL_READ, WRONG_CALLBACK, CALLBACK_ERROR, FAIL_SEND };
static int mode;
static HANDLE stop_event;
static DWORD worker_id, sends, receives, reads, closes;
static BOOL in_api;
static DWORD_PTR context;
static WINHTTP_STATUS_CALLBACK callback;
static void *upload_ptr, *read_ptr;
static BOOL full_request, synchronous;
static unsigned session_opens;

static HINTERNET WINAPI mock_open(LPCWSTR agent, DWORD access, LPCWSTR proxy, LPCWSTR bypass, DWORD flags) {
    CHECK(agent && access == WINHTTP_ACCESS_TYPE_NO_PROXY && !proxy && !bypass &&
        flags == (synchronous ? 0 : WINHTTP_FLAG_ASYNC));
    ++session_opens;
    return SESSION;
}
static HINTERNET WINAPI mock_connect(HINTERNET session, LPCWSTR host, INTERNET_PORT port, DWORD reserved) {
    CHECK(session == SESSION && !lstrcmpW(host, L"owned.fixture.invalid") && port == 18443 && !reserved);
    return CONNECTION;
}
static HINTERNET WINAPI mock_request(HINTERNET connection, LPCWSTR method, LPCWSTR path, LPCWSTR version,
    LPCWSTR referrer, LPCWSTR *accept, DWORD flags) {
    CHECK(connection == CONNECTION && !lstrcmpW(method, L"GET") &&
        !lstrcmpW(path, L"/api/agreements/status") && !version && !referrer && !accept && flags == WINHTTP_FLAG_SECURE);
    return REQUEST;
}
static BOOL WINAPI mock_timeouts(HINTERNET request, int dns, int connect, int send, int read) {
    CHECK(request == REQUEST && dns > 0 && connect > 0 && send > 0 && read > 0);
    return TRUE;
}
static BOOL WINAPI mock_headers(HINTERNET request, LPCWSTR headers, DWORD size, DWORD flags) {
    static const WCHAR expected[] = L"Accept: application/json\r\nContent-Type: application/json; charset=utf-8\r\n"
        L"Authorization: Bearer synthetic-ordinary\r\nX-Client-Mode: native_browser\r\nX-Agreement-Device: agd_0123456789abcdefghijklmnopqrstuvwxyzABCDEFG\r\n";
    CHECK(request == REQUEST && size == (DWORD)-1 && flags == (WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)
        && !lstrcmpW(headers, expected));
    return TRUE;
}

static BOOL WINAPI mock_option(HINTERNET request, DWORD option, LPVOID value, DWORD size) {
    CHECK(request == REQUEST && value);
    if (option == WINHTTP_OPTION_CONTEXT_VALUE) {
        CHECK(!synchronous && size == sizeof(context));
        context = *(DWORD_PTR *)value;
        CHECK(context);
    } else CHECK(full_request && option == WINHTTP_OPTION_DISABLE_FEATURE && size == sizeof(DWORD) &&
        *(DWORD *)value == CX_MOCK_FLAGS);
    return TRUE;
}
static WINHTTP_STATUS_CALLBACK WINAPI mock_callback(HINTERNET request, WINHTTP_STATUS_CALLBACK target,
    DWORD flags, DWORD_PTR reserved) {
    CHECK(request == REQUEST && context && target && !reserved &&
        flags == (WINHTTP_CALLBACK_FLAG_HANDLES | WINHTTP_CALLBACK_FLAG_SENDREQUEST_COMPLETE |
            WINHTTP_CALLBACK_FLAG_HEADERS_AVAILABLE | WINHTTP_CALLBACK_FLAG_READ_COMPLETE | WINHTTP_CALLBACK_FLAG_REQUEST_ERROR));
    callback = target;
    return NULL;
}
static void emit(DWORD status, void *body, DWORD size) {
    CHECK(callback && context);
    callback(REQUEST, context, status, body, size);
}
static void stop_while_api_has_not_returned(void) {
    in_api = TRUE;
    CHECK(SetEvent(stop_event));
    Sleep(10);
    in_api = FALSE;
}
static BOOL WINAPI mock_send(HINTERNET request, LPCWSTR headers, DWORD header_size, LPVOID body,
    DWORD size, DWORD total, DWORD_PTR ctx) {
    CHECK(request == REQUEST && !headers && !header_size && ++sends == 1 && ctx == context);
    CHECK(size == total);
    if (full_request) CHECK(!size && !body);
    else CHECK(size == sizeof(packet)-1 && body != packet && !memcmp(body, packet, size));
    upload_ptr = body;
    if (synchronous) return TRUE;
    if (mode == FAIL_SEND) return FALSE;
    if (mode == CANCEL_SEND) stop_while_api_has_not_returned();
    else emit(mode == WRONG_CALLBACK ? WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE :
        mode == CALLBACK_ERROR ? WINHTTP_CALLBACK_STATUS_REQUEST_ERROR : WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE, NULL, 0);
    return TRUE;
}
static BOOL WINAPI mock_receive(HINTERNET request, void *reserved) {
    CHECK(request == REQUEST && !reserved && ++receives == 1);
    if (synchronous) return TRUE;
    if (mode == CANCEL_HEADERS) stop_while_api_has_not_returned();
    else emit(WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE, NULL, 0);
    return TRUE;
}
static BOOL WINAPI mock_query(HINTERNET request, DWORD flags, LPCWSTR name, LPVOID result, LPDWORD size, LPDWORD index) {
    CHECK(request == REQUEST && flags == (WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER)
        && !name && result && size && *size == sizeof(DWORD) && !index);
    *(DWORD *)result = 403;
    return TRUE;
}
static BOOL WINAPI mock_read(HINTERNET request, LPVOID body, DWORD cap, LPDWORD synchronous_size) {
    DWORD size;
    CHECK(request == REQUEST && body && cap && (!!synchronous_size == synchronous) && ++reads <= 2);
    if (mode == CANCEL_READ) {
        read_ptr = body;
        stop_while_api_has_not_returned();
        return TRUE;
    }
    size = reads == 1 ? min(cap, sizeof(answer)-1) : 0;
    CopyMemory(body, answer, size);
    if (synchronous_size) *synchronous_size = size;
    else emit(WINHTTP_CALLBACK_STATUS_READ_COMPLETE, body, size);
    return TRUE;
}
static BOOL WINAPI mock_close(HINTERNET request) {
    CHECK(GetCurrentThreadId() == worker_id && !in_api);
    ++closes;
    CHECK(request == (closes == 1 ? REQUEST : closes == 2 && full_request ? CONNECTION :
        closes == 3 && full_request ? SESSION : NULL));
    /* The test sends the final callback from an independent thread only
       after the adapter returned, including on cancellation. */
    return TRUE;
}
static DWORD WINAPI close_late(void *unused) {
    CX_HTTP_DIAGNOSTIC_IO *io = (CX_HTTP_DIAGNOSTIC_IO *)context;
    (void)unused;
    CHECK(io && io->references == 1 && upload_ptr == io->upload);
    if (upload_ptr) CHECK(!memcmp(upload_ptr, packet, sizeof(packet)-1));
    if (read_ptr) {
        CHECK(read_ptr == io->response);
        CopyMemory(read_ptr, answer, sizeof(answer)-1);
        emit(WINHTTP_CALLBACK_STATUS_READ_COMPLETE, read_ptr, sizeof(answer)-1);
    }
    if (mode == CANCEL_SEND || mode == CANCEL_HEADERS) emit(WINHTTP_CALLBACK_STATUS_REQUEST_ERROR, NULL, 0);
    emit(WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING, NULL, 0);
    return 0;
}
static void reset(int scenario) {
    CHECK(ResetEvent(stop_event));
    mode = scenario; sends = receives = reads = closes = 0;
    context = 0; callback = NULL; upload_ptr = read_ptr = NULL; in_api = FALSE;
}
static void finish_late_callback(void) {
    HANDLE callback_thread = CreateThread(NULL, 0, close_late, NULL, 0, NULL);
    CHECK(callback_thread && WaitForSingleObject(callback_thread, 1000) == WAIT_OBJECT_0);
    CloseHandle(callback_thread);
}
static void run_case(int scenario, DWORD cap, BOOL success) {
    CX_ADAPTER_REPLY reply = {0};
    reset(scenario);
    CHECK(cx_http_diag_exchange(REQUEST, packet, cap, &reply, stop_event, GetTickCount(), 1000) == success);
    CHECK(closes == 1 && sends == 1);
    if (success) {
        CHECK(reply.status == 403 && reply.length == sizeof(answer)-1 && !strcmp(reply.body, answer));
        cx_adapter_reply_free(&reply);
    } else CHECK(!reply.status && !reply.body && !reply.length);
    CHECK(receives == (mode == ACCEPT || mode == CANCEL_HEADERS || mode == CANCEL_READ));
    CHECK(reads == (mode == ACCEPT ? (success ? 2u : 1u) : mode == CANCEL_READ ? 1u : 0u));
    finish_late_callback();
}

int wmain(void) {
    CX_ADAPTER_REPLY reply = {0};
    worker_id = GetCurrentThreadId();
    stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    CHECK(stop_event && cx_load_http()); /* Leave only the stock URL parser in use. */
    g_http.open = mock_open; g_http.connect = mock_connect; g_http.openRequest = mock_request;
    g_http.setTimeouts = mock_timeouts; g_http.addHeaders = mock_headers;
    g_http.setOption = mock_option; g_http.setCallback = mock_callback; g_http.send = mock_send;
    g_http.receive = mock_receive; g_http.query = mock_query; g_http.read = mock_read; g_http.close = mock_close;
    run_case(ACCEPT, 2048, TRUE);
    run_case(ACCEPT, 3, FALSE);
    for (int scenario = CANCEL_SEND; scenario <= FAIL_SEND; ++scenario) run_case(scenario, 2048, FALSE);
    full_request = TRUE;
    reset(ACCEPT);
    CHECK(!cx_adapter_diagnostic_agreement_request(origin, L"POST", L"api/agreements/decisions",
        auth, proof, packet, 2048, &reply, stop_event));
    CHECK(!cx_adapter_diagnostic_agreement_request(L"http://owned.fixture.invalid", L"GET", L"api/agreements/status",
        auth, proof, NULL, 2048, &reply, stop_event));
    CHECK(SetEvent(stop_event));
    CHECK(!cx_adapter_diagnostic_agreement_request(origin, L"GET", L"api/agreements/status",
        auth, proof, NULL, 2048, &reply, stop_event) && !session_opens && !sends);
    CHECK(ResetEvent(stop_event));
    CHECK(cx_adapter_diagnostic_agreement_request(origin, L"GET", L"api/agreements/status",
        auth, proof, NULL, 2048, &reply, stop_event) && reply.status == 403 && closes == 3 && callback);
    cx_adapter_reply_free(&reply);
    finish_late_callback();
    reset(ACCEPT);
    synchronous = TRUE;
    CHECK(cx_adapter_diagnostic_agreement_request(origin, L"GET", L"api/agreements/status",
        auth, proof, NULL, 2048, &reply, NULL) && reply.status == 403 && closes == 3 && !callback);
    cx_adapter_reply_free(&reply);
    CloseHandle(stop_event);
    puts("OWNED DIAGNOSTIC ASYNC PASS: status/body, cap, cancellation, late callbacks, TLS options, route guard and NULL-stop control");
    return 0;
}
