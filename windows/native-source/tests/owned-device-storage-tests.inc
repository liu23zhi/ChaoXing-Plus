/* File-only profiles under the fresh private admission fixture. */
#include "../ordinary-data.h"
static BOOL storageWrite(const WCHAR *name, const char *body) {
    DWORD n, length = (DWORD)strlen(body);
    HANDLE f = CreateFileW(name, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
    BOOL ok;
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    ok = WriteFile(f, body, length, &n, NULL) && n == length;
    return CloseHandle(f) && ok;
}
static BOOL storageMatches(const WCHAR *name, const char *body) {
    char bytes[1024];
    DWORD n;
    HANDLE f = CreateFileW(name, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    BOOL ok;
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    ok = ReadFile(f, bytes, sizeof(bytes), &n, NULL) && n == strlen(body) && !memcmp(bytes, body, n);
    return CloseHandle(f) && ok;
}
static int deviceStorageLayout(void) {
    static const WCHAR oldWindows[] = L"windows\\data\\config.json";
    static const WCHAR oldProfile[] = L".data\\chaoxing\\config.json";
    static const WCHAR custom[] = L"custom profile";
    WCHAR path[1024], id[CX_DEVICE_ID_CAP], expected[1024], before[1024];
    DWORD n = GetModuleFileNameW(NULL, expected, ARRAYSIZE(expected));
    CHECK(n && n < ARRAYSIZE(expected) - 64);
    while (n && expected[n-1] != L'\\') --n;
    CHECK(n);
    lstrcpyW(expected + n, L"chaoxing_plus_data\\device\\identity.json");
    CHECK(cx_device_config_path(NULL, FALSE, before, ARRAYSIZE(before)) && !lstrcmpiW(before, expected));
    CHECK(CreateDirectoryW(L"owned-layout", NULL) && SetCurrentDirectoryW(L"owned-layout"));
    CHECK(CreateDirectoryW(L"windows", NULL) && CreateDirectoryW(L"windows\\data", NULL));
    CHECK(CreateDirectoryW(L".data", NULL) && CreateDirectoryW(L".data\\chaoxing", NULL));
    CHECK(storageWrite(oldWindows, oldFile) && storageWrite(oldProfile, oldFile));
    CHECK(cx_device_config_path(NULL, FALSE, path, ARRAYSIZE(path)) && !lstrcmpiW(path, before));
    CHECK(cx_device_config_path(L"chaoxing_plus_data", FALSE, path, ARRAYSIZE(path)) && !lstrcmpiW(path, before));
    CHECK(cx_device_config_path(custom, FALSE, path, ARRAYSIZE(path))
        && GetFullPathNameW(L"custom profile\\device\\identity.json", ARRAYSIZE(expected), expected, NULL)
        && !lstrcmpiW(path, expected) && cx_device_host_read_agreement_id(path, id, ARRAYSIZE(id)) && !id[0]
        && GetFileAttributesW(custom) == INVALID_FILE_ATTRIBUTES);
    CHECK(cx_device_config_path(custom, TRUE, path, ARRAYSIZE(path)) && !lstrcmpiW(path, expected)
        && GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES);
    CHECK(!cx_device_config_path(L"windows\\data\\config.json", TRUE, path, ARRAYSIZE(path)) && !path[0]);
    CHECK(!cx_device_config_path(L"custom profile:stream", TRUE, path, ARRAYSIZE(path)) && !path[0]);
    CHECK(!cx_device_config_path(L"\\\\owned.invalid\\share", FALSE, path, ARRAYSIZE(path)) && !path[0]);
    if (CreateHardLinkW(expected, oldWindows, NULL)) {
        CHECK(!cx_device_host_read_agreement_id(expected, id, ARRAYSIZE(id)));
        CHECK(DeleteFileW(expected));
    }
    CHECK(cx_device_host_agreement_id(expected, id, ARRAYSIZE(id)) && id[0] && lstrcmpiW(id, oldID));
    CHECK(storageMatches(oldWindows, oldFile) && storageMatches(oldProfile, oldFile));
    CHECK(DeleteFileW(L"custom profile\\device\\identity.json.device-agreement-id")
        && RemoveDirectoryW(L"custom profile\\device") && RemoveDirectoryW(custom));
    CHECK(DeleteFileW(oldWindows) && DeleteFileW(oldProfile));
    CHECK(RemoveDirectoryW(L"windows\\data") && RemoveDirectoryW(L"windows"));
    CHECK(RemoveDirectoryW(L".data\\chaoxing") && RemoveDirectoryW(L".data"));
    CHECK(SetCurrentDirectoryW(L"..") && RemoveDirectoryW(L"owned-layout"));
    puts("ordinary data follows the executable or the explicit root, and never imports legacy state");
    return 0;
}
