/* Win32 URL assembly and application allowlist, no traffic or credentials. */
#include "../adapter-account.c"
static DWORD bad;
static void expect(BOOL yes, const char *msg) {
    DWORD n; HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    WriteFile(h, yes ? "PASS " : "FAIL ", 5, &n, NULL);
    WriteFile(h, msg, lstrlenA(msg), &n, NULL); WriteFile(h,"\n",1,&n,NULL);
    if (!yes) ++bad;
}
void OwnedD04TransportMain(void) {
    const WCHAR *origin = L"https://fixture.invalid:8443";
    const WCHAR *status = CX_D04_STATUS_PREFIX L"12345678-1111-4222-8333-444444444444";
    BOOL pinned = CX_D04_PROVIDER_ORIGIN[0] != 0;
    WCHAR out[512];
    expect(cx_d04_provider_matches(origin) == pinned, "origin selected only by the build pin");
    expect(cx_d04_transport_allowed(origin,L"POST",CX_D04_ADMISSION_PATH,"{}") == pinned, "native admission POST");
    expect(cx_d04_transport_allowed(origin,L"POST",status,"{}") == pinned, "native status for canonical runtime UUID");
    expect(!cx_d04_transport_allowed(L"https://other.invalid:8443",L"POST",status,"{}")
        && !cx_d04_transport_allowed(origin,L"GET",status,"{}")
        && !cx_d04_transport_allowed(origin,L"POST",CX_D04_STATUS_PREFIX L"invalid","{}"), "other origin, verb or identity denied");
    expect(cx_build_url(origin,status,out,ARRAYSIZE(out)) && !lstrcmpW(out,L"https://fixture.invalid:8443/" CX_D04_STATUS_PREFIX
        L"12345678-1111-4222-8333-444444444444"), "relative status path preserves the full pinned origin and port");
    expect(cx_build_url(L"https://fixture.invalid/tenant/api",L"api/agreements/status",out,ARRAYSIZE(out))
        && !lstrcmpW(out,L"https://fixture.invalid/tenant/api/agreements/status"), "legacy path prefix belongs to the path only");
    ExitProcess(bad ? 1 : 0);
}
