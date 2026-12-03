/* First-party wire fixture. device-quota.c and config-store.c are real; the
   only adapter forwards fixed operations over private pipes, never a socket. */
#include <stdio.h>
#include <string.h>
#include "../adapter-account.h"
#include "../device-quota.h"
#include "../json.h"

#if !defined(_M_IX86) || !defined(CX_OWNED_COLD_HOST_LIFECYCLE)
#error Build this opt-in fixture as Windows x86 with the owned quota adapter.
#endif

#define WIRE_KEY_A "tk_t07-owned-native-host-wire"
#define WIRE_KEY_W L"tk_t07-owned-native-host-wire"
static const WCHAR wireOrigin[] = L"https://owned-native-host.fixture.invalid";
static const WCHAR wireConfig[] = L"fixture-config.json";
static struct {
    HANDLE in, out;
    BOOL seed, seedConflict, rejected;
    unsigned consents, admissions, heartbeats;
    WCHAR candidate[CX_DEVICE_ID_CAP], host[CX_DEVICE_ID_CAP];
    WCHAR firstInstance[CX_DEVICE_INSTANCE_CAP];
} wire;

static unsigned expected_admissions(void) {
    return wire.seed ? (wire.seedConflict ? 2u : 1u) : 0u;
}

static BOOL write_bytes(const void *bytes, DWORD size) {
    DWORD written;
    return WriteFile(wire.out, bytes, size, &written, NULL) && written == size;
}

/* One complete UTF-8 record per request, with an optional CR before LF. */
static BOOL read_line(char *text, DWORD cap, DWORD *length) {
    ULONGLONG start = GetTickCount64();
    BOOL sawCR = FALSE;
    DWORD size = 0;
    while (GetTickCount64() - start < 10000) {
        DWORD available, got;
        unsigned char ch;
        if (!PeekNamedPipe(wire.in, NULL, 0, NULL, &available, NULL)) return FALSE;
        if (!available) { Sleep(5); continue; }
        if (!ReadFile(wire.in, &ch, 1, &got, NULL) || got != 1) return FALSE;
        if (ch == '\n') { *length = size; text[size] = '\0'; return size != 0; }
        if (sawCR) return FALSE;
        if (ch == '\r') { sawCR = TRUE; continue; }
        if (ch < 0x20 || ch == 0x7f || size + 1 >= cap) return FALSE;
        text[size++] = (char)ch;
    }
    return FALSE;
}

static BOOL uuid4(const WCHAR *value) {
    DWORD i;
    if (lstrlenW(value) != 36 || value[14] != L'4' ||
        (value[19] != L'8' && value[19] != L'9' && value[19] != L'a' && value[19] != L'b')) return FALSE;
    for (i = 0; i < 36; ++i) {
        WCHAR c = value[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != L'-') return FALSE;
        } else if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f'))) return FALSE;
    }
    return TRUE;
}

static BOOL consent_for_owned_fixture(const WCHAR *candidate, void *context) {
    (void)context;
    if (wire.consents >= expected_admissions() || wire.consents != wire.admissions || !uuid4(candidate)
        || (wire.consents && !lstrcmpW(wire.candidate, candidate))) return FALSE;
    ++wire.consents;
    lstrcpyW(wire.candidate, candidate);
    return TRUE;
}

static BOOL relay_reply(CX_ADAPTER_REPLY *reply, DWORD limit) {
    char line[16396], *body;
    DWORD received, status = 0, length, i;
    BOOL ok = FALSE;
    if (!read_line(line, sizeof(line), &received) || received < 8 || memcmp(line, "HTTP ", 5)) goto done;
    for (i = 5; i < 8; ++i) {
        if (line[i] < '0' || line[i] > '9') goto done;
        status = status * 10 + (DWORD)(line[i] - '0');
    }
    if (status < 100 || status > 599 || (line[8] && line[8] != ' ')) goto done;
    body = line + (line[8] ? 9 : 8);
    length = (DWORD)strlen(body);
    if (length > limit || (length && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, body,
        (int)length, NULL, 0))) goto done;
    if (length) {
        reply->body = (char *)HeapAlloc(GetProcessHeap(), 0, length + 1);
        if (!reply->body) goto done;
        CopyMemory(reply->body, body, length + 1);
    }
    reply->status = status;
    reply->length = length;
    ok = TRUE;
done:
    SecureZeroMemory(line, sizeof(line));
    return ok;
}

/* Linked from owned-cold-host-quota.c instead of any real HTTP client. The
   relay supplies only known, local Gin replies. Never send headers/keys. */
BOOL owned_cold_host_adapter_request(const WCHAR *base, const WCHAR *method, const WCHAR *path,
    const WCHAR *auth, const char *json, DWORD timeout, DWORD limit,
    CX_ADAPTER_REPLY *reply, WCHAR *error, DWORD errorCap) {
    static const char prefix[] = "T07_HOST_REQUEST ";
    WCHAR id[CX_DEVICE_ID_CAP], instance[CX_DEVICE_INSTANCE_CAP];
    JT fields[12];
    const char *route;
    DWORD length, i;
    BOOL expectConflict = FALSE;
    (void)timeout; (void)error; (void)errorCap;
    if (!base || lstrcmpW(base, wireOrigin) || !method || lstrcmpW(method, L"POST") || !path || !auth
        || CompareStringOrdinal(auth, -1, L"Bearer " WIRE_KEY_W, -1, FALSE) != CSTR_EQUAL
        || !json || !reply) goto fail;
    length = (DWORD)strlen(json);
    if (!length || length > 512 || jparse(json, (int)length, fields, ARRAYSIZE(fields)) < 1
        || fields[0].type != '{' || fields[0].count != 4
        || !jwstr(json, fields, jkey(json, fields, 0, "deviceId"), id, ARRAYSIZE(id)) || !uuid4(id)) goto fail;
    for (i = 0; i < length; ++i) if ((unsigned char)json[i] < 0x20 || (unsigned char)json[i] > 0x7e) goto fail;
    if (!lstrcmpW(path, L"/api/user/device-admission")) {
        if (wire.heartbeats || ++wire.admissions > expected_admissions() || wire.consents != wire.admissions
            || lstrcmpW(wire.candidate, id)
            || !jwstr(json, fields, jkey(json, fields, 0, "clientInstance"), instance, ARRAYSIZE(instance))
            || !uuid4(instance) || !lstrcmpW(instance, id)) goto fail;
        expectConflict = wire.seedConflict && wire.admissions == 1;
        if (expectConflict) lstrcpyW(wire.firstInstance, instance);
        else if (wire.seedConflict && !lstrcmpW(instance, wire.firstInstance)) goto fail;
        route = "ADMISSION";
    } else if (!lstrcmpW(path, L"/api/user/device-sessions")) {
        if (wire.admissions != expected_admissions() || ++wire.heartbeats != 1
            || lstrcmpW(wire.host, id)
            || jint(json, fields, jkey(json, fields, 0, "count"), -1) != (wire.seed ? 3 : 0)) goto fail;
        route = "HEARTBEAT";
    } else goto fail;
    ZeroMemory(reply, sizeof(*reply));
    if (!write_bytes(prefix, sizeof(prefix) - 1) || !write_bytes(route, (DWORD)strlen(route)) ||
        !write_bytes(" ", 1) || !write_bytes(json, length) || !write_bytes("\n", 1) || !relay_reply(reply, limit)) goto fail;
    if (expectConflict) {
        JT response[64];
        /* Fail closed if the planned isolated collision did not happen.
           Otherwise hand the unmodified real reply to the native parser. */
        if (reply->status != 409 || !reply->body ||
            jparse(reply->body, (int)reply->length, response, ARRAYSIZE(response)) < 1 ||
            !jeq(reply->body, response, jkey(reply->body, response, 0, "code"), "DEVICE_ID_CONFLICT")) goto fail;
    }
    return TRUE;
fail:
    wire.rejected = TRUE;
    return FALSE;
}

void cx_adapter_reply_free(CX_ADAPTER_REPLY *reply) {
    if (reply->body) {
        SecureZeroMemory(reply->body, reply->length);
        HeapFree(GetProcessHeap(), 0, reply->body);
    }
    ZeroMemory(reply, sizeof(*reply));
}

static BOOL owned_profile(void) {
    static const WCHAR leaf[] = L"\\owned-device-host-wire";
    WCHAR cwd[MAX_PATH];
    DWORD length = GetCurrentDirectoryW(ARRAYSIZE(cwd), cwd), attr;
    if (length >= ARRAYSIZE(cwd) || length < ARRAYSIZE(leaf) - 1 ||
        lstrcmpW(cwd + length - (ARRAYSIZE(leaf) - 1), leaf)) return FALSE;
    attr = GetFileAttributesW(cwd);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) && !(attr & FILE_ATTRIBUTE_REPARSE_POINT);
}

static BOOL write_seed_config(void) {
    static const char seed[] = "{\"settings\":{\"common.settings.fixture-keep\":true}}";
    HANDLE f = CreateFileW(wireConfig, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD written;
    BOOL ok;
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    ok = WriteFile(f, seed, sizeof(seed) - 1, &written, NULL) && written == sizeof(seed) - 1;
    return CloseHandle(f) && ok;
}

static BOOL read_config(char *text, DWORD cap, DWORD *length) {
    HANDLE f = CreateFileW(wireConfig, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    BY_HANDLE_FILE_INFORMATION info;
    BOOL ok;
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    ok = GetFileInformationByHandle(f, &info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
        !info.nFileSizeHigh && info.nFileSizeLow > 0 && info.nFileSizeLow < cap &&
        ReadFile(f, text, info.nFileSizeLow, length, NULL) && *length == info.nFileSizeLow;
    return CloseHandle(f) && ok;
}

static BOOL run_wire(void) {
    char before[4096], after[4096], tokenLine[96];
    WCHAR confirmed[CX_DEVICE_ID_CAP];
    DWORD received, oldLength, newLength;
    BOOL goodToken = read_line(tokenLine, sizeof(tokenLine), &received) && !strcmp(tokenLine, "TOKEN " WIRE_KEY_A);
    SecureZeroMemory(tokenLine, sizeof(tokenLine));
    if (!goodToken) return FALSE;
    if (wire.seed && (!write_seed_config() ||
        !cx_device_host_admit(wireConfig, wireOrigin, WIRE_KEY_W, CX_DEVICE_HOST_ORDINARY, FALSE,
            5000, consent_for_owned_fixture, NULL, NULL, wire.host, ARRAYSIZE(wire.host), NULL, 0)
        || wire.consents != expected_admissions() || wire.admissions != expected_admissions()
        || lstrcmpW(wire.host, wire.candidate)))
        return FALSE;
    if (!read_config(before, sizeof(before), &oldLength)
        || !cx_device_host_confirmed(wireConfig, wireOrigin, WIRE_KEY_W, confirmed, ARRAYSIZE(confirmed))
        || !uuid4(confirmed) || (wire.seed && lstrcmpW(confirmed, wire.host))) return FALSE;
    lstrcpyW(wire.host, confirmed);
    if (!cx_device_sessions_report(wireOrigin, WIRE_KEY_W, wire.host, wire.seed ? 3 : 0, 5000, NULL, 0)
        || wire.rejected || wire.admissions != expected_admissions() || wire.heartbeats != 1
        || !read_config(after, sizeof(after), &newLength) || oldLength != newLength
        || memcmp(before, after, oldLength)) return FALSE;
    return TRUE;
}

int wmain(int argc, WCHAR **argv) {
    const char *marker;
    if (argc != 2 || (lstrcmpW(argv[1], L"--seed") && lstrcmpW(argv[1], L"--seed-conflict")
        && lstrcmpW(argv[1], L"--cold-close"))) {
        fputs("T07_HOST_FIXTURE_MODE_INVALID\n", stderr);
        return 2;
    }
    wire.seedConflict = !lstrcmpW(argv[1], L"--seed-conflict");
    wire.seed = wire.seedConflict || !lstrcmpW(argv[1], L"--seed");
    wire.in = GetStdHandle(STD_INPUT_HANDLE); wire.out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (GetFileType(wire.in) != FILE_TYPE_PIPE || GetFileType(wire.out) != FILE_TYPE_PIPE || !owned_profile()) {
        fputs("T07_HOST_FIXTURE_PROFILE_OR_PIPE_INVALID\n", stderr);
        return 2;
    }
    if (!run_wire()) {
        fputs("T07_HOST_FIXTURE_TRANSACTION_FAILED\n", stderr);
        return 1;
    }
    marker = wire.seed ? "T07_HOST_SEED_OK\n" : "T07_HOST_COLD_OK\n";
    return write_bytes(marker, (DWORD)strlen(marker)) ? 0 : 1;
}
