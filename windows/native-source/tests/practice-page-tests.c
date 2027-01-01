/* Private exercise page, loopback only. No browser, credential, application
   discovery, file handoff, external service or real client is used here. */
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <wchar.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "practice line %d: %s\n", __LINE__, #expr); ExitProcess(1); } } while (0)

static BOOL cx_device_uuid_v4(WCHAR *out, DWORD cap) {
    static int serial;
    if (cap < 37) return FALSE;
    lstrcpyW(out, L"abcdef12-3456-47ab-8123-456789abcdef");
    out[35] = (WCHAR)(L'0' + (++serial % 10));
    return TRUE;
}
#include "../practice-page.inc"

static char response[540000];
static const char *exchange(CX_PRACTICE_PAGE *page, const char *request) {
    struct sockaddr_in address;
    SOCKET client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int length = sizeof(address), n, offset = 0;
    DWORD timeout = 4000;
    const char *body;
    CHECK(client != INVALID_SOCKET);
    CHECK(!getsockname(page->listener, (struct sockaddr *)&address, &length));
    CHECK(address.sin_family == AF_INET && address.sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    CHECK(!setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout)));
    CHECK(!connect(client, (const struct sockaddr *)&address, sizeof(address)));
    CHECK(send(client, request, (int)strlen(request), 0) == (int)strlen(request));
    while ((n = recv(client, response + offset, (int)sizeof(response)-offset-1, 0)) > 0) offset += n;
    closesocket(client);
    CHECK(!n);
    response[offset] = 0;
    body = strstr(response, "\r\n\r\n");
    CHECK(body);
    return body+4;
}

static DWORD WINAPI test_client(void *arg) {
    CX_PRACTICE_PAGE *page = arg;
    char request[512];
    const char *body;
    wsprintfA(request, "GET / HTTP/1.1\r\nHost: %s\r\n\r\n", page->origin+7);
    body = exchange(page, request);
    CHECK(strstr(response, "HTTP/1.1 200 OK") && strstr(response, "frame-ancestors 'none'"));
    CHECK(strlen(body) == page->bytes && strstr(body, "window.practiceSource="));
    CHECK(!strstr(body, "<!-- practice-host -->") && !strstr(body, "Bearer "));
    CHECK(strstr(body, page->linked ? "connect-src 'self'" : "connect-src 'none'"));
    CHECK((strstr(body, "fetch('/answer'") != NULL) == page->linked);
    CHECK(strstr(body, page->linked ? "deepThinking:false" : "deepThinking:true"));
    if (!page->linked) {
        wsprintfA(request, "POST /answer HTTP/1.1\r\nHost: %s\r\nContent-Length: 3\r\n\r\n0:1", page->origin+7);
        exchange(page, request);
        CHECK(strstr(response, "403 Forbidden"));
        return 0;
    }
    CHECK(strstr(body, page->key));
    {
        char previous[37];
        lstrcpyA(previous, page->key);
        body = exchange(page, request);
        CHECK(strcmp(previous, page->key) && strstr(body, page->key) && !strstr(body, previous));
        wsprintfA(request, "POST /answer HTTP/1.1\r\nHost: %s\r\nContent-Type: text/plain\r\n"
            "Origin: %s\r\nX-Practice-Page: %s\r\nContent-Length: 3\r\n\r\n0:1",
            page->origin+7, page->origin, previous);
        exchange(page, request);
        CHECK(strstr(response, "403 Forbidden"));
    }
    {
        const char *tests[] = { "1:1", "0:0", "2:0", "5:1" };
        unsigned i;
        for (i=0; i<ARRAYSIZE(tests); ++i) {
            wsprintfA(request, "POST /answer HTTP/1.1\r\nHost: %s\r\nContent-Type: text/plain\r\n"
                "Origin: %s\r\nX-Practice-Page: %s\r\nContent-Length: 3\r\n\r\n%s",
                page->origin+7, page->origin, page->key, tests[i]);
            body = exchange(page, request);
            CHECK(!strcmp(body, i == 0 ? "0" : i == 1 ? "1" : ""));
            CHECK(strstr(response, i == 2 ? "404 No match" : i == 3 ? "403 Forbidden" : "200 OK"));
        }
    }
    return 0;
}

static void test_page(HWND owner, BOOL linked) {
    CX_PRACTICE_PAGE *page = cx_practice_start(owner, linked, !linked);
    HANDLE thread;
    MSG m;
    DWORD start = GetTickCount();
    int requested = 0;
    CHECK(page && page->listener != INVALID_SOCKET);
    thread = CreateThread(NULL, 0, test_client, page, 0, NULL);
    CHECK(thread);
    while (WaitForSingleObject(thread, 0) == WAIT_TIMEOUT) {
        CHECK(GetTickCount()-start < 12000);
        while (PeekMessageW(&m, owner, CX_PRACTICE_ASK, CX_PRACTICE_ASK, PM_REMOVE)) {
            CHECK(linked && (LONG)m.wParam == page->id && !m.lParam);
            CHECK(InterlockedCompareExchange(&page->pending, 2, 1) == 1);
            CHECK(page->index == (requested == 0 ? 1 : requested == 1 ? 0 : requested == 2 ? 2 : 5));
            CHECK(page->deep == (requested == 0 || requested == 3));
            cx_practice_complete(page, requested == 0 ? 0 : requested == 1 ? 1 :
                requested == 2 ? CX_PRACTICE_MISS : CX_PRACTICE_DENIED);
            ++requested;
        }
        MsgWaitForMultipleObjects(1, &thread, FALSE, 50, QS_POSTMESSAGE);
    }
    CloseHandle(thread);
    CHECK(requested == (linked ? 4 : 0));
    cx_practice_stop(&page);
    CHECK(!page);
}

int main(void) {
    HWND owner = CreateWindowExW(0, L"STATIC", L"fixture", 0, 0, 0, 1, 1, HWND_MESSAGE, NULL, GetModuleHandleW(NULL), NULL);
    CHECK(owner);
    test_page(owner, FALSE);
    test_page(owner, TRUE);
    DestroyWindow(owner);
    puts("PASS embedded offline and loopback exercise page, fixed samples, deep option and answer-only responses");
    return 0;
}
