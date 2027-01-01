#ifndef CX_ORDINARY_SOURCE_H
#define CX_ORDINARY_SOURCE_H

#include "home.h"
#include "adapter-account.h"
#include "ordinary-network.h"

/* HTTP is accepted only on a literal loopback or private LAN service.
   IPv4 and IPv6 literals are supported; LAN transport also requires a
   separate, process-local user confirmation. */
static BOOL cx_ordinary_source_base(const WCHAR *input, WCHAR *base, DWORD cap) {
    DWORD i, start, hostEnd, n, port = 0;
    BOOL local;
    if (!input || !base || !(n = (DWORD)lstrlenW(input)) || n >= CX_HOME_ADAPTER_URL_CAP || n >= cap)
        return FALSE;
    local = n > 7 && CompareStringOrdinal(input, 7, L"http://", 7, TRUE) == CSTR_EQUAL;
    if (local) {
        if (cx_test_network(input) == CX_PUBLIC) return FALSE;
        start = 7;
    } else {
        start = 8;
        if (n <= start || CompareStringOrdinal(input, 8, L"https://", 8, TRUE) != CSTR_EQUAL) return FALSE;
    }
    for (i = start; i < n; ++i) {
        WCHAR ch = input[i];
        if (ch <= 32 || ch == 127 || ch == L'@' || ch == L'?' || ch == L'#' || ch == L'\\') return FALSE;
    }
    /* Keep bracketed IPv6 hosts intact before looking for the optional port. */
    hostEnd = start;
    if (input[start] == L'[') {
        hostEnd = start + 1;
        while (hostEnd < n && input[hostEnd] != L']') ++hostEnd;
        if (hostEnd >= n) return FALSE;
        ++hostEnd;
        if (hostEnd == start + 2) return FALSE;
    } else {
        while (hostEnd < n && input[hostEnd] != L':' && input[hostEnd] != L'/') ++hostEnd;
        if (hostEnd == start) return FALSE;
    }
    i = hostEnd;
    if (input[i] == L':') {
        if (local && input[i + 1] == L'0') return FALSE;
        for (++i; i < n && input[i] != L'/'; ++i) {
            if (input[i] < L'0' || input[i] > L'9') return FALSE;
            port = port * 10 + (input[i] - L'0');
            if (port > 65535) return FALSE;
        }
        if (!port) return FALSE;
    }
    if (input[i] && input[i] != L'/') return FALSE;
    if (!local) return cx_adapter_agreement_base(input, base, cap);
    if (7 + (hostEnd - start) + 12 >= cap) return FALSE;
    lstrcpyW(base, L"http://");
    CopyMemory(base + 7, input + start, (SIZE_T)(hostEnd - start) * sizeof(WCHAR));
    base[7 + (hostEnd - start)] = 0;
    if (port && port != 80) wsprintfW(base + 7 + (hostEnd - start), L":%u", port);
    return TRUE;
}

/* Strip the saved API path entirely. Only the validated HTTPS origin or
   explicit local HTTP exception can reach the system URL handler. */
static BOOL cx_ordinary_home_page(const WCHAR *saved, WCHAR *url, DWORD cap) {
    DWORD start, i;
    if (!cx_ordinary_source_base(saved, url, cap)) return FALSE;
    start = CompareStringOrdinal(url, 8, L"https://", 8, TRUE) == CSTR_EQUAL ? 8 : 7;
    for (i = start; url[i] && url[i] != L'/'; ++i) {
        WCHAR ch = url[i];
        if (!((ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') ||
            (ch >= L'0' && ch <= L'9') || ch == L'.' || ch == L'-' || ch == L':' ||
            ch == L'[' || ch == L']' || ch == L'%')) return FALSE;
    }
    if (i == start || i + 2 > cap) return FALSE;
    url[i] = L'/'; url[i + 1] = 0;
    return TRUE;
}

/* Editing an address must not carry an already unlocked credential field
   over to a service for which the device has not confirmed an agreement. */
static BOOL cx_ordinary_same_input(HWND field, const CX_HOME_CONFIG *saved) {
    WCHAR input[CX_HOME_ADAPTER_URL_CAP], current[CX_HOME_ADAPTER_URL_CAP], next[CX_HOME_ADAPTER_URL_CAP];
    int length = GetWindowTextLengthW(field);
    return length > 0 && length < (int)ARRAYSIZE(input)
        && GetWindowTextW(field, input, ARRAYSIZE(input)) == length
        && cx_ordinary_source_base(saved->adapterBaseUrl, current, ARRAYSIZE(current))
        && cx_ordinary_source_base(input, next, ARRAYSIZE(next))
        && CompareStringOrdinal(current, -1, next, -1, FALSE) == CSTR_EQUAL;
}

static void cx_ordinary_token_field(HWND field, BOOL allowed) {
    if (!allowed) {
        if (GetWindowTextLengthW(field)) SetWindowTextW(field, L"");
        /* An empty field can still undo a deletion from the old source. */
        SendMessageW(field, EM_EMPTYUNDOBUFFER, 0, 0);
    }
    EnableWindow(field, allowed);
}

/* NULL explicitly saves just the service address. Only an equivalent
   provider can keep a previously configured token. No network or file I/O. */
static BOOL cx_ordinary_source_apply(CX_HOME_CONFIG *config, const WCHAR *address, const WCHAR *token,
    WCHAR *error, DWORD errorCap) {
    WCHAR next[CX_HOME_ADAPTER_URL_CAP], previous[CX_HOME_ADAPTER_URL_CAP];
    const WCHAR *problem = NULL;
    BOOL same;
    if (!config || config->examTestPage || config->autoStartExam || config->scriptIdentity[0]) return FALSE;
    if (error && errorCap) error[0] = 0;
    if (!cx_ordinary_source_base(address, next, ARRAYSIZE(next))) {
        problem = L"请使用 HTTPS。";
    } else if (token && !cx_ordinary_personal_token(token)) {
        problem = L"请填写有效的个人访问令牌。";
    }
    if (!problem) {
        same = cx_ordinary_source_base(config->adapterBaseUrl, previous, ARRAYSIZE(previous))
            && CompareStringOrdinal(previous, -1, next, -1, FALSE) == CSTR_EQUAL;
        if (!same && token && CompareStringOrdinal(token, -1, config->apiKey, -1, FALSE) == CSTR_EQUAL) {
            problem = L"请使用当前服务签发的访问令牌。";
        } else {
            if (!same || token) {
                SecureZeroMemory(config->apiKey, sizeof(config->apiKey));
                if (token) lstrcpynW(config->apiKey, token, CX_HOME_API_KEY_CAP);
            }
            lstrcpynW(config->adapterBaseUrl, next, CX_HOME_ADAPTER_URL_CAP);
            return TRUE;
        }
    }
    if (error && errorCap) lstrcpynW(error, problem, (int)errorCap);
    return FALSE;
}
#endif
