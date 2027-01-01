#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>

static BOOL tokenAvailable = TRUE, tokenElevated, shellAllowed = TRUE;
static DWORD shellError = ERROR_CANCELLED, waitResult = WAIT_OBJECT_0, childExit = 17;
static BOOL exitAvailable = TRUE, processHandleAvailable = TRUE;
static DWORD shellCalls, tokenCalls, closeCalls, waits, failures;
static WCHAR capturedParameters[32768], capturedDirectory[32768], capturedExecutable[32768];
static WCHAR argumentBuffer[32768], command[32768], tooLong[32768], errorText[256];
static WCHAR testDirectory[32768];
typedef struct E_PIPE_FIXTURE {
    WCHAR pipeName[128];
    WCHAR value[9000];
    WCHAR error[256];
    BOOL ok;
} E_PIPE_FIXTURE;

static BOOL WINAPI test_open_token(HANDLE process, DWORD access, PHANDLE token) {
    (void)process; (void)access; ++tokenCalls;
    if (!tokenAvailable) { SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
    *token = (HANDLE)101; return TRUE;
}
static BOOL WINAPI test_token_info(HANDLE token, TOKEN_INFORMATION_CLASS kind,
                                  LPVOID data, DWORD size, PDWORD used) {
    (void)token; (void)kind; (void)size;
    ((TOKEN_ELEVATION *)data)->TokenIsElevated = tokenElevated;
    *used = sizeof(TOKEN_ELEVATION); return TRUE;
}
static BOOL WINAPI test_close(HANDLE handle) { (void)handle; ++closeCalls; return TRUE; }
static BOOL WINAPI test_shell(SHELLEXECUTEINFOW *info) {
    ++shellCalls;
    if (lstrcmpW(info->lpVerb, L"runas") || info->nShow != SW_SHOWNORMAL
        || !(info->fMask & SEE_MASK_NOCLOSEPROCESS)) ExitProcess(4);
    lstrcpyW(capturedParameters, info->lpParameters);
    lstrcpyW(capturedDirectory, info->lpDirectory);
    lstrcpyW(capturedExecutable, info->lpFile);
    if (!shellAllowed) { SetLastError(shellError); return FALSE; }
    info->hProcess = processHandleAvailable ? (HANDLE)102 : NULL; return TRUE;
}
static DWORD WINAPI test_wait(HANDLE handle, DWORD timeout) {
    (void)handle; (void)timeout; ++waits;
    if (waitResult == WAIT_FAILED) SetLastError(ERROR_INVALID_HANDLE);
    return waitResult;
}
static BOOL WINAPI test_exit(HANDLE handle, LPDWORD code) {
    (void)handle;
    if (!exitAvailable) { SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    *code = childExit; return TRUE;
}

#define OpenProcessToken test_open_token
#define GetTokenInformation test_token_info
#define CloseHandle test_close
#define ShellExecuteExW test_shell
#define WaitForSingleObject test_wait
#define GetExitCodeProcess test_exit
#include "../elevation.c"

static void output(const char *s) {
    DWORD written; WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, NULL);
}
static void check(BOOL ok, const char *name) {
    output(ok ? "PASS " : "FAIL "); output(name); output("\n"); if (!ok) ++failures;
}
static BOOL contains_wide(const WCHAR *text, const WCHAR *part) {
    DWORD i, j;
    if (!text || !part || !part[0]) return FALSE;
    for (i = 0; text[i]; ++i) {
        for (j = 0; part[j] && text[i + j] == part[j]; ++j) { }
        if (!part[j]) return TRUE;
    }
    return FALSE;
}
static void quoting(void) {
    WCHAR *args[] = {
        L"", L"--config", L"相对 配置\\a.json", L"--expected-browser", L"--elevated",
        L"--options-json", L"{\"settings\":{\"common.settings.note\":\"a \\\"b\\\"\"}}",
        L"spaces and tabs\tend", L"quote\"inside", L"C:\\trailing slash\\",
        L"two\\\\\"quote", L"", L"ends with two \\\\"
    };
    WCHAR **parsed; int count, i; BOOL same = TRUE;
    check(cx_elevation_parameters(13, args, L"D:\\选定 客户端\\CXExam.exe", argumentBuffer, 32768), "parameters build");
    lstrcpyW(command, L"\"C:\\host.exe\" "); lstrcatW(command, argumentBuffer);
    parsed = CommandLineToArgvW(command, &count);
    if (!parsed || count != 17) same = FALSE;
    else {
        for (i = 0; i < 13; ++i) if (lstrcmpW(parsed[i + 1], args[i])) same = FALSE;
        if (lstrcmpW(parsed[14], L"--elevated") || lstrcmpW(parsed[15], L"--elevated-client")
            || lstrcmpW(parsed[16], L"D:\\选定 客户端\\CXExam.exe")) same = FALSE;
    }
    check(same, "Windows argv roundtrip preserves empty Unicode JSON quotes slashes and marker-valued argument");
    if (parsed) LocalFree(parsed);
    check(cx_elevation_parameters(0, NULL, NULL, argumentBuffer, 32768)
        && !lstrcmpW(argumentBuffer, L"\"--elevated\""), "early restart preserves empty argv without inventing a selected client");
    check(cx_elevation_parameters(13, args, NULL, argumentBuffer, 32768), "early restart parameters build without a selected client");
    lstrcpyW(command, L"\"C:\\host.exe\" "); lstrcatW(command, argumentBuffer);
    parsed = CommandLineToArgvW(command, &count); same = parsed && count == 15;
    if (same) {
        for (i = 0; i < 13; ++i) if (lstrcmpW(parsed[i + 1], args[i])) same = FALSE;
        if (lstrcmpW(parsed[14], L"--elevated")) same = FALSE;
    }
    check(same, "early restart argv roundtrip preserves every argument without an elevated-client marker");
    if (parsed) LocalFree(parsed);
    check(!cx_elevation_parameters(13, args, L"C:\\CXExam.exe", argumentBuffer, 8) && !argumentBuffer[0], "capacity failure never returns a truncated command");
    for (i = 0; i < 32767; ++i) tooLong[i] = L'x'; tooLong[32767] = 0;
    args[0] = tooLong;
    check(!cx_elevation_parameters(1, args, L"C:\\CXExam.exe", argumentBuffer, 32768), "overlong argument rejected");
}
static void gates(void) {
    BOOL elevated = TRUE;
    tokenCalls = 0;
    check(!cx_elevation_can_restart(ERROR_ACCESS_DENIED, FALSE, FALSE)
        && !cx_elevation_can_restart(ERROR_ELEVATION_REQUIRED, TRUE, FALSE)
        && !cx_elevation_can_restart(ERROR_ELEVATION_REQUIRED, FALSE, TRUE)
        && tokenCalls == 0, "only unmarked opted-in 740 can inspect elevation");
    check(cx_elevation_can_restart(ERROR_ELEVATION_REQUIRED, FALSE, FALSE), "740 ordinary token permits one visible restart");
    tokenElevated = TRUE;
    check(!cx_elevation_can_restart(ERROR_ELEVATION_REQUIRED, FALSE, FALSE), "already elevated cannot recurse");
    tokenAvailable = FALSE;
    check(!cx_elevation_query(&elevated) && !elevated
        && !cx_elevation_can_restart(ERROR_ELEVATION_REQUIRED, FALSE, FALSE), "unknown token fails closed");
    tokenAvailable = TRUE; tokenElevated = FALSE;
}
static void handoff(void) {
    DWORD code = 0, before;
    WCHAR *args[] = { L"--options-json", L"{\"panel\":false}", L"--client-index", L"2" };
    check(cx_elevation_restart(L"C:\\宿主 目录\\chaoxing_plus.exe", 4, args,
        L"D:\\安装\\CXExam.exe", &code, errorText, 256) && code == 17, "handoff returns elevated child exit code");
    check(!lstrcmpW(capturedDirectory, testDirectory)
        && !lstrcmpW(capturedExecutable, L"C:\\宿主 目录\\chaoxing_plus.exe")
        && shellCalls == 1 && waits == 1, "runas restarts host with original working directory");
    check(cx_elevation_restart(L"C:\\host.exe", 4, args, NULL, &code, errorText, 256)
        && code == 17 && !lstrcmpW(capturedDirectory, testDirectory)
        && lstrlenW(capturedParameters) > 12
        && !lstrcmpW(capturedParameters + lstrlenW(capturedParameters) - 12, L"\"--elevated\""),
        "early runas hands off without preselecting a client");
    shellAllowed = FALSE;
    check(!cx_elevation_restart(L"C:\\host.exe", 4, args, L"D:\\CXExam.exe", &code, errorText, 256)
        && GetLastError() == ERROR_CANCELLED && code == 3, "UAC cancel exits 3");
    shellError = ERROR_ACCESS_DENIED;
    check(!cx_elevation_restart(L"C:\\host.exe", 4, args, L"D:\\CXExam.exe", &code, errorText, 256)
        && GetLastError() == ERROR_ACCESS_DENIED && code == 1, "shell failure remains failure");
    shellAllowed = TRUE; processHandleAvailable = FALSE;
    check(!cx_elevation_restart(L"C:\\host.exe", 4, args, L"D:\\CXExam.exe", &code, errorText, 256), "missing process handle cannot claim success");
    processHandleAvailable = TRUE; waitResult = WAIT_FAILED; before = closeCalls;
    check(!cx_elevation_restart(L"C:\\host.exe", 4, args, L"D:\\CXExam.exe", &code, errorText, 256)
        && closeCalls == before + 1, "wait failure closes child handle");
    waitResult = WAIT_OBJECT_0; exitAvailable = FALSE;
    check(!cx_elevation_restart(L"C:\\host.exe", 4, args, L"D:\\CXExam.exe", &code, errorText, 256), "missing child result cannot claim success");
}
static void script_bootstrap_handoff(void) {
    DWORD code = 0;
    shellAllowed = FALSE;
    shellError = ERROR_CANCELLED;
    cx_elevation_set_aux_device_sn(L"1a2b3c4d");
    check(!cx_elevation_restart_with_bootstrap(L"C:\\host.exe", 0, NULL, NULL,
        L"synthetic-one-time-activation-ticket", &code, errorText, 256),
        "script bootstrap UAC handoff still reports a cancelled prompt");
    check(contains_wide(capturedParameters, L"--script-bootstrap-pipe")
        && contains_wide(capturedParameters, L"--aux-device-sn")
        && contains_wide(capturedParameters, L"1A2B3C4D")
        && !contains_wide(capturedParameters, L"synthetic-one-time-activation-ticket"),
        "UAC command line carries pipe address and normalized aux-device-sn, never the activation ticket");
    /* Invalid placeholder SN (00000000) must be dropped cleanly */
    cx_elevation_set_aux_device_sn(L"00000000");
    check(!cx_elevation_restart_with_bootstrap(L"C:\\host.exe", 0, NULL, NULL,
        L"synthetic-one-time-activation-ticket", &code, errorText, 256),
        "script bootstrap UAC handoff with placeholder SN reports cancel");
    check(!contains_wide(capturedParameters, L"--aux-device-sn"),
        "invalid placeholder aux SN is never forwarded across UAC");
    cx_elevation_set_aux_device_sn(NULL);
    shellAllowed = TRUE;
    shellError = ERROR_CANCELLED;
}
static DWORD WINAPI receive_bootstrap_fixture(void *context) {
    E_PIPE_FIXTURE *fixture = (E_PIPE_FIXTURE *)context;
    fixture->ok = cx_elevation_read_bootstrap_pipe(fixture->pipeName, fixture->value,
        (DWORD)(sizeof(fixture->value) / sizeof(fixture->value[0])), fixture->error,
        (DWORD)(sizeof(fixture->error) / sizeof(fixture->error[0])));
    return 0;
}
static void bootstrap_pipe_roundtrip(void) {
    static E_PIPE_FIXTURE fixture;
    GUID id;
    WCHAR guid[40];
    static WCHAR payload[8192];
    HANDLE server, receiver;
    BOOL connected;
    DWORD wait, mode, started, clientPid, i;
    ZeroMemory(&fixture, sizeof(fixture));
    for (i = 0; i < 8191; ++i) payload[i] = (WCHAR)(L'A' + (i % 26));
    payload[8191] = 0;
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(&id, guid, 40)) {
        check(FALSE, "create one-time bootstrap pipe test id");
        return;
    }
    check(TRUE, "create one-time bootstrap pipe test id");
    wsprintfW(fixture.pipeName, L"\\\\.\\pipe\\chaoxing-plus-bootstrap-%s", guid);
    server = CreateNamedPipeW(fixture.pipeName, PIPE_ACCESS_OUTBOUND,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, 4096, 4096, 0, NULL);
    if (server == INVALID_HANDLE_VALUE) {
        check(FALSE, "create one-time bootstrap pipe fixture");
        return;
    }
    check(TRUE, "create one-time bootstrap pipe fixture");
    receiver = CreateThread(NULL, 0, receive_bootstrap_fixture, &fixture, 0, NULL);
    if (!receiver) {
        CloseHandle(server);
        check(FALSE, "start elevated bootstrap pipe receiver fixture");
        return;
    }
    check(TRUE, "start elevated bootstrap pipe receiver fixture");
    started = GetTickCount();
    for (;;) {
        connected = ConnectNamedPipe(server, NULL);
        if (connected || GetLastError() == ERROR_PIPE_CONNECTED) {
            if (GetNamedPipeClientProcessId(server, &clientPid)) { connected = TRUE; break; }
            if (GetLastError() != ERROR_PIPE_NOT_CONNECTED) break;
        } else if (GetLastError() != ERROR_PIPE_LISTENING) break;
        if (GetTickCount() - started >= 5000) break;
        Sleep(1);
    }
    if (!connected) {
        CloseHandle(server);
        WaitForSingleObject(receiver, 5000);
        CloseHandle(receiver);
        check(FALSE, "connect the elevated bootstrap pipe receiver fixture");
        return;
    }
    check(TRUE, "connect the elevated bootstrap pipe receiver fixture");
    mode = PIPE_READMODE_BYTE | PIPE_WAIT;
    if (!SetNamedPipeHandleState(server, &mode, NULL, NULL)) {
        CloseHandle(server);
        WaitForSingleObject(receiver, 5000);
        CloseHandle(receiver);
        check(FALSE, "switch the connected bootstrap pipe to blocking transfer mode");
        return;
    }
    check(TRUE, "switch the connected bootstrap pipe to blocking transfer mode");
    check(cx_elevation_write_bootstrap_pipe(server,
        payload, errorText, 256),
        "send managed bootstrap over the connected one-time pipe");
    wait = WaitForSingleObject(receiver, 5000);
    check(wait == WAIT_OBJECT_0 && fixture.ok
        && !lstrcmpW(fixture.value, payload),
        "elevated host receives a fragmented multi-buffer bootstrap without an environment or disk file");
    CloseHandle(receiver);
    CloseHandle(server);
}
void __stdcall ElevationTestMain(void) {
    if (!GetCurrentDirectoryW(32768, testDirectory)) ExitProcess(3);
    quoting(); gates(); handoff(); script_bootstrap_handoff(); bootstrap_pipe_roundtrip();
    output(failures ? "NATIVE ELEVATION TESTS FAIL\n" : "NATIVE ELEVATION TESTS PASS\n");
    ExitProcess(failures ? 1 : 0);
}
