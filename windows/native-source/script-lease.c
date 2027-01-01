#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef CX_CONTROL_REJECTION_ONLY
#include <winsock2.h>
#include <ws2tcpip.h>
#endif
#include "script-lease.h"
#include "adapter-account.h"
#include "json.h"

#define LEASE_URL_CAP 1024
#define LEASE_TOKEN_CAP 4096
#define LEASE_SECOND 10000000ULL
#define LEASE_MINUTE 600000000ULL
/* 心跳周期 15 秒（处于 10s-20s 区间）；断网/5xx 期间每 10 秒重试，连续超过 1 分钟自动失效触发断网自毁。 */
#define LEASE_HEARTBEAT_INTERVAL (15ULL * LEASE_SECOND)
#define LEASE_HEARTBEAT_RETRY_INTERVAL (10ULL * LEASE_SECOND)
#define LEASE_DISCONNECT_LIMIT LEASE_MINUTE

typedef struct CX_SCRIPT_LEASE {
    WCHAR origin[LEASE_URL_CAP], path[LEASE_URL_CAP], token[LEASE_TOKEN_CAP], identity[65];
    WCHAR udpHost[256];
    char shortCode[24], tokenHashHex[65], identityHashHex[65];
    USHORT udpEndPort;
    ULONGLONG deadline, heartbeatAt, lastHeartbeatOkAt;
    ULONGLONG startedAt;
    DWORD startedTick;
    /* 心跳是否走加密通道（origin 为 https://）。销毁指令按激活源判定：
       HTTPS 激活只认该 HTTPS 源；私网 IP 的明文激活仅作测试，也只在本次
       精确绑定的源上生效。公网明文永远不产生销毁资格。 */
    BOOL secure;
} CX_SCRIPT_LEASE;

typedef struct LEASE_UDP_TARGET {
    char shortCode[24];
    char tokenHashHex[65];
    char identityHashHex[65];
    WCHAR host[256];
    USHORT port;
#ifndef CX_CONTROL_REJECTION_ONLY
    SOCKADDR_STORAGE addr;
    int addrLen;
    BOOL addrReady;
#endif
} LEASE_UDP_TARGET;

typedef struct LEASE_EMERGENCY_SNAPSHOT {
    LEASE_UDP_TARGET udp;
    BOOL httpsReady;
    WCHAR httpsOrigin[LEASE_URL_CAP];
    WCHAR httpsPath[64];
    WCHAR httpsAuth[LEASE_TOKEN_CAP + 8];
    WCHAR httpsIdentity[65];
} LEASE_EMERGENCY_SNAPSHOT;

static CX_SCRIPT_LEASE lease_current;
static LEASE_EMERGENCY_SNAPSHOT lease_emergency;
/* 0=空, 1=写入中, 2=就绪, 3=已被崩溃/信号兜底消费 */
static volatile LONG lease_emergency_state;
/* 后台线程无锁预解析 UDP 目标地址，严禁在 worker 中获取 lease_lifecycle 以免与 lease_join 死锁。 */
static volatile LONG lease_udp_port_pending;
static volatile LONG lease_udp_resolved_port;
#ifndef CX_CONTROL_REJECTION_ONLY
static SOCKADDR_STORAGE lease_udp_resolved_addr;
static int lease_udp_resolved_len;
#endif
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
/* 最近一次租约失效原因与 HTTP 状态码，用于区分租约心跳失败和客户端自身退出。 */
static volatile LONG lease_last_failure;
static volatile LONG lease_last_http_status;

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

static WCHAR lease_lower(WCHAR c) {
    return (c >= L'A' && c <= L'Z') ? (WCHAR)(c - L'A' + L'a') : c;
}

static BOOL lease_prefix_text(const WCHAR *text, const WCHAR *prefix, DWORD count) {
    DWORD i;
    if (!text || !prefix) return FALSE;
    for (i = 0; i < count; ++i) {
        if (!text[i] || lease_lower(text[i]) != lease_lower(prefix[i])) return FALSE;
    }
    return TRUE;
}

static BOOL lease_digits_value(const WCHAR *text, DWORD count, DWORD *value) {
    DWORD i, n = 0;
    if (!text || !value || count == 0 || count > 3) return FALSE;
    for (i = 0; i < count; ++i) {
        if (text[i] < L'0' || text[i] > L'9') return FALSE;
        n = n * 10 + (DWORD)(text[i] - L'0');
    }
    *value = n;
    return TRUE;
}

static BOOL lease_private_ipv4(const WCHAR *host, DWORD length) {
    DWORD octet[4], used = 0, start = 0, i, value;
    for (i = 0; i <= length; ++i) {
        if (i == length || host[i] == L'.') {
            if (used >= 4 || !lease_digits_value(host + start, i - start, &value) || value > 255) return FALSE;
            octet[used++] = value;
            start = i + 1;
        } else if (host[i] < L'0' || host[i] > L'9') return FALSE;
    }
    if (used != 4) return FALSE;
    return octet[0] == 10 || octet[0] == 127
        || (octet[0] == 172 && octet[1] >= 16 && octet[1] <= 31)
        || (octet[0] == 192 && octet[1] == 168)
        || (octet[0] == 169 && octet[1] == 254);
}

static BOOL lease_private_host(const WCHAR *host, DWORD length) {
    static const WCHAR localhost[] = L"localhost";
    DWORD i, prefix;
    if (!host || length == 0) return FALSE;
    if (length == 9 && lease_prefix_text(host, localhost, 9)) return TRUE;
    if (host[0] == L'[') {
        if (length < 4 || host[length - 1] != L']') return FALSE;
        if (length == 5 && host[1] == L':' && host[2] == L':' && host[3] == L'1') return TRUE;
        /* fc00::/7（唯一本地）与 fe80::/10（链路本地）。 */
        if (length >= 4 && lease_lower(host[1]) == L'f'
            && (lease_lower(host[2]) == L'c' || lease_lower(host[2]) == L'd')) return TRUE;
        if (length >= 5 && lease_lower(host[1]) == L'f' && lease_lower(host[2]) == L'e'
            && (lease_lower(host[3]) == L'8' || lease_lower(host[3]) == L'9'
                || lease_lower(host[3]) == L'a' || lease_lower(host[3]) == L'b')) return TRUE;
        return FALSE;
    }
    if (lease_private_ipv4(host, length)) return TRUE;
    /* 与应用层的私网判定一致：localhost 的子域仍属于本机测试命名。 */
    if (length > 10) {
        prefix = length - 10;
        if (host[prefix] == L'.' && lease_prefix_text(host + prefix + 1, localhost, 9)) {
            for (i = 0; i < prefix; ++i) {
                WCHAR c = lease_lower(host[i]);
                if (!((c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9') || c == L'-' || c == L'.')) return FALSE;
            }
            return TRUE;
        }
    }
    return FALSE;
}

/* 只有 https:// 或“私网字面量 + http://”的激活源才拥有销毁资格。
   这里只判断源本身；它还必须与本次 lease->origin 完全一致并由同源路径
   校验约束，绝不接受临时改投到 localhost 或另一个局域网地址的响应。 */
static BOOL lease_destroy_origin_allowed(const WCHAR *origin) {
    const WCHAR *cursor;
    DWORD authority, hostLength, portStart = 0, i;
    if (!origin) return FALSE;
    if (lease_secure_origin(origin)) return TRUE;
    if (!lease_prefix_text(origin, L"http://", 7)) return FALSE;
    cursor = origin + 7;
    authority = 0;
    while (cursor[authority] && cursor[authority] != L'/' && cursor[authority] != L'?' && cursor[authority] != L'#') {
        if (cursor[authority] == L'@' || cursor[authority] == L'\\') return FALSE;
        ++authority;
    }
    if (!authority) return FALSE;
    if (cursor[0] == L'[') {
        const WCHAR *close = cursor;
        while (close < cursor + authority && *close != L']') ++close;
        if (close >= cursor + authority) return FALSE;
        hostLength = (DWORD)(close - cursor + 1);
        if (hostLength < authority) {
            if (cursor[hostLength] != L':') return FALSE;
            portStart = hostLength + 1;
        }
    } else {
        hostLength = authority;
        for (i = 0; i < authority; ++i) if (cursor[i] == L':') { hostLength = i; portStart = i + 1; break; }
        if (hostLength == authority) portStart = 0;
    }
    if (portStart && portStart < authority) {
        for (i = portStart; i < authority; ++i) if (cursor[i] < L'0' || cursor[i] > L'9') return FALSE;
    } else if (portStart && portStart >= authority) return FALSE;
    return lease_private_host(cursor, hostLength);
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

static BOOL lease_extract_shortcode(const WCHAR *path, char out[24]) {
    static const WCHAR prefix[] = L"/api/script-command/";
    DWORD code = ARRAYSIZE(prefix) - 1, i, len;
    if (!out) return FALSE;
    out[0] = 0;
    if (!path) return FALSE;
    len = (DWORD)lstrlenW(path);
    if (len <= code || CompareStringOrdinal(path, (int)code, prefix, (int)code, FALSE) != CSTR_EQUAL) return FALSE;
    for (i = code; path[i] && path[i] != L'/'; ++i) {
        WCHAR c = path[i];
        if (i - code >= 16 || !((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z'))) return FALSE;
        out[i - code] = (char)c;
    }
    if (i == code || lstrcmpW(path + i, L"/heartbeat")) { out[0] = 0; return FALSE; }
    out[i - code] = 0;
    return TRUE;
}

static BOOL lease_extract_host(const WCHAR *origin, WCHAR out[256]) {
    const WCHAR *cursor;
    DWORD authority = 0, start = 0, hostLen = 0, i;
    if (!out) return FALSE;
    out[0] = 0;
    if (!origin) return FALSE;
    if (lease_prefix_text(origin, L"https://", 8)) cursor = origin + 8;
    else if (lease_prefix_text(origin, L"http://", 7)) cursor = origin + 7;
    else return FALSE;
    while (cursor[authority] && cursor[authority] != L'/' && cursor[authority] != L'?' && cursor[authority] != L'#') {
        if (cursor[authority] == L'@' || cursor[authority] == L'\\') return FALSE;
        ++authority;
    }
    if (!authority) return FALSE;
    if (cursor[0] == L'[') {
        DWORD close = 1;
        while (close < authority && cursor[close] != L']') ++close;
        if (close >= authority || close <= 1) return FALSE;
        start = 1;
        hostLen = close - 1;
    } else {
        hostLen = authority;
        for (i = 0; i < authority; ++i) if (cursor[i] == L':') { hostLen = i; break; }
    }
    if (!hostLen || hostLen >= 256) return FALSE;
    for (i = 0; i < hostLen; ++i) out[i] = cursor[start + i];
    out[hostLen] = 0;
    return TRUE;
}

static BOOL lease_hash_wide_ascii(const WCHAR *src, char out[65]) {
    DWORD len, i;
    char stackBuf[256];
    char *buf = stackBuf;
    BOOL ok = FALSE;
    if (!out) return FALSE;
    out[0] = 0;
    if (!src || !src[0]) return FALSE;
    len = (DWORD)lstrlenW(src);
    if (len >= sizeof(stackBuf)) {
        buf = (char *)HeapAlloc(GetProcessHeap(), 0, len + 1);
        if (!buf) return FALSE;
    }
    for (i = 0; i < len; ++i) {
        if (src[i] > 127) goto done;
        buf[i] = (char)src[i];
    }
    buf[len] = 0;
    ok = cx_adapter_agreement_sha256((const BYTE *)buf, len, out);
done:
    SecureZeroMemory(buf, len + 1);
    if (buf != stackBuf) HeapFree(GetProcessHeap(), 0, buf);
    return ok;
}

/* 构建零明文凭据的 CXEND1 UDP 快速释放数据报（仅含 SHA-256 哈希与证明，绝不发送原始令牌或身份码）。 */
static DWORD lease_build_udp_end_packet(const char *shortCode,
    const char *tokenHashHex, const char *identityHashHex,
    const SYSTEMTIME *utc, char out[256]) {
    char ts[24], proofInput[256], proofHex[65];
    DWORD proofInputLen;
    if (!shortCode || !shortCode[0] || !tokenHashHex || lstrlenA(tokenHashHex) != 64
        || !identityHashHex || lstrlenA(identityHashHex) != 64 || !utc || !out) return 0;
    out[0] = 0;
    wsprintfA(ts, "%04u%02u%02uT%02u%02u%02uZ",
              (UINT)utc->wYear, (UINT)utc->wMonth, (UINT)utc->wDay,
              (UINT)utc->wHour, (UINT)utc->wMinute, (UINT)utc->wSecond);
    wsprintfA(proofInput, "tikuhelper/udp-end/v1:%s:%s:%s:%s",
              shortCode, ts, tokenHashHex, identityHashHex);
    proofInputLen = (DWORD)lstrlenA(proofInput);
    if (!cx_adapter_agreement_sha256((const BYTE *)proofInput, proofInputLen, proofHex)) {
        SecureZeroMemory(proofInput, sizeof(proofInput));
        return 0;
    }
    SecureZeroMemory(proofInput, sizeof(proofInput));
    wsprintfA(out, "CXEND1 %s %s %s %s", shortCode, ts, tokenHashHex, proofHex);
    return (DWORD)lstrlenA(out);
}

#ifndef CX_CONTROL_REJECTION_ONLY
static BOOL lease_resolve_udp_addr(const WCHAR *host, USHORT port, SOCKADDR_STORAGE *addrOut, int *addrLenOut) {
    ADDRINFOW hints, *res = NULL;
    WCHAR portStr[16];
    WSADATA wsa;
    BOOL ok = FALSE;
    int rc;
    if (!host || !host[0] || !port || !addrOut || !addrLenOut) return FALSE;
    ZeroMemory(&hints, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_protocol = IPPROTO_UDP;
    wsprintfW(portStr, L"%u", (UINT)port);
    rc = GetAddrInfoW(host, portStr, &hints, &res);
    if (rc == WSANOTINITIALISED) {
        if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
            rc = GetAddrInfoW(host, portStr, &hints, &res);
        }
    }
    if (rc == 0 && res && res->ai_addr && res->ai_addrlen > 0 && res->ai_addrlen <= sizeof(*addrOut)) {
        ZeroMemory(addrOut, sizeof(*addrOut));
        CopyMemory(addrOut, res->ai_addr, (SIZE_T)res->ai_addrlen);
        *addrLenOut = (int)res->ai_addrlen;
        ok = TRUE;
    }
    if (res) FreeAddrInfoW(res);
    return ok;
}

static BOOL lease_send_udp_end_target(const LEASE_UDP_TARGET *target) {
    SOCKADDR_STORAGE resolvedAddr;
    int resolvedLen = 0;
    const SOCKADDR_STORAGE *dest = NULL;
    int destLen = 0;
    SYSTEMTIME utc;
    char packet[256];
    DWORD packetLen;
    SOCKET sock;
    WSADATA wsa;
    BOOL sent = FALSE;
    if (!target || !target->port || !target->shortCode[0] || !target->tokenHashHex[0] || !target->identityHashHex[0])
        return FALSE;
    if (target->addrReady && target->addrLen > 0) {
        dest = &target->addr;
        destLen = target->addrLen;
    } else if (InterlockedCompareExchange(&lease_udp_resolved_port, 0, 0) == (LONG)target->port && lease_udp_resolved_len > 0) {
        dest = &lease_udp_resolved_addr;
        destLen = lease_udp_resolved_len;
    } else if (target->host[0] && lease_resolve_udp_addr(target->host, target->port, &resolvedAddr, &resolvedLen)) {
        dest = &resolvedAddr;
        destLen = resolvedLen;
    }
    if (!dest || destLen <= 0) return FALSE;
    GetSystemTime(&utc);
    packetLen = lease_build_udp_end_packet(target->shortCode, target->tokenHashHex, target->identityHashHex, &utc, packet);
    if (!packetLen) return FALSE;
    sock = socket(dest->ss_family, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET && WSAGetLastError() == WSANOTINITIALISED) {
        if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
            sock = socket(dest->ss_family, SOCK_DGRAM, IPPROTO_UDP);
        }
    }
    if (sock != INVALID_SOCKET) {
        if (sendto(sock, packet, (int)packetLen, 0, (const struct sockaddr *)dest, destLen) == (int)packetLen) {
            sent = TRUE;
        }
        Sleep(10);
        if (sendto(sock, packet, (int)packetLen, 0, (const struct sockaddr *)dest, destLen) == (int)packetLen) {
            sent = TRUE;
        }
        closesocket(sock);
    }
    SecureZeroMemory(packet, sizeof(packet));
    return sent;
}
#else
static BOOL lease_send_udp_end_target(const LEASE_UDP_TARGET *target) {
    (void)target;
    return FALSE;
}
#endif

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
    (void)lease_extract_shortcode(lease->path, lease->shortCode);
    (void)lease_extract_host(lease->origin, lease->udpHost);
    if (lease->shortCode[0]) {
        if (!lease_hash_wide_ascii(lease->token, lease->tokenHashHex)
            || !lease_hash_wide_ascii(lease->identity, lease->identityHashHex)) {
            lease->tokenHashHex[0] = 0;
            lease->identityHashHex[0] = 0;
        }
    }
    lease->secure = lease_secure_origin(origin);
    lease->startedAt = now; lease->startedTick = GetTickCount();
    lease->lastHeartbeatOkAt = now;
    lease->heartbeatAt = now + LEASE_HEARTBEAT_INTERVAL; return TRUE;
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
    CX_ADAPTER_REPLY reply; WCHAR authorization[LEASE_TOKEN_CAP + 8], error[256]; BOOL ok, transportOk;
    JT tokens[32]; int count, value; WCHAR expiresAt[64]; ULONGLONG responseDeadline;
    int destroy; BOOL destroyDirective = FALSE;
    DWORD httpStatus = 0;
    if (now >= lease->deadline) {
        InterlockedExchange(&lease_last_failure, (LONG)CX_LEASE_FAIL_DEADLINE_EXPIRED);
        InterlockedExchange(&lease_last_http_status, 0);
        return FALSE;
    }
    if (now < lease->heartbeatAt) return TRUE;
    lstrcpyW(authorization, L"Bearer "); lstrcatW(authorization, lease->token);
    ZeroMemory(&reply, sizeof(reply));
    transportOk = cx_adapter_request_identity(lease->origin, L"POST", lease->path, authorization, lease->identity,
        NULL, 8000, 65536, &reply, error, 256);
    httpStatus = reply.status;
    ok = transportOk && reply.status >= 200 && reply.status < 300;
    if (ok) {
        count = jparse(reply.body, (int)reply.length, tokens, 32);
        value = count > 0 ? jkey(reply.body, tokens, 0, "expiresAt") : -1;
        ok = value >= 0 && jwstr(reply.body, tokens, value, expiresAt, 64)
            && lease_parse_deadline(expiresAt, &responseDeadline) && responseDeadline > now;
        if (!ok) {
            InterlockedExchange(&lease_last_failure, (LONG)CX_LEASE_FAIL_HEARTBEAT_INVALID);
            InterlockedExchange(&lease_last_http_status, (LONG)httpStatus);
        }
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
    } else if (!transportOk) {
        InterlockedExchange(&lease_last_failure, (LONG)CX_LEASE_FAIL_HEARTBEAT_NETWORK);
        InterlockedExchange(&lease_last_http_status, 0);
    } else {
        InterlockedExchange(&lease_last_failure, (LONG)CX_LEASE_FAIL_HEARTBEAT_HTTP);
        InterlockedExchange(&lease_last_http_status, (LONG)httpStatus);
    }
    cx_adapter_reply_free(&reply); SecureZeroMemory(authorization, sizeof(authorization));
    /* 公网明文上的销毁指令整条忽略：既不能执行（会被中间人伪造），也不能当作
       失效（本产品「停止」本身就走完整清理链，等于照样删光）。只留一个诊断
       标记，心跳照常继续，客户端不受任何影响。私网明文只有在激活租约时
       绑定的那一个源上才具备测试资格。 */
    if (destroyDirective) {
        if (lease_destroy_origin_allowed(lease->origin)) {
            InterlockedExchange(&lease_destroy, TRUE);
            if (lease_destroy_event) SetEvent(lease_destroy_event);
        } else InterlockedExchange(&lease_destroy_ignored, TRUE);
    }
    if (ok) {
        InterlockedExchange(&lease_last_failure, (LONG)CX_LEASE_FAIL_NONE);
        InterlockedExchange(&lease_last_http_status, 0);
        lease->lastHeartbeatOkAt = now;
        lease->heartbeatAt = now + LEASE_HEARTBEAT_INTERVAL;
        return TRUE;
    }
    /* 弱网/断网或服务端 5xx 容忍至多 1 分钟（每 10 秒重试）；达到 1 分钟即判定失效触发断网自毁。
       明确 4xx 撤销/过期或非法响应立即失效，不等待 1 分钟。 */
    if (!transportOk || httpStatus >= 500) {
        ULONGLONG disconnectDeadline = lease->lastHeartbeatOkAt + LEASE_DISCONNECT_LIMIT;
        if (now < disconnectDeadline) {
            ULONGLONG nextRetry = now + LEASE_HEARTBEAT_RETRY_INTERVAL;
            lease->heartbeatAt = nextRetry < disconnectDeadline ? nextRetry : disconnectDeadline;
            return TRUE;
        }
    }
    return FALSE;
}

static void lease_refresh_emergency_locked(void);
static BOOL lease_prepare_end_fields(WCHAR originOut[LEASE_URL_CAP], WCHAR pathOut[64],
    WCHAR authOut[LEASE_TOKEN_CAP + 8], WCHAR identityOut[65], const CX_SCRIPT_LEASE *lease);

static DWORD WINAPI lease_work(LPVOID unused) {
    (void)unused;
    while (WaitForSingleObject(lease_stop, 250) == WAIT_TIMEOUT) {
#ifndef CX_CONTROL_REJECTION_ONLY
        LONG pendingPort = InterlockedExchange(&lease_udp_port_pending, 0);
        if (pendingPort > 0 && pendingPort <= 65535 && lease_current.udpHost[0]) {
            SOCKADDR_STORAGE resolvedAddr;
            int resolvedLen = 0;
            if (lease_resolve_udp_addr(lease_current.udpHost, (USHORT)pendingPort, &resolvedAddr, &resolvedLen)) {
                CopyMemory(&lease_udp_resolved_addr, &resolvedAddr, sizeof(resolvedAddr));
                lease_udp_resolved_len = resolvedLen;
                InterlockedExchange(&lease_udp_resolved_port, pendingPort);
            }
        }
#endif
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
    InterlockedExchange(&lease_emergency_state, 0);
    SecureZeroMemory(&lease_emergency, sizeof(lease_emergency));
    InterlockedExchange(&lease_udp_port_pending, 0);
    InterlockedExchange(&lease_udp_resolved_port, 0);
#ifndef CX_CONTROL_REJECTION_ONLY
    SecureZeroMemory(&lease_udp_resolved_addr, sizeof(lease_udp_resolved_addr));
    lease_udp_resolved_len = 0;
#endif
    InterlockedExchange(&lease_active, FALSE);
    InterlockedExchange(&lease_invalid, FALSE);
    InterlockedExchange(&lease_destroy, FALSE);
    InterlockedExchange(&lease_destroy_ignored, FALSE);
    InterlockedExchange(&lease_last_failure, (LONG)CX_LEASE_FAIL_NONE);
    InterlockedExchange(&lease_last_http_status, 0);
    if (lease_destroy_event) ResetEvent(lease_destroy_event);
    SecureZeroMemory(&lease_current, sizeof(lease_current));
}

static void lease_fill_udp_target_locked(LEASE_UDP_TARGET *dst, const CX_SCRIPT_LEASE *lease) {
    ZeroMemory(dst, sizeof(*dst));
    if (!lease) return;
    lstrcpynA(dst->shortCode, lease->shortCode, sizeof(dst->shortCode));
    lstrcpynA(dst->tokenHashHex, lease->tokenHashHex, sizeof(dst->tokenHashHex));
    lstrcpynA(dst->identityHashHex, lease->identityHashHex, sizeof(dst->identityHashHex));
    lstrcpynW(dst->host, lease->udpHost, ARRAYSIZE(dst->host));
    dst->port = lease->udpEndPort;
#ifndef CX_CONTROL_REJECTION_ONLY
    if (lease->udpEndPort && InterlockedCompareExchange(&lease_udp_resolved_port, 0, 0) == (LONG)lease->udpEndPort
        && lease_udp_resolved_len > 0) {
        CopyMemory(&dst->addr, &lease_udp_resolved_addr, sizeof(dst->addr));
        dst->addrLen = lease_udp_resolved_len;
        dst->addrReady = TRUE;
    }
#endif
}

/* Caller holds lease_lifecycle exclusively. */
static void lease_refresh_emergency_locked(void) {
    InterlockedExchange(&lease_emergency_state, 1);
    SecureZeroMemory(&lease_emergency, sizeof(lease_emergency));
    lease_fill_udp_target_locked(&lease_emergency.udp, &lease_current);
    lease_emergency.httpsReady = lease_prepare_end_fields(
        lease_emergency.httpsOrigin, lease_emergency.httpsPath,
        lease_emergency.httpsAuth, lease_emergency.httpsIdentity, &lease_current);
    if (lease_emergency.httpsReady || (lease_emergency.udp.port && lease_emergency.udp.shortCode[0] && lease_emergency.udp.tokenHashHex[0])) {
        InterlockedExchange(&lease_emergency_state, 2);
    } else {
        InterlockedExchange(&lease_emergency_state, 0);
    }
}

void cx_script_lease_set_udp_end_port(USHORT port) {
    AcquireSRWLockExclusive(&lease_lifecycle);
    if (cx_script_lease_active()) {
        lease_current.udpEndPort = port;
        InterlockedExchange(&lease_udp_resolved_port, 0);
        InterlockedExchange(&lease_udp_port_pending, (LONG)port);
        lease_refresh_emergency_locked();
    }
    ReleaseSRWLockExclusive(&lease_lifecycle);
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
    if (cx_script_lease_active()) {
        InterlockedExchange(&lease_last_failure, (LONG)CX_LEASE_FAIL_CANCELLED);
        InterlockedExchange(&lease_last_http_status, 0);
        InterlockedExchange(&lease_invalid, TRUE);
    }
    if (lease_stop) SetEvent(lease_stop);
    ReleaseSRWLockExclusive(&lease_lifecycle);
}

CX_SCRIPT_LEASE_FAILURE cx_script_lease_last_failure(DWORD *httpStatusOut) {
    CX_SCRIPT_LEASE_FAILURE reason = (CX_SCRIPT_LEASE_FAILURE)InterlockedCompareExchange(&lease_last_failure, 0, 0);
    DWORD status = (DWORD)InterlockedCompareExchange(&lease_last_http_status, 0, 0);
    if (reason == CX_LEASE_FAIL_NONE && cx_script_lease_active()) {
        AcquireSRWLockShared(&lease_lifecycle);
        if (cx_script_lease_active()
            && lease_effective_now(&lease_current, lease_now(), GetTickCount()) >= lease_current.deadline) {
            reason = CX_LEASE_FAIL_DEADLINE_EXPIRED;
            status = 0;
        }
        ReleaseSRWLockShared(&lease_lifecycle);
    }
    if (httpStatusOut) *httpStatusOut = status;
    return reason;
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
    InterlockedExchange(&lease_active, TRUE);
    lease_refresh_emergency_locked();
    ok = TRUE;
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
    LEASE_UDP_TARGET udp;
    BOOL httpsReady;
} LEASE_END;

static BOOL lease_prepare_end_fields(WCHAR originOut[LEASE_URL_CAP], WCHAR pathOut[64],
    WCHAR authOut[LEASE_TOKEN_CAP + 8], WCHAR identityOut[65], const CX_SCRIPT_LEASE *lease) {
    static const WCHAR prefix[] = L"/api/script-command/";
    DWORD i, code = ARRAYSIZE(prefix)-1, len = (DWORD)lstrlenW(lease->path);
    if (!cx_adapter_agreement_base(lease->origin, originOut, LEASE_URL_CAP)) return FALSE;
    for (i=8; originOut[i]; ++i) if (originOut[i]==L'/') return FALSE;
    /* Compatibility heartbeat paths continue working but cannot select any end
       URL. Only the exact server-issued short-code route has a sibling end. */
    if (len <= code || CompareStringOrdinal(lease->path, code, prefix, code, FALSE) != CSTR_EQUAL) return FALSE;
    for (i=code; lease->path[i] && lease->path[i]!=L'/'; ++i) {
        WCHAR c=lease->path[i];
        if (i-code >= 16 || !((c>=L'0' && c<=L'9') || (c>=L'a' && c<=L'z') || (c>=L'A' && c<=L'Z'))) return FALSE;
    }
    if (i==code || lstrcmpW(lease->path+i,L"/heartbeat")) return FALSE;
    CopyMemory(pathOut,lease->path,i*sizeof(WCHAR)); lstrcpyW(pathOut+i,L"/end");
    len=(DWORD)lstrlenW(lease->token);
    if (len<19 || lease->token[0]!=L's' || lease->token[1]!=L'r' || lease->token[2]!=L'_') return FALSE;
    for (i=3;i<len;++i) {
        WCHAR c=lease->token[i];
        if (!((c>=L'0'&&c<=L'9') || (c>=L'a'&&c<=L'z') || (c>=L'A'&&c<=L'Z') || c==L'-' || c==L'_')) return FALSE;
    }
    lstrcpyW(authOut,L"Bearer "); lstrcpyW(authOut+7,lease->token);
    lstrcpyW(identityOut,lease->identity);
    return TRUE;
}

static BOOL lease_prepare_end(LEASE_END *end, const CX_SCRIPT_LEASE *lease) {
    return lease_prepare_end_fields(end->origin, end->path, end->authorization, end->identity, lease);
}

BOOL cx_script_lease_end(const CX_OWNED_RUN_GRANT *grant) {
    LEASE_END *end=NULL; CX_ADAPTER_REPLY reply={0}; BOOL sendHttps=FALSE, sendUdp=FALSE, confirmed=FALSE;
    AcquireSRWLockExclusive(&lease_lifecycle);
    if (lease_matches_grant_locked(grant)) {
        lease_join();
        if (lease_live_locked()) {
            end=(LEASE_END *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*end));
            if (end) {
                lease_fill_udp_target_locked(&end->udp, &lease_current);
                sendUdp = end->udp.port && end->udp.shortCode[0] && end->udp.tokenHashHex[0] && end->udp.identityHashHex[0];
                end->httpsReady = lease_prepare_end(end, &lease_current);
                sendHttps = end->httpsReady;
            }
        }
        lease_forget();
    }
    ReleaseSRWLockExclusive(&lease_lifecycle);
    /* 先尝试零等待 UDP 快速释放（双发 CXEND1 证明包，不携带明文凭据），
       再发送同源 HTTPS POST /end 幂等确认。 */
    if (sendUdp) (void)lease_send_udp_end_target(&end->udp);
    /* A replacement may now exist; the request owns a snapshot of the old
       credential only. Network failure cannot delay or undo local invalidation. */
    if (sendHttps) confirmed=cx_adapter_request_identity(end->origin,L"POST",end->path,
        end->authorization,end->identity,NULL,1500,1024,&reply,NULL,0) && reply.status==204 && !reply.length;
    cx_adapter_reply_free(&reply);
    if (end) { SecureZeroMemory(end,sizeof(*end)); HeapFree(GetProcessHeap(),0,end); }
    return confirmed;
}

void cx_script_lease_end_emergency(void) {
    CX_ADAPTER_REPLY reply = {0};
    if (InterlockedCompareExchange(&lease_emergency_state, 3, 2) != 2) return;
    if (lease_emergency.udp.port && lease_emergency.udp.shortCode[0]
        && lease_emergency.udp.tokenHashHex[0] && lease_emergency.udp.identityHashHex[0]) {
        (void)lease_send_udp_end_target(&lease_emergency.udp);
    }
    if (lease_emergency.httpsReady) {
        (void)cx_adapter_request_identity(lease_emergency.httpsOrigin, L"POST", lease_emergency.httpsPath,
            lease_emergency.httpsAuth, lease_emergency.httpsIdentity, NULL, 800, 1024, &reply, NULL, 0);
        cx_adapter_reply_free(&reply);
    }
    SecureZeroMemory(&lease_emergency, sizeof(lease_emergency));
    InterlockedExchange(&lease_emergency_state, 0);
}
