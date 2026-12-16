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

static void ordinary_source_store_tests(void) {
    static CX_OPTIONS options;
    static CX_HOME_CONFIG config;
    static CX_ORDINARY_SOURCE_FILE address;
    static const WCHAR local[] = L"http://127.0.0.1:18060";
    static const WCHAR remote[] = L"https://owned.example.invalid/sub";
    static const char line[] = "http://127.0.0.1:18060\n";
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
    DWORD n, i;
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
    ZeroMemory(&config, sizeof(config));
    lstrcpyW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL);
    check(!cx_ordinary_source_load(&options, &config) && GetFileAttributesW(folder) == INVALID_FILE_ATTRIBUTES,
        "first ordinary address read does not create files or directories");
    lstrcpyW(config.adapterBaseUrl, L"http://127.0.0.1:18060///");
    lstrcpyW(config.apiKey, L"tk_fixture_never_persisted");
    check(cx_ordinary_source_save(&options, &config, error, ARRAYSIZE(error)) && !error[0],
        "address-only write accepts the local test provider");
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    ok = file != INVALID_HANDLE_VALUE && ReadFile(file, raw, sizeof(raw), &n, NULL) && n == sizeof(line) - 1;
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (ok) raw[n] = 0;
    check(ok && !lstrcmpA(raw, line), "only the canonical address is stored, without any access token");

    lstrcpyW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL);
    check(!cx_ordinary_source_load(&options, &config) && !lstrcmpW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL),
        "an in-memory access token cannot inherit a saved address");
    ZeroMemory(&config, sizeof(config));
    for (i = 0; i < ARRAYSIZE(overrides); ++i) {
        cx_options_init(&options);
        options.dataDirSet = TRUE; lstrcpyW(options.dataDir, dir);
        lstrcpyW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL);
        check(cx_options_apply_json_utf8(&options, overrides[i], lstrlenA(overrides[i]), error, ARRAYSIZE(error))
            && !cx_ordinary_source_load(&options, &config) && !lstrcmpW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL),
            "startup provider or token settings take precedence, including explicitly empty values");
    }
    cx_options_init(&options);
    options.dataDirSet = TRUE; lstrcpyW(options.dataDir, dir);
    check(cx_options_apply_json_utf8(&options, unrelated, sizeof(unrelated) - 1, error, ARRAYSIZE(error))
        && cx_ordinary_source_load(&options, &config) && !lstrcmpW(config.adapterBaseUrl, local) && !config.apiKey[0],
        "a fresh ordinary configuration restores the address without credentials");
    lstrcpyW(config.adapterBaseUrl, remote);
    check(!cx_ordinary_source_load(&options, &config) && !lstrcmpW(config.adapterBaseUrl, remote),
        "a directly supplied provider keeps its own address");

    options.noDiskWrite = TRUE;
    check(cx_ordinary_source_save(&options, &config, error, ARRAYSIZE(error)), "in-memory address change needs no file");
    lstrcpyW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL);
    check(!cx_ordinary_source_load(&options, &config), "no-disk mode never imports the ordinary address");
    options.noDiskWrite = FALSE;
    config.examTestPage = TRUE;
    check(!cx_ordinary_source_load(&options, &config) && !cx_ordinary_source_save(&options, &config, error, ARRAYSIZE(error)),
        "an exam page cannot read or replace ordinary address preferences");
    config.examTestPage = FALSE;
    config.autoStartExam = TRUE;
    check(!cx_ordinary_source_load(&options, &config) && !cx_ordinary_source_save(&options, &config, error, ARRAYSIZE(error)),
        "an automatic exam start cannot read or replace ordinary address preferences");
    config.autoStartExam = FALSE;
    lstrcpyW(config.scriptIdentity, L"fixture");
    check(!cx_ordinary_source_load(&options, &config) && !cx_ordinary_source_save(&options, &config, error, ARRAYSIZE(error)),
        "a managed script cannot read or replace ordinary address preferences");
    config.scriptIdentity[0] = 0;
    lstrcpyW(config.adapterBaseUrl, L"https://invalid.example.invalid/?key=fixture");
    check(!cx_ordinary_source_save(&options, &config, error, ARRAYSIZE(error)) && error[0],
        "invalid addresses report failure before replacing a valid preference");
    lstrcpyW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL);
    check(cx_ordinary_source_load(&options, &config) && !lstrcmpW(config.adapterBaseUrl, local),
        "failed and in-memory changes preserve the saved ordinary address");
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    lstrcpyW(config.adapterBaseUrl, remote);
    ok = file != INVALID_HANDLE_VALUE && !cx_ordinary_source_save(&options, &config, error, ARRAYSIZE(error)) && error[0];
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    lstrcpyW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL);
    check(ok && cx_ordinary_source_load(&options, &config) && !lstrcmpW(config.adapterBaseUrl, local),
        "a locked destination reports a save error and keeps the prior address");
    lstrcpyW(config.adapterBaseUrl, L"https://OWNED.example.invalid:443/sub/");
    ok = cx_ordinary_source_save(&options, &config, error, ARRAYSIZE(error));
    lstrcpyW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL);
    check(ok && cx_ordinary_source_load(&options, &config) && !lstrcmpW(config.adapterBaseUrl, remote),
        "a subsequent save atomically replaces the normalized address");
    lstrcpyW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL);
    check(ordinary_source_test_write(path, line, sizeof(line) - 2) && !cx_ordinary_source_load(&options, &config)
        && ordinary_source_test_write(path, embedded, sizeof(embedded) - 1) && !cx_ordinary_source_load(&options, &config)
        && ordinary_source_test_write(path, invalidUtf8, sizeof(invalidUtf8) - 1) && !cx_ordinary_source_load(&options, &config)
        && ordinary_source_test_write(path, "x", 1) && !cx_ordinary_source_load(&options, &config)
        && !lstrcmpW(config.adapterBaseUrl, CX_HOME_DEFAULT_URL),
        "partial records and embedded NULs cannot change the default provider");
    check(DeleteFileW(path) && RemoveDirectoryW(folder) && RemoveDirectoryW(dir),
        "address storage leaves no temporary files or credentials");
    SecureZeroMemory(&config, sizeof(config));
    SecureZeroMemory(&options, sizeof(options));
}
