/* Uses a real owned x86 process/job and named pipe, never browser registry or network. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include <shellapi.h>
#include <shlobj.h>

/* No registry override affects the system or even the rest of this process.
   Only the included channel code sees this private, file-backed hive. */
static HKEY privateHive;
static WCHAR privateData[MAX_PATH];
static BOOL refuseValue;
static HRESULT WINAPI owned_folder(HWND owner, int id, HANDLE token, DWORD flags, LPWSTR out) {
    if (id != CSIDL_LOCAL_APPDATA || owner || token || flags != SHGFP_TYPE_CURRENT) return E_INVALIDARG;
    if (!privateData[0]) return S_FALSE;
    lstrcpyW(out, privateData);
    return S_OK;
}
static LONG WINAPI owned_write(HKEY key, LPCWSTR name, DWORD reserved, DWORD type, const BYTE *bytes, DWORD count) {
    if (refuseValue) return ERROR_ACCESS_DENIED;
    return RegSetValueExW(key, name, reserved, type, bytes, count);
}
#undef HKEY_CURRENT_USER
#define HKEY_CURRENT_USER privateHive
#define SHGetFolderPathW owned_folder
#define RegSetValueExW owned_write
#include "../ordinary-channel.inc"
#undef RegSetValueExW
#undef SHGetFolderPathW

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "line %d: %s (win32=%lu)\n", __LINE__, #expr, GetLastError()); return 1; \
} } while (0)
#define ALLOWED "{\"allowed\":true}"
#define DENIED "{\"allowed\":false}"
#define CACHE_READ "{\"questionCacheV1\":\"%ls:" CX_QC_EMPTY ":\"}"
#define CACHE_REVISION "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
#define CACHE_UPDATED "abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789"

static const WCHAR extension[] = L"abcdefghijklmnopabcdefghijklmnop";
static const WCHAR validOrigin[] = L"chrome-extension://abcdefghijklmnopabcdefghijklmnop/";
static const WCHAR wrongOrigin[] = L"chrome-extension://pppppppppppppppppppppppppppppppp/";

typedef struct FIXTURE {
    volatile LONG calls;
    volatile LONG allowed;
    volatile LONG cacheCalls;
    volatile LONG cacheMode;
} FIXTURE;

static BOOL evaluate(void *opaque) {
    FIXTURE *fixture = (FIXTURE *)opaque;
    InterlockedIncrement(&fixture->calls);
    return InterlockedCompareExchange(&fixture->allowed, 0, 0) != 0;
}

/* These are synthetic wire bytes, not a ciphertext or storage implementation. */
enum { CACHE_OK, CACHE_DENY, CACHE_BAD_REPLY, CACHE_SNAPSHOT };

static BOOL cache_exchange(void *opaque, const CX_QUESTION_CACHE *request, CX_QUESTION_CACHE *reply) {
    FIXTURE *fixture = (FIXTURE *)opaque;
    LONG mode = InterlockedCompareExchange(&fixture->cacheMode, 0, 0);
    DWORD i;
    InterlockedIncrement(&fixture->cacheCalls);
    if (mode == CACHE_SNAPSHOT && request->length) {
        if (request->length != CX_QC_MAX || strcmp(request->revision, CACHE_REVISION)) return FALSE;
        CopyMemory(reply->revision, CACHE_UPDATED, sizeof(CACHE_UPDATED));
        reply->length = 0;
        return TRUE;
    }
    if (mode == CACHE_DENY || strcmp(request->revision, CX_QC_EMPTY)) return FALSE;
    CopyMemory(reply->revision, CACHE_REVISION, sizeof(CACHE_REVISION));
    if (mode == CACHE_BAD_REPLY) reply->revision[0] = '!';
    if (mode == CACHE_SNAPSHOT) {
        reply->length = CX_QC_MAX;
        FillMemory(reply->payload, reply->length, 'A');
        return TRUE;
    }
    reply->length = request->length;
    for (i = 0; i < request->length; ++i) reply->payload[i] = request->payload[request->length - 1 - i];
    return TRUE;
}

typedef struct EXCHANGE {
    HANDLE writer, reader;
    const char *remaining, *expected;
} EXCHANGE;

/* Both stdio directions can exceed the anonymous pipe buffers. The parent
 * bounds this exchange while the real broker and its named pipe are active. */
static DWORD WINAPI exchange_frames(void *opaque) {
    EXCHANGE *message = (EXCHANGE *)opaque;
    DWORD size, copied, offset = 0, actual = (DWORD)strlen(message->remaining);
    char bytes[4096];
    BOOL sent = !actual || (WriteFile(message->writer, message->remaining, actual, &copied, NULL) && copied == actual);
    CloseHandle(message->writer);
    if (!sent || !ReadFile(message->reader, &size, sizeof(size), &copied, NULL) ||
        copied != sizeof(size) || size != strlen(message->expected)) return 1;
    while (offset < size) {
        DWORD count = size - offset;
        if (count > sizeof(bytes)) count = sizeof(bytes);
        if (!ReadFile(message->reader, bytes, count, &copied, NULL) || !copied ||
            memcmp(bytes, message->expected + offset, copied)) return 1;
        offset += copied;
    }
    /* Exactly one frame, including when authorization and cache share a job. */
    return !ReadFile(message->reader, bytes, 1, &copied, NULL) && GetLastError() == ERROR_BROKEN_PIPE ? 0 : 1;
}

static BOOL native_message(HANDLE job, const WCHAR *origin, const WCHAR *windowArg, const char *request,
                           DWORD announcedLength, const char *expected) {
    SECURITY_ATTRIBUTES inherit = {sizeof(inherit), NULL, TRUE};
    STARTUPINFOW startup = {0};
    PROCESS_INFORMATION child = {0};
    HANDLE inReader = NULL, inWriter = NULL, outReader = NULL, outWriter = NULL;
    WCHAR exe[MAX_PATH], command[MAX_PATH + 160];
    EXCHANGE message;
    HANDLE exchange = NULL;
    DWORD code, copied, prefix = (DWORD)strlen(request);
    BOOL ok = FALSE;
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    if (!GetModuleFileNameW(NULL, exe, ARRAYSIZE(exe)) ||
        swprintf_s(command, ARRAYSIZE(command), L"\"%s\" %s %s", exe, origin, windowArg) < 0 ||
        !CreatePipe(&inReader, &inWriter, &inherit, 0) || !CreatePipe(&outReader, &outWriter, &inherit, 0) ||
        !SetHandleInformation(inWriter, HANDLE_FLAG_INHERIT, 0) ||
        !SetHandleInformation(outReader, HANDLE_FLAG_INHERIT, 0)) goto done;
    startup.hStdInput = inReader;
    startup.hStdOutput = outWriter;
    startup.hStdError = outWriter;
    if (!CreateProcessW(exe, command, NULL, NULL, TRUE, CREATE_SUSPENDED, NULL, NULL, &startup, &child)) goto done;
    CloseHandle(inReader); inReader = NULL;
    CloseHandle(outWriter); outWriter = NULL;
    /* Queue small invalid invocations before the broker can reject their
     * command line and exit without reading stdin. Stream any remainder. */
    if (prefix > 512) prefix = 512;
    if ((job && !AssignProcessToJobObject(job, child.hProcess)) ||
        !WriteFile(inWriter, &announcedLength, sizeof(announcedLength), &copied, NULL) ||
        copied != sizeof(announcedLength) || !WriteFile(inWriter, request, prefix, &copied, NULL) ||
        copied != prefix || ResumeThread(child.hThread) == (DWORD)-1) goto done;
    message.writer = inWriter; message.reader = outReader;
    message.remaining = request + prefix; message.expected = expected;
    exchange = CreateThread(NULL, 0, exchange_frames, &message, 0, NULL);
    if (!exchange) goto done;
    inWriter = NULL; /* The exchange closes this handle even on a short write. */
    if (WaitForSingleObject(exchange, 18000) != WAIT_OBJECT_0 || !GetExitCodeThread(exchange, &code) || code ||
        WaitForSingleObject(child.hProcess, 2000) != WAIT_OBJECT_0 ||
        !GetExitCodeProcess(child.hProcess, &code) || code) goto done;
    ok = TRUE;
done:
    if (child.hProcess) {
        if (WaitForSingleObject(child.hProcess, 0) == WAIT_TIMEOUT) TerminateProcess(child.hProcess, 2);
        CloseHandle(child.hProcess);
    }
    if (child.hThread) CloseHandle(child.hThread);
    if (exchange) {
        /* Terminating the owned child above also closes both opposite pipe ends. */
        if (WaitForSingleObject(exchange, 2000) != WAIT_OBJECT_0) {
            CancelSynchronousIo(exchange);
            WaitForSingleObject(exchange, INFINITE);
        }
        CloseHandle(exchange);
    }
    if (inReader) CloseHandle(inReader);
    if (inWriter) CloseHandle(inWriter);
    if (outReader) CloseHandle(outReader);
    if (outWriter) CloseHandle(outWriter);
    return ok;
}

static BOOL cache_packet(HANDLE job, const WCHAR *instance, DWORD size, BOOL accept) {
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    DWORD i, capacity = size + 256;
    char *request = (char *)HeapAlloc(GetProcessHeap(), 0, capacity);
    char *reply = (char *)HeapAlloc(GetProcessHeap(), 0, capacity);
    int in, out;
    BOOL ok = FALSE;
    if (!request || !reply) goto done;
    in = sprintf_s(request, capacity, "{\"questionCacheV1\":\"%ls:" CX_QC_EMPTY ":", instance);
    out = sprintf_s(reply, capacity, "{\"questionCacheV1\":\"" CACHE_REVISION ":");
    if (in < 0 || out < 0) goto done;
    for (i = 0; i < size; ++i) {
        char value = alphabet[(i ^ (i >> 7) ^ (i >> 16)) & 63];
        request[in + i] = value;
        reply[out + size - 1 - i] = value;
    }
    CopyMemory(request + in + size, "\"}", 3);
    CopyMemory(reply + out + size, "\"}", 3);
    ok = native_message(job, validOrigin, L"--parent-window=0", request, (DWORD)strlen(request), accept ? reply : DENIED);
done:
    if (request) HeapFree(GetProcessHeap(), 0, request);
    if (reply) HeapFree(GetProcessHeap(), 0, reply);
    return ok;
}

/* A conditional read can return a large snapshot. A successful write
 * acknowledges only the new revision, never an echo of the old bytes. */
static BOOL cache_snapshot(HANDLE job, const WCHAR *instance, const char *read) {
    DWORD capacity = CX_QC_MAX + 256;
    char *frame = (char *)HeapAlloc(GetProcessHeap(), 0, capacity);
    BOOL ok = FALSE;
    int header;
    if (!frame) return FALSE;
    header = sprintf_s(frame, capacity, "{\"questionCacheV1\":\"" CACHE_REVISION ":");
    if (header <= 0) goto done;
    FillMemory(frame + header, CX_QC_MAX, 'A');
    CopyMemory(frame + header + CX_QC_MAX, "\"}", 3);
    if (!native_message(job, validOrigin, L"--parent-window=0", read, (DWORD)strlen(read), frame)) goto done;
    header = sprintf_s(frame, capacity, "{\"questionCacheV1\":\"%ls:" CACHE_REVISION ":", instance);
    if (header <= 0) goto done;
    FillMemory(frame + header, CX_QC_MAX, 'B');
    CopyMemory(frame + header + CX_QC_MAX, "\"}", 3);
    ok = native_message(job, validOrigin, L"--parent-window=0", frame, (DWORD)strlen(frame),
                        "{\"questionCacheV1\":\"" CACHE_UPDATED ":\"}");
done:
    HeapFree(GetProcessHeap(), 0, frame);
    return ok;
}

static int check_cache_channel(HANDLE job, HANDLE otherJob, const WCHAR *instance, const char *authorize) {
    FIXTURE fixture = {0, 1};
    CX_ORDINARY_CHANNEL *channel = cx_oc_start(instance, extension, evaluate, &fixture);
    char read[192], bad[512];
    DWORD count;
    CHECK(channel != NULL);
    channel->cache = cache_exchange; /* As in open(), but never register a browser host. */
    CHECK(sprintf_s(read, sizeof(read), CACHE_READ, instance) > 0);
    count = (DWORD)strlen(read);
    CHECK(native_message(job, validOrigin, L"--parent-window=0", read, count, DENIED));
    CHECK(cx_ordinary_channel_attach_job(channel, job));
    CHECK(native_message(NULL, validOrigin, L"--parent-window=0", read, count, DENIED));
    CHECK(native_message(otherJob, validOrigin, L"--parent-window=0", read, count, DENIED));
    CHECK(native_message(job, wrongOrigin, L"--parent-window=0", read, count, DENIED));
    CHECK(native_message(job, validOrigin, L"--parent-window=bad", read, count, DENIED));
    CHECK(sprintf_s(bad, sizeof(bad), CACHE_READ, L"13572468-2468-4123-8abc-000000000000") > 0);
    CHECK(native_message(job, validOrigin, L"--parent-window=0", bad, count, DENIED));
    CHECK(native_message(job, validOrigin, L"--parent-window=0", read, count + 1, DENIED));
    CHECK(native_message(job, validOrigin, L"--parent-window=0", read, CX_QC_PACKET_MAX + 1, DENIED));
    CHECK(sprintf_s(bad, sizeof(bad), CACHE_READ, instance) > 0);
    bad[count - 4] = 'G'; /* Non-hex revision. */
    CHECK(native_message(job, validOrigin, L"--parent-window=0", bad, count, DENIED));
    CHECK(sprintf_s(bad, sizeof(bad), "{\"questionCacheV1\":\"%ls:" CX_QC_EMPTY ":012345678901234567890123456789012345678/\"}", instance) > 0);
    CHECK(native_message(job, validOrigin, L"--parent-window=0", bad, (DWORD)strlen(bad), DENIED));
    CHECK(cache_packet(job, instance, 39, FALSE));
    CHECK(cache_packet(job, instance, 41, FALSE));
    CHECK(cache_packet(job, instance, CX_QC_MAX + 4, FALSE));

    /* Duplicate fields, arbitrary fields and mixing the two protocols must
     * reach neither callback, regardless of which field appears first. */
    CHECK(sprintf_s(bad, sizeof(bad), "%.*s,%s", (int)count - 1, read, read + 1) > 0);
    CHECK(native_message(job, validOrigin, L"--parent-window=0", bad, (DWORD)strlen(bad), DENIED));
    CHECK(sprintf_s(bad, sizeof(bad), "%.*s,\"path\":\"fixture\"}", (int)count - 1, read) > 0);
    CHECK(native_message(job, validOrigin, L"--parent-window=0", bad, (DWORD)strlen(bad), DENIED));
    CHECK(sprintf_s(bad, sizeof(bad), "%.*s,%s", (int)count - 1, read, authorize + 1) > 0);
    CHECK(native_message(job, validOrigin, L"--parent-window=0", bad, (DWORD)strlen(bad), DENIED));
    CHECK(sprintf_s(bad, sizeof(bad), "%.*s,%s", (int)strlen(authorize) - 1, authorize, read + 1) > 0);
    CHECK(native_message(job, validOrigin, L"--parent-window=0", bad, (DWORD)strlen(bad), DENIED));
    CHECK(sprintf_s(bad, sizeof(bad), "%.*s,\"questionCacheV1\":\"\"}", (int)strlen(authorize) - 1, authorize) > 0);
    CHECK(native_message(job, validOrigin, L"--parent-window=0", bad, (DWORD)strlen(bad), DENIED));
    CHECK(fixture.calls == 0 && fixture.cacheCalls == 0);

    CHECK(native_message(job, validOrigin, L"--parent-window=0", authorize, (DWORD)strlen(authorize), ALLOWED));
    CHECK(fixture.calls == 1 && fixture.cacheCalls == 0);
    CHECK(cache_packet(job, instance, 0, TRUE));
    CHECK(cache_packet(job, instance, 40, TRUE));
    CHECK(cache_packet(job, instance, 65539, TRUE));
    CHECK(cache_packet(job, instance, CX_QC_MAX, TRUE));
    CHECK(fixture.calls == 1 && fixture.cacheCalls == 4);
    InterlockedExchange(&fixture.cacheMode, CACHE_DENY);
    CHECK(native_message(job, validOrigin, L"--parent-window=0", read, count, DENIED));
    InterlockedExchange(&fixture.cacheMode, CACHE_BAD_REPLY);
    CHECK(cache_packet(job, instance, 40, FALSE));
    CHECK(fixture.calls == 1 && fixture.cacheCalls == 6);
    InterlockedExchange(&fixture.cacheMode, CACHE_SNAPSHOT);
    CHECK(cache_snapshot(job, instance, read));
    CHECK(fixture.calls == 1 && fixture.cacheCalls == 8);
    InterlockedExchange(&fixture.allowed, 0);
    CHECK(native_message(job, validOrigin, L"--parent-window=0", authorize, (DWORD)strlen(authorize), DENIED));
    CHECK(fixture.calls == 2 && fixture.cacheCalls == 8);
    cx_ordinary_channel_close(channel);
    CHECK(native_message(job, validOrigin, L"--parent-window=0", read, count, DENIED));
    CHECK(fixture.calls == 2 && fixture.cacheCalls == 8);
    return 0;
}

static int registration_tests(HANDLE job, const WCHAR *instance, const char *valid) {
    const WCHAR *kinds[] = {L"edge", L"chrome"};
    const WCHAR *ids[] = {extension, L"lcmeenlnjihhjcjoakekikoaldigonac"};
    WCHAR root[MAX_PATH], path[MAX_PATH], value[MAX_PATH], key[128], error[128], origin[96];
    HKEY software, registered;
    FIXTURE fixture = {0, 1};
    CX_ORDINARY_CHANNEL *channel, *second;
    DWORD n = GetTempPathW(ARRAYSIZE(root), root), i;
    CHECK(n && n + 64 < ARRAYSIZE(root));
    CHECK(swprintf_s(root + n, ARRAYSIZE(root) - n, L"cx-owned-%ls", instance) > 0);
    CHECK(CreateDirectoryW(root, NULL));
    CHECK(swprintf_s(path, ARRAYSIZE(path), L"%ls\\hive", root) > 0);
    CHECK(RegLoadAppKeyW(path, &privateHive, KEY_ALL_ACCESS, REG_PROCESS_APPKEY, 0) == ERROR_SUCCESS);
    CHECK(RegCreateKeyExW(privateHive, L"Software", 0, NULL, REG_OPTION_VOLATILE,
        KEY_ALL_ACCESS, NULL, &software, NULL) == ERROR_SUCCESS);
    RegCloseKey(software);
    CHECK(RegCreateKeyExW(privateHive, cx_oc_edge_key, 0, NULL, REG_OPTION_NON_VOLATILE,
        KEY_CREATE_SUB_KEY | KEY_WOW64_32KEY, NULL, &software, NULL) == ERROR_CHILD_MUST_BE_VOLATILE);
    CHECK(!cx_ordinary_channel_open(instance, L"abc", L"edge", evaluate, NULL, &fixture, &channel, error, ARRAYSIZE(error)));
    CHECK(GetLastError() == ERROR_INVALID_DATA && !channel && wcsstr(error, L"标识"));
    CHECK(!cx_ordinary_channel_open(instance, extension, L"edge", evaluate, NULL, &fixture, &channel, error, ARRAYSIZE(error)));
    CHECK(GetLastError() == ERROR_PATH_NOT_FOUND && !channel && wcsstr(error, L"清单"));
    lstrcpyW(privateData, root);
    /* Exercise a profile where the old manifest path would exceed MAX_PATH. */
    n = (DWORD)lstrlenW(privateData);
    CHECK(n < 196);
    privateData[n++] = L'\\';
    while (n < 196) privateData[n++] = L'测';
    privateData[n] = 0;
    CHECK(CreateDirectoryW(privateData, NULL));
    refuseValue = TRUE;
    CHECK(!cx_ordinary_channel_open(instance, extension, L"edge", evaluate, NULL, &fixture, &channel, error, ARRAYSIZE(error)));
    CHECK(GetLastError() == ERROR_ACCESS_DENIED && !channel && wcsstr(error, L"Edge") && wcsstr(error, L"5")
        && !wcsstr(error, privateData) && !wcsstr(error, instance) && !wcsstr(error, extension));
    refuseValue = FALSE;
    for (i = 0; i < 4; ++i) {
        const WCHAR *id = ids[i / 2];
        HANDLE file;
        char contents[4096], expected[128];
        WCHAR otherOrigin[96];
        DWORD size = sizeof(value), type, bytes;
        CHECK(cx_ordinary_channel_open(instance, id, kinds[i % 2], evaluate, NULL, &fixture, &channel, error, ARRAYSIZE(error)));
        CHECK(!cx_ordinary_channel_open(instance, id, kinds[i % 2], evaluate, NULL, &fixture, &second, error, ARRAYSIZE(error)));
        CHECK(GetLastError() != ERROR_SUCCESS && !second && wcsstr(error, L"管道"));
        lstrcpyW(key, channel->key);
        CHECK(RegOpenKeyExW(privateHive, key, 0, KEY_QUERY_VALUE | KEY_WOW64_32KEY, &registered) == ERROR_SUCCESS);
        CHECK(RegQueryValueExW(registered, NULL, NULL, &type, (BYTE *)value, &size) == ERROR_SUCCESS
            && type == REG_SZ && !lstrcmpW(value, channel->manifest));
        RegCloseKey(registered);
        file = CreateFileW(value, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        CHECK(file != INVALID_HANDLE_VALUE && ReadFile(file, contents, sizeof(contents) - 1, &bytes, NULL));
        CloseHandle(file);
        contents[bytes] = 0;
        CHECK(swprintf_s(origin, ARRAYSIZE(origin), L"chrome-extension://%ls/", id) > 0);
        CHECK(sprintf_s(expected, sizeof(expected), "\"allowed_origins\":[\"%ls\"]}", origin) > 0);
        CHECK(strstr(contents, expected) && cx_ordinary_channel_attach_job(channel, job));
        CHECK(native_message(job, wrongOrigin, L"--parent-window=0", valid, (DWORD)strlen(valid), DENIED));
        CHECK(swprintf_s(otherOrigin, ARRAYSIZE(otherOrigin), L"chrome-extension://%ls/", ids[1 - i / 2]) > 0);
        CHECK(native_message(job, otherOrigin, L"--parent-window=0", valid, (DWORD)strlen(valid), DENIED));
        CHECK(native_message(job, origin, L"--parent-window=0", valid, (DWORD)strlen(valid), ALLOWED));
        cx_ordinary_channel_close(channel);
        CHECK(GetFileAttributesW(value) == INVALID_FILE_ATTRIBUTES);
        CHECK(RegOpenKeyExW(privateHive, key, 0, KEY_QUERY_VALUE | KEY_WOW64_32KEY, &registered) == ERROR_FILE_NOT_FOUND);
    }
    CHECK(fixture.calls == 4 && RemoveDirectoryW(privateData));
    RegCloseKey(privateHive);
    privateHive = NULL;
    DeleteFileW(path);
    lstrcatW(path, L".LOG1");
    DeleteFileW(path);
    path[lstrlenW(path) - 1] = L'2';
    DeleteFileW(path);
    RemoveDirectoryW(root);
    puts("PASS private volatile parent, long path, denied registration and retry, Edge/Chrome exact test and store IDs");
    return 0;
}

int wmain(void) {
    int brokerExit = 2;
    FIXTURE fixture = {0, 1};
    CX_ORDINARY_CHANNEL *channel;
    HANDLE job, otherJob, nonJob;
    ULONGLONG closing;
    WCHAR instance[37];
    char valid[160], whitespace[160], extra[160], duplicate[160], wrongScope[160], cacheRead[192];
    if (cx_ordinary_channel_broker(&brokerExit)) return brokerExit;

    CHECK(sizeof(void *) == 4);
    CHECK(swprintf_s(instance, ARRAYSIZE(instance), L"13572468-2468-4123-8abc-%08lx%04lx",
                     GetCurrentProcessId(), GetTickCount() & 0xffffUL) == 36);
    CHECK(sprintf_s(valid, sizeof(valid), "{\"op\":\"authorize\",\"instance\":\"%ls\"}", instance) > 0);
    CHECK(sprintf_s(whitespace, sizeof(whitespace), " { \"instance\" : \"%ls\", \r\n \"op\" : \"authorize\" }\n", instance) > 0);
    CHECK(sprintf_s(extra, sizeof(extra), "{\"op\":\"authorize\",\"instance\":\"%ls\",\"credential\":\"fixture\"}", instance) > 0);
    CHECK(sprintf_s(duplicate, sizeof(duplicate), "{\"op\":\"authorize\",\"instance\":\"%ls\",\"op\":\"authorize\"}", instance) > 0);
    CHECK(sprintf_s(wrongScope, sizeof(wrongScope), "{\"op\":\"authorize\",\"instance\":\"13572468-2468-4123-8abc-000000000000\"}") > 0);
    job = CreateJobObjectW(NULL, NULL);
    otherJob = CreateJobObjectW(NULL, NULL);
    nonJob = CreateEventW(NULL, TRUE, FALSE, NULL);
    CHECK(job && otherJob && nonJob);
    CHECK(!cx_oc_start(L"../../../outside", extension, evaluate, &fixture));
    CHECK(!cx_oc_start(instance, L"abc", evaluate, &fixture));
    channel = cx_oc_start(instance, extension, evaluate, &fixture);
    CHECK(channel != NULL);
    CHECK(wcsncmp(cx_ordinary_channel_name(channel), L"org.cxplus.ordinary_", 20) == 0);
    CHECK(!cx_oc_start(instance, extension, evaluate, &fixture));

    CHECK(native_message(job, validOrigin, L"--parent-window=0", valid, (DWORD)strlen(valid), DENIED));
    CHECK(fixture.calls == 0);
    CHECK(!cx_ordinary_channel_attach_job(channel, nonJob));
    CloseHandle(nonJob);
    CHECK(cx_ordinary_channel_attach_job(channel, job));
    CHECK(!cx_ordinary_channel_attach_job(channel, otherJob));
    CHECK(sprintf_s(cacheRead, sizeof(cacheRead), CACHE_READ, instance) > 0);
    CHECK(native_message(job, validOrigin, L"--parent-window=0", cacheRead, (DWORD)strlen(cacheRead), DENIED));
    CHECK(fixture.calls == 0 && fixture.cacheCalls == 0);
    CHECK(native_message(NULL, validOrigin, L"--parent-window=0", valid, (DWORD)strlen(valid), DENIED));
    CHECK(native_message(otherJob, validOrigin, L"--parent-window=0", valid, (DWORD)strlen(valid), DENIED));
    CHECK(native_message(job, wrongOrigin, L"--parent-window=0", valid, (DWORD)strlen(valid), DENIED));
    CHECK(native_message(job, validOrigin, L"--parent-window=invalid", valid, (DWORD)strlen(valid), DENIED));
    CHECK(native_message(job, validOrigin, L"--parent-window=0", extra, (DWORD)strlen(extra), DENIED));
    CHECK(native_message(job, validOrigin, L"--parent-window=0", duplicate, (DWORD)strlen(duplicate), DENIED));
    CHECK(native_message(job, validOrigin, L"--parent-window=0", wrongScope, (DWORD)strlen(wrongScope), DENIED));
    CHECK(native_message(job, validOrigin, L"--parent-window=0", valid, (DWORD)strlen(valid) + 4, DENIED));
    CHECK(native_message(job, validOrigin, L"--parent-window=0", valid, 300, DENIED));
    CHECK(fixture.calls == 0);

    CHECK(native_message(job, validOrigin, L"--parent-window=0", valid, (DWORD)strlen(valid), ALLOWED));
    CHECK(fixture.calls == 1);
    CHECK(native_message(job, validOrigin, L"--parent-window=0", whitespace, (DWORD)strlen(whitespace), ALLOWED));
    CHECK(fixture.calls == 2);
    InterlockedExchange(&fixture.allowed, 0);
    CHECK(native_message(job, validOrigin, L"--parent-window=0", valid, (DWORD)strlen(valid), DENIED));
    CHECK(fixture.calls == 3);

    closing = GetTickCount64();
    cx_ordinary_channel_close(channel);
    CHECK(GetTickCount64() - closing < 2000);
    CHECK(native_message(job, validOrigin, L"--parent-window=0", valid, (DWORD)strlen(valid), DENIED));
    CHECK(fixture.calls == 3);
    CHECK(check_cache_channel(job, otherJob, instance, valid) == 0);
    CHECK(registration_tests(job, instance, valid) == 0);
    CloseHandle(otherJob);
    CloseHandle(job);
    puts("PASS ordinary result channel: trusted x86 process/job, strict allow/deny, wrong job/origin/frame rejected, scoped close");
    printf("PASS independent cache channel: 0, 40, 65539, %lu bytes both ways, invalid and mixed frames rejected\n", CX_QC_MAX);
    return 0;
}
