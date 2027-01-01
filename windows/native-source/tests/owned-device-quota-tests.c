/* Isolated contract for one native host; no browser, user config or network. */
#include <stdio.h>
#include <wchar.h>
#include "../adapter-account.h"
#include "../device-quota.h"
#include "../json.h"

#if !defined(_M_IX86)
#error This fixture must exercise the Windows x86 host ABI.
#endif

static const WCHAR device[] = L"fixture-device";
static int reports, counts[12];
static BOOL responseReceived = TRUE;
static DWORD responseStatus = 204;
static const char *responseBody;

/* Observe the report produced by device-quota.c, not a second implementation
   of its slot rule. Do not link the HTTP adapter into this fixture. */
BOOL cx_adapter_request(const WCHAR *base, const WCHAR *method, const WCHAR *path,
    const WCHAR *auth, const char *json, DWORD timeout, DWORD limit,
    CX_ADAPTER_REPLY *reply, WCHAR *error, DWORD errorCap) {
    JT t[8];
    WCHAR reportedDevice[CX_DEVICE_ID_CAP];
    int id, count;
    (void)timeout; (void)limit; (void)error; (void)errorCap;
    if (reports >= ARRAYSIZE(counts) || lstrcmpW(base, L"https://fixture.invalid") ||
        lstrcmpW(method, L"POST") || lstrcmpW(path, L"/api/user/device-sessions") ||
        lstrcmpW(auth, L"Bearer fixture-only") || !json || !reply)
        return FALSE;
    if (jparse(json, lstrlenA(json), t, ARRAYSIZE(t)) < 1 ||
        t[0].type != '{' || t[0].count != 4) return FALSE;
    id = jkey(json, t, 0, "deviceId");
    count = jkey(json, t, 0, "count");
    if (id < 0 || !jwstr(json, t, id, reportedDevice, ARRAYSIZE(reportedDevice)) ||
        lstrcmpW(reportedDevice, device) || count < 0 || t[count].type != 'p')
        return FALSE;
    counts[reports++] = jint(json, t, count, -1);
    if (!responseReceived) return FALSE;
    reply->status = responseStatus;
    reply->body = (char *)responseBody;
    reply->length = responseBody ? lstrlenA(responseBody) : 0;
    return TRUE;
}
void cx_adapter_reply_free(CX_ADAPTER_REPLY *reply) { (void)reply; }

#define CHECK(x) do { if (!(x)) { \
    fprintf(stderr, "device quota assertion failed at line %d: %s\n", __LINE__, #x); return 1; \
} } while (0)

int main(void) {
    const int sessions[] = {3, 0};
    const WCHAR *expected[] = {
        L"当前客户端占用：3 个",
        L"当前客户端占用：1 个"
    };
    const struct {
        const char *name;
        BOOL received;
        DWORD status;
        const char *body;
        BOOL acknowledged;
    } replies[] = {
        {"empty HTTP 204", TRUE, 204, NULL, TRUE},
        {"HTTP 200 with unrelated body", TRUE, 200, "<html>unrelated fixture</html>", FALSE},
        {"empty HTTP 202", TRUE, 202, NULL, FALSE},
        {"HTTP 204 with unexpected body", TRUE, 204, "unexpected fixture body", FALSE},
        {"HTTP 403", TRUE, 403, NULL, FALSE},
        {"network failure", FALSE, 0, NULL, FALSE},
    };
    CX_DEVICE_QUOTA quota = {0};
    WCHAR status[256];
    int i, failures = 0;
    quota.known = TRUE;
    for (i = 0; i < 2; ++i) {
        CHECK(cx_device_sessions_report(L"https://fixture.invalid", L"fixture-only",
            device, sessions[i], 1000, NULL, 0));
        CHECK(reports == i + 1 && counts[i] == sessions[i]);
        CHECK(cx_device_status_text(&quota, sessions[i], status, ARRAYSIZE(status)));
        CHECK(wcsstr(status, expected[i]) != NULL);
    }
    puts("same native device: reported sessions 3 -> 0; displayed occupied slots 3 -> 1");
    for (i = 0; i < ARRAYSIZE(replies); ++i) {
        BOOL acknowledged, matches;
        WCHAR error[128];
        responseReceived = replies[i].received;
        responseStatus = replies[i].status;
        responseBody = replies[i].body;
        acknowledged = cx_device_sessions_report(L"https://fixture.invalid", L"fixture-only",
            device, 0, 1000, error, ARRAYSIZE(error));
        CHECK(reports == i + 3 && counts[i + 2] == 0);
        matches = acknowledged == replies[i].acknowledged && (acknowledged ? !error[0] : !!error[0]);
        printf("%s %s: acknowledged=%d expected=%d error=%d\n", matches ? "PASS" : "FAIL",
            replies[i].name, (int)acknowledged, (int)replies[i].acknowledged, !!error[0]);
        if (!matches) ++failures;
    }
    {
        static const char normal[] = "{\"limit\":30,\"used\":15,\"available\":15}";
        static const char large[] = "{\"limit\":0,\"used\":4294967298}";
        static const char invalid[] = "{\"limit\":25,\"used\":9223372036854775808}";
        int record = reports;
        responseStatus = 204; responseReceived = TRUE; responseBody = NULL;
        CHECK(cx_device_sessions_report(L"https://fixture.invalid", L"fixture-only", device, 11, 1000, NULL, 0));
        CHECK(cx_device_sessions_report(L"https://fixture.invalid", L"fixture-only", device, 2147483647, 1000, NULL, 0));
        CHECK(counts[record] == 11 && counts[record + 1] == 2147483647);
        CHECK(cx_device_quota_parse(normal, sizeof(normal)-1, &quota));
        CHECK(cx_device_status_text(&quota, 11, status, ARRAYSIZE(status)) && wcsstr(status, L"设备已用：15 / 30"));
        CHECK(cx_device_quota_parse(large, sizeof(large)-1, &quota));
        CHECK(cx_device_status_text(&quota, 0, status, ARRAYSIZE(status)) && wcsstr(status, L"4294967298 / 不限"));
        CHECK(!cx_device_quota_parse(invalid, sizeof(invalid)-1, &quota) && !quota.known);
        puts("PASS report more than eight sessions, preserve large totals and reject out-of-range counters");
    }
    return failures ? 1 : 0;
}
