/* Complete native-host audit for EXE-owned multi-browser sessions.
   Included by home.c so it can use the same redacted audit memory format as
   the exam host without creating another logging stack. */
struct HOME_RUN_LOG {
    CX_AUDIT *audit;
    WCHAR base[CX_HOME_ADAPTER_URL_CAP];
    WCHAR key[CX_HOME_API_KEY_CAP];
    WCHAR proof[48];
    char version[28], device[129], browser[129], launch[37], startedAtText[25];
};

static void home_run_log_event(HOME_RUN_LOG *log, const char *level, const char *event, const char *message) {
    WCHAR error[256];
    if (log && log->audit) (void)cx_audit_log(log->audit, level, event, message, error, ARRAYSIZE(error));
}

static DWORD WINAPI home_run_log_upload_work(LPVOID opaque) {
    HOME_RUN_LOG *log = (HOME_RUN_LOG *)opaque;
    const char *text = NULL;
    DWORD length = 0, lines = 0;
    BOOL truncated = FALSE;
    if (log && log->audit && cx_audit_snapshot(log->audit, &text, &length, &lines, &truncated)) {
        (void)cx_adapter_report_native_browser_run_log(log->base, log->key, log->proof, log->version,
            log->device, log->browser, log->launch, log->startedAtText, text, length, truncated);
    }
    if (log) {
        if (log->audit) cx_audit_close(log->audit);
        SecureZeroMemory(log, sizeof(*log));
        HeapFree(GetProcessHeap(), 0, log);
    }
    return 0;
}

static void home_run_log_finish(HOME_RUN_LOG *log) {
    if (!log) return;
    if (!QueueUserWorkItem(home_run_log_upload_work, log, WT_EXECUTEDEFAULT)) {
        (void)home_run_log_upload_work(log);
    }
}

static BOOL home_run_log_begin(HOME_STATE *state, HOME_SESSION_SLOT *slot) {
    HOME_RUN_LOG *log;
    CX_OPTIONS *auditOptions = NULL;
    WCHAR uuid[37], error[256] = {0};
    FILETIME started;
    SYSTEMTIME utc;
    if (!state || !slot || !slot->native || !slot->session || !slot->instance[0]) return FALSE;
    log = (HOME_RUN_LOG *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*log));
    if (!log) return FALSE;
    lstrcpynW(log->base, slot->native->owner.base, ARRAYSIZE(log->base));
    lstrcpynW(log->key, slot->native->owner.key, ARRAYSIZE(log->key));
    lstrcpynW(log->proof, slot->native->owner.proof, ARRAYSIZE(log->proof));
    started = state->pendingReadyAt;
    if (!started.dwLowDateTime && !started.dwHighDateTime) GetSystemTimeAsFileTime(&started);
    if (!log->base[0] || !log->key[0] || !log->proof[0]
        || !cx_device_uuid_v4(uuid, ARRAYSIZE(uuid))
        || !cx_or_ascii(uuid, log->launch, sizeof(log->launch))
        || !cx_or_ascii(slot->native->owner.device, log->device, sizeof(log->device))
        || !cx_or_ascii(slot->instance, log->browser, sizeof(log->browser))
        || !cx_or_ascii(slot->version, log->version, sizeof(log->version))
        || !FileTimeToSystemTime(&started, &utc) || utc.wYear < 2000 || utc.wYear > 9999) goto failed;
    wsprintfA(log->startedAtText, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ", (UINT)utc.wYear,
        (UINT)utc.wMonth, (UINT)utc.wDay, (UINT)utc.wHour, (UINT)utc.wMinute, (UINT)utc.wSecond, (UINT)utc.wMilliseconds);
    auditOptions = (CX_OPTIONS *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*auditOptions));
    if (!auditOptions) goto failed;
    *auditOptions = *state->options;
    auditOptions->noDiskWrite = TRUE;
    auditOptions->logFileEnabled = FALSE;
    auditOptions->quiet = TRUE;
    auditOptions->reportPath[0] = 0;
    log->audit = cx_audit_create(auditOptions, error, ARRAYSIZE(error));
    SecureZeroMemory(auditOptions, sizeof(*auditOptions));
    HeapFree(GetProcessHeap(), 0, auditOptions);
    auditOptions = NULL;
    if (!log->audit) goto failed;
    slot->runLog = log;
    home_run_log_event(log, "info", "start", "Native multi-browser host started");
    home_run_log_event(log, "info", "browser", "Browser process, extension, and initial page are ready");
    return TRUE;
failed:
    if (auditOptions) {
        SecureZeroMemory(auditOptions, sizeof(*auditOptions));
        HeapFree(GetProcessHeap(), 0, auditOptions);
    }
    if (log->audit) cx_audit_close(log->audit);
    SecureZeroMemory(log, sizeof(*log));
    HeapFree(GetProcessHeap(), 0, log);
    return FALSE;
}
