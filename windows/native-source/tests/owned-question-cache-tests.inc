/* First-party Windows storage only. The worker is responsible for encryption.
   These are distinct opaque wire values, never questions, answers or keys. */
static const char qc_first[]  = "0123456789abcdef0123456789abcdef01234567";
static const char qc_second[] = "ABCDEFGHIJKLMNO-abcdefghijklmnop01234567";
static const char qc_third[]  = "abcdefghijklmnopABCDEFGHIJKLMNOP0123456_";
static const WCHAR qc_service[] = L"https://cache.fixture.invalid/sub";
static const WCHAR qc_token[] = L"tk_private_cache_fixture";

typedef struct QC_TEST_HOST {
    CX_OPTIONS options;
    HOME_STATE home;
    HOME_NATIVE_SCOPE scope;
} QC_TEST_HOST;

static void qc_test_init(QC_TEST_HOST *host, const WCHAR *dir) {
    SecureZeroMemory(host, sizeof(*host));
    cx_options_init(&host->options);
    lstrcpyW(host->options.dataDir, dir);
    host->home.options = &host->options;
    host->home.ordinaryLayout = TRUE;
    host->scope.home = &host->home;
    lstrcpyW(host->scope.owner.base, qc_service);
    lstrcpyW(host->scope.owner.key, qc_token);
    /* Only the result of the independent live authorization is simulated. */
    host->scope.cacheAllowed = TRUE;
}

static BOOL qc_test_path(const QC_TEST_HOST *host, WCHAR *path) {
    const WCHAR *parts[] = {L"question-cache-v1", host->scope.owner.base, host->scope.owner.key};
    char binding[65];
    WCHAR suffix[128];
    if (!cx_or_hash(parts, ARRAYSIZE(parts), binding)) return FALSE;
    wsprintfW(suffix, CX_HOST_DATA_SUBDIR L"\\question-cache\\%S.v1", binding);
    return cx_ordinary_data_path(&host->options, path, CX_OPTIONS_PATH_CAP, suffix, FALSE);
}

/* A NULL expected revision means rejection. In particular, a stale CAS
   must succeed with the current bytes, not silently discard either change. */
static BOOL qc_test_call(QC_TEST_HOST *host, CX_QUESTION_CACHE *pair, const char *revision,
    const char *payload, const char *expected, const char *snapshot) {
    DWORD n = (DWORD)lstrlenA(snapshot);
    CX_QUESTION_CACHE *reply = pair + 1;
    lstrcpyA(pair->revision, revision);
    pair->length = (DWORD)lstrlenA(payload);
    lstrcpyA(pair->payload, payload);
    if (!home_question_cache(&host->scope, pair, reply)) return expected == NULL;
    return expected && cx_qc_valid(reply) && !lstrcmpA(reply->revision, expected)
        && reply->length == n && cx_or_equals(reply->payload, snapshot, n);
}

static BOOL qc_test_denied(QC_TEST_HOST *host, CX_QUESTION_CACHE *pair, const char *revision) {
    return qc_test_call(host, pair, CX_QC_EMPTY, "", NULL, "") &&
        qc_test_call(host, pair, revision, qc_first, NULL, "");
}

static BOOL qc_test_bytes(const WCHAR *path, const char *expected) {
    char bytes[128];
    DWORD n;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    BOOL ok = file != INVALID_HANDLE_VALUE && ReadFile(file, bytes, sizeof(bytes), &n, NULL)
        && n == (DWORD)lstrlenA(expected) && cx_or_equals(bytes, expected, n);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    return ok;
}

#include "owned-cache-view.inc"

static void owned_question_cache_tests(void) {
    QC_TEST_HOST *first = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*first));
    QC_TEST_HOST *other = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*other));
    CX_QUESTION_CACHE *pair = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 2 * sizeof(*pair));
    WCHAR temp[MAX_PATH + 1], root[MAX_PATH + 1], dir[CX_OPTIONS_PATH_CAP];
    WCHAR path[CX_OPTIONS_PATH_CAP], alternate[CX_OPTIONS_PATH_CAP], folder[CX_OPTIONS_PATH_CAP];
    char one[65], two[65], three[65];
    DWORD n = GetTempPathW(ARRAYSIZE(temp), temp), written;
    HANDLE file;
    BOOL ok;
    if (!first || !other || !pair || !n || n >= ARRAYSIZE(temp) || !GetTempFileNameW(temp, L"oqc", 0, root)
        || !DeleteFileW(root) || !CreateDirectoryW(root, NULL)) ExitProcess(31);
    lstrcpyW(dir, root); lstrcatW(dir, L"\\private");
    qc_test_init(first, dir);
    if (!cx_adapter_agreement_sha256((const BYTE *)qc_first, sizeof(qc_first)-1, one)
        || !cx_adapter_agreement_sha256((const BYTE *)qc_second, sizeof(qc_second)-1, two)
        || !cx_adapter_agreement_sha256((const BYTE *)qc_third, sizeof(qc_third)-1, three)) ExitProcess(32);
    first->scope.cacheAllowed = FALSE;
    check(qc_test_denied(first, pair, CX_QC_EMPTY) && GetFileAttributesW(dir) == INVALID_FILE_ATTRIBUTES,
        "no cache access or files before a positive authorization result");
    first->scope.cacheAllowed = TRUE;
    check(qc_test_call(first, pair, CX_QC_EMPTY, "", CX_QC_EMPTY, "") &&
        GetFileAttributesW(dir) == INVALID_FILE_ATTRIBUTES, "an empty cache read creates no directory");
    first->scope.owner.key[0] = 0;
    check(qc_test_denied(first, pair, CX_QC_EMPTY), "an unbound token cannot access a default cache");
    lstrcpyW(first->scope.owner.key, qc_token);
    first->scope.owner.base[0] = 0;
    check(qc_test_denied(first, pair, CX_QC_EMPTY), "an unbound service cannot access a default cache");
    lstrcpyW(first->scope.owner.base, qc_service);
    first->home.examPage = TRUE;
    check(qc_test_denied(first, pair, CX_QC_EMPTY), "an exam window cannot use the ordinary cache");
    first->home.examPage = FALSE;
    pair->length = CX_QC_MAX + 1;
    check(!home_question_cache(&first->scope, pair, pair + 1) &&
        qc_test_call(first, pair, CX_QC_EMPTY, "short", NULL, "") &&
        qc_test_call(first, pair, CX_QC_EMPTY, "0123456789abcdef0123456789abcdef0123456!", NULL, "") &&
        qc_test_call(first, pair, "invalid", qc_first, NULL, "") &&
        GetFileAttributesW(dir) == INVALID_FILE_ATTRIBUTES, "malformed cache input is rejected before any file creation");
    check(qc_test_call(first, pair, CX_QC_EMPTY, qc_first, one, "") && qc_test_path(first, path)
        && qc_test_bytes(path, qc_first), "first cache write stores only opaque bytes under the hashed service and token");
    if (!qc_test_path(first, path)) ExitProcess(33);
    qc_test_init(other, dir);
    check(qc_test_call(other, pair, CX_QC_EMPTY, "", one, qc_first) &&
        qc_test_call(other, pair, one, "", one, ""), "a fresh host reads the saved snapshot and skips an unchanged revision");
    check(qc_test_call(first, pair, one, qc_second, two, "") &&
        qc_test_call(other, pair, one, qc_third, two, qc_second) && qc_test_bytes(path, qc_second),
        "a stale compare-and-swap returns the winning snapshot without replacing it");
    check(qc_test_call(other, pair, two, qc_third, three, "") &&
        qc_test_call(first, pair, two, "", three, qc_third), "a peer can commit after observing the winning revision");

    lstrcpyW(other->scope.owner.key, L"tk_another_private_fixture");
    check(qc_test_call(other, pair, CX_QC_EMPTY, "", CX_QC_EMPTY, "") &&
        qc_test_call(other, pair, CX_QC_EMPTY, qc_first, one, "") && qc_test_path(other, alternate)
        && lstrcmpW(path, alternate) && qc_test_bytes(alternate, qc_first) && DeleteFileW(alternate),
        "changing only the token uses a separate cache file");
    qc_test_init(other, dir);
    lstrcpyW(other->scope.owner.base, L"https://cache.fixture.invalid/other");
    check(qc_test_call(other, pair, CX_QC_EMPTY, "", CX_QC_EMPTY, "") &&
        qc_test_call(other, pair, CX_QC_EMPTY, qc_second, two, "") && qc_test_path(other, alternate)
        && lstrcmpW(path, alternate) && qc_test_bytes(alternate, qc_second) && DeleteFileW(alternate),
        "changing only the canonical service uses a separate cache file");
    qc_test_init(other, dir);
    check(qc_test_call(other, pair, CX_QC_EMPTY, "", three, qc_third),
        "restart restores the latest exact service and token partition");

    other->options.noDiskWrite = TRUE;
    check(qc_test_denied(other, pair, three), "no-disk mode refuses both cache operations");
    other->options.noDiskWrite = FALSE; other->options.executionModeMemory = TRUE;
    check(qc_test_denied(other, pair, three), "memory-only execution refuses persistent cache access");
    other->options.executionModeMemory = FALSE; other->home.agreementWithdrawalHold = 1;
    check(qc_test_denied(other, pair, three), "withdrawal blocks even a previously authorized cache channel");
    other->home.agreementWithdrawalHold = 0; other->scope.revoked = 1;
    check(qc_test_denied(other, pair, three), "a revoked scope cannot recover the previous cache");
    other->scope.revoked = 0; other->scope.cacheAllowed = FALSE;
    check(qc_test_denied(other, pair, three) && qc_test_bytes(path, qc_third),
        "loss of authorization cannot read or overwrite an existing snapshot");

    file = CreateFileW(path, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    ok = file != INVALID_HANDLE_VALUE && qc_test_denied(first, pair, three);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    check(ok && qc_test_bytes(path, qc_third), "an exclusive file lock cannot be treated as a cache miss");
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    ok = file != INVALID_HANDLE_VALUE && qc_test_call(first, pair, CX_QC_EMPTY, "", three, qc_third)
        && qc_test_call(first, pair, three, qc_first, NULL, "");
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    check(ok && qc_test_bytes(path, qc_third), "failed atomic replacement preserves the prior complete snapshot");

    file = CreateFileW(path, GENERIC_WRITE, 0, NULL, TRUNCATE_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) ExitProcess(34);
    CloseHandle(file);
    check(qc_test_denied(first, pair, CX_QC_EMPTY) && qc_test_bytes(path, ""),
        "a truncated file cannot be mistaken for a new cache");
    file = CreateFileW(path, GENERIC_WRITE, 0, NULL, TRUNCATE_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE || !WriteFile(file, "broken", 6, &written, NULL) || written != 6 || !CloseHandle(file))
        ExitProcess(35);
    check(qc_test_denied(first, pair, CX_QC_EMPTY) && qc_test_bytes(path, "broken"),
        "corrupt storage is neither returned nor silently replaced");
    lstrcpyW(folder, dir); lstrcatW(folder, L"\\" CX_HOST_DATA_SUBDIR L"\\question-cache");
    if (!DeleteFileW(path)) ExitProcess(36);
    owned_cache_view_tests(dir,path,pair);
    ok = RemoveDirectoryW(folder);
    lstrcpyW(folder, dir); lstrcatW(folder, L"\\" CX_HOST_DATA_SUBDIR);
    check(ok && RemoveDirectoryW(folder) && RemoveDirectoryW(dir) && RemoveDirectoryW(root),
        "only hashed cache paths were created and no temporary files remain");
    SecureZeroMemory(first, sizeof(*first)); SecureZeroMemory(other, sizeof(*other));
    HeapFree(GetProcessHeap(), 0, pair); HeapFree(GetProcessHeap(), 0, first); HeapFree(GetProcessHeap(), 0, other);
}
