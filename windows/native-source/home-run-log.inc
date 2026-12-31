/* Segmented native-host audit uploader for EXE-owned multi-browser sessions.
   Included by home.c so it shares the same redacted audit memory format as
   the exam host while streaming bounded UTF-8 delta chunks (<= 32 KiB) while
   the browser runs and sealing the launch row upon close/exit. */
#define HOME_RUN_LOG_PERIODIC_MS 5000UL
#define HOME_RUN_LOG_EAGER_BYTES (16UL * 1024UL)

struct HOME_RUN_LOG {
    CX_AUDIT *audit;
    SRWLOCK lock;
    volatile LONG refs;
    volatile LONG revoked;
    LONG revocationEpoch;
    DWORD uploadedOffset;
    DWORD chunkIndex;
    DWORD lastFlushAt;
    DWORD nextRetryAt;
    DWORD failures;
    DWORD startedTick;
    DWORD browserPid;
    DWORD lastCriticalTick;
    BOOL inFlight;
    BOOL finishing;
    BOOL finalized;
    BOOL rejected;
    WCHAR base[CX_HOME_ADAPTER_URL_CAP];
    WCHAR key[CX_HOME_API_KEY_CAP];
    WCHAR proof[48];
    char browserName[24];
    char lastCritical[224];
    char version[28], device[129], browser[129], launch[37], startedAtText[25];
};

static volatile LONG home_run_log_revocation_epoch;
static SRWLOCK home_run_log_sync_lock = SRWLOCK_INIT;
static LONG home_run_log_active;
static HANDLE home_run_log_idle;
static INIT_ONCE home_run_log_once = INIT_ONCE_STATIC_INIT;
static HOME_STATE *volatile home_crash_state;
static LPTOP_LEVEL_EXCEPTION_FILTER home_prev_exception_filter;
static volatile LONG home_crash_filter_entered;

static BOOL CALLBACK home_run_log_init_sync(PINIT_ONCE once, PVOID param, PVOID *ctx) {
    (void)once; (void)param; (void)ctx;
    home_run_log_idle = CreateEventW(NULL, TRUE, TRUE, NULL);
    return home_run_log_idle != NULL;
}

static void home_run_log_track_enter(void) {
    if (!InitOnceExecuteOnce(&home_run_log_once, home_run_log_init_sync, NULL, NULL)) return;
    AcquireSRWLockExclusive(&home_run_log_sync_lock);
    if (++home_run_log_active == 1 && home_run_log_idle) ResetEvent(home_run_log_idle);
    ReleaseSRWLockExclusive(&home_run_log_sync_lock);
}

static void home_run_log_track_leave(void) {
    AcquireSRWLockExclusive(&home_run_log_sync_lock);
    if (home_run_log_active > 0 && --home_run_log_active == 0 && home_run_log_idle)
        SetEvent(home_run_log_idle);
    ReleaseSRWLockExclusive(&home_run_log_sync_lock);
}

static void home_run_log_drain(DWORD timeoutMs) {
    HANDLE idle = NULL;
    AcquireSRWLockShared(&home_run_log_sync_lock);
    if (home_run_log_active > 0) idle = home_run_log_idle;
    ReleaseSRWLockShared(&home_run_log_sync_lock);
    if (idle) WaitForSingleObject(idle, timeoutMs);
}

static void home_run_log_release(HOME_RUN_LOG *log) {
    if (!log) return;
    if (InterlockedDecrement(&log->refs) != 0) return;
    if (log->audit) cx_audit_close(log->audit);
    SecureZeroMemory(log, sizeof(*log));
    HeapFree(GetProcessHeap(), 0, log);
}

static void home_run_log_revoke(HOME_RUN_LOG *log) {
    if (log) InterlockedExchange(&log->revoked, 1);
}

static void home_run_log_revoke_all(void) {
    InterlockedIncrement(&home_run_log_revocation_epoch);
}

static void home_run_log_event(HOME_RUN_LOG *log, const char *level, const char *event, const char *message) {
    WCHAR error[256];
    const char *zhEvent = cx_log_event_zh(event);
    if (!log) return;
    AcquireSRWLockExclusive(&log->lock);
    if ((lstrcmpA(level, "error") == 0 || lstrcmpA(level, "warn") == 0)
        && lstrcmpA(event, "report") != 0 && lstrcmpA(event, "stop") != 0) {
        char snippet[128], buf[224];
        cx_log_copy_utf8_trunc(snippet, sizeof(snippet), message ? message : "");
        wsprintfA(buf, "[%s] %s", zhEvent, snippet);
        cx_log_copy_utf8_trunc(log->lastCritical, sizeof(log->lastCritical), buf);
        log->lastCriticalTick = GetTickCount();
        if (!log->lastCriticalTick) log->lastCriticalTick = 1;
    }
    if (log->audit) (void)cx_audit_log(log->audit, cx_log_level_zh(level), zhEvent, message, error, ARRAYSIZE(error));
    ReleaseSRWLockExclusive(&log->lock);
}

static void home_run_log_format_last_critical(HOME_RUN_LOG *log, char *out, DWORD cap) {
    DWORD at = 0;
    char text[160];
    if (!out || cap < 8) return;
    out[0] = 0; text[0] = 0;
    if (log) {
        AcquireSRWLockShared(&log->lock);
        if (log->lastCriticalTick && log->lastCritical[0]) {
            cx_log_copy_utf8_trunc(text, sizeof(text), log->lastCritical);
            at = log->lastCriticalTick;
        }
        ReleaseSRWLockShared(&log->lock);
    }
    if (!at || !text[0]) {
        lstrcpynA(out, "无", (int)cap);
        return;
    }
    {
        char full[256];
        wsprintfA(full, "%s（距结束%lums）", text, (unsigned long)(GetTickCount() - at));
        cx_log_copy_utf8_trunc(out, cap, full);
    }
}

static void home_run_log_browser_label(const WCHAR *browser, char *out, DWORD cap) {
    if (!out || !cap) return;
    if (!browser || !browser[0]) { lstrcpynA(out, "浏览器", (int)cap); return; }
    if (!lstrcmpiW(browser, L"edge")) { lstrcpynA(out, "Edge", (int)cap); return; }
    if (!lstrcmpiW(browser, L"chrome")) { lstrcpynA(out, "Chrome", (int)cap); return; }
    cx_log_sanitize_wide(browser, out, cap);
    if (!out[0]) lstrcpynA(out, "浏览器", (int)cap);
}

static DWORD home_run_log_pick_chunk_len(const char *data, DWORD available) {
    DWORD limit = available > CX_NATIVE_RUN_LOG_CHUNK_BYTES ? CX_NATIVE_RUN_LOG_CHUNK_BYTES : available;
    DWORD i;
    if (limit == available) return limit;
    /* Break on a newline boundary in the upper half when possible. */
    for (i = limit; i > limit / 2; --i) {
        if (data[i - 1] == '\n') return i;
    }
    /* Never split a multi-byte UTF-8 sequence (continuation bytes 10xxxxxx). */
    while (limit > 1 && (((BYTE)data[limit]) & 0xC0) == 0x80) --limit;
    return limit ? limit : 1;
}

static void home_run_log_flush_segments(HOME_RUN_LOG *log, BOOL forceFinal) {
    DWORD steps = 0, maxSteps = forceFinal ? 96UL : 6UL;
    while (steps < maxSteps) {
        const char *text = NULL;
        DWORD totalLength = 0, lines = 0, offset = 0, chunkIndex = 0, chunkLen = 0, expectedOffset = 0;
        BOOL truncated = FALSE, finishing = FALSE, inProgress = TRUE;
        char *copy = NULL;
        CX_RUN_LOG_SEGMENT_STATUS res;
        if (InterlockedCompareExchange(&log->revoked, 0, 0)
            || InterlockedCompareExchange(&home_run_log_revocation_epoch, 0, 0) != log->revocationEpoch)
            break;
        AcquireSRWLockExclusive(&log->lock);
        if (log->rejected || log->finalized || !log->audit
            || !cx_audit_snapshot(log->audit, &text, &totalLength, &lines, &truncated)) {
            ReleaseSRWLockExclusive(&log->lock);
            break;
        }
        finishing = forceFinal || log->finishing;
        if (log->uploadedOffset > totalLength) log->uploadedOffset = totalLength;
        offset = log->uploadedOffset;
        chunkIndex = log->chunkIndex;
        if (totalLength > offset) {
            chunkLen = home_run_log_pick_chunk_len(text + offset, totalLength - offset);
            copy = (char *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)chunkLen + 1);
            if (copy) {
                CopyMemory(copy, text + offset, chunkLen);
                copy[chunkLen] = 0;
            }
        }
        inProgress = !(finishing && offset + chunkLen >= totalLength);
        ReleaseSRWLockExclusive(&log->lock);

        if (chunkLen > 0 && !copy) break;
        if (chunkLen == 0 && (offset == 0 || inProgress)) {
            if (copy) HeapFree(GetProcessHeap(), 0, copy);
            break;
        }

        res = cx_adapter_report_native_browser_run_log_segment(
            log->base, log->key, log->proof, log->version, log->device, log->browser,
            log->launch, log->startedAtText, offset, chunkIndex, inProgress,
            copy ? copy : "", chunkLen, truncated, &expectedOffset);
        if (copy) {
            SecureZeroMemory(copy, chunkLen);
            HeapFree(GetProcessHeap(), 0, copy);
        }

        AcquireSRWLockExclusive(&log->lock);
        log->lastFlushAt = GetTickCount();
        if (res == CX_RUN_LOG_SEG_OK) {
            log->uploadedOffset = offset + chunkLen;
            log->chunkIndex = chunkIndex + 1;
            log->failures = 0;
            log->nextRetryAt = 0;
            if (!inProgress) log->finalized = TRUE;
        } else if (res == CX_RUN_LOG_SEG_MISMATCH) {
            if (expectedOffset <= totalLength) {
                log->uploadedOffset = expectedOffset;
                log->failures = 0;
                log->nextRetryAt = 0;
            } else {
                log->rejected = TRUE;
            }
        } else if (res == CX_RUN_LOG_SEG_REJECTED) {
            log->rejected = TRUE;
        } else {
            DWORD shift = log->failures < 4 ? log->failures : 4;
            DWORD delayMs = 2000UL << shift;
            if (delayMs > 30000UL) delayMs = 30000UL;
            ++log->failures;
            log->nextRetryAt = log->lastFlushAt + delayMs;
        }
        ReleaseSRWLockExclusive(&log->lock);

        ++steps;
        if (res == CX_RUN_LOG_SEG_REJECTED || res == CX_RUN_LOG_SEG_RETRY) break;
        if (res == CX_RUN_LOG_SEG_OK && !inProgress) break;
    }
}

static DWORD WINAPI home_run_log_upload_work(LPVOID opaque) {
    HOME_RUN_LOG *log = (HOME_RUN_LOG *)opaque;
    if (log) {
        for (;;) {
            BOOL finalizing = FALSE;
            if (!InterlockedCompareExchange(&log->revoked, 0, 0)
                && InterlockedCompareExchange(&home_run_log_revocation_epoch, 0, 0) == log->revocationEpoch) {
                AcquireSRWLockShared(&log->lock);
                finalizing = log->finishing;
                ReleaseSRWLockShared(&log->lock);
                home_run_log_flush_segments(log, finalizing);
            }
            AcquireSRWLockExclusive(&log->lock);
            if (!finalizing && log->finishing && !log->finalized && !log->rejected
                && !InterlockedCompareExchange(&log->revoked, 0, 0)
                && InterlockedCompareExchange(&home_run_log_revocation_epoch, 0, 0) == log->revocationEpoch) {
                ReleaseSRWLockExclusive(&log->lock);
                continue;
            }
            log->inFlight = FALSE;
            ReleaseSRWLockExclusive(&log->lock);
            break;
        }
        home_run_log_release(log);
    }
    home_run_log_track_leave();
    return 0;
}

static void home_run_log_tick(HOME_RUN_LOG *log) {
    const char *text = NULL;
    DWORD totalLength = 0, lines = 0, now;
    BOOL truncated = FALSE, shouldSend = FALSE;
    if (!log) return;
    if (InterlockedCompareExchange(&log->revoked, 0, 0)
        || InterlockedCompareExchange(&home_run_log_revocation_epoch, 0, 0) != log->revocationEpoch)
        return;
    now = GetTickCount();
    AcquireSRWLockExclusive(&log->lock);
    if (!log->inFlight && !log->finalized && !log->rejected && log->audit
        && cx_audit_snapshot(log->audit, &text, &totalLength, &lines, &truncated)
        && totalLength > log->uploadedOffset) {
        BOOL retryDue = !log->nextRetryAt || (LONG)(now - log->nextRetryAt) >= 0;
        DWORD delta = totalLength - log->uploadedOffset;
        if (retryDue && (log->uploadedOffset == 0 || delta >= HOME_RUN_LOG_EAGER_BYTES
            || !log->lastFlushAt || now - log->lastFlushAt >= HOME_RUN_LOG_PERIODIC_MS)) {
            log->inFlight = TRUE;
            InterlockedIncrement(&log->refs);
            shouldSend = TRUE;
        }
    }
    ReleaseSRWLockExclusive(&log->lock);
    if (shouldSend) {
        home_run_log_track_enter();
        if (!QueueUserWorkItem(home_run_log_upload_work, log, WT_EXECUTEDEFAULT)) {
            (void)home_run_log_upload_work(log);
        }
    }
}

static void home_run_log_finish_sync(HOME_RUN_LOG *log) {
    BOOL runHere = FALSE;
    DWORD waited = 0;
    if (!log) return;
    for (;;) {
        AcquireSRWLockExclusive(&log->lock);
        log->finishing = TRUE;
        if (!log->inFlight) {
            log->inFlight = TRUE;
            runHere = TRUE;
            ReleaseSRWLockExclusive(&log->lock);
            break;
        }
        ReleaseSRWLockExclusive(&log->lock);
        if (waited >= 8000) break;
        Sleep(25);
        waited += 25;
    }
    if (runHere) {
        if (!InterlockedCompareExchange(&log->revoked, 0, 0)
            && InterlockedCompareExchange(&home_run_log_revocation_epoch, 0, 0) == log->revocationEpoch) {
            home_run_log_flush_segments(log, TRUE);
        }
        AcquireSRWLockExclusive(&log->lock);
        log->inFlight = FALSE;
        ReleaseSRWLockExclusive(&log->lock);
    }
    home_run_log_release(log);
}

static void home_run_log_finish(HOME_RUN_LOG *log) {
    BOOL queueWorker = FALSE;
    if (!log) return;
    AcquireSRWLockExclusive(&log->lock);
    log->finishing = TRUE;
    if (!log->inFlight) {
        log->inFlight = TRUE;
        InterlockedIncrement(&log->refs);
        queueWorker = TRUE;
    }
    ReleaseSRWLockExclusive(&log->lock);
    if (queueWorker) {
        home_run_log_track_enter();
        if (!QueueUserWorkItem(home_run_log_upload_work, log, WT_EXECUTEDEFAULT)) {
            (void)home_run_log_upload_work(log);
        }
    }
    home_run_log_release(log);
}

static BOOL home_run_log_begin(HOME_STATE *state, HOME_SESSION_SLOT *slot) {
    HOME_RUN_LOG *log;
    CX_OPTIONS *auditOptions = NULL;
    WCHAR uuid[37], error[256] = {0};
    FILETIME started;
    SYSTEMTIME utc;
    if (!state || !slot || !slot->native || !slot->session || !slot->instance[0]
        || home_agreement_withdrawal_held(state) || home_notice_changed(state)) return FALSE;
    log = (HOME_RUN_LOG *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*log));
    if (!log) return FALSE;
    InitializeSRWLock(&log->lock);
    log->refs = 1;
    log->revocationEpoch = InterlockedCompareExchange(&home_run_log_revocation_epoch, 0, 0);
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
    log->startedTick = GetTickCount();
    log->browserPid = cx_browser_pid(slot->session);
    home_run_log_browser_label(slot->browser, log->browserName, sizeof(log->browserName));
    {
        char osVer[64], startMsg[320], readyMsg[256];
        DWORD idx, activeSessions = 0;
        for (idx = 0; idx < state->sessionCapacity; ++idx) {
            if (state->sessions && state->sessions[idx].session) ++activeSessions;
        }
        cx_log_os_version_utf8(osVer, sizeof(osVer));
        wsprintfA(startMsg,
                  "原生多浏览器宿主会话已启动（宿主PID=%lu，系统=%s，浏览器=%s，浏览器PID=%lu，扩展版本=%s，当前活跃会话数=%lu）",
                  (unsigned long)GetCurrentProcessId(), osVer, log->browserName,
                  (unsigned long)log->browserPid, log->version[0] ? log->version : "未知",
                  (unsigned long)activeSessions);
        home_run_log_event(log, "info", "start", startMsg);
        wsprintfA(readyMsg,
                  "独立浏览器进程、签名扩展、隔离用户资料与初始学习页面均已就绪（浏览器UUID=%s）",
                  log->browser);
        home_run_log_event(log, "info", "browser", readyMsg);
    }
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

static LONG WINAPI home_unhandled_exception_filter(EXCEPTION_POINTERS *exceptionInfo) {
    HOME_STATE *state = home_crash_state;
    DWORD code = 0, flags = 0, rva = 0, i;
    PVOID addr = NULL;
    char modName[96], msg[448];
    if (InterlockedExchange(&home_crash_filter_entered, 1) == 0 && state) {
        /* 第一时间无锁释放可能持有的脚本运行租约，绝不让多浏览器日志上传阻塞立即重启。 */
        cx_script_lease_end_emergency();
        if (exceptionInfo && exceptionInfo->ExceptionRecord) {
            code = exceptionInfo->ExceptionRecord->ExceptionCode;
            flags = exceptionInfo->ExceptionRecord->ExceptionFlags;
            addr = exceptionInfo->ExceptionRecord->ExceptionAddress;
        }
        cx_log_module_from_addr(addr, modName, sizeof(modName), &rva);
        wsprintfA(msg,
                  "原生多浏览器宿主发生未捕获异常（闪退）：异常码=0x%08lX（%s），标志=0x%08lX，模块=%s+0x%08lX，线程ID=%lu",
                  (unsigned long)code, cx_log_exit_code_zh(code), (unsigned long)flags,
                  modName, (unsigned long)rva, (unsigned long)GetCurrentThreadId());
        for (i = 0; i < state->sessionCapacity; ++i) {
            HOME_RUN_LOG *log = state->sessions ? state->sessions[i].runLog : NULL;
            if (!log) continue;
            home_run_log_event(log, "error", "crash", msg);
            home_run_log_flush_segments(log, TRUE);
        }
    }
    if (home_prev_exception_filter) return home_prev_exception_filter(exceptionInfo);
    return EXCEPTION_CONTINUE_SEARCH;
}
