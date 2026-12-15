/* File-only profiles under the fresh private admission fixture. */
#define TEST_OLD_CONFIG L"windows\\data\\config.json"
#define TEST_NEW_CONFIG L".data\\chaoxing\\config.json"
#define TEST_OTHER_CONFIG L"custom profile\\chaoxing\\config.json"
#define TEST_HASH L"1234567890abcdef1234567890abcdef1234567890abcdef1234567890abcdef"
#define TEST_DEVICE_NOTICE L".agreement-" TEST_HASH L"-device"
#define TEST_SEED L".device-agreement-id"
#define TEST_MIGRATED L".legacy-import-v1"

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
static int deviceStorageMigration(void) {
    static const char seed[] = "cef3b9a6-8b14-47ef-a4b1-222222222222";
    static const char other[] = "{\"settings\":{\"common.settings.device-id\":\"different\"}}";
    static const WCHAR custom[] = L"custom profile";
    WCHAR path[1024], id[CX_DEVICE_ID_CAP], expected[1024];
    HANDLE busy;
    CHECK(CreateDirectoryW(L"owned-migration", NULL) && SetCurrentDirectoryW(L"owned-migration"));
    CHECK(cx_device_resolve_config_path(NULL, NULL, TRUE, path, ARRAYSIZE(path)));
    CHECK(GetFileAttributesW(L"windows") == INVALID_FILE_ATTRIBUTES && GetFileAttributesW(L".data") == INVALID_FILE_ATTRIBUTES);
    CHECK(CreateDirectoryW(L"windows", NULL) && CreateDirectoryW(L"windows\\data", NULL));
    CHECK(storageWrite(TEST_OLD_CONFIG, oldFile) && storageWrite(TEST_OLD_CONFIG TEST_DEVICE_NOTICE, "fixture-proof"));
    CHECK(storageWrite(TEST_OLD_CONFIG L".agreement-" TEST_HASH, "anchor")
        && storageWrite(TEST_OLD_CONFIG L".agreement-" TEST_HASH L"-" TEST_HASH, "legacy-account"));
    CHECK(storageWrite(TEST_OLD_CONFIG L".agreement-unrelated", "untouched"));
    CHECK(cx_device_resolve_config_path(L"explicit.json", custom, FALSE, path, ARRAYSIZE(path))
        && !wcscmp(path, L"explicit.json") && GetFileAttributesW(custom) == INVALID_FILE_ATTRIBUTES);
    CHECK(cx_device_resolve_config_path(NULL, NULL, TRUE, path, ARRAYSIZE(path))
        && GetFullPathNameW(TEST_OLD_CONFIG, ARRAYSIZE(expected), expected, NULL) && !wcscmp(path, expected));
    CHECK(cx_device_host_read_agreement_id(path, id, ARRAYSIZE(id)) && !wcscmp(id, oldID)
        && GetFileAttributesW(L".data") == INVALID_FILE_ATTRIBUTES);
    CHECK(storageWrite(TEST_OLD_CONFIG L".device-admission.lock", "busy"));
    CHECK(!cx_device_resolve_config_path(NULL, NULL, FALSE, path, ARRAYSIZE(path)) && !path[0]);
    CHECK(DeleteFileW(TEST_OLD_CONFIG L".device-admission.lock"));
    busy = CreateFileW(TEST_OLD_CONFIG TEST_DEVICE_NOTICE, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(busy != INVALID_HANDLE_VALUE && !cx_device_resolve_config_path(NULL, NULL, FALSE, path, ARRAYSIZE(path)));
    CHECK(CloseHandle(busy) && GetFileAttributesW(L".data") == INVALID_FILE_ATTRIBUTES);
    if (CreateHardLinkW(L"other-link", TEST_OLD_CONFIG TEST_DEVICE_NOTICE, NULL)) {
        CHECK(!cx_device_resolve_config_path(NULL, NULL, FALSE, path, ARRAYSIZE(path)) && !path[0]);
        CHECK(storageMatches(L"other-link", "fixture-proof") && DeleteFileW(L"other-link"));
        puts("ordinary storage: hard-linked document rejected before import");
    }
    CHECK(CreateDirectoryW(TEST_OLD_CONFIG L".agreement-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", NULL));
    CHECK(!cx_device_resolve_config_path(NULL, NULL, FALSE, path, ARRAYSIZE(path))
        && GetFileAttributesW(L".data") == INVALID_FILE_ATTRIBUTES);
    CHECK(RemoveDirectoryW(TEST_OLD_CONFIG L".agreement-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));

    CHECK(CreateDirectoryW(custom, NULL) && CreateDirectoryW(L"custom profile\\chaoxing", NULL));
    CHECK(storageWrite(TEST_OTHER_CONFIG, other));
    CHECK(!cx_device_resolve_config_path(NULL, custom, TRUE, path, ARRAYSIZE(path)) && !path[0]);
    CHECK(!cx_device_resolve_config_path(NULL, custom, FALSE, path, ARRAYSIZE(path)) && !path[0]);
    CHECK(storageMatches(TEST_OTHER_CONFIG, other) && GetFileAttributesW(TEST_OTHER_CONFIG TEST_DEVICE_NOTICE) == INVALID_FILE_ATTRIBUTES);
    CHECK(DeleteFileW(TEST_OTHER_CONFIG) && storageWrite(TEST_OTHER_CONFIG TEST_DEVICE_NOTICE, "different-proof"));
    CHECK(!cx_device_resolve_config_path(NULL, custom, FALSE, path, ARRAYSIZE(path)));
    CHECK(storageMatches(TEST_OTHER_CONFIG TEST_DEVICE_NOTICE, "different-proof")
        && GetFileAttributesW(TEST_OTHER_CONFIG) == INVALID_FILE_ATTRIBUTES && DeleteFileW(TEST_OTHER_CONFIG TEST_DEVICE_NOTICE));

    /* Resume after one complete file was published. The matching bytes
       must be reused without trying to replace that existing file. */
    CHECK(CreateDirectoryW(L".data", NULL) && CreateDirectoryW(L".data\\chaoxing", NULL));
    CHECK(SetFileAttributesW(TEST_OLD_CONFIG, FILE_ATTRIBUTE_READONLY));
    CHECK(storageWrite(TEST_NEW_CONFIG TEST_DEVICE_NOTICE, "fixture-proof"));
    busy = CreateFileW(TEST_NEW_CONFIG TEST_DEVICE_NOTICE, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(busy != INVALID_HANDLE_VALUE && cx_device_resolve_config_path(NULL, NULL, FALSE, path, ARRAYSIZE(path)));
    CHECK(CloseHandle(busy) && GetFullPathNameW(TEST_NEW_CONFIG, ARRAYSIZE(expected), expected, NULL) && !wcscmp(path, expected));
    CHECK(storageMatches(TEST_NEW_CONFIG, oldFile) && storageMatches(TEST_NEW_CONFIG TEST_DEVICE_NOTICE, "fixture-proof"));
    CHECK(storageMatches(TEST_NEW_CONFIG L".agreement-" TEST_HASH, "anchor")
        && storageMatches(TEST_NEW_CONFIG L".agreement-" TEST_HASH L"-" TEST_HASH, "legacy-account"));
    CHECK(storageMatches(TEST_OLD_CONFIG, oldFile) && storageMatches(TEST_OLD_CONFIG TEST_DEVICE_NOTICE, "fixture-proof")
        && storageMatches(TEST_OLD_CONFIG L".agreement-unrelated", "untouched")
        && GetFileAttributesW(TEST_NEW_CONFIG L".agreement-unrelated") == INVALID_FILE_ATTRIBUTES);
    CHECK((GetFileAttributesW(TEST_OLD_CONFIG) & FILE_ATTRIBUTE_READONLY)
        && SetFileAttributesW(TEST_OLD_CONFIG, FILE_ATTRIBUTE_NORMAL));
    CHECK(DeleteFileW(TEST_NEW_CONFIG TEST_DEVICE_NOTICE) && DeleteFileW(TEST_NEW_CONFIG) && storageWrite(TEST_NEW_CONFIG, other));
    CHECK(cx_device_resolve_config_path(NULL, NULL, FALSE, path, ARRAYSIZE(path))
        && storageMatches(path, other) && GetFileAttributesW(TEST_NEW_CONFIG TEST_DEVICE_NOTICE) == INVALID_FILE_ATTRIBUTES);
    CHECK(DeleteFileW(TEST_NEW_CONFIG));
    CHECK(!cx_device_resolve_config_path(NULL, NULL, TRUE, path, ARRAYSIZE(path)));
    CHECK(DeleteFileW(TEST_NEW_CONFIG TEST_MIGRATED)
        && DeleteFileW(TEST_NEW_CONFIG L".agreement-" TEST_HASH)
        && DeleteFileW(TEST_NEW_CONFIG L".agreement-" TEST_HASH L"-" TEST_HASH));
    CHECK(RemoveDirectoryW(L".data\\chaoxing") && RemoveDirectoryW(L".data"));

    /* A user can sign before having a token, with no config.json at all. */
    CHECK(DeleteFileW(TEST_OLD_CONFIG) && storageWrite(TEST_OLD_CONFIG TEST_SEED, seed));
    CHECK(cx_device_resolve_config_path(NULL, custom, TRUE, path, ARRAYSIZE(path))
        && cx_device_host_read_agreement_id(path, id, ARRAYSIZE(id))
        && !wcscmp(id, L"cef3b9a6-8b14-47ef-a4b1-222222222222"));
    CHECK(cx_device_resolve_config_path(NULL, custom, FALSE, path, ARRAYSIZE(path))
        && GetFullPathNameW(TEST_OTHER_CONFIG, ARRAYSIZE(expected), expected, NULL) && !wcscmp(path, expected));
    CHECK(cx_device_host_agreement_id(path, id, ARRAYSIZE(id)) && !wcscmp(id, L"cef3b9a6-8b14-47ef-a4b1-222222222222")
        && GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES && storageMatches(TEST_OLD_CONFIG TEST_SEED, seed));
    CHECK(DeleteFileW(TEST_OTHER_CONFIG TEST_MIGRATED) && DeleteFileW(TEST_OTHER_CONFIG TEST_SEED)
        && DeleteFileW(TEST_OTHER_CONFIG TEST_DEVICE_NOTICE) && DeleteFileW(TEST_OTHER_CONFIG L".agreement-" TEST_HASH)
        && DeleteFileW(TEST_OTHER_CONFIG L".agreement-" TEST_HASH L"-" TEST_HASH));
    CHECK(RemoveDirectoryW(L"custom profile\\chaoxing") && RemoveDirectoryW(custom));
    CHECK(DeleteFileW(TEST_OLD_CONFIG TEST_SEED));
    CHECK(!cx_device_resolve_config_path(NULL, NULL, FALSE, path, ARRAYSIZE(path))); /* orphan proof */
    CHECK(storageWrite(TEST_OLD_CONFIG, "{\"unrelated\":true}"));
    CHECK(!cx_device_resolve_config_path(NULL, NULL, FALSE, path, ARRAYSIZE(path))
        && storageMatches(TEST_OLD_CONFIG, "{\"unrelated\":true}") && GetFileAttributesW(L".data") == INVALID_FILE_ATTRIBUTES);
    CHECK(DeleteFileW(TEST_OLD_CONFIG) && DeleteFileW(TEST_OLD_CONFIG TEST_DEVICE_NOTICE)
        && DeleteFileW(TEST_OLD_CONFIG L".agreement-" TEST_HASH)
        && DeleteFileW(TEST_OLD_CONFIG L".agreement-" TEST_HASH L"-" TEST_HASH)
        && DeleteFileW(TEST_OLD_CONFIG L".agreement-unrelated"));
    CHECK(RemoveDirectoryW(L"windows\\data") && RemoveDirectoryW(L"windows") && SetCurrentDirectoryW(L".."));
    CHECK(RemoveDirectoryW(L"owned-migration") && !requests);
    puts("ordinary storage: read-only startup, recognized migration, conflicts, seed-only identity and no stale replay");
    return 0;
}
