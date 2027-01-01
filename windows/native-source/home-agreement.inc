/* Ordinary native host agreement. Included only by home.c, not by Node or browser code.
 * Provider responses decide admission; the encrypted cache is never an authorization. */
#include <wincrypt.h>
#include "native-d04.h"
#define HA_D04_METADATA_CHECK 1

#define HA_DOC_MAX (256 * 1024)
#define HA_WIRE_LIMIT (2 * 1024 * 1024)
#define HA_SMALL_LIMIT (16 * 1024)
#define HA_RETRY_LIMIT 2
#define HA_RETRY_DELAY_MS 150
#define HA_FORMAT_V1 0x43414731UL
#define HA_FORMAT 0x43414732UL
#define HA_READER L"CXPlusNativeAgreement"
#define HA_ACCEPT 1721
#define HA_CANCEL 1722
#define HA_BODY 1723

#ifndef CX_HOME_AGREEMENT_REQUEST
#define CX_HOME_AGREEMENT_REQUEST cx_adapter_agreement_request
#endif

/* The original cache was saved before the reader opened. Its text and
   installation proof alone cannot establish whether the user signed. */
enum { HA_UNCHECKED, HA_UNSIGNED, HA_SIGNED, HA_WITHDRAWING, HA_WITHDRAWN };
typedef struct HA_RECORD {
    DWORD format;
    WCHAR device[37], proof[48];
    char tokenHash[65], version[49], hash[65];
    WCHAR body[HA_DOC_MAX + 1];
    DWORD decision;
    char epoch[17];
} HA_RECORD;
typedef struct HA_STATUS {
    char version[49], hash[65], epoch[17]; /* empty only for a legacy read */
    BOOL pending;
} HA_STATUS;

typedef BOOL (WINAPI *HA_PROTECT)(DATA_BLOB *, LPCWSTR, DATA_BLOB *, PVOID,
    CRYPTPROTECT_PROMPTSTRUCT *, DWORD, DATA_BLOB *);
typedef BOOL (WINAPI *HA_UNPROTECT)(DATA_BLOB *, LPWSTR *, DATA_BLOB *, PVOID,
    CRYPTPROTECT_PROMPTSTRUCT *, DWORD, DATA_BLOB *);

static BOOL ha_cancelled(HOME_STATE *home) {
    return InterlockedCompareExchange(&home->agreementCancelled, 0, 0) != 0;
}
/* Runs on the ordinary launch worker, not on the window/message thread. */
static BOOL ha_retry_wait(HOME_STATE *home, DWORD attempt) {
    DWORD start = GetTickCount(), delay = HA_RETRY_DELAY_MS << attempt, elapsed;
    while (!ha_cancelled(home) && (elapsed = GetTickCount() - start) < delay) {
        DWORD remaining = delay - elapsed;
        Sleep(remaining < 25 ? remaining : 25);
    }
    return !ha_cancelled(home);
}
static void ha_free_record(HA_RECORD *record) {
    if (record) { SecureZeroMemory(record, sizeof(*record)); HeapFree(GetProcessHeap(), 0, record); }
}
static BOOL ha_hash_text(const WCHAR *text, char out[65]) {
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, NULL, 0, NULL, NULL);
    char *bytes; BOOL ok;
    if (n <= 1 || n > HA_DOC_MAX + 1) return FALSE;
    bytes = (char *)HeapAlloc(GetProcessHeap(), 0, n);
    if (!bytes) return FALSE;
    ok = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, bytes, n, NULL, NULL) == n
        && cx_adapter_agreement_sha256((BYTE *)bytes, (DWORD)n - 1, out);
    SecureZeroMemory(bytes, n); HeapFree(GetProcessHeap(), 0, bytes); return ok;
}
static BOOL ha_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }
static BOOL ha_digest(const char *value) {
    DWORD i; for (i = 0; i < 64; ++i) if (!ha_hex(value[i])) return FALSE;
    return value[64] == 0;
}
static BOOL ha_version(const char *value) {
    DWORD i;
    for (i = 0; i < 48 && value[i]; ++i) {
        char c = value[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || (i && (c == '.' || c == '-' || c == '_'))))
            return FALSE;
    }
    return i != 0 && !value[i];
}
static BOOL ha_device(const WCHAR *value) {
    DWORD i;
    for (i = 0; i < 36; ++i) {
        WCHAR c = value[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) { if (c != L'-') return FALSE; }
        else if (!(c <= 127 && ha_hex((char)c))) return FALSE;
    }
    return value[36] == 0;
}
static BOOL ha_proof(const WCHAR *value) {
    DWORD i;
    if (value[0] != L'a' || value[1] != L'g' || value[2] != L'd' || value[3] != L'_') return FALSE;
    for (i = 4; i < 47; ++i) if (!((value[i] >= L'0' && value[i] <= L'9')
        || (value[i] >= L'a' && value[i] <= L'z') || (value[i] >= L'A' && value[i] <= L'Z')
        || value[i] == L'_' || value[i] == L'-')) return FALSE;
    return value[47] == 0;
}
static WORD ha_decimal_pair(const char *v) {
    return (WORD)((v[0] - '0') * 10 + v[1] - '0');
}
static BOOL ha_date(const char *v) {
    int i; const char *shape = "0000-00-00T00:00:00";
    SYSTEMTIME civil = {0}; FILETIME checked;
    for (i = 0; shape[i]; ++i) if (shape[i] == '0' ? (v[i] < '0' || v[i] > '9') : v[i] != shape[i]) return FALSE;
    civil.wYear = (WORD)(ha_decimal_pair(v) * 100 + ha_decimal_pair(v + 2));
    civil.wMonth = ha_decimal_pair(v + 5); civil.wDay = ha_decimal_pair(v + 8);
    civil.wHour = ha_decimal_pair(v + 11); civil.wMinute = ha_decimal_pair(v + 14); civil.wSecond = ha_decimal_pair(v + 17);
    if (!SystemTimeToFileTime(&civil, &checked)) return FALSE;
    if (v[i] == '.') { ++i; if (v[i] < '0' || v[i] > '9') return FALSE; while (v[i] >= '0' && v[i] <= '9') ++i; }
    if (v[i] == 'Z') return !v[i + 1];
    if (v[i] != '+' && v[i] != '-') return FALSE;
    return lstrlenA(v + i) == 6 && v[i+3] == ':' && v[i+1] >= '0' && v[i+1] <= '2'
        && v[i+2] >= '0' && v[i+2] <= '9' && ha_decimal_pair(v+i+1) <= 23
        && v[i+4] >= '0' && v[i+4] <= '5' && v[i+5] >= '0' && v[i+5] <= '9';
}
static BOOL ha_cached_body(const HA_RECORD *r) {
    char actual[65]; DWORD i;
    if (!r->body[0] || r->body[HA_DOC_MAX] || !ha_version(r->version) || !ha_digest(r->hash)) return FALSE;
    for (i = 0; r->body[i]; ++i) if (r->body[i] > 32) break;
    return r->body[i] && ha_hash_text(r->body, actual) && !lstrcmpA(actual, r->hash);
}

/* A validated top-level field is unique even if the JSON key used escapes. */
static BOOL ha_string_token(const char *, const JT *, int);
static int ha_field(const char *text, const JT *t, const char *name) {
    int i, found = -1; char key[128];
    for (i = 1; i < t[0].next; i = t[i + 1].next) {
        if (!ha_string_token(text, t, i) || !jstr(text, t, i, key, ARRAYSIZE(key))) return -1;
        if (!lstrcmpA(key, name)) { if (found >= 0) return -1; found = i + 1; }
    }
    return found;
}
/* Win32 edit controls cannot display embedded NUL. Reject it rather than hashing/rendering a prefix. */
static BOOL ha_string_token(const char *s, const JT *t, int i) {
    int p;
    if (i < 0 || t[i].type != 's') return FALSE;
    for (p = t[i].start; p < t[i].end; ++p) if (s[p] == '\\') {
        ++p;
        if (s[p] == 'u' && s[p+1] == '0' && s[p+2] == '0' && s[p+3] == '0' && s[p+4] == '0') return FALSE;
    }
    return TRUE;
}
static BOOL ha_copy_s(const CX_ADAPTER_REPLY *r, const JT *t, const char *name, char *out, int cap) {
    int i = ha_field(r->body, t, name);
    return ha_string_token(r->body, t, i) && jstr(r->body, t, i, out, cap);
}
static BOOL ha_copy_w(const CX_ADAPTER_REPLY *r, const JT *t, const char *name, WCHAR *out, int cap) {
    int i = ha_field(r->body, t, name);
    return ha_string_token(r->body, t, i) && jwstr(r->body, t, i, out, cap);
}
static BOOL ha_bool(const CX_ADAPTER_REPLY *r, const JT *t, const char *name, BOOL *out) {
    int i = ha_field(r->body, t, name);
    if (i < 0 || t[i].type != 'p') return FALSE;
    if (jeq(r->body, t, i, "true")) { *out = TRUE; return TRUE; }
    if (jeq(r->body, t, i, "false")) { *out = FALSE; return TRUE; }
    return FALSE;
}
/* Stay in the shared browser/host exactly representable integer range,
 * without CRT-dependent arithmetic on this x86 launcher. */
static BOOL ha_valid_epoch(const char *value) {
    int i, n = lstrlenA(value);
    if (n < 1 || n > 16 || (n > 1 && value[0] == '0')) return FALSE;
    for (i = 0; i < n; ++i) if (value[i] < '0' || value[i] > '9') return FALSE;
    return n < 16 || lstrcmpA(value, "9007199254740991") <= 0;
}
static BOOL ha_epoch(const CX_ADAPTER_REPLY *r, const JT *t, char out[17]) {
    int i = ha_field(r->body, t, "epoch"), n;
    if (i < 0 || t[i].type != 'p' || (n = t[i].end - t[i].start) < 1 || n > 16) return FALSE;
    CopyMemory(out, r->body + t[i].start, n);
    out[n] = 0;
    return ha_valid_epoch(out);
}
static BOOL ha_next_epoch(const char *value, char out[17]) {
    int i, n;
    if (!ha_valid_epoch(value)) return FALSE;
    lstrcpyA(out, value); n = lstrlenA(out);
    for (i = n - 1; i >= 0 && out[i] == '9'; --i) out[i] = '0';
    if (i >= 0) ++out[i];
    else {
        if (n == 16) return FALSE;
        out[0] = '1'; out[n] = '0'; out[n + 1] = 0;
    }
    return ha_valid_epoch(out);
}
static BOOL ha_object(const CX_ADAPTER_REPLY *r, JT *t, int cap) {
    return r->body && jparse(r->body, (int)r->length, t, cap) > 0 && t[0].type == '{';
}
static void ha_release(CX_ADAPTER_REPLY *r) {
    if (r->body) SecureZeroMemory(r->body, r->length);
    cx_adapter_reply_free(r);
}
/* Only an ordinary launch retries read-only requests. Authorization checks
 * from a running browser keep their original single bounded request. */
static BOOL ha_get(HOME_STATE *home, DWORD *budget, const WCHAR *base, const WCHAR *path,
    const WCHAR *auth, const WCHAR *proof, DWORD limit, CX_ADAPTER_REPLY *reply, HANDLE stop) {
    DWORD attempt;
    BOOL received;
    for (attempt = 0; ; ++attempt) {
        if ((home && ha_cancelled(home)) || cx_or_stopped(stop)) return FALSE;
        received = stop ? cx_adapter_diagnostic_agreement_request(base, L"GET", path, auth, proof, NULL, limit, reply, stop)
            : CX_HOME_AGREEMENT_REQUEST(base, L"GET", path, auth, proof, NULL, limit, reply);
        if (!budget || !*budget || attempt >= HA_RETRY_LIMIT
            || !((!received && !reply->status) || reply->status == 500 || reply->status == 502
                || reply->status == 503 || reply->status == 504)) return received;
        /* Do not retry rejected credentials, a version conflict, 429 without
         * Retry-After support, or a response that fails document validation. */
        ha_release(reply);
        if (!ha_retry_wait(home, attempt)) return FALSE;
        --*budget;
    }
}
static BOOL ha_enroll(const WCHAR *base, HA_RECORD *out, DWORD *httpStatus) {
    CX_ADAPTER_REPLY r = {0}; JT t[32]; BOOL ok;
    ok = CX_HOME_AGREEMENT_REQUEST(base, L"POST", L"api/agreements/devices", NULL, NULL, NULL, HA_SMALL_LIMIT, &r)
        && r.status == 201 && ha_object(&r, t, ARRAYSIZE(t))
        && ha_copy_w(&r, t, "deviceId", out->device, ARRAYSIZE(out->device)) && ha_device(out->device)
        && ha_copy_w(&r, t, "deviceCredential", out->proof, ARRAYSIZE(out->proof)) && ha_proof(out->proof);
    if (httpStatus) *httpStatus = r.status;
    ha_release(&r); return ok;
}
static BOOL ha_status_request(HOME_STATE *home, DWORD *budget, const WCHAR *base, const WCHAR *auth, const WCHAR *proof,
    const WCHAR *logicalDevice, HA_STATUS *out, DWORD *httpStatus, HANDLE stop, const WCHAR *businessDevice) {
    CX_ADAPTER_REPLY reply = {0}; JT t[64]; WCHAR device[37]; HA_STATUS status = {0};
    BOOL ok, accepted = FALSE, legacy = FALSE;
    ok = businessDevice ? cx_adapter_client_decision(base,auth,proof,businessDevice,&reply,stop)
        : ha_get(home, budget, base, L"api/agreements/decisions", auth, proof, HA_SMALL_LIMIT, &reply, stop);
    if (ok && reply.status == 404) {
        /* Older servers may still prove existing acceptance. Never fall back
         * from an invalid response or from any write, nor sign on legacy. */
        ha_release(&reply);
        legacy = TRUE;
        ok = ha_get(home, budget, base, L"api/agreements/status", auth, proof, HA_SMALL_LIMIT, &reply, stop);
    }
    ok = ok && reply.status == 200 && ha_object(&reply, t, ARRAYSIZE(t))
        && ha_copy_w(&reply, t, "deviceId", device, ARRAYSIZE(device)) && !lstrcmpW(device, logicalDevice)
        && ha_copy_s(&reply, t, "version", status.version, ARRAYSIZE(status.version)) && ha_version(status.version)
        && ha_copy_s(&reply, t, "content_hash", status.hash, ARRAYSIZE(status.hash)) && ha_digest(status.hash);
    if (ok && legacy) ok = t[0].count == 8 && ha_bool(&reply, t, "needsAcceptance", &status.pending);
    else if (ok) {
        ok = t[0].count == 10 && ha_epoch(&reply, t, status.epoch) && ha_bool(&reply, t, "accepted", &accepted);
        if (ok) status.pending = !accepted;
    }
    if (ok) CopyMemory(out, &status, sizeof(status));
    if (httpStatus) *httpStatus = reply.status;
    if (home) home->lastHttpStatus = reply.status;
    ha_release(&reply); return ok;
}
static BOOL ha_status_subject(const WCHAR *base, const WCHAR *auth, const WCHAR *proof,
    const WCHAR *logicalDevice, HA_STATUS *out, DWORD *httpStatus) {
    return ha_status_request(NULL, NULL, base, auth, proof, logicalDevice, out, httpStatus, NULL, NULL);
}
static BOOL ha_status(HOME_STATE *home, DWORD *budget, const WCHAR *base, const WCHAR *auth,
    const HA_RECORD *r, HA_STATUS *out, BOOL *unauthorized) {
    DWORD status = 0;
    BOOL ok = ha_status_request(home, budget, base, auth, r->proof, r->device, out, &status, NULL, NULL);
    if (unauthorized) *unauthorized = status == 401;
    return ok;
}
/* A public response has no device consent field value. Only an authenticated
   response pinned to the preceding status can be used for a decision. */
static BOOL ha_document(const CX_ADAPTER_REPLY *reply, HA_RECORD *r, const HA_STATUS *status, BOOL *reviewed) {
    JT t[80]; char type[32], date[48], *summary;
    char version[49], hash[65], actual[65]; BOOL ok, pending; int need;
    summary = (char *)HeapAlloc(GetProcessHeap(), 0, 8193);
    if (!summary) return FALSE;
    ok = reply->status == 200 && ha_object(reply, t, ARRAYSIZE(t))
        && ha_copy_s(reply, t, "type", type, ARRAYSIZE(type)) && !lstrcmpA(type, "user_agreement")
        && ha_copy_s(reply, t, "version", version, ARRAYSIZE(version)) && (!status || !lstrcmpA(version, status->version))
        && ha_copy_s(reply, t, "content_hash", hash, ARRAYSIZE(hash)) && (!status || !lstrcmpA(hash, status->hash))
        && ha_copy_s(reply, t, "publishedAt", date, ARRAYSIZE(date)) && ha_date(date)
        && ha_copy_s(reply, t, "summary", summary, 8193) && summary[0]
        && (status ? (ha_bool(reply, t, "needsAcceptance", &pending) && pending == status->pending)
            : ((need = ha_field(reply->body, t, "needsAcceptance")) >= 0 && t[need].type == 'p'
                && jeq(reply->body, t, need, "null")))
        && ha_copy_w(reply, t, "body", r->body, ARRAYSIZE(r->body))
        && ha_hash_text(r->body, actual) && !lstrcmpA(actual, hash);
    if (ok) { lstrcpyA(r->version, version); lstrcpyA(r->hash, hash); ok = ha_cached_body(r); }
    if (ok && reviewed && lstrlenA(summary) == sizeof(CX_D04_SUMMARY) - 1) {
        DWORD n = 0; while (summary[n] && summary[n] == CX_D04_SUMMARY[n]) ++n;
        *reviewed = n == sizeof(CX_D04_SUMMARY) - 1;
    }
    HeapFree(GetProcessHeap(), 0, summary);
    return ok;
}

static BOOL ha_current_until(HOME_STATE *home, DWORD *budget, const WCHAR *base, const WCHAR *auth,
    HA_RECORD *r, const HA_STATUS *status, BOOL *reviewed, HANDLE stop) {
    CX_ADAPTER_REPLY reply = {0}; WCHAR path[120]; BOOL ok;
    if (reviewed) *reviewed = FALSE;
    lstrcpyW(path, L"api/agreements/current?version=");
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, status->version, -1, path + lstrlenW(path), 50)) return FALSE;
    ok = ha_get(home, budget, base, path, auth, r->proof, HA_WIRE_LIMIT, &reply, stop)
        && ha_document(&reply, r, status, reviewed);
    if (home) home->lastHttpStatus = reply.status;
    ha_release(&reply);
    return ok;
}

static BOOL ha_current(HOME_STATE *home, DWORD *budget, const WCHAR *base, const WCHAR *auth,
    HA_RECORD *r, const HA_STATUS *status, BOOL *reviewed) {
    return ha_current_until(home, budget, base, auth, r, status, reviewed, NULL);
}
static BOOL ha_submit_decision(const WCHAR *base, const WCHAR *auth, const WCHAR *proof, const WCHAR *logicalDevice,
    const HA_STATUS *seen, BOOL wantAccepted, char next[17]) {
    CX_ADAPTER_REPLY reply = {0}; JT t[80]; BOOL ok, accepted;
    char payload[240], requestId[37], echoed[37], epoch[17], version[49], hash[65], date[48];
    WCHAR id[37], requestWide[37];
    if (!ha_version(seen->version) || !ha_digest(seen->hash) || !ha_next_epoch(seen->epoch, next)
        || !cx_device_instance_new(requestWide, ARRAYSIZE(requestWide)) || !ha_device(requestWide)
        || !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, requestWide, -1, requestId, ARRAYSIZE(requestId), NULL, NULL)) return FALSE;
    wsprintfA(payload, "{\"version\":\"%s\",\"content_hash\":\"%s\",\"epoch\":%s,"
        "\"request_id\":\"%s\",\"action\":\"%s\"}",
        seen->version, seen->hash, seen->epoch, requestId, wantAccepted ? "accept" : "withdraw");
    ok = CX_HOME_AGREEMENT_REQUEST(base, L"POST", L"api/agreements/decisions", auth, proof, payload, HA_SMALL_LIMIT, &reply)
        && reply.status == 200 && ha_object(&reply, t, ARRAYSIZE(t)) && t[0].count == 14
        && ha_bool(&reply, t, "accepted", &accepted) && accepted == wantAccepted
        && ha_copy_s(&reply, t, "version", version, ARRAYSIZE(version)) && !lstrcmpA(version, seen->version)
        && ha_copy_s(&reply, t, "content_hash", hash, ARRAYSIZE(hash)) && !lstrcmpA(hash, seen->hash)
        && ha_copy_s(&reply, t, "request_id", echoed, ARRAYSIZE(echoed)) && !lstrcmpA(echoed, requestId)
        && ha_epoch(&reply, t, epoch) && !lstrcmpA(epoch, next)
        && ha_copy_s(&reply, t, "decidedAt", date, ARRAYSIZE(date)) && ha_date(date)
        && ha_copy_w(&reply, t, "deviceId", id, ARRAYSIZE(id)) && !lstrcmpW(id, logicalDevice);
    ha_release(&reply); return ok;
}

#define HA_PATH_CAP (CX_HOME_EXTENSION_PATH_CAP + 180)
static BOOL ha_record_path(const HOME_STATE *home, const WCHAR *scope, const char *slot,
    WCHAR *out, BOOL create) {
    WCHAR relative[168];
    DWORD i;
    if (!home || !home->options || !scope || lstrlenW(scope) != 64) return FALSE;
    for (i = 0; i < 64; ++i)
        if (scope[i] > 127 || !ha_hex((char)scope[i])) return FALSE;
    if (!slot) slot = "anchor";
    else if (lstrcmpA(slot, "device") && !ha_digest(slot)) return FALSE;
    wsprintfW(relative, CX_ORDINARY_AGREEMENTS L"\\%s-%S.dpapi", scope, slot);
    return cx_ordinary_child(cx_ordinary_configured_root(home->options), relative, out, HA_PATH_CAP - 25, FALSE, create);
}
static BOOL ha_path(HOME_STATE *home, const WCHAR *scope, const char *slot, WCHAR *out) {
    return ha_record_path(home, scope, slot, out, TRUE);
}
/* Protected to this Windows user and scope; failed reads never imply missing consent. */
static BOOL ha_load(const WCHAR *path, const WCHAR *scope, HA_RECORD *out, BOOL *exists) {
    HMODULE crypt; HA_UNPROTECT unprotect; HANDLE f; DWORD n = 0, got; BOOL ok = FALSE;
    DATA_BLOB input = {0}, clear = {0}, entropy = {128, (BYTE *)scope};
    BY_HANDLE_FILE_INFORMATION info;
    *exists = TRUE;
    f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        if (GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND) {
            *exists = FALSE; return TRUE;
        }
        return FALSE;
    }
    if (!GetFileInformationByHandle(f, &info) || info.nNumberOfLinks != 1 || info.nFileSizeHigh
        || (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) goto done;
    n = info.nFileSizeLow;
    if (!n || n > sizeof(*out) + 2048) goto done;
    input.cbData = n; input.pbData = (BYTE *)HeapAlloc(GetProcessHeap(), 0, n);
    if (!input.pbData || !ReadFile(f, input.pbData, n, &got, NULL) || got != n) goto done;
    crypt = LoadLibraryW(L"crypt32.dll");
    unprotect = crypt ? (HA_UNPROTECT)GetProcAddress(crypt, "CryptUnprotectData") : NULL;
    if (unprotect && unprotect(&input, NULL, &entropy, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &clear)
        && (clear.cbData == sizeof(*out) || clear.cbData == (DWORD)FIELD_OFFSET(HA_RECORD, decision))) {
        BOOL legacy = clear.cbData != sizeof(*out);
        ZeroMemory(out, sizeof(*out));
        CopyMemory(out, clear.pbData, clear.cbData);
        ok = out->format == (legacy ? HA_FORMAT_V1 : HA_FORMAT) && !out->device[36] && !out->proof[47]
            && !out->tokenHash[64] && !out->version[48] && !out->hash[64] && !out->epoch[16]
            && ha_device(out->device) && ha_proof(out->proof) && ha_digest(out->tokenHash)
            && out->decision <= HA_WITHDRAWN
            && ((out->decision != HA_SIGNED && out->decision != HA_WITHDRAWING) ||
                (ha_valid_epoch(out->epoch) && out->epoch[0] != '0'));
    }
    if (crypt) FreeLibrary(crypt);
done:
    CloseHandle(f);
    if (clear.pbData) { SecureZeroMemory(clear.pbData, clear.cbData); LocalFree(clear.pbData); }
    if (input.pbData) HeapFree(GetProcessHeap(), 0, input.pbData);
    return ok;
}
static DWORD ha_cache_replace_error(const WCHAR *path, DWORD failure) {
    HANDLE probe;
    if (failure != ERROR_ACCESS_DENIED) return failure;
    /* Windows may report access denied if a reader did not share deletion.
     * A non-mutating handle probe distinguishes that from an ACL failure. */
    probe = CreateFileW(path, DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (probe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION)
        return ERROR_SHARING_VIOLATION;
    if (probe != INVALID_HANDLE_VALUE) CloseHandle(probe);
    return failure;
}
static BOOL ha_store(HOME_STATE *home, const WCHAR *path, const WCHAR *scope, HA_RECORD *r) {
    HMODULE crypt = LoadLibraryW(L"crypt32.dll"); HA_PROTECT protect;
    WCHAR temp[HA_PATH_CAP]; DATA_BLOB input = {sizeof(*r), (BYTE *)r}, cipher = {0}, entropy = {128, (BYTE *)scope};
    HANDLE f; DWORD wrote, failure, attempt; BOOL ok = FALSE;
    if (!crypt) return FALSE;
    protect = (HA_PROTECT)GetProcAddress(crypt, "CryptProtectData");
    if (!protect || !protect(&input, NULL, &entropy, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &cipher)) goto done;
    lstrcpyW(temp, path); wsprintfW(temp + lstrlenW(temp), L".%08lx.%08lx.tmp", GetCurrentProcessId(), GetCurrentThreadId());
    for (attempt = 0; !ha_cancelled(home); ++attempt) {
        f = CreateFileW(temp, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        if (f == INVALID_HANDLE_VALUE) failure = GetLastError();
        else {
            if (!WriteFile(f, cipher.pbData, cipher.cbData, &wrote, NULL)) failure = GetLastError();
            else if (wrote != cipher.cbData) failure = ERROR_WRITE_FAULT;
            else if (!FlushFileBuffers(f)) failure = GetLastError();
            else failure = ERROR_SUCCESS;
            CloseHandle(f);
            if (!failure && !ha_cancelled(home)) {
                ok = MoveFileExW(temp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
                if (!ok) failure = ha_cache_replace_error(path, GetLastError());
            }
            if (ok) break;
            /* Only clean up the temporary file created by this attempt. */
            if (!DeleteFileW(temp)) break;
        }
        if ((failure != ERROR_SHARING_VIOLATION && failure != ERROR_LOCK_VIOLATION)
            || attempt >= HA_RETRY_LIMIT || !ha_retry_wait(home, attempt)) break;
    }
done:
    if (cipher.pbData) LocalFree(cipher.pbData);
    FreeLibrary(crypt); return ok;
}

typedef struct HA_READER_STATE {
    HOME_STATE *home;
    HWND edit, accept, label, heading, source;
    HFONT titleFont, textFont, hintFont;
    RECT paper;
    UINT dpi;
    BOOL consent, rebind, withdraw, bottom, confirmed, active, narrow;
    DWORD reached;
    int seconds;
} HA_READER_STATE;

enum { HA_READER_HEADING = 1724, HA_READER_SOURCE, HA_READER_PROGRESS };

static int ha_reader_px(const HA_READER_STATE *r, int pixels) {
    return MulDiv(pixels, (int)r->dpi, 96);
}

/* The reader runs on its own worker. Use the home window only as a monitor
   hint, never as a cross-thread owner or a target for synchronous messages. */
static BOOL ha_reader_frame(HA_READER_STATE *r, DWORD style, DWORD exStyle, RECT *bounds) {
    MONITORINFO monitor = { sizeof(monitor) };
    RECT frame = {0};
    BOOL compact = r->withdraw || r->rebind;
    int width, height, dx, dy;
    if (!GetMonitorInfoW(MonitorFromWindow(r->home->window, MONITOR_DEFAULTTONEAREST), &monitor) ||
        !AdjustWindowRectEx(&frame, style, FALSE, exStyle)) return FALSE;
    dx = frame.right - frame.left;
    dy = frame.bottom - frame.top;
    width = monitor.rcWork.right - monitor.rcWork.left - dx - 24;
    height = monitor.rcWork.bottom - monitor.rcWork.top - dy - 24;
    if (width <= 0 || height <= 0) return FALSE;
    /* Shorten the scrollable body before reducing text on a small monitor. */
    r->dpi = min(home_dpi, (UINT)min(width * 96 / 344, height * 96 / (compact ? 340 : 400)));
    if (!r->dpi) return FALSE;
    r->narrow = width < ha_reader_px(r, 536);
    width = min(width, ha_reader_px(r, compact ? 560 : 752)) + dx;
    height = min(height, ha_reader_px(r, compact ? (r->narrow ? 380 : 278) : 608)) + dy;
    bounds->left = monitor.rcWork.left + (monitor.rcWork.right - monitor.rcWork.left - width) / 2;
    bounds->top = monitor.rcWork.top + (monitor.rcWork.bottom - monitor.rcWork.top - height) / 2;
    bounds->right = bounds->left + width;
    bounds->bottom = bounds->top + height;
    return TRUE;
}

static HWND ha_reader_control(HWND window, const WCHAR *type, const WCHAR *text, DWORD style,
    int id, HFONT font, int x, int y, int width, int height) {
    HWND control = CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | style, x, y, width, height,
        window, (HMENU)(INT_PTR)id, home_instance, NULL);
    if (control) SendMessageW(control, WM_SETFONT, (WPARAM)font, FALSE);
    return control;
}

/* Keep long versions and source URLs selectable and fully accessible. A
   fixed-height static with ellipsis could conceal the end of a service path. */
static BOOL ha_reader_header(HWND hwnd, HA_READER_STATE *r, const WCHAR *banner, int x, int width, LONG *bottom) {
    WCHAR heading[128], info[CX_HOME_ADAPTER_URL_CAP + 160];
    const WCHAR *base = r->withdraw ? home_agreement_subject(r->home)->base : r->home->pendingConfig.adapterBaseUrl;
    const WCHAR *text = banner;
    int count = 0, split = 0, y = ha_reader_px(r, 19), height = ha_reader_px(r, 34);
    int sourceHeight = ha_reader_px(r, 23);
    HDC dc = GetDC(hwnd);
    HGDIOBJ original;
    SIZE extent;
    BOOL multiline, hasSource, scrollable = FALSE;
    if (!dc) return FALSE;
    while (text[count] && text[count] != L'\r' && text[count] != L'\n') {
        if (count && text[count] == L'·' && text[count - 1] == L' ' && text[count + 1] == L' ') split = count - 1;
        ++count;
    }
    hasSource = text[count] != 0;
    original = SelectObject(dc, r->titleFont);
    if (count > 0 && count < (int)ARRAYSIZE(heading) && GetTextExtentPoint32W(dc, text, count, &extent)
        && extent.cx <= width) {
        lstrcpynW(heading, text, count + 1);
        text += count;
        while (*text == L'\r' || *text == L'\n') ++text;
    } else if (split && split < (int)ARRAYSIZE(heading) && GetTextExtentPoint32W(dc, text, split, &extent)
        && extent.cx <= width) {
        lstrcpynW(heading, text, split + 1);
        text += split + 3; /* Move the full version to the source area. */
    } else {
        lstrcpyW(heading, r->withdraw ? L"撤回协议同意" : r->rebind ? L"重新登记设备" : L"用户协议");
    }
    SelectObject(dc, r->hintFont);
    home_copy(info, ARRAYSIZE(info), text);
    if (!hasSource) {
        /* Never include credentials or parameters from an untrusted address. */
        int i;
        for (i = 0; base[i] && base[i] > 32 && base[i] != L'@' && base[i] != L'?' && base[i] != L'#'; ++i) { }
        if (!base[i] && ((i >= 8 && CompareStringOrdinal(base, 8, L"https://", 8, TRUE) == CSTR_EQUAL) ||
            (i >= 7 && CompareStringOrdinal(base, 7, L"http://", 7, TRUE) == CSTR_EQUAL))) {
            home_append(info, ARRAYSIZE(info), info[0] ? L"\r\n来源：" : L"来源：");
            home_append(info, ARRAYSIZE(info), base);
        }
    }
    for (count = 0; info[count] && info[count] != L'\r' && info[count] != L'\n'; ++count) { }
    multiline = info[count] || !GetTextExtentPoint32W(dc, info, count, &extent) || extent.cx > width;
    if (multiline && info[0]) {
        RECT lines = {0, 0, width, 0};
        int maxHeight = ha_reader_px(r, r->narrow ? 66 : 50);
        int needed = DrawTextW(dc, info, -1, &lines, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
        scrollable = !needed || needed > maxHeight || lines.right > width;
        sourceHeight = scrollable ? maxHeight : needed;
    }
    SelectObject(dc, original);
    ReleaseDC(hwnd, dc);
    r->heading = ha_reader_control(hwnd, L"STATIC", heading, SS_NOPREFIX | SS_CENTERIMAGE, HA_READER_HEADING,
        r->titleFont, x, y, width, height);
    if (!r->heading) return FALSE;
    y += height;
    if (info[0]) {
        y += ha_reader_px(r, 4);
        r->source = ha_reader_control(hwnd, scrollable ? L"EDIT" : L"STATIC", info,
            scrollable ? WS_TABSTOP | WS_VSCROLL | ES_READONLY | ES_MULTILINE | ES_AUTOVSCROLL :
                SS_NOPREFIX | (multiline ? 0 : SS_CENTERIMAGE),
            HA_READER_SOURCE, r->hintFont, x, y, width, sourceHeight);
        if (!r->source || GetWindowTextLengthW(r->source) != lstrlenW(info)) return FALSE;
        y += sourceHeight;
    }
    *bottom = y + ha_reader_px(r, 14);
    return TRUE;
}

static void ha_reader_tick(HWND hwnd, HA_READER_STATE *r) {
    SCROLLINFO scroll = { sizeof(scroll), SIF_RANGE | SIF_PAGE | SIF_POS };
    DWORD now, elapsed;
    int seconds;
    BOOL bottom;
    WCHAR caption[64];
    if (ha_cancelled(r->home)) { DestroyWindow(hwnd); return; }
    if (!r->active || !r->consent) return;
    bottom = GetScrollInfo(r->edit, SB_VERT, &scroll) && scroll.nPage > 0
        && (LONG)scroll.nPos + (LONG)scroll.nPage - 1 >= scroll.nMax;
    now = GetTickCount();
    if (bottom && !r->bottom) r->reached = now;
    r->bottom = bottom;
    elapsed = now - r->reached;
    seconds = !bottom ? -1 : elapsed >= 5000 ? 0 : (int)((5000 - elapsed + 999) / 1000);
    if (seconds == r->seconds) return;
    r->seconds = seconds;
    EnableWindow(r->accept, seconds == 0);
    if (seconds > 0) wsprintfW(caption, L"请在底部再停留 %d 秒", seconds);
    SetWindowTextW(r->label, seconds > 0 ? caption : seconds == 0 ?
        L"已读至文末，请确认是否同意" : L"请滚动至文末并停留 5 秒");
}

static LRESULT CALLBACK ha_reader_proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    HA_READER_STATE *r = (HA_READER_STATE *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (message == WM_NCCREATE) {
        r = (HA_READER_STATE *)((CREATESTRUCTW *)lParam)->lpCreateParams;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)r);
    }
    if (!r) return DefWindowProcW(hwnd, message, wParam, lParam);
    if (message == WM_DESTROY) {
        r->active = FALSE;
        KillTimer(hwnd, 1);
        return 0;
    }
    if (message == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        cx_ui_round(dc, &r->paper, GetSysColor(COLOR_WINDOW), cx_ui_contrast() ?
            GetSysColor(COLOR_WINDOWTEXT) : CX_UI_LINE, ha_reader_px(r, 10));
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (message == WM_CTLCOLORSTATIC || message == WM_CTLCOLOREDIT) {
        HWND control = (HWND)lParam;
        COLORREF color = control == r->source ? CX_UI_MUTED : control == r->label ?
            (r->consent && r->bottom ? CX_UI_ACCENT : CX_UI_MUTED) : CX_UI_TEXT;
        /* Read-only EDIT controls also send WM_CTLCOLORSTATIC. Scrolling
           reuses the old pixels, so the body and long source must paint
           their background even when the parent isn't being repainted. */
        return (LRESULT)cx_ui_window_text((HDC)wParam, color, OPAQUE);
    }
    if (r->active && message == WM_COMMAND && HIWORD(wParam) == EN_VSCROLL && lParam &&
        ((HWND)lParam == r->edit || (HWND)lParam == r->source)) {
        /* At fractional DPI the last visible row may be only a few pixels
           tall. Let Windows coalesce scrolls and erase that partial row too. */
        InvalidateRect((HWND)lParam, NULL, TRUE);
        if ((HWND)lParam == r->edit) ha_reader_tick(hwnd, r);
        return 0;
    }
    if (r->active && message == WM_TIMER && wParam == 1) {
        ha_reader_tick(hwnd, r);
        return 0;
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wParam) == HA_CANCEL)) {
        DestroyWindow(hwnd); return 0;
    }
    if (message == WM_COMMAND && LOWORD(wParam) == HA_ACCEPT && HIWORD(wParam) == BN_CLICKED
        && r->active && lParam && (HWND)lParam == r->accept) {
        ha_reader_tick(hwnd, r);
        if (r->active && !ha_cancelled(r->home) && IsWindowEnabled(r->accept) &&
            (r->rebind || r->withdraw || (r->consent && r->bottom && GetTickCount() - r->reached >= 5000))) {
            r->confirmed = TRUE; DestroyWindow(hwnd);
        }
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

static BOOL ha_reader_show(HOME_STATE *home, const WCHAR *banner, const WCHAR *body, BOOL consent, BOOL rebind, BOOL withdraw) {
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN;
    const DWORD exStyle = WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT;
    WNDCLASSW klass = {0}; HA_READER_STATE r = {0}; HWND hwnd = NULL, cancel; MSG msg;
    WCHAR *display = NULL;
    DWORD n, i, at = 0;
    RECT bounds, client;
    int x, width, buttonY, buttonH, cancelX, acceptX, cancelW, acceptW, hintY, hintH, hintW, inset;
    BOOL action = consent || rebind || withdraw;
    if (ha_cancelled(home)) return FALSE;
    r.home = home; r.consent = consent; r.rebind = rebind; r.withdraw = withdraw; r.seconds = -2;
    if (!ha_reader_frame(&r, style, exStyle, &bounds)) return FALSE;
    klass.lpfnWndProc = ha_reader_proc; klass.hInstance = home_instance;
    klass.hCursor = LoadCursorW(NULL, IDC_ARROW); klass.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    klass.lpszClassName = HA_READER;
    if (!RegisterClassW(&klass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return FALSE;
    r.titleFont = cx_ui_font(r.dpi, 21, TRUE);
    r.textFont = cx_ui_font(r.dpi, 15, FALSE);
    r.hintFont = cx_ui_font(r.dpi, 14, FALSE);
    if (!r.titleFont || !r.textFont || !r.hintFont) goto done;
    hwnd = CreateWindowExW(exStyle, HA_READER, L"原生浏览器 · 用户协议", style,
        bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top,
        NULL, NULL, home_instance, &r);
    if (!hwnd || !GetClientRect(hwnd, &client)) goto done;
    home_set_icon(hwnd);
    x = ha_reader_px(&r, r.narrow ? 18 : 24);
    width = client.right - 2 * x;
    buttonH = ha_reader_px(&r, 38);
    buttonY = client.bottom - ha_reader_px(&r, 20) - buttonH;
    acceptW = r.narrow ? (width - ha_reader_px(&r, 12)) / 2 : ha_reader_px(&r, 128);
    cancelW = r.narrow && action ? width - acceptW - ha_reader_px(&r, 12) : ha_reader_px(&r, 108);
    acceptX = client.right - x - acceptW;
    cancelX = (action ? acceptX - ha_reader_px(&r, 12) : client.right - x) - cancelW;
    hintY = buttonY; hintH = buttonH; hintW = cancelX - x - ha_reader_px(&r, 12);
    if (r.narrow && action) {
        hintH = ha_reader_px(&r, 24);
        hintY -= hintH + ha_reader_px(&r, 10);
        hintW = width;
    }
    r.paper.left = x; r.paper.right = client.right - x;
    r.paper.bottom = hintY - ha_reader_px(&r, r.narrow ? 10 : 18);
    if (!ha_reader_header(hwnd, &r, banner, x, width, &r.paper.top)) goto done;
    inset = ha_reader_px(&r, r.narrow ? 10 : 14);
    r.edit = ha_reader_control(hwnd, L"EDIT", L"", WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
        HA_BODY, r.textFont, x + inset, r.paper.top + inset, width - 2 * inset, r.paper.bottom - r.paper.top - 2 * inset);
    if (!r.edit) goto done;
    n = (DWORD)lstrlenW(body);
    display = (WCHAR *)HeapAlloc(GetProcessHeap(), 0, (n * 2 + 1) * sizeof(WCHAR));
    if (!display) goto done;
    for (i = 0; i < n; ++i) {
        if (body[i] == L'\n' && (!i || body[i - 1] != L'\r')) display[at++] = L'\r';
        display[at++] = body[i];
    }
    display[at] = 0;
    SendMessageW(r.edit, EM_SETLIMITTEXT, HA_DOC_MAX * 2 + 1, 0);
    if (!SetWindowTextW(r.edit, display) || (DWORD)GetWindowTextLengthW(r.edit) != at) goto done;
    HeapFree(GetProcessHeap(), 0, display); display = NULL;
    SendMessageW(r.edit, EM_SETSEL, 0, 0);
    SendMessageW(r.edit, EM_SCROLLCARET, 0, 0);
    if (withdraw || rebind) {
        SCROLLINFO scroll = { sizeof(scroll), SIF_RANGE | SIF_PAGE };
        if (GetScrollInfo(r.edit, SB_VERT, &scroll) && (LONG)scroll.nPage > scroll.nMax - scroll.nMin)
            ShowScrollBar(r.edit, SB_VERT, FALSE);
    }
    r.label = ha_reader_control(hwnd, L"STATIC", consent ? L"请滚动至文末并停留 5 秒" :
        withdraw ? L"仅影响本机" : rebind ? L"重新登记后需签署协议" : L"只读模式",
        SS_CENTERIMAGE | SS_NOPREFIX, HA_READER_PROGRESS, r.hintFont, x, hintY, hintW, hintH);
    cancel = ha_reader_control(hwnd, L"BUTTON", consent ? L"拒绝 / 关闭" : action ? L"取消" : L"关闭",
        WS_TABSTOP | BS_DEFPUSHBUTTON, HA_CANCEL, r.textFont, cancelX, buttonY, cancelW, buttonH);
    if (action) r.accept = ha_reader_control(hwnd, L"BUTTON",
        withdraw ? L"撤回同意" : rebind ? L"重新登记" : L"同意并继续",
        WS_TABSTOP | (consent ? WS_DISABLED : 0), HA_ACCEPT, r.textFont, acceptX, buttonY, acceptW, buttonH);
    if (!r.label || !cancel || (action && !r.accept) || !SetTimer(hwnd, 1, 100, NULL)) goto done;
    cx_ui_button(cancel, CX_UI_SECONDARY);
    if (action) cx_ui_button(r.accept, withdraw ? CX_UI_DANGER : CX_UI_PRIMARY);
    r.active = TRUE;
    ShowWindow(hwnd, SW_SHOW); UpdateWindow(hwnd); SetFocus(cancel);
    while (IsWindow(hwnd) && !ha_cancelled(home)) {
        /* Cross-thread closes may arrive inside PeekMessage without queuing
           another message. A bounded wait also observes host cancellation. */
        if (!PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (IsWindow(hwnd)) MsgWaitForMultipleObjects(0, NULL, FALSE, 100, QS_ALLINPUT);
        } else if (msg.message == WM_QUIT || (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE)) {
            DestroyWindow(hwnd);
        } else if (msg.message == WM_KEYDOWN && msg.wParam == VK_TAB &&
                   (msg.hwnd == hwnd || IsChild(hwnd, msg.hwnd))) {
            /* Dialog navigation can select all text on focus and scroll the
               read-only edit to its end. Move focus without changing the caret. */
            HWND next = GetNextDlgTabItem(hwnd, GetFocus(), (GetKeyState(VK_SHIFT) & 0x8000) != 0);
            if (next) SetFocus(next);
        } else if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
    }
done:
    if (hwnd && IsWindow(hwnd)) DestroyWindow(hwnd);
    if (display) HeapFree(GetProcessHeap(), 0, display);
    if (r.hintFont) DeleteObject(r.hintFont);
    if (r.textFont) DeleteObject(r.textFont);
    if (r.titleFont) DeleteObject(r.titleFont);
    return r.confirmed && !ha_cancelled(home);
}
static BOOL ha_reader(HOME_STATE *home, const WCHAR *banner, const WCHAR *body, BOOL consent, BOOL rebind) {
    return ha_reader_show(home, banner, body, consent, rebind, FALSE);
}
#ifndef CX_HOME_AGREEMENT_WITHDRAW_CONFIRM
static BOOL ha_withdraw_confirm(HOME_STATE *home) {
    WCHAR banner[128];
    lstrcpyW(banner, L"撤回本机对当前用户协议的同意 · 版本 ");
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, home_agreement_subject(home)->version,
        -1, banner + lstrlenW(banner), 49)) return FALSE;
    return ha_reader_show(home, banner,
        L"此操作只撤回本机在当前服务的协议同意。撤回后停止本机新的受保护操作和诊断回传，不会删除已有日志。以后可以重新阅读并明确同意。",
        FALSE, FALSE, TRUE);
}
#define CX_HOME_AGREEMENT_WITHDRAW_CONFIRM ha_withdraw_confirm
#endif
#ifndef CX_HOME_AGREEMENT_READER
#define CX_HOME_AGREEMENT_READER ha_reader
#endif
/* If device registration is unavailable the public document is still
   readable, but this fallback can never sign or authorize anything. */
static BOOL home_public_notice(HOME_STATE *home) {
    WCHAR base[CX_HOME_ADAPTER_URL_CAP];
    CX_ADAPTER_REPLY reply = {0}; HA_RECORD *record;
    BOOL ok;
    if (!home->ordinaryLayout || home->examPage
        || home->pendingConfig.scriptIdentity[0] || ha_cancelled(home)
        || !cx_ordinary_source_base(home->pendingConfig.adapterBaseUrl, base, ARRAYSIZE(base))) return FALSE;
    record = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*record));
    if (!record) return FALSE;
    ok = cx_adapter_request(base, L"GET", L"/api/agreements/current", NULL, NULL, 5000, HA_WIRE_LIMIT,
        &reply, NULL, 0) && ha_document(&reply, record, NULL, NULL) && !ha_cancelled(home);
    ha_release(&reply);
    if (ok) (void)CX_HOME_AGREEMENT_READER(home,
        L"暂时无法核对本机签署状态。以下协议仅供阅读，搜题等联网功能暂不可用。", record->body, FALSE, FALSE);
    ha_free_record(record);
    return ok;
}

static BOOL ha_same(const HA_STATUS *s, const HA_RECORD *r) {
    return !lstrcmpA(s->hash, r->hash) && !lstrcmpA(s->version, r->version);
}
/* v1.0 history: shared -> multi-browser -> multi-browser with images -> multi-browser with images & sanitized own-script stack.
   The exact new body requires a pending decision and a fresh review. */
static BOOL ha_same_version_conflict(const HA_STATUS *status, const HA_RECORD *record) {
    if (lstrcmpA(status->version,record->version) || !lstrcmpA(status->hash,record->hash)) return FALSE;
    if (lstrcmpA(status->version, "v1.0") || !status->pending) return TRUE;
    if (!lstrcmpA(record->hash, CX_BROWSER_IMAGE_HASH))
        return lstrcmpA(status->hash, CX_BROWSER_STACK_HASH) != 0;
    if (!lstrcmpA(record->hash, CX_BROWSER_NOTICE_HASH))
        return lstrcmpA(status->hash, CX_BROWSER_IMAGE_HASH) && lstrcmpA(status->hash, CX_BROWSER_STACK_HASH);
    if (lstrcmpA(record->hash, CX_AUTO_DIAGNOSTIC_HASH) &&
        lstrcmpA(record->hash, CX_PREVIOUS_AUTO_DIAGNOSTIC_HASH) &&
        lstrcmpA(record->hash, "93a4c6d73427092e5b2f0154549bf40b70dfcae81f65a41128e3abdc9739b1c2") &&
        lstrcmpA(record->hash, "bf373d707b4ed613a435174bcb5839029380e932aa19d367835bb66509124eed")) return TRUE;
    return lstrcmpA(status->hash, CX_BROWSER_NOTICE_HASH)
        && lstrcmpA(status->hash, CX_BROWSER_IMAGE_HASH)
        && lstrcmpA(status->hash, CX_BROWSER_STACK_HASH);
}
typedef struct HA_WORK {
    WCHAR base[CX_HOME_ADAPTER_URL_CAP], input[CX_HOME_ADAPTER_URL_CAP + CX_DEVICE_ID_CAP + 2];
    WCHAR auth[CX_HOME_API_KEY_CAP + 8], scope[65], guardName[96], anchor[HA_PATH_CAP], account[HA_PATH_CAP];
    WCHAR deviceCache[HA_PATH_CAP];
    char hash[65], token[65];
} HA_WORK;

/* Old releases stored a token hash in the DPAPI record and sometimes bound
   the server proof to an account. A separate device slot never imports those
   decisions. Its scope is exactly the canonical provider and local device ID. */
static const char ha_device_slot[] = "0000000000000000000000000000000000000000000000000000000000000000";

static BOOL ha_memory_only(const HOME_STATE *home) {
    return home->options->noDiskWrite || home->options->executionModeMemory;
}

static BOOL ha_local_candidate(HOME_STATE *home, WCHAR *id, DWORD cap) {
    WCHAR path[CX_HOME_EXTENSION_PATH_CAP];
    if (ha_memory_only(home)) {
        if (!home->volatileAgreementId[0] && !cx_device_uuid_v4(home->volatileAgreementId,
            ARRAYSIZE(home->volatileAgreementId))) return FALSE;
        home_copy(id, cap, home->volatileAgreementId);
        return ha_device(id);
    }
    return home_device_config_path(home, path, ARRAYSIZE(path))
        && cx_device_host_agreement_id(path, id, cap) && ha_device(id);
}

static BOOL ha_scope(HA_WORK *work, const WCHAR *service, const WCHAR *candidate) {
    DWORD length;
    if (!ha_device(candidate) || !cx_ordinary_source_base(service, work->base, ARRAYSIZE(work->base))) return FALSE;
    lstrcpyW(work->input, work->base); length = (DWORD)lstrlenW(work->input) + 1;
    lstrcpyW(work->input + length, candidate); length += (DWORD)lstrlenW(candidate) + 1;
    return cx_adapter_agreement_sha256((BYTE *)work->input, length * sizeof(WCHAR), work->hash)
        && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, work->hash, -1, work->scope, ARRAYSIZE(work->scope));
}

static void ha_local_owner(HA_NATIVE_OWNER *owner, const HA_WORK *work, const WCHAR *candidate, const HA_RECORD *r) {
    SecureZeroMemory(owner, sizeof(*owner));
    owner->deviceOnly = TRUE;
    home_copy(owner->base, ARRAYSIZE(owner->base), work->base);
    home_copy(owner->device, ARRAYSIZE(owner->device), candidate);
    lstrcpyW(owner->logicalDevice, r->device);
    lstrcpyW(owner->proof, r->proof);
    lstrcpyA(owner->version, r->version); lstrcpyA(owner->hash, r->hash); lstrcpyA(owner->epoch, r->epoch);
}

/* No enrollment, provider reads or business authorization on startup.
   The DPAPI entropy binds the record to this exact base and local device.
   The installation proof in it is only for a subsequent explicit action. */
static void ha_restore_local(HOME_STATE *home) {
    WCHAR path[CX_HOME_EXTENSION_PATH_CAP], candidate[CX_DEVICE_ID_CAP];
    HA_WORK *work = NULL;
    HA_RECORD *record = NULL;
    BOOL exists = FALSE;
    if (!home->ordinaryLayout || home->examPage || ha_memory_only(home)) return;
    SecureZeroMemory(&home->agreementOwner, sizeof(home->agreementOwner));
    home->localSignature = FALSE;
    home->agreementNeedsCheck = TRUE;
    if (!home_device_read_config_path(home, path, ARRAYSIZE(path))
        || !cx_device_host_read_agreement_id(path, candidate, ARRAYSIZE(candidate))) return;
    if (!candidate[0]) { home->agreementNeedsCheck = FALSE; return; }
    work = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*work));
    record = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*record));
    if (!work || !record || !ha_scope(work, home->config->adapterBaseUrl, candidate)
        || !ha_record_path(home, work->scope, "device", work->deviceCache, FALSE)
        || !ha_load(work->deviceCache, work->scope, record, &exists)) goto done;
    if (!exists) {
        /* A previous account-bound cache must be rechecked with its own
           credentials. Never import it as a device-only signature. */
        if (ha_record_path(home, work->scope, NULL, work->anchor, FALSE) && ha_load(work->anchor, work->scope, record, &exists))
            home->agreementNeedsCheck = exists;
        goto done;
    }
    if (lstrcmpA(record->tokenHash, ha_device_slot) || !ha_cached_body(record)) goto done;
    home->agreementNeedsCheck = record->decision == HA_UNCHECKED || record->decision == HA_WITHDRAWING;
    if (record->decision == HA_SIGNED || record->decision == HA_WITHDRAWING) {
        ha_local_owner(&home->agreementOwner, work, candidate, record);
        home->localSignature = record->decision == HA_SIGNED;
    }
    if (record->decision == HA_WITHDRAWING || record->decision == HA_WITHDRAWN)
        InterlockedExchange(&home->agreementWithdrawalHold, 1);
done:
    ha_free_record(record);
    if (work) { SecureZeroMemory(work, sizeof(*work)); HeapFree(GetProcessHeap(), 0, work); }
}

static BOOL ha_commit_record(HOME_STATE *home, HA_WORK *work, HA_RECORD *r, BOOL deviceOnly) {
    if (ha_memory_only(home)) {
        if (!home->agreementMemory) home->agreementMemory = HeapAlloc(GetProcessHeap(), 0, sizeof(*r));
        if (!home->agreementMemory) return FALSE;
        CopyMemory(home->agreementMemory, r, sizeof(*r));
        lstrcpyW(home->agreementMemoryScope, work->scope);
        return TRUE;
    }
    return deviceOnly ? ha_store(home, work->deviceCache, work->scope, r)
        : (ha_store(home, work->account, work->scope, r) && ha_store(home, work->anchor, work->scope, r));
}

static HANDLE ha_lock_scope(HOME_STATE *home, HA_WORK *work) {
    DWORD i, wait;
    HANDLE guard;
    lstrcpyW(work->guardName, L"Local\\CXPlusAgreement-"); lstrcatW(work->guardName, work->scope);
    guard = CreateMutexW(NULL, FALSE, work->guardName);
    if (!guard) return NULL;
    for (i = 0; i < 120 && !ha_cancelled(home); ++i) {
        wait = WaitForSingleObject(guard, 100);
        if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED) return guard;
        if (wait != WAIT_TIMEOUT) break;
    }
    CloseHandle(guard);
    return NULL;
}

/* Write the stop before dispatch. A lost reply leaves the original proof
   available for an explicit retry, never as a locally accepted decision. */
static BOOL ha_mark_withdrawal(HOME_STATE *home, const HA_NATIVE_OWNER *owner, DWORD decision) {
    HA_WORK *work = NULL;
    HA_RECORD *r = NULL;
    HANDLE guard = NULL;
    BOOL exists, ok = FALSE;
    if (!owner->deviceOnly || ha_memory_only(home)) return TRUE;
    work = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*work));
    r = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*r));
    if (!work || !r || !ha_scope(work, owner->base, owner->device)) goto done;
    if (home->agreementMemory && !lstrcmpW(work->scope, home->agreementMemoryScope)) {
        home->agreementMemory->decision = decision;
        ok = TRUE;
        goto done;
    }
    guard = ha_lock_scope(home, work);
    if (!guard || !ha_path(home, work->scope, "device", work->deviceCache)
        || !ha_load(work->deviceCache, work->scope, r, &exists) || !exists
        || lstrcmpA(r->tokenHash, ha_device_slot) || lstrcmpW(r->device, owner->logicalDevice)
        || lstrcmpW(r->proof, owner->proof) || lstrcmpA(r->hash, owner->hash)
        || lstrcmpA(r->version, owner->version) || lstrcmpA(r->epoch, owner->epoch)) goto done;
    r->decision = decision;
    ok = ha_commit_record(home, work, r, TRUE);
done:
    if (guard) { ReleaseMutex(guard); CloseHandle(guard); }
    ha_free_record(r);
    if (work) { SecureZeroMemory(work, sizeof(*work)); HeapFree(GetProcessHeap(), 0, work); }
    return ok;
}

static BOOL home_agreement_admit_decision(HOME_STATE *home, const WCHAR *candidate, HA_NATIVE_OWNER *owner,
    BOOL *explicitAccept) {
    HA_RECORD *r = NULL, *stage = NULL, *current;
    HA_WORK *work = NULL;
    HA_STATUS status = {0}, observed;
    char expectedEpoch[17];
    HANDLE guard = NULL;
    BOOL ok = FALSE, exists = FALSE, denied = FALSE, readyBody = FALSE;
    const WCHAR *error = L"暂时无法在线核对当前用户协议，请检查连接后重试。";
    DWORD i, readRetries = 3;
    const CX_HOME_CONFIG *config = &home->pendingConfig;
    BOOL signedHere = FALSE, reviewed = FALSE;
    BOOL deviceOnly = TRUE, readerShown = FALSE;
    const WCHAR *auth = NULL;
    int d04Notice = -1;
    DWORD enrollStatus = 0;
    if (explicitAccept) *explicitAccept = FALSE;
    if (owner) SecureZeroMemory(owner, sizeof(*owner));
    home->admitNetworkError = FALSE;
    home->lastHttpStatus = 0;
    if (ha_cancelled(home)) goto done;
    work = (HA_WORK *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*work));
    if (!work) goto done;
    if (!candidate || !ha_scope(work, config->adapterBaseUrl, candidate)) {
        error = L"无法核对服务地址或本机设备标识。"; goto done;
    }
    if (config->apiKey[0]) {
        for (i = 0; config->apiKey[i]; ++i) if (config->apiKey[i] <= 32 || config->apiKey[i] > 126) goto done;
        lstrcpyW(work->auth, L"Bearer "); lstrcatW(work->auth, config->apiKey);
        if (!ha_hash_text(config->apiKey, work->token)) goto done;
    }
    r = (HA_RECORD *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*r));
    stage = (HA_RECORD *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*stage));
    if (!r || !stage) goto done;
    if (ha_memory_only(home)) {
        if (home->agreementMemory && !lstrcmpW(work->scope, home->agreementMemoryScope)) {
            CopyMemory(r, home->agreementMemory, sizeof(*r)); exists = TRUE;
            deviceOnly = !lstrcmpA(r->tokenHash, ha_device_slot);
            if (!deviceOnly && !config->apiKey[0]) goto done;
        }
    } else {
        guard = ha_lock_scope(home, work);
        if (!guard || ha_cancelled(home)) goto done;
        error = L"无法安全读取本机协议缓存，暂时无法使用搜题等联网功能。";
        if (!ha_path(home, work->scope, "device", work->deviceCache)
            || !ha_load(work->deviceCache, work->scope, r, &exists)
            || (exists && lstrcmpA(r->tokenHash, ha_device_slot))) goto done;
        if (!exists && config->apiKey[0]) {
            if (!ha_path(home, work->scope, NULL, work->anchor)
                || !ha_path(home, work->scope, work->token, work->account)
                || !ha_load(work->account, work->scope, r, &exists)
                || (!exists && !ha_load(work->anchor, work->scope, r, &exists))) goto done;
            if (exists) deviceOnly = FALSE;
        }
        error = L"暂时无法核对本机用户协议，无法使用搜题等联网功能。请稍后重试。";
    }
    if (!exists) error = L"无法在线核对当前用户协议，普通浏览器会话未启动。首次请联网获取当前协议并签署。";
    auth = deviceOnly ? NULL : work->auth;
    if (ha_cancelled(home)) goto done;
    if (!exists) {
        if (!ha_enroll(work->base, r, &enrollStatus)) {
            if (!ha_cancelled(home) && home_ordinary_network_status(enrollStatus)) home->admitNetworkError = TRUE;
            goto done;
        }
    }
    if (ha_cancelled(home)) goto done;
    if (!ha_status(home, &readRetries, work->base, auth, r, &status, &denied)) {
        if (!ha_cancelled(home) && home_ordinary_network_status(home->lastHttpStatus)) home->admitNetworkError = TRUE;
        if (denied && exists && !ha_cancelled(home) && !home->autoAdmit && CX_HOME_AGREEMENT_READER(home, L"本机原有的协议凭据未通过核验",
            L"重新登记仅创建独立的设备协议记录。之后需要重新阅读并签署，原有记录不会被转移。",
            FALSE, TRUE)) {
            SecureZeroMemory(r, sizeof(*r));
            deviceOnly = TRUE;
            auth = NULL;
            if (ha_cancelled(home) || !ha_enroll(work->base, r, &enrollStatus) || ha_cancelled(home)
                || !ha_status(home, &readRetries, work->base, auth, r, &status, NULL)) {
                if (!ha_cancelled(home) && (home_ordinary_network_status(enrollStatus)
                    || home_ordinary_network_status(home->lastHttpStatus))) home->admitNetworkError = TRUE;
                goto done;
            }
        } else goto done;
    }
    if (ha_cancelled(home)) goto done;
    /* A legacy account-bound installation can still prove its own past
       decision. When new consent is needed, never copy that decision or
       require a bearer for the replacement device signature. */
    if (!deviceOnly && status.pending && !(cx_d04_provider_matches(work->base)
        && !lstrcmpA(status.version, CX_D04_VERSION) && !lstrcmpA(status.hash, CX_D04_HASH))) {
        HA_STATUS fresh = {0};
        if (ha_same_version_conflict(&status,r)) goto done;
        SecureZeroMemory(r, sizeof(*r));
        deviceOnly = TRUE;
        auth = NULL;
        if (!ha_enroll(work->base, r, &enrollStatus) || ha_cancelled(home)
            || !ha_status(home, &readRetries, work->base, NULL, r, &fresh, NULL)
            || !fresh.pending || lstrcmpA(status.hash, fresh.hash) || lstrcmpA(status.version, fresh.version)) {
            if (!ha_cancelled(home) && (home_ordinary_network_status(enrollStatus)
                || home_ordinary_network_status(home->lastHttpStatus))) home->admitNetworkError = TRUE;
            goto done;
        }
        status = fresh;
    }
    /* A newer publication is not covered by the earlier signature, even
       when the following body download cannot complete. */
    if (deviceOnly && r->decision == HA_SIGNED && (!ha_same(&status, r) || status.pending)) {
        r->decision = HA_UNCHECKED;
        r->epoch[0] = 0;
        if (!ha_commit_record(home, work, r, TRUE)) goto done;
    }
    if (!status.pending && (home_agreement_withdrawal_held(home)
        || (deviceOnly && (r->decision == HA_WITHDRAWING || r->decision == HA_WITHDRAWN)))) {
        error = L"本机已停止授权，但尚未确认服务端撤回。请在 Windows 宿主确认撤回后重试。";
        goto done;
    }
    current = r;
    if (!ha_same(&status, r) || !ha_cached_body(r)) {
        /* A published version is immutable; neither altered bytes nor a partial fetch replace the cache. */
        if (ha_same_version_conflict(&status,r)) goto done;
        CopyMemory(stage, r, sizeof(*stage));
        if (!ha_current(home, &readRetries, work->base, auth, stage, &status, &reviewed)) {
            if (!ha_cancelled(home) && home_ordinary_network_status(home->lastHttpStatus)) home->admitNetworkError = TRUE;
            goto done;
        }
        d04Notice = reviewed ? 1 : 0;
        current = stage;
    } else if (cx_d04_provider_matches(work->base) && !lstrcmpA(status.version,CX_D04_VERSION)
        && !lstrcmpA(status.hash,CX_D04_HASH) && cx_ordinary_receipts_local_enabled(home->options->dataDir)) {
        /* The protected historical record contains the body, not live metadata.
           A failed optional D04 refresh never authorizes a status or changes
           the cache/ordinary agreement. */
        CopyMemory(stage,r,sizeof(*stage));
        if (ha_current(home,NULL,work->base,auth,stage,&status,&reviewed)) d04Notice = reviewed ? 1 : 0;
    }
    if (ha_cancelled(home)) goto done;
    /* A separately reviewed D04 decision, made with an actual account,
       keeps its existing scope. A device signature never opts into D04. */
    if (!exists && config->apiKey[0] && home->operation != HOME_AGREEMENT_REVIEW
        && reviewed && cx_d04_provider_matches(work->base) && !lstrcmpA(status.version, CX_D04_VERSION)
        && !lstrcmpA(status.hash, CX_D04_HASH)) {
        deviceOnly = FALSE;
        auth = work->auth;
    }
    current->format = HA_FORMAT;
    lstrcpyA(current->tokenHash, deviceOnly ? ha_device_slot : work->token);
    current->decision = HA_UNCHECKED;
    current->epoch[0] = 0;
    if (deviceOnly && status.epoch[0]) {
        if (status.pending) current->decision = status.epoch[0] == '0' ? HA_UNSIGNED : HA_WITHDRAWN;
        else if (status.epoch[0] != '0') {
            current->decision = HA_SIGNED;
            lstrcpyA(current->epoch, status.epoch);
        }
    }
    if (!ha_commit_record(home, work, current, deviceOnly)) {
        error = L"未能原子保存已校验的宿主协议缓存，普通浏览器会话未启动。"; goto done;
    }
    if (current != r) CopyMemory(r, current, sizeof(*r));
    readyBody = TRUE;
    lstrcpyA(expectedEpoch, status.epoch);
    if (!status.pending && home->operation == HOME_AGREEMENT_REVIEW) {
        (void)CX_HOME_AGREEMENT_READER(home, L"本机已签署当前用户协议", r->body, FALSE, FALSE);
        readerShown = TRUE;
    }
    if (status.pending) {
        WCHAR banner[CX_HOME_ADAPTER_URL_CAP + 100];
        if (!status.epoch[0]) {
            error = L"当前服务端尚不支持安全确认协议；请先更新服务端。";
            goto done;
        }
        if (home->autoAdmit) {
            error = L"需要重新签收用户协议，请主动打开用户协议核对。";
            goto done;
        }
        CopyMemory(&observed, &status, sizeof(observed));
        lstrcpyW(banner, L"请阅读当前用户协议 · 版本 ");
        MultiByteToWideChar(CP_UTF8, 0, r->version, -1, banner + lstrlenW(banner), 49);
        home_append(banner, ARRAYSIZE(banner), L"\r\n来源：");
        home_append(banner, ARRAYSIZE(banner), work->base);
        readerShown = TRUE;
        if (!CX_HOME_AGREEMENT_READER(home, banner, r->body, TRUE, FALSE)) {
            error = home_unsigned;
            readyBody = FALSE;
            goto done;
        }
        if (ha_cancelled(home) || !ha_status(home, &readRetries, work->base, auth, r, &status, NULL)
            || !ha_same(&status, r) || lstrcmpA(status.epoch, observed.epoch)) {
            if (!ha_cancelled(home) && home_ordinary_network_status(home->lastHttpStatus)) home->admitNetworkError = TRUE;
            goto done;
        }
        if (status.pending) {
            /* Never infer a signature from opening or closing the reader.
               An interrupted POST needs an explicit check on the next run. */
            if (deviceOnly) {
                r->decision = HA_UNCHECKED;
                if (!ha_commit_record(home, work, r, TRUE)) goto done;
            }
            if (!ha_submit_decision(work->base, auth, r->proof, r->device, &observed, TRUE, expectedEpoch)) goto done;
            signedHere = TRUE;
        }
    }
    /* Fresh proof immediately before admitting a browser; a receipt or cache alone is insufficient. */
    ok = !ha_cancelled(home) && ha_status(home, &readRetries, work->base, auth, r, &status, NULL)
        && ha_same(&status, r) && !lstrcmpA(status.epoch, expectedEpoch) && !status.pending && !ha_cancelled(home);
    if (!ok && !ha_cancelled(home) && home_ordinary_network_status(home->lastHttpStatus)) home->admitNetworkError = TRUE;
    if (ok && signedHere && deviceOnly) {
        r->decision = HA_SIGNED;
        lstrcpyA(r->epoch, status.epoch);
        if (!ha_commit_record(home, work, r, TRUE)) {
            ok = FALSE;
            error = L"已签署当前用户协议，但未能保存本机签收状态。请检查配置目录的写入权限。";
        }
    }
    if (ok) {
        InterlockedExchange(&home->agreementWithdrawalHold, 0);
        if (explicitAccept) *explicitAccept = signedHere;
    }
done:
    if (ok && owner) {
        owner->deviceOnly = deviceOnly;
        owner->d04Notice = deviceOnly ? 0 : d04Notice;
        home_copy(owner->base, ARRAYSIZE(owner->base), work->base);
        home_copy(owner->key, ARRAYSIZE(owner->key), config->apiKey);
        home_copy(owner->device, ARRAYSIZE(owner->device), candidate);
        home_copy(owner->logicalDevice, ARRAYSIZE(owner->logicalDevice), r->device);
        home_copy(owner->proof, ARRAYSIZE(owner->proof), r->proof);
        lstrcpyA(owner->version, r->version); lstrcpyA(owner->hash, r->hash); lstrcpyA(owner->epoch, status.epoch);
    }
    if (guard) { ReleaseMutex(guard); CloseHandle(guard); }
    if (!ok) {
        home_copy(home->error, ARRAYSIZE(home->error), error);
        /* A failed check may only show a verified copy, never grant access. */
        if (r && work && !readerShown && !ha_cancelled(home) && !home->autoAdmit) {
            if (readyBody || (!lstrcmpA(r->tokenHash, deviceOnly ? ha_device_slot : work->token) && ha_cached_body(r)))
                (void)CX_HOME_AGREEMENT_READER(home, L"已校验的旧正文（只读，不能作为同意）", r->body, FALSE, FALSE);
            else if (home->operation == HOME_AGREEMENT_REVIEW)
                (void)home_public_notice(home);
        }
    }
    if (work) { SecureZeroMemory(work, sizeof(*work)); HeapFree(GetProcessHeap(), 0, work); }
    ha_free_record(stage); ha_free_record(r); return ok;
}
static BOOL home_agreement_admit_for(HOME_STATE *home, const WCHAR *candidate, HA_NATIVE_OWNER *owner) {
    return home_agreement_admit_decision(home,candidate,owner,NULL);
}

/* Viewing and deciding on an agreement is independent of access-token
   validation, quota, browser launch and diagnostic upload. */
static BOOL home_review_agreement(HOME_STATE *home) {
    WCHAR candidate[CX_DEVICE_ID_CAP];
    if (!home->ordinaryLayout || home->examPage || ha_cancelled(home)
        || home->pendingConfig.scriptIdentity[0]) return FALSE;
    if (!ha_local_candidate(home, candidate, ARRAYSIZE(candidate))) {
        home_copy(home->error, ARRAYSIZE(home->error), L"无法确认本机设备标识，暂时无法签署协议或使用搜题等联网功能。");
        (void)home_public_notice(home);
        return FALSE;
    }
    return home_agreement_admit_for(home, candidate, &home->pendingOwner);
}
