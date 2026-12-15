#ifndef CX_ORDINARY_SOURCE_H
#define CX_ORDINARY_SOURCE_H

#include "home.h"
#include "adapter-account.h"

/* This is the editable, ordinary Windows provider. The HTTP exception is
   restricted to an explicit local address for device-only agreements.
   Authenticated native requests still use cx_adapter_agreement_base. */
static BOOL cx_ordinary_source_base(const WCHAR *input, WCHAR *base, DWORD cap) {
    static const WCHAR loopback[] = L"http://127.0.0.1";
    DWORD i, start, n, port = 0;
    BOOL local;
    if (!input || !base || !(n = (DWORD)lstrlenW(input)) || n >= CX_HOME_ADAPTER_URL_CAP || n >= cap)
        return FALSE;
    local = n >= ARRAYSIZE(loopback) - 1 &&
        CompareStringOrdinal(input, ARRAYSIZE(loopback) - 1, loopback, ARRAYSIZE(loopback) - 1, TRUE) == CSTR_EQUAL;
    start = local ? ARRAYSIZE(loopback) - 1 : 8;
    if (local) {
        if (input[start] && input[start] != L'/' && input[start] != L':') return FALSE;
    } else if (n <= start || CompareStringOrdinal(input, 8, L"https://", 8, TRUE) != CSTR_EQUAL) {
        return FALSE;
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
        for (++i; i < n && input[i] != L'/'; ++i) {
            if (input[i] < L'0' || input[i] > L'9') return FALSE;
            port = port * 10 + (input[i] - L'0');
            if (port > 65535) return FALSE;
        }
        if (!port) return FALSE;
    }
    if (input[i] && input[i] != L'/') return FALSE;
    if (!local) return cx_adapter_agreement_base(input, base, cap);
    while (n && input[n - 1] == L'/') --n;
    if (n > i) {
        const WCHAR *suffix = input + i;
        if (!((n - i == 4 && CompareStringOrdinal(suffix, 4, L"/api", 4, TRUE) == CSTR_EQUAL) ||
              (n - i == 16 && CompareStringOrdinal(suffix, 16, L"/adapter-service", 16, TRUE) == CSTR_EQUAL))) return FALSE;
    }
    lstrcpyW(base, loopback);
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

static BOOL cx_ordinary_personal_token(const WCHAR *token) {
    DWORD i;
    if (!token || token[0] != L't' || token[1] != L'k' || token[2] != L'_' || !token[3]) return FALSE;
    for (i = 3; token[i]; ++i) {
        if (i >= CX_HOME_API_KEY_CAP - 1 || token[i] <= 32 || token[i] > 126) return FALSE;
    }
    return TRUE;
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
        problem = L"请使用有效的 HTTPS 服务地址。本机测试可使用 http://127.0.0.1 加端口。";
    } else if (token && !cx_ordinary_personal_token(token)) {
        problem = L"请填写有效的个人访问令牌。";
    } else if (token && CompareStringOrdinal(next, 8, L"https://", 8, TRUE) != CSTR_EQUAL) {
        problem = L"本机 HTTP 可以查看和签署用户协议。使用访问令牌需要 HTTPS。";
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
