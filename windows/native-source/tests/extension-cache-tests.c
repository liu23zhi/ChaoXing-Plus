#include "../adapter-account.h"
#include "../browser-extension.h"

static void out(const char *value) {
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), value, (DWORD)lstrlenA(value), &written, NULL);
}
static void check(BOOL condition, const char *message) {
    if (condition) { out("PASS "); out(message); out("\r\n"); return; }
    out("FAIL "); out(message); out("\r\n"); ExitProcess(1);
}
static const WCHAR expectedId[] = L"lcmeenlnjihhjcjoakekikoaldigonac";
static BOOL rejectPackage;
static BOOL verify(const BYTE *bytes,DWORD size,const WCHAR *id,WCHAR *error,DWORD cap) {
    (void)error;(void)cap;
    return !rejectPackage && bytes && size==20 && !lstrcmpW(id,expectedId);
}
static BOOL fetch(const WCHAR *base, const WCHAR *cacheDir, const WCHAR *expectedVersion,
    BOOL noDiskWrite, BOOL forceRefresh) {
    BYTE *package = NULL; DWORD size = 0; WCHAR version[128], error[512]; BOOL ok;
    ok = cx_adapter_extension_fetch_cached(base, L"edge", cacheDir, noDiskWrite, forceRefresh, expectedId, verify, NULL,
        &package, &size, version, 128, error, 512);
    check(ok && package && size == 20, "extension cache API returns the expected package");
    check(!lstrcmpW(version, expectedVersion), "extension cache API preserves the version");
    check(package[0] == 'C' && package[1] == 'r' && package[2] == '2' && package[3] == '4', "extension cache API preserves CRX bytes");
    HeapFree(GetProcessHeap(), 0, package);
    return ok;
}
/* Exercise the production verifier and extractor against a synthetic local
   service without opening a browser or executing any extension code. */
static void delivery(const WCHAR *base, const WCHAR *cacheDir, const WCHAR *scenario) {
    WCHAR store[34], id[34], target[MAX_PATH], version[128], error[512];
    CX_EXTENSION_TEST test;
    BYTE *bytes = NULL;
    DWORD size = 0;
    BOOL ok;
    check(GetEnvironmentVariableW(L"CX_CACHE_TEST_STORE",store,ARRAYSIZE(store)) == 32, "synthetic store ID");
    ok = cx_adapter_extension_fetch_cached(base,L"edge",cacheDir,FALSE,FALSE,store,
        cx_browser_extension_verify_ordinary,&test,&bytes,&size,version,ARRAYSIZE(version),error,ARRAYSIZE(error));
    if (!lstrcmpW(scenario,L"reject-delivery")) {
        check(!ok && !size && !bytes && !test.id[0] && !test.sha256[0], "no rejected package can become runnable");
        return;
    }
    check(ok && bytes && size && version[0], "valid signed package selected");
    if (!lstrcmpW(scenario,L"test-delivery")) {
        check(lstrlenW(test.id)==32 && lstrlenW(test.sha256)==64 && lstrcmpW(test.id,store),
            "separate test identity and exact content digest");
    } else check(!test.id[0] && !test.sha256[0], "only a store release was selected");
    check(GetEnvironmentVariableW(L"CX_CACHE_TEST_TARGET",target,ARRAYSIZE(target)) > 0, "private extraction path");
    check(cx_browser_extension_extract(bytes,size,target,test.id[0]?test.id:store,id,ARRAYSIZE(id),error,ARRAYSIZE(error))
        && !lstrcmpW(id,test.id[0]?test.id:store), "extraction preserves the verified ID");
    HeapFree(GetProcessHeap(),0,bytes);
}
void ExtensionCacheTestMain(void) {
    static WCHAR base[2048], cacheDir[2048], scenario[64], expectedVersion[128];
    check(GetEnvironmentVariableW(L"CX_EXTENSION_CACHE_TEST_BASE", base, 2048) > 0, "mock base configured");
    check(GetEnvironmentVariableW(L"CX_EXTENSION_CACHE_TEST_DIR", cacheDir, 2048) > 0, "cache directory configured");
    GetEnvironmentVariableW(L"CX_EXTENSION_CACHE_TEST_SCENARIO", scenario, 64);
    if (!GetEnvironmentVariableW(L"CX_EXTENSION_CACHE_TEST_VERSION", expectedVersion, 128))
        lstrcpyW(expectedVersion, L"1.2.3.4");
    if (!lstrcmpW(scenario,L"test-delivery") || !lstrcmpW(scenario,L"store-delivery") || !lstrcmpW(scenario,L"reject-delivery")) {
        delivery(base,cacheDir,scenario);
    } else if (!lstrcmpW(scenario, L"sequence")) {
        fetch(base, cacheDir, expectedVersion, FALSE, FALSE);
        fetch(base, cacheDir, expectedVersion, FALSE, FALSE);
        fetch(base, cacheDir, expectedVersion, FALSE, TRUE);
    } else if (!lstrcmpW(scenario, L"fetch-once")) {
        fetch(base, cacheDir, expectedVersion, FALSE, FALSE);
    } else if (!lstrcmpW(scenario, L"force-with-reader")) {
        WCHAR cachePath[2048]; HANDLE reader;
        lstrcpynW(cachePath, cacheDir, 2048);
        if (cachePath[0] && cachePath[lstrlenW(cachePath) - 1] != L'\\') lstrcatW(cachePath, L"\\");
        lstrcatW(cachePath, L"edge.crxcache");
        reader = CreateFileW(cachePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        check(reader != INVALID_HANDLE_VALUE, "cache reader permits atomic replacement");
        fetch(base, cacheDir, expectedVersion, FALSE, TRUE);
        fetch(base, cacheDir, expectedVersion, FALSE, FALSE);
        CloseHandle(reader);
    } else if (!lstrcmpW(scenario, L"reject-refresh")) {
        BYTE *data=NULL;DWORD size=0;WCHAR version[128],error[512];
        rejectPackage=TRUE;
        check(!cx_adapter_extension_fetch_cached(base,L"edge",cacheDir,FALSE,TRUE,expectedId,verify,NULL,
            &data,&size,version,ARRAYSIZE(version),error,ARRAYSIZE(error)) && !data && !size,
            "rejected online package cannot be returned or cached");
        rejectPackage=FALSE;
        fetch(base,cacheDir,expectedVersion,FALSE,FALSE);
    } else if (!lstrcmpW(scenario, L"corrupt")) {
        fetch(base, cacheDir, expectedVersion, FALSE, FALSE);
    } else if (!lstrcmpW(scenario, L"no-disk")) {
        fetch(base, cacheDir, expectedVersion, TRUE, FALSE);
    } else if (!lstrcmpW(scenario, L"write-fail")) {
        fetch(base, cacheDir, expectedVersion, FALSE, FALSE);
    } else {
        check(FALSE, "known extension cache scenario");
    }
    out("NATIVE EXTENSION CACHE TESTS PASS\r\n"); ExitProcess(0);
}
