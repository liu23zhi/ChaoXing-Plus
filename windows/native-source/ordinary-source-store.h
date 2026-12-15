#ifndef CX_ORDINARY_SOURCE_STORE_H
#define CX_ORDINARY_SOURCE_STORE_H

#include "ordinary-source.h"
#include "config-store.h"

/* A single UTF-8 line under the ordinary data directory. A missing final LF
   means an incomplete record, even if the truncated URL would still parse. */
typedef struct {
    WCHAR path[CX_OPTIONS_PATH_CAP];
    WCHAR base[CX_HOME_ADAPTER_URL_CAP];
    WCHAR temporary[CX_OPTIONS_PATH_CAP + 48];
    char line[CX_HOME_ADAPTER_URL_CAP * 3];
} CX_ORDINARY_SOURCE_FILE;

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
    DWORD i, length, attributes, extra = (DWORD)lstrlenW(suffix);
    if (extra + 2 >= cap) return FALSE;
    if (!options->dataDir[0]) return FALSE;
    length = GetFullPathNameW(options->dataDir, cap, path, NULL);
    if (length < 3 || length > cap - extra - 2 ||
        path[1] != L':' || path[2] != L'\\') return FALSE;
    if (path[length - 1] != L'\\') path[length++] = L'\\';
    lstrcpyW(path + length, suffix);
    /* A read must not create directories. Never follow a directory link. */
    for (i = 3; path[i]; ++i) if (path[i] == L'\\') {
        path[i] = 0;
        attributes = GetFileAttributesW(path);
        if (create && attributes == INVALID_FILE_ATTRIBUTES) {
            if (!CreateDirectoryW(path, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return FALSE;
            attributes = GetFileAttributesW(path);
        }
        path[i] = L'\\';
        if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)
            || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return FALSE;
    }
    return TRUE;
}

static BOOL cx_ordinary_source_path(const CX_OPTIONS *options, CX_ORDINARY_SOURCE_FILE *record, BOOL create) {
    return cx_ordinary_data_path(options, record->path, ARRAYSIZE(record->path),
        CX_HOST_DATA_SUBDIR L"\\ordinary-source.txt", create);
}

/* Return TRUE only if a valid saved address replaced the built-in default. */
static BOOL cx_ordinary_source_load(const CX_OPTIONS *options, CX_HOME_CONFIG *config) {
    CX_ORDINARY_SOURCE_FILE *record;
    BY_HANDLE_FILE_INFORMATION info;
    HANDLE file = INVALID_HANDLE_VALUE;
    DWORD size = 0;
    int chars;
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
        || info.nFileSizeHigh || info.nFileSizeLow < 10 || info.nFileSizeLow > sizeof(record->line)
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
done:
    if (record) HeapFree(GetProcessHeap(), 0, record);
    if (!ok && error && errorCap) lstrcpynW(error, problem, (int)errorCap);
    return ok;
}
#endif
