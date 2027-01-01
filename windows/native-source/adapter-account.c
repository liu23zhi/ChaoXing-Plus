#include "adapter-account.h"
#include "browser-extension.h"
#include "ordinary-network.h"
#include "diagnostic-notice.h"
#include "native-d04.h"
#include "json.h"
#include "audit.h"
#include <winhttp.h>
#include <bcrypt.h>

/* Load WinHTTP and SHA-256 support from the system without linking a CRT. */
typedef HINTERNET (WINAPI *PFN_WinHttpOpen)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD);
typedef HINTERNET (WINAPI *PFN_WinHttpConnect)(HINTERNET, LPCWSTR, INTERNET_PORT, DWORD);
typedef HINTERNET (WINAPI *PFN_WinHttpOpenRequest)(HINTERNET, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR *, DWORD);
typedef BOOL (WINAPI *PFN_WinHttpSetTimeouts)(HINTERNET, int, int, int, int);
typedef BOOL (WINAPI *PFN_WinHttpAddRequestHeaders)(HINTERNET, LPCWSTR, DWORD, DWORD);
typedef BOOL (WINAPI *PFN_WinHttpSendRequest)(HINTERNET, LPCWSTR, DWORD, LPVOID, DWORD, DWORD, DWORD_PTR);
typedef BOOL (WINAPI *PFN_WinHttpReceiveResponse)(HINTERNET, LPVOID);
typedef BOOL (WINAPI *PFN_WinHttpQueryHeaders)(HINTERNET, DWORD, LPCWSTR, LPVOID, LPDWORD, LPDWORD);
typedef BOOL (WINAPI *PFN_WinHttpReadData)(HINTERNET, LPVOID, DWORD, LPDWORD);
typedef BOOL (WINAPI *PFN_WinHttpCloseHandle)(HINTERNET);
typedef BOOL (WINAPI *PFN_WinHttpCrackUrl)(LPCWSTR, DWORD, DWORD, LPURL_COMPONENTS);
typedef BOOL (WINAPI *PFN_WinHttpSetOption)(HINTERNET, DWORD, LPVOID, DWORD);
typedef WINHTTP_STATUS_CALLBACK (WINAPI *PFN_WinHttpSetStatusCallback)(HINTERNET, WINHTTP_STATUS_CALLBACK, DWORD, DWORD_PTR);
typedef NTSTATUS (WINAPI *PFN_BCryptOpenAlgorithmProvider)(BCRYPT_ALG_HANDLE *, LPCWSTR, LPCWSTR, ULONG);
typedef NTSTATUS (WINAPI *PFN_BCryptGetProperty)(BCRYPT_HANDLE, LPCWSTR, PUCHAR, ULONG, ULONG *, ULONG);
typedef NTSTATUS (WINAPI *PFN_BCryptCreateHash)(BCRYPT_ALG_HANDLE, BCRYPT_HASH_HANDLE *, PUCHAR, ULONG, PUCHAR, ULONG, ULONG);
typedef NTSTATUS (WINAPI *PFN_BCryptHashData)(BCRYPT_HASH_HANDLE, PUCHAR, ULONG, ULONG);
typedef NTSTATUS (WINAPI *PFN_BCryptFinishHash)(BCRYPT_HASH_HANDLE, PUCHAR, ULONG, ULONG);
typedef NTSTATUS (WINAPI *PFN_BCryptDestroyHash)(BCRYPT_HASH_HANDLE);
typedef NTSTATUS (WINAPI *PFN_BCryptCloseAlgorithmProvider)(BCRYPT_ALG_HANDLE, ULONG);

typedef struct CX_WINHTTP_API {
    HMODULE module;
    PFN_WinHttpOpen open;
    PFN_WinHttpConnect connect;
    PFN_WinHttpOpenRequest openRequest;
    PFN_WinHttpSetTimeouts setTimeouts;
    PFN_WinHttpAddRequestHeaders addHeaders;
    PFN_WinHttpSendRequest send;
    PFN_WinHttpReceiveResponse receive;
    PFN_WinHttpQueryHeaders query;
    PFN_WinHttpReadData read;
    PFN_WinHttpCloseHandle close;
    PFN_WinHttpCrackUrl crack;
    PFN_WinHttpSetOption setOption;
    PFN_WinHttpSetStatusCallback setCallback;
} CX_WINHTTP_API;

static CX_WINHTTP_API g_http;
static INIT_ONCE g_httpOnce = INIT_ONCE_STATIC_INIT;
static INIT_ONCE g_hashOnce = INIT_ONCE_STATIC_INIT;
static HMODULE g_bcrypt;
static PFN_BCryptOpenAlgorithmProvider g_bcryptOpen;
static PFN_BCryptGetProperty g_bcryptProperty;
static PFN_BCryptCreateHash g_bcryptCreate;
static PFN_BCryptHashData g_bcryptData;
static PFN_BCryptFinishHash g_bcryptFinish;
static PFN_BCryptDestroyHash g_bcryptDestroy;
static PFN_BCryptCloseAlgorithmProvider g_bcryptClose;

static DWORD cx_wlen(const WCHAR *text) { return text ? (DWORD)lstrlenW(text) : 0; }
static DWORD cx_alen(const char *text) { return text ? (DWORD)lstrlenA(text) : 0; }
static BOOL cx_mem_equal(const void *left, const void *right, DWORD length) {
    const BYTE *a = (const BYTE *)left, *b = (const BYTE *)right; DWORD i;
    for (i = 0; i < length; i++) if (a[i] != b[i]) return FALSE;
    return TRUE;
}

/*
 * cx_strip_api_prefix 把 `length` 长度的 URL 尾部若为 API 前缀则剥掉，返回新长度。
 *
 * 为什么需要它（2026-11-14 后端改名 /adapter-service → /api）：
 * 用户保存的 base URL 有两种历史形态（带旧前缀 / 不带前缀）。若不剥，
 * 拼接后会出现 https://host/adapter-service/api/... 这类双前缀，必然 404。
 * 两个前缀都要认：老用户存的是旧前缀，新用户可能存新前缀。
 *
 * 长度一律用 lstrlenW 现算，**不写死 16** —— 旧实现硬编码了 "/adapter-service"
 * 的字符数，改前缀时会静默算出错误位置。
 */
static DWORD cx_strip_api_prefix(const WCHAR *text, DWORD length) {
    DWORD legacy = cx_wlen(CX_ADAPTER_API_PREFIX_LEGACY);
    DWORD current = cx_wlen(CX_ADAPTER_API_PREFIX_NEW);
    if (text && length >= legacy &&
        cx_mem_equal(text + length - legacy, CX_ADAPTER_API_PREFIX_LEGACY, legacy * sizeof(WCHAR)))
        return length - legacy;
    if (text && length >= current &&
        cx_mem_equal(text + length - current, CX_ADAPTER_API_PREFIX_NEW, current * sizeof(WCHAR)))
        return length - current;
    return length;
}
static void cx_error(WCHAR *out, DWORD cap, const WCHAR *value) {
    if (out && cap) lstrcpynW(out, value, (int)cap);
}
static BOOL CALLBACK cx_init_http(PINIT_ONCE once, PVOID parameter, PVOID *context) {
    (void)once; (void)parameter; (void)context;
    if (!g_http.module) g_http.module = LoadLibraryW(L"winhttp.dll");
    if (!g_http.module) return FALSE;
#define CX_HTTP_LOAD(apiName, field) g_http.field = (PFN_WinHttp##apiName)GetProcAddress(g_http.module, "WinHttp" #apiName)
    CX_HTTP_LOAD(Open, open); CX_HTTP_LOAD(Connect, connect); CX_HTTP_LOAD(OpenRequest, openRequest);
    CX_HTTP_LOAD(SetTimeouts, setTimeouts); CX_HTTP_LOAD(AddRequestHeaders, addHeaders); CX_HTTP_LOAD(SendRequest, send);
    CX_HTTP_LOAD(ReceiveResponse, receive); CX_HTTP_LOAD(QueryHeaders, query); CX_HTTP_LOAD(ReadData, read);
    CX_HTTP_LOAD(CloseHandle, close); CX_HTTP_LOAD(CrackUrl, crack);
    CX_HTTP_LOAD(SetOption, setOption); CX_HTTP_LOAD(SetStatusCallback, setCallback);
#undef CX_HTTP_LOAD
    return g_http.open && g_http.connect && g_http.openRequest && g_http.setTimeouts
        && g_http.addHeaders && g_http.send && g_http.receive && g_http.query
        && g_http.read && g_http.close && g_http.crack && g_http.setOption;
}
static BOOL cx_load_http(void) { return InitOnceExecuteOnce(&g_httpOnce, cx_init_http, NULL, NULL); }
static BOOL CALLBACK cx_init_hash(PINIT_ONCE once, PVOID parameter, PVOID *context) {
    (void)once; (void)parameter; (void)context;
    if (!g_bcrypt) g_bcrypt = LoadLibraryW(L"bcrypt.dll");
    if (!g_bcrypt) return FALSE;
    if (!g_bcryptOpen) g_bcryptOpen = (PFN_BCryptOpenAlgorithmProvider)GetProcAddress(g_bcrypt, "BCryptOpenAlgorithmProvider");
    if (!g_bcryptProperty) g_bcryptProperty = (PFN_BCryptGetProperty)GetProcAddress(g_bcrypt, "BCryptGetProperty");
    if (!g_bcryptCreate) g_bcryptCreate = (PFN_BCryptCreateHash)GetProcAddress(g_bcrypt, "BCryptCreateHash");
    if (!g_bcryptData) g_bcryptData = (PFN_BCryptHashData)GetProcAddress(g_bcrypt, "BCryptHashData");
    if (!g_bcryptFinish) g_bcryptFinish = (PFN_BCryptFinishHash)GetProcAddress(g_bcrypt, "BCryptFinishHash");
    if (!g_bcryptDestroy) g_bcryptDestroy = (PFN_BCryptDestroyHash)GetProcAddress(g_bcrypt, "BCryptDestroyHash");
    if (!g_bcryptClose) g_bcryptClose = (PFN_BCryptCloseAlgorithmProvider)GetProcAddress(g_bcrypt, "BCryptCloseAlgorithmProvider");
    return g_bcryptOpen && g_bcryptProperty && g_bcryptCreate && g_bcryptData && g_bcryptFinish && g_bcryptDestroy && g_bcryptClose;
}
static BOOL cx_load_hash(void) { return InitOnceExecuteOnce(&g_hashOnce, cx_init_hash, NULL, NULL); }
static BOOL cx_append_w(WCHAR *out, DWORD cap, DWORD *used, const WCHAR *text) {
    DWORD n = cx_wlen(text);
    if (!out || !used || !text || n >= cap - *used) return FALSE;
    CopyMemory(out + *used, text, (SIZE_T)n * sizeof(WCHAR)); *used += n; out[*used] = 0; return TRUE;
}
static BOOL cx_build_url(const WCHAR *base, const WCHAR *path, WCHAR *out, DWORD cap) {
    DWORD n, p, pathAt = 0;
    if (!base || !path || !out || cap < 2) return FALSE;
    n = cx_wlen(base); while (n && base[n - 1] == L'/') n--;
    /* Strip a historical API prefix from the path, never the authority. */
    if (n >= 8 && CompareStringOrdinal(base, 8, L"https://", 8, TRUE) == CSTR_EQUAL) pathAt = 8;
    else if (n >= 7 && CompareStringOrdinal(base, 7, L"http://", 7, TRUE) == CSTR_EQUAL) pathAt = 7;
    while (pathAt < n && base[pathAt] != L'/') ++pathAt;
    n = pathAt + cx_strip_api_prefix(base + pathAt, n - pathAt);
    p = 0; while (path[p] == L'/') p++;
    if (n + 1 + cx_wlen(path + p) >= cap) return FALSE;
    CopyMemory(out, base, (SIZE_T)n * sizeof(WCHAR)); out[n] = L'/';
    lstrcpyW(out + n + 1, path + p); return TRUE;
}
static BOOL cx_wide_utf8(const WCHAR *text, char **out, DWORD *length) {
    int n; char *value;
    if (!out || !length || !text) return FALSE; *out = NULL; *length = 0;
    n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, NULL, 0, NULL, NULL);
    if (n <= 0) return FALSE;
    value = (char *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)n);
    if (!value || !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, value, n, NULL, NULL)) {
        if (value) HeapFree(GetProcessHeap(), 0, value); return FALSE;
    }
    *out = value; *length = (DWORD)n - 1; return TRUE;
}
BOOL cx_adapter_same_origin_path(const WCHAR *base, const WCHAR *url, WCHAR *path, DWORD cap) {
    URL_COMPONENTS source, target; DWORD n, i;
    if (!base || !url || !url[0] || !path || cap < 2 || !cx_load_http()) return FALSE;
    path[0] = 0;
    for (i = 0; url[i]; ++i) if (url[i] == L'#' || url[i] < 33 || url[i] == L'\\') return FALSE;
    if (url[0] == L'/') {
        if (url[1] == L'/' || cx_wlen(url) >= cap) return FALSE;
        lstrcpyW(path, url); return TRUE;
    }
    ZeroMemory(&source, sizeof(source)); ZeroMemory(&target, sizeof(target));
    source.dwStructSize = target.dwStructSize = sizeof(source);
    source.dwSchemeLength = source.dwHostNameLength = source.dwUserNameLength = source.dwPasswordLength = (DWORD)-1;
    target.dwSchemeLength = target.dwHostNameLength = target.dwUserNameLength = target.dwPasswordLength = (DWORD)-1;
    target.dwUrlPathLength = target.dwExtraInfoLength = (DWORD)-1;
    if (!g_http.crack(base, 0, 0, &source) || !g_http.crack(url, 0, 0, &target)
        || source.dwUserNameLength || source.dwPasswordLength || target.dwUserNameLength || target.dwPasswordLength
        || (source.nScheme != INTERNET_SCHEME_HTTP && source.nScheme != INTERNET_SCHEME_HTTPS)
        || source.nScheme != target.nScheme || source.nPort != target.nPort
        || source.dwHostNameLength != target.dwHostNameLength
        || CompareStringOrdinal(source.lpszHostName, source.dwHostNameLength, target.lpszHostName, target.dwHostNameLength, TRUE) != CSTR_EQUAL) return FALSE;
    n = target.dwUrlPathLength;
    if (!n || n + target.dwExtraInfoLength >= cap) return FALSE;
    CopyMemory(path, target.lpszUrlPath, n * sizeof(WCHAR));
    if (target.dwExtraInfoLength) { CopyMemory(path + n, target.lpszExtraInfo, target.dwExtraInfoLength * sizeof(WCHAR)); n += target.dwExtraInfoLength; }
    path[n] = 0; return TRUE;
}

static BOOL cx_http_remaining(HINTERNET request, DWORD started, DWORD timeout) {
    DWORD elapsed = GetTickCount() - started, remaining;
    if (elapsed >= timeout) return FALSE;
    remaining = timeout - elapsed;
    return g_http.setTimeouts(request, (int)remaining, (int)remaining, (int)remaining, (int)remaining);
}

static BOOL cx_address_space(WCHAR ch) {
    return ch == L' ' || ch == L'\t' || ch == L'\r' || ch == L'\n';
}

/* Treat the compact command strictly as a container for one URL. Only the
   generated fixed timeout/redirect suffix is recognized; arbitrary options,
   headers, expressions and escapes are not part of this input grammar. */
static BOOL cx_script_address_url(const WCHAR *input, WCHAR *out, DWORD cap) {
    static const WCHAR command[] = L"powershell -c \"iex(irm ";
    static const WCHAR fixedOptions[] = L" -MaximumRedirection 0 -TimeoutSec 15";
    static const WCHAR https[] = L"https://";
    DWORD length, first = 0, prefix, offset, k, optionsLength, segment;
    if (!input || !out) return FALSE;
    length = cx_wlen(input);
    if (!length || length >= cap) return FALSE;
    while (first < length && cx_address_space(input[first])) ++first;
    while (length > first && cx_address_space(input[length - 1])) --length;
    prefix = cx_wlen(command);
    if (length - first > prefix + 2
        && CompareStringOrdinal(input + first, (int)prefix, command, (int)prefix, TRUE) == CSTR_EQUAL) {
        if (input[length - 2] != L')' || input[length - 1] != L'"') return FALSE;
        first += prefix; length -= 2;
        optionsLength = cx_wlen(fixedOptions);
        if (length - first > optionsLength && CompareStringOrdinal(input + length - optionsLength,
            (int)optionsLength, fixedOptions, (int)optionsLength, TRUE) == CSTR_EQUAL) length -= optionsLength;
        if (length - first > 2 && input[first] == L'\'' && input[length - 1] == L'\'') {
            ++first; --length;
        }
    }
    if (length <= first) return FALSE;
    for (k = first; k < length; ++k) {
        WCHAR ch = input[k];
        if (!((ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') || (ch >= L'0' && ch <= L'9')
            || ch == L'.' || ch == L'-' || ch == L'_' || ch == L'~' || ch == L'/' || ch == L':'
            || ch == L'[' || ch == L']')) return FALSE;
    }
    offset = 0;
    if (length - first >= 8 && CompareStringOrdinal(input + first, 8, https, 8, TRUE) == CSTR_EQUAL)
        k = first + 8;
    else if (length - first >= 7 && CompareStringOrdinal(input + first, 7, L"http://", 7, TRUE) == CSTR_EQUAL)
        k = first + 7;
    else { k = first; offset = 8; }
    if (k == length || input[k] == L'/') return FALSE;
    /* Allow one scheme separator only; WinHTTP must never reinterpret an
       unsupported scheme as the authority of a guessed HTTPS URL. */
    for (segment = k; k + 2 < length; ++k)
        if (input[k] == L':' && input[k + 1] == L'/' && input[k + 2] == L'/') return FALSE;
    /* Avoid WinHTTP path normalization changing the address being tested. */
    while (segment < length && input[segment] != L'/') ++segment;
    while (segment < length) {
        k = ++segment;
        while (segment < length && input[segment] != L'/') ++segment;
        if ((segment == k && segment < length) || (segment - k == 1 && input[k] == L'.')
            || (segment - k == 2 && input[k] == L'.' && input[k + 1] == L'.')) return FALSE;
    }
    if (length - first + offset >= cap) return FALSE;
    if (offset) CopyMemory(out, https, offset * sizeof(WCHAR));
    CopyMemory(out + offset, input + first, (length - first) * sizeof(WCHAR));
    out[length - first + offset] = 0;
    return TRUE;
}

typedef struct CX_HTTP_DEADLINE {
    HANDLE done;
    HINTERNET request;
    DWORD timeout;
} CX_HTTP_DEADLINE;

BOOL cx_adapter_script_address_parts(const WCHAR *address, WCHAR *url, DWORD urlCap,
    WCHAR *origin, DWORD originCap, WCHAR *error, DWORD errorCap) {
    URL_COMPONENTS parts; WCHAR host[512]; DWORD n;
    if (!url || !origin || !cx_load_http() || !cx_script_address_url(address, url, urlCap)) goto invalid;
    ZeroMemory(&parts, sizeof(parts)); parts.dwStructSize = sizeof(parts);
    parts.lpszHostName = host; parts.dwHostNameLength = 512;
    if (!g_http.crack(url, 0, 0, &parts) || !parts.dwHostNameLength
        || parts.dwUserNameLength || parts.dwPasswordLength) goto invalid;
    host[parts.dwHostNameLength] = 0;
    if (parts.nScheme != INTERNET_SCHEME_HTTPS && (parts.nScheme != INTERNET_SCHEME_HTTP
        || cx_script_host_network(host, parts.dwHostNameLength) == CX_PUBLIC)) goto invalid;
    n = parts.nScheme == INTERNET_SCHEME_HTTPS ? 8 : 7;
    while (url[n] && url[n] != L'/') ++n;
    if (n >= originCap) goto invalid;
    CopyMemory(origin, url, n * sizeof(WCHAR)); origin[n] = 0;
    return TRUE;
invalid:
    cx_error(error, errorCap, L"请填写有效的 HTTPS 脚本 URL 或系统生成的简短 PowerShell 指令。");
    return FALSE;
}

/* Legacy request deadline. Do not use this synchronous path for cooperative
   diagnostic cancellation; WinHTTP only supports cancelling pending async
   operations by closing the request. */
static DWORD WINAPI cx_http_deadline_work(LPVOID context) {
    CX_HTTP_DEADLINE *deadline = (CX_HTTP_DEADLINE *)context;
    if (WaitForSingleObject(deadline->done, deadline->timeout) == WAIT_TIMEOUT) {
        HINTERNET request = (HINTERNET)InterlockedExchangePointer((PVOID volatile *)&deadline->request, NULL);
        if (request) g_http.close(request);
    }
    return 0;
}

/* The requesting worker alone calls WinHTTP on this async request; it never
   closes the handle until the outstanding API call itself has returned. A
   pending operation and its notifications may outlive WinHttpCloseHandle.
   Own the send/read buffers independently of the worker, and drop the
   handle's reference only in the final HANDLE_CLOSING callback. */
typedef struct CX_HTTP_DIAGNOSTIC_IO {
    volatile LONG references, status;
    DWORD received, uploadSize, responseSize;
    HANDLE completed;
    char *upload, *response;
} CX_HTTP_DIAGNOSTIC_IO;

static void cx_http_diag_release(CX_HTTP_DIAGNOSTIC_IO *io) {
    if (InterlockedDecrement(&io->references)) return;
    if (io->completed) CloseHandle(io->completed);
    if (io->upload) {
        SecureZeroMemory(io->upload, io->uploadSize);
        HeapFree(GetProcessHeap(), 0, io->upload);
    }
    if (io->response) {
        SecureZeroMemory(io->response, io->responseSize);
        HeapFree(GetProcessHeap(), 0, io->response);
    }
    HeapFree(GetProcessHeap(), 0, io);
}

static void CALLBACK cx_http_diag_callback(HINTERNET request, DWORD_PTR context, DWORD status, LPVOID data, DWORD size) {
    CX_HTTP_DIAGNOSTIC_IO *io = (CX_HTTP_DIAGNOSTIC_IO *)context;
    (void)request; (void)data;
    if (!io) return;
    if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) cx_http_diag_release(io);
    else if (status == WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE || status == WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE ||
        status == WINHTTP_CALLBACK_STATUS_READ_COMPLETE || status == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR) {
        io->received = status == WINHTTP_CALLBACK_STATUS_READ_COMPLETE ? size : 0;
        InterlockedExchange(&io->status, (LONG)status);
        SetEvent(io->completed);
    }
}

static BOOL cx_http_diag_live(HANDLE stop, DWORD started, DWORD timeout) {
    return WaitForSingleObject(stop, 0) == WAIT_TIMEOUT && GetTickCount() - started < timeout;
}

static BOOL cx_http_diag_wait(CX_HTTP_DIAGNOSTIC_IO *io, HANDLE stop, DWORD started, DWORD timeout, DWORD expected) {
    HANDLE ready[2] = {stop, io->completed};
    DWORD elapsed = GetTickCount() - started;
    /* A simultaneous stop wins over successful completion. */
    return elapsed < timeout && WaitForMultipleObjects(ARRAYSIZE(ready), ready, FALSE, timeout - elapsed) == WAIT_OBJECT_0 + 1
        && (DWORD)InterlockedCompareExchange(&io->status, 0, 0) == expected && cx_http_diag_live(stop, started, timeout);
}

static BOOL cx_http_diag_exchange(HINTERNET request, const char *json, DWORD cap, CX_ADAPTER_REPLY *reply,
    HANDLE stop, DWORD started, DWORD timeout) {
    static const DWORD events = WINHTTP_CALLBACK_FLAG_HANDLES | WINHTTP_CALLBACK_FLAG_SENDREQUEST_COMPLETE
        | WINHTTP_CALLBACK_FLAG_HEADERS_AVAILABLE | WINHTTP_CALLBACK_FLAG_READ_COMPLETE | WINHTTP_CALLBACK_FLAG_REQUEST_ERROR;
    CX_HTTP_DIAGNOSTIC_IO *io = NULL;
    DWORD_PTR context;
    DWORD status = 0, statusSize = sizeof(status), used = 0, size;
    BOOL ok = FALSE;
    if (!cap || !cx_http_diag_live(stop, started, timeout)) goto done;
    io = (CX_HTTP_DIAGNOSTIC_IO *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*io));
    if (!io) goto done;
    io->references = 1;
    io->completed = CreateEventW(NULL, FALSE, FALSE, NULL);
    io->uploadSize = cx_alen(json);
    io->responseSize = cap + 1;
    io->response = (char *)HeapAlloc(GetProcessHeap(), 0, io->responseSize);
    if (io->uploadSize) {
        io->upload = (char *)HeapAlloc(GetProcessHeap(), 0, io->uploadSize);
        if (io->upload) CopyMemory(io->upload, json, io->uploadSize);
    }
    if (!io->completed || !io->response || (io->uploadSize && !io->upload)) goto done;
    context = (DWORD_PTR)io;
    if (!g_http.setOption(request, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)) ||
        g_http.setCallback(request, cx_http_diag_callback, events, 0) == WINHTTP_INVALID_STATUS_CALLBACK) goto done;
    InterlockedIncrement(&io->references); /* request callback owns the other reference */
    if (!cx_http_diag_live(stop, started, timeout) ||
        !g_http.send(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, io->upload, io->uploadSize, io->uploadSize, context) ||
        !cx_http_diag_wait(io, stop, started, timeout, WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE) ||
        !g_http.receive(request, NULL) ||
        !cx_http_diag_wait(io, stop, started, timeout, WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE) ||
        !g_http.query(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &statusSize, NULL)) goto done;
    for (;;) {
        size = min(8192u, io->responseSize - used);
        if (!cx_http_diag_live(stop, started, timeout) || !g_http.read(request, io->response + used, size, NULL)
            || !cx_http_diag_wait(io, stop, started, timeout, WINHTTP_CALLBACK_STATUS_READ_COMPLETE)
            || io->received > size || io->received > cap - used) goto done;
        if (!io->received) break;
        used += io->received;
    }
    io->response[used] = 0;
    reply->status = status;
    reply->body = io->response;
    reply->length = used;
    io->response = NULL;
    ok = TRUE;
done:
    g_http.close(request);
    if (io) cx_http_diag_release(io);
    return ok;
}

static SRWLOCK cx_lan_lock = SRWLOCK_INIT;
static WCHAR cx_approved_lan[256];

/* Canonicalize a private LAN HTTP origin (lowercase scheme/host, omit default
   :80, strip trailing slashes and optional historical API suffix) so approval
   and lookup never diverge on http://192.168.1.8:8680/ vs http://192.168.1.8:8680. */
static BOOL cx_lan_http_origin(const WCHAR *base, WCHAR *out, DWORD cap) {
    const WCHAR *host, *p, *hostEnd;
    DWORD port = 0, used = 0, i;
    if (!base || !out || cap < 16) return FALSE;
    if (CompareStringOrdinal(base, 7, L"http://", 7, TRUE) != CSTR_EQUAL) return FALSE;
    if (cx_script_http_network(base) != CX_LAN) return FALSE;
    host = base + 7;
    if (*host == L'[') {
        for (p = host + 1; *p && *p != L']' && *p != L'/'; ++p) { }
        if (*p != L']') return FALSE;
        hostEnd = p + 1;
        p = hostEnd;
    } else {
        for (p = host; *p && *p != L':' && *p != L'/'; ++p) { }
        hostEnd = p;
    }
    if (*p == L':') {
        if (*++p < L'1' || *p > L'9') return FALSE;
        while (*p >= L'0' && *p <= L'9') {
            port = port * 10 + (DWORD)(*p++ - L'0');
            if (port > 65535) return FALSE;
        }
    }
    if (*p && *p != L'/') return FALSE;
    if (!cx_append_w(out, cap, &used, L"http://")) return FALSE;
    if ((DWORD)(hostEnd - host) >= cap - used) return FALSE;
    for (i = 0; i < (DWORD)(hostEnd - host); ++i) {
        WCHAR ch = host[i];
        out[used++] = (ch >= L'A' && ch <= L'Z') ? (WCHAR)(ch - L'A' + L'a') : ch;
    }
    out[used] = 0;
    if (port && port != 80) {
        WCHAR portBuf[12];
        wsprintfW(portBuf, L":%u", (UINT)port);
        if (!cx_append_w(out, cap, &used, portBuf)) return FALSE;
    }
    return TRUE;
}

void cx_adapter_approve_lan(const WCHAR *base) {
    WCHAR canonical[256];
    AcquireSRWLockExclusive(&cx_lan_lock);
    cx_approved_lan[0] = 0;
    if (cx_lan_http_origin(base, canonical, ARRAYSIZE(canonical)))
        lstrcpyW(cx_approved_lan, canonical);
    ReleaseSRWLockExclusive(&cx_lan_lock);
}

BOOL cx_adapter_private_http(const WCHAR *base) {
    CX_NETWORK network = cx_test_network(base);
    WCHAR canonical[256];
    BOOL approved;
    if (network == CX_PUBLIC || CompareStringOrdinal(base, 7, L"http://", 7, TRUE) != CSTR_EQUAL) return FALSE;
    if (network == CX_LOOPBACK) return TRUE;
    if (!cx_lan_http_origin(base, canonical, ARRAYSIZE(canonical))) return FALSE;
    AcquireSRWLockShared(&cx_lan_lock);
    approved = cx_approved_lan[0] && CompareStringOrdinal(cx_approved_lan, -1, canonical, -1, FALSE) == CSTR_EQUAL;
    ReleaseSRWLockShared(&cx_lan_lock);
    return approved;
}

BOOL cx_adapter_script_http_allowed(const WCHAR *base) {
    CX_NETWORK network;
    WCHAR canonical[256];
    BOOL approved;
    if (!base || CompareStringOrdinal(base, 7, L"http://", 7, TRUE) != CSTR_EQUAL) return FALSE;
    network = cx_script_http_network(base);
    if (network == CX_LOOPBACK) return TRUE;
    if (network != CX_LAN || !cx_lan_http_origin(base, canonical, ARRAYSIZE(canonical))) return FALSE;
    AcquireSRWLockShared(&cx_lan_lock);
    approved = cx_approved_lan[0] && CompareStringOrdinal(cx_approved_lan, -1, canonical, -1, FALSE) == CSTR_EQUAL;
    ReleaseSRWLockShared(&cx_lan_lock);
    return approved;
}

typedef enum { CX_HTTP_SERVICE, CX_HTTP_HTTPS_ONLY, CX_HTTP_DEVICE_AGREEMENT, CX_HTTP_ORDINARY, CX_HTTP_DIAGNOSTIC, CX_HTTP_SCRIPT_RECEIPT } CX_HTTP_POLICY;

static BOOL cx_exact(const WCHAR *left, const WCHAR *right) {
    return CompareStringOrdinal(left, -1, right, -1, FALSE) == CSTR_EQUAL;
}

/* The installation proof is only sent to the configured service. Match the
   literal authority against what WinHTTP actually parsed, including a port
   that WinHttpCrackUrl could otherwise narrow to WORD. Plain HTTP is limited
   to a literal loopback or private LAN address, IPv4 or IPv6, and the exact
   route supplied by the caller. */
static BOOL cx_ordinary_target(const WCHAR *base, const WCHAR *path, const URL_COMPONENTS *parts) {
    BOOL local = parts->nScheme == INTERNET_SCHEME_HTTP;
    DWORD start = local ? 7 : 8, n = cx_wlen(base), port = local ? 80 : 443;
    DWORD i = start + parts->dwHostNameLength, j, prefix;
    const WCHAR *object = parts->lpszUrlPath;
    if (i > n || CompareStringOrdinal(base, start, local ? L"http://" : L"https://", start, TRUE) != CSTR_EQUAL ||
        !cx_mem_equal(base + start, parts->lpszHostName, parts->dwHostNameLength * sizeof(WCHAR)) ||
        (local && !cx_adapter_private_http(base))) return FALSE;
    for (j = start; j < n; ++j) {
        WCHAR c = base[j];
        if (c <= 32 || c == 127 || c == L'?' || c == L'#' || c == L'@' || c == L'\\') return FALSE;
        if (c == L'%' && !(base[start] == L'[' && j < i)) return FALSE;
    }
    if (base[i] == L':') {
        if (local && base[i + 1] == L'0') return FALSE;
        port = 0;
        for (++i; i < n && base[i] != L'/'; ++i) {
            if (base[i] < L'0' || base[i] > L'9') return FALSE;
            port = port * 10 + (base[i] - L'0');
            if (port > 65535) return FALSE;
        }
    }
    if (!port || port != parts->nPort || (i < n && base[i] != L'/')) return FALSE;
    while (n > i && base[n - 1] == L'/') --n;
    if (local && n != i) return FALSE;
    for (j = i; j < n;) {
        DWORD segment = ++j;
        while (j < n && base[j] != L'/') ++j;
        if (j == segment || (j == segment + 1 && base[segment] == L'.') ||
            (j == segment + 2 && base[segment] == L'.' && base[segment+1] == L'.')) return FALSE;
    }
    prefix = cx_strip_api_prefix(base + i, n - i);
    return prefix < parts->dwUrlPathLength && cx_mem_equal(base + i, object, prefix * sizeof(WCHAR))
        && object[prefix] == L'/' && cx_exact(object + prefix + 1, path);
}

BOOL cx_ordinary_personal_token(const WCHAR *token) {
    DWORD i;
    if (!token || token[0] != L't' || token[1] != L'k' || token[2] != L'_' || !token[3]) return FALSE;
    for (i = 3; token[i]; ++i) {
        if (i >= CX_ADAPTER_TOKEN_CAP - 1 || token[i] <= 32 || token[i] > 126) return FALSE;
    }
    return TRUE;
}

static BOOL cx_ordinary_local_bearer(const WCHAR *auth) {
    static const WCHAR prefix[] = L"Bearer ";
    const DWORD n = ARRAYSIZE(prefix) - 1;
    return auth && cx_wlen(auth) > n && cx_mem_equal(auth, prefix, n * sizeof(WCHAR))
        && cx_ordinary_personal_token(auth + n);
}

static BOOL cx_http_url_internal(const WCHAR *base, const WCHAR *path, const WCHAR *method, const WCHAR *auth, const WCHAR *runIdentity, const char *json, DWORD timeout, DWORD bodyLimit, CX_ADAPTER_REPLY *reply, WCHAR *error, DWORD errorCap, BOOL scriptAddressProbe, CX_HTTP_POLICY policy, const WCHAR *agreementProof, const WCHAR *ordinaryDevice, HANDLE diagnosticStop) {
    WCHAR *buffers = NULL, *url, *host, *object, *extra, *headers, *authHeader; URL_COMPONENTS parts; HINTERNET session = NULL, conn = NULL, req = NULL; DWORD status = 0, statusSize = sizeof(status), used = 0, got, cap = 0, flags = 0, disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION; BYTE *body = NULL; BOOL ok = FALSE;
    DWORD started = GetTickCount();
    CX_HTTP_DEADLINE deadline; HANDLE watchdog = NULL;
    ZeroMemory(&deadline, sizeof(deadline));
    if (reply) { reply->status = 0; reply->body = NULL; reply->length = 0; }
    if (error && errorCap) error[0] = 0;
    if (!reply || !method || !cx_load_http()) { cx_error(error, errorCap, L"扩展服务地址或请求参数无效。"); return FALSE; }
    if (diagnosticStop && (!g_http.setCallback || !cx_http_diag_live(diagnosticStop, started, timeout))) return FALSE;
    buffers = (WCHAR *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (8192 + 512 + 8192 + 2048 + 4608 + 4300) * sizeof(WCHAR));
    if (!buffers) { cx_error(error, errorCap, L"内存不足。"); return FALSE; }
    url = buffers; host = url + 8192; object = host + 512; extra = object + 8192; headers = extra + 2048; authHeader = headers + 4608;
    if (scriptAddressProbe) {
        if (!cx_script_address_url(base, url, 8192)) { cx_error(error, errorCap, L"请填写脚本 URL 或系统生成的简短 PowerShell 指令。"); goto done; }
    } else if (!cx_build_url(base, path, url, 8192)) { cx_error(error, errorCap, L"扩展服务地址或请求参数无效。"); goto done; }
    ZeroMemory(&parts, sizeof(parts)); parts.dwStructSize = sizeof(parts); parts.dwSchemeLength = (DWORD)-1; parts.dwHostNameLength = (DWORD)-1; parts.dwUrlPathLength = (DWORD)-1; parts.lpszHostName = host; parts.dwHostNameLength = 512; parts.lpszUrlPath = object; parts.dwUrlPathLength = 8192; parts.lpszExtraInfo = extra; parts.dwExtraInfoLength = 2048;
    if (!g_http.crack(url, 0, 0, &parts) || !parts.dwHostNameLength || (!scriptAddressProbe && !parts.dwUrlPathLength) || parts.dwUserNameLength || parts.dwPasswordLength) { cx_error(error, errorCap, L"扩展服务地址解析失败。"); goto done; }
    if (scriptAddressProbe && !parts.dwUrlPathLength) { lstrcpyW(object, L"/"); parts.dwUrlPathLength = 1; }
    used = parts.dwUrlPathLength; if (parts.dwExtraInfoLength && !cx_append_w(object, 8192, &used, extra)) { cx_error(error, errorCap, L"扩展服务查询参数过长。"); goto done; }
    if (parts.nScheme == INTERNET_SCHEME_HTTPS) flags = WINHTTP_FLAG_SECURE; else if (parts.nScheme != INTERNET_SCHEME_HTTP) { cx_error(error, errorCap, L"只支持 HTTP 或 HTTPS 扩展服务。"); goto done; }
    if (scriptAddressProbe && parts.nScheme == INTERNET_SCHEME_HTTP
        && cx_script_host_network(host, parts.dwHostNameLength) == CX_PUBLIC) {
        cx_error(error, errorCap, L"请使用 HTTPS。"); goto done;
    }
    if (policy == CX_HTTP_HTTPS_ONLY && parts.nScheme != INTERNET_SCHEME_HTTPS) {
        cx_error(error, errorCap, L"请使用 HTTPS。"); goto done;
    }
    if (parts.nScheme == INTERNET_SCHEME_HTTP && !scriptAddressProbe) {
        /* Shared transport must never forward credentials to a public HTTP
           origin, even through a less specific wrapper. */
        if (policy == CX_HTTP_SERVICE || policy == CX_HTTP_SCRIPT_RECEIPT) {
            if (!cx_adapter_script_http_allowed(base)) { cx_error(error, errorCap, L"请使用 HTTPS。"); goto done; }
        } else {
            if (!cx_adapter_private_http(base)) { cx_error(error, errorCap, L"请使用 HTTPS。"); goto done; }
        }
        if (policy == CX_HTTP_ORDINARY && (runIdentity || diagnosticStop || !cx_ordinary_local_bearer(auth)
            || !cx_ordinary_target(base, path, &parts))) goto done;
        if (policy == CX_HTTP_DIAGNOSTIC && (runIdentity || !cx_ordinary_local_bearer(auth)
            || !cx_ordinary_target(base, path, &parts))) goto done;
        if (policy == CX_HTTP_SCRIPT_RECEIPT && (!runIdentity || !auth)) goto done;
    }
    if (policy == CX_HTTP_DEVICE_AGREEMENT && (auth || runIdentity || ordinaryDevice || diagnosticStop
        || !cx_ordinary_target(base, path, &parts))) goto done;
    session = g_http.open(L"超星学习助手/0.1.0", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS,
        diagnosticStop ? WINHTTP_FLAG_ASYNC : 0);
    conn = session ? g_http.connect(session, host, parts.nPort, 0) : NULL;
    req = conn ? g_http.openRequest(conn, method, object, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags) : NULL;
    if (!session || !conn || !req || !g_http.setTimeouts(req, (int)timeout, (int)timeout, (int)timeout, (int)timeout)
        || !g_http.setOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled))) { cx_error(error, errorCap, L"无法连接扩展服务。"); goto done; }
    if (!diagnosticStop) {
        deadline.done = CreateEventW(NULL, TRUE, FALSE, NULL); deadline.request = req;
        deadline.timeout = GetTickCount() - started;
        if (deadline.timeout >= timeout) goto done;
        deadline.timeout = timeout - deadline.timeout;
        if (deadline.done) watchdog = CreateThread(NULL, 0, cx_http_deadline_work, &deadline, 0, NULL);
        if (!watchdog) { cx_error(error, errorCap, L"无法启动请求超时监视。"); goto done; }
    }
    used = 0; if (auth && *auth) { if (!cx_append_w(authHeader, 4300, &used, L"Authorization: ") || !cx_append_w(authHeader, 4300, &used, auth) || !cx_append_w(authHeader, 4300, &used, L"\r\n")) { cx_error(error, errorCap, L"鉴权信息过长。"); goto done; } }
    used = 0; headers[0] = 0; if (!cx_append_w(headers, 4608, &used, L"Accept: application/json\r\n") || !cx_append_w(headers, 4608, &used, L"Content-Type: application/json; charset=utf-8\r\n") || (auth && *auth && !cx_append_w(headers, 4608, &used, authHeader))) { cx_error(error, errorCap, L"请求头过长。"); goto done; }
    if (runIdentity && *runIdentity && (!cx_append_w(headers, 4608, &used, L"X-Script-Identity: ") || !cx_append_w(headers, 4608, &used, runIdentity) || !cx_append_w(headers, 4608, &used, L"\r\n"))) { cx_error(error, errorCap, L"脚本身份请求头过长。"); goto done; }
    if (!scriptAddressProbe && !runIdentity && policy != CX_HTTP_SCRIPT_RECEIPT
        && !cx_append_w(headers, 4608, &used, L"X-Client-Mode: native_browser\r\n")) goto done;
    if (agreementProof && (!cx_append_w(headers, 4608, &used, L"X-Agreement-Device: ")
        || !cx_append_w(headers, 4608, &used, agreementProof) || !cx_append_w(headers, 4608, &used, L"\r\n"))) goto done;
    if (ordinaryDevice && (!cx_append_w(headers, 4608, &used, L"X-Device-Id: ")
        || !cx_append_w(headers, 4608, &used, ordinaryDevice) || !cx_append_w(headers, 4608, &used, L"\r\n"))) goto done;
    if (!g_http.addHeaders(req, headers, (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) { cx_error(error, errorCap, L"设置请求头失败。"); goto done; }
    if (diagnosticStop) {
        ok = cx_http_diag_exchange(req, json, bodyLimit, reply, diagnosticStop, started, timeout);
        req = NULL; /* async exchange owns request close, including on error */
        goto done;
    }
    if (!cx_http_remaining(req, started, timeout) || !g_http.send(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, (LPVOID)json, json ? cx_alen(json) : 0, json ? cx_alen(json) : 0, 0)
        || !cx_http_remaining(req, started, timeout) || !g_http.receive(req, NULL)) { cx_error(error, errorCap, L"扩展服务请求失败或超时。"); goto done; }
    if (!g_http.query(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &status, &statusSize, NULL)) { cx_error(error, errorCap, L"扩展服务返回状态未知。"); goto done; }
    if (scriptAddressProbe) {
        WCHAR marker[32] = {0}; DWORD markerSize = sizeof(marker);
        ok = status == 204 && g_http.query(req, WINHTTP_QUERY_CUSTOM, L"X-Tiku-Script-Address", marker, &markerSize, NULL)
            && !lstrcmpW(marker, L"available");
        if (!ok) cx_error(error, errorCap, L"此脚本地址当前不可用，或题库服务尚未支持地址检测。");
        goto done;
    }
    cap = bodyLimit ? bodyLimit : (8UL * 1024UL * 1024UL); body = (BYTE *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)cap + 1); if (!body) { cx_error(error, errorCap, L"内存不足。"); goto done; }
    used = 0;
    for (;;) { if (!cx_http_remaining(req, started, timeout) || !g_http.read(req, body + used, cap + 1 - used, &got)) { cx_error(error, errorCap, L"读取扩展服务响应失败或超时。"); goto done; } if (!got) break; used += got; if (used > cap) { cx_error(error, errorCap, L"扩展服务响应过大。"); goto done; } }
    body[used] = 0; reply->status = status; reply->body = (char *)body; reply->length = used; body = NULL; ok = TRUE;
    if (status < 200 || status >= 300) cx_error(error, errorCap, L"扩展服务拒绝请求。");
done:
    if (deadline.done) SetEvent(deadline.done);
    if (watchdog) { WaitForSingleObject(watchdog, INFINITE); CloseHandle(watchdog); }
    if (body) {
        if (policy != CX_HTTP_SERVICE) SecureZeroMemory(body, (SIZE_T)cap + 1);
        HeapFree(GetProcessHeap(), 0, body);
    }
    if (deadline.done) req = (HINTERNET)InterlockedExchangePointer((PVOID volatile *)&deadline.request, NULL);
    if (req) g_http.close(req);
    if (deadline.done) CloseHandle(deadline.done);
    if (conn) g_http.close(conn); if (session) g_http.close(session);
    if (buffers) { SecureZeroMemory(buffers, (8192 + 512 + 8192 + 2048 + 4608 + 4300) * sizeof(WCHAR)); HeapFree(GetProcessHeap(), 0, buffers); } return ok;
}
static BOOL cx_http_url(const WCHAR *base, const WCHAR *path, const WCHAR *method, const WCHAR *auth, const WCHAR *runIdentity, const char *json, DWORD timeout, DWORD bodyLimit, CX_ADAPTER_REPLY *reply, WCHAR *error, DWORD errorCap) {
    return cx_http_url_internal(base, path, method, auth, runIdentity, json, timeout, bodyLimit, reply, error, errorCap, FALSE, CX_HTTP_SERVICE, NULL, NULL, NULL);
}
BOOL cx_adapter_script_address_check(const WCHAR *address, WCHAR *error, DWORD errorCap) {
    CX_ADAPTER_REPLY unusedReply;
    return cx_http_url_internal(address, NULL, L"HEAD", NULL, NULL, NULL, 5000, 0, &unusedReply, error, errorCap, TRUE, CX_HTTP_SERVICE, NULL, NULL, NULL);
}
BOOL cx_adapter_request(const WCHAR *baseUrl, const WCHAR *method, const WCHAR *path, const WCHAR *authorization, const char *json, DWORD timeoutMs, DWORD bodyLimit, CX_ADAPTER_REPLY *reply, WCHAR *error, DWORD errorCap) { return cx_http_url(baseUrl, path, method, authorization, NULL, json, timeoutMs ? timeoutMs : 10000, bodyLimit, reply, error, errorCap); }
BOOL cx_adapter_request_identity(const WCHAR *baseUrl, const WCHAR *method, const WCHAR *path, const WCHAR *authorization, const WCHAR *identity, const char *json, DWORD timeoutMs, DWORD bodyLimit, CX_ADAPTER_REPLY *reply, WCHAR *error, DWORD errorCap) { return cx_http_url(baseUrl, path, method, authorization, identity, json, timeoutMs ? timeoutMs : 10000, bodyLimit, reply, error, errorCap); }
BOOL cx_adapter_agreement_base(const WCHAR *input, WCHAR *out, DWORD cap) {
    URL_COMPONENTS parts; WCHAR port[12]; DWORD n, i, used = 0;
    if (!input || !out || !cx_load_http()) return FALSE;
    n = cx_wlen(input);
    if (n < 9 || n >= 4096 || CompareStringOrdinal(input, 8, L"https://", 8, TRUE) != CSTR_EQUAL) return FALSE;
    for (i = 8; i < n; ++i) if (input[i] < 33 || input[i] == L'?' || input[i] == L'#'
        || input[i] == L'@' || input[i] == L'\\') return FALSE;
    ZeroMemory(&parts, sizeof(parts)); parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUserNameLength = parts.dwPasswordLength = parts.dwUrlPathLength
        = parts.dwExtraInfoLength = (DWORD)-1;
    if (!g_http.crack(input, n, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS || !parts.dwHostNameLength
        || parts.dwUserNameLength || parts.dwPasswordLength || parts.dwExtraInfoLength || !parts.nPort
        || parts.dwHostNameLength + 9 >= cap) return FALSE;
    out[0] = 0;
    if (!cx_append_w(out, cap, &used, L"https://")) return FALSE;
    for (i = 0; i < parts.dwHostNameLength; ++i) {
        WCHAR ch = parts.lpszHostName[i];
        out[used++] = ch >= L'A' && ch <= L'Z' ? ch + (L'a' - L'A') : ch;
    }
    out[used] = 0;
    if (parts.nPort != 443) {
        wsprintfW(port, L":%u", (UINT)parts.nPort);
        if (!cx_append_w(out, cap, &used, port)) return FALSE;
    }
    n = parts.dwUrlPathLength;
    while (n && parts.lpszUrlPath[n - 1] == L'/') --n;
    n = cx_strip_api_prefix(parts.lpszUrlPath, n);
    if (n >= cap - used) return FALSE;
    if (n) CopyMemory(out + used, parts.lpszUrlPath, n * sizeof(WCHAR));
    out[used + n] = 0; return TRUE;
}
static BOOL cx_agreement_proof_valid(const WCHAR *proof) {
    DWORD i;
    if (cx_wlen(proof) != 47 || proof[0] != L'a' || proof[1] != L'g' || proof[2] != L'd' || proof[3] != L'_') return FALSE;
    for (i = 4; proof[i]; ++i) if (!((proof[i] >= L'a' && proof[i] <= L'z') || (proof[i] >= L'A' && proof[i] <= L'Z')
        || (proof[i] >= L'0' && proof[i] <= L'9') || proof[i] == L'_' || proof[i] == L'-')) return FALSE;
    return TRUE;
}
static BOOL cx_device_agreement_route(const WCHAR *method, const WCHAR *path, const char *json) {
    static const WCHAR pinned[] = L"api/agreements/current?version=";
    DWORD i, prefix = ARRAYSIZE(pinned) - 1, n;
    if (cx_exact(path, L"api/agreements/decisions"))
        return (cx_exact(method, L"GET") && !json) || (cx_exact(method, L"POST") && json && json[0]);
    if (!cx_exact(method, L"GET") || json) return FALSE;
    if (cx_exact(path, L"api/agreements/status")) return TRUE;
    n = cx_wlen(path);
    if (n <= prefix || n - prefix > 48 || !cx_mem_equal(path, pinned, prefix * sizeof(WCHAR))) return FALSE;
    for (i = prefix; path[i]; ++i) {
        WCHAR c = path[i];
        if (!((c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9')
            || (i > prefix && (c == L'.' || c == L'-' || c == L'_')))) return FALSE;
    }
    return TRUE;
}
static BOOL cx_adapter_agreement_request_internal(const WCHAR *base, const WCHAR *method, const WCHAR *path,
    const WCHAR *authorization, const WCHAR *proof, const char *json, DWORD limit, CX_ADAPTER_REPLY *reply, HANDLE stop) {
    DWORD i;
    if (reply) ZeroMemory(reply, sizeof(*reply));
    if (!base || !method || !path || !limit || limit > 2UL * 1024UL * 1024UL
        || cx_wlen(base) < 9 || CompareStringOrdinal(base, 8, L"https://", 8, TRUE) != CSTR_EQUAL) return FALSE;
    if (!authorization || !proof) return FALSE;
    if (!authorization[0] || !cx_agreement_proof_valid(proof)) return FALSE;
    /* The cancellable lane neither enrolls nor changes agreement or D04
       admission. Only read-only validation and the existing sends enter it. */
    if (stop && (cx_alen(json) > 65536 || !(
        (!lstrcmpW(method, L"GET") && !json && (
            !lstrcmpW(path, L"api/agreements/decisions") || !lstrcmpW(path, L"api/agreements/status") ||
            !lstrcmpW(path, L"api/agreements/current?version=v1.1") ||
            !lstrcmpW(path, L"api/extension-logs/receipt-policy?mode=native_browser"))) ||
        (!lstrcmpW(method, L"POST") && json && json[0] && !lstrcmpW(path, L"api/extension-logs/batches")) ||
        (lstrcmpW(path, CX_D04_ADMISSION_PATH) && cx_d04_transport_allowed(base, method, path, json))))) return FALSE;
    for (i = 8; base[i]; ++i) if (base[i] < 33 || base[i] == L'?' || base[i] == L'#'
        || base[i] == L'@' || base[i] == L'\\') return FALSE;
    if (!cx_device_agreement_route(method, path, json)
        && !cx_d04_transport_allowed(base, method, path, json)
        && !(cx_exact(method, L"POST") && json && (cx_exact(path, L"api/agreements/consents")
            || cx_exact(path, L"api/extension-logs/batches")))
        && !(cx_exact(method, L"GET") && !json && cx_exact(path, L"api/extension-logs/receipt-policy?mode=native_browser")))
        return FALSE;
    for (i = 0; authorization[i]; ++i) if (authorization[i] < 32 || authorization[i] > 126) return FALSE;
    return cx_http_url_internal(base, path, method, authorization, NULL, json, 8500, limit, reply, NULL, 0,
        FALSE, CX_HTTP_HTTPS_ONLY, proof, NULL, stop);
}
/* This list excludes D04 and every script endpoint. The normal agreement
   API may only update consent on its own, non-background path. */
static BOOL cx_local_receipt_request(const WCHAR *base, const WCHAR *method, const WCHAR *path,
    const WCHAR *authorization, const WCHAR *proof, const char *json, DWORD limit, CX_ADAPTER_REPLY *reply, HANDLE stop) {
    if (reply) ZeroMemory(reply, sizeof(*reply));
    if (!method || !path || !reply || !limit || limit > 2UL * 1024UL * 1024UL
        || !cx_agreement_proof_valid(proof) || cx_alen(json) > 65536) return FALSE;
    if (!(cx_exact(method, L"GET") && !json && (cx_device_agreement_route(method,path,NULL)
            || cx_exact(path,L"api/extension-logs/receipt-policy?mode=native_browser")))
        && !(cx_exact(method,L"POST") && json && json[0] && cx_exact(path,L"api/extension-logs/batches"))) return FALSE;
    return cx_http_url_internal(base, path, method, authorization, NULL, json, 8500, limit, reply, NULL, 0,
        FALSE, CX_HTTP_DIAGNOSTIC, proof, NULL, stop);
}

BOOL cx_adapter_agreement_request(const WCHAR *base, const WCHAR *method, const WCHAR *path,
    const WCHAR *authorization, const WCHAR *proof, const char *json, DWORD limit, CX_ADAPTER_REPLY *reply) {
    /* Only this entry point may use the installation proof on its own.
       NULL stop is also valid for synchronous diagnostics, so it cannot
       distinguish those requests from an ordinary user's agreement action. */
    if (!authorization) {
        if (reply) ZeroMemory(reply, sizeof(*reply));
        if (!base || !method || !path || !reply || !limit || limit > 2UL * 1024UL * 1024UL
            || cx_wlen(base) >= 4096 || cx_alen(json) > 65536) return FALSE;
        if (cx_exact(path, L"api/agreements/devices")) {
            if (!cx_exact(method, L"POST") || proof || json) return FALSE;
        } else if (!cx_agreement_proof_valid(proof) || !cx_device_agreement_route(method, path, json)) return FALSE;
        return cx_http_url_internal(base, path, method, NULL, NULL, json, 8500, limit, reply, NULL, 0,
            FALSE, CX_HTTP_DEVICE_AGREEMENT, proof, NULL, NULL);
    }
    /* An HTTP personal token can accompany the proof only on the fixed
       ordinary agreement routes. Diagnostic writes have a separate allowlist. */
    if (base && cx_wlen(base) >= 7 && CompareStringOrdinal(base, 7, L"http://", 7, TRUE) == CSTR_EQUAL) {
        if (reply) ZeroMemory(reply, sizeof(*reply));
        if (!method || !path || !reply || !limit || limit > 2UL * 1024UL * 1024UL
            || cx_wlen(base) >= 4096 || cx_alen(json) > 65536 || !cx_agreement_proof_valid(proof)
            || !cx_device_agreement_route(method, path, json)) return FALSE;
        return cx_http_url_internal(base, path, method, authorization, NULL, json, 8500, limit, reply, NULL, 0,
            FALSE, CX_HTTP_ORDINARY, proof, NULL, NULL);
    }
    return cx_adapter_agreement_request_internal(base, method, path, authorization, proof, json, limit, reply, NULL);
}
BOOL cx_adapter_diagnostic_agreement_request(const WCHAR *base, const WCHAR *method, const WCHAR *path,
    const WCHAR *authorization, const WCHAR *proof, const char *json, DWORD limit, CX_ADAPTER_REPLY *reply, HANDLE stop) {
    if (cx_adapter_private_http(base))
        return cx_local_receipt_request(base,method,path,authorization,proof,json,limit,reply,stop);
    return cx_adapter_agreement_request_internal(base, method, path, authorization, proof, json, limit, reply, stop);
}
/* The native authorization check is read-only: never use admission POST as a probe. */
static BOOL cx_device_headers(const WCHAR *base, const WCHAR *authorization, const WCHAR *device) {
    DWORD i;
    if (!base || !authorization || !device || cx_wlen(device) != 36) return FALSE;
    for (i = 0; device[i]; ++i) {
        WCHAR c = device[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) { if (c != L'-') return FALSE; }
        else if (!((c >= L'a' && c <= L'f') || (c >= L'0' && c <= L'9'))) return FALSE;
    }
    for (i = 0; authorization[i]; ++i) if (authorization[i] < 32 || authorization[i] > 126) return FALSE;
    return TRUE;
}

/* Link the current installation proof to the specific business device on
   the signed-in check only. The proof never goes to page content. */
BOOL cx_adapter_client_decision(const WCHAR *base, const WCHAR *authorization, const WCHAR *proof,
    const WCHAR *device, CX_ADAPTER_REPLY *reply, HANDLE stop) {
    if (reply) ZeroMemory(reply, sizeof(*reply));
    if (!reply || !cx_device_headers(base, authorization, device) || !cx_agreement_proof_valid(proof)) return FALSE;
    return cx_http_url_internal(base, L"api/agreements/decisions", L"GET", authorization, NULL,
        NULL, 8500, 16384, reply, NULL, 0, FALSE, stop ? CX_HTTP_DIAGNOSTIC : CX_HTTP_ORDINARY, proof, device, stop);
}

static BOOL cx_device_probe(const WCHAR *base, const WCHAR *authorization, const WCHAR *device,
    BOOL quota, CX_ADAPTER_REPLY *reply, HANDLE stop, CX_HTTP_POLICY policy) {
    if (reply) ZeroMemory(reply, sizeof(*reply));
    if (!cx_device_headers(base, authorization, device)) return FALSE;
    return cx_http_url_internal(base, quota ? L"api/user/device-quota" : L"api/search/health", L"GET",
        authorization, NULL, NULL, 2500, 131072, reply, NULL, 0, FALSE, policy, NULL, device, stop);
}
BOOL cx_adapter_diagnostic_device_probe(const WCHAR *base, const WCHAR *authorization, const WCHAR *device,
    BOOL quota, CX_ADAPTER_REPLY *reply, HANDLE stop) {
    return cx_device_probe(base, authorization, device, quota, reply, stop,
        cx_adapter_private_http(base) ? CX_HTTP_DIAGNOSTIC : CX_HTTP_HTTPS_ONLY);
}
BOOL cx_adapter_practice_question(const WCHAR *base, const WCHAR *token, const WCHAR *device,
    const char *question, CX_ADAPTER_REPLY *reply) {
    WCHAR auth[CX_ADAPTER_TOKEN_CAP+8];
    BOOL ok;
    if (!reply) return FALSE;
    ZeroMemory(reply,sizeof(*reply));
    if (cx_test_network(base)==CX_PUBLIC || !cx_ordinary_personal_token(token) || !question ||
        !question[0] || cx_alen(question)>2048) return FALSE;
    lstrcpyW(auth,L"Bearer "); lstrcatW(auth,token);
    ok = cx_device_headers(base,auth,device) &&
        cx_http_url_internal(base,L"api/search?use=local",L"POST",auth,NULL,question,12000,131072,reply,NULL,0,
            FALSE,CX_HTTP_ORDINARY,NULL,device,NULL);
    SecureZeroMemory(auth,sizeof(auth));
    return ok;
}
BOOL cx_adapter_ordinary_device_probe(const WCHAR *base, const WCHAR *authorization, const WCHAR *device,
    BOOL quota, CX_ADAPTER_REPLY *reply) {
    return cx_device_probe(base, authorization, device, quota, reply, NULL, CX_HTTP_ORDINARY);
}
void cx_adapter_reply_free(CX_ADAPTER_REPLY *reply) { if (reply && reply->body) HeapFree(GetProcessHeap(), 0, reply->body); if (reply) { reply->body = NULL; reply->length = 0; reply->status = 0; } }

static BOOL cx_ascii_equal(const WCHAR *left, const WCHAR *right) {
    DWORD i, n = cx_wlen(left); if (!left || !right || n != cx_wlen(right)) return FALSE;
    for (i = 0; i < n; i++) { WCHAR a = left[i], b = right[i]; if (a >= L'A' && a <= L'Z') a += L'a' - L'A'; if (b >= L'A' && b <= L'Z') b += L'a' - L'A'; if (a != b) return FALSE; } return TRUE;
}
static BOOL cx_sha256(const BYTE *data, DWORD length, BYTE digest[32]) {
    BCRYPT_ALG_HANDLE algorithm = NULL; BCRYPT_HASH_HANDLE hash = NULL; PUCHAR object = NULL; ULONG objectLength = 0, digestLength = 0, result = 0; BOOL ok = FALSE;
    if (!data || !digest || !cx_load_hash()) return FALSE;
    if (g_bcryptOpen(&algorithm, BCRYPT_SHA256_ALGORITHM, NULL, 0) < 0
        || g_bcryptProperty(algorithm, BCRYPT_OBJECT_LENGTH, (PUCHAR)&objectLength, sizeof(objectLength), &result, 0) < 0
        || g_bcryptProperty(algorithm, BCRYPT_HASH_LENGTH, (PUCHAR)&digestLength, sizeof(digestLength), &result, 0) < 0
        || digestLength != 32 || !objectLength) goto done;
    object = (PUCHAR)HeapAlloc(GetProcessHeap(), 0, objectLength);
    if (!object || g_bcryptCreate(algorithm, &hash, object, objectLength, NULL, 0, 0) < 0
        || g_bcryptData(hash, (PUCHAR)data, length, 0) < 0
        || g_bcryptFinish(hash, digest, 32, 0) < 0) goto done;
    ok = TRUE;
done: if (hash) g_bcryptDestroy(hash); if (object) HeapFree(GetProcessHeap(), 0, object); if (algorithm) g_bcryptClose(algorithm, 0); return ok;
}
static BOOL cx_hex_digest(const BYTE digest[32], char out[65]) {
    static const char hex[] = "0123456789abcdef"; DWORD i; if (!digest || !out) return FALSE;
    for (i = 0; i < 32; i++) { out[i * 2] = hex[digest[i] >> 4]; out[i * 2 + 1] = hex[digest[i] & 15]; } out[64] = 0; return TRUE;
}
BOOL cx_adapter_agreement_sha256(const BYTE *data, DWORD length, char out[65]) {
    BYTE digest[32];
    BOOL ok = cx_sha256(data, length, digest) && cx_hex_digest(digest, out);
    SecureZeroMemory(digest, sizeof(digest)); return ok;
}
static BOOL cx_hex_equal(const char *left, const char *right) {
    DWORD i; if (!left || !right || cx_alen(left) != 64 || cx_alen(right) != 64) return FALSE;
    for (i = 0; i < 64; i++) { char a = left[i], b = right[i]; if (a >= 'A' && a <= 'F') a += 'a' - 'A'; if (a != b) return FALSE; } return TRUE;
}
static BOOL cx_extension_version(const WCHAR *value) {
    DWORD i = 0, parts = 0, digits, number;
    if (!value || !*value) return FALSE;
    for (;;) {
        digits = 0; number = 0;
        while (value[i] >= L'0' && value[i] <= L'9') {
            number = number * 10 + (DWORD)(value[i++] - L'0');
            if (++digits > 5 || number > 65535) return FALSE;
        }
        if (!digits || ++parts > 4) return FALSE;
        if (!value[i]) return TRUE;
        if (value[i++] != L'.') return FALSE;
    }
}
#define CX_EXTENSION_CACHE_MAGIC 0x43584543UL
#define CX_EXTENSION_CACHE_FORMAT 2UL
typedef struct CX_EXTENSION_CACHE_HEADER {
    DWORD magic;
    DWORD format;
    DWORD headerSize;
    DWORD packageSize;
    BYTE serviceIdentity[32];
    WCHAR source[8];
    WCHAR extensionVersion[128];
    char extensionId[65];
    char sha256[65];
} CX_EXTENSION_CACHE_HEADER;

static BOOL cx_cache_mkdirs(const WCHAR *directory) {
    WCHAR *path; DWORD length, i; DWORD attributes;
    if (!directory || !*directory) return FALSE;
    length = cx_wlen(directory);
    path = (WCHAR *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)(length + 2) * sizeof(WCHAR));
    if (!path) return FALSE;
    CopyMemory(path, directory, (SIZE_T)(length + 1) * sizeof(WCHAR));
    for (i = 0; i < length; i++) {
        if (path[i] != L'\\' && path[i] != L'/') continue;
        if (i == 0 || (i == 2 && path[1] == L':')) continue;
        path[i] = 0;
        if (*path) {
            attributes = GetFileAttributesW(path);
            if (attributes == INVALID_FILE_ATTRIBUTES && !CreateDirectoryW(path, NULL)
                && GetLastError() != ERROR_ALREADY_EXISTS) { HeapFree(GetProcessHeap(), 0, path); return FALSE; }
            if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY)) { HeapFree(GetProcessHeap(), 0, path); return FALSE; }
        }
        path[i] = L'\\';
    }
    attributes = GetFileAttributesW(path);
    if (attributes == INVALID_FILE_ATTRIBUTES && !CreateDirectoryW(path, NULL)
        && GetLastError() != ERROR_ALREADY_EXISTS) { HeapFree(GetProcessHeap(), 0, path); return FALSE; }
    if (attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY)) { HeapFree(GetProcessHeap(), 0, path); return FALSE; }
    HeapFree(GetProcessHeap(), 0, path); return TRUE;
}

static BOOL cx_cache_paths(const WCHAR *cacheDir, const WCHAR *source, WCHAR **path, WCHAR **temp) {
    const WCHAR *name; DWORD directoryLength, needed; WCHAR *result; WCHAR suffix[48];
    if (path) *path = NULL; if (temp) *temp = NULL;
    if (!cacheDir || !*cacheDir || !source || !path || !temp) return FALSE;
    name = cx_ascii_equal(source, L"edge") ? L"edge.crxcache" : L"chrome.crxcache";
    directoryLength = cx_wlen(cacheDir); needed = directoryLength + 1 + cx_wlen(name) + 48;
    result = (WCHAR *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)needed * sizeof(WCHAR) * 2);
    if (!result) return FALSE;
    lstrcpyW(result, cacheDir); if (directoryLength && result[directoryLength - 1] != L'\\') lstrcatW(result, L"\\"); lstrcatW(result, name);
    *path = result;
    *temp = result + needed;
    wsprintfW(suffix, L".tmp.%08lx.%08lx", GetCurrentProcessId(), GetTickCount());
    lstrcpyW(*temp, result); lstrcatW(*temp, suffix);
    return TRUE;
}

static BOOL cx_wide_terminated(const WCHAR *value, DWORD capacity) {
    DWORD i; if (!value || !capacity) return FALSE;
    for (i = 0; i < capacity; i++) if (!value[i]) return TRUE;
    return FALSE;
}
static DWORD cx_bounded_alen(const char *value, DWORD capacity) {
    DWORD i; if (!value) return capacity;
    for (i = 0; i < capacity; i++) if (!value[i]) return i;
    return capacity;
}
static BOOL cx_identity_append_folded(WCHAR *out, DWORD cap, DWORD *used, const WCHAR *text, DWORD length) {
    DWORD i;
    if (!out || !used || !text || length >= cap - *used) return FALSE;
    for (i = 0; i < length; i++) {
        WCHAR c = text[i];
        if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
        out[(*used)++] = c;
    }
    out[*used] = 0;
    return TRUE;
}
static BOOL cx_extension_service_identity(const WCHAR *baseUrl, BYTE identity[32]) {
    enum { SCHEME_CAP = 32, HOST_CAP = 512, PATH_CAP = 8192, EXTRA_CAP = 1024, CREDENTIAL_CAP = 512 };
    WCHAR *partsBuffer = NULL, *scheme, *host, *path, *extra, *username, *password;
    WCHAR *canonical = NULL, portText[24]; URL_COMPONENTS parts; char *utf8 = NULL;
    DWORD urlLength, pathLength, canonicalCap, used = 0, utf8Length = 0, i; BOOL ok = FALSE;
    if (!baseUrl || !*baseUrl || !identity || !cx_load_http()) return FALSE;
    urlLength = cx_wlen(baseUrl);
    if (!urlLength || urlLength >= PATH_CAP) return FALSE;
    partsBuffer = (WCHAR *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
        (SCHEME_CAP + HOST_CAP + PATH_CAP + EXTRA_CAP + CREDENTIAL_CAP * 2) * sizeof(WCHAR));
    if (!partsBuffer) return FALSE;
    scheme = partsBuffer;
    host = scheme + SCHEME_CAP;
    path = host + HOST_CAP;
    extra = path + PATH_CAP;
    username = extra + EXTRA_CAP;
    password = username + CREDENTIAL_CAP;
    ZeroMemory(&parts, sizeof(parts));
    parts.dwStructSize = sizeof(parts);
    parts.lpszScheme = scheme; parts.dwSchemeLength = SCHEME_CAP;
    parts.lpszHostName = host; parts.dwHostNameLength = HOST_CAP;
    parts.lpszUrlPath = path; parts.dwUrlPathLength = PATH_CAP;
    parts.lpszExtraInfo = extra; parts.dwExtraInfoLength = EXTRA_CAP;
    parts.lpszUserName = username; parts.dwUserNameLength = CREDENTIAL_CAP;
    parts.lpszPassword = password; parts.dwPasswordLength = CREDENTIAL_CAP;
    if (!g_http.crack(baseUrl, 0, 0, &parts)
        || parts.dwSchemeLength >= SCHEME_CAP || parts.dwHostNameLength >= HOST_CAP
        || parts.dwUrlPathLength >= PATH_CAP || parts.dwExtraInfoLength >= EXTRA_CAP
        || parts.dwUserNameLength || parts.dwPasswordLength
        || (parts.nScheme != INTERNET_SCHEME_HTTP && parts.nScheme != INTERNET_SCHEME_HTTPS)) goto done;
    scheme[parts.dwSchemeLength] = 0; host[parts.dwHostNameLength] = 0;
    path[parts.dwUrlPathLength] = 0; extra[parts.dwExtraInfoLength] = 0;
    if (!parts.dwHostNameLength || parts.dwExtraInfoLength) goto done;
    pathLength = parts.dwUrlPathLength;
    while (pathLength && path[pathLength - 1] == L'/') pathLength--;
    pathLength = cx_strip_api_prefix(path, pathLength);
    /* 原「剥 /adapter-service 后缀」逻辑已抽成 cx_strip_api_prefix（见上方定义）。 */
    if (pathLength == 1 && path[0] == L'/') pathLength = 0;
    canonicalCap = parts.dwSchemeLength + parts.dwHostNameLength + pathLength + 64;
    canonical = (WCHAR *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)canonicalCap * sizeof(WCHAR));
    if (!canonical) goto done;
    if (!cx_append_w(canonical, canonicalCap, &used, parts.nScheme == INTERNET_SCHEME_HTTPS ? L"https://" : L"http://")
        || !cx_identity_append_folded(canonical, canonicalCap, &used, host, parts.dwHostNameLength)) goto done;
    if ((parts.nScheme == INTERNET_SCHEME_HTTPS && parts.nPort != INTERNET_DEFAULT_HTTPS_PORT)
        || (parts.nScheme == INTERNET_SCHEME_HTTP && parts.nPort != INTERNET_DEFAULT_HTTP_PORT)) {
        wsprintfW(portText, L":%u", (unsigned)parts.nPort);
        if (!cx_append_w(canonical, canonicalCap, &used, portText)) goto done;
    }
    for (i = 0; i < pathLength; i++) {
        if (used + 1 >= canonicalCap) goto done;
        canonical[used++] = path[i];
    }
    canonical[used] = 0;
    if (!cx_wide_utf8(canonical, &utf8, &utf8Length) || !cx_sha256((BYTE *)utf8, utf8Length, identity)) goto done;
    ok = TRUE;
done:
    if (utf8) { SecureZeroMemory(utf8, (SIZE_T)utf8Length + 1); HeapFree(GetProcessHeap(), 0, utf8); }
    if (canonical) HeapFree(GetProcessHeap(), 0, canonical);
    if (partsBuffer) HeapFree(GetProcessHeap(), 0, partsBuffer);
    return ok;
}
static BOOL cx_cache_header_valid(const CX_EXTENSION_CACHE_HEADER *header, const WCHAR *source,
    const BYTE serviceIdentity[32], DWORD fileSize) {
    DWORD i;
    if (!header || header->magic != CX_EXTENSION_CACHE_MAGIC || header->format != CX_EXTENSION_CACHE_FORMAT
        || header->headerSize != sizeof(*header) || header->packageSize == 0 || header->packageSize > 64UL * 1024UL * 1024UL
        || fileSize != sizeof(*header) + header->packageSize || !serviceIdentity
        || !cx_mem_equal(header->serviceIdentity, serviceIdentity, sizeof(header->serviceIdentity))
        || !cx_wide_terminated(header->source, sizeof(header->source) / sizeof(header->source[0]))
        || !cx_wide_terminated(header->extensionVersion, sizeof(header->extensionVersion) / sizeof(header->extensionVersion[0]))
        || !cx_ascii_equal(header->source, source) || !cx_extension_version(header->extensionVersion)
        || cx_bounded_alen(header->extensionId, sizeof(header->extensionId)) != 32
        || cx_bounded_alen(header->sha256, sizeof(header->sha256)) != 64) return FALSE;
    for (i = 0; i < 32; i++) if (header->extensionId[i] < 'a' || header->extensionId[i] > 'p') return FALSE;
    for (i = 0; i < 64; i++) {
        char c = header->sha256[i];
        if (c >= 'A' && c <= 'F') c += 'a' - 'A';
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return FALSE;
    }
    return TRUE;
}

static BOOL cx_extension_cache_read(const WCHAR *cacheDir, const WCHAR *source,
    const BYTE serviceIdentity[32], BYTE **data, DWORD *size, WCHAR *version, DWORD versionCap) {
    WCHAR *path = NULL, *temp = NULL; HANDLE file = INVALID_HANDLE_VALUE; LARGE_INTEGER length; CX_EXTENSION_CACHE_HEADER header; BYTE *package = NULL; DWORD read = 0; BYTE digest[32]; char actualHash[65]; BOOL ok = FALSE;
    (void)temp;
    if (!data || !size || !cx_cache_paths(cacheDir, source, &path, &temp)) return FALSE;
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE || !GetFileSizeEx(file, &length) || length.HighPart != 0 || length.LowPart <= sizeof(header)) goto done;
    if (SetFilePointer(file, 0, NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER
        || !ReadFile(file, &header, sizeof(header), &read, NULL) || read != sizeof(header)
        || !cx_cache_header_valid(&header, source, serviceIdentity, length.LowPart)) goto done;
    package = (BYTE *)HeapAlloc(GetProcessHeap(), 0, header.packageSize);
    if (!package || !ReadFile(file, package, header.packageSize, &read, NULL) || read != header.packageSize
        || !cx_sha256(package, header.packageSize, digest) || !cx_hex_digest(digest, actualHash) || !cx_hex_equal(actualHash, header.sha256)) goto done;
    *data = package; *size = header.packageSize; package = NULL; if (version && versionCap) lstrcpynW(version, header.extensionVersion, (int)versionCap); ok = TRUE;
done: if (file != INVALID_HANDLE_VALUE) CloseHandle(file); if (package) HeapFree(GetProcessHeap(), 0, package); if (path) HeapFree(GetProcessHeap(), 0, path); return ok;
}

static void cx_extension_cache_write(const WCHAR *cacheDir, const WCHAR *source, const BYTE *data,
    DWORD size, const WCHAR *version, const char *extensionId, const char *sha256,
    const BYTE serviceIdentity[32]) {
    WCHAR *path = NULL, *temp = NULL; HANDLE file = INVALID_HANDLE_VALUE; CX_EXTENSION_CACHE_HEADER header; DWORD written = 0; BOOL ok = FALSE;
    if (!cacheDir || !*cacheDir || !data || !size || !version || !extensionId || !sha256 || !serviceIdentity || !cx_cache_paths(cacheDir, source, &path, &temp)) return;
    if (!cx_cache_mkdirs(cacheDir)) goto done;
    ZeroMemory(&header, sizeof(header)); header.magic = CX_EXTENSION_CACHE_MAGIC; header.format = CX_EXTENSION_CACHE_FORMAT; header.headerSize = sizeof(header); header.packageSize = size;
    CopyMemory(header.serviceIdentity, serviceIdentity, sizeof(header.serviceIdentity));
    lstrcpynW(header.source, cx_ascii_equal(source, L"edge") ? L"edge" : L"chrome", sizeof(header.source) / sizeof(header.source[0]));
    lstrcpynW(header.extensionVersion, version, sizeof(header.extensionVersion) / sizeof(header.extensionVersion[0]));
    lstrcpynA(header.extensionId, extensionId, sizeof(header.extensionId)); lstrcpynA(header.sha256, sha256, sizeof(header.sha256));
    file = CreateFileW(temp, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_WRITE_THROUGH, NULL);
    if (file == INVALID_HANDLE_VALUE || !WriteFile(file, &header, sizeof(header), &written, NULL) || written != sizeof(header)
        || !WriteFile(file, data, size, &written, NULL) || written != size || !FlushFileBuffers(file)) goto done;
    CloseHandle(file); file = INVALID_HANDLE_VALUE;
    ok = MoveFileExW(temp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok && GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES)
        ok = ReplaceFileW(path, temp, NULL, REPLACEFILE_WRITE_THROUGH, NULL, NULL);
done: if (file != INVALID_HANDLE_VALUE) CloseHandle(file); if (!ok && temp) DeleteFileW(temp); if (path) HeapFree(GetProcessHeap(), 0, path);
}

static BOOL cx_adapter_extension_fetch_online(const WCHAR *baseUrl, const WCHAR *source, BYTE **data, DWORD *size,
    WCHAR *version, DWORD versionCap, char *extensionIdOut, DWORD extensionIdCap,
    const WCHAR *expectedID, CX_EXTENSION_TEST *test, WCHAR *error, DWORD errorCap) {
    WCHAR *wide = NULL, *latestPath, *downloadPath, *expectedPath, *advertisedVersion, *advertisedSource;
    const WCHAR *canonicalSource, *prefix;
    char advertisedHash[80], downloadUrl[2048], extensionId[128], actualHash[65];
    CX_ADAPTER_REPLY latest = {0}, package = {0};
    JT *tokens = NULL; int count, v, sizeToken, capability;
    DWORD advertisedSize, i; BYTE digest[32]; BOOL ok = FALSE;
    if (data) *data = NULL;
    if (size) *size = 0;
    if (version && versionCap) version[0] = 0;
    if (!data || !size || !baseUrl || !source || (!cx_ascii_equal(source, L"edge") && !cx_ascii_equal(source, L"chrome"))) {
        cx_error(error, errorCap, L"扩展来源必须是 edge 或 chrome。"); return FALSE;
    }
    if (test && cx_test_network(baseUrl) == CX_PUBLIC) return FALSE;
    wide = (WCHAR *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (256 + 2048 + 256 + 128 + 16) * sizeof(WCHAR));
    if (!wide) { cx_error(error, errorCap, L"内存不足。"); return FALSE; }
    latestPath = wide; downloadPath = latestPath + 256; expectedPath = downloadPath + 2048;
    advertisedVersion = expectedPath + 256; advertisedSource = advertisedVersion + 128;
    canonicalSource = test ? L"test" : cx_ascii_equal(source, L"edge") ? L"edge" : L"chrome";
    prefix = test ? L"/api/extension-test" : cx_ascii_equal(source, L"edge") ? L"/api/extensions/edge" : L"/api/extensions/chrome";
    wsprintfW(latestPath, L"%s/latest", prefix);
    if (!cx_adapter_request(baseUrl, L"GET", latestPath, NULL, NULL, 15000, 65536, &latest, error, errorCap)) goto done;
    /* Only an absent/disabled test channel selects the normal store path.
       An invalid advertised package can never become an ordinary cache hit. */
    if (test && (latest.status == 404 || latest.status == 403)) {
        if (error && errorCap) error[0] = 0;
        ok = TRUE; goto done;
    }
    if (latest.status != 200) {
        cx_error(error, errorCap, latest.status == 503 ? L"服务端尚无已验证扩展，请在管理后台检查扩展更新。"
            : latest.status == 404 ? L"题库服务尚未配置扩展更新，请联系管理员。"
            : L"扩展服务暂时不可用，请稍后重试。");
        goto done;
    }
    tokens = (JT *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 4096 * sizeof(JT)); if (!tokens) { cx_error(error, errorCap, L"扩展版本响应内存不足。"); goto done; }
    count = jparse(latest.body, (int)latest.length, tokens, 4096); if (count <= 0 || tokens[0].type != '{') { cx_error(error, errorCap, L"扩展版本响应格式无效。"); goto done; }
    v = jkey(latest.body, tokens, 0, "version"); sizeToken = jkey(latest.body, tokens, 0, "size"); { int hashToken = jkey(latest.body, tokens, 0, "sha256"); int urlToken = jkey(latest.body, tokens, 0, "downloadUrl"); int idToken = jkey(latest.body, tokens, 0, "extensionId"); int sourceToken = jkey(latest.body, tokens, 0, "source"); if (v < 0 || sizeToken < 0 || hashToken < 0 || urlToken < 0 || idToken < 0 || sourceToken < 0 || !jwstr(latest.body, tokens, v, advertisedVersion, 128) || !jwstr(latest.body, tokens, sourceToken, advertisedSource, 16) || !jstr(latest.body, tokens, hashToken, advertisedHash, 80) || !jstr(latest.body, tokens, urlToken, downloadUrl, 2048) || !jstr(latest.body, tokens, idToken, extensionId, 128)) { cx_error(error, errorCap, L"扩展版本响应缺少必要字段。"); goto done; } }
    advertisedSize = (DWORD)jint(latest.body, tokens, sizeToken, 0);
    if (!advertisedSize || advertisedSize > 64UL * 1024UL * 1024UL || !cx_extension_version(advertisedVersion) || !cx_ascii_equal(advertisedSource, canonicalSource) || cx_alen(extensionId) != 32 || cx_alen(advertisedHash) != 64) { cx_error(error, errorCap, L"扩展下载信息无效。"); goto done; }
    for (i = 0; i < 32; i++) if (extensionId[i] < 'a' || extensionId[i] > 'p') { cx_error(error, errorCap, L"扩展标识无效。"); goto done; }
    for (i = 0; i < 64; i++) { char c = advertisedHash[i]; if (c >= 'A' && c <= 'F') c += 'a' - 'A'; if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) { cx_error(error, errorCap, L"扩展 SHA-256 格式无效。"); goto done; } advertisedHash[i] = c; }
    { int wchars = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, downloadUrl, -1, downloadPath, 2048); if (wchars <= 0) { cx_error(error, errorCap, L"扩展下载路径编码无效。"); goto done; } }
    if (expectedID) {
        for (i=0;i<32;++i) if ((WCHAR)extensionId[i]!=expectedID[i]) {
            cx_error(error,errorCap,L"当前题库下发的扩展 ID 与商店扩展不一致。"); goto done;
        }
    }
    capability = jkey(latest.body, tokens, 0, "ordinaryNative");
    if (test && (advertisedSize > 32UL*1024*1024 || capability < 0)) goto done;
    if ((test || expectedID) && capability >= 0 &&
        (tokens[capability].type != 'p' || !jeq(latest.body,tokens,capability,"true"))) {
        cx_error(error,errorCap,CX_EXTENSION_INCOMPATIBLE); goto done;
    }
    wsprintfW(expectedPath, L"%s/download?sha256=%S", prefix, advertisedHash);
    if (lstrcmpW(expectedPath, downloadPath)) { cx_error(error, errorCap, L"扩展下载路径不属于当前服务或版本。"); goto done; }
    if (!cx_adapter_request(baseUrl, L"GET", downloadPath, NULL, NULL, 60000, 64UL * 1024UL * 1024UL, &package, error, errorCap) || package.status < 200 || package.status >= 300 || package.length != advertisedSize || !cx_sha256((BYTE *)package.body, package.length, digest) || !cx_hex_digest(digest, actualHash) || !cx_hex_equal(actualHash, advertisedHash)) { cx_error(error, errorCap, L"扩展下载包大小或 SHA-256 校验失败。"); goto done; }
    if (test) {
        for (i=0;i<32;++i) test->id[i]=(WCHAR)extensionId[i];
        for (i=0;i<64;++i) test->sha256[i]=(WCHAR)actualHash[i];
    }
    *data = (BYTE *)package.body; *size = package.length; package.body = NULL; package.length = 0; if (version && versionCap) lstrcpynW(version, advertisedVersion, (int)versionCap); if (extensionIdOut && extensionIdCap) lstrcpynA(extensionIdOut, extensionId, extensionIdCap); ok = TRUE;
done: if (tokens) HeapFree(GetProcessHeap(), 0, tokens); if (wide) HeapFree(GetProcessHeap(), 0, wide); cx_adapter_reply_free(&latest); cx_adapter_reply_free(&package); return ok;
}

BOOL cx_adapter_extension_fetch(const WCHAR *baseUrl, const WCHAR *source, BYTE **data, DWORD *size,
    WCHAR *version, DWORD versionCap, WCHAR *error, DWORD errorCap) {
    return cx_adapter_extension_fetch_online(baseUrl, source, data, size, version, versionCap,
        NULL, 0, NULL, NULL, error, errorCap);
}

static void cx_extension_drop(BYTE **data, DWORD *size, WCHAR *version, DWORD versionCap) {
    if (*data) HeapFree(GetProcessHeap(),0,*data);
    *data=NULL; *size=0;
    if (version && versionCap) version[0]=0;
}

BOOL cx_adapter_extension_fetch_cached(const WCHAR *baseUrl, const WCHAR *source,
    const WCHAR *cacheDir, BOOL noDiskWrite, BOOL forceRefresh,
    const WCHAR *expectedID, CX_EXTENSION_VERIFIER verify, CX_EXTENSION_TEST *test,
    BYTE **data, DWORD *size, WCHAR *version, DWORD versionCap, WCHAR *error, DWORD errorCap) {
    char extensionId[128], actualHash[65]; BYTE digest[32], serviceIdentity[32];
    BOOL cacheReady = FALSE;
    if (!data || !size || !verify || cx_wlen(expectedID) != 32) return FALSE;
    *data = NULL; *size = 0;
    if (version && versionCap) version[0] = 0;
    if (test) ZeroMemory(test,sizeof(*test));
    if (test && cx_test_network(baseUrl) != CX_PUBLIC) {
        if (!cx_adapter_extension_fetch_online(baseUrl, source, data, size, version, versionCap,
                NULL, 0, NULL, test, error, errorCap)) return FALSE;
        if (*data) {
            if (verify(*data,*size,test->id,error,errorCap)) return TRUE;
            cx_extension_drop(data,size,version,versionCap);
            ZeroMemory(test,sizeof(*test));
            return FALSE;
        }
    }
    if (!noDiskWrite && cacheDir && *cacheDir)
        cacheReady = cx_extension_service_identity(baseUrl, serviceIdentity);
    if (cacheReady && !forceRefresh && cx_extension_cache_read(cacheDir, source, serviceIdentity, data, size, version, versionCap)) {
        if (verify(*data,*size,expectedID,error,errorCap)) return TRUE;
        cx_extension_drop(data,size,version,versionCap);
    }
    if (!cx_adapter_extension_fetch_online(baseUrl, source, data, size, version, versionCap,
            extensionId, sizeof(extensionId), expectedID, NULL, error, errorCap)) return FALSE;
    if (!verify(*data,*size,expectedID,error,errorCap)) {
        cx_extension_drop(data,size,version,versionCap);
        return FALSE;
    }
    if (cacheReady && cx_sha256(*data,*size,digest) && cx_hex_digest(digest,actualHash))
        cx_extension_cache_write(cacheDir,source,*data,*size,version,extensionId,actualHash,serviceIdentity);
    return TRUE;
}

/* Narrow first-party reporter. The two fixed routes are independent of exam execution and never
   register a device or activate/renew a script. Do not add arbitrary headers, paths, or event text. */
static BOOL cx_exam_hex(WCHAR c) {
    return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f');
}
static BOOL cx_exam_uuid(const WCHAR *value, char out[37]) {
    DWORD i;
    if (cx_wlen(value) != 36 || value[14] != L'4' ||
        (value[19] != L'8' && value[19] != L'9' && value[19] != L'a' && value[19] != L'b')) return FALSE;
    for (i = 0; i < 36; ++i) {
        WCHAR c = value[i];
        if (i==8 || i==13 || i==18 || i==23) { if (c != L'-') return FALSE; }
        else if (!cx_exam_hex(c)) return FALSE;
        out[i] = (char)c;
    }
    out[36] = 0;
    return TRUE;
}
static BOOL cx_exam_field(const char *json, const JT *t, int node, const char *key, const char *value) {
    int n = jkey(json, t, node, key);
    return n >= 0 && t[n].type == 's' && jeq(json, t, n, value);
}
static BOOL cx_exam_agreement_version(const char *s, DWORD n) {
    DWORD i;
    if (!s || !n || n > 48) return FALSE;
    for (i = 0; i < n; ++i) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            (i && (c == '.' || c == '-' || c == '_')))) return FALSE;
    }
    return TRUE;
}

static BOOL cx_exam_agreement_decision(const char *json) {
    JT t[24];
    DWORD len = 0, n, i;
    int version, digest, epoch, requestID;
    ULONGLONG turns = 0;
    WCHAR uuid[37];
    char validUUID[37];
    if (!json) return FALSE;
    while (len < 512 && json[len]) ++len;
    if (!len || len == 512 || jparse(json, (int)len, t, ARRAYSIZE(t)) < 1
        || t[0].type != '{' || t[0].count != 10) return FALSE;
    version = jkey(json,t,0,"version"); digest = jkey(json,t,0,"content_hash");
    epoch = jkey(json,t,0,"epoch"); requestID = jkey(json,t,0,"request_id");
    if (version < 0 || t[version].type != 's' ||
        !cx_exam_agreement_version(json+t[version].start,(DWORD)(t[version].end-t[version].start)) ||
        digest < 0 || t[digest].type != 's' || t[digest].end-t[digest].start != 64 ||
        epoch < 0 || t[epoch].type != 'p' ||
        requestID < 0 || t[requestID].type != 's' || t[requestID].end-t[requestID].start != 36 ||
        (!cx_exam_field(json,t,0,"action","accept") && !cx_exam_field(json,t,0,"action","withdraw"))) return FALSE;
    for (i = 0; i < 64; ++i) if (!cx_exam_hex((unsigned char)json[t[digest].start+i])) return FALSE;
    n = (DWORD)(t[epoch].end-t[epoch].start);
    if (!n || n > 16) return FALSE;
    for (i = 0; i < n; ++i) {
        char c = json[t[epoch].start+i];
        if (c < '0' || c > '9') return FALSE;
        turns = (turns*10) + (unsigned int)(c-'0');
    }
    if (turns >= (1ULL<<53)-1) return FALSE;
    for (i = 0; i < 36; ++i) uuid[i] = (unsigned char)json[t[requestID].start+i];
    uuid[36] = 0;
    return cx_exam_uuid(uuid,validUUID);
}

static DWORD cx_exam_agreement_remaining(const CX_OWNED_RUN_GRANT *g) {
    FILETIME now;
    ULARGE_INTEGER time, deadline;
    ULONGLONG remaining;
    GetSystemTimeAsFileTime(&now);
    time.LowPart=now.dwLowDateTime; time.HighPart=now.dwHighDateTime;
    deadline.LowPart=g->expires.dwLowDateTime; deadline.HighPart=g->expires.dwHighDateTime;
    if (time.QuadPart>=deadline.QuadPart) return 0;
    remaining=deadline.QuadPart-time.QuadPart;
    /* Cap in FILETIME ticks before converting: native x86 links without
       the CRT's 64-bit division helper (__aulldiv). */
    return remaining>=85000000ULL ? 8500 : (DWORD)remaining/10000UL;
}

static BOOL cx_exam_origin_only(const WCHAR *platform) {
    DWORD i;
    for (i = 8; platform[i]; ++i) {
        const WCHAR c = platform[i];
        if (!((c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9') ||
            c == L'.' || c == L'-' || c == L':' || c == L'[' || c == L']')) return FALSE;
    }
    return TRUE;
}

static BOOL cx_exam_grant_valid(const CX_OWNED_RUN_GRANT *g) {
    DWORD i;
    if (!g || !cx_exam_agreement_remaining(g) || g->service[ARRAYSIZE(g->service)-1] || g->identity[64]) return FALSE;
    for (i = 0; i < 64; ++i) if (!cx_exam_hex(g->identity[i])) return FALSE;
    if (g->token[0] != L's' || g->token[1] != L'r' || g->token[2] != L'_') return FALSE;
    for (i = 3; i <= 256 && g->token[i]; ++i) {
        WCHAR c = g->token[i];
        if (!((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
            (c >= L'0' && c <= L'9') || c == L'-' || c == L'_')) return FALSE;
    }
    return i >= 19 && i <= 256;
}

BOOL cx_adapter_exam_agreement_request(const WCHAR *trustedOrigin, const CX_OWNED_RUN_GRANT *g,
    CX_EXAM_AGREEMENT_ROUTE route, const WCHAR *examProof, const char *version,
    const char *decisionJSON, CX_ADAPTER_REPLY *reply) {
    static const WCHAR current[] = L"/api/agreements/current?version=";
    WCHAR platform[1024], auth[264], pinned[ARRAYSIZE(current)+48];
    const WCHAR *path, *method = L"GET";
    DWORD i, n = 0, timeout, cap = 16384;
    BOOL enroll = route == CX_EXAM_AGREEMENT_ENROLL, ok;
    if (!reply) return FALSE;
    ZeroMemory(reply,sizeof(*reply));
    if (!trustedOrigin || !cx_exam_grant_valid(g) || !cx_adapter_agreement_base(trustedOrigin, platform, ARRAYSIZE(platform))
        || lstrcmpW(platform, trustedOrigin) || lstrcmpW(platform, g->service) || !cx_exam_origin_only(platform)) return FALSE;
    if (!enroll && !cx_agreement_proof_valid(examProof)) return FALSE;
    switch (route) {
    case CX_EXAM_AGREEMENT_ENROLL:
        if (examProof || version || decisionJSON) return FALSE;
        path=L"/api/agreements/devices"; method=L"POST"; break;
    case CX_EXAM_AGREEMENT_STATUS:
        if (version || decisionJSON) return FALSE;
        path=L"/api/agreements/decisions"; break;
    case CX_EXAM_AGREEMENT_NOTICE:
        if (!version || decisionJSON) return FALSE;
        while (n < 49 && version[n]) ++n;
        if (!cx_exam_agreement_version(version,n)) return FALSE;
        CopyMemory(pinned,current,sizeof(current));
        for (i = 0; i < n; ++i) pinned[ARRAYSIZE(current)-1+i]=(WCHAR)version[i];
        pinned[ARRAYSIZE(current)-1+n]=0;
        path=pinned; cap=2UL*1024UL*1024UL; break;
    case CX_EXAM_AGREEMENT_DECISION:
        if (version || !cx_exam_agreement_decision(decisionJSON)) return FALSE;
        path=L"/api/agreements/decisions"; method=L"POST"; break;
    default: return FALSE;
    }
    timeout=cx_exam_agreement_remaining(g);
    if (!timeout) return FALSE;
    if (!enroll) { lstrcpyW(auth,L"Bearer "); lstrcpyW(auth+7,g->token); }
    ok = cx_http_url_internal(platform,path,method,enroll?NULL:auth,enroll?NULL:g->identity,
        decisionJSON,timeout,cap,reply,NULL,0,FALSE,CX_HTTP_HTTPS_ONLY,examProof,NULL,NULL);
    SecureZeroMemory(auth,sizeof(auth));
    if (ok && !cx_exam_agreement_remaining(g)) {
        if (reply->body) SecureZeroMemory(reply->body,reply->length);
        cx_adapter_reply_free(reply);
        return FALSE;
    }
    return ok;
}

static BOOL cx_exam_policy(const CX_ADAPTER_REPLY *reply, const char *key, const char *expected) {
    JT t[12]; int flag;
    const char *json = reply->body;
    if (reply->status != 200 || !json || jparse(json, (int)reply->length, t, ARRAYSIZE(t)) < 1
        || t[0].type != '{' || t[0].count != 4) return FALSE;
    flag = jkey(json, t, 0, "enabled");
    return flag >= 0 && t[flag].type == 'p' && jeq(json,t,flag,"true")
        && cx_exam_field(json,t,0,key,expected);
}
static const char cx_exam_version[] = "6.3.0";

/* Activation may preserve host case, an explicit default port or a root
   slash. Match only those equivalent spellings, not a path (even /api,
   which normal service URL handling would otherwise silently strip). */
static BOOL cx_script_ready_origin(const WCHAR *service, WCHAR *origin, DWORD cap) {
    DWORD end, i = 8, port = 0;
    if (cx_adapter_script_http_allowed(service)) {
        end = cx_wlen(service);
        if (end && service[end-1] == L'/') --end;
        for (i = 7; i < end; ++i) if (service[i] == L'/') return FALSE;
        if (end >= cap) return FALSE;
        lstrcpynW(origin,service,(int)end+1);
        return TRUE;
    }
    if (!cx_adapter_agreement_base(service, origin, cap) || !cx_exam_origin_only(origin)) return FALSE;
    end = cx_wlen(service);
    if (service[end - 1] == L'/') --end;
    if (service[i] == L'[') {
        while (i < end && service[i] != L']') ++i;
        if (i == end) return FALSE;
        ++i;
    } else {
        while (i < end && service[i] != L':') ++i;
    }
    if (i < end) {
        DWORD hostEnd = i;
        if (service[i++] != L':') return FALSE;
        for (; i < end; ++i) {
            if (service[i] < L'0' || service[i] > L'9') return FALSE;
            port = port * 10 + (service[i] - L'0');
            if (port > 65535) return FALSE;
        }
        if (!port) return FALSE;
        if (port == 443) end = hostEnd;
    }
    return end == cx_wlen(origin) && CompareStringOrdinal(service, end, origin, end, TRUE) == CSTR_EQUAL;
}

/* A grant can expire or be replaced while waiting for the policy. Keep the
   original origin and credentials together, and ask the owner before each
   operation. The callback is never a substitute for the expiry check. */
static DWORD cx_script_ready_timeout(const CX_OWNED_RUN_GRANT *grant, const CX_OWNED_RUN_GRANT *snapshot,
    BOOL (*current)(void *, const CX_OWNED_RUN_GRANT *), void *context) {
    DWORD remaining;
    if (!cx_exam_agreement_remaining(snapshot) || !cx_mem_equal(grant, snapshot, sizeof(*grant))
        || !current(context, grant) || !cx_mem_equal(grant, snapshot, sizeof(*grant))) return 0;
    remaining = cx_exam_agreement_remaining(snapshot);
    return remaining < 1200 ? remaining : 1200;
}

static volatile LONG cx_script_stack_diag_allowed = 0;
static volatile LONG cx_script_aux_diag_allowed = 0;
static volatile LONG cx_script_debug_mode = 0;
static SRWLOCK cx_script_aux_sn_lock = SRWLOCK_INIT;
static char cx_script_aux_sn[9];

void cx_adapter_set_script_aux_device_sn(const char *sn) {
    char buf[9];
    DWORD i;
    BOOL valid = FALSE;
    if (sn && lstrlenA(sn) == 8) {
        valid = TRUE;
        for (i = 0; i < 8; ++i) {
            char c = sn[i];
            if (c >= '0' && c <= '9') buf[i] = c;
            else if (c >= 'A' && c <= 'F') buf[i] = c;
            else if (c >= 'a' && c <= 'f') buf[i] = (char)(c - 'a' + 'A');
            else { valid = FALSE; break; }
        }
        buf[8] = 0;
        if (valid && (lstrcmpA(buf, "00000000") == 0 || lstrcmpA(buf, "FFFFFFFF") == 0)) valid = FALSE;
    }
    AcquireSRWLockExclusive(&cx_script_aux_sn_lock);
    if (valid) CopyMemory(cx_script_aux_sn, buf, 9);
    else ZeroMemory(cx_script_aux_sn, sizeof(cx_script_aux_sn));
    ReleaseSRWLockExclusive(&cx_script_aux_sn_lock);
}

static BOOL cx_adapter_get_script_aux_device_sn(char out[9]) {
    BOOL ok = FALSE;
    if (!out) return FALSE;
    out[0] = 0;
    AcquireSRWLockShared(&cx_script_aux_sn_lock);
    if (cx_script_aux_sn[0]) { CopyMemory(out, cx_script_aux_sn, 9); ok = TRUE; }
    ReleaseSRWLockShared(&cx_script_aux_sn_lock);
    return ok;
}

void cx_adapter_set_script_debug_mode(BOOL enabled) {
    InterlockedExchange(&cx_script_debug_mode, enabled ? 1 : 0);
}

BOOL cx_adapter_script_debug_mode(void) {
    return InterlockedCompareExchange(&cx_script_debug_mode, 0, 0) != 0;
}

BOOL cx_adapter_script_stack_diagnostics_allowed(void) {
    if (cx_adapter_script_debug_mode()) return TRUE;
    return InterlockedCompareExchange(&cx_script_stack_diag_allowed, 0, 0) != 0;
}

BOOL cx_adapter_script_aux_device_diagnostics_allowed(void) {
    if (cx_adapter_script_debug_mode()) return TRUE;
    return InterlockedCompareExchange(&cx_script_aux_diag_allowed, 0, 0) != 0;
}

void cx_adapter_reset_script_stack_diagnostics(void) {
    InterlockedExchange(&cx_script_stack_diag_allowed, 0);
    InterlockedExchange(&cx_script_aux_diag_allowed, 0);
    InterlockedExchange(&cx_script_debug_mode, 0);
}

BOOL cx_adapter_report_script_ready(const CX_OWNED_RUN_GRANT *grant,
    BOOL (*current)(void *, const CX_OWNED_RUN_GRANT *), void *context) {
    static const WCHAR path[] = L"/api/extension-logs/script-ready";
    CX_OWNED_RUN_GRANT *snapshot;
    WCHAR origin[1024], auth[264];
    char packet[sizeof(cx_exam_version) + sizeof(CX_AUTO_DIAGNOSTIC_HASH) + 40];
    CX_ADAPTER_REPLY reply = {0};
    DWORD attempt, timeout;
    const char *acceptedHash = NULL, *policyHash;
    BOOL received, confirmed = FALSE;
    if (!grant || !current) return FALSE;
    snapshot = (CX_OWNED_RUN_GRANT *)HeapAlloc(GetProcessHeap(), 0, sizeof(*snapshot));
    if (!snapshot) return FALSE;
    CopyMemory(snapshot, grant, sizeof(*snapshot));
    if (!cx_exam_grant_valid(snapshot) || !cx_script_ready_origin(snapshot->service, origin, ARRAYSIZE(origin))) goto done;
    lstrcpyW(auth, L"Bearer ");
    lstrcpyW(auth + 7, snapshot->token);
    for (attempt = 0; attempt < 2; ++attempt) {
        timeout = cx_script_ready_timeout(grant, snapshot, current, context);
        if (!timeout) break;
        received = cx_http_url_internal(origin, path, L"GET", auth, snapshot->identity, NULL, timeout, 512,
            &reply, NULL, 0, FALSE, CX_HTTP_SCRIPT_RECEIPT, NULL, NULL, NULL);
        policyHash = NULL;
        if (received) {
            if (cx_exam_policy(&reply, "content_hash", CX_EXAM_AUX_DEVICE_HASH)) {
                policyHash = CX_EXAM_AUX_DEVICE_HASH;
                InterlockedExchange(&cx_script_stack_diag_allowed, 1);
                InterlockedExchange(&cx_script_aux_diag_allowed, 1);
            } else if (cx_exam_policy(&reply, "content_hash", CX_EXAM_STACK_HASH)) {
                policyHash = CX_EXAM_STACK_HASH;
                InterlockedExchange(&cx_script_stack_diag_allowed, 1);
                InterlockedExchange(&cx_script_aux_diag_allowed, 0);
            } else if (cx_exam_policy(&reply, "content_hash", CX_EXAM_IMAGE_HASH)) {
                policyHash = CX_EXAM_IMAGE_HASH;
                InterlockedExchange(&cx_script_stack_diag_allowed, 0);
                InterlockedExchange(&cx_script_aux_diag_allowed, 0);
            } else if (cx_exam_policy(&reply, "content_hash", CX_EXAM_NOTICE_HASH)) {
                policyHash = CX_EXAM_NOTICE_HASH;
                InterlockedExchange(&cx_script_stack_diag_allowed, 0);
                InterlockedExchange(&cx_script_aux_diag_allowed, 0);
            } else if (cx_exam_policy(&reply, "content_hash", CX_AUTO_DIAGNOSTIC_HASH)) {
                policyHash = CX_AUTO_DIAGNOSTIC_HASH;
                InterlockedExchange(&cx_script_stack_diag_allowed, 0);
                InterlockedExchange(&cx_script_aux_diag_allowed, 0);
            } else if (cx_exam_policy(&reply, "content_hash", CX_PREVIOUS_AUTO_DIAGNOSTIC_HASH)) {
                policyHash = CX_PREVIOUS_AUTO_DIAGNOSTIC_HASH;
                InterlockedExchange(&cx_script_stack_diag_allowed, 0);
                InterlockedExchange(&cx_script_aux_diag_allowed, 0);
            }
        }
        if (policyHash) {
            /* A retry cannot borrow another publication's authorization. */
            if (acceptedHash && lstrcmpA(acceptedHash, policyHash)) break;
            acceptedHash = policyHash;
            wsprintfA(packet, "{\"version\":\"%s\",\"content_hash\":\"%s\"}", cx_exam_version, acceptedHash);
            cx_adapter_reply_free(&reply);
            timeout = cx_script_ready_timeout(grant, snapshot, current, context);
            if (!timeout) break;
            received = cx_http_url_internal(origin, path, L"POST", auth, snapshot->identity, packet, timeout, 512,
                &reply, NULL, 0, FALSE, CX_HTTP_SCRIPT_RECEIPT, NULL, NULL, NULL);
            if (received && reply.status == 204 && !reply.length) {
                confirmed = cx_script_ready_timeout(grant, snapshot, current, context) != 0;
                break;
            }
        }
        /* The service deduplicates by run. A single retry starts with a new
           policy check, never with a replay of an earlier authorization. */
        if (received && (reply.status < 500 || reply.status >= 600)) break;
        cx_adapter_reply_free(&reply);
    }
done:
    cx_adapter_reply_free(&reply);
    SecureZeroMemory(auth, sizeof(auth));
    SecureZeroMemory(snapshot, sizeof(*snapshot));
    HeapFree(GetProcessHeap(), 0, snapshot);
    return confirmed;
}

static DWORD cx_script_run_log_timeout(const CX_OWNED_RUN_GRANT *grant, const CX_OWNED_RUN_GRANT *snapshot,
    BOOL (*current)(void *, const CX_OWNED_RUN_GRANT *), void *context) {
    DWORD remaining;
    if (!cx_exam_agreement_remaining(snapshot) || !cx_mem_equal(grant, snapshot, sizeof(*grant))
        || !current(context, grant) || !cx_mem_equal(grant, snapshot, sizeof(*grant))) return 0;
    remaining = cx_exam_agreement_remaining(snapshot);
    return remaining < 5000 ? remaining : 5000;
}

static BOOL cx_script_run_log_escape(char *out, DWORD cap, DWORD *used, const char *text, DWORD length) {
    static const char hex[] = "0123456789abcdef";
    DWORD i;
    for (i = 0; i < length; ++i) {
        BYTE ch = (BYTE)text[i];
        if (*used + 6 > cap) return FALSE;
        if (ch == '"' || ch == '\\') { out[(*used)++] = '\\'; out[(*used)++] = (char)ch; }
        else if (ch == '\n') { out[(*used)++] = '\\'; out[(*used)++] = 'n'; }
        else if (ch == '\r') { out[(*used)++] = '\\'; out[(*used)++] = 'r'; }
        else if (ch == '\t') { out[(*used)++] = '\\'; out[(*used)++] = 't'; }
        else if (ch < 32) {
            out[(*used)++] = '\\'; out[(*used)++] = 'u'; out[(*used)++] = '0'; out[(*used)++] = '0';
            out[(*used)++] = hex[ch >> 4]; out[(*used)++] = hex[ch & 15];
        } else out[(*used)++] = (char)ch;
    }
    return TRUE;
}

// Upload the complete redacted native-host audit log after a managed script
// run. Reuses the live leased grant, the same policy gate and the same derived
// receipt identity as the startup readiness signal. No arbitrary request data
// is involved: the text comes only from audit.c's fixed redacted lines.
BOOL cx_adapter_report_script_run_log(const CX_OWNED_RUN_GRANT *grant,
    BOOL (*current)(void *, const CX_OWNED_RUN_GRANT *), void *context,
    const char *text, DWORD length, BOOL truncated) {
    return cx_adapter_report_script_run_log_snapshot(grant, current, context, text, length, truncated, FALSE);
}

BOOL cx_adapter_report_script_run_log_snapshot(const CX_OWNED_RUN_GRANT *grant,
    BOOL (*current)(void *, const CX_OWNED_RUN_GRANT *), void *context,
    const char *text, DWORD length, BOOL truncated, BOOL inProgress) {
    static const WCHAR path[] = L"/api/extension-logs/script-run-log";
    static const WCHAR policyPath[] = L"/api/extension-logs/script-ready";
    CX_OWNED_RUN_GRANT *snapshot = NULL;
    CX_ADAPTER_REPLY reply = {0};
    WCHAR origin[1024], auth[264];
    char *packet = NULL;
    DWORD cap = 0, used, n, attempt, timeout;
    BOOL confirmed = FALSE, received;
    if (!grant || !current || !text || !length || length > CX_AUDIT_TEXT_LIMIT) return FALSE;
    snapshot = (CX_OWNED_RUN_GRANT *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*snapshot));
    if (!snapshot) return FALSE;
    CopyMemory(snapshot, grant, sizeof(*snapshot));
    if (!cx_exam_grant_valid(snapshot) || !cx_script_ready_origin(snapshot->service, origin, ARRAYSIZE(origin))) goto done;
    n = cx_wlen(snapshot->token);
    if (n < 19 || n > 256) goto done;
    lstrcpyW(auth, L"Bearer ");
    lstrcpyW(auth + 7, snapshot->token);
    cap = length * 6 + 320;
    packet = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)cap + 1);
    if (!packet) goto done;
    {
        char auxSn[9];
        BOOL includeAux = cx_adapter_get_script_aux_device_sn(auxSn) && cx_adapter_script_aux_device_diagnostics_allowed();
        if (includeAux) {
            wsprintfA(packet, "{\"version\":\"%s\",\"truncated\":%s,\"in_progress\":%s,\"aux_device_sn\":\"%s\",\"text\":\"",
                      cx_exam_version, truncated ? "true" : "false", inProgress ? "true" : "false", auxSn);
        } else {
            wsprintfA(packet, "{\"version\":\"%s\",\"truncated\":%s,\"in_progress\":%s,\"text\":\"", cx_exam_version,
                      truncated ? "true" : "false", inProgress ? "true" : "false");
        }
    }
    used = (DWORD)lstrlenA(packet);
    if (!cx_script_run_log_escape(packet, cap, &used, text, length)
        || used + 2 > cap) goto done;
    packet[used++] = '"'; packet[used++] = '}'; packet[used] = 0;
    for (attempt = 0; attempt < 2; ++attempt) {
        if (inProgress && !cx_adapter_script_debug_mode()) {
            timeout = cx_script_run_log_timeout(grant, snapshot, current, context);
            if (!timeout) break;
            received = cx_http_url_internal(origin, policyPath, L"GET", auth, snapshot->identity, NULL, timeout, 2048,
                &reply, NULL, 0, FALSE, CX_HTTP_SCRIPT_RECEIPT, NULL, NULL, NULL);
            if (!received) { cx_adapter_reply_free(&reply); continue; }
            if (reply.status != 200) {
                if (reply.status >= 500 && reply.status < 600) { cx_adapter_reply_free(&reply); continue; }
                break;
            }
            if (cx_exam_policy(&reply, "content_hash", CX_EXAM_AUX_DEVICE_HASH)) {
                InterlockedExchange(&cx_script_stack_diag_allowed, 1);
                InterlockedExchange(&cx_script_aux_diag_allowed, 1);
            } else if (cx_exam_policy(&reply, "content_hash", CX_EXAM_STACK_HASH)) {
                InterlockedExchange(&cx_script_stack_diag_allowed, 1);
                InterlockedExchange(&cx_script_aux_diag_allowed, 0);
            } else if (cx_exam_policy(&reply, "content_hash", CX_EXAM_IMAGE_HASH)
                || cx_exam_policy(&reply, "content_hash", CX_EXAM_NOTICE_HASH)
                || cx_exam_policy(&reply, "content_hash", CX_AUTO_DIAGNOSTIC_HASH)
                || cx_exam_policy(&reply, "content_hash", CX_PREVIOUS_AUTO_DIAGNOSTIC_HASH)) {
                InterlockedExchange(&cx_script_stack_diag_allowed, 0);
                InterlockedExchange(&cx_script_aux_diag_allowed, 0);
            } else {
                break;
            }
            cx_adapter_reply_free(&reply);
            /* Re-evaluate aux_device_sn inclusion if policy just confirmed CX_EXAM_AUX_DEVICE_HASH. */
            {
                char auxSn[9];
                if (cx_adapter_get_script_aux_device_sn(auxSn) && cx_adapter_script_aux_device_diagnostics_allowed()) {
                    /* Rebuild header with aux_device_sn when first confirmed on streaming check. */
                    DWORD u2;
                    wsprintfA(packet, "{\"version\":\"%s\",\"truncated\":%s,\"in_progress\":%s,\"aux_device_sn\":\"%s\",\"text\":\"",
                              cx_exam_version, truncated ? "true" : "false", inProgress ? "true" : "false", auxSn);
                    u2 = (DWORD)lstrlenA(packet);
                    if (!cx_script_run_log_escape(packet, cap, &u2, text, length) || u2 + 2 > cap) goto done;
                    packet[u2++] = '"'; packet[u2++] = '}'; packet[u2] = 0;
                }
            }
        }
        timeout = cx_script_run_log_timeout(grant, snapshot, current, context);
        if (!timeout) break;
        received = cx_http_url_internal(origin, path, L"POST", auth, snapshot->identity, packet, timeout, 2048,
            &reply, NULL, 0, FALSE, CX_HTTP_SCRIPT_RECEIPT, NULL, NULL, NULL);
        if (received && reply.status == 204 && !reply.length) {
            confirmed = cx_script_run_log_timeout(grant, snapshot, current, context) != 0;
            break;
        }
        if (received && (reply.status < 500 || reply.status >= 600)) break;
        cx_adapter_reply_free(&reply);
    }
done:
    cx_adapter_reply_free(&reply);
    if (packet) { SecureZeroMemory(packet, (SIZE_T)cap + 1); HeapFree(GetProcessHeap(), 0, packet); }
    SecureZeroMemory(auth, sizeof(auth));
    SecureZeroMemory(snapshot, sizeof(*snapshot));
    HeapFree(GetProcessHeap(), 0, snapshot);
    return confirmed;
}

static BOOL cx_native_run_identifier(const char *s) {
    DWORD i;
    if (!s || !s[0]) return FALSE;
    if (!((s[0] >= '0' && s[0] <= '9') || (s[0] >= 'a' && s[0] <= 'z') ||
        (s[0] >= 'A' && s[0] <= 'Z'))) return FALSE;
    for (i = 1; s[i]; ++i)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'z') ||
            (s[i] >= 'A' && s[i] <= 'Z') || s[i] == '-' || s[i] == '_' || s[i] == ':' ||
            (s[i] == '.' && s[i - 1] != '.'))) return FALSE;
    return i < 128;
}
static BOOL cx_native_run_version(const char *s) {
    DWORD i;
    BOOL dot = FALSE;
    if (!s || lstrlenA(s) > 31) return FALSE;
    for (i = 0; s[i]; ++i)
        if (!((s[i] >= '0' && s[i] <= '9') || s[i] == '.')) return FALSE;
        else if (s[i] == '.') dot = TRUE;
    return i > 0 && dot;
}
static BOOL cx_native_run_uuid(const char *s) {
    DWORD i, c;
    if (!s || lstrlenA(s) != 36) return FALSE;
    for (i = 0; i < 36; ++i) {
        c = (BYTE)s[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) { if (c != '-') return FALSE; }
        else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return FALSE;
    }
    return TRUE;
}
static BOOL cx_native_run_started(const char *s) {
    DWORD i, c;
    if (!s || lstrlenA(s) != 24) return FALSE;
    for (i = 0; i < 24; ++i) {
        c = (BYTE)s[i];
        if (i == 4 || i == 7) { if (c != '-') return FALSE; }
        else if (i == 10) { if (c != 'T') return FALSE; }
        else if (i == 13 || i == 16) { if (c != ':') return FALSE; }
        else if (i == 19) { if (c != '.') return FALSE; }
        else if (i == 23) { if (c != 'Z') return FALSE; }
        else if (c < '0' || c > '9') return FALSE;
    }
    return TRUE;
}

// Upload one redacted UTF-8 delta segment (or final empty seal when offset > 0
// and !inProgress) for an EXE-owned multi-browser session.
CX_RUN_LOG_SEGMENT_STATUS cx_adapter_report_native_browser_run_log_segment(
    const WCHAR *base, const WCHAR *token, const WCHAR *proof,
    const char *version, const char *device, const char *browser,
    const char *launch, const char *startedAt,
    DWORD offset, DWORD chunkIndex, BOOL inProgress,
    const char *text, DWORD length, BOOL truncated, DWORD *outExpectedOffset) {
    static const WCHAR path[] = L"api/extension-logs/native-browser-run-log";
    CX_ADAPTER_REPLY reply = {0};
    WCHAR auth[CX_ADAPTER_TOKEN_CAP + 8];
    char *packet = NULL;
    DWORD cap = 0, used, n, attempt;
    CX_RUN_LOG_SEGMENT_STATUS status = CX_RUN_LOG_SEG_RETRY;
    BOOL received;
    CX_HTTP_POLICY policy;
    if (outExpectedOffset) *outExpectedOffset = 0;
    if (!base || !token || !proof || !version || !device || !browser || !launch || !startedAt ||
        offset > CX_AUDIT_TEXT_LIMIT || length > (256UL * 1024UL) ||
        (length == 0 && (offset == 0 || inProgress)) || (length > 0 && !text) ||
        !cx_ordinary_personal_token(token) || !cx_agreement_proof_valid(proof) ||
        !cx_native_run_version(version) || !cx_native_run_uuid(launch) ||
        !cx_native_run_identifier(device) || !cx_native_run_identifier(browser) ||
        !cx_native_run_started(startedAt) || cx_wlen(token) > CX_ADAPTER_TOKEN_CAP - 1)
        return CX_RUN_LOG_SEG_REJECTED;
    n = cx_wlen(token);
    if (n < 3 || n >= CX_ADAPTER_TOKEN_CAP) return CX_RUN_LOG_SEG_REJECTED;
    lstrcpyW(auth, L"Bearer ");
    lstrcpyW(auth + 7, token);
    cap = length * 6 + 1024 + cx_alen(version) + cx_alen(device) + cx_alen(browser) + cx_alen(launch) + cx_alen(startedAt);
    if (cap < length) return CX_RUN_LOG_SEG_REJECTED;
    packet = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)cap + 1);
    if (!packet) goto done;
    wsprintfA(packet,
        "{\"version\":\"%s\",\"device_id\":\"%s\",\"browser_id\":\"%s\",\"launch_id\":\"%s\","
        "\"started_at\":\"%s\",\"offset\":%lu,\"chunk_index\":%lu,\"in_progress\":%s,"
        "\"truncated\":%s,\"text\":\"",
        version, device, browser, launch, startedAt,
        (unsigned long)offset, (unsigned long)chunkIndex,
        inProgress ? "true" : "false", truncated ? "true" : "false");
    used = (DWORD)lstrlenA(packet);
    if (length > 0 && (!cx_script_run_log_escape(packet, cap, &used, text, length) || used + 2 > cap)) {
        status = CX_RUN_LOG_SEG_REJECTED;
        goto done;
    }
    if (used + 2 > cap) {
        status = CX_RUN_LOG_SEG_REJECTED;
        goto done;
    }
    packet[used++] = '"'; packet[used++] = '}'; packet[used] = 0;
    policy = cx_adapter_private_http(base) ? CX_HTTP_DIAGNOSTIC : CX_HTTP_HTTPS_ONLY;
    for (attempt = 0; attempt < 2; ++attempt) {
        received = cx_http_url_internal(base, path, L"POST", auth, NULL, packet, 10000, 2048,
            &reply, NULL, 0, FALSE, policy, proof, NULL, NULL);
        if (received && reply.status == 204 && !reply.length) {
            status = CX_RUN_LOG_SEG_OK;
            break;
        }
        if (received && reply.status == 409) {
            JT t[16];
            int parsed = reply.body ? jparse(reply.body, (int)reply.length, t, ARRAYSIZE(t)) : 0;
            int expected = parsed > 0 ? jkey(reply.body, t, 0, "expected_offset") : -1;
            int expectedVal = expected >= 0 ? jint(reply.body, t, expected, -1) : -1;
            if (expectedVal >= 0 && (DWORD)expectedVal <= CX_AUDIT_TEXT_LIMIT) {
                if (outExpectedOffset) *outExpectedOffset = (DWORD)expectedVal;
                status = CX_RUN_LOG_SEG_MISMATCH;
            } else {
                status = CX_RUN_LOG_SEG_REJECTED;
            }
            break;
        }
        if (received && (reply.status == 400 || reply.status == 401 || reply.status == 403)) {
            status = CX_RUN_LOG_SEG_REJECTED;
            break;
        }
        if (received && reply.status != 429 && (reply.status < 500 || reply.status >= 600)) {
            status = CX_RUN_LOG_SEG_REJECTED;
            break;
        }
        cx_adapter_reply_free(&reply);
    }
done:
    cx_adapter_reply_free(&reply);
    if (packet) { SecureZeroMemory(packet, (SIZE_T)cap + 1); HeapFree(GetProcessHeap(), 0, packet); }
    SecureZeroMemory(auth, sizeof(auth));
    return status;
}

// Upload the complete redacted native-host audit log for an EXE-owned
// multi-browser session (legacy one-shot entry retained for compatibility).
BOOL cx_adapter_report_native_browser_run_log(const WCHAR *base, const WCHAR *token,
    const WCHAR *proof, const char *version, const char *device, const char *browser,
    const char *launch, const char *startedAt, const char *text, DWORD length, BOOL truncated) {
    static const WCHAR path[] = L"api/extension-logs/native-browser-run-log";
    CX_ADAPTER_REPLY reply = {0};
    WCHAR auth[CX_ADAPTER_TOKEN_CAP + 8];
    char *packet = NULL;
    DWORD cap = 0, used, n, attempt;
    BOOL confirmed = FALSE, received;
    CX_HTTP_POLICY policy;
    if (!base || !token || !proof || !version || !device || !browser || !launch || !startedAt ||
        !text || !length || length > CX_AUDIT_TEXT_LIMIT || !cx_ordinary_personal_token(token) ||
        !cx_agreement_proof_valid(proof) || !cx_native_run_version(version) || !cx_native_run_uuid(launch) ||
        !cx_native_run_identifier(device) || !cx_native_run_identifier(browser) || !cx_native_run_started(startedAt) ||
        cx_wlen(token) > CX_ADAPTER_TOKEN_CAP - 1) return FALSE;
    n = cx_wlen(token);
    if (n < 3 || n >= CX_ADAPTER_TOKEN_CAP) return FALSE;
    lstrcpyW(auth, L"Bearer ");
    lstrcpyW(auth + 7, token);
    cap = length * 6 + 1024 + cx_alen(version) + cx_alen(device) + cx_alen(browser) + cx_alen(launch) + cx_alen(startedAt);
    if (cap < length) return FALSE;
    packet = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)cap + 1);
    if (!packet) goto done;
    wsprintfA(packet, "{\"version\":\"%s\",\"device_id\":\"%s\",\"browser_id\":\"%s\",\"launch_id\":\"%s\","
        "\"started_at\":\"%s\",\"truncated\":%s,\"text\":\"", version, device, browser, launch, startedAt,
        truncated ? "true" : "false");
    used = (DWORD)lstrlenA(packet);
    if (!cx_script_run_log_escape(packet, cap, &used, text, length) || used + 2 > cap) goto done;
    packet[used++] = '"'; packet[used++] = '}'; packet[used] = 0;
    policy = cx_adapter_private_http(base) ? CX_HTTP_DIAGNOSTIC : CX_HTTP_HTTPS_ONLY;
    for (attempt = 0; attempt < 2; ++attempt) {
        received = cx_http_url_internal(base, path, L"POST", auth, NULL, packet, 8000, 2048,
            &reply, NULL, 0, FALSE, policy, proof, NULL, NULL);
        if (received && reply.status == 204 && !reply.length) {
            confirmed = TRUE;
            break;
        }
        if (received && (reply.status < 500 || reply.status >= 600)) break;
        cx_adapter_reply_free(&reply);
    }
done:
    cx_adapter_reply_free(&reply);
    if (packet) { SecureZeroMemory(packet, (SIZE_T)cap + 1); HeapFree(GetProcessHeap(), 0, packet); }
    SecureZeroMemory(auth, sizeof(auth));
    return confirmed;
}

static BOOL cx_exam_receipt(const CX_ADAPTER_REPLY *reply, const char *device, const char *launch,
    const char *batch, const char *event) {
    JT t[24]; int scope, ids;
    const char *json = reply->body;
    if (reply->status != 200 || !json || jparse(json,(int)reply->length,t,ARRAYSIZE(t)) < 1
        || t[0].type != '{' || t[0].count != 6) return FALSE;
    scope = jkey(json,t,0,"scope"); ids = jkey(json,t,0,"accepted_event_ids");
    return scope >= 0 && t[scope].type == '{' && t[scope].count == 8
        && cx_exam_field(json,t,scope,"mode","native_exam") && cx_exam_field(json,t,scope,"version",cx_exam_version)
        && cx_exam_field(json,t,scope,"device_id",device) && cx_exam_field(json,t,scope,"launch_id",launch)
        && cx_exam_field(json,t,0,"batch_id",batch)
        && ids >= 0 && t[ids].type == '[' && t[ids].count == 1 && t[ids + 1].type == 's'
        && jeq(json,t,ids+1,event);
}
static BOOL cx_exam_event_live(const CX_OWNED_RUN_GRANT *g, const FILETIME *observed) {
    FILETIME now;
    ULARGE_INTEGER a, b;
    GetSystemTimeAsFileTime(&now);
    if (CompareFileTime(&g->expires,&now)<=0 || CompareFileTime(observed,&g->expires)>=0) return FALSE;
    a.LowPart=observed->dwLowDateTime; a.HighPart=observed->dwHighDateTime;
    b.LowPart=now.dwLowDateTime; b.HighPart=now.dwHighDateTime;
    return a.QuadPart <= b.QuadPart && b.QuadPart - a.QuadPart < 24ULL * 60 * 60 * 10000000;
}

BOOL cx_adapter_report_owned_exam_ready(const CX_OWNED_RUN_GRANT *g, const CX_OWNED_EXAM_READY *a) {
    const DWORD words = 1024 + 1024 + 272;
    WCHAR *buffer, *platform, *grantOrigin, *auth;
    char device[37],launch[37],batch[37],event[37],time[25],packet[640];
    SYSTEMTIME utc;
    CX_ADAPTER_REPLY reply = {0};
    DWORD n, i, attempt;
    BOOL sent, ok = FALSE;
    if (!g || !a || !a->consentedIdentity || !cx_agreement_proof_valid(a->proof)
        || cx_wlen(g->identity) != 64 || lstrcmpW(g->identity, a->consentedIdentity)
        || !cx_exam_event_live(g,&a->observed)
        || !cx_exam_uuid(a->device,device) || !cx_exam_uuid(a->launch,launch)
        || !cx_exam_uuid(a->batch,batch) || !cx_exam_uuid(a->event,event)
        || !FileTimeToSystemTime(&a->observed,&utc) || utc.wYear < 2000 || utc.wYear > 9999) return FALSE;
    for (i=0; i<64; ++i) if (!cx_exam_hex(g->identity[i])) return FALSE;
    n=cx_wlen(g->token);
    if (n<19 || n>256 || g->token[0]!=L's' || g->token[1]!=L'r' || g->token[2]!=L'_') return FALSE;
    for (i=3; i<n; ++i) {
        WCHAR c=g->token[i];
        if (!((c>=L'0'&&c<=L'9') || (c>=L'a'&&c<=L'z') || (c>=L'A'&&c<=L'Z') || c==L'-' || c==L'_')) return FALSE;
    }
    buffer=(WCHAR*)HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,words*sizeof(WCHAR));
    if (!buffer) return FALSE;
    platform=buffer; grantOrigin=platform+1024; auth=grantOrigin+1024;
    if (!cx_adapter_agreement_base(a->platform,platform,1024) ||
        !cx_adapter_agreement_base(g->service,grantOrigin,1024) || lstrcmpW(platform,grantOrigin)) goto done;
    for (i=8; platform[i]; ++i) if (platform[i]==L'/') goto done; /* origin only */
    lstrcpyW(auth,L"Bearer "); lstrcpyW(auth+7,g->token);
    wsprintfA(time,"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",(UINT)utc.wYear,(UINT)utc.wMonth,
        (UINT)utc.wDay,(UINT)utc.wHour,(UINT)utc.wMinute,(UINT)utc.wSecond,(UINT)utc.wMilliseconds);
    /* Bounded fixed JSON: every interpolated value has an exact ASCII alphabet. */
    wsprintfA(packet,"{\"mode\":\"native_exam\",\"version\":\"%s\",\"device_id\":\"%s\",\"launch_id\":\"%s\",\"batch_id\":\"%s\","
        "\"entries\":[{\"event_id\":\"%s\",\"event_seq\":1,\"time\":\"%s\",\"event\":\"sync.success\",\"level\":\"info\"}]}",
        cx_exam_version,device,launch,batch,event,time);
    for (attempt=0; attempt<2; ++attempt) {
        if (!cx_exam_event_live(g,&a->observed) ||
            !cx_http_url_internal(platform,L"/api/extension-logs/receipt-policy?mode=native_exam",L"GET",
                auth,g->identity,NULL,1500,2048,&reply,NULL,0,FALSE,CX_HTTP_HTTPS_ONLY,a->proof,NULL,NULL) ||
            !cx_exam_policy(&reply, "transport", "receipt-v1")) break;
        cx_adapter_reply_free(&reply);
        if (!cx_exam_event_live(g,&a->observed)) break;
        sent = cx_http_url_internal(platform,L"/api/extension-logs/batches",L"POST",
            auth,g->identity,packet,1500,2048,&reply,NULL,0,FALSE,CX_HTTP_HTTPS_ONLY,a->proof,NULL,NULL);
        if (sent && cx_exam_receipt(&reply,device,launch,batch,event)) { ok=TRUE; break; }
        if (sent && (reply.status<200 || (reply.status>=300 && reply.status<500))) break;
        /* Only an ambiguous outcome can retry, with fresh policy and identical bytes. */
        cx_adapter_reply_free(&reply);
    }
done:
    cx_adapter_reply_free(&reply);
    SecureZeroMemory(buffer,words*sizeof(WCHAR)); HeapFree(GetProcessHeap(),0,buffer);
    return ok;
}

#include "owned-exam-consent-view.inc"
#include "owned-exam-consent.inc"
