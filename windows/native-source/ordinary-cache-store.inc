/* Windows multi-browser question cache. The extension worker owns writes and
   entry formatting. The native viewer can read an authenticated snapshot.
   No bearer or plaintext is persisted. */
static BOOL home_cache_access(HOME_NATIVE_SCOPE *scope) {
    HOME_STATE *home = scope->home;
    return home && home->ordinaryLayout && !home->examPage && !home->closing && !ha_memory_only(home)
        && scope->owner.base[0] && scope->owner.key[0] && !ha_cancelled(home)
        && !home_agreement_withdrawal_held(home) && !home_notice_changed(home)
        && !InterlockedCompareExchange(&scope->revoked, 0, 0)
        && InterlockedCompareExchange(&scope->cacheAllowed, 0, 0);
}

static BOOL home_cache_read(const WCHAR *path, CX_QUESTION_CACHE *out) {
    BY_HANDLE_FILE_INFORMATION info;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    BOOL ok;
    if (f == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    ok = GetFileInformationByHandle(f, &info) && info.nNumberOfLinks == 1
        && !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
        && !info.nFileSizeHigh && info.nFileSizeLow && info.nFileSizeLow <= CX_QC_MAX
        && ReadFile(f, out->payload, info.nFileSizeLow, &out->length, NULL)
        && out->length == info.nFileSizeLow && cx_qc_valid(out)
        && cx_adapter_agreement_sha256((const BYTE *)out->payload, out->length, out->revision);
    CloseHandle(f);
    return ok;
}

static BOOL home_cache_replace(HOME_NATIVE_SCOPE *scope, const WCHAR *path, const CX_QUESTION_CACHE *packet) {
    WCHAR temp[CX_OPTIONS_PATH_CAP + 48];
    HANDLE f;
    DWORD written = 0;
    BOOL ok;
    lstrcpyW(temp, path);
    wsprintfW(temp + lstrlenW(temp), L".%lu-%lu.tmp", GetCurrentProcessId(), GetCurrentThreadId());
    f = CreateFileW(temp, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    ok = WriteFile(f, packet->payload, packet->length, &written, NULL) && written == packet->length && FlushFileBuffers(f);
    if (!CloseHandle(f)) ok = FALSE;
    if (ok) ok = home_cache_access(scope) && MoveFileExW(temp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok) DeleteFileW(temp);
    return ok;
}

static BOOL home_cache_binding(const HA_NATIVE_OWNER *owner, WCHAR *suffix, WCHAR *name) {
    const WCHAR *parts[] = { L"question-cache-v1", owner->base, owner->key };
    char binding[65];
    if (!cx_or_hash(parts, ARRAYSIZE(parts), binding)) return FALSE;
    if (name) wsprintfW(name, L"Local\\CXQuestionCache-%S", binding);
    wsprintfW(suffix, CX_HOST_DATA_SUBDIR L"\\question-cache\\%S.v1", binding);
    return TRUE;
}

static BOOL home_question_cache(void *context, const CX_QUESTION_CACHE *request, CX_QUESTION_CACHE *reply) {
    HOME_NATIVE_SCOPE *scope = (HOME_NATIVE_SCOPE *)context;
    WCHAR path[CX_OPTIONS_PATH_CAP], suffix[128], name[112];
    DWORD wait;
    HANDLE mutex;
    BOOL ok = FALSE;
    if (!scope || !home_cache_access(scope) || !cx_qc_valid(request) || !reply) return FALSE;
    if (!home_cache_binding(&scope->owner, suffix, name)) return FALSE;
    mutex = CreateMutexW(NULL, FALSE, name);
    if (!mutex) return FALSE;
    wait = WaitForSingleObject(mutex, 1000);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) { CloseHandle(mutex); return FALSE; }
    reply->length = 0;
    lstrcpyA(reply->revision, CX_QC_EMPTY);
    SetLastError(ERROR_SUCCESS);
    if (!cx_ordinary_data_path(scope->home->options, path, ARRAYSIZE(path), suffix, request->length != 0)) {
        DWORD error = GetLastError();
        ok = !request->length && (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND);
        goto done;
    }
    if (!home_cache_read(path, reply)) goto done;
    /* On a concurrent write return the latest snapshot to the worker.
       It merges just its new entries, and never restores a cleared generation. */
    if (!lstrcmpA(request->revision, reply->revision)) {
        reply->length = 0;
        if (request->length && (!cx_adapter_agreement_sha256((const BYTE *)request->payload, request->length, reply->revision)
            || !home_cache_replace(scope, path, request))) goto done;
    }
    ok = TRUE;
done:
    ReleaseMutex(mutex);
    CloseHandle(mutex);
    return ok && home_cache_access(scope);
}
