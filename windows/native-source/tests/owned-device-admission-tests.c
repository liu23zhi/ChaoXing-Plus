/* Windows x86, real configuration files, only an owned substitute for HTTP. */
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "../adapter-account.h"
#include "../device-quota.h"
#include "../json.h"

#ifndef _M_IX86
#error The native host contract must exercise the x86 ABI.
#endif

#ifdef CX_DEVICE_HOST_D04
#define NO_D04_OPS NULL,
#else
#define NO_D04_OPS
#endif

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "native admission assertion failed (line %d): %s\n", __LINE__, #x); return 1; \
} } while (0)

static const WCHAR fixturePath[] = L"owned-device-config.json";
static const WCHAR seedPath[] = L"owned-device-config.json.device-agreement-id";
static const WCHAR resource[] = L"https://fixture.invalid";
static const WCHAR *expectedResource = resource;
static const WCHAR *expectedAuthorization = L"Bearer fixture-key-only";
static const WCHAR fixtureKey[] = L"fixture-key-only";
static const WCHAR oldID[] = L"exe:owned-confirmed";
static const char oldFile[] = "{\"version\":9,\"opaque\":[{\"keep\":true}],\"settings\":{"
    "\"unknown.interleaved\":{\"v\":[1,2]},\"common.settings.device-id\":\"exe:owned-confirmed\","
    "\"unknown.scalar\":17,\"common.settings.keep\":\"value\",\"common.work-results.results\":[3]},\"localOnly\":false,\"settings\\u00ad\":7}";
static const char neverAdmitted[] = "{\"settings\":{\"unknown.interleaved\":{\"v\":[1,2]},"
    "\"unknown.scalar\":17,\"common.settings.keep\":\"value\",\"common.work-results.results\":[3]},"
    "\"version\":9,\"opaque\":[{\"keep\":true}],\"localOnly\":false,\"settings\\u00ad\":7}";

enum SCENARIO { ACCEPT, CONFLICT_ONCE, CONFLICT_ALWAYS, CONFLICT_MALFORMED, GENERIC409, FORBIDDEN,
    ACCOUNT_DENIED, BLACKLISTED, USER_BLOCKED, SLOT_LIMIT, POLICY_FORBIDDEN,
    PERSONAL_LIMIT, LEVEL_LIMIT, UNKNOWN_LIMIT, ZERO_LIMIT, MIXED_LIMIT, DUPLICATE_LIMIT, MISSING_USAGE, BELOW_LIMIT, CONFLICT_THEN_LIMIT,
    DUPLICATE_REASON, WRONG_REASON_CODE, UNAUTHORIZED, BAD_GATEWAY, WRONG_ID, WRONG_STATUS, ABSENT, CORRUPT, ESCAPED_NUL,
    FALSE_ADMITTED, STRING_ADMITTED, DUPLICATE_ID, EXTRA_RECEIPT_FIELD, CONFLICT_THEN_LOST, MALFORMED_UTF8, LOST_AFTER_ACCEPT, BLOCK_PROMOTION, REENTER };

static enum SCENARIO scenario;
static unsigned requests, committed;
static WCHAR devices[8][CX_DEVICE_ID_CAP], instances[8][CX_DEVICE_INSTANCE_CAP], remoteDevice[CX_DEVICE_ID_CAP];
static HANDLE writeBarrier = INVALID_HANDLE_VALUE;
static char fileBeforePromotion[8192], response[512];
static BOOL reentered;

/* Synthetic authority client for the native contract, not a page state or a
   production consent result. A subject-scoped result cannot be reused after
   rotation, even if the current candidate was explicitly admitted for check. */
static enum { CONSENT_EACH_FIXTURE_CANDIDATE, CONSENT_NONE, CONSENT_OLD_SUBJECT } consentMode;
static unsigned consentChecks;
static WCHAR checkedCandidate[CX_DEVICE_ID_CAP];

#ifdef CX_DEVICE_HOST_CONSENT_REQUIRED
static BOOL ownedConsent(const WCHAR *candidate, void *ctx) {
    (void)ctx;
    ++consentChecks;
    lstrcpynW(checkedCandidate, candidate, ARRAYSIZE(checkedCandidate));
    return consentMode == CONSENT_EACH_FIXTURE_CANDIDATE ||
        (consentMode == CONSENT_OLD_SUBJECT && !lstrcmpW(candidate, oldID));
}
#endif

static BOOL writeFixture(const char *json) {
    DWORD written = 0, len = (DWORD)strlen(json);
    HANDLE file = CreateFileW(fixturePath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    BOOL ok = file != INVALID_HANDLE_VALUE && WriteFile(file, json, len, &written, NULL) && written == len;
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    return ok;
}
static BOOL readFixture(char *out, DWORD cap) {
    DWORD read = 0;
    HANDLE file = CreateFileW(fixturePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    BOOL ok = file != INVALID_HANDLE_VALUE && ReadFile(file, out, cap - 1, &read, NULL) && read < cap - 1;
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    out[ok ? read : 0] = 0;
    return ok;
}

static BOOL admitResult(const WCHAR *url, const WCHAR *key, BOOL diskless, BOOL script, WCHAR *out, WCHAR *err, DWORD errCap) {
#if defined(CX_DEVICE_HOST_CONSENT_REQUIRED)
    return cx_device_host_admit(fixturePath, url, key, script ? CX_DEVICE_HOST_SCRIPT : CX_DEVICE_HOST_ORDINARY,
        diskless, 4000, ownedConsent, NULL,
NO_D04_OPS out, CX_DEVICE_ID_CAP, err, errCap);
#elif defined(CX_DEVICE_ADMISSION_PENDING_KEY)
    /* Real pre-gate core so the regression can demonstrate a behavioral red. */
    return cx_device_host_admit(fixturePath, url, key, script ? CX_DEVICE_HOST_SCRIPT : CX_DEVICE_HOST_ORDINARY,
        diskless, 4000, out, CX_DEVICE_ID_CAP, err, errCap);
#else
    /* Exact baseline had no explicit admission; compare its real native identity
       entry, not a simulation of the desired state machine. */
    (void)url; (void)key; (void)script;
    return cx_device_id_ensure(fixturePath, diskless, out, CX_DEVICE_ID_CAP, err, errCap);
#endif
}

static BOOL admit(const WCHAR *url, const WCHAR *key, BOOL diskless, BOOL script, WCHAR *out) {
    WCHAR err[128];
    return admitResult(url, key, diskless, script, out, err, ARRAYSIZE(err));
}

static BOOL agreementMatches(const WCHAR *expected) {
    WCHAR id[CX_DEVICE_ID_CAP] = L"unchanged";
    unsigned before = requests;
    BOOL ok = cx_device_host_agreement_id(fixturePath, id, ARRAYSIZE(id));
    return requests == before && (expected ? ok && !lstrcmpW(expected, id) : !ok && !lstrcmpW(id, L"unchanged"));
}

static int field(const char *json, JT *tokens, int object, const char *key) {
    return jkey(json, tokens, object, key);
}
static BOOL checkConfig(const WCHAR *id, BOOL pending) {
    char json[8192];
    JT t[256]; int settings, key, value;
    WCHAR stored[CX_DEVICE_ID_CAP];
    if (!readFixture(json, sizeof(json)) || jparse(json, (int)strlen(json), t, ARRAYSIZE(t)) < 1) return FALSE;
    settings = field(json, t, 0, "settings");
    key = field(json, t, settings, CX_DEVICE_ID_KEY);
    if (id ? (key < 0 || !jwstr(json, t, key, stored, ARRAYSIZE(stored)) || lstrcmpW(id, stored)) : key >= 0) return FALSE;
    if (field(json, t, settings, "nativeDeviceAdmissionPending") >= 0 || strstr(json, "fixture-key-only")) return FALSE;
    value = field(json, t, 0, "nativeDeviceAdmissionPending");
    if (pending ? (value < 0 || t[value].type != '{') : (value >= 0 && !jeq(json, t, value, "null"))) return FALSE;
    return jeq(json, t, field(json, t, 0, "version"), "9")
        && jeq(json, t, field(json, t, 0, "opaque"), "[{\"keep\":true}]")
        && jeq(json, t, field(json, t, 0, "localOnly"), "false")
        && jeq(json, t, field(json, t, 0, "settings\xc2\xad"), "7")
        && jeq(json, t, field(json, t, settings, "unknown.interleaved"), "{\"v\":[1,2]}")
        && jeq(json, t, field(json, t, settings, "unknown.scalar"), "17")
        && jeq(json, t, field(json, t, settings, "common.settings.keep"), "value")
        && jeq(json, t, field(json, t, settings, "common.work-results.results"), "[3]");
}

static void replyWith(CX_ADAPTER_REPLY *reply, DWORD status, const char *body) {
    reply->status = status; reply->body = (char *)body; reply->length = body ? (DWORD)strlen(body) : 0;
}
BOOL cx_adapter_request(const WCHAR *base, const WCHAR *method, const WCHAR *path,
    const WCHAR *auth, const char *json, DWORD timeout, DWORD limit,
    CX_ADAPTER_REPLY *reply, WCHAR *error, DWORD errorCap) {
    unsigned index = requests++;
    JT t[16]; char id[CX_DEVICE_ID_CAP]; int d, i;
    (void)error; (void)errorCap;
    /* For an unexpected destination, observe only the attempted call; do not
       inspect the supplied authorization or model any binding. */
    if (lstrcmpW(base, expectedResource)) return FALSE;
    if (index >= ARRAYSIZE(devices) || lstrcmpW(method, L"POST")
        || lstrcmpW(path, L"/api/user/device-admission") || lstrcmpW(auth, expectedAuthorization)
        || !timeout || limit > 4096 || !reply || !json ||
        jparse(json, lstrlenA(json), t, ARRAYSIZE(t)) < 1 || t[0].type != '{' || t[0].count != 4)
        return FALSE;
    d = jkey(json, t, 0, "deviceId"); i = jkey(json, t, 0, "clientInstance");
    if (!jstr(json, t, d, id, sizeof(id)) || !id[0] ||
        !jwstr(json, t, d, devices[index], ARRAYSIZE(devices[index])) ||
        !jwstr(json, t, i, instances[index], ARRAYSIZE(instances[index])) || !instances[index][0]) return FALSE;
    if (scenario == CONFLICT_ALWAYS || ((scenario == CONFLICT_ONCE || scenario == CONFLICT_THEN_LOST ||
        scenario == CONFLICT_THEN_LIMIT) && index == 0)) {
        replyWith(reply, 409, "{\"code\":\"DEVICE_ID_CONFLICT\",\"message\":\"owned\"}"); return TRUE;
    }
    if (scenario == CONFLICT_MALFORMED) {
        replyWith(reply, 409, "{\"code\":\"DEVICE_ID_CONFLICT\",\"code\":\"BAD\"}"); return TRUE;
    }
    if (scenario == GENERIC409) { replyWith(reply, 409, "{\"code\":\"OTHER\"}"); return TRUE; }
    if (scenario == FORBIDDEN) { replyWith(reply, 403, "{\"code\":\"DEVICE_LIMIT_EXCEEDED\"}"); return TRUE; }
    if (scenario == ACCOUNT_DENIED) { replyWith(reply, 403, "{\"code\":\"DEVICE_ID_CONFLICT\"}"); return TRUE; }
    if (scenario == BLACKLISTED) {
        replyWith(reply, 403, "{\"code\":\"DEVICE_LIMIT_EXCEEDED\",\"reason\":\"device-blacklisted\",\"message\":\"not UI text\",\"limit\":0,\"used\":-1}"); return TRUE;
    }
    if (scenario == USER_BLOCKED) { replyWith(reply, 403, "{\"code\":\"DEVICE_LIMIT_EXCEEDED\",\"reason\":\"user-blocked\"}"); return TRUE; }
    if (scenario == SLOT_LIMIT || scenario == CONFLICT_THEN_LIMIT) {
        replyWith(reply, 403, "{\"code\":\"DEVICE_LIMIT_EXCEEDED\",\"reason\":\"limit-exceeded\",\"limit\":2,\"used\":2}"); return TRUE;
    }
    if (scenario == PERSONAL_LIMIT) {
        replyWith(reply, 403, "{\"code\":\"DEVICE_LIMIT_EXCEEDED\",\"reason\":\"limit-exceeded\",\"limit\":1,\"used\":1,\"limitSource\":\"user_override\",\"message\":\"not UI text\"}"); return TRUE;
    }
    if (scenario == LEVEL_LIMIT) {
        replyWith(reply, 403, "{\"code\":\"DEVICE_LIMIT_EXCEEDED\",\"reason\":\"limit-exceeded\",\"limit\":3,\"used\":4294967298,\"limitSource\":\"level\"}"); return TRUE;
    }
    if (scenario == UNKNOWN_LIMIT) {
        replyWith(reply, 403, "{\"code\":\"DEVICE_LIMIT_EXCEEDED\",\"reason\":\"limit-exceeded\",\"limit\":2,\"used\":2,\"limitSource\":\"do not echo\"}"); return TRUE;
    }
    if (scenario == ZERO_LIMIT) {
        replyWith(reply, 403, "{\"code\":\"DEVICE_LIMIT_EXCEEDED\",\"reason\":\"limit-exceeded\",\"limit\":0,\"used\":2}"); return TRUE;
    }
    if (scenario == MIXED_LIMIT) {
        replyWith(reply, 403, "{\"code\":\"DEVICE_LIMIT_EXCEEDED\",\"reason\":\"limit-exceeded\",\"limit\":1,\"used\":2,\"limitSource\":\"unlimited\"}"); return TRUE;
    }
    if (scenario == DUPLICATE_LIMIT) {
        replyWith(reply, 403, "{\"code\":\"DEVICE_LIMIT_EXCEEDED\",\"reason\":\"limit-exceeded\",\"limit\":1,\"limit\":2,\"used\":2}"); return TRUE;
    }
    if (scenario == MISSING_USAGE) {
        replyWith(reply, 403, "{\"code\":\"DEVICE_LIMIT_EXCEEDED\",\"reason\":\"limit-exceeded\",\"limit\":1}"); return TRUE;
    }
    if (scenario == BELOW_LIMIT) {
        replyWith(reply, 403, "{\"code\":\"DEVICE_LIMIT_EXCEEDED\",\"reason\":\"limit-exceeded\",\"limit\":2,\"used\":1}"); return TRUE;
    }
    if (scenario == POLICY_FORBIDDEN) { replyWith(reply, 403, "{\"code\":\"DEVICE_LIMIT_EXCEEDED\",\"reason\":\"forbidden\"}"); return TRUE; }
    if (scenario == DUPLICATE_REASON) {
        replyWith(reply, 403, "{\"code\":\"DEVICE_LIMIT_EXCEEDED\",\"reason\":\"limit-exceeded\",\"reason\":\"device-blacklisted\"}"); return TRUE;
    }
    if (scenario == WRONG_REASON_CODE) { replyWith(reply, 403, "{\"code\":\"OTHER\",\"reason\":\"device-blacklisted\"}"); return TRUE; }
    if (scenario == UNAUTHORIZED) { replyWith(reply, 401, NULL); return TRUE; }
    if (scenario == BAD_GATEWAY) { replyWith(reply, 503, NULL); return TRUE; }
    if (scenario == ABSENT) { replyWith(reply, 200, NULL); return TRUE; }
    if (scenario == CORRUPT) { replyWith(reply, 200, "{\"admitted\":true"); return TRUE; }
    if (scenario == WRONG_ID) { replyWith(reply, 200, "{\"admitted\":true,\"deviceId\":\"wrong\"}"); return TRUE; }
    if (scenario == ESCAPED_NUL) {
        sprintf_s(response, sizeof(response), "{\"admitted\":true,\"deviceId\":\"%s\\u0000extra\"}", id);
        replyWith(reply, 200, response); return TRUE;
    }
    if (scenario == DUPLICATE_ID) {
        sprintf_s(response, sizeof(response), "{\"admitted\":true,\"deviceId\":\"%s\",\"deviceId\":\"wrong\"}", id);
        replyWith(reply, 200, response); return TRUE;
    }
    if (scenario == EXTRA_RECEIPT_FIELD) {
        sprintf_s(response,sizeof(response),"{\"admitted\":true,\"deviceId\":\"%s\",\"unknown\":true}",id);
        replyWith(reply,200,response); return TRUE;
    }
    if (scenario == MALFORMED_UTF8) {
        replyWith(reply, 200, "{\"admitted\":true,\"deviceId\":\"\xff\"}"); return TRUE;
    }
    if (scenario == FALSE_ADMITTED || scenario == STRING_ADMITTED) {
        sprintf_s(response, sizeof(response), "{\"admitted\":%s,\"deviceId\":\"%s\"}",
            scenario == FALSE_ADMITTED ? "false" : "\"true\"", id);
        replyWith(reply, 200, response); return TRUE;
    }
    if (scenario == REENTER && index == 0) {
        WCHAR out[CX_DEVICE_ID_CAP];
        if (!agreementMatches(NULL)) return FALSE; /* the same lock cannot be reentered */
        reentered = admit(resource, fixtureKey, FALSE, FALSE, out);
    }
    if (lstrcmpW(remoteDevice, devices[index])) { ++committed; lstrcpyW(remoteDevice, devices[index]); }
    if (scenario == LOST_AFTER_ACCEPT || scenario == CONFLICT_THEN_LOST) return FALSE;
    if (scenario == BLOCK_PROMOTION) {
        if (!readFixture(fileBeforePromotion, sizeof(fileBeforePromotion))) return FALSE;
        writeBarrier = CreateFileW(fixturePath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (writeBarrier == INVALID_HANDLE_VALUE) return FALSE;
    }
    sprintf_s(response, sizeof(response), "{\"admitted\":true,\"deviceId\":\"%s\"}", id);
    replyWith(reply, scenario == WRONG_STATUS ? 201 : 200, response); return TRUE;
}
void cx_adapter_reply_free(CX_ADAPTER_REPLY *reply) { ZeroMemory(reply, sizeof(*reply)); }

static void phase(enum SCENARIO next) {
    requests = committed = 0; remoteDevice[0] = 0; scenario = next; reentered = FALSE;
}

typedef struct LOOKUP_RESULT {
    HANDLE start;
    BOOL ok;
    WCHAR id[CX_DEVICE_ID_CAP];
} LOOKUP_RESULT;

static DWORD WINAPI lookupThread(void *context) {
    LOOKUP_RESULT *result = (LOOKUP_RESULT *)context;
    lstrcpyW(result->id, L"unchanged");
    if (WaitForSingleObject(result->start, 5000) != WAIT_OBJECT_0) return 1;
    result->ok = cx_device_host_agreement_id(fixturePath, result->id, ARRAYSIZE(result->id));
    return 0;
}

static int firstLaunchDirectory(void) {
    WCHAR path[1024], id[CX_DEVICE_ID_CAP], out[CX_DEVICE_ID_CAP], error[128];
    phase(ACCEPT);
    CHECK(CreateDirectoryW(L"owned-empty-host", NULL) && SetCurrentDirectoryW(L"owned-empty-host"));
    CHECK(cx_device_config_path(L"fresh-profile", FALSE, path, ARRAYSIZE(path)));
    CHECK(!cx_device_host_admit(path, resource, fixtureKey, CX_DEVICE_HOST_ORDINARY, TRUE,
        4000, ownedConsent, NULL, NO_D04_OPS out, ARRAYSIZE(out), error, ARRAYSIZE(error)));
    CHECK(GetFileAttributesW(L"windows") == INVALID_FILE_ATTRIBUTES && GetFileAttributesW(L"fresh-profile") == INVALID_FILE_ATTRIBUTES);
    CHECK(cx_device_host_agreement_id(path, id, ARRAYSIZE(id)));
    CHECK(cx_device_host_agreement_id(L".\\fresh-profile\\device\\identity.json", out, ARRAYSIZE(out)) && !lstrcmpW(id, out));
    CHECK(!requests && GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES);
    CHECK(DeleteFileW(L"fresh-profile\\device\\identity.json.device-agreement-id"));
    CHECK(RemoveDirectoryW(L"fresh-profile\\device") && RemoveDirectoryW(L"fresh-profile"));
    CHECK(SetCurrentDirectoryW(L"..") && RemoveDirectoryW(L"owned-empty-host"));
    puts("fresh host: private identity before config exists, no directories in diskless mode");
    return 0;
}

#include "owned-device-storage-tests.inc"

static int agreementCandidates(void) {
    HANDLE start = CreateEventW(NULL, TRUE, FALSE, NULL), threads[6], file;
    LOOKUP_RESULT results[ARRAYSIZE(threads)] = {0};
    WCHAR id[CX_DEVICE_ID_CAP], out[CX_DEVICE_ID_CAP] = L"unchanged";
    char after[8192]; DWORD i, written, successes = 0;
    phase(ACCEPT);
    CHECK(start && writeFixture(neverAdmitted));
    CHECK(!cx_device_host_agreement_id(L"owned-device-config.json\\child.json", out, ARRAYSIZE(out)));
    CHECK(!cx_device_host_agreement_id(fixturePath, out, 1) && !cx_device_host_agreement_id(L"", out, ARRAYSIZE(out)));
    CHECK(!admit(resource, fixtureKey, TRUE, FALSE, out) && !admit(resource, fixtureKey, FALSE, TRUE, out));
    CHECK(GetFileAttributesW(seedPath) == INVALID_FILE_ATTRIBUTES && !lstrcmpW(out, L"unchanged"));
    for (i = 0; i < ARRAYSIZE(threads); ++i) {
        results[i].start = start;
        threads[i] = CreateThread(NULL, 0, lookupThread, &results[i], 0, NULL);
        CHECK(threads[i]);
    }
    CHECK(SetEvent(start) && WaitForMultipleObjects(ARRAYSIZE(threads), threads, TRUE, 10000) == WAIT_OBJECT_0);
    CHECK(CloseHandle(start) && cx_device_host_agreement_id(fixturePath, id, ARRAYSIZE(id)));
    CHECK(lstrlenW(id) == 36 && id[14] == L'4' && agreementMatches(id));
    for (i = 0; i < ARRAYSIZE(threads); ++i) {
        CHECK(CloseHandle(threads[i]));
        if (results[i].ok) ++successes;
        CHECK(!lstrcmpW(results[i].id, results[i].ok ? id : L"unchanged"));
    }
    CHECK(successes && !requests && readFixture(after, sizeof(after)) && !strcmp(after, neverAdmitted));
    CHECK(!cx_device_host_confirmed(fixturePath, resource, fixtureKey, out, ARRAYSIZE(out)));
    /* Failure to create pending must not lose the reviewed identity. */
    file = CreateFileW(fixturePath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(file != INVALID_HANDLE_VALUE && !admit(resource, fixtureKey, FALSE, FALSE, out));
    CHECK(CloseHandle(file) && !requests && !lstrcmpW(checkedCandidate, id) && agreementMatches(id));
    CHECK(!lstrcmpW(out, L"unchanged") && readFixture(after, sizeof(after)) && !strcmp(after, neverAdmitted));
    CHECK(admit(resource, fixtureKey, FALSE, FALSE, out) && !lstrcmpW(out, id) && !lstrcmpW(devices[0], id));
    CHECK(GetFileAttributesW(seedPath) == INVALID_FILE_ATTRIBUTES && checkConfig(id, FALSE) && agreementMatches(id));

    phase(ACCEPT);
    CHECK(writeFixture(neverAdmitted));
    file = CreateFileW(seedPath, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(file != INVALID_HANDLE_VALUE && WriteFile(file, "truncated", 9, &written, NULL) && CloseHandle(file));
    CHECK(agreementMatches(NULL) && !admit(resource, fixtureKey, FALSE, FALSE, out) && !requests);
    CHECK(readFixture(after, sizeof(after)) && !strcmp(after, neverAdmitted));
    CHECK(writeFixture(oldFile) && agreementMatches(oldID)); /* existing business identity outranks the seed */
    CHECK(DeleteFileW(seedPath));
    CHECK(writeFixture("{\"nativeDeviceAdmissionPending\":{\"scope\":\"bad\",\"deviceId\":\"test\","
        "\"clientInstance\":\"instance\",\"retried\":false}}") && agreementMatches(NULL));
    CHECK(writeFixture("{\"nativeDeviceAdmissionConfirmed\":{\"scope\":\"bad\",\"deviceId\":\"test\"},"
        "\"settings\":{\"common.settings.device-id\":\"test\"}}") && agreementMatches(NULL));
    CHECK(GetFileAttributesW(seedPath) == INVALID_FILE_ATTRIBUTES && !requests && DeleteFileW(fixturePath));
    puts("agreement ID: one concurrent candidate, no public ID or receipt, failed local writes never replace it");
    return 0;
}

static int denialMessages(void) {
    static const struct { enum SCENARIO scenario; unsigned posts; const WCHAR *message; } cases[] = {
        {CONFLICT_ALWAYS, 2, L"设备标识冲突；更换一次后仍未通过登记。"},
        {BLACKLISTED, 1, L"此宿主设备已被限制使用，请联系管理员。"},
        {USER_BLOCKED, 1, L"此宿主设备已被当前账号拉黑。"},
        {PERSONAL_LIMIT, 1, L"设备名额已满，已用 1 / 1（个人自设）。\r\n请到「我的设备」调整上限或解绑。"},
        {LEVEL_LIMIT, 1, L"设备名额已满，已用 4294967298 / 3（等级上限）。\r\n请到「我的设备」解绑闲置设备。"},
        {UNKNOWN_LIMIT, 1, L"设备名额已满，已用 2 / 2。\r\n请到「我的设备」调整上限或解绑。"},
        {ZERO_LIMIT, 1, L"无法确认设备名额，请到「我的设备」核对后重试。"},
        {MIXED_LIMIT, 1, L"无法确认设备名额，请到「我的设备」核对后重试。"},
        {DUPLICATE_LIMIT, 1, L"无法确认设备名额，请到「我的设备」核对后重试。"},
        {MISSING_USAGE, 1, L"无法确认设备名额，请到「我的设备」核对后重试。"},
        {BELOW_LIMIT, 1, L"无法确认设备名额，请到「我的设备」核对后重试。"},
        {SLOT_LIMIT, 1, L"设备名额已满，已用 2 / 2。\r\n请到「我的设备」调整上限或解绑。"},
        {POLICY_FORBIDDEN, 1, L"当前账号等级不允许登记设备，请联系管理员。"},
        {CONFLICT_THEN_LIMIT, 2, L"设备名额已满，已用 2 / 2。\r\n请到「我的设备」调整上限或解绑。"},
        {FORBIDDEN, 1, L"普通设备登记未取得有效回执"},
        {DUPLICATE_REASON, 1, L"普通设备登记未取得有效回执"},
        {WRONG_REASON_CODE, 1, L"普通设备登记未取得有效回执"},
        {ACCOUNT_DENIED, 1, L"普通设备登记未取得有效回执"},
    };
    WCHAR out[CX_DEVICE_ID_CAP], error[128];
    unsigned i;
    for (i = 0; i < ARRAYSIZE(cases); ++i) {
        phase(cases[i].scenario); CHECK(writeFixture(oldFile));
        lstrcpyW(out, L"untouched");
        CHECK(!admitResult(resource, fixtureKey, FALSE, FALSE, out, error, ARRAYSIZE(error)));
        CHECK(requests == cases[i].posts && committed == 0 && !lstrcmpW(out, L"untouched") && checkConfig(oldID, TRUE));
        CHECK(!lstrcmpW(error, cases[i].message));
    }
    CHECK(DeleteFileW(fixturePath));
    printf("admission denial messages: %u exact outcomes; no denied ID promoted or extra retry\n", (unsigned)ARRAYSIZE(cases));
    return 0;
}

static int consentGate(void) {
    WCHAR out[CX_DEVICE_ID_CAP];
    char before[8192], after[8192];
    BOOL ok;

    phase(ACCEPT);
    consentMode = CONSENT_NONE;
    consentChecks = 0;
    CHECK(writeFixture(neverAdmitted) && readFixture(before, sizeof(before)));
    lstrcpyW(out, L"unchanged");
    ok = admit(resource, fixtureKey, FALSE, FALSE, out);
    CHECK(readFixture(after, sizeof(after)));
    printf("unconfirmed: admitted=%d posts=%u config_unchanged=%d\n",
        (int)ok, requests, !strcmp(before, after));
    CHECK(!ok && requests == 0 && consentChecks == 1 && !lstrcmpW(out, L"unchanged") &&
        !strcmp(before, after) && !strstr(after, CX_DEVICE_ID_KEY) &&
        !strstr(after, "nativeDeviceAdmissionPending"));
    /* Token first: dismissing the consent prompt must leave the same local
       subject visible to a later agreement review without a credential. */
    CHECK(agreementMatches(checkedCandidate) && DeleteFileW(seedPath));

#ifdef CX_DEVICE_HOST_CONSENT_REQUIRED
    {
        WCHAR error[256];
        CHECK(!cx_device_host_admit(fixturePath, resource, fixtureKey, CX_DEVICE_HOST_ORDINARY, FALSE, 4000,
            NULL, NULL,
NO_D04_OPS out, CX_DEVICE_ID_CAP, error, ARRAYSIZE(error)));
        CHECK(requests == 0 && !lstrcmpW(out, L"unchanged") &&
            readFixture(after, sizeof(after)) && !strcmp(before, after));
    }
#endif

    phase(ACCEPT);
    consentMode = CONSENT_OLD_SUBJECT;
    consentChecks = 0;
    CHECK(writeFixture(oldFile));
    CHECK(admit(resource, fixtureKey, FALSE, FALSE, out));
    CHECK(requests == 1 && committed == 1 && consentChecks == 1 && !lstrcmpW(out, oldID) &&
        !lstrcmpW(checkedCandidate, devices[0]) && checkConfig(out, FALSE));
    printf("confirmed same subject: admitted=1 posts=%u exact_id_persisted=1\n", requests);

    phase(CONFLICT_ONCE);
    consentChecks = 0;
    CHECK(writeFixture(oldFile));
    lstrcpyW(out, L"unchanged");
    CHECK(!admit(resource, fixtureKey, FALSE, FALSE, out));
    CHECK(requests == 1 && committed == 0 && consentChecks == 2 && !lstrcmpW(devices[0], oldID) &&
        lstrcmpW(checkedCandidate, devices[0]) && !lstrcmpW(out, L"unchanged") && checkConfig(oldID, TRUE));
    CHECK(readFixture(after, sizeof(after)) && strstr(after, "\"deviceId\":\"exe:owned-confirmed\"") != NULL);
    CHECK(agreementMatches(oldID)); /* an unreviewed replacement cannot become pending */
    printf("conflict without current consent for replacement: admitted=0 posts=%u candidate_not_promoted=1\n", requests);
    /* A persisted pending identity is not permission after a restart or
       after loss of current agreement; leave an exact retry state intact. */
    memcpy(before, after, strlen(after) + 1);
    phase(ACCEPT);
    consentMode = CONSENT_NONE;
    consentChecks = 0;
    CHECK(!admit(resource, fixtureKey, FALSE, FALSE, out));
    CHECK(requests == 0 && consentChecks == 1 && !lstrcmpW(out, L"unchanged") &&
        readFixture(after, sizeof(after)) && !strcmp(before, after));
    puts("pending without current consent: admitted=0 posts=0 config_unchanged=1");
    CHECK(DeleteFileW(fixturePath));
    return 0;
}

static BOOL d04Admit(WCHAR *);
static unsigned d04Posts;
static int splitProcess(BOOL reopen, BOOL d04) {
    const WCHAR *stateFile = L"owned-modeled-remote.bin";
    const WCHAR *other = L"owned-profile\\nested\\second-config.json";
    WCHAR cold[CX_DEVICE_ID_CAP] = {0}, error[128];
    WCHAR out[CX_DEVICE_ID_CAP], previous[CX_DEVICE_ID_CAP], priorInstance[CX_DEVICE_INSTANCE_CAP];
    HANDLE file;
    DWORD got;
    if (!reopen) {
        phase(LOST_AFTER_ACCEPT);
        CHECK(writeFixture(neverAdmitted)); lstrcpyW(out, L"unchanged");
        CHECK(!(d04 ? d04Admit(out) : admit(resource, fixtureKey, FALSE, FALSE, out)));
        CHECK(d04Posts == (d04 ? 1u : 0u));
        CHECK(requests == 1 && committed == 1 && checkConfig(NULL, TRUE) && !lstrcmpW(out, L"unchanged"));
        CHECK(agreementMatches(devices[0]));
        CHECK(cx_device_host_agreement_id(other, cold, ARRAYSIZE(cold)) && lstrcmpW(cold, devices[0]));
        CHECK(GetFileAttributesW(other) == INVALID_FILE_ATTRIBUTES && requests == 1);
        file = CreateFileW(stateFile, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
        CHECK(file != INVALID_HANDLE_VALUE);
        CHECK(WriteFile(file, devices[0], sizeof(previous), &got, NULL) && got == sizeof(previous));
        CHECK(WriteFile(file, instances[0], sizeof(priorInstance), &got, NULL) && got == sizeof(priorInstance));
        CHECK(WriteFile(file, cold, sizeof(cold), &got, NULL) && got == sizeof(cold));
        CHECK(CloseHandle(file));
        puts("first native process: one modeled commit, publication unchanged, pending durable");
        return 0;
    }
    file = CreateFileW(stateFile, GENERIC_READ, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(file != INVALID_HANDLE_VALUE);
    CHECK(ReadFile(file, previous, sizeof(previous), &got, NULL) && got == sizeof(previous));
    CHECK(ReadFile(file, priorInstance, sizeof(priorInstance), &got, NULL) && got == sizeof(priorInstance));
    CHECK(ReadFile(file, cold, sizeof(cold), &got, NULL) && got == sizeof(cold));
    CHECK(CloseHandle(file));
    phase(ACCEPT); committed = 1; lstrcpyW(remoteDevice, previous);
    CHECK(agreementMatches(previous) && !requests);
    CHECK(d04 ? d04Admit(out) : admit(resource, fixtureKey, FALSE, FALSE, out));
    CHECK(d04Posts == (d04 ? 1u : 0u));
    CHECK(requests == 1 && committed == 1 && !lstrcmpW(previous, devices[0]) &&
        !lstrcmpW(priorInstance, instances[0]) && !lstrcmpW(previous, out) && checkConfig(out, FALSE));
    {
        WCHAR confirmed[CX_DEVICE_ID_CAP];
        unsigned totalPosts = requests;
        CHECK(cx_device_host_confirmed(fixturePath, resource, fixtureKey, confirmed, ARRAYSIZE(confirmed))
            && !lstrcmpW(confirmed, out) && requests == totalPosts);
        CHECK(agreementMatches(confirmed));
        CHECK(!cx_device_host_confirmed(fixturePath, resource, L"another-owned-key", confirmed, ARRAYSIZE(confirmed))
            && !cx_device_host_confirmed(fixturePath, L"https://other.invalid", fixtureKey, confirmed, ARRAYSIZE(confirmed))
            && requests == totalPosts);
        puts("confirmed marker is private to the exact source/key and can be read without a POST");
    }
    CHECK(DeleteFileW(stateFile) && DeleteFileW(fixturePath));
    puts("second native process: same id and instance; modeled binding still one");
    phase(ACCEPT);
    CHECK(cx_device_host_agreement_id(other, out, ARRAYSIZE(out)) && !lstrcmpW(out, cold));
    CHECK(!requests && !committed && GetFileAttributesW(other) == INVALID_FILE_ATTRIBUTES);
    expectedAuthorization = L"Bearer tk_owned-after-local-review";
    CHECK(cx_device_host_admit(other, resource, L"tk_owned-after-local-review", CX_DEVICE_HOST_ORDINARY,
        FALSE, 4000, ownedConsent, NULL, NO_D04_OPS out, ARRAYSIZE(out), error, ARRAYSIZE(error)));
    CHECK(requests == 1 && committed == 1 && !lstrcmpW(checkedCandidate, cold) && !lstrcmpW(devices[0], cold) &&
        !lstrcmpW(out, cold) && DeleteFileW(other));
    CHECK(GetFileAttributesW(L"owned-profile\\nested\\second-config.json.device-agreement-id") == INVALID_FILE_ATTRIBUTES);
    CHECK(RemoveDirectoryW(L"owned-profile\\nested") && RemoveDirectoryW(L"owned-profile"));
    puts("second config: token-free review survived a restart and supplied the first authenticated candidate");
    return 0;
}

static int transportPolicy(void) {
    static const WCHAR *const rejected[] = {
        L"http://fixture.invalid", L"http://localhost", L"http://127.0.0.2",
        L"http://127.0.0.1.fixture.invalid", L"http://127.1", L"http://2130706433",
        L"http://127.000.000.001", L"http://[::ffff:127.0.0.1]",
        L"http://127.0.0.1@fixture.invalid", L"http://fixture.invalid@127.0.0.1",
        L"http://127.0.0.1:0", L"http://127.0.0.1:65536", L"http://127.0.0.1:+80",
        L"http://127.0.0.1:0080", L"http://127.0.0.1:80:90", L"http://127.0.0.1:",
        L"http://127.0.0.1/../api", L"http://127.0.0.1//api",
        L"http://127.0.0.1/%2e%2e/api", L"http://127.0.0.1\\fixture.invalid",
        L"http://127.0.0.1/api?origin=x",
        L"https://user:pass@fixture.invalid/api", L"https://fixture.invalid#fragment",
        L"https:///fixture.invalid", L"https://foo..invalid", L"https://[:::1]",
        L"https://fixture.invalid/..", L"https://fixture.invalid/api%2Fextra",
        L"https://fixture.invalid:443/./api", L"ftp://127.0.0.1", L"fixture.invalid"
    };
    static const WCHAR *const allowed[] = {
        L"https://fixture.invalid", L"HTTPS://fixture.invalid:443/adapter-service/",
        L"https://fixture.invalid/service/api", L"https://[2001:db8::1]:8443/api",
        L"http://127.0.0.1:8123/api", L"http://127.0.0.1/",
        L"http://[::1]:8123/adapter-service/", L"http://[::1]", L"http://127.0.0.1/owned/api"
    };
    char before[8192], after[8192];
    WCHAR out[CX_DEVICE_ID_CAP];
    unsigned i;
    for (i = 0; i < ARRAYSIZE(rejected); ++i) {
        phase(ACCEPT);
        CHECK(writeFixture(oldFile) && readFixture(before, sizeof(before)));
        lstrcpyW(out, oldID);
        CHECK(!admit(rejected[i], fixtureKey, FALSE, FALSE, out));
        CHECK(requests == 0 && !lstrcmpW(out, oldID) && readFixture(after, sizeof(after)) && !strcmp(before, after));
        CHECK(GetFileAttributesW(L"owned-device-config.json.device-admission.lock") == INVALID_FILE_ATTRIBUTES);
    }
    for (i = 0; i < ARRAYSIZE(allowed); ++i) {
        phase(ACCEPT); expectedResource = allowed[i];
        CHECK(writeFixture(neverAdmitted));
        CHECK(admit(allowed[i], fixtureKey, FALSE, FALSE, out));
        CHECK(requests == 1 && committed == 1 && !lstrcmpW(out, devices[0]) && checkConfig(out, FALSE));
    }
    expectedResource = resource;
    printf("admission address policy: rejected_no_side_effects=%u allowed_owned_receipt=%u\n",
        (unsigned)ARRAYSIZE(rejected), (unsigned)ARRAYSIZE(allowed));
    return 0;
}

/* Real admission state and config serialization; both transports are owned
   counters. Never infer the D04 route from a pending/legacy business ID. */
#ifdef CX_DEVICE_HOST_D04
static const WCHAR *testEpoch = L"1";
static WCHAR subjectChar = L'a';
static BOOL statusEnabled = TRUE;
static CX_D04_ROUTE testSelect(const WCHAR *id, const WCHAR *instance, void *ctx, CX_DEVICE_D04_PIN *pin) {
    (void)ctx;
    if (!statusEnabled) return CX_D04_NONE;
    if (!instance || !instance[0] || lstrcmpW(id,checkedCandidate)) return CX_D04_DENY;
    for (int i = 0; i < 64; ++i) pin->subject[i] = subjectChar;
    pin->subject[64] = 0;
    lstrcpyW(pin->epoch,testEpoch);
    return CX_D04_REQUIRED;
}
static BOOL testPost(const WCHAR *id, const WCHAR *instance, const CX_DEVICE_D04_PIN *pin, const char *json,
    void *ctx, CX_ADAPTER_REPLY *reply) {
    (void)ctx;
    ++d04Posts;
    if (!instance || !instance[0] || lstrcmpW(id,checkedCandidate) || lstrcmpW(pin->epoch,testEpoch)) return FALSE;
    return cx_adapter_request(resource,L"POST",L"/api/user/device-admission",L"Bearer fixture-key-only",
        json,4000,4096,reply,NULL,0);
}
static const CX_DEVICE_D04_OPS ownedOps = {testSelect,testPost};
#endif
static BOOL d04Admit(WCHAR *out) {
#ifdef CX_DEVICE_HOST_D04
    WCHAR error[128];
    return cx_device_host_admit(fixturePath,resource,fixtureKey,CX_DEVICE_HOST_ORDINARY,FALSE,
        4000,ownedConsent,NULL,&ownedOps,out,CX_DEVICE_ID_CAP,error,ARRAYSIZE(error));
#else
    return admit(resource,fixtureKey,FALSE,FALSE,out);
#endif
}
static int d04Admission(void) {
    WCHAR out[CX_DEVICE_ID_CAP], chosen[CX_DEVICE_ID_CAP], instance[CX_DEVICE_INSTANCE_CAP];
    char disk[8192];
    phase(LOST_AFTER_ACCEPT); d04Posts = 0;
    CHECK(writeFixture(neverAdmitted));
    CHECK(cx_device_host_agreement_id(fixturePath, chosen, ARRAYSIZE(chosen)) && !requests &&
        readFixture(disk, sizeof(disk)) && !strcmp(disk, neverAdmitted));
    CHECK(!d04Admit(out));
    CHECK(!lstrcmpW(chosen, devices[0]) && agreementMatches(chosen));
    printf("fresh lost receipt: d04=%u legacy=%u committed=%u\n",d04Posts,requests-d04Posts,committed);
    CHECK(d04Posts == 1 && requests == 1 && committed == 1 && checkConfig(NULL, TRUE));
#ifdef CX_DEVICE_HOST_D04
    lstrcpyW(chosen,devices[0]); lstrcpyW(instance,instances[0]);
    statusEnabled = FALSE;
    CHECK(!d04Admit(out) && requests == 1);
    statusEnabled = TRUE; testEpoch = L"2";
    CHECK(!d04Admit(out) && requests == 1);
    testEpoch = L"1"; subjectChar = L'b';
    CHECK(!d04Admit(out) && requests == 1);
    subjectChar = L'a'; scenario = ACCEPT;
    CHECK(d04Admit(out) && requests == 2 && d04Posts == 2 && committed == 1
        && !lstrcmpW(out,chosen) && !lstrcmpW(instance,instances[1]));
    CHECK(readFixture(disk,sizeof(disk)) && !strstr(disk,"fixture-key-only") && !strstr(disk,"agd_"));
    CHECK(cx_device_host_d04_restore(fixturePath,resource,fixtureKey,out,&ownedOps,NULL,FALSE,FALSE) && requests == 2);
    subjectChar = L'b';
    CHECK(!cx_device_host_d04_restore(fixturePath,resource,fixtureKey,out,&ownedOps,NULL,TRUE,TRUE) && requests == 2);
    subjectChar = L'a'; testEpoch = L"3";
    CHECK(!cx_device_host_d04_restore(fixturePath,resource,fixtureKey,out,&ownedOps,NULL,FALSE,FALSE) && requests == 2);
    scenario = GENERIC409;
    CHECK(!cx_device_host_d04_restore(fixturePath,resource,fixtureKey,out,&ownedOps,NULL,TRUE,TRUE) && requests == 3);
    /* No additional explicit consent: the original matched intent is durable.
       A read-only startup may see it but cannot dispatch it. */
    scenario = ACCEPT;
    CHECK(!cx_device_host_d04_restore(fixturePath,resource,fixtureKey,out,&ownedOps,NULL,FALSE,FALSE) && requests == 3);
    CHECK(cx_device_host_d04_restore(fixturePath,resource,fixtureKey,out,&ownedOps,NULL,FALSE,TRUE) && requests == 4
        && d04Posts == 4 && committed == 1 && !lstrcmpW(instance,instances[3]));
    CHECK(cx_device_host_d04_restore(fixturePath,resource,fixtureKey,out,&ownedOps,NULL,FALSE,FALSE) && requests == 4);
    phase(ACCEPT); d04Posts = 0; testEpoch = L"1";
    CHECK(writeFixture(oldFile) && d04Admit(out) && requests == 1 && !d04Posts);
    CHECK(!cx_device_host_d04_restore(fixturePath,resource,fixtureKey,out,&ownedOps,NULL,TRUE,TRUE) && requests == 1);
    phase(CONFLICT_ONCE); d04Posts = 0;
    CHECK(writeFixture(neverAdmitted) && d04Admit(out) && requests == 2 && d04Posts == 2 && committed == 1
        && lstrcmpW(devices[0],devices[1]) && !lstrcmpW(checkedCandidate,out));
    phase(CONFLICT_ALWAYS); d04Posts = 0;
    CHECK(writeFixture(neverAdmitted) && !d04Admit(out) && d04Posts == 2 && requests == 2 && !committed);
    CHECK(agreementMatches(NULL));
    scenario = ACCEPT;
    CHECK(!d04Admit(out) && !d04Admit(out) && d04Posts == 2 && requests == 2 && !committed);
    phase(CONFLICT_THEN_LOST); d04Posts = 0;
    CHECK(writeFixture(neverAdmitted) && !d04Admit(out) && d04Posts == 2 && requests == 2 && committed == 1);
    CHECK(agreementMatches(devices[1]) && lstrcmpW(devices[0], devices[1]));
    CHECK(!d04Admit(out) && d04Posts == 3 && requests == 3 && committed == 1);
    scenario = ACCEPT;
    CHECK(d04Admit(out) && d04Posts == 4 && requests == 4 && committed == 1
        && !lstrcmpW(devices[1],devices[2]) && !lstrcmpW(devices[2],devices[3]) &&
        !lstrcmpW(instances[1],instances[2]) && !lstrcmpW(instances[2],instances[3]));
    puts("D04: two explicit conflicts stop future launches; uncertain replacement reuses one id/instance");
    phase(EXTRA_RECEIPT_FIELD); d04Posts = 0;
    CHECK(writeFixture(neverAdmitted) && !d04Admit(out) && requests == 1 && d04Posts == 1 && checkConfig(NULL, TRUE));
    /* A shared-ID change after a lost response is not the staged subject. */
    CHECK(readFixture(disk,sizeof(disk)));
    {
        char changed[8300]; char *settings = strstr(disk,"\"settings\":{");
        CHECK(settings);
        settings += strlen("\"settings\":{"); *settings = 0;
        sprintf_s(changed,sizeof(changed),"%s\"common.settings.device-id\":\"existing\",%s%s",disk,"\"",settings+1);
        CHECK(writeFixture(changed));
    }
    scenario = ACCEPT;
    CHECK(!d04Admit(out) && requests == 1 && d04Posts == 1);
    puts("D04: extra success fields and interleaved shared-ID changes are not admission");
    puts("D04: lost receipt reused exact route/id/instance; opt-out, wrong proof and epoch sent nothing");
    puts("D04: matched fresh consent renewed one bound slot; old device never adopted; scoped conflict checked replacement");
#endif
    CHECK(DeleteFileW(fixturePath));
    return 0;
}

int main(int argc, char **argv) {
    WCHAR out[CX_DEVICE_ID_CAP], chosen[CX_DEVICE_ID_CAP], instance[CX_DEVICE_INSTANCE_CAP];
    char before[8192], after[8192];
    unsigned i;
    const enum SCENARIO refused[] = {CONFLICT_MALFORMED, GENERIC409, FORBIDDEN, ACCOUNT_DENIED, UNAUTHORIZED,
        BAD_GATEWAY, WRONG_ID, WRONG_STATUS, ABSENT, CORRUPT, ESCAPED_NUL, FALSE_ADMITTED, STRING_ADMITTED,
        DUPLICATE_ID, MALFORMED_UTF8};

    if (argc == 2 && !strcmp(argv[1], "--consent-gate")) return consentGate();
    if (argc == 2 && !strcmp(argv[1], "--denial-messages")) return denialMessages();
    if (argc == 2 && !strcmp(argv[1], "--stage-exit")) return splitProcess(FALSE,FALSE);
    if (argc == 2 && !strcmp(argv[1], "--reopen")) return splitProcess(TRUE,FALSE);
    if (argc == 2 && !strcmp(argv[1],"--d04-stage-exit")) return splitProcess(FALSE,TRUE);
    if (argc == 2 && !strcmp(argv[1],"--d04-reopen")) return splitProcess(TRUE,TRUE);
    if (argc == 2 && !strcmp(argv[1],"--d04-stage-stop")) {
        phase(CONFLICT_ALWAYS); d04Posts = 0;
        CHECK(writeFixture(neverAdmitted) && !d04Admit(out) && d04Posts == 2 && requests == 2 && !committed);
        puts("staged two explicit D04 conflicts; no committed slot");
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1],"--d04-reopen-stop")) {
        phase(ACCEPT); d04Posts = 0;
        CHECK(!d04Admit(out) && !requests && !committed && !d04Posts);
        puts("new process: stopped D04 marker; zero legacy or D04 requests");
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--d04")) return d04Admission();
    CHECK(argc == 1);
    CHECK(firstLaunchDirectory() == 0);
    CHECK(deviceStorageLayout() == 0);
    CHECK(agreementCandidates() == 0);
    CHECK(d04Admission() == 0);
    CHECK(transportPolicy() == 0);
    CHECK(denialMessages() == 0);
    CHECK(writeFixture(neverAdmitted));
    phase(ACCEPT);
    CHECK(admit(resource, fixtureKey, FALSE, FALSE, out));
    printf("positive transport_requests=%u admitted=%d\n", requests, (int)(requests == 1));
    CHECK(requests == 1 && committed == 1 && !lstrcmpW(out, devices[0]) && checkConfig(out, FALSE));

    phase(CONFLICT_ONCE);
    CHECK(writeFixture(oldFile));
    CHECK(admit(resource, fixtureKey, FALSE, FALSE, out));
    CHECK(requests == 2 && committed == 1 && !lstrcmpW(devices[0], oldID) &&
        lstrcmpW(devices[0], devices[1]) && lstrcmpW(instances[0], instances[1]) &&
        !lstrcmpW(out, devices[1]) && checkConfig(out, FALSE));
    puts("conflict: exactly one distinct attempt; only confirmed final id persisted");

    phase(CONFLICT_ALWAYS);
    CHECK(writeFixture(oldFile)); lstrcpyW(out, oldID);
    CHECK(!admit(resource, fixtureKey, FALSE, FALSE, out));
    CHECK(requests == 2 && committed == 0 && !lstrcmpW(out, oldID) && checkConfig(oldID, TRUE));
    CHECK(agreementMatches(devices[1]) && lstrcmpW(devices[1], oldID));
    lstrcpyW(chosen, devices[1]); lstrcpyW(instance, instances[1]);
    CHECK(!admit(resource, fixtureKey, FALSE, FALSE, out));
    CHECK(requests == 3 && !lstrcmpW(chosen, devices[2]) && !lstrcmpW(instance, instances[2]) && checkConfig(oldID, TRUE));

    for (i = 0; i < ARRAYSIZE(refused); ++i) {
        phase(refused[i]); CHECK(writeFixture(oldFile)); lstrcpyW(out, oldID);
        CHECK(!admit(resource, fixtureKey, FALSE, FALSE, out));
        CHECK(requests == 1 && !lstrcmpW(out, oldID) && checkConfig(oldID, TRUE));
    }
    printf("fail-closed variants=%u\n", (unsigned)ARRAYSIZE(refused));

    phase(LOST_AFTER_ACCEPT);
    CHECK(writeFixture(neverAdmitted)); lstrcpyW(out, L"preexisting-publication");
    CHECK(!admit(resource, fixtureKey, FALSE, FALSE, out));
    CHECK(requests == 1 && committed == 1 && checkConfig(NULL, TRUE) && !lstrcmpW(out, L"preexisting-publication"));
    CHECK(!admit(L"https://different.invalid", fixtureKey, FALSE, FALSE, out));
    CHECK(!admit(resource, L"other-key", FALSE, FALSE, out));
    CHECK(requests == 1 && checkConfig(NULL, TRUE));
    scenario = ACCEPT;
    CHECK(admit(resource, fixtureKey, FALSE, FALSE, out));
    CHECK(requests == 2 && committed == 1 && !lstrcmpW(devices[0], devices[1]) &&
        !lstrcmpW(instances[0], instances[1]) && !lstrcmpW(out, devices[0]) && checkConfig(out, FALSE));
    puts("lost acknowledgement: persisted pending retry reused id and instance; one modeled binding");

    phase(BLOCK_PROMOTION);
    CHECK(writeFixture(oldFile)); lstrcpyW(out, oldID);
    CHECK(!admit(resource, fixtureKey, FALSE, FALSE, out));
    CHECK(writeBarrier != INVALID_HANDLE_VALUE && CloseHandle(writeBarrier));
    writeBarrier = INVALID_HANDLE_VALUE;
    CHECK(requests == 1 && committed == 1 && !lstrcmpW(out, oldID) &&
        readFixture(after, sizeof(after)) && !strcmp(after, fileBeforePromotion) && checkConfig(oldID, TRUE));
    scenario = ACCEPT;
    CHECK(admit(resource, fixtureKey, FALSE, FALSE, out));
    CHECK(requests == 2 && committed == 1 && !lstrcmpW(devices[0], devices[1]) && checkConfig(out, FALSE));
    puts("blocked atomic promotion: prior bytes and publication retained, same pending state reused");

    phase(ACCEPT);
    CHECK(writeFixture(oldFile)); CHECK(readFixture(before, sizeof(before))); lstrcpyW(out, oldID);
    CHECK(!admit(resource, fixtureKey, TRUE, FALSE, out));
    CHECK(!admit(resource, fixtureKey, FALSE, TRUE, out));
    CHECK(!admit(resource, L"", FALSE, FALSE, out));
    CHECK(!admit(resource, L"key\r\nInjected", FALSE, FALSE, out));
    CHECK(requests == 0 && !lstrcmpW(out, oldID) && readFixture(after, sizeof(after)) && !strcmp(before, after));
    CHECK(GetFileAttributesW(L"owned-device-config.json.device-admission.lock") == INVALID_FILE_ATTRIBUTES);
    writeBarrier = CreateFileW(fixturePath, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    CHECK(writeBarrier != INVALID_HANDLE_VALUE);
    CHECK(!admit(resource, fixtureKey, FALSE, FALSE, out));
    CHECK(CloseHandle(writeBarrier)); writeBarrier = INVALID_HANDLE_VALUE;
    CHECK(requests == 0 && !lstrcmpW(out, oldID) && readFixture(after, sizeof(after)) && !strcmp(before, after));
    CHECK(writeFixture("{\"settings\":{\"common.settings.device-id\":\"first\",\"common.settings.device-id\":\"second\"}}"));
    CHECK(readFixture(before, sizeof(before)));
    CHECK(!admit(resource, fixtureKey, FALSE, FALSE, out));
    CHECK(requests == 0 && readFixture(after, sizeof(after)) && !strcmp(before, after));
    puts("no-disk, script, invalid credential, ambiguous file: no transport or writes");

    phase(REENTER);
    CHECK(writeFixture(oldFile));
    CHECK(admit(resource, fixtureKey, FALSE, FALSE, out));
    CHECK(requests == 1 && !reentered && checkConfig(out, FALSE));
    CHECK(DeleteFileW(fixturePath));
    puts("concurrent entry against the same config did not create another binding");
    return 0;
}
