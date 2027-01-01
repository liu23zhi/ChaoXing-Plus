/* Opt-in first-party consent relay fixture. The Windows process never opens
   a socket in this mode. Only the fixed route label and native request body
   cross stdout; grant and enrollment proof stay on the private pipe/input. */
typedef enum {
    PIPE_NONE, PIPE_ENROLL, PIPE_STATUS, PIPE_NOTICE, PIPE_DECISION, PIPE_POLICY, PIPE_BATCH, PIPE_ROUTES
} PIPE_ROUTE;
static const char *const pipe_route_name[] = {"", "ENROLL", "STATUS", "NOTICE", "DECISION", "POLICY", "BATCH"};
#define PIPE_SESSION ((HINTERNET)(UINT_PTR)1)
#define PIPE_CONNECTION ((HINTERNET)(UINT_PTR)2)
#define PIPE_REQUEST ((HINTERNET)(UINT_PTR)3)
static struct {
    const FIXTURE *fixture;
    HANDLE in, out;
    PIPE_ROUTE route;
    unsigned sent[PIPE_ROUTES];
    DWORD status, offset, length;
    WCHAR enrolledProof[48];
    char response[32768];
} ownedPipe;

static BOOL pipe_write(const void *data, DWORD size) {
    DWORD sent = 0;
    return WriteFile(ownedPipe.out, data, size, &sent, NULL) && sent == size;
}

static BOOL pipe_read_response(char *text, DWORD capacity) {
    ULONGLONG started = GetTickCount64();
    DWORD size = 0;
    BOOL sawCR = FALSE;
    while (GetTickCount64() - started < 10000) {
        DWORD available, got;
        unsigned char byte;
        if (!fixture_pipe_available(ownedPipe.in, &available)) return FALSE;
        if (!available) { Sleep(5); continue; }
        if (!ReadFile(ownedPipe.in, &byte, 1, &got, NULL) || got != 1) return FALSE;
        if (byte == '\n') { text[size] = 0; return size != 0; }
        if (sawCR) return FALSE;
        if (byte == '\r') { sawCR = TRUE; continue; }
        if (byte < 0x20 || byte == 0x7f || size + 1 >= capacity) return FALSE;
        text[size++] = (char)byte;
    }
    return FALSE;
}

static HINTERNET WINAPI pipe_open(LPCWSTR agent, DWORD access, LPCWSTR proxy, LPCWSTR bypass, DWORD flags) {
    (void)agent;
    return access == WINHTTP_ACCESS_TYPE_NO_PROXY && !proxy && !bypass && !flags ? PIPE_SESSION : NULL;
}

static HINTERNET WINAPI pipe_connect(HINTERNET session, LPCWSTR host, INTERNET_PORT port, DWORD reserved) {
    return session == PIPE_SESSION && !lstrcmpW(host, L"127.0.0.1") && port == ownedPipe.fixture->port && !reserved
        ? PIPE_CONNECTION : NULL;
}

static HINTERNET WINAPI pipe_open_request(HINTERNET connection, LPCWSTR verb, LPCWSTR path,
    LPCWSTR version, LPCWSTR referrer, LPCWSTR *accept, DWORD flags) {
    (void)version; (void)referrer; (void)accept;
    ownedPipe.route = PIPE_NONE;
    if (connection != PIPE_CONNECTION || flags != WINHTTP_FLAG_SECURE) return NULL;
    if (!lstrcmpW(verb, L"POST")) {
        if (!lstrcmpW(path, L"/api/agreements/devices")) ownedPipe.route = PIPE_ENROLL;
        else if (!lstrcmpW(path, L"/api/agreements/decisions")) ownedPipe.route = PIPE_DECISION;
        else if (!lstrcmpW(path, L"/api/extension-logs/batches")) ownedPipe.route = PIPE_BATCH;
    } else if (!lstrcmpW(verb, L"GET")) {
        if (!lstrcmpW(path, L"/api/agreements/decisions")) ownedPipe.route = PIPE_STATUS;
        else if (!lstrcmpW(path, L"/api/agreements/current?version=v1.0") ||
                 !lstrcmpW(path, L"/api/agreements/current?version=v1.2-retention") ||
                 !lstrcmpW(path, L"/api/agreements/current?version=v1.3-extension")) ownedPipe.route = PIPE_NOTICE;
        else if (!lstrcmpW(path, L"/api/extension-logs/receipt-policy?mode=native_exam")) ownedPipe.route = PIPE_POLICY;
    }
    return ownedPipe.route == PIPE_NONE ? NULL : PIPE_REQUEST;
}

static BOOL WINAPI pipe_timeouts(HINTERNET request, int resolve, int connect, int send, int receive) {
    return request == PIPE_REQUEST && resolve > 0 && connect > 0 && send > 0 && receive > 0;
}

static BOOL WINAPI pipe_option(HINTERNET request, DWORD option, LPVOID value, DWORD size) {
    return request == PIPE_REQUEST && option == WINHTTP_OPTION_DISABLE_FEATURE && value && size == sizeof(DWORD)
        && *(DWORD *)value == (WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION);
}

static BOOL WINAPI pipe_headers(HINTERNET request, LPCWSTR headers, DWORD length, DWORD flags) {
    static const WCHAR prefix[] = L"Accept: application/json\r\nContent-Type: application/json; charset=utf-8\r\n";
    WCHAR expected[512];
    BOOL matches = FALSE;
    if (request != PIPE_REQUEST || !headers || length != (DWORD)-1
        || flags != (WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) return FALSE;
    if (ownedPipe.route == PIPE_ENROLL)
        return CompareStringOrdinal(headers, -1, prefix, -1, FALSE) == CSTR_EQUAL;
    if (!cx_agreement_proof_valid(ownedPipe.enrolledProof)) return FALSE;
    if (swprintf_s(expected, ARRAYSIZE(expected),
        L"%lsAuthorization: Bearer %ls\r\nX-Script-Identity: %ls\r\nX-Agreement-Device: %ls\r\n",
        prefix, ownedPipe.fixture->grant.token, ownedPipe.fixture->grant.identity, ownedPipe.enrolledProof) >= 0)
        matches = CompareStringOrdinal(headers, -1, expected, -1, FALSE) == CSTR_EQUAL;
    SecureZeroMemory(expected, sizeof(expected));
    return matches;
}

static BOOL WINAPI pipe_send(HINTERNET request, LPCWSTR headers, DWORD headersLength,
    LPVOID payload, DWORD size, DWORD total, DWORD_PTR context) {
    static const char prefix[] = "T07_PIPE_REQUEST ";
    const char *route = pipe_route_name[ownedPipe.route];
    const unsigned char *data = (const unsigned char *)payload;
    char *reply = ownedPipe.response, *body;
    DWORD i;
    (void)context;
    if (request != PIPE_REQUEST || headers || headersLength || size != total || size > 2048
        || ((ownedPipe.route == PIPE_DECISION || ownedPipe.route == PIPE_BATCH) ? !data || !size : data || size))
        return FALSE;
    for (i = 0; i < size; ++i) if (data[i] < 0x20 || data[i] > 0x7e) return FALSE;
    ++ownedPipe.sent[ownedPipe.route];
    if (!pipe_write(prefix, sizeof(prefix) - 1) || !pipe_write(route, (DWORD)strlen(route))
        || (size && (!pipe_write(" ", 1) || !pipe_write(data, size))) || !pipe_write("\n", 1))
        return FALSE;
    ownedPipe.offset = ownedPipe.length = ownedPipe.status = 0;
    SecureZeroMemory(reply, sizeof(ownedPipe.response));
    if (!pipe_read_response(reply, sizeof(ownedPipe.response)) || strlen(reply) < 8 || strncmp(reply, "HTTP ", 5))
        return FALSE;
    for (i = 5; i < 8; ++i) {
        if (reply[i] < '0' || reply[i] > '9') return FALSE;
        ownedPipe.status = ownedPipe.status * 10 + (DWORD)(reply[i] - '0');
    }
    if (ownedPipe.status < 100 || ownedPipe.status > 599 || (reply[8] && reply[8] != ' ')) return FALSE;
    body = reply + (reply[8] ? 9 : 8);
    ownedPipe.length = (DWORD)strlen(body);
    if (ownedPipe.length && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, body, (int)ownedPipe.length, NULL, 0))
        return FALSE;
    if (ownedPipe.route == PIPE_ENROLL && ownedPipe.status == 201) {
        JT fields[16];
        if (jparse(body, (int)ownedPipe.length, fields, ARRAYSIZE(fields)) <= 0 ||
            !jwstr(body, fields, jkey(body, fields, 0, "deviceCredential"), ownedPipe.enrolledProof,
                ARRAYSIZE(ownedPipe.enrolledProof)) || !cx_agreement_proof_valid(ownedPipe.enrolledProof))
            return FALSE;
    }
    MoveMemory(reply, body, ownedPipe.length + 1);
    SecureZeroMemory(reply + ownedPipe.length + 1, sizeof(ownedPipe.response) - ownedPipe.length - 1);
    return TRUE;
}

static BOOL WINAPI pipe_receive(HINTERNET request, LPVOID reserved) {
    return request == PIPE_REQUEST && !reserved;
}

static BOOL WINAPI pipe_query(HINTERNET request, DWORD flags, LPCWSTR name,
    LPVOID value, LPDWORD size, LPDWORD index) {
    if (request != PIPE_REQUEST || flags != (WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER)
        || name || !value || !size || *size < sizeof(DWORD) || index) return FALSE;
    *(DWORD *)value = ownedPipe.status; *size = sizeof(DWORD);
    return TRUE;
}

static BOOL WINAPI pipe_read(HINTERNET request, LPVOID bytes, DWORD cap, LPDWORD used) {
    DWORD more = ownedPipe.length - ownedPipe.offset;
    if (request != PIPE_REQUEST || !bytes || !used) return FALSE;
    *used = min(cap, more);
    CopyMemory(bytes, ownedPipe.response + ownedPipe.offset, *used);
    ownedPipe.offset += *used;
    return TRUE;
}

static BOOL WINAPI pipe_close(HINTERNET handle) {
    return handle == PIPE_REQUEST || handle == PIPE_CONNECTION || handle == PIPE_SESSION;
}

static BOOL install_consent_pipe(HANDLE input, const FIXTURE *fixture) {
    ownedPipe.in = input; ownedPipe.out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (GetFileType(input) != FILE_TYPE_PIPE || GetFileType(ownedPipe.out) != FILE_TYPE_PIPE || !cx_load_http())
        return FALSE;
    ownedPipe.fixture = fixture;
    g_http.open = pipe_open; g_http.connect = pipe_connect; g_http.openRequest = pipe_open_request;
    g_http.setTimeouts = pipe_timeouts; g_http.setOption = pipe_option; g_http.addHeaders = pipe_headers;
    g_http.send = pipe_send; g_http.receive = pipe_receive; g_http.query = pipe_query;
    g_http.read = pipe_read; g_http.close = pipe_close;
    return TRUE;
}

static BOOL pipe_wait_for_accept(HANDLE input) {
    char signal[8];
    return ownedPipe.sent[PIPE_ENROLL] == 1 && ownedPipe.sent[PIPE_STATUS] == 1 && ownedPipe.sent[PIPE_NOTICE] == 1
        && !ownedPipe.sent[PIPE_DECISION] && !ownedPipe.sent[PIPE_POLICY] && !ownedPipe.sent[PIPE_BATCH]
        && marker("T07_NOTICE_REVIEWED") && read_record(input, signal, sizeof(signal)) && !strcmp(signal, "ACCEPT");
}

static BOOL pipe_completed(void) {
    return ownedPipe.sent[PIPE_ENROLL] == 1 && ownedPipe.sent[PIPE_STATUS] == 1 && ownedPipe.sent[PIPE_NOTICE] == 1
        && ownedPipe.sent[PIPE_DECISION] == 1 && ownedPipe.sent[PIPE_POLICY] == 3 && ownedPipe.sent[PIPE_BATCH] == 1;
}
