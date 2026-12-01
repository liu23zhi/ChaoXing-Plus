/* Small strict WinHTTP control for a freshly generated, loopback-only TLS leaf. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#include <stdio.h>
#include <string.h>

static DWORD secure_failure;
static VOID CALLBACK observe(HINTERNET request, DWORD_PTR context, DWORD status,
    LPVOID value, DWORD size) {
    (void)request;
    (void)context;
    if (status == WINHTTP_CALLBACK_STATUS_SECURE_FAILURE && value && size == sizeof(DWORD))
        secure_failure = *(const DWORD *)value;
}

int main(int argc, char **argv) {
    HINTERNET http = NULL, connection = NULL, request = NULL;
    DWORD error = 0, code = 0, length = sizeof(code);
    int success = 0, positive;
    if (argc != 2 || (strcmp(argv[1], "negative") != 0 && strcmp(argv[1], "positive") != 0))
        return 2;
    positive = strcmp(argv[1], "positive") == 0;
    http = WinHttpOpen(L"D04 owned trust probe", WINHTTP_ACCESS_TYPE_NO_PROXY, NULL, NULL, 0);
    if (http && WinHttpSetTimeouts(http, 4000, 4000, 4000, 4000) &&
        WinHttpSetStatusCallback(http, observe, WINHTTP_CALLBACK_FLAG_SECURE_FAILURE, 0)
            != WINHTTP_INVALID_STATUS_CALLBACK) {
        connection = WinHttpConnect(http, L"127.0.0.1", 37441, 0);
        if (connection)
            request = WinHttpOpenRequest(connection, L"GET", L"/probe", NULL, NULL, NULL, WINHTTP_FLAG_SECURE);
    }
    if (request && WinHttpSendRequest(request, NULL, 0, NULL, 0, 0, 1) && WinHttpReceiveResponse(request, NULL)) {
        success = WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX, &code, &length, WINHTTP_NO_HEADER_INDEX);
    } else {
        error = GetLastError();
    }
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    if (http) WinHttpCloseHandle(http);
    if (positive && success && code == 204) {
        puts("WinHTTP accepted with default TLS and read HTTP 204.");
        return 0;
    }
    if (!positive && !success && error == ERROR_WINHTTP_SECURE_FAILURE &&
        (secure_failure & WINHTTP_CALLBACK_STATUS_FLAG_INVALID_CA) != 0) {
        puts("WinHTTP rejected untrusted CA (12175/INVALID_CA) with default TLS.");
        return 0;
    }
    printf("Unexpected WinHTTP result: status=%lu error=%lu flags=%lu\n",
        (unsigned long)code, (unsigned long)error, (unsigned long)secure_failure);
    return 1;
}
