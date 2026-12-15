/* Import only the old ordinary host's device identity and opaque DPAPI
   records. A completed import must never revive an old decision after the
   user changes the current profile. No file in the old directory is written. */
static const WCHAR cx_storage_marker[] = L".legacy-import-v1";
static const char cx_storage_done[] = "CXPlus device profile v1\n";

typedef struct CX_STORAGE_ITEM {
    struct CX_STORAGE_ITEM *next;
    HANDLE source, existing;
    DWORD size;
    WCHAR suffix[ARRAYSIZE(L".agreement-") + 64 + 1 + 64];
} CX_STORAGE_ITEM;

/* Keep handles open without FILE_SHARE_DELETE while inspecting or writing
   below these directories. Refuse junctions, directory links and ADS. */
typedef struct CX_STORAGE_DIR {
    struct CX_STORAGE_DIR *next;
    HANDLE handle;
} CX_STORAGE_DIR;

static BOOL cx_storage_parents(const WCHAR *path, BOOL create, CX_STORAGE_DIR **held) {
    WCHAR *part;
    DWORD i;
    BOOL ok = FALSE;
    if (path[1] != L':' || path[2] != L'\\') return FALSE;
    part = cx_admission_sidecar(path, L"");
    if (!part) return FALSE;
    for (i = 3; part[i]; ++i) {
        CX_STORAGE_DIR *dir;
        BY_HANDLE_FILE_INFORMATION info;
        HANDLE h;
        if (part[i] == L':') goto done;
        if (part[i] != L'\\') continue;
        part[i] = 0;
        h = CreateFileW(part, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        if (h == INVALID_HANDLE_VALUE && (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND)) {
            if (!create) break;
            if (!CreateDirectoryW(part, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) goto done;
            h = CreateFileW(part, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        }
        if (h == INVALID_HANDLE_VALUE) goto done;
        if (!GetFileInformationByHandle(h, &info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            || !(dir = HeapAlloc(GetProcessHeap(), 0, sizeof(*dir)))) {
            CloseHandle(h);
            goto done;
        }
        dir->handle = h;
        dir->next = *held;
        *held = dir;
        part[i] = L'\\';
    }
    ok = TRUE;
done:
    HeapFree(GetProcessHeap(), 0, part);
    return ok;
}

static BOOL cx_storage_known(const WCHAR *suffix) {
    static const WCHAR prefix[] = L".agreement-";
    DWORD n = (DWORD)lstrlenW(suffix), i;
    if (!n || cx_admission_key_equal(suffix, L".device-agreement-id")) return TRUE;
    if (n < ARRAYSIZE(prefix) - 1 + 64 ||
        CompareStringOrdinal(suffix, ARRAYSIZE(prefix)-1, prefix, ARRAYSIZE(prefix)-1, FALSE) != CSTR_EQUAL) return FALSE;
    suffix += ARRAYSIZE(prefix)-1;
    for (i = 0; i < 64; ++i)
        if (!((suffix[i] >= L'a' && suffix[i] <= L'f') || (suffix[i] >= L'0' && suffix[i] <= L'9'))) return FALSE;
    return !suffix[64] || (suffix[64] == L'-' &&
        (cx_admission_key_equal(suffix + 65, L"device") || cx_admission_digest(suffix + 65)));
}

/* NULL denotes absence. Never interpret an inaccessible identity as new. */
static HANDLE cx_storage_open(const WCHAR *config, const WCHAR *suffix, DWORD *size) {
    WCHAR *path = cx_admission_sidecar(config, suffix);
    BY_HANDLE_FILE_INFORMATION info;
    HANDLE h;
    DWORD error;
    if (!path) return INVALID_HANDLE_VALUE;
    h = CreateFileW(path, size ? GENERIC_READ : FILE_READ_ATTRIBUTES,
        size ? FILE_SHARE_READ : FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    error = GetLastError();
    HeapFree(GetProcessHeap(), 0, path);
    if (h == INVALID_HANDLE_VALUE)
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? NULL : INVALID_HANDLE_VALUE;
    /* A valid encrypted UTF-16 agreement is below 1 MiB including metadata. */
    if (!GetFileInformationByHandle(h, &info) || GetFileType(h) != FILE_TYPE_DISK ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
        info.nNumberOfLinks != 1 || info.nFileSizeHigh || !info.nFileSizeLow || info.nFileSizeLow > 1024 * 1024) {
        CloseHandle(h);
        return INVALID_HANDLE_VALUE;
    }
    if (size) *size = info.nFileSizeLow;
    return h;
}

/* Attribute-only checks also work during an admission callback, when its
   caller already holds the seed for promotion and deletion. */
static BOOL cx_storage_identity(const WCHAR *config, BOOL required) {
    static const WCHAR *const suffixes[] = {L"", L".device-agreement-id"};
    DWORD i;
    for (i = 0; i < ARRAYSIZE(suffixes); ++i) {
        HANDLE file = cx_storage_open(config, suffixes[i], NULL);
        if (file == INVALID_HANDLE_VALUE) return FALSE;
        if (file) { CloseHandle(file); required = FALSE; }
    }
    return !required;
}

/* A partial previous import may be resumed only for byte-identical files. */
static BOOL cx_storage_transfer(HANDLE from, HANDLE to, DWORD size, BOOL compare) {
    BYTE block[1024], other[1024];
    DWORD n, got, i;
    BOOL ok = FALSE;
    while (size) {
        n = min(size, sizeof(block));
        if (!ReadFile(from, block, n, &got, NULL) || got != n) goto done;
        if (compare) {
            if (!ReadFile(to, other, n, &got, NULL) || got != n) goto done;
            for (i = 0; i < n; ++i) if (block[i] != other[i]) goto done;
        } else if (!WriteFile(to, block, n, &got, NULL) || got != n) goto done;
        size -= n;
    }
    ok = TRUE;
done:
    SecureZeroMemory(block, sizeof(block));
    SecureZeroMemory(other, sizeof(other));
    return ok;
}

static BOOL cx_storage_inventory(const WCHAR *config, BOOL source, CX_STORAGE_ITEM **items) {
    static const WCHAR file[] = L"config.json";
    WCHAR *pattern = cx_admission_sidecar(config, L"*");
    WIN32_FIND_DATAW data;
    HANDLE find;
    BOOL ok = FALSE;
    DWORD error;
    if (!pattern) return FALSE;
    find = FindFirstFileW(pattern, &data);
    error = GetLastError();
    HeapFree(GetProcessHeap(), 0, pattern);
    if (find == INVALID_HANDLE_VALUE) return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
    do {
        CX_STORAGE_ITEM *item;
        DWORD size;
        const WCHAR *suffix = data.cFileName + ARRAYSIZE(file)-1;
        if (lstrlenW(data.cFileName) < (int)ARRAYSIZE(file)-1 ||
            CompareStringOrdinal(data.cFileName, ARRAYSIZE(file)-1, file, ARRAYSIZE(file)-1, TRUE) != CSTR_EQUAL) continue;
        if (!cx_storage_known(suffix)) continue;
        if (source) {
            item = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*item));
            if (!item) goto done;
            item->next = *items;
            *items = item;
            lstrcpyW(item->suffix, suffix);
            item->source = cx_storage_open(config, suffix, &item->size);
            if (!item->source || item->source == INVALID_HANDLE_VALUE) goto done;
        } else {
            for (item = *items; item && !cx_admission_key_equal(item->suffix, suffix); item = item->next) {}
            if (!item || item->existing) goto done;
            item->existing = cx_storage_open(config, suffix, &size);
            if (!item->existing || item->existing == INVALID_HANDLE_VALUE || size != item->size ||
                !cx_storage_transfer(item->source, item->existing, size, TRUE)) goto done;
        }
    } while (FindNextFileW(find, &data));
    ok = GetLastError() == ERROR_NO_MORE_FILES;
done:
    FindClose(find);
    return ok;
}

/* Publish complete files without REPLACE_EXISTING. The last publication
   is the marker, so a failed copy cannot be read as a completed profile. */
static BOOL cx_storage_publish(const WCHAR *config, const CX_STORAGE_ITEM *item) {
    WCHAR suffix[ARRAYSIZE(L".import-") + 36] = L".import-";
    WCHAR *temporary, *target;
    HANDLE out;
    DWORD written;
    BOOL ok = FALSE;
    if (!cx_device_uuid_v4(suffix + ARRAYSIZE(L".import-") - 1, 37)) return FALSE;
    temporary = cx_admission_sidecar(config, suffix);
    target = cx_admission_sidecar(config, item ? item->suffix : cx_storage_marker);
    if (!temporary || !target) goto done;
    out = CreateFileW(temporary, GENERIC_WRITE, 0, NULL, CREATE_NEW,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_WRITE_THROUGH, NULL);
    if (out == INVALID_HANDLE_VALUE) goto done;
    ok = item ? cx_storage_transfer(item->source, out, item->size, FALSE)
        : WriteFile(out, cx_storage_done, sizeof(cx_storage_done)-1, &written, NULL) && written == sizeof(cx_storage_done)-1;
    ok = ok && FlushFileBuffers(out);
    if (!CloseHandle(out) || !ok || !MoveFileExW(temporary, target, MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temporary);
        ok = FALSE;
    }
done:
    if (temporary) HeapFree(GetProcessHeap(), 0, temporary);
    if (target) HeapFree(GetProcessHeap(), 0, target);
    return ok;
}

BOOL cx_device_resolve_config_path(const WCHAR *explicitConfigPath, const WCHAR *dataDir,
    BOOL readOnly, WCHAR *out, DWORD cap) {
    CX_STORAGE_DIR *dirs = NULL;
    CX_STORAGE_ITEM *items = NULL, *item;
    CX_ADMISSION_PENDING candidate = {0};
    WCHAR legacy[CX_OPTIONS_PATH_CAP], seed[CX_DEVICE_ID_CAP] = {0};
    DWORD size, read, i;
    HANDLE probe = NULL, lock = INVALID_HANDLE_VALUE;
    BOOL resume, ok = FALSE;
    if (!cx_device_config_path(explicitConfigPath, dataDir, out, cap)) return FALSE;
    if (explicitConfigPath && explicitConfigPath[0]) return TRUE;
    if (!cx_storage_parents(out, FALSE, &dirs)) goto done;
    probe = cx_storage_open(out, cx_storage_marker, &size);
    if (probe == INVALID_HANDLE_VALUE) goto done;
    if (probe) {
        char text[sizeof(cx_storage_done)-1];
        if (size != sizeof(text) || !ReadFile(probe, text, size, &read, NULL) || read != size) goto done;
        for (i = 0; i < size; ++i) if (text[i] != cx_storage_done[i]) goto done;
        ok = cx_storage_identity(out, TRUE);
        goto done;
    }
    size = GetFullPathNameW(L"windows\\data\\config.json", ARRAYSIZE(legacy), legacy, NULL);
    if (!size || size >= ARRAYSIZE(legacy) || !cx_storage_parents(legacy, FALSE, &dirs)) goto done;
    /* Older writers coordinate only through the original lock. Do not
       create a lock in that directory, or take a snapshot during promotion. */
    probe = cx_storage_open(legacy, L".device-admission.lock", NULL);
    if (probe || !cx_storage_inventory(legacy, TRUE, &items)) goto done;
    if (!items) { ok = cx_storage_identity(out, FALSE); goto done; }
    if (!cx_admission_load(legacy, NULL, &candidate, &resume) || !cx_agreement_seed(legacy, seed, NULL, FALSE)
        || (!candidate.id[0] && !seed[0])) goto done;
    if (!readOnly) {
        if (!cx_storage_parents(out, TRUE, &dirs)) goto done;
        lock = cx_admission_lock(out, FALSE);
        if (lock == INVALID_HANDLE_VALUE) goto done;
    }
    if (!cx_storage_inventory(out, FALSE, &items)) goto done;
    if (readOnly) {
        if (size >= cap) goto done;
        lstrcpyW(out, legacy);
    } else {
        for (item = items; item; item = item->next)
            if (!item->existing && !cx_storage_publish(out, item)) goto done;
        if (!cx_storage_publish(out, NULL)) goto done;
    }
    ok = TRUE;
done:
    if (probe && probe != INVALID_HANDLE_VALUE) CloseHandle(probe);
    while (items) {
        item = items;
        items = item->next;
        if (item->source && item->source != INVALID_HANDLE_VALUE) CloseHandle(item->source);
        if (item->existing && item->existing != INVALID_HANDLE_VALUE) CloseHandle(item->existing);
        HeapFree(GetProcessHeap(), 0, item);
    }
    if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
    while (dirs) {
        CX_STORAGE_DIR *next = dirs->next;
        CloseHandle(dirs->handle);
        HeapFree(GetProcessHeap(), 0, dirs);
        dirs = next;
    }
    if (!ok) out[0] = 0;
    return ok;
}
