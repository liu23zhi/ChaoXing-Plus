#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <objbase.h>
#include <sddl.h>
#include "elevation.h"

#define E_COMMAND_CAP 32768
#define E_BOOTSTRAP_MAX_CHARS 262144
#define E_BOOTSTRAP_PIPE_PREFIX L"\\\\.\\pipe\\chaoxing-plus-bootstrap-"

typedef struct E_WRITER { WCHAR *out; DWORD capacity, used; BOOL ok; } E_WRITER;

static WCHAR e_aux_device_sn[9];

static BOOL e_valid_aux_sn(const WCHAR *sn, WCHAR out[9]) {
    DWORD i;
    if (!sn || !out) return FALSE;
    for (i = 0; i < 8; ++i) {
        WCHAR c = sn[i];
        if (c >= L'0' && c <= L'9') out[i] = c;
        else if (c >= L'A' && c <= L'F') out[i] = c;
        else if (c >= L'a' && c <= L'f') out[i] = (WCHAR)(c - L'a' + L'A');
        else return FALSE;
    }
    if (sn[8] != 0) return FALSE;
    out[8] = 0;
    if (lstrcmpW(out, L"00000000") == 0 || lstrcmpW(out, L"FFFFFFFF") == 0) return FALSE;
    return TRUE;
}

void cx_elevation_set_aux_device_sn(const WCHAR *sn) {
    WCHAR norm[9];
    if (e_valid_aux_sn(sn, norm)) {
        CopyMemory(e_aux_device_sn, norm, sizeof(e_aux_device_sn));
    } else {
        ZeroMemory(e_aux_device_sn, sizeof(e_aux_device_sn));
    }
}

static void e_put(E_WRITER *w, WCHAR c) {
    if (!w->ok || w->used + 1 >= w->capacity) { w->ok = FALSE; return; }
    w->out[w->used++] = c;
}
static void e_quote(E_WRITER *w, const WCHAR *text) {
    DWORD slashes, i;
    e_put(w, L'"');
    while (*text && w->ok) {
        slashes = 0;
        while (*text == L'\\') { ++slashes; ++text; }
        /* Windows doubles backslashes before a closing quote or a literal quote. */
        for (i = 0; i < slashes; ++i) {
            e_put(w, L'\\');
            if (!*text || *text == L'"') e_put(w, L'\\');
        }
        if (!*text) break;
        if (*text == L'"') e_put(w, L'\\');
        e_put(w, *text++);
    }
    e_put(w, L'"');
}
static void e_error(WCHAR *error, DWORD capacity, const WCHAR *text) {
    if (error && capacity) lstrcpynW(error, text, (int)capacity);
}

BOOL cx_elevation_query(BOOL *elevated) {
    HANDLE token = NULL;
    TOKEN_ELEVATION info;
    DWORD size = 0, code;
    BOOL ok;
    if (!elevated) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    *elevated = FALSE;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return FALSE;
    ZeroMemory(&info, sizeof(info));
    ok = GetTokenInformation(token, TokenElevation, &info, sizeof(info), &size);
    code = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(token);
    if (ok) *elevated = info.TokenIsElevated != 0;
    SetLastError(code); return ok;
}

BOOL cx_elevation_can_restart(DWORD launchError, BOOL noElevate, BOOL restarted) {
    BOOL elevated;
    if (launchError != ERROR_ELEVATION_REQUIRED || noElevate || restarted) return FALSE;
    return cx_elevation_query(&elevated) && !elevated;
}

static BOOL e_parameters(int argc, WCHAR *const *argv, const WCHAR *client,
                         const WCHAR *pipeName, WCHAR *out, DWORD capacity) {
    E_WRITER w; int i; BOOL hasAuxSn = FALSE;
    if (out && capacity) out[0] = 0;
    if (argc < 0 || (argc && !argv) || (client && !*client)
        || (pipeName && !*pipeName) || !out || capacity < 2) {
        SetLastError(ERROR_INVALID_PARAMETER); return FALSE;
    }
    w.out = out; w.capacity = capacity; w.used = 0; w.ok = TRUE;
    for (i = 0; i < argc && w.ok; ++i) {
        if (!argv[i]) { w.ok = FALSE; break; }
        if (lstrcmpW(argv[i], L"--aux-device-sn") == 0) hasAuxSn = TRUE;
        if (i) e_put(&w, L' ');
        e_quote(&w, argv[i]);
    }
    if (argc) e_put(&w, L' ');
    if (pipeName) {
        e_quote(&w, L"--script-bootstrap-pipe"); e_put(&w, L' '); e_quote(&w, pipeName);
        e_put(&w, L' ');
    }
    if (!hasAuxSn && e_aux_device_sn[0]) {
        e_quote(&w, L"--aux-device-sn"); e_put(&w, L' '); e_quote(&w, e_aux_device_sn);
        e_put(&w, L' ');
    }
    e_quote(&w, L"--elevated");
    if (client) {
        e_put(&w, L' '); e_quote(&w, L"--elevated-client"); e_put(&w, L' '); e_quote(&w, client);
    }
    if (!w.ok) { out[0] = 0; SetLastError(ERROR_BUFFER_OVERFLOW); return FALSE; }
    out[w.used] = 0; return TRUE;
}

BOOL cx_elevation_parameters(int argc, WCHAR *const *argv, const WCHAR *client,
                             WCHAR *out, DWORD capacity) {
    return e_parameters(argc, argv, client, NULL, out, capacity);
}

BOOL cx_elevation_parameters_with_bootstrap_pipe(int argc, WCHAR *const *argv,
                             const WCHAR *client, const WCHAR *pipeName,
                             WCHAR *out, DWORD capacity) {
    if (!pipeName || lstrlenW(pipeName) <= lstrlenW(E_BOOTSTRAP_PIPE_PREFIX)
        || CompareStringOrdinal(pipeName, (int)lstrlenW(E_BOOTSTRAP_PIPE_PREFIX),
                                E_BOOTSTRAP_PIPE_PREFIX,
                                (int)lstrlenW(E_BOOTSTRAP_PIPE_PREFIX), TRUE) != CSTR_EQUAL) {
        if (out && capacity) out[0] = 0;
        SetLastError(ERROR_INVALID_NAME);
        return FALSE;
    }
    return e_parameters(argc, argv, client, pipeName, out, capacity);
}

static BOOL e_pipe_write_all(HANDLE pipe, const void *data, DWORD length,
                             WCHAR *error, DWORD errorCap) {
    const BYTE *bytes = (const BYTE *)data;
    DWORD written, offset = 0;
    while (offset < length) {
        written = 0;
        if (WriteFile(pipe, bytes + offset, length - offset, &written, NULL)) {
            if (written) {
                offset += written;
                continue;
            }
            SetLastError(ERROR_WRITE_FAULT);
        }
        e_error(error, errorCap, L"Cannot send managed startup configuration through the elevation pipe");
        return FALSE;
    }
    return TRUE;
}

BOOL cx_elevation_write_bootstrap_pipe(HANDLE pipe, const WCHAR *bootstrap,
                                       WCHAR *error, DWORD errorCap) {
    DWORD length = 0;
    if (!pipe || pipe == INVALID_HANDLE_VALUE || !bootstrap || !bootstrap[0]) {
        SetLastError(ERROR_INVALID_PARAMETER);
        e_error(error, errorCap, L"Managed startup configuration is unavailable for elevation");
        return FALSE;
    }
    while (bootstrap[length]) {
        if (++length > E_BOOTSTRAP_MAX_CHARS) {
            SetLastError(ERROR_BUFFER_OVERFLOW);
            e_error(error, errorCap, L"Managed startup configuration exceeds the elevation pipe limit");
            return FALSE;
        }
    }
    if (!e_pipe_write_all(pipe, &length, sizeof(length), error, errorCap)
        || !e_pipe_write_all(pipe, bootstrap, length * (DWORD)sizeof(WCHAR), error, errorCap)) return FALSE;
    if (!FlushFileBuffers(pipe)) {
        DWORD code = GetLastError();
        SetLastError(code);
        e_error(error, errorCap, L"Cannot confirm delivery of managed startup configuration");
        return FALSE;
    }
    return TRUE;
}

static BOOL e_pipe_read_all(HANDLE pipe, void *data, DWORD length,
                            WCHAR *error, DWORD errorCap) {
    BYTE *bytes = (BYTE *)data;
    DWORD received, offset = 0;
    while (offset < length) {
        received = 0;
        if (!ReadFile(pipe, bytes + offset, length - offset, &received, NULL) || !received) {
            DWORD code = GetLastError();
            if (code == ERROR_SUCCESS) code = ERROR_BROKEN_PIPE;
            SetLastError(code);
            e_error(error, errorCap, L"The elevated host did not receive the managed startup configuration");
            return FALSE;
        }
        offset += received;
    }
    return TRUE;
}

BOOL cx_elevation_read_bootstrap_pipe(const WCHAR *pipeName, WCHAR *bootstrap,
                                      DWORD capacity, WCHAR *error, DWORD errorCap) {
    HANDLE pipe = INVALID_HANDLE_VALUE;
    DWORD length = 0, code;
    BOOL ok = FALSE;
    int prefixLength;
    if (bootstrap && capacity) bootstrap[0] = 0;
    prefixLength = (int)lstrlenW(E_BOOTSTRAP_PIPE_PREFIX);
    if (!pipeName || lstrlenW(pipeName) <= prefixLength || !bootstrap || capacity < 2
        || CompareStringOrdinal(pipeName, prefixLength, E_BOOTSTRAP_PIPE_PREFIX,
                                prefixLength, TRUE) != CSTR_EQUAL) {
        SetLastError(ERROR_INVALID_NAME);
        e_error(error, errorCap, L"Invalid managed startup configuration pipe name");
        return FALSE;
    }
    pipe = CreateFileW(pipeName, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (pipe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY) {
        if (!WaitNamedPipeW(pipeName, 15000)) {
            code = GetLastError();
            SetLastError(code);
            e_error(error, errorCap, L"Timed out waiting for the original process to send startup configuration");
            return FALSE;
        }
        pipe = CreateFileW(pipeName, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    }
    if (pipe == INVALID_HANDLE_VALUE) {
        code = GetLastError();
        SetLastError(code);
        e_error(error, errorCap, L"Cannot connect to the original process for managed startup configuration");
        return FALSE;
    }
    if (!e_pipe_read_all(pipe, &length, sizeof(length), error, errorCap)) goto done;
    if (!length || length >= capacity || length > E_BOOTSTRAP_MAX_CHARS) {
        SetLastError(ERROR_INVALID_DATA);
        e_error(error, errorCap, L"The elevated host received an invalid managed startup configuration length");
        goto done;
    }
    if (!e_pipe_read_all(pipe, bootstrap, length * (DWORD)sizeof(WCHAR), error, errorCap)) goto done;
    bootstrap[length] = 0;
    ok = TRUE;
done:
    if (!ok) {
        if (GetLastError() == ERROR_SUCCESS) {
            SetLastError(ERROR_INVALID_DATA);
            e_error(error, errorCap, L"The elevated host received an invalid managed startup configuration");
        }
        SecureZeroMemory(bootstrap, (SIZE_T)capacity * sizeof(WCHAR));
    }
    CloseHandle(pipe);
    return ok;
}

static BOOL e_create_bootstrap_pipe(WCHAR *pipeName, DWORD pipeNameCap,
                                    HANDLE *pipe, WCHAR *error, DWORD errorCap) {
    GUID id;
    WCHAR guid[40];
    PSECURITY_DESCRIPTOR descriptor = NULL;
    SECURITY_ATTRIBUTES security;
    DWORD prefixLength, guidLength;
    if (!pipeName || !pipeNameCap || !pipe) return FALSE;
    *pipe = INVALID_HANDLE_VALUE;
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(&id, guid, 40)) {
        SetLastError(ERROR_GEN_FAILURE);
        e_error(error, errorCap, L"Cannot create a one-time elevation pipe name");
        return FALSE;
    }
    prefixLength = (DWORD)lstrlenW(E_BOOTSTRAP_PIPE_PREFIX);
    guidLength = (DWORD)lstrlenW(guid);
    if (prefixLength + guidLength + 1 > pipeNameCap) {
        SetLastError(ERROR_BUFFER_OVERFLOW);
        e_error(error, errorCap, L"Elevation pipe name exceeds its buffer");
        return FALSE;
    }
    CopyMemory(pipeName, E_BOOTSTRAP_PIPE_PREFIX, prefixLength * sizeof(WCHAR));
    CopyMemory(pipeName + prefixLength, guid, (guidLength + 1) * sizeof(WCHAR));
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;GA;;;AU)",
            SDDL_REVISION_1, &descriptor, NULL)) {
        e_error(error, errorCap, L"Cannot secure the one-time elevation pipe");
        return FALSE;
    }
    ZeroMemory(&security, sizeof(security));
    security.nLength = sizeof(security);
    security.lpSecurityDescriptor = descriptor;
    *pipe = CreateNamedPipeW(pipeName, PIPE_ACCESS_OUTBOUND,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, 4096, 4096, 0, &security);
    LocalFree(descriptor);
    if (*pipe == INVALID_HANDLE_VALUE) {
        e_error(error, errorCap, L"Cannot create the one-time elevation pipe");
        return FALSE;
    }
    return TRUE;
}

static BOOL e_connect_elevated_process(HANDLE pipe, HANDLE process,
                                       WCHAR *error, DWORD errorCap) {
    DWORD clientPid = 0, processPid = GetProcessId(process), started = GetTickCount();
    DWORD mode = PIPE_READMODE_BYTE | PIPE_WAIT;
    for (;;) {
        BOOL connected = ConnectNamedPipe(pipe, NULL);
        DWORD code = connected ? ERROR_SUCCESS : GetLastError();
        if (connected || code == ERROR_PIPE_CONNECTED) {
            if (GetNamedPipeClientProcessId(pipe, &clientPid)) break;
            code = GetLastError();
            if (code != ERROR_PIPE_NOT_CONNECTED) {
                SetLastError(code);
                e_error(error, errorCap, L"Cannot verify the process connected to the elevation pipe");
                return FALSE;
            }
        } else if (code != ERROR_PIPE_LISTENING) {
            SetLastError(code);
            e_error(error, errorCap, L"Cannot accept the elevated host on the one-time pipe");
            return FALSE;
        }
        if (code == ERROR_PIPE_LISTENING || code == ERROR_PIPE_NOT_CONNECTED) {
            if (WaitForSingleObject(process, 50) == WAIT_OBJECT_0) {
                SetLastError(ERROR_PROCESS_ABORTED);
                e_error(error, errorCap, L"The elevated host exited before receiving managed startup configuration");
                return FALSE;
            }
            if (GetTickCount() - started >= 30000) {
                SetLastError(ERROR_TIMEOUT);
                e_error(error, errorCap, L"Timed out waiting for the elevated host to request startup configuration");
                return FALSE;
            }
            continue;
        }
    }
    if (!processPid || clientPid != processPid) {
        SetLastError(ERROR_ACCESS_DENIED);
        e_error(error, errorCap, L"The one-time elevation pipe was opened by an unexpected process");
        return FALSE;
    }
    if (!SetNamedPipeHandleState(pipe, &mode, NULL, NULL)) {
        e_error(error, errorCap, L"Cannot switch the one-time elevation pipe to blocking transfer mode");
        return FALSE;
    }
    return TRUE;
}

static BOOL e_restart(const WCHAR *executable, int argc, WCHAR *const *argv,
                      const WCHAR *client, const WCHAR *bootstrap, DWORD *exitCode,
                      WCHAR *error, DWORD errorCap) {
    SHELLEXECUTEINFOW shell;
    WCHAR *parameters = NULL, *directory = NULL;
    WCHAR pipeName[128];
    HANDLE pipe = INVALID_HANDLE_VALUE;
    DWORD size, actual, code = ERROR_INVALID_PARAMETER, childCode = 1;
    BOOL ok = FALSE;
    ZeroMemory(pipeName, sizeof(pipeName));
    if (exitCode) *exitCode = 1;
    e_error(error, errorCap, L"Cannot prepare administrator restart");
    if (!executable || !*executable || !exitCode) goto done;
    parameters = (WCHAR *)HeapAlloc(GetProcessHeap(), 0, E_COMMAND_CAP * sizeof(WCHAR));
    if (!parameters) { code = ERROR_NOT_ENOUGH_MEMORY; goto done; }
    if (bootstrap && !bootstrap[0]) {
        code = ERROR_INVALID_PARAMETER;
        e_error(error, errorCap, L"Managed startup configuration is empty");
        goto done;
    }
    if (bootstrap && !e_create_bootstrap_pipe(pipeName,
            (DWORD)(sizeof(pipeName) / sizeof(pipeName[0])), &pipe, error, errorCap)) {
        code = GetLastError();
        goto done;
    }
    if (!(bootstrap
            ? cx_elevation_parameters_with_bootstrap_pipe(argc, argv, client, pipeName, parameters, E_COMMAND_CAP)
            : cx_elevation_parameters(argc, argv, client, parameters, E_COMMAND_CAP))) {
        code = GetLastError(); e_error(error, errorCap, L"Administrator restart arguments exceed Windows command capacity"); goto done;
    }
    if ((DWORD)lstrlenW(parameters) + (DWORD)lstrlenW(executable) + 4 >= E_COMMAND_CAP) {
        code = ERROR_BUFFER_OVERFLOW; e_error(error, errorCap, L"Administrator restart command exceeds Windows command capacity"); goto done;
    }
    size = GetCurrentDirectoryW(0, NULL);
    if (!size) { code = GetLastError(); goto done; }
    directory = (WCHAR *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)size * sizeof(WCHAR));
    if (!directory) { code = ERROR_NOT_ENOUGH_MEMORY; goto done; }
    actual = GetCurrentDirectoryW(size, directory);
    if (!actual || actual >= size) { code = actual ? ERROR_BUFFER_OVERFLOW : GetLastError(); goto done; }
    ZeroMemory(&shell, sizeof(shell)); shell.cbSize = sizeof(shell);
    shell.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    shell.lpVerb = L"runas"; shell.lpFile = executable;
    shell.lpParameters = parameters; shell.lpDirectory = directory; shell.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&shell)) {
        code = GetLastError();
        if (code == ERROR_CANCELLED) {
            *exitCode = 3; e_error(error, errorCap, L"Administrator restart cancelled; client was not launched");
        } else e_error(error, errorCap, L"Windows could not start the administrator host");
        goto done;
    }
    if (!shell.hProcess) {
        code = ERROR_INVALID_HANDLE; e_error(error, errorCap, L"Cannot verify administrator host process"); goto done;
    }
    if (bootstrap) {
        if (!e_connect_elevated_process(pipe, shell.hProcess, error, errorCap)
            || !cx_elevation_write_bootstrap_pipe(pipe, bootstrap, error, errorCap)) {
            code = GetLastError();
            DisconnectNamedPipe(pipe);
            WaitForSingleObject(shell.hProcess, 5000);
            CloseHandle(shell.hProcess);
            goto done;
        }
        DisconnectNamedPipe(pipe);
    }
    if (WaitForSingleObject(shell.hProcess, INFINITE) != WAIT_OBJECT_0) {
        code = GetLastError(); e_error(error, errorCap, L"Cannot wait for administrator host");
    } else if (!GetExitCodeProcess(shell.hProcess, &childCode)) {
        code = GetLastError(); e_error(error, errorCap, L"Cannot read administrator host exit code");
    } else {
        *exitCode = childCode; code = ERROR_SUCCESS; ok = TRUE; e_error(error, errorCap, L"");
    }
    CloseHandle(shell.hProcess);
done:
    if (pipe != INVALID_HANDLE_VALUE) CloseHandle(pipe);
    if (directory) HeapFree(GetProcessHeap(), 0, directory);
    if (parameters) HeapFree(GetProcessHeap(), 0, parameters);
    SetLastError(code); return ok;
}

BOOL cx_elevation_restart(const WCHAR *executable, int argc, WCHAR *const *argv,
                          const WCHAR *client, DWORD *exitCode,
                          WCHAR *error, DWORD errorCap) {
    return e_restart(executable, argc, argv, client, NULL, exitCode, error, errorCap);
}

BOOL cx_elevation_restart_with_bootstrap(const WCHAR *executable, int argc,
                          WCHAR *const *argv, const WCHAR *client,
                          const WCHAR *bootstrap, DWORD *exitCode,
                          WCHAR *error, DWORD errorCap) {
    if (!bootstrap || !bootstrap[0]) {
        if (exitCode) *exitCode = 1;
        SetLastError(ERROR_INVALID_PARAMETER);
        e_error(error, errorCap, L"Managed startup configuration is missing for administrator restart");
        return FALSE;
    }
    return e_restart(executable, argc, argv, client, bootstrap, exitCode, error, errorCap);
}
