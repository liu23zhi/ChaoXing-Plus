#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include "../adapter-account.h"
#include "../options.h"

/* This driver has no host entry point. Its only inputs are a fixed file in
   the test's working directory and the port of a loopback HTTP fixture. */
static int read_settings(void) {
    static CX_OPTIONS options;
    static char json[CX_OPTIONS_JSON_CAP * 2];
    WCHAR error[512], noWrite[] = L"--no-disk-write";
    WCHAR *args[] = { noWrite };
    DWORD length, written;
    cx_options_init(&options);
    if (!cx_options_load_file(&options, L"example.json", error, ARRAYSIZE(error))) return 2;
    if (!cx_options_parse_cli(&options, ARRAYSIZE(args), args, error, ARRAYSIZE(error))
        || !cx_options_finalize(&options, error, ARRAYSIZE(error))
        || !cx_options_effective_settings_json_utf8(&options, json, sizeof(json), &length)) return 3;
    if (!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), json, length, &written, NULL) || written != length) return 4;
    return 0;
}

static int heartbeat(const WCHAR *port) {
    static const WCHAR identity[] = L"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    static const WCHAR auth[] = L"Bearer sr_owned_fixture";
    WCHAR origin[64] = L"http://127.0.0.1:", error[512];
    CX_ADAPTER_REPLY reply = { 0 };
    DWORD number = 0, i, started;
    BOOL ok;
    for (i = 0; port[i]; ++i) {
        if (i >= 5 || port[i] < L'0' || port[i] > L'9') return 5;
        number = number * 10 + (DWORD)(port[i] - L'0');
    }
    if (!number || number > 65535) return 5;
    lstrcatW(origin, port);
    ok = cx_adapter_request_identity(origin, L"POST", L"/heartbeat", auth, identity, NULL, 2000,
        65536, &reply, error, ARRAYSIZE(error)) && reply.status == 200;
    cx_adapter_reply_free(&reply);
    if (!ok) return 6;
    started = GetTickCount();
    ok = cx_adapter_request_identity(origin, L"POST", L"/slow-heartbeat", auth, identity, NULL, 250,
        65536, &reply, error, ARRAYSIZE(error));
    cx_adapter_reply_free(&reply);
    return !ok && GetTickCount() - started < 1500 ? 0 : 7;
}

void OwnedWindowsModulesMain(void) {
    int argc, result = 1;
    WCHAR **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv) {
        if (argc == 2 && !lstrcmpW(argv[1], L"settings")) result = read_settings();
        if (argc == 3 && !lstrcmpW(argv[1], L"heartbeat")) result = heartbeat(argv[2]);
        LocalFree(argv);
    }
    ExitProcess((UINT)result);
}
