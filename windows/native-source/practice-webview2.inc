/* Optional in-app simulation page backed by WebView2 Runtime.
   Nothing in this file is imported or loaded at host startup. The main host
   keeps working without WebView2; the loader and runtime are prepared only
   after the user opens the simulation page. */
#ifndef CX_PRACTICE_WEBVIEW2_INC
#define CX_PRACTICE_WEBVIEW2_INC

#include <objbase.h>
#include <winhttp.h>
#include "resource.h"

#define CX_WV2_RUNTIME_KEY L"Software\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}"
#define CX_WV2_RUNTIME_KEY_WOW L"Software\\WOW6432Node\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}"
#define CX_WV2_BOOTSTRAPPER_URL L"https://go.microsoft.com/fwlink/p/?LinkId=2124703"
#define CX_WV2_BOOTSTRAPPER_HOST L"go.microsoft.com"
#define CX_WV2_BOOTSTRAPPER_PATH L"/fwlink/p/?LinkId=2124703"
#define CX_WV2_SIM_CLASS L"CXPlusPracticeWebView"
static BOOL cx_wv2_version_ok(const WCHAR *version) {
    int digits = 0, dots = 0, i;
    BOOL nonzero = FALSE;
    if (!version || !version[0]) return FALSE;
    for (i = 0; version[i]; ++i) {
        WCHAR c = version[i];
        if (c >= L'0' && c <= L'9') {
            if (c != L'0') nonzero = TRUE;
            ++digits;
        } else if (c == L'.') {
            if (!digits || ++dots > 4) return FALSE;
            digits = 0;
        } else return FALSE;
    }
    return digits != 0 && nonzero;
}

static BOOL cx_wv2_registry_version(HKEY root, const WCHAR *subkey, REGSAM view,
    WCHAR *version, DWORD cap) {
    HKEY key;
    WCHAR value[80];
    DWORD type = 0, bytes = (DWORD)sizeof(value) - sizeof(WCHAR), i;
    LONG status;
    if (RegOpenKeyExW(root, subkey, 0, KEY_QUERY_VALUE | view, &key) != ERROR_SUCCESS) return FALSE;
    status = RegQueryValueExW(key, L"pv", NULL, &type, (BYTE *)value, &bytes);
    RegCloseKey(key);
    if (status != ERROR_SUCCESS || type != REG_SZ || bytes >= sizeof(value) || (bytes % sizeof(WCHAR))) return FALSE;
    value[bytes / sizeof(WCHAR)] = 0;
    for (i = 0; i <= bytes / sizeof(WCHAR); ++i) if (value[i] == L' ' || value[i] == L'\t') return FALSE;
    if (!cx_wv2_version_ok(value)) return FALSE;
    if (version && cap) lstrcpynW(version, value, (int)cap);
    return TRUE;
}

/* The official detection contract: HKLM (WOW6432Node on 64-bit Windows) and
   HKCU EdgeUpdate client key for the WebView2 Runtime product. */
static BOOL cx_wv2_runtime_version(WCHAR *version, DWORD cap) {
    if (version && cap) version[0] = 0;
    if (cx_wv2_registry_version(HKEY_CURRENT_USER, CX_WV2_RUNTIME_KEY, 0, version, cap)) return TRUE;
    if (cx_wv2_registry_version(HKEY_LOCAL_MACHINE, CX_WV2_RUNTIME_KEY, KEY_WOW64_32KEY, version, cap)) return TRUE;
    if (cx_wv2_registry_version(HKEY_LOCAL_MACHINE, CX_WV2_RUNTIME_KEY, 0, version, cap)) return TRUE;
    if (cx_wv2_registry_version(HKEY_LOCAL_MACHINE, CX_WV2_RUNTIME_KEY_WOW, 0, version, cap)) return TRUE;
    return FALSE;
}

static BOOL cx_wv2_runtime_installed(void) { return cx_wv2_runtime_version(NULL, 0); }

static BOOL cx_wv2_write_all(HANDLE file, const BYTE *data, DWORD size) {
    while (size) {
        DWORD written = 0;
        if (!WriteFile(file, data, size, &written, NULL) || !written) return FALSE;
        data += written; size -= written;
    }
    return TRUE;
}

/* Download Microsoft's Evergreen Bootstrapper on demand with WinHTTP. The
   bootstrap endpoint is a fixed Microsoft HTTPS URL; WinHTTP follows the
   HTTPS-to-HTTPS redirect and refuses HTTPS-to-HTTP downgrade. */
static BOOL cx_wv2_download_bootstrapper(const WCHAR *destination, HANDLE cancel,
    WCHAR *error, DWORD errorCap) {
    typedef HINTERNET (WINAPI *WV2_OPEN)(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD);
    typedef HINTERNET (WINAPI *WV2_CONNECT)(HINTERNET, LPCWSTR, INTERNET_PORT, DWORD);
    typedef HINTERNET (WINAPI *WV2_OPEN_REQUEST)(HINTERNET, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR *, DWORD);
    typedef BOOL (WINAPI *WV2_SEND)(HINTERNET, LPCWSTR, DWORD, LPVOID, DWORD, DWORD, DWORD_PTR);
    typedef BOOL (WINAPI *WV2_RECEIVE)(HINTERNET, LPVOID);
    typedef BOOL (WINAPI *WV2_QUERY_HEADERS)(HINTERNET, DWORD, LPCWSTR, LPVOID, LPDWORD, LPDWORD);
    typedef BOOL (WINAPI *WV2_READ)(HINTERNET, LPVOID, DWORD, LPDWORD);
    typedef BOOL (WINAPI *WV2_CLOSE)(HINTERNET);
    typedef BOOL (WINAPI *WV2_TIMEOUTS)(HINTERNET, int, int, int, int);
    HMODULE library = NULL;
    WV2_OPEN open = NULL; WV2_CONNECT connect = NULL; WV2_OPEN_REQUEST openRequest = NULL;
    WV2_SEND send = NULL; WV2_RECEIVE receive = NULL; WV2_QUERY_HEADERS queryHeaders = NULL;
    WV2_READ read = NULL; WV2_CLOSE close = NULL; WV2_TIMEOUTS timeouts = NULL;
    HINTERNET session = NULL, connection = NULL, request = NULL;
    HANDLE file = INVALID_HANDLE_VALUE;
    BYTE buffer[16384];
    DWORD status = 0, statusSize = sizeof(status), total = 0, got = 0;
    BOOL ok = FALSE;
    if (!destination || !destination[0]) return FALSE;
    if (error && errorCap) error[0] = 0;
    library = LoadLibraryW(L"winhttp.dll");
    if (!library) goto done;
    open = (WV2_OPEN)(void *)GetProcAddress(library, "WinHttpOpen");
    connect = (WV2_CONNECT)(void *)GetProcAddress(library, "WinHttpConnect");
    openRequest = (WV2_OPEN_REQUEST)(void *)GetProcAddress(library, "WinHttpOpenRequest");
    send = (WV2_SEND)(void *)GetProcAddress(library, "WinHttpSendRequest");
    receive = (WV2_RECEIVE)(void *)GetProcAddress(library, "WinHttpReceiveResponse");
    queryHeaders = (WV2_QUERY_HEADERS)(void *)GetProcAddress(library, "WinHttpQueryHeaders");
    read = (WV2_READ)(void *)GetProcAddress(library, "WinHttpReadData");
    close = (WV2_CLOSE)(void *)GetProcAddress(library, "WinHttpCloseHandle");
    timeouts = (WV2_TIMEOUTS)(void *)GetProcAddress(library, "WinHttpSetTimeouts");
    if (!open || !connect || !openRequest || !send || !receive || !queryHeaders || !read || !close) goto done;
    session = open(L"CXPlus-WebView2-Bootstrapper/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) goto done;
    if (timeouts) timeouts(session, 15000, 15000, 30000, 30000);
    connection = connect(session, CX_WV2_BOOTSTRAPPER_HOST, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!connection) goto done;
    request = openRequest(connection, L"GET", CX_WV2_BOOTSTRAPPER_PATH, NULL,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!request) goto done;
    if (cancel && WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0) goto done;
    if (!send(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) goto done;
    if (!receive(request, NULL)) goto done;
    if (!queryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, NULL) || status != 200) goto done;
    file = CreateFileW(destination, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) goto done;
    for (;;) {
        if (cancel && WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0) goto done;
        got = 0;
        if (!read(request, buffer, sizeof(buffer), &got)) goto done;
        if (!got) break;
        total += got;
        if (total > 32UL * 1024UL * 1024UL || !cx_wv2_write_all(file, buffer, got)) goto done;
    }
    if (!total) goto done;
    ok = TRUE;
done:
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (request) close(request);
    if (connection) close(connection);
    if (session) close(session);
    if (library) FreeLibrary(library);
    if (!ok) {
        if (destination && destination[0]) DeleteFileW(destination);
        if (error && errorCap) lstrcpynW(error, L"无法下载 WebView2 Runtime 安装程序，请检查网络后重试。", (int)errorCap);
    }
    return ok;
}

static BOOL cx_wv2_cache_root(const WCHAR *preferred, WCHAR *out, DWORD cap);

/* Install the Evergreen Runtime only when the registry says it is absent.
   The bootstrapper itself selects the device architecture and installs the
   current Evergreen Runtime. */
static BOOL cx_wv2_ensure_runtime(HANDLE cancel, const WCHAR *preferredRoot,
    WCHAR *error, DWORD errorCap) {
    WCHAR temp[MAX_PATH], setup[MAX_PATH + 64], command[MAX_PATH + 96];
    DWORD length, exitCode = 0;
    STARTUPINFOW start;
    PROCESS_INFORMATION process;
    BOOL ok = FALSE;
    if (error && errorCap) error[0] = 0;
    if (cx_wv2_runtime_installed()) return TRUE;
    if (!cx_wv2_cache_root(preferredRoot, temp, ARRAYSIZE(temp))) {
        length = GetTempPathW(MAX_PATH - 40, temp);
        if (!length || length >= MAX_PATH - 40) {
            if (error && errorCap) lstrcpynW(error, L"无法确定临时目录，未能准备 WebView2 Runtime。", (int)errorCap);
            return FALSE;
        }
        while (length && (temp[length - 1] == L'\\' || temp[length - 1] == L'/')) temp[--length] = 0;
    }
    wsprintfW(setup, L"%s\\cxplus-webview2-%lu.exe", temp, (unsigned long)GetCurrentProcessId());
    DeleteFileW(setup);
    if (!cx_wv2_download_bootstrapper(setup, cancel, error, errorCap)) return FALSE;
    lstrcpyW(command, L"\"");
    lstrcatW(command, setup);
    lstrcatW(command, L"\" /silent /install");
    ZeroMemory(&start, sizeof(start)); ZeroMemory(&process, sizeof(process));
    start.cb = sizeof(start);
    if (!CreateProcessW(setup, command, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &start, &process)) {
        DeleteFileW(setup);
        if (error && errorCap) lstrcpynW(error, L"无法启动 WebView2 Runtime 安装程序，请稍后重试。", (int)errorCap);
        return FALSE;
    }
    for (;;) {
        DWORD wait = WaitForSingleObject(process.hProcess, 500);
        if (wait == WAIT_OBJECT_0) { ok = TRUE; break; }
        if (wait == WAIT_FAILED) break;
        if (cancel && WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0) {
            TerminateProcess(process.hProcess, 1);
            WaitForSingleObject(process.hProcess, 5000);
            break;
        }
    }
    if (ok) GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
    DeleteFileW(setup);
    if (cancel && WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0) {
        if (error && errorCap) lstrcpynW(error, L"已取消准备 WebView2 Runtime。", (int)errorCap);
        return FALSE;
    }
    if (!cx_wv2_runtime_installed()) {
        if (error && errorCap)
            lstrcpynW(error, ok ? L"WebView2 Runtime 安装未完成，请稍后重试。" : L"WebView2 Runtime 安装未完成，请检查网络后重试。", (int)errorCap);
        return FALSE;
    }
    return TRUE;
}

static HMODULE cx_wv2_loader;

static BOOL cx_wv2_local_base(WCHAR *base, DWORD cap) {
    DWORD length;
    if (!base || cap < 32) return FALSE;
    base[0] = 0;
    length = GetEnvironmentVariableW(L"LOCALAPPDATA", base, cap - 1);
    if (!length || length >= cap - 1) {
        if (SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA | CSIDL_FLAG_CREATE, NULL,
            SHGFP_TYPE_CURRENT, base) != S_OK) {
            base[0] = 0;
            length = GetTempPathW(cap - 1, base);
            if (!length || length >= cap - 1) { base[0] = 0; return FALSE; }
        } else length = (DWORD)lstrlenW(base);
    }
    while (length && (base[length - 1] == L'\\' || base[length - 1] == L'/')) base[--length] = 0;
    return length != 0;
}

static BOOL cx_wv2_prepare_directory(const WCHAR *path) {
    int result;
    if (!path || !path[0]) return FALSE;
    result = SHCreateDirectoryExW(NULL, path, NULL);
    return result == ERROR_SUCCESS || result == ERROR_ALREADY_EXISTS || result == ERROR_FILE_EXISTS;
}

static BOOL cx_wv2_probe_directory(const WCHAR *path) {
    WCHAR probe[MAX_PATH + 192];
    HANDLE file;
    if (!path || !path[0] || (DWORD)lstrlenW(path) + 48 >= ARRAYSIZE(probe)) return FALSE;
    wsprintfW(probe, L"%s\\cxplus-probe-%lu.tmp", path, (unsigned long)GetCurrentProcessId());
    file = CreateFileW(probe, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
        FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    CloseHandle(file);
    DeleteFileW(probe);
    return TRUE;
}

static BOOL cx_wv2_try_cache_root(const WCHAR *path, WCHAR *out, DWORD cap) {
    if (!out || cap < 32 || !cx_wv2_prepare_directory(path) || !cx_wv2_probe_directory(path)) return FALSE;
    if ((DWORD)lstrlenW(path) >= cap) return FALSE;
    lstrcpyW(out, path);
    return TRUE;
}

/* Prefer the configured data directory next to the EXE (portable and
   sandbox-writable), then the user profile, then the temp directory. */
static BOOL cx_wv2_cache_root(const WCHAR *preferred, WCHAR *out, DWORD cap) {
    WCHAR candidate[MAX_PATH + 160], base[MAX_PATH];
    DWORD length;
    if (!out || cap < 32) return FALSE;
    out[0] = 0;
    if (preferred && preferred[0] && (DWORD)lstrlenW(preferred) + 24 < ARRAYSIZE(candidate)) {
        wsprintfW(candidate, L"%s\\webview2", preferred);
        if (cx_wv2_try_cache_root(candidate, out, cap)) return TRUE;
    }
    if (cx_wv2_local_base(base, ARRAYSIZE(base)) && (DWORD)lstrlenW(base) + 32 < ARRAYSIZE(candidate)) {
        wsprintfW(candidate, L"%s\\CXPlus\\WebView2", base);
        if (cx_wv2_try_cache_root(candidate, out, cap)) return TRUE;
    }
    length = GetTempPathW(MAX_PATH - 64, base);
    if (length && length < MAX_PATH - 64) {
        while (length && (base[length - 1] == L'\\' || base[length - 1] == L'/')) base[--length] = 0;
        if (length && (DWORD)length + 32 < ARRAYSIZE(candidate)) {
            wsprintfW(candidate, L"%s\\CXPlus\\WebView2", base);
            if (cx_wv2_try_cache_root(candidate, out, cap)) return TRUE;
        }
    }
    return FALSE;
}

/* Extract the redistributable x86 loader only when the simulation window is
   actually requested, then keep it loaded for this process. */
static HMODULE cx_wv2_load_loader(const WCHAR *root, WCHAR *error, DWORD errorCap) {
    HRSRC resource;
    HGLOBAL loaded;
    const BYTE *source;
    DWORD size, lastError;
    WCHAR path[MAX_PATH + 192];
    HANDLE file;
    HMODULE module;
    if (cx_wv2_loader) return cx_wv2_loader;
    resource = FindResourceW(NULL, MAKEINTRESOURCEW(CX_RESOURCE_WEBVIEW2_LOADER), RT_RCDATA);
    loaded = resource ? LoadResource(NULL, resource) : NULL;
    source = loaded ? (const BYTE *)LockResource(loaded) : NULL;
    size = resource ? SizeofResource(NULL, resource) : 0;
    if (!source || !size) {
        if (error && errorCap) lstrcpynW(error, L"程序中缺少模拟页组件，请重新获取完整版本。", (int)errorCap);
        return NULL;
    }
    if (!root || !root[0] || (DWORD)lstrlenW(root) + 48 >= ARRAYSIZE(path)) {
        if (error && errorCap) lstrcpynW(error, L"无法确定模拟页组件目录。", (int)errorCap);
        return NULL;
    }
    wsprintfW(path, L"%s\\WebView2Loader.x86.dll", root);
    SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
    file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        wsprintfW(path, L"%s\\WebView2Loader-%lu.x86.dll", root, (unsigned long)GetCurrentProcessId());
        file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    }
    if (file == INVALID_HANDLE_VALUE || !cx_wv2_write_all(file, source, size)) {
        lastError = GetLastError();
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        if (error && errorCap) wsprintfW(error, L"无法写入模拟页组件文件（Windows 错误 %lu）。", (unsigned long)lastError);
        return NULL;
    }
    CloseHandle(file);
    module = LoadLibraryW(path);
    if (!module) {
        lastError = GetLastError();
        if (error && errorCap) wsprintfW(error, L"无法加载 WebView2 组件（Windows 错误 %lu）。", (unsigned long)lastError);
        return NULL;
    }
    cx_wv2_loader = module;
    return module;
}

typedef struct CX_SIM_WINDOW CX_SIM_WINDOW;
typedef struct CX_WV2_HANDLER {
    void **vtbl;
    LONG refs;
    CX_SIM_WINDOW *sim;
    int kind; /* 1: environment ready, 2: controller ready */
} CX_WV2_HANDLER;

struct CX_SIM_WINDOW {
    LONG refs, pageId;
    HWND window, owner;
    BOOL closing, comReady;
    void *controller, *webview;
    WCHAR url[64];
    WCHAR userData[MAX_PATH + 64];
};

static void cx_wv2_sim_addref(CX_SIM_WINDOW *sim) { if (sim) InterlockedIncrement(&sim->refs); }
static void cx_wv2_sim_release(CX_SIM_WINDOW *sim) {
    if (!sim) return;
    if (InterlockedDecrement(&sim->refs) != 0) return;
    if (sim->webview) {
        ((ULONG (STDMETHODCALLTYPE *)(void *))(((void ***)sim->webview)[0][2]))(sim->webview);
        sim->webview = NULL;
    }
    if (sim->controller) {
        ((ULONG (STDMETHODCALLTYPE *)(void *))(((void ***)sim->controller)[0][2]))(sim->controller);
        sim->controller = NULL;
    }
    if (sim->comReady) CoUninitialize();
    HeapFree(GetProcessHeap(), 0, sim);
}

static BOOL cx_wv2_is_iunknown(REFIID riid) {
    return riid && riid->Data1 == 0 && riid->Data2 == 0 && riid->Data3 == 0xC000
        && riid->Data4[0] == 0x00 && riid->Data4[1] == 0x00 && riid->Data4[2] == 0x00
        && riid->Data4[3] == 0x00 && riid->Data4[4] == 0x00 && riid->Data4[5] == 0x00
        && riid->Data4[6] == 0x00 && riid->Data4[7] == 0x46;
}

static HRESULT STDMETHODCALLTYPE cx_wv2_handler_qi(CX_WV2_HANDLER *self, REFIID riid, void **out) {
    if (!out) return E_POINTER;
    *out = NULL;
    if (cx_wv2_is_iunknown(riid)) {
        *out = self;
        InterlockedIncrement(&self->refs);
        return S_OK;
    }
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE cx_wv2_handler_addref(CX_WV2_HANDLER *self) {
    return (ULONG)InterlockedIncrement(&self->refs);
}
static ULONG STDMETHODCALLTYPE cx_wv2_handler_release(CX_WV2_HANDLER *self) {
    ULONG remaining = (ULONG)InterlockedDecrement(&self->refs);
    if (!remaining) {
        CX_SIM_WINDOW *sim = self->sim;
        HeapFree(GetProcessHeap(), 0, self);
        cx_wv2_sim_release(sim);
    }
    return remaining;
}
static HRESULT STDMETHODCALLTYPE cx_wv2_handler_invoke(CX_WV2_HANDLER *self, HRESULT result, void *object);
static void *cx_wv2_handler_vtable[] = {
    (void *)cx_wv2_handler_qi, (void *)cx_wv2_handler_addref,
    (void *)cx_wv2_handler_release, (void *)cx_wv2_handler_invoke
};

static CX_WV2_HANDLER *cx_wv2_handler_create(CX_SIM_WINDOW *sim, int kind) {
    CX_WV2_HANDLER *handler = (CX_WV2_HANDLER *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*handler));
    if (!handler) return NULL;
    handler->vtbl = cx_wv2_handler_vtable;
    handler->refs = 1;
    handler->sim = sim;
    handler->kind = kind;
    cx_wv2_sim_addref(sim);
    return handler;
}

static HRESULT cx_wv2_env_create_controller(void *environment, HWND parent, void *handler) {
    typedef HRESULT (STDMETHODCALLTYPE *FN)(void *, HWND, void *);
    return ((FN)(((void ***)environment)[0][3]))(environment, parent, handler);
}
static HRESULT cx_wv2_controller_set_visible(void *controller, BOOL visible) {
    typedef HRESULT (STDMETHODCALLTYPE *FN)(void *, BOOL);
    return ((FN)(((void ***)controller)[0][4]))(controller, visible);
}
static HRESULT cx_wv2_controller_set_bounds(void *controller, RECT bounds) {
    typedef HRESULT (STDMETHODCALLTYPE *FN)(void *, RECT);
    return ((FN)(((void ***)controller)[0][6]))(controller, bounds);
}
static HRESULT cx_wv2_controller_close(void *controller) {
    typedef HRESULT (STDMETHODCALLTYPE *FN)(void *);
    return ((FN)(((void ***)controller)[0][24]))(controller);
}
static HRESULT cx_wv2_controller_core(void *controller, void **webview) {
    typedef HRESULT (STDMETHODCALLTYPE *FN)(void *, void **);
    return ((FN)(((void ***)controller)[0][25]))(controller, webview);
}
static HRESULT cx_wv2_webview_navigate(void *webview, const WCHAR *url) {
    typedef HRESULT (STDMETHODCALLTYPE *FN)(void *, const WCHAR *);
    return ((FN)(((void ***)webview)[0][5]))(webview, url);
}
static void cx_wv2_webview_release(void *webview) {
    ((ULONG (STDMETHODCALLTYPE *)(void *))(((void ***)webview)[0][2]))(webview);
}
static void cx_wv2_controller_release(void *controller) {
    ((ULONG (STDMETHODCALLTYPE *)(void *))(((void ***)controller)[0][2]))(controller);
}
static void cx_wv2_controller_addref(void *controller) {
    ((ULONG (STDMETHODCALLTYPE *)(void *))(((void ***)controller)[0][1]))(controller);
}

static void cx_wv2_sim_bounds(CX_SIM_WINDOW *sim) {
    RECT bounds;
    if (!sim || !sim->window || !sim->controller) return;
    if (!GetClientRect(sim->window, &bounds)) return;
    cx_wv2_controller_set_bounds(sim->controller, bounds);
}

static void cx_wv2_async_fail(CX_SIM_WINDOW *sim, const WCHAR *message) {
    if (!sim || !sim->window || sim->closing) return;
    MessageBoxW(sim->window, message, L"模拟页启动失败", MB_OK | MB_ICONWARNING);
    if (sim->window) DestroyWindow(sim->window);
}

static HRESULT STDMETHODCALLTYPE cx_wv2_handler_invoke(CX_WV2_HANDLER *self, HRESULT result, void *object) {
    CX_SIM_WINDOW *sim = self ? self->sim : NULL;
    HRESULT status;
    if (!sim || !sim->window || sim->closing) return S_OK;
    if (FAILED(result) || !object) {
        cx_wv2_async_fail(sim, self->kind == 1
            ? L"无法启动 WebView2 环境，请确认 WebView2 Runtime 已正确安装。"
            : L"无法创建模拟页视图，请稍后重试。");
        return S_OK;
    }
    if (self->kind == 1) {
        CX_WV2_HANDLER *next = cx_wv2_handler_create(sim, 2);
        if (!next) { cx_wv2_async_fail(sim, L"模拟页内存不足，无法继续。"); return S_OK; }
        status = cx_wv2_env_create_controller(object, sim->window, next);
        cx_wv2_handler_release(next);
        if (FAILED(status)) cx_wv2_async_fail(sim, L"无法创建模拟页视图，请稍后重试。");
        return S_OK;
    }
    sim->controller = object;
    cx_wv2_controller_addref(sim->controller);
    if (FAILED(cx_wv2_controller_core(sim->controller, &sim->webview)) || !sim->webview) {
        sim->webview = NULL;
        cx_wv2_controller_close(sim->controller);
        cx_wv2_controller_release(sim->controller);
        sim->controller = NULL;
        cx_wv2_async_fail(sim, L"无法初始化模拟页视图，请稍后重试。");
        return S_OK;
    }
    cx_wv2_controller_set_visible(sim->controller, TRUE);
    cx_wv2_sim_bounds(sim);
    if (FAILED(cx_wv2_webview_navigate(sim->webview, sim->url)))
        cx_wv2_async_fail(sim, L"无法打开本地模拟页。");
    return S_OK;
}

static void cx_wv2_cleanup_window(CX_SIM_WINDOW *sim) {
    LONG pageId = 0;
    HWND owner;
    if (!sim) return;
    owner = sim->owner;
    sim->closing = TRUE;
    if (sim->webview) { cx_wv2_webview_release(sim->webview); sim->webview = NULL; }
    if (sim->controller) {
        cx_wv2_controller_close(sim->controller);
        cx_wv2_controller_release(sim->controller);
        sim->controller = NULL;
    }
    pageId = sim->pageId;
    sim->window = NULL;
    /* The home window owns the loopback page and stops it when it receives
       this notification. This window only owns the WebView2 view. */
    if (owner && pageId) PostMessageW(owner, HOME_SIM_WINDOW_CLOSED, (WPARAM)pageId, 0);
    cx_wv2_sim_release(sim); /* drop the window reference */
}

static LRESULT CALLBACK cx_wv2_sim_proc(HWND window, UINT message, WPARAM wp, LPARAM lp) {
    CX_SIM_WINDOW *sim = (CX_SIM_WINDOW *)GetWindowLongPtrW(window, GWLP_USERDATA);
    if (message == WM_NCCREATE) {
        sim = (CX_SIM_WINDOW *)((CREATESTRUCTW *)lp)->lpCreateParams;
        sim->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, (LONG_PTR)sim);
    }
    if (!sim) return DefWindowProcW(window, message, wp, lp);
    if (message == WM_SIZE) {
        if (wp != SIZE_MINIMIZED) cx_wv2_sim_bounds(sim);
        return 0;
    }
    if (message == WM_SETFOCUS) {
        if (sim->controller) {
            typedef HRESULT (STDMETHODCALLTYPE *FN)(void *, int);
            ((FN)(((void ***)sim->controller)[0][12]))(sim->controller, 0);
        }
        return 0;
    }
    if (message == WM_CLOSE) { DestroyWindow(window); return 0; }
    if (message == WM_DESTROY) {
        cx_wv2_cleanup_window(sim);
        return 0;
    }
    if (message == WM_NCDESTROY) {
        SetWindowLongPtrW(window, GWLP_USERDATA, 0);
    }
    return DefWindowProcW(window, message, wp, lp);
}

static BOOL cx_wv2_register_window_class(void) {
    static BOOL registered;
    WNDCLASSW wc;
    if (registered) return TRUE;
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = cx_wv2_sim_proc;
    wc.hInstance = home_instance ? home_instance : GetModuleHandleW(NULL);
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(CX_RESOURCE_APP_ICON));
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = CX_WV2_SIM_CLASS;
    if (!RegisterClassW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return FALSE;
    registered = TRUE;
    return TRUE;
}

/* Returns an owned top-level window (owned by the home window) with WebView2
   filling its client area. The page server is stopped when this window is
   destroyed; on failure before return the caller still owns page. */
static CX_SIM_WINDOW *cx_sim_window_open(HWND owner, CX_PRACTICE_PAGE *page,
    const WCHAR *preferredRoot, HWND *windowOut, WCHAR *error, DWORD errorCap) {
    typedef HRESULT (STDAPICALLTYPE *CREATE_ENV)(LPCWSTR, LPCWSTR, void *, void *);
    WCHAR cacheRoot[MAX_PATH + 192];
    CX_SIM_WINDOW *sim;
    CX_WV2_HANDLER *handler;
    HMODULE loader;
    CREATE_ENV createEnvironment;
    HRESULT hr;
    MONITORINFO monitor;
    RECT frame;
    int width, height, x, y;
    if (windowOut) *windowOut = NULL;
    if (error && errorCap) error[0] = 0;
    if (!owner || !page || !page->url[0]) {
        if (error && errorCap) lstrcpynW(error, L"模拟页参数无效。", (int)errorCap);
        return NULL;
    }
    if (!cx_wv2_runtime_installed()) {
        if (error && errorCap) lstrcpynW(error, L"当前缺少 WebView2 Runtime，未能打开模拟页。", (int)errorCap);
        return NULL;
    }
    if (!cx_wv2_cache_root(preferredRoot, cacheRoot, ARRAYSIZE(cacheRoot))) {
        if (error && errorCap) lstrcpynW(error, L"无法创建可写的模拟页缓存目录。", (int)errorCap);
        return NULL;
    }
    loader = cx_wv2_load_loader(cacheRoot, error, errorCap);
    if (!loader) return NULL;
    createEnvironment = (CREATE_ENV)(void *)GetProcAddress(loader, "CreateCoreWebView2EnvironmentWithOptions");
    if (!createEnvironment) {
        if (error && errorCap) lstrcpynW(error, L"WebView2 组件不完整，未能打开模拟页。", (int)errorCap);
        return NULL;
    }
    if (!cx_wv2_register_window_class()) {
        if (error && errorCap) lstrcpynW(error, L"无法注册模拟页窗口。", (int)errorCap);
        return NULL;
    }
    sim = (CX_SIM_WINDOW *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*sim));
    if (!sim) { if (error && errorCap) lstrcpynW(error, L"模拟页内存不足。", (int)errorCap); return NULL; }
    sim->refs = 1; sim->owner = owner; sim->pageId = page->id;
    lstrcpynW(sim->url, page->url, ARRAYSIZE(sim->url));
    sim->userData[0] = 0;
    if ((DWORD)lstrlenW(cacheRoot) + 16 < ARRAYSIZE(sim->userData)) {
        lstrcpyW(sim->userData, cacheRoot);
        lstrcatW(sim->userData, L"\\UserData");
        if (!cx_wv2_prepare_directory(sim->userData)) sim->userData[0] = 0;
    }
    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) {
        HeapFree(GetProcessHeap(), 0, sim);
        if (error && errorCap) lstrcpynW(error, L"模拟页需要单线程 COM 环境，当前进程无法初始化。", (int)errorCap);
        return NULL;
    }
    sim->comReady = TRUE;
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor)) {
        monitor.rcWork.left = 0; monitor.rcWork.top = 0;
        monitor.rcWork.right = GetSystemMetrics(SM_CXSCREEN); monitor.rcWork.bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    width = home_px(1120); height = home_px(760);
    if (width > monitor.rcWork.right - monitor.rcWork.left) width = monitor.rcWork.right - monitor.rcWork.left;
    if (height > monitor.rcWork.bottom - monitor.rcWork.top) height = monitor.rcWork.bottom - monitor.rcWork.top;
    frame.left = 0; frame.top = 0; frame.right = width; frame.bottom = height;
    AdjustWindowRect(&frame, WS_OVERLAPPEDWINDOW, FALSE);
    width = frame.right - frame.left; height = frame.bottom - frame.top;
    x = monitor.rcWork.left + max(0, (monitor.rcWork.right - monitor.rcWork.left - width) / 2);
    y = monitor.rcWork.top + max(0, (monitor.rcWork.bottom - monitor.rcWork.top - height) / 2);
    if (!CreateWindowExW(0, CX_WV2_SIM_CLASS, L"模拟试题 · 考试客户端本地测试", WS_OVERLAPPEDWINDOW,
        x, y, width, height, owner, NULL, home_instance, sim)) {
        HeapFree(GetProcessHeap(), 0, sim);
        if (error && errorCap) lstrcpynW(error, L"无法创建模拟页窗口。", (int)errorCap);
        return NULL;
    }
    handler = cx_wv2_handler_create(sim, 1);
    if (!handler) {
        DestroyWindow(sim->window);
        if (error && errorCap) lstrcpynW(error, L"模拟页内存不足。", (int)errorCap);
        return NULL;
    }
    hr = createEnvironment(NULL, sim->userData[0] ? sim->userData : NULL, NULL, handler);
    cx_wv2_handler_release(handler);
    if (FAILED(hr)) {
        DestroyWindow(sim->window);
        if (error && errorCap) lstrcpynW(error, L"无法启动 WebView2 环境，请确认 WebView2 Runtime 已正确安装。", (int)errorCap);
        return NULL;
    }
    ShowWindow(sim->window, SW_SHOW);
    UpdateWindow(sim->window);
    SetForegroundWindow(sim->window);
    if (windowOut) *windowOut = sim->window;
    return sim;
}

#endif
