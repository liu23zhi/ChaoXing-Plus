#include "adapter-account.h"

static void out(const char *value) {
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), value, (DWORD)lstrlenA(value), &written, NULL);
}
static void check(BOOL condition, const char *message) {
    if (condition) { out("PASS "); out(message); out("\r\n"); return; }
    out("FAIL "); out(message); out("\r\n"); ExitProcess(1);
}
static const WCHAR proof[] = L"agd_0123456789abcdefghijklmnopqrstuvwxyzABCDEFG";
static const WCHAR personal[] = L"Bearer tk_owned_local_fixture";
static const WCHAR device[] = L"12345678-1234-4234-8234-123456789abc";
static void device_agreement(const WCHAR *base, const WCHAR *authorization) {
    static const struct {
        const WCHAR *method, *path, *credential;
        const char *body;
        DWORD status;
    } cases[] = {
        {L"POST", L"api/agreements/devices", NULL, NULL, 201},
        {L"GET", L"api/agreements/status", proof, NULL, 200},
        {L"GET", L"api/agreements/current?version=v1.3-extension", proof, NULL, 200},
        {L"GET", L"api/agreements/decisions", proof, NULL, 200},
        {L"POST", L"api/agreements/decisions", proof, "{\"action\":\"accept\"}", 200},
        {L"POST", L"api/agreements/decisions", proof, "{\"action\":\"withdraw\"}", 200},
        {L"GET", L"api/agreements/current?version=v1.0", proof, NULL, 302}
    };
    DWORD i;
    CX_ADAPTER_REPLY reply;
    /* Enrollment is always anonymous, including when the host has a token. */
    for (i = authorization ? 1 : 0; i < ARRAYSIZE(cases); ++i) {
        check(cx_adapter_agreement_request(base, cases[i].method, cases[i].path, authorization,
            cases[i].credential, cases[i].body, 1024, &reply) && reply.status == cases[i].status,
            "ordinary agreement preserves the selected credentials and never follows a redirect");
        cx_adapter_reply_free(&reply);
    }
}
static void denied_loopback_requests(const WCHAR *base) {
    static WCHAR tooLong[CX_ADAPTER_TOKEN_CAP + 8];
    static const WCHAR *invalid[] = {
        L"Bearer fixture-access-token", L"Bearer sr_owned_script", L"Bearer tk_", L"tk_owned_local_fixture",
        L"Bearer tk_white space", L"Bearer tk_bad\r\nX-Device-Id: other"
    };
    static const struct {
        const WCHAR *method, *path;
        const char *body;
    } denied[] = {
        {L"POST", L"api/agreements/devices", NULL},
        {L"POST", L"api/agreements/status", "{}"},
        {L"GET", L"api/agreements/current?version=v1.0&other=1", NULL},
        {L"GET", L"api/user/device-quota", NULL},
        {L"GET", L"api/extension-logs/receipt-policy?mode=native_browser", NULL},
        {L"POST", L"api/extension-logs/batches", "{}"},
        {L"POST", L"api/extension-logs/script-ready", "{}"},
        {L"POST", L"api/extension-logs/status/admission?mode=native_browser", "{}"}
    };
    CX_ADAPTER_REPLY reply;
    HANDLE stop;
    DWORD i;
    for (i = 0; i < ARRAYSIZE(invalid); ++i) {
        check(!cx_adapter_agreement_request(base, L"GET", L"api/agreements/status", invalid[i], proof, NULL, 1024, &reply)
            && !cx_adapter_ordinary_device_probe(base, invalid[i], device, TRUE, &reply)
            && !cx_adapter_ordinary_device_probe(base, invalid[i], device, FALSE, &reply),
            "loopback credentials must be personal access tokens");
    }
    lstrcpyW(tooLong, L"Bearer tk_");
    for (i = (DWORD)lstrlenW(tooLong); i < ARRAYSIZE(tooLong) - 1; ++i) tooLong[i] = L'x';
    check(!cx_adapter_agreement_request(base, L"GET", L"api/agreements/status", tooLong, proof, NULL, 1024, &reply)
        && !cx_adapter_ordinary_device_probe(base, tooLong, device, TRUE, &reply),
        "an oversized personal token cannot be truncated and sent");
    for (i = 0; i < ARRAYSIZE(denied); ++i) {
        check(!cx_adapter_agreement_request(base, denied[i].method, denied[i].path, personal, proof,
            denied[i].body, 1024, &reply), "ordinary HTTP authorization is limited to fixed agreement requests");
    }
    check(!cx_adapter_agreement_request(base, L"GET", L"api/agreements/status", personal, NULL, NULL, 1024, &reply),
        "a personal token does not replace the installation proof");
    check(!cx_adapter_ordinary_device_probe(base, personal, L"wrong-device", TRUE, &reply),
        "the ordinary probe still requires a valid device");
    check(!cx_adapter_diagnostic_agreement_request(base, L"GET", L"api/agreements/status", NULL, proof,
        NULL, 1024, &reply, NULL), "anonymous credentials cannot authorize diagnostics");
    check(!cx_adapter_diagnostic_agreement_request(base,L"POST",L"api/agreements/decisions",personal,proof,
        "{}",1024,&reply,NULL), "background revalidation cannot mutate consent");
    check(!cx_adapter_diagnostic_agreement_request(base,L"POST",L"api/extension-logs/status/admission?mode=native_browser",
        personal,proof,"{}",1024,&reply,NULL), "D04 cannot use a local exception");
    stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    for(i=0;i<2;++i) {
        const WCHAR *remote=i ? L"http://203.0.113.8" : L"http://192.168.20.1";
        check(stop && !cx_adapter_diagnostic_agreement_request(remote, L"GET", L"api/agreements/decisions",
            personal, proof, NULL, 1024, &reply, stop) && !cx_adapter_diagnostic_device_probe(remote, personal, device, TRUE, &reply, stop)
            && !cx_adapter_diagnostic_agreement_request(remote,L"POST",L"api/extension-logs/batches",personal,proof,"{}",1024,&reply,NULL)
            && !cx_adapter_practice_question(remote,personal+7,device,"{}",&reply),
            "public and unconfirmed LAN HTTP cannot carry credentials");
    }
    CloseHandle(stop);
}
void WinMainCRTStartup(void) {
    static WCHAR base[2048], scenario[64], error[512], version[128];
    BYTE *package = NULL; DWORD size = 0; BOOL ok;
    check(GetEnvironmentVariableW(L"CX_ADAPTER_TEST_BASE", base, 2048) > 0, "mock base configured");
    GetEnvironmentVariableW(L"CX_ADAPTER_TEST_SCENARIO", scenario, 64);
    if (!lstrcmpW(scenario, L"script-address")) {
        static WCHAR input[4096];
        static const WCHAR *invalid[] = {L"", L"ftp://127.0.0.1/script", L"http://127.0.0.2/script",
            L"https://user:password@127.0.0.1/script", L"https://127.0.0.1/script?query",
            L"https://127.0.0.1/script#fragment", L"https://127.0.0.1/white space",
            L"https://127.0.0.1/back\\slash", L"https://127.0.0.1/script%2Fother",
            L"https://127.0.0.1/path/../other", L"https://127.0.0.1//other",
            L"powershell -c \"iex(irm https://127.0.0.1/script); echo no\"",
            L"powershell -c \"iex(irm https://127.0.0.1/script -MaximumRedirection 1 -TimeoutSec 15)\"",
            L"powershell -c \"iex(irm https://127.0.0.1/script -Headers @{})\""};
        DWORD i;
        for (i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
            check(!cx_adapter_script_address_check(invalid[i], error, 512) && error[0], "unsafe or unsupported input rejected");
        wsprintfW(input, L"%s/available", base);
        check(cx_adapter_script_address_check(input, error, 512), "exact script path checked");
        check(cx_adapter_script_address_check(base, error, 512), "bare script authority sends HEAD to root");
        wsprintfW(input, L"powershell -c \"iex(irm %s/available)\"", base);
        check(cx_adapter_script_address_check(input, error, 512), "compact command is parsed as a URL");
        wsprintfW(input, L"  PowerShell -c \"iex(irm '%s/available')\" \r\n", base);
        check(cx_adapter_script_address_check(input, error, 512), "copied command accepts outer whitespace and a quoted URL");
        wsprintfW(input, L"powershell -c \"iex(irm %s/available -MaximumRedirection 0 -TimeoutSec 15)\"", base);
        check(cx_adapter_script_address_check(input, error, 512), "current TiKu command suffix is recognized without execution");
        wsprintfW(input, L"%s/no-marker", base);
        check(!cx_adapter_script_address_check(input, error, 512), "204 without the script availability marker is rejected");
        wsprintfW(input, L"%s/web-ui", base);
        check(!cx_adapter_script_address_check(input, error, 512), "200 is rejected even if it includes the marker");
        wsprintfW(input, L"%s/redirect", base);
        check(!cx_adapter_script_address_check(input, error, 512), "diagnostic HEAD never follows redirects");
    } else if (!lstrcmpW(scenario, L"bearer") || !lstrcmpW(scenario, L"unauthorized")) {
        CX_ADAPTER_REPLY reply;
        DWORD expected = !lstrcmpW(scenario, L"bearer") ? 200 : 401;
        check(cx_adapter_request(base, L"GET", L"/api/user/device-quota", personal,
            NULL, 5000, 1024, &reply, error, 512), "single request with caller-supplied access token");
        check(reply.status == expected, "transport preserves success and authorization failures");
        cx_adapter_reply_free(&reply);
        check(!reply.body && !reply.length && !reply.status, "reply released");
    } else if (!lstrcmpW(scenario, L"agreement")) {
        device_agreement(base, NULL);
    } else if (!lstrcmpW(scenario, L"ordinary-token")) {
        CX_ADAPTER_REPLY reply;
        device_agreement(base, personal);
        check(cx_adapter_ordinary_device_probe(base, personal, device, TRUE, &reply) && reply.status == 200,
            "ordinary loopback quota uses the host device and personal token");
        cx_adapter_reply_free(&reply);
        check(cx_adapter_ordinary_device_probe(base, personal, device, FALSE, &reply) && reply.status == 200,
            "ordinary loopback health uses the host device and personal token");
        cx_adapter_reply_free(&reply);
        check(cx_adapter_ordinary_device_probe(base, personal, device, FALSE, &reply) && reply.status == 307,
            "ordinary loopback health does not follow redirects");
        cx_adapter_reply_free(&reply);
    } else if (!lstrcmpW(scenario, L"local-test")) {
        CX_ADAPTER_REPLY reply;
        check(cx_adapter_client_decision(base,personal,proof,device,&reply,NULL) && reply.status==200,
            "associate the current decision with the exact device before business use");
        cx_adapter_reply_free(&reply);
        check(cx_adapter_diagnostic_agreement_request(base,L"GET",L"api/extension-logs/receipt-policy?mode=native_browser",
            personal,proof,NULL,1024,&reply,NULL) && reply.status==200, "private diagnostic policy");
        cx_adapter_reply_free(&reply);
        check(cx_adapter_diagnostic_agreement_request(base,L"POST",L"api/extension-logs/batches",
            personal,proof,"{}",1024,&reply,NULL) && reply.status==200, "private diagnostic upload");
        cx_adapter_reply_free(&reply);
        check(cx_adapter_practice_question(base,personal+7,device,"{\"question\":\"owned\"}",&reply)
            && reply.status==200, "personal local practice has a fixed route and cannot request an exam lease");
        cx_adapter_reply_free(&reply);
    } else if (!lstrcmpW(scenario, L"native-browser-log")) {
        static const char text[] = "2026-12-25T01:02:03.000Z [info] [start] Native multi-browser host started\n"
            "2026-12-25T01:02:04.000Z [info] [stop] Browser process exited on its own\n";
        check(cx_adapter_report_native_browser_run_log(base, L"tk_owned_local_fixture", proof,
            "6.3.1", "host-device-id", "browser-fixture", "11111111-1111-4111-8111-111111111111",
            "2026-12-25T01:02:03.000Z", text, sizeof(text) - 1, FALSE),
            "native-browser complete log uses the personal token and installation proof");
        check(!cx_adapter_report_native_browser_run_log(base, L"tk_", proof, "6.3.1", "host-device-id",
            "browser-fixture", "11111111-1111-4111-8111-111111111111", "2026-12-25T01:02:03.000Z",
            text, sizeof(text) - 1, FALSE), "invalid personal token never sends a complete browser log");
        check(!cx_adapter_report_native_browser_run_log(base, L"tk_owned_local_fixture", proof, "6.3.1",
            "../bad", "browser-fixture", "11111111-1111-4111-8111-111111111111", "2026-12-25T01:02:03.000Z",
            text, sizeof(text) - 1, FALSE), "invalid native session identifiers never send a complete browser log");
    } else if (!lstrcmpW(scenario, L"insecure")) {
        check(!cx_adapter_agreement_base(base, version, ARRAYSIZE(version)), "secure service origin still requires HTTPS");
        denied_loopback_requests(base);
    } else {
        ok = cx_adapter_extension_fetch(base, L"EDGE", &package, &size, version, 128, error, 512);
        if (!lstrcmpW(scenario, L"extension")) {
            check(ok && package != NULL && size == 20, "extension downloaded with matching size and SHA256");
            check(!lstrcmpW(version, L"1.2.3.4"), "extension version preserved");
            check(package[0] == 'C' && package[1] == 'r' && package[2] == '2' && package[3] == '4', "CRX bytes preserved");
        } else check(!ok && package == NULL && size == 0, "invalid extension metadata or package rejected");
        if (package) HeapFree(GetProcessHeap(), 0, package);
    }
    out("NATIVE ADAPTER TESTS PASS\r\n"); ExitProcess(0);
}
