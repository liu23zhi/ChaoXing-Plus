/* The fixture owns this temporary data directory. No account or network I/O. */
#include "../ordinary-source-store.h"

static BOOL ordinary_source_test_write(const WCHAR *path, const char *bytes, DWORD length) {
    DWORD written;
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    BOOL ok;
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    ok = WriteFile(file, bytes, length, &written, NULL) && written == length;
    CloseHandle(file);
    return ok;
}

static BOOL ordinary_source_test_contains(const BYTE *data, DWORD length, const char *needle) {
    DWORD n = needle ? (DWORD)lstrlenA(needle) : 0, i, k;
    if (!n || length < n) return FALSE;
    for (i = 0; i + n <= length; ++i) {
        for (k = 0; k < n && data[i + k] == (BYTE)needle[k]; ++k) { }
        if (k == n) return TRUE;
    }
    return FALSE;
}

static void ordinary_source_store_tests(void) {
    static CX_OPTIONS options;
    static CX_HOME_CONFIG config;
    static CX_ORDINARY_SOURCE_FILE address;
    static CX_ORDINARY_CREDENTIAL_FILE credential;
    static const WCHAR local[] = L"http://127.0.0.1:18060";
    static const WCHAR remote[] = L"https://owned.example.invalid/sub";
    static const WCHAR token[] = L"tk_fixture_saved_token_0123456789";
    static const char line[] = "http://127.0.0.1:18060\n";
    static const char remoteLine[] = "https://owned.example.invalid/sub\n";
    static const char embedded[] = "https://owned.example.invalid\0other\n";
    static const char invalidUtf8[] = "https://owned.example.invalid/\xff\n";
    static const char *overrides[] = {
        "{\"settings\":{\"common.settings.tiku-adapter.baseurl\":\"https://tiku.zelly.cn/\"}}",
        "{\"settings\":{\"common.settings.tiku-adapter.baseurl\":\"\"}}",
        "{\"settings\":{\"common.settings.tiku-adapter.key\":\"tk_fixture\"}}",
        "{\"settings\":{\"common.settings.tiku-adapter.key\":\"\"}}",
        "{\"settings\":{\"common.settings.tiku-adapter.\\u006bey\":\"tk_fixture\"}}"
    };
    static const char unrelated[] = "{\"settings\":{\"common.settings.windows-panel-width\":520}}";
    WCHAR temp[MAX_PATH + 1], dir[MAX_PATH + 1], folder[CX_OPTIONS_PATH_CAP], path[CX_OPTIONS_PATH_CAP], error[160];
    char raw[sizeof(line)];
    BYTE cipher[4096];
    DWORD n, i, cipherLength = 0;
    HANDLE file;
    BOOL ok;
    cx_options_init(&options);
    n = GetModuleFileNameW(NULL, path, ARRAYSIZE(path));
    if (!n || n >= ARRAYSIZE(path) - 64) ExitProcess(7);
    while (n && path[n-1] != L'\\') --n;
    lstrcpyW(path + n, L"chaoxing_plus_data\\settings\\server.txt");
    check(n && cx_ordinary_source_path(&options, &address, FALSE) && !lstrcmpiW(path, address.path),
        "even before the home opens, address storage uses the EXE directory by default");
    n = GetTempPathW(ARRAYSIZE(temp), temp);
    if (!n || n >= ARRAYSIZE(temp) || !GetTempFileNameW(temp, L"cxs", 0, dir) ||
        !DeleteFileW(dir) || !CreateDirectoryW(dir, NULL)) {
        check(FALSE, "create private ordinary address fixture");
        return;
    }
    lstrcpyW(folder, dir);
    lstrcatW(folder, L"\\settings");
    lstrcpyW(path, folder);
    lstrcatW(path, L"\\server.txt");
    cx_options_init(&options);
    options.dataDirSet = TRUE; lstrcpyW(options.dataDir, dir);
    check(cx_ordinary_credential_path(&options, &credential, FALSE),
        "credential storage path resolves independently");
    {
        WCHAR expected[CX_OPTIONS_PATH_CAP];
        lstrcpyW(expected, folder); lstrcatW(expected, L"\\token.dpapi");
        check(!lstrcmpiW(credential.path, expected), "credential file lives beside the address record");
    }
    ZeroMemory(&config, sizeof(config));
    lstrcpyW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL);
    check(!cx_ordinary_source_load(&options, &config) && GetFileAttributesW(folder) == INVALID_FILE_ATTRIBUTES,
        "first ordinary address read does not create files or directories");
    lstrcpyW(config.adapterBaseUrl, L"http://127.0.0.1:18060///");
    lstrcpyW(config.apiKey, token);
    check(cx_ordinary_source_save(&options, &config, error, ARRAYSIZE(error)) && !error[0],
        "address and encrypted token save for the local test provider");
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    ok = file != INVALID_HANDLE_VALUE && ReadFile(file, raw, sizeof(raw), &n, NULL) && n == sizeof(line) - 1;
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (ok) raw[n] = 0;
    check(ok && !lstrcmpA(raw, line), "address file stores only the canonical address");
    file = CreateFileW(credential.path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    cipherLength = file != INVALID_HANDLE_VALUE &&
        GetFileSize(file, NULL) <= sizeof(cipher) &&
        ReadFile(file, cipher, sizeof(cipher), &cipherLength, NULL) ? cipherLength : 0;
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    check(cipherLength > 64 && !ordinary_source_test_contains(cipher, cipherLength,
            "tk_fixture_saved_token_0123456789") && !ordinary_source_test_contains(cipher, cipherLength, "127.0.0.1"),
        "credential file is encrypted and does not expose the token or service address");
    SecureZeroMemory(cipher, sizeof(cipher));

    lstrcpyW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL);
    SecureZeroMemory(config.apiKey, sizeof(config.apiKey));
    check(cx_ordinary_source_load(&options, &config) && !lstrcmpW(config.adapterBaseUrl, local)
        && !lstrcmpW(config.apiKey, token),
        "a fresh ordinary configuration restores the saved address and encrypted token");

    lstrcpyW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL);
    lstrcpyW(config.apiKey, L"tk_memory_only");
    check(!cx_ordinary_source_load(&options, &config) && !lstrcmpW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL)
        && !lstrcmpW(config.apiKey, L"tk_memory_only"),
        "an in-memory access token cannot inherit a saved address or replace itself");
    ZeroMemory(&config, sizeof(config));
    for (i = 0; i < ARRAYSIZE(overrides); ++i) {
        cx_options_init(&options);
        options.dataDirSet = TRUE; lstrcpyW(options.dataDir, dir);
        lstrcpyW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL);
        check(cx_options_apply_json_utf8(&options, overrides[i], lstrlenA(overrides[i]), error, ARRAYSIZE(error))
            && !cx_ordinary_source_load(&options, &config) && !lstrcmpW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL)
            && !config.apiKey[0],
            "startup provider or token settings take precedence, including explicitly empty values");
    }
    cx_options_init(&options);
    options.dataDirSet = TRUE; lstrcpyW(options.dataDir, dir);
    check(cx_options_apply_json_utf8(&options, unrelated, sizeof(unrelated) - 1, error, ARRAYSIZE(error))
        && cx_ordinary_source_load(&options, &config) && !lstrcmpW(config.adapterBaseUrl, local)
        && !lstrcmpW(config.apiKey, token),
        "a fresh ordinary configuration restores both the address and encrypted credential");
    lstrcpyW(config.adapterBaseUrl, remote);
    check(!cx_ordinary_source_load(&options, &config) && !lstrcmpW(config.adapterBaseUrl, remote),
        "a directly supplied provider keeps its own address");

    options.noDiskWrite = TRUE;
    lstrcpyW(config.adapterBaseUrl, local); lstrcpyW(config.apiKey, L"tk_skip_disk_write");
    check(cx_ordinary_source_save(&options, &config, error, ARRAYSIZE(error)), "in-memory change needs no file");
    lstrcpyW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL); SecureZeroMemory(config.apiKey, sizeof(config.apiKey));
    check(!cx_ordinary_source_load(&options, &config), "no-disk mode never imports the ordinary credential");
    options.noDiskWrite = FALSE;
    check(cx_ordinary_source_load(&options, &config) && !lstrcmpW(config.apiKey, token),
        "no-disk save leaves the prior encrypted token intact");
    config.examTestPage = TRUE;
    check(!cx_ordinary_source_load(&options, &config) && !cx_ordinary_source_save(&options, &config, error, ARRAYSIZE(error)),
        "an exam page cannot read or replace ordinary preferences");
    config.examTestPage = FALSE;
    config.autoStartExam = TRUE;
    check(!cx_ordinary_source_load(&options, &config) && !cx_ordinary_source_save(&options, &config, error, ARRAYSIZE(error)),
        "an automatic exam start cannot read or replace ordinary preferences");
    config.autoStartExam = FALSE;
    lstrcpyW(config.scriptIdentity, L"fixture");
    check(!cx_ordinary_source_load(&options, &config) && !cx_ordinary_source_save(&options, &config, error, ARRAYSIZE(error)),
        "a managed script cannot read or replace ordinary preferences");
    config.scriptIdentity[0] = 0;
    lstrcpyW(config.adapterBaseUrl, L"https://invalid.example.invalid/?key=fixture");
    check(!cx_ordinary_source_save(&options, &config, error, ARRAYSIZE(error)) && error[0],
        "invalid addresses report failure before replacing a valid preference");
    lstrcpyW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL); SecureZeroMemory(config.apiKey, sizeof(config.apiKey));
    check(cx_ordinary_source_load(&options, &config) && !lstrcmpW(config.adapterBaseUrl, local)
        && !lstrcmpW(config.apiKey, token),
        "failed changes preserve the saved address and token");
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    lstrcpyW(config.adapterBaseUrl, remote);
    ok = file != INVALID_HANDLE_VALUE && !cx_ordinary_source_save(&options, &config, error, ARRAYSIZE(error)) && error[0];
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    lstrcpyW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL); SecureZeroMemory(config.apiKey, sizeof(config.apiKey));
    check(ok && cx_ordinary_source_load(&options, &config) && !lstrcmpW(config.adapterBaseUrl, local)
        && !lstrcmpW(config.apiKey, token),
        "a locked address reports an error and keeps the prior address and token");
    lstrcpyW(config.adapterBaseUrl, L"https://OWNED.example.invalid:443/sub/");
    ok = cx_ordinary_source_save(&options, &config, error, ARRAYSIZE(error));
    lstrcpyW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL); SecureZeroMemory(config.apiKey, sizeof(config.apiKey));
    check(ok && cx_ordinary_source_load(&options, &config) && !lstrcmpW(config.adapterBaseUrl, remote)
        && !lstrcmpW(config.apiKey, token),
        "a subsequent save atomically replaces the normalized address and bound token");
    lstrcpyW(config.adapterBaseUrl, local); lstrcpyW(config.apiKey, L"tk_other_source_token");
    check(cx_ordinary_source_save(&options, &config, error, ARRAYSIZE(error))
        && cx_ordinary_credential_load(&options, &config),
        "a token updated for a new source can be loaded for that source");
    lstrcpyW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL);
    check(!cx_ordinary_credential_load(&options, &config),
        "a token encrypted for another service cannot be read for a different source");

    lstrcpyW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL); SecureZeroMemory(config.apiKey, sizeof(config.apiKey));
    ok = ordinary_source_test_write(path, line, sizeof(line) - 2) && !cx_ordinary_source_load(&options, &config)
        && !config.apiKey[0] && ordinary_source_test_write(path, embedded, sizeof(embedded) - 1)
        && !cx_ordinary_source_load(&options, &config) && !config.apiKey[0]
        && ordinary_source_test_write(path, invalidUtf8, sizeof(invalidUtf8) - 1)
        && !cx_ordinary_source_load(&options, &config) && !config.apiKey[0]
        && ordinary_source_test_write(path, "x", 1) && !cx_ordinary_source_load(&options, &config)
        && !config.apiKey[0] && !lstrcmpW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL);
    check(ok, "partial records and embedded NULs cannot restore address or credential");
    lstrcpyW(config.adapterBaseUrl, local); SecureZeroMemory(config.apiKey, sizeof(config.apiKey));
    check(cx_ordinary_source_save(&options, &config, error, ARRAYSIZE(error)) && !config.apiKey[0],
        "saving a service without a token removes the old credential");
    check(GetFileAttributesW(credential.path) == INVALID_FILE_ATTRIBUTES,
        "removing the token deletes the encrypted credential file");
    lstrcpyW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL);
    check(cx_ordinary_source_load(&options, &config) && !lstrcmpW(config.adapterBaseUrl, local) && !config.apiKey[0],
        "a fresh start restores only the address after token deletion");

    lstrcpyW(config.adapterBaseUrl, local); lstrcpyW(config.apiKey, token);
    check(cx_ordinary_source_save(&options, &config, error, ARRAYSIZE(error)), "save token before tamper test");
    file = CreateFileW(credential.path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    ok = file != INVALID_HANDLE_VALUE && ReadFile(file, cipher, 1, &cipherLength, NULL) && cipherLength == 1;
    if (ok) { cipher[0] ^= 0xff; ok = SetFilePointer(file, 0, NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER
        && WriteFile(file, cipher, 1, &cipherLength, NULL) && cipherLength == 1; }
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    lstrcpyW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL); SecureZeroMemory(config.apiKey, sizeof(config.apiKey));
    check(ok && cx_ordinary_source_load(&options, &config) && !lstrcmpW(config.adapterBaseUrl, local)
        && !config.apiKey[0], "a tampered credential is ignored without losing the saved address");
    check(DeleteFileW(path) && DeleteFileW(credential.path) && RemoveDirectoryW(folder) && RemoveDirectoryW(dir),
        "address storage leaves no temporary files or credentials");
    SecureZeroMemory(&config, sizeof(config));
    SecureZeroMemory(&options, sizeof(options));
}
