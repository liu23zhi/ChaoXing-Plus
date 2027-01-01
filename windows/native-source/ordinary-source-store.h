#ifndef CX_ORDINARY_SOURCE_STORE_H
#define CX_ORDINARY_SOURCE_STORE_H

#include <wincrypt.h>
#include "ordinary-source.h"
#include "ordinary-data.h"
#include "config-store.h"

/* A single UTF-8 line under the ordinary data directory. A missing final LF
   means an incomplete record, even if the truncated URL would still parse. */
typedef struct {
    WCHAR path[CX_OPTIONS_PATH_CAP];
    WCHAR base[CX_HOME_ADAPTER_URL_CAP];
    WCHAR temporary[CX_OPTIONS_PATH_CAP + 48];
    char line[CX_HOME_ADAPTER_URL_CAP * 3];
} CX_ORDINARY_SOURCE_FILE;

/* The token is stored separately from the address, encrypted for the current
   Windows user with DPAPI and bound to the canonical service origin. */
typedef struct {
    WCHAR path[CX_OPTIONS_PATH_CAP];
    WCHAR temporary[CX_OPTIONS_PATH_CAP + 48];
} CX_ORDINARY_CREDENTIAL_FILE;

#define CX_ORDINARY_CREDENTIAL_CAP 65536

typedef BOOL (WINAPI *CX_ORDINARY_PROTECT)(DATA_BLOB *, LPCWSTR, DATA_BLOB *, PVOID,
    CRYPTPROTECT_PROMPTSTRUCT *, DWORD, DATA_BLOB *);
typedef BOOL (WINAPI *CX_ORDINARY_UNPROTECT)(DATA_BLOB *, LPWSTR *, DATA_BLOB *, PVOID,
    CRYPTPROTECT_PROMPTSTRUCT *, DWORD, DATA_BLOB *);

static BOOL cx_ordinary_source_mode(const CX_OPTIONS *options, const CX_HOME_CONFIG *config) {
    return options && config && !options->silentScenario && !config->examTestPage && !config->autoStartExam
        && !config->scriptIdentity[0] && !config->verifiedExam.token[0] && !config->diagnosticScriptInput[0];
}

static BOOL cx_ordinary_source_unspecified(const CX_OPTIONS *options) {
    /* Startup settings have already been merged. Presence (even an empty
       string) takes precedence. Never borrow a saved host for a startup key. */
    static const char mask[] = "{\"common.settings.tiku-adapter.baseurl\":null,"
        "\"common.settings.tiku-adapter.key\":null}";
    DWORD length = options->sharedSettingsLength, selected = 0, cap;
    char *json;
    BOOL unset;
    if (!length) return TRUE;
    if (length > CX_OPTIONS_JSON_CAP - 3) return FALSE;
    cap = length + 3;
    json = (char *)HeapAlloc(GetProcessHeap(), 0, 2 * cap);
    if (!json) return FALSE;
    json[0] = '{';
    CopyMemory(json + 1, options->sharedSettingsJson, length);
    json[length + 1] = '}';
    json[length + 2] = 0;
    unset = cx_config_select_settings(json, length + 2, mask, sizeof(mask) - 1, json + cap, cap,
        &selected, NULL, 0) && selected == 2; /* {} */
    SecureZeroMemory(json, 2 * cap);
    HeapFree(GetProcessHeap(), 0, json);
    return unset;
}

static BOOL cx_ordinary_data_path(const CX_OPTIONS *options, WCHAR *path, DWORD cap,
    const WCHAR *suffix, BOOL create) {
    return cx_ordinary_child(cx_ordinary_configured_root(options), suffix, path, cap, FALSE, create);
}

static BOOL cx_ordinary_source_path(const CX_OPTIONS *options, CX_ORDINARY_SOURCE_FILE *record, BOOL create) {
    return cx_ordinary_data_path(options, record->path, ARRAYSIZE(record->path),
        CX_ORDINARY_PROVIDER, create);
}

static BOOL cx_ordinary_credential_path(const CX_OPTIONS *options, CX_ORDINARY_CREDENTIAL_FILE *record, BOOL create) {
    return cx_ordinary_data_path(options, record->path, ARRAYSIZE(record->path),
        CX_ORDINARY_CREDENTIAL, create);
}

static BOOL cx_ordinary_credential_encrypt(const WCHAR *base, const WCHAR *token,
    BYTE **out, DWORD *outLength) {
    static const char header[] = "v1\n";
    static const char entropyText[] = "CXPlus.Ordinary.Credential.v1";
    DATA_BLOB input, entropy, cipher = {0};
    HMODULE crypt = NULL;
    CX_ORDINARY_PROTECT protect;
    char *plain = NULL;
    DWORD total = 0, at = 0;
    int baseBytes, tokenBytes;
    BOOL ok = FALSE;
    if (!base || !token || !out || !outLength) return FALSE;
    *out = NULL;
    *outLength = 0;
    baseBytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, base, -1, NULL, 0, NULL, NULL);
    tokenBytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, token, -1, NULL, 0, NULL, NULL);
    if (baseBytes <= 1 || tokenBytes <= 1) goto done;
    total = (DWORD)((sizeof(header) - 1) + (baseBytes - 1) + 1 + (tokenBytes - 1) + 1);
    plain = (char *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)total + 1);
    if (!plain) goto done;
    CopyMemory(plain, header, sizeof(header) - 1);
    at = (DWORD)(sizeof(header) - 1);
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, base, lstrlenW(base),
            plain + at, (int)(total - at), NULL, NULL) != baseBytes - 1) goto done;
    at += (DWORD)(baseBytes - 1);
    plain[at++] = '\n';
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, token, lstrlenW(token),
            plain + at, (int)(total - at), NULL, NULL) != tokenBytes - 1) goto done;
    at += (DWORD)(tokenBytes - 1);
    plain[at++] = '\n';
    if (at != total) goto done;
    input.cbData = total;
    input.pbData = (BYTE *)plain;
    entropy.cbData = (DWORD)(sizeof(entropyText) - 1);
    entropy.pbData = (BYTE *)entropyText;
    crypt = LoadLibraryW(L"crypt32.dll");
    if (!crypt) goto done;
    protect = (CX_ORDINARY_PROTECT)GetProcAddress(crypt, "CryptProtectData");
    if (!protect || !protect(&input, NULL, &entropy, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &cipher)
        || !cipher.pbData || !cipher.cbData) goto done;
    *out = (BYTE *)HeapAlloc(GetProcessHeap(), 0, cipher.cbData);
    if (!*out) goto done;
    CopyMemory(*out, cipher.pbData, cipher.cbData);
    *outLength = cipher.cbData;
    ok = TRUE;
done:
    if (cipher.pbData) {
        SecureZeroMemory(cipher.pbData, cipher.cbData);
        LocalFree(cipher.pbData);
    }
    if (plain) {
        SecureZeroMemory(plain, total);
        HeapFree(GetProcessHeap(), 0, plain);
    }
    if (crypt) FreeLibrary(crypt);
    if (!ok && out && *out) {
        SecureZeroMemory(*out, *outLength);
        HeapFree(GetProcessHeap(), 0, *out);
        *out = NULL;
        *outLength = 0;
    }
    return ok;
}

static BOOL cx_ordinary_credential_decrypt(const BYTE *cipherBytes, DWORD cipherLength,
    const WCHAR *expectedBase, WCHAR *tokenOut, DWORD tokenCap) {
    static const char entropyText[] = "CXPlus.Ordinary.Credential.v1";
    DATA_BLOB input, entropy, clear = {0};
    HMODULE crypt = NULL;
    CX_ORDINARY_UNPROTECT unprotect;
    WCHAR *wide = NULL, baseBuf[CX_HOME_ADAPTER_URL_CAP], normalized[CX_HOME_ADAPTER_URL_CAP];
    int chars = 0;
    DWORD i, baseStart, tokenStart, baseLength, tokenLength;
    BOOL ok = FALSE;
    if (!cipherBytes || !cipherLength || !expectedBase || !expectedBase[0] || !tokenOut || tokenCap < 2)
        return FALSE;
    input.cbData = cipherLength;
    input.pbData = (BYTE *)cipherBytes;
    entropy.cbData = (DWORD)(sizeof(entropyText) - 1);
    entropy.pbData = (BYTE *)entropyText;
    crypt = LoadLibraryW(L"crypt32.dll");
    if (!crypt) goto done;
    unprotect = (CX_ORDINARY_UNPROTECT)GetProcAddress(crypt, "CryptUnprotectData");
    if (!unprotect || !unprotect(&input, NULL, &entropy, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &clear)
        || !clear.pbData || clear.cbData < 5) goto done;
    if (clear.pbData[0] != 'v' || clear.pbData[1] != '1' || clear.pbData[2] != '\n') goto done;
    chars = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)clear.pbData,
        (int)clear.cbData, NULL, 0);
    if (chars <= 0) goto done;
    wide = (WCHAR *)HeapAlloc(GetProcessHeap(), 0, ((SIZE_T)chars + 1) * sizeof(WCHAR));
    if (!wide) goto done;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)clear.pbData,
            (int)clear.cbData, wide, chars) != chars) goto done;
    wide[chars] = 0;
    if (lstrlenW(wide) != chars) goto done;
    baseStart = 3;
    i = baseStart;
    while (i < (DWORD)chars && wide[i] != L'\n') ++i;
    if (i == baseStart || i >= (DWORD)chars) goto done;
    baseLength = i - baseStart;
    if (baseLength >= CX_HOME_ADAPTER_URL_CAP) goto done;
    CopyMemory(baseBuf, wide + baseStart, (SIZE_T)baseLength * sizeof(WCHAR));
    baseBuf[baseLength] = 0;
    if (!cx_ordinary_source_base(baseBuf, normalized, ARRAYSIZE(normalized))
        || CompareStringOrdinal(normalized, -1, expectedBase, -1, FALSE) != CSTR_EQUAL) goto done;
    tokenStart = i + 1;
    i = tokenStart;
    while (i < (DWORD)chars && wide[i] != L'\n') ++i;
    if (i == tokenStart || i != (DWORD)chars - 1) goto done;
    tokenLength = i - tokenStart;
    if (!tokenLength || tokenLength + 1 > tokenCap) goto done;
    CopyMemory(tokenOut, wide + tokenStart, (SIZE_T)tokenLength * sizeof(WCHAR));
    tokenOut[tokenLength] = 0;
    if (!cx_ordinary_personal_token(tokenOut)) goto done;
    ok = TRUE;
done:
    if (wide) {
        SecureZeroMemory(wide, ((SIZE_T)chars + 1) * sizeof(WCHAR));
        HeapFree(GetProcessHeap(), 0, wide);
    }
    if (clear.pbData) {
        SecureZeroMemory(clear.pbData, clear.cbData);
        LocalFree(clear.pbData);
    }
    if (crypt) FreeLibrary(crypt);
    if (!ok && tokenOut && tokenCap) SecureZeroMemory(tokenOut, tokenCap * sizeof(WCHAR));
    return ok;
}

static BOOL cx_ordinary_credential_load(const CX_OPTIONS *options, CX_HOME_CONFIG *config) {
    CX_ORDINARY_CREDENTIAL_FILE *record = NULL;
    BY_HANDLE_FILE_INFORMATION info;
    HANDLE file = INVALID_HANDLE_VALUE;
    BYTE *cipher = NULL;
    WCHAR *token = NULL;
    DWORD size = 0, got = 0;
    BOOL ok = FALSE;
    if (!options || !config || !config->adapterBaseUrl[0] || options->noDiskWrite || options->executionModeMemory)
        return FALSE;
    record = (CX_ORDINARY_CREDENTIAL_FILE *)HeapAlloc(GetProcessHeap(), 0, sizeof(*record));
    token = (WCHAR *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_HOME_API_KEY_CAP * sizeof(WCHAR));
    if (!record || !token) goto done;
    if (!cx_ordinary_credential_path(options, record, FALSE)) goto done;
    file = CreateFileW(record->path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (file == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(file, &info)
        || (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
        || info.nNumberOfLinks != 1 || info.nFileSizeHigh || !info.nFileSizeLow
        || info.nFileSizeLow > CX_ORDINARY_CREDENTIAL_CAP) goto done;
    size = info.nFileSizeLow;
    cipher = (BYTE *)HeapAlloc(GetProcessHeap(), 0, size);
    if (!cipher || !ReadFile(file, cipher, size, &got, NULL) || got != size) goto done;
    if (!cx_ordinary_credential_decrypt(cipher, size, config->adapterBaseUrl, token, CX_HOME_API_KEY_CAP)) goto done;
    lstrcpynW(config->apiKey, token, CX_HOME_API_KEY_CAP);
    ok = TRUE;
done:
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (cipher) {
        SecureZeroMemory(cipher, size);
        HeapFree(GetProcessHeap(), 0, cipher);
    }
    if (token) {
        SecureZeroMemory(token, CX_HOME_API_KEY_CAP * sizeof(WCHAR));
        HeapFree(GetProcessHeap(), 0, token);
    }
    if (record) HeapFree(GetProcessHeap(), 0, record);
    return ok;
}

static BOOL cx_ordinary_credential_save(const CX_OPTIONS *options, const WCHAR *base,
    const WCHAR *token, WCHAR *error, DWORD errorCap) {
    CX_ORDINARY_CREDENTIAL_FILE *record = NULL;
    WCHAR normalized[CX_HOME_ADAPTER_URL_CAP];
    BYTE *cipher = NULL;
    DWORD cipherLength = 0, written = 0;
    HANDLE file = INVALID_HANDLE_VALUE;
    BOOL ok = FALSE;
    int attempt;
    if (error && errorCap) error[0] = 0;
    if (!options || !base || !*base) return FALSE;
    if (options->noDiskWrite || options->executionModeMemory) return TRUE;
    if (!cx_ordinary_source_base(base, normalized, ARRAYSIZE(normalized))) {
        if (error && errorCap) lstrcpynW(error, L"服务器地址无效，无法保存访问令牌。", (int)errorCap);
        return FALSE;
    }
    record = (CX_ORDINARY_CREDENTIAL_FILE *)HeapAlloc(GetProcessHeap(), 0, sizeof(*record));
    if (!record) {
        if (error && errorCap) lstrcpynW(error, L"保存访问令牌内存不足。", (int)errorCap);
        return FALSE;
    }
    if (!cx_ordinary_credential_path(options, record, token && token[0])) {
        if (error && errorCap) lstrcpynW(error, L"无法保存访问令牌，请检查数据目录及写入权限。", (int)errorCap);
        goto done;
    }
    if (!token || !token[0]) {
        if (!DeleteFileW(record->path)) {
            DWORD code = GetLastError();
            if (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND) {
                if (error && errorCap) lstrcpynW(error, L"无法删除本地保存的访问令牌。", (int)errorCap);
                goto done;
            }
        }
        ok = TRUE;
        goto done;
    }
    if (!cx_ordinary_personal_token(token)) {
        if (error && errorCap) lstrcpynW(error, L"个人访问令牌无效，未保存。", (int)errorCap);
        goto done;
    }
    if (!cx_ordinary_credential_encrypt(normalized, token, &cipher, &cipherLength)) {
        if (error && errorCap) lstrcpynW(error, L"无法加密保存访问令牌。", (int)errorCap);
        goto done;
    }
    lstrcpyW(record->temporary, record->path);
    wsprintfW(record->temporary + lstrlenW(record->path), L".%u.%u.%u.tmp",
        GetCurrentProcessId(), GetCurrentThreadId(), GetTickCount());
    for (attempt = 0; attempt < 5 && !ok; ++attempt) {
        DWORD code;
        file = CreateFileW(record->temporary, GENERIC_WRITE, 0, NULL, CREATE_NEW,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        if (file == INVALID_HANDLE_VALUE) {
            code = GetLastError();
            if ((code == ERROR_SHARING_VIOLATION || code == ERROR_LOCK_VIOLATION) && attempt < 4) {
                Sleep(50);
                continue;
            }
            break;
        }
        ok = WriteFile(file, cipher, cipherLength, &written, NULL) && written == cipherLength
            && FlushFileBuffers(file);
        if (!CloseHandle(file)) ok = FALSE;
        if (ok) ok = MoveFileExW(record->temporary, record->path,
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        if (!ok) {
            code = GetLastError();
            DeleteFileW(record->temporary);
            if ((code == ERROR_SHARING_VIOLATION || code == ERROR_LOCK_VIOLATION) && attempt < 4) {
                Sleep(50);
                continue;
            }
        }
    }
    if (!ok && error && errorCap)
        lstrcpynW(error, L"无法保存访问令牌，请检查数据目录及写入权限。", (int)errorCap);
done:
    if (cipher) {
        SecureZeroMemory(cipher, cipherLength);
        HeapFree(GetProcessHeap(), 0, cipher);
    }
    if (record) HeapFree(GetProcessHeap(), 0, record);
    return ok;
}

/* Return TRUE only if a valid saved address replaced the built-in default. */
static BOOL cx_ordinary_source_load(const CX_OPTIONS *options, CX_HOME_CONFIG *config) {
    CX_ORDINARY_SOURCE_FILE *record;
    BY_HANDLE_FILE_INFORMATION info;
    HANDLE file = INVALID_HANDLE_VALUE;
    DWORD size = 0;
    int chars = 0;
    BOOL restored = FALSE;
    if (!cx_ordinary_source_mode(options, config) || options->noDiskWrite || options->executionModeMemory ||
        config->apiKey[0] || (config->adapterBaseUrl[0] && lstrcmpW(config->adapterBaseUrl, CX_HOME_DEFAULT_URL))
        || !cx_ordinary_source_unspecified(options)) return FALSE;
    record = (CX_ORDINARY_SOURCE_FILE *)HeapAlloc(GetProcessHeap(), 0, sizeof(*record));
    if (!record) return FALSE;
    if (!cx_ordinary_source_path(options, record, FALSE)) goto done;
    file = CreateFileW(record->path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL,
        OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (file == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(file, &info)
        || (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
        || info.nNumberOfLinks != 1 || info.nFileSizeHigh || info.nFileSizeLow < 10 || info.nFileSizeLow > sizeof(record->line)
        || !ReadFile(file, record->line, info.nFileSizeLow, &size, NULL) || size != info.nFileSizeLow
        || record->line[size - 1] != '\n') goto done;
    chars = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, record->line, (int)size - 1,
        record->temporary, CX_HOME_ADAPTER_URL_CAP - 1);
    if (!chars) goto done;
    record->temporary[chars] = 0;
    if (lstrlenW(record->temporary) != chars ||
        !cx_ordinary_source_base(record->temporary, record->base, ARRAYSIZE(record->base)) ||
        CompareStringOrdinal(record->temporary, -1, record->base, -1, FALSE) != CSTR_EQUAL) goto done;
    lstrcpyW(config->adapterBaseUrl, record->base);
    restored = TRUE;
    (void)cx_ordinary_credential_load(options, config);
done:
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    HeapFree(GetProcessHeap(), 0, record);
    return restored;
}

static BOOL cx_ordinary_source_save(const CX_OPTIONS *options, const CX_HOME_CONFIG *config,
    WCHAR *error, DWORD errorCap) {
    CX_ORDINARY_SOURCE_FILE *record = NULL;
    const WCHAR *problem = L"仅普通多浏览器模式可保存服务器地址。";
    HANDLE file;
    DWORD length, written = 0;
    BOOL ok = FALSE;
    if (error && errorCap) error[0] = 0;
    if (!cx_ordinary_source_mode(options, config)) goto done;
    if (options->noDiskWrite || options->executionModeMemory) return TRUE;
    if (config->apiKey[0] && !cx_ordinary_personal_token(config->apiKey)) {
        problem = L"个人访问令牌无效，未保存。";
        goto done;
    }
    problem = L"无法保存服务器地址，请检查数据目录及写入权限。";
    record = (CX_ORDINARY_SOURCE_FILE *)HeapAlloc(GetProcessHeap(), 0, sizeof(*record));
    if (!record) goto done;
    if (!cx_ordinary_source_base(config->adapterBaseUrl, record->base, ARRAYSIZE(record->base))) {
        problem = L"服务器地址无效，无法保存。";
        goto done;
    }
    length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, record->base, lstrlenW(record->base),
        record->line, sizeof(record->line) - 1, NULL, NULL);
    if (!length || !cx_ordinary_source_path(options, record, TRUE)) goto done;
    record->line[length++] = '\n';
    lstrcpyW(record->temporary, record->path);
    wsprintfW(record->temporary + lstrlenW(record->path), L".%u.%u.%u.tmp",
        GetCurrentProcessId(), GetCurrentThreadId(), GetTickCount());
    file = CreateFileW(record->temporary, GENERIC_WRITE, 0, NULL, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (file == INVALID_HANDLE_VALUE) goto done;
    ok = WriteFile(file, record->line, length, &written, NULL) && written == length && FlushFileBuffers(file);
    if (!CloseHandle(file)) ok = FALSE;
    if (ok) ok = MoveFileExW(record->temporary, record->path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok) DeleteFileW(record->temporary);
    if (ok) ok = cx_ordinary_credential_save(options, record->base, config->apiKey, error, errorCap);
done:
    if (record) HeapFree(GetProcessHeap(), 0, record);
    if (!ok && error && errorCap && !error[0]) lstrcpynW(error, problem, (int)errorCap);
    return ok;
}
#endif
