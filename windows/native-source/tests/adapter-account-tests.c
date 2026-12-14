#include "adapter-account.h"

static void out(const char *value) {
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), value, (DWORD)lstrlenA(value), &written, NULL);
}
static void check(BOOL condition, const char *message) {
    if (condition) { out("PASS "); out(message); out("\r\n"); return; }
    out("FAIL "); out(message); out("\r\n"); ExitProcess(1);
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
        check(cx_adapter_request(base, L"GET", L"/api/user/device-quota", L"Bearer fixture-access-token",
            NULL, 5000, 1024, &reply, error, 512), "single request with caller-supplied access token");
        check(reply.status == expected, "transport preserves success and authorization failures");
        cx_adapter_reply_free(&reply);
        check(!reply.body && !reply.length && !reply.status, "reply released");
    } else if (!lstrcmpW(scenario, L"insecure")) {
        CX_ADAPTER_REPLY reply;
        check(!cx_adapter_agreement_request(base, L"POST", L"api/agreements/devices", NULL, NULL,
            NULL, 1024, &reply), "ordinary agreement requires HTTPS");
        check(!cx_adapter_diagnostic_agreement_request(base, L"GET", L"api/extension-logs/receipt-policy?mode=native_browser",
            L"Bearer fixture-access-token", L"agd_0123456789abcdefghijklmnopqrstuvwxyzABCDEFG",
            NULL, 1024, &reply, NULL), "ordinary diagnostics require HTTPS");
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
