/* A first-party, short-lived exercise page.  The listener has no access to
   a service address, a credential, an executable path or a script. It serves
   one immutable resource and can ask the home window for one sample index. */
#ifndef CX_PRACTICE_PAGE_INC
#define CX_PRACTICE_PAGE_INC

#include <winsock2.h>
#include "resource.h"

#define CX_PRACTICE_ASK (WM_APP + 31)
#define CX_PRACTICE_COUNT 6
#define CX_PRACTICE_MISS (-1)
#define CX_PRACTICE_DENIED (-2)
#define CX_PRACTICE_BUSY (-3)

typedef struct CX_PRACTICE_PAGE {
    HWND owner;
    HANDLE thread, stop, completed;
    SOCKET listener;
    WCHAR url[48];
    char origin[48], key[37];
    char *html, *keySlot;
    DWORD bytes, remaining;
    BOOL linked;
    LONG id;
    /* The listener allows only one outstanding request. Only the UI takes
       it, and only the UI publishes the answer before signalling completed. */
    volatile LONG pending;
    int index, answer;
    BOOL deep;
} CX_PRACTICE_PAGE;

static const char *cx_practice_find(const char *data, DWORD bytes, const char *needle) {
    DWORD i, j, n = (DWORD)lstrlenA(needle);
    if (!n || n > bytes) return NULL;
    for (i = 0; i <= bytes - n; ++i) {
        for (j = 0; j < n && data[i+j] == needle[j]; ++j) { }
        if (j == n) return data + i;
    }
    return NULL;
}

static BOOL cx_practice_document(CX_PRACTICE_PAGE *page, const char *source, DWORD size, BOOL deep) {
    static const char marker[] = "<!-- practice-host -->";
    static const char blocked[] = "connect-src 'none'";
    static const char local[] = "connect-src 'self'";
    static const char query[] =
        ",async answer(i,d){"
        "if(!Number.isInteger(i)||i<0||i>=6||typeof d!=='boolean')throw Error('unavailable');"
        "let r;try{r=await fetch('/answer',{method:'POST',mode:'same-origin',credentials:'omit',"
        "redirect:'error',headers:{'X-Practice-Page':'%s','Content-Type':'text/plain'},"
        "body:i+':'+Number(d)})}catch{throw Error('unavailable')}"
        "if(!r.ok)throw Error(r.status===403?'expired':r.status===404?'miss':'unavailable');"
        "const s=await r.text();if(!/^[0-2]$/.test(s))throw Error('miss');return Number(s)}";
    char script[1024], callback[768] = {0};
    const char *at, *policy;
    DWORD before, after, injected;
    if (!source || !size || size > 512 * 1024) return FALSE;
    at = cx_practice_find(source, size, marker);
    policy = cx_practice_find(source, size, blocked);
    if (!at || !policy || policy >= at) return FALSE;
    static const char placeholder[] = "00000000-0000-0000-0000-000000000000";
    if (page->linked) wsprintfA(callback, query, placeholder);
    injected = (DWORD)wsprintfA(script,
        "<script>window.practiceSource=Object.freeze({settings:Object.freeze({deepThinking:%s})%s})</script>",
        deep ? "true" : "false", callback);
    before = (DWORD)(at - source);
    after = before + (DWORD)sizeof(marker) - 1;
    page->bytes = before + injected + size - after;
    page->html = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, page->bytes + 1);
    if (!page->html) return FALSE;
    CopyMemory(page->html, source, before);
    if (page->linked) CopyMemory(page->html + (policy - source), local, sizeof(local)-1);
    CopyMemory(page->html + before, script, injected);
    CopyMemory(page->html + before + injected, source + after, size - after);
    if (page->linked) {
        page->keySlot = (char *)cx_practice_find(page->html + before, injected, placeholder);
        if (!page->keySlot) return FALSE;
    }
    return TRUE;
}

static BOOL cx_practice_send(CX_PRACTICE_PAGE *page, SOCKET client, const char *bytes, DWORD size) {
    while (size && WaitForSingleObject(page->stop, 0) == WAIT_TIMEOUT) {
        int n = send(client, bytes, (int)size, 0);
        if (n <= 0) return FALSE;
        size -= n; bytes += n;
    }
    return size == 0;
}

static void cx_practice_respond(CX_PRACTICE_PAGE *page, SOCKET client, const char *status,
    const char *body, DWORD bytes) {
    char header[640];
    int n = wsprintfA(header, "HTTP/1.1 %s\r\nConnection: close\r\nContent-Length: %lu\r\n"
        "Content-Type: %s; charset=utf-8\r\nCache-Control: no-store\r\n"
        "X-Content-Type-Options: nosniff\r\nReferrer-Policy: same-origin\r\n"
        "Content-Security-Policy: frame-ancestors 'none'; object-src 'none'\r\n\r\n",
        status, bytes, body == page->html ? "text/html" : "text/plain");
    if (cx_practice_send(page, client, header, (DWORD)n) && bytes)
        (void)cx_practice_send(page, client, body, bytes);
}

/* Exact HTTP/1.1 routes. There is no CORS, file serving, service forwarding
   or arbitrary question input. Only the three bytes N:D are meaningful. */
static BOOL cx_practice_headers(const CX_PRACTICE_PAGE *page, char *header, BOOL *post) {
    char *end, *value;
    BOOL host = FALSE, origin = FALSE, key = FALSE, length = FALSE, plain = FALSE;
    end = (char *)cx_practice_find(header, (DWORD)lstrlenA(header), "\r\n");
    if (!end) return FALSE;
    *end = 0;
    *post = !lstrcmpA(header, "POST /answer HTTP/1.1");
    if (*post ? !page->linked : lstrcmpA(header, "GET / HTTP/1.1")) return FALSE;
    for (header = end + 2; *header; header = end + 2) {
        end = (char *)cx_practice_find(header, (DWORD)lstrlenA(header), "\r\n");
        if (!end) return FALSE;
        *end = 0;
        for (value = header; *value && *value != ':'; ++value)
            if (*value <= ' ' || *value >= 127) return FALSE;
        if (value == header || *value != ':') return FALSE;
        *value++ = 0;
        while (*value == ' ' || *value == '\t') ++value;
        if (!lstrcmpiA(header, "Host")) {
            if (host || lstrcmpA(value, page->origin + 7)) return FALSE;
            host = TRUE;
        } else if (!lstrcmpiA(header, "Origin")) {
            if (origin || lstrcmpA(value, page->origin)) return FALSE;
            origin = TRUE;
        } else if (!lstrcmpiA(header, "X-Practice-Page")) {
            if (key || !page->key[0] || lstrcmpA(value, page->key)) return FALSE;
            key = TRUE;
        } else if (!lstrcmpiA(header, "Content-Length")) {
            if (length || lstrcmpA(value, *post ? "3" : "0")) return FALSE;
            length = TRUE;
        } else if (!lstrcmpiA(header, "Content-Type")) {
            if (plain || lstrcmpiA(value, "text/plain")) return FALSE;
            plain = TRUE;
        } else if (!lstrcmpiA(header, "Transfer-Encoding") || !lstrcmpiA(header, "Upgrade") ||
            !lstrcmpiA(header, "Expect")) return FALSE;
        else if (!lstrcmpiA(header, "Sec-Fetch-Site") && lstrcmpA(value, "same-origin") &&
            (*post || lstrcmpA(value, "none"))) return FALSE;
    }
    return host && (!*post || (origin && key && length && plain));
}

static void cx_practice_client(CX_PRACTICE_PAGE *page, SOCKET client) {
    char buffer[8193], answer;
    DWORD total = 0, start = GetTickCount(), offset, timeout = 500;
    HANDLE events[] = {page->stop, page->completed};
    const char *split, *body;
    BOOL post;
    int n;
    if (setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, (const char *)&timeout, sizeof(timeout)) ||
        setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, (const char *)&timeout, sizeof(timeout))) return;
    do {
        if (total >= sizeof(buffer) - 1 || GetTickCount()-start > 2500 ||
            WaitForSingleObject(page->stop, 0) != WAIT_TIMEOUT) return;
        n = recv(client, buffer + total, (int)sizeof(buffer)-1-(int)total, 0);
        if (n <= 0) return;
        total += n; buffer[total] = 0;
        split = cx_practice_find(buffer, total, "\r\n\r\n");
    } while (!split);
    offset = (DWORD)(split - buffer) + 4;
    buffer[offset-2] = 0;
    if ((DWORD)lstrlenA(buffer) != offset-2 || !cx_practice_headers(page, buffer, &post)) goto reject;
    if (!post) {
        WCHAR nonce[37];
        if (total != offset) goto reject;
        /* Reopening or refreshing creates a new page. Its first query must
           be confirmed by the user again, even with the same loopback URL. */
        page->remaining = 0;
        if (page->linked) {
            if (!cx_device_uuid_v4(nonce, ARRAYSIZE(nonce)) ||
                WideCharToMultiByte(CP_UTF8, 0, nonce, -1, page->key, sizeof(page->key), NULL, NULL) != sizeof(page->key))
                goto reject;
            CopyMemory(page->keySlot, page->key, sizeof(page->key) - 1);
        }
        cx_practice_respond(page, client, "200 OK", page->html, page->bytes);
        return;
    }
    if (total > offset+3 || offset+3 > sizeof(buffer)) goto reject;
    while (total < offset+3) {
        if (WaitForSingleObject(page->stop, 0) != WAIT_TIMEOUT) return;
        n = recv(client, buffer + total, (int)(offset+3-total), 0);
        if (n <= 0) return;
        total += n;
    }
    body = buffer + offset;
    if (body[0] < '0' || body[0] >= '0'+CX_PRACTICE_COUNT || body[1] != ':' ||
        (body[2] != '1' && body[2] != '0')) goto reject;
    page->index = body[0]-'0';
    page->deep = body[2] == '1';
    page->answer = CX_PRACTICE_BUSY;
    ResetEvent(page->completed);
    InterlockedExchange(&page->pending, 1);
    if (!PostMessageW(page->owner, CX_PRACTICE_ASK, (WPARAM)page->id, 0)) {
        InterlockedExchange(&page->pending, 0);
        goto reject;
    }
    if (WaitForMultipleObjects(2, events, FALSE, INFINITE) != WAIT_OBJECT_0+1) return;
    if (page->answer == CX_PRACTICE_DENIED) goto reject;
    if (page->answer == CX_PRACTICE_MISS) cx_practice_respond(page, client, "404 No match", "", 0);
    else if (page->answer >= 0 && page->answer < 3) {
        answer = (char)('0'+page->answer);
        cx_practice_respond(page, client, "200 OK", &answer, 1);
    } else cx_practice_respond(page, client, "503 Unavailable", "", 0);
    return;
reject:
    cx_practice_respond(page, client, "403 Forbidden", "", 0);
}

static DWORD WINAPI cx_practice_serve(void *context) {
    CX_PRACTICE_PAGE *page = context;
    while (WaitForSingleObject(page->stop, 0) == WAIT_TIMEOUT) {
        fd_set reads;
        struct timeval timeout = {0, 200000};
        SOCKET client;
        int count;
        FD_ZERO(&reads); FD_SET(page->listener, &reads);
        count = select(0, &reads, NULL, NULL, &timeout);
        if (count == SOCKET_ERROR) break;
        if (!count) continue;
        client = accept(page->listener, NULL, NULL);
        if (client == INVALID_SOCKET) break;
        cx_practice_client(page, client);
        closesocket(client);
    }
    return 0;
}

static void cx_practice_complete(CX_PRACTICE_PAGE *page, int answer) {
    if (!page || InterlockedCompareExchange(&page->pending, 0, 2) != 2) return;
    page->answer = answer;
    SetEvent(page->completed);
}

static void cx_practice_stop(CX_PRACTICE_PAGE **owned) {
    CX_PRACTICE_PAGE *page = *owned;
    if (!page) return;
    *owned = NULL;
    if (page->stop) SetEvent(page->stop);
    if (page->thread) { WaitForSingleObject(page->thread, INFINITE); CloseHandle(page->thread); }
    if (page->stop) CloseHandle(page->stop);
    if (page->completed) CloseHandle(page->completed);
    if (page->listener != INVALID_SOCKET) closesocket(page->listener);
    if (page->html) HeapFree(GetProcessHeap(), 0, page->html);
    HeapFree(GetProcessHeap(), 0, page);
    WSACleanup();
}

static CX_PRACTICE_PAGE *cx_practice_start(HWND window, BOOL linked, BOOL deep) {
    static LONG pages;
    struct sockaddr_in address = {0};
    int length = sizeof(address);
    BOOL exclusive = TRUE;
    WSADATA sockets;
    HRSRC resource = FindResourceW(NULL, MAKEINTRESOURCEW(CX_RESOURCE_PRACTICE_PAGE), RT_RCDATA);
    HGLOBAL handle = resource ? LoadResource(NULL, resource) : NULL;
    CX_PRACTICE_PAGE *page;
    if (!window || !handle || WSAStartup(MAKEWORD(2, 2), &sockets)) return NULL;
    page = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*page));
    if (!page) { WSACleanup(); return NULL; }
    page->owner = window;
    page->linked = linked;
    page->id = InterlockedIncrement(&pages);
    page->listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    page->stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    page->completed = CreateEventW(NULL, TRUE, FALSE, NULL);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (page->listener == INVALID_SOCKET || !page->stop || !page->completed ||
        setsockopt(page->listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&exclusive, sizeof(exclusive)) ||
        bind(page->listener, (const struct sockaddr *)&address, sizeof(address)) ||
        getsockname(page->listener, (struct sockaddr *)&address, &length) || listen(page->listener, 4)) goto failed;
    wsprintfA(page->origin, "http://127.0.0.1:%u", (UINT)ntohs(address.sin_port));
    wsprintfW(page->url, L"%S/", page->origin);
    if (!cx_practice_document(page, (const char *)LockResource(handle), SizeofResource(NULL, resource), deep)) goto failed;
    page->thread = CreateThread(NULL, 0, cx_practice_serve, page, 0, NULL);
    if (page->thread) return page;
failed:
    cx_practice_stop(&page);
    return NULL;
}
#endif
