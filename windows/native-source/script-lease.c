#include "script-lease.h"
#include "adapter-account.h"
#include "json.h"

#define LEASE_URL_CAP 1024
#define LEASE_TOKEN_CAP 4096
#define LEASE_MINUTE 600000000ULL

typedef struct CX_SCRIPT_LEASE {
    WCHAR origin[LEASE_URL_CAP], path[LEASE_URL_CAP], token[LEASE_TOKEN_CAP], identity[65];
    ULONGLONG deadline, heartbeatAt;
    ULONGLONG startedAt;
    DWORD startedTick;
    /* 心跳是否走加密通道（origin 为 https://）。销毁指令只在此为真时执行：
       明文通道可被中间人原样注入 destroy:true，而本产品的「停止」本身就走
       完整清理链，所以明文销毁指令只能整条忽略，不能执行。 */
    BOOL secure;
} CX_SCRIPT_LEASE;

static CX_SCRIPT_LEASE lease_current;
static SRWLOCK lease_lifecycle = SRWLOCK_INIT;
static HANDLE lease_thread, lease_stop;
/* 销毁指令的独立唤醒事件：心跳线程置位后 SetEvent，宿主在任何等待点
   （CDP 就绪之前、端点等待、窗口消息轮询）都能立刻醒来处理 —— 消费端
   绝不依赖 CDP 注入通道是否可用。 */
static HANDLE lease_destroy_event;
static volatile LONG lease_active, lease_invalid;
/* 远程自毁指令标记（TiKuHelper 2026-12-06）：心跳线程在应答里看到
   字面 true 时置位，宿主线程在销毁路径读取。与 lease_invalid 分开：
   invalid 是「租约失效」（下轮直接失效停心跳），destroy 是「带确认的
   删除指令」（宿主要执行完整自毁链）。 */
static volatile LONG lease_destroy;
/* 明文通道上收到（因而被忽略的）销毁指令：仅供诊断上报，不参与任何动作。 */
static volatile LONG lease_destroy_ignored;

/* origin 是否以 https:// 开头（大小写不敏感）。只做前缀判断，不解析 URL ——
   path/origin 的一致性已由 cx_adapter_same_origin_path 校验。 */
static BOOL lease_secure_origin(const WCHAR *origin) {
    static const WCHAR scheme[] = L"https://";
    DWORD i;
    if (!origin) return FALSE;
    for (i = 0; scheme[i]; ++i) {
        WCHAR c = origin[i];
        if (!c) return FALSE;
        if (c >= L'A' && c <= L'Z') c = (WCHAR)(c - L'A' + L'a');
        if (c != scheme[i]) return FALSE;
    }
    return TRUE;
}

BOOL cx_script_identity(WCHAR *out, DWORD cap) {
    typedef BOOLEAN (APIENTRY *RANDOM_BYTES)(PVOID, ULONG);
    HMODULE library; RANDOM_BYTES random; BYTE bytes[32]; DWORD i;
    static const WCHAR hex[] = L"0123456789abcdef";
    if (!out || cap < 65) return FALSE;
    out[0] = 0;
    library = LoadLibraryW(L"advapi32.dll");
    if (!library) return FALSE;
    random = (RANDOM_BYTES)(void *)GetProcAddress(library, "SystemFunction036");
    if (!random || !random(bytes, sizeof(bytes))) { FreeLibrary(library); return FALSE; }
    for (i = 0; i < 32; ++i) { out[2 * i] = hex[bytes[i] >> 4]; out[2 * i + 1] = hex[bytes[i] & 15]; }
    out[64] = 0; SecureZeroMemory(bytes, sizeof(bytes)); FreeLibrary(library); return TRUE;
}

static ULONGLONG lease_now(void) {
    FILETIME time; ULARGE_INTEGER value;
    GetSystemTimeAsFileTime(&time); value.LowPart = time.dwLowDateTime; value.HighPart = time.dwHighDateTime;
    return value.QuadPart;
}

static ULONGLONG lease_effective_now(const CX_SCRIPT_LEASE *lease, ULONGLONG wall, DWORD tick) {
    ULONGLONG monotonic = lease->startedAt + (ULONGLONG)(tick - lease->startedTick) * 10000ULL;
    return wall > monotonic ? wall : monotonic;
}

static BOOL lease_digits(const WCHAR *value, DWORD length, WORD *result) {
    DWORD i; WORD n = 0;
    for (i = 0; i < length; ++i) {
        if (value[i] < L'0' || value[i] > L'9') return FALSE;
        n = (WORD)(n * 10 + value[i] - L'0');
    }
    *result = n; return TRUE;
}

static BOOL lease_parse_deadline(const WCHAR *text, ULONGLONG *deadline) {
    SYSTEMTIME st; FILETIME ft; ULARGE_INTEGER value; DWORD i = 19, digits = 0;
    WORD hours, minutes; ULONGLONG offset;
    if (!text || lstrlenW(text) < 20 || !deadline) return FALSE;
    ZeroMemory(&st, sizeof(st));
    if (text[4] != L'-' || text[7] != L'-' || text[10] != L'T' || text[13] != L':' || text[16] != L':'
        || !lease_digits(text, 4, &st.wYear) || !lease_digits(text + 5, 2, &st.wMonth)
        || !lease_digits(text + 8, 2, &st.wDay) || !lease_digits(text + 11, 2, &st.wHour)
        || !lease_digits(text + 14, 2, &st.wMinute) || !lease_digits(text + 17, 2, &st.wSecond)) return FALSE;
    if (text[i] == L'.') {
        ++i;
        while (text[i] >= L'0' && text[i] <= L'9') {
            if (digits < 3) st.wMilliseconds = (WORD)(st.wMilliseconds * 10 + text[i] - L'0');
            ++digits; ++i;
        }
        if (!digits) return FALSE;
        if (digits == 1) st.wMilliseconds *= 100;
        else if (digits == 2) st.wMilliseconds *= 10;
    }
    if (!SystemTimeToFileTime(&st, &ft)) return FALSE;
    value.LowPart = ft.dwLowDateTime; value.HighPart = ft.dwHighDateTime;
    if (text[i] == L'Z' && !text[i + 1]) { *deadline = value.QuadPart; return TRUE; }
    if ((text[i] != L'+' && text[i] != L'-') || lstrlenW(text + i) != 6 || text[i + 3] != L':'
        || !lease_digits(text + i + 1, 2, &hours) || !lease_digits(text + i + 4, 2, &minutes)
        || hours > 23 || minutes > 59) return FALSE;
    offset = (ULONGLONG)(hours * 60 + minutes) * LEASE_MINUTE;
    if (text[i] == L'+') { if (value.QuadPart < offset) return FALSE; value.QuadPart -= offset; }
    else value.QuadPart += offset;
    *deadline = value.QuadPart; return TRUE;
}

static BOOL lease_configure(CX_SCRIPT_LEASE *lease, const WCHAR *origin, const WCHAR *heartbeatUrl,
    const WCHAR *token, const WCHAR *identity, const WCHAR *expiresAt, ULONGLONG now, WCHAR *error, DWORD errorCap) {
    DWORD i;
    ZeroMemory(lease, sizeof(*lease));
    if (!origin || !token || !identity || lstrlenW(origin) >= LEASE_URL_CAP
        || !token[0] || lstrlenW(token) >= LEASE_TOKEN_CAP || lstrlenW(identity) != 64
        || !lease_parse_deadline(expiresAt, &lease->deadline) || lease->deadline <= now
        || !cx_adapter_same_origin_path(origin, heartbeatUrl, lease->path, LEASE_URL_CAP)) goto failed;
    for (i = 0; token[i]; ++i) if (token[i] < 33 || token[i] > 126) goto failed;
    for (i = 0; i < 64; ++i) if (!((identity[i] >= L'0' && identity[i] <= L'9') || (identity[i] >= L'a' && identity[i] <= L'f'))) goto failed;
    lstrcpyW(lease->origin, origin); lstrcpyW(lease->token, token); lstrcpyW(lease->identity, identity);
    lease->secure = lease_secure_origin(origin);
    lease->startedAt = now; lease->startedTick = GetTickCount();
    lease->heartbeatAt = now + LEASE_MINUTE; return TRUE;
failed:
    SecureZeroMemory(lease, sizeof(*lease));
    if (error && errorCap) lstrcpynW(error, L"脚本会话租约响应无效，未继续启动。", (int)errorCap);
    return FALSE;
}

/* A sensitive control can only be a flat, unambiguous data envelope. Keep
   the historical metadata optional, but never let an unknown member or a
   duplicate key accompany a control flag. */
static BOOL lease_fixed_control_fields(const char *body, const JT *tokens, int count) {
    unsigned seen = 0;
    int key;
    if (count < 5 || tokens[0].type != '{' || tokens[0].next != count) return FALSE;
    for (key = 1; key < count; key += 2) {
        int value = key + 1;
        unsigned field;
        if (value >= count || tokens[key].type != 's' || tokens[key].next != value
            || tokens[value].next != value + 1) return FALSE;
        if (jeq(body, tokens, key, "expiresAt")) field = 1;
        else if (jeq(body, tokens, key, "destroy")) field = 2;
        else if (jeq(body, tokens, key, "destroyReason")) field = 4;
        else if (jeq(body, tokens, key, "message")) field = 8;
        else return FALSE;
        if ((seen & field) || tokens[value].type != (field == 2 ? 'p' : 's')) return FALSE;
        seen |= field;
    }
    return (seen & 3) == 3;
}

static BOOL lease_poll(CX_SCRIPT_LEASE *lease, ULONGLONG now) {
    CX_ADAPTER_REPLY reply; WCHAR authorization[LEASE_TOKEN_CAP + 8], error[256]; BOOL ok;
    JT tokens[32]; int count, value; WCHAR expiresAt[64]; ULONGLONG responseDeadline;
    int destroy; BOOL destroyDirective = FALSE;
    if (now >= lease->deadline) return FALSE;
    if (now < lease->heartbeatAt) return TRUE;
    lstrcpyW(authorization, L"Bearer "); lstrcatW(authorization, lease->token);
    ZeroMemory(&reply, sizeof(reply));
    ok = cx_adapter_request_identity(lease->origin, L"POST", lease->path, authorization, lease->identity,
        NULL, 10000, 65536, &reply, error, 256) && reply.status >= 200 && reply.status < 300;
    if (ok) {
        count = jparse(reply.body, (int)reply.length, tokens, 32);
        value = count > 0 ? jkey(reply.body, tokens, 0, "expiresAt") : -1;
        ok = value >= 0 && jwstr(reply.body, tokens, value, expiresAt, 64)
            && lease_parse_deadline(expiresAt, &responseDeadline) && responseDeadline > now;
        /* 远程自毁（TiKuHelper 2026-12-06）：服务端销毁指令经心跳应答带回。
           只认 JSON 原始类型（type='p'）的字面 true —— 字符串 "true" 的
           token 同样指向 4 个字符 'true'，但 type='s'，必须区分；另外整个
           应答必须是扁平、无重复、无未知键的固定控制信封（lease_fixed_control_fields）。 */
        destroy = ok ? jkey(reply.body, tokens, 0, "destroy") : -1;
        if (ok && destroy >= 0 && tokens[destroy].type == 'p'
            && lease_fixed_control_fields(reply.body, tokens, count)) {
            const char *fragment = reply.body + tokens[destroy].start;
            DWORD length = (DWORD)(tokens[destroy].end - tokens[destroy].start);
            if (length == 4 && fragment[0] == 't' && fragment[1] == 'r' && fragment[2] == 'u' && fragment[3] == 'e')
                destroyDirective = TRUE;
        }
    }
    cx_adapter_reply_free(&reply); SecureZeroMemory(authorization, sizeof(authorization));
    /* 明文通道的销毁指令整条忽略：既不能执行（会被中间人伪造），也不能当作
       失效（本产品「停止」本身就走完整清理链，等于照样删光）。只留一个诊断
       标记，心跳照常继续，客户端不受任何影响。远程自毁因此要求 HTTPS。 */
    if (destroyDirective) {
        if (lease->secure) {
            InterlockedExchange(&lease_destroy, TRUE);
            if (lease_destroy_event) SetEvent(lease_destroy_event);
        } else InterlockedExchange(&lease_destroy_ignored, TRUE);
    }
    if (ok) lease->heartbeatAt = now + LEASE_MINUTE;
    return ok;
}

static DWORD WINAPI lease_work(LPVOID unused) {
    (void)unused;
    while (WaitForSingleObject(lease_stop, 250) == WAIT_TIMEOUT) {
        if (!lease_poll(&lease_current, lease_effective_now(&lease_current, lease_now(), GetTickCount()))) { InterlockedExchange(&lease_invalid, TRUE); break; }
    }
    return 0;
}

/* Caller holds lease_lifecycle. The worker does NOT acquire this lock. */
static void lease_join(void) {
    if (lease_stop) SetEvent(lease_stop);
    if (lease_thread) { WaitForSingleObject(lease_thread, INFINITE); CloseHandle(lease_thread); lease_thread = NULL; }
    if (lease_stop) { CloseHandle(lease_stop); lease_stop = NULL; }
}
static void lease_forget(void) {
    InterlockedExchange(&lease_active, FALSE);
    InterlockedExchange(&lease_invalid, FALSE);
    InterlockedExchange(&lease_destroy, FALSE);
    InterlockedExchange(&lease_destroy_ignored, FALSE);
    if (lease_destroy_event) ResetEvent(lease_destroy_event);
    SecureZeroMemory(&lease_current, sizeof(lease_current));
}

static void lease_stop_locked(void) { lease_join(); lease_forget(); }
void cx_script_lease_stop(void) {
    AcquireSRWLockExclusive(&lease_lifecycle);
    lease_stop_locked();
    if (lease_destroy_event) { CloseHandle(lease_destroy_event); lease_destroy_event = NULL; }
    ReleaseSRWLockExclusive(&lease_lifecycle);
}

void cx_script_lease_cancel(void) {
    AcquireSRWLockExclusive(&lease_lifecycle);
    if (cx_script_lease_active()) InterlockedExchange(&lease_invalid, TRUE);
    if (lease_stop) SetEvent(lease_stop);
    ReleaseSRWLockExclusive(&lease_lifecycle);
}

BOOL cx_script_lease_start(const WCHAR *origin, const WCHAR *heartbeatUrl,
    const WCHAR *token, const WCHAR *identity, const WCHAR *expiresAt, WCHAR *error, DWORD errorCap) {
    BOOL ok = FALSE;
    AcquireSRWLockExclusive(&lease_lifecycle);
    lease_stop_locked();
    if (!lease_configure(&lease_current, origin, heartbeatUrl, token, identity, expiresAt, lease_now(), error, errorCap)) goto done;
    lease_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!lease_destroy_event) lease_destroy_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (lease_stop) lease_thread = CreateThread(NULL, 0, lease_work, NULL, 0, NULL);
    if (!lease_thread) { lease_stop_locked(); goto done; }
    InterlockedExchange(&lease_active, TRUE); ok = TRUE;
done:
    ReleaseSRWLockExclusive(&lease_lifecycle);
    return ok;
}

BOOL cx_script_lease_active(void) { return InterlockedCompareExchange(&lease_active, 0, 0) != 0; }
BOOL cx_script_lease_destroyed(void) { return InterlockedCompareExchange(&lease_destroy, 0, 0) != 0; }
BOOL cx_script_lease_destroy_ignored(void) { return InterlockedCompareExchange(&lease_destroy_ignored, 0, 0) != 0; }
HANDLE cx_script_lease_destroy_event(void) { return lease_destroy_event; }
static BOOL lease_live_locked(void) {
    return !InterlockedCompareExchange(&lease_invalid, 0, 0)
        && lease_effective_now(&lease_current, lease_now(), GetTickCount()) < lease_current.deadline;
}
BOOL cx_script_lease_valid(void) {
    BOOL ok;
    AcquireSRWLockShared(&lease_lifecycle);
    ok = !cx_script_lease_active() || lease_live_locked();
    ReleaseSRWLockShared(&lease_lifecycle);
    return ok;
}

/* Caller holds lease_lifecycle. Identity and deadline never change in the
   heartbeat worker, and a replacement is synchronized by this lock. */
static BOOL lease_matches_grant_locked(const CX_OWNED_RUN_GRANT *grant) {
    return grant && cx_script_lease_active()
        && (((ULONGLONG)grant->expires.dwHighDateTime << 32) | grant->expires.dwLowDateTime) == lease_current.deadline
        && !lstrcmpW(grant->service,lease_current.origin)
        && !lstrcmpW(grant->token,lease_current.token) && !lstrcmpW(grant->identity,lease_current.identity);
}

BOOL cx_script_lease_current_grant(const CX_OWNED_RUN_GRANT *grant) {
    BOOL ok;
    AcquireSRWLockShared(&lease_lifecycle);
    ok = lease_matches_grant_locked(grant) && lease_live_locked();
    ReleaseSRWLockShared(&lease_lifecycle);
    return ok;
}

typedef struct LEASE_END {
    WCHAR origin[LEASE_URL_CAP], path[64], authorization[LEASE_TOKEN_CAP + 8], identity[65];
} LEASE_END;

static BOOL lease_prepare_end(LEASE_END *end, const CX_SCRIPT_LEASE *lease) {
    static const WCHAR prefix[] = L"/api/script-command/";
    DWORD i, code = ARRAYSIZE(prefix)-1, len = (DWORD)lstrlenW(lease->path);
    if (!cx_adapter_agreement_base(lease->origin, end->origin, ARRAYSIZE(end->origin))) return FALSE;
    for (i=8; end->origin[i]; ++i) if (end->origin[i]==L'/') return FALSE;
    /* Compatibility heartbeat paths continue working but cannot select any end
       URL. Only the exact server-issued short-code route has a sibling end. */
    if (len <= code || CompareStringOrdinal(lease->path, code, prefix, code, FALSE) != CSTR_EQUAL) return FALSE;
    for (i=code; lease->path[i] && lease->path[i]!=L'/'; ++i) {
        WCHAR c=lease->path[i];
        if (i-code >= 16 || !((c>=L'0' && c<=L'9') || (c>=L'a' && c<=L'z') || (c>=L'A' && c<=L'Z'))) return FALSE;
    }
    if (i==code || lstrcmpW(lease->path+i,L"/heartbeat")) return FALSE;
    CopyMemory(end->path,lease->path,i*sizeof(WCHAR)); lstrcpyW(end->path+i,L"/end");
    len=(DWORD)lstrlenW(lease->token);
    if (len<19 || lease->token[0]!=L's' || lease->token[1]!=L'r' || lease->token[2]!=L'_') return FALSE;
    for (i=3;i<len;++i) {
        WCHAR c=lease->token[i];
        if (!((c>=L'0'&&c<=L'9') || (c>=L'a'&&c<=L'z') || (c>=L'A'&&c<=L'Z') || c==L'-' || c==L'_')) return FALSE;
    }
    lstrcpyW(end->authorization,L"Bearer "); lstrcpyW(end->authorization+7,lease->token);
    lstrcpyW(end->identity,lease->identity);
    return TRUE;
}

BOOL cx_script_lease_end(const CX_OWNED_RUN_GRANT *grant) {
    LEASE_END *end=NULL; CX_ADAPTER_REPLY reply={0}; BOOL send=FALSE, confirmed=FALSE;
    AcquireSRWLockExclusive(&lease_lifecycle);
    if (lease_matches_grant_locked(grant)) {
        lease_join();
        if (lease_live_locked()) {
            end=(LEASE_END *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*end));
            send=end && lease_prepare_end(end,&lease_current);
        }
        lease_forget();
    }
    ReleaseSRWLockExclusive(&lease_lifecycle);
    /* A replacement may now exist; the request owns a snapshot of the old
       credential only. Network failure cannot delay or undo local invalidation. */
    if (send) confirmed=cx_adapter_request_identity(end->origin,L"POST",end->path,
        end->authorization,end->identity,NULL,1500,1024,&reply,NULL,0) && reply.status==204 && !reply.length;
    cx_adapter_reply_free(&reply);
    if (end) { SecureZeroMemory(end,sizeof(*end)); HeapFree(GetProcessHeap(),0,end); }
    return confirmed;
}
