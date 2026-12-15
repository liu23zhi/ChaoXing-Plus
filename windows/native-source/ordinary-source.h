#ifndef CX_ORDINARY_SOURCE_H
#define CX_ORDINARY_SOURCE_H

#include "home.h"
#include "adapter-account.h"
#include "ordinary-network.h"

/* HTTP is accepted only on a literal loopback or RFC 1918 service.
   LAN transport also requires a separate, process-local user confirmation. */
static BOOL cx_ordinary_source_base(const WCHAR *input, WCHAR *base, DWORD cap) {
    DWORD i, start, n, port = 0;
    BOOL local;
    if (!input || !base || !(n = (DWORD)lstrlenW(input)) || n >= CX_HOME_ADAPTER_URL_CAP || n >= cap)
        return FALSE;
    local = n > 7 && CompareStringOrdinal(input, 7, L"http://", 7, TRUE) == CSTR_EQUAL;
    if (local) {
        if (cx_test_network(input) == CX_PUBLIC) return FALSE;
        for (start = 7; input[start] && input[start] != L':' && input[start] != L'/'; ++start) { }
    } else {
        start = 8;
        if (n <= start || CompareStringOrdinal(input, 8, L"https://", 8, TRUE) != CSTR_EQUAL) return FALSE;
    }
    for (i = start; i < n; ++i) {
        WCHAR ch = input[i];
        if (ch <= 32 || ch == 127 || ch == L'@' || ch == L'?' || ch == L'#' || ch == L'\\') return FALSE;
    }
    /* Check the literal port before WinHttpCrackUrl narrows it to WORD. */
    i = start;
    if (!local) {
        if (input[i] == L'[') {
            while (i < n && input[i] != L']') ++i;
            if (i >= n) return FALSE;
            ++i;
        } else {
            while (i < n && input[i] != L'/' && input[i] != L':') ++i;
        }
        if (i == start) return FALSE;
    }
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
    lstrcpyW(base, L"http://");
    lstrcpynW(base + 7, input + 7, (int)start - 7 + 1);
    if (port && port != 80) wsprintfW(base + start, L":%u", port);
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
            ch == L'[' || ch == L']')) return FALSE;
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
        problem = L"请使用 HTTPS，或填写回环、局域网私有 IPv4 测试地址。";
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
