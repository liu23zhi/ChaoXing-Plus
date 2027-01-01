#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <aclapi.h>
#include "selection.h"
#include "assets.h"
#include "resource.h"
#include "ordinary-ui.h"

#define SELECTION_LIST 1001
#define SELECTION_BROWSE 1002
#define SELECTION_TIMER 1003
#define SELECTION_SCAN_ALL 1004
#define SELECTION_INJECT 1005
#define SELECTION_CARRIER 1006

static const WCHAR selectionClass[] = L"CXPlusNativeClientSelection";
static const WCHAR selectionTitle[] = L"超星学习助手 - 选择考试客户端";
static const WCHAR localSelectionTitle[] = L"超星学习通 - 选择考试客户端";
static const WCHAR selectionHeadingDefault[] = L"请选择考试客户端；全盘扫描后将重新打开并刷新列表，也可手动浏览。";

static HICON selection_app_icon(void) {
    return LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(CX_RESOURCE_APP_ICON));
}

static void selection_window_icon(HWND window) {
    HICON icon = selection_app_icon();
    if (!icon) return;
    SendMessageW(window, WM_SETICON, ICON_BIG, (LPARAM)icon);
    SendMessageW(window, WM_SETICON, ICON_SMALL, (LPARAM)icon);
}

typedef struct SELECTION_WINDOW {
    const CX_DISCOVERY_RESULT *candidates;
    BOOL hostIs32Bit;
    BOOL localFileOnly;
    WCHAR *out;
    DWORD outCap;
    WCHAR *error;
    DWORD errorCap;
    HWND window, title, heading, columns, list, browse, scanAll, choose, cancel, injectLabel, injectCombo, carrierLabel, carrierCombo, status;
    const WCHAR *notice;
    HFONT font, titleFont;
    BOOL finished;
    CX_SELECTION_STATUS result;
    WCHAR injectMode[16];
    WCHAR proxyCarrier[16];
    DWORD injectDisabledMask;
    DWORD carrierDisabledMask;
    DWORD statusReasons;
    BOOL explainReasons;
    int lastInjectIndex;
    int lastCarrierIndex;
} SELECTION_WINDOW;

static const WCHAR *selection_title(const SELECTION_WINDOW *state) {
    return state->localFileOnly ? localSelectionTitle : selectionTitle;
}

static WCHAR selection_last_inject_mode[16] = L"auto";
static WCHAR selection_last_carrier[16] = L"auto";
static BOOL selection_elevation_allowed = TRUE;
void cx_selection_allow_elevation(BOOL allowed) { selection_elevation_allowed = allowed ? TRUE : FALSE; }
const WCHAR *cx_selection_proxy_carrier(void) { return selection_last_carrier; }
const WCHAR *cx_selection_inject_mode(void) { return selection_last_inject_mode; }

static void selection_error(SELECTION_WINDOW *state, const WCHAR *message) {
    if (state->error && state->errorCap) lstrcpynW(state->error, message, (int)state->errorCap);
}

static BOOL selection_copy(WCHAR *out, DWORD cap, const WCHAR *text) {
    DWORD length = (DWORD)lstrlenW(text);
    if (!out || length >= cap) return FALSE;
    CopyMemory(out, text, (length + 1) * sizeof(WCHAR));
    return TRUE;
}

static WCHAR *selection_append(WCHAR *out, const WCHAR *text) {
    while (*text) *out++ = *text++;
    return out;
}

static WCHAR *selection_number(WCHAR *out, DWORD value) {
    WCHAR digits[16]; DWORD count = 0;
    do { digits[count++] = (WCHAR)(L'0' + value % 10); value /= 10; } while (value);
    while (count) *out++ = digits[--count];
    return out;
}

/* Native selection/progress windows are DPI aware (host.manifest). Fixed
   pixel metrics are scaled from 96 DPI so text and controls stay crisp and
   correctly sized on high-DPI displays. CXPLUS_NATIVE_UI_DPI is a test-only
   override so layout scaling can be exercised on any machine. */
static DWORD selection_system_dpi;

static DWORD selection_ui_dpi(void) {
    WCHAR text[16];
    DWORD length, value = 0, i;
    length = GetEnvironmentVariableW(L"CXPLUS_NATIVE_UI_DPI", text, 16);
    if (length && length < 16) {
        for (i = 0; i < length; ++i) {
            if (text[i] < L'0' || text[i] > L'9') { value = 0; break; }
            value = value * 10 + (DWORD)(text[i] - L'0');
            if (value > 480) { value = 0; break; }
        }
        if (value >= 96) return value;
    }
    if (selection_system_dpi) return selection_system_dpi;
    {
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        typedef UINT (WINAPI *DPI_FOR_SYSTEM)(void);
        DPI_FOR_SYSTEM getForSystem = user32 ? (DPI_FOR_SYSTEM)GetProcAddress(user32, "GetDpiForSystem") : NULL;
        HDC screen;
        if (getForSystem) selection_system_dpi = getForSystem();
        if (!selection_system_dpi) {
            screen = GetDC(NULL);
            if (screen) { selection_system_dpi = (DWORD)GetDeviceCaps(screen, LOGPIXELSX); ReleaseDC(NULL, screen); }
        }
        if (!selection_system_dpi) selection_system_dpi = 96;
    }
    return selection_system_dpi;
}

static int selection_scale(int value) {
    return (int)MulDiv(value, (int)selection_ui_dpi(), 96);
}

static BOOL selection_fill(SELECTION_WINDOW *state) {
    DWORD index, count = state->candidates ? state->candidates->count : 0;
    LONG tabs[3] = { 24, 62, 152 };
    LONG extent = 0;
    SendMessageW(state->list, LB_SETTABSTOPS, 3, (LPARAM)tabs);
    for (index = 0; index < count; ++index) {
        const CX_CLIENT_CANDIDATE *item = state->candidates->items + index;
        DWORD pathLength = item->path ? (DWORD)lstrlenW(item->path) : 0;
        DWORD length = pathLength + (DWORD)lstrlenW(item->version) + 64;
        WCHAR *row = (WCHAR *)HeapAlloc(GetProcessHeap(), 0, length * sizeof(WCHAR));
        WCHAR *at;
        LRESULT added;
        LONG rowExtent;
        if (!row) { selection_error(state, L"无法分配客户端列表内存。"); return FALSE; }
        at = selection_number(row, index + 1); *at++ = L'\t';
        at = selection_append(at, item->machine == CX_DISCOVERY_MACHINE_X86 ? L"x86" : L"x64");
        *at++ = L'\t'; at = selection_append(at, item->version[0] ? item->version : L"未知");
        *at++ = L'\t'; at = selection_append(at, item->path ? item->path : L"");
        if (index == state->candidates->recommendedIndex) at = selection_append(at, L"  [推荐]");
        *at = 0;
        added = SendMessageW(state->list, LB_ADDSTRING, 0, (LPARAM)row);
        HeapFree(GetProcessHeap(), 0, row);
        if (added == LB_ERR || added == LB_ERRSPACE) { selection_error(state, L"无法创建客户端列表。"); return FALSE; }
        rowExtent = (LONG)(pathLength * 16 + 400);
        if (rowExtent > extent) extent = rowExtent;
    }
    SendMessageW(state->list, LB_SETHORIZONTALEXTENT, (WPARAM)extent, 0);
    if (count) SendMessageW(state->list, LB_SETCURSEL,
        state->candidates->recommendedIndex < count ? state->candidates->recommendedIndex : 0, 0);
    EnableWindow(state->choose, count != 0);
    return TRUE;
}


/* ---- 客户端能力探测：决定 GUI 里哪些注入方式可选 ---- */
#define SELECTION_MAX_CARRIERS 16
static WCHAR selection_carrier_names[SELECTION_MAX_CARRIERS][32];
static int selection_carrier_count;
static int selection_carriers_loaded;

/* 直接扫描宿主目录里的代理 DLL（<host>\hook\*.dll 与 <host>\*.dll），不再写死载体名单。 */

/* KnownDLLs 检测：系统强制从 System32 加载同名 DLL，应用目录侧加载无效。 */
static BOOL selection_is_known_dll(const WCHAR *name) {
    HKEY key;
    WCHAR expected[64];
    DWORD index = 0;
    int at = 0;
    if (!name || !*name) return FALSE;
    while (name[at] && at < 56) { expected[at] = name[at]; ++at; }
    expected[at++] = L'.'; expected[at++] = L'd'; expected[at++] = L'l'; expected[at++] = L'l'; expected[at] = 0;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\KnownDLLs",
                      0, KEY_READ, &key) != ERROR_SUCCESS) return FALSE;
    for (;;) {
        WCHAR valueName[64];
        WCHAR valueData[128];
        DWORD nameLength = 64;
        DWORD dataLength = sizeof(valueData) - sizeof(WCHAR);
        DWORD type = 0;
        if (RegEnumValueW(key, index++, valueName, &nameLength, NULL, &type, (LPBYTE)valueData, &dataLength) != ERROR_SUCCESS) break;
        if (type != REG_SZ && type != REG_EXPAND_SZ) continue;
        valueData[dataLength / sizeof(WCHAR)] = 0;
        if (!lstrcmpiW(valueData, expected)) { RegCloseKey(key); return TRUE; }
    }
    RegCloseKey(key);
    return FALSE;
}
/* 追加一个候选载体：去掉扩展名、跳过 winmm-proxy、KnownDLLs 与重复项。 */
static void selection_add_carrier(const WCHAR *name) {
    WCHAR base[32];
    int k = 0, j;
    if (!name || !*name) return;
    while (name[k] && name[k] != L'.' && k < 31) { base[k] = name[k]; ++k; }
    base[k] = 0;
    if (k < 2) return;
    if (!lstrcmpiW(base, L"winmm-proxy")) return;
    if (selection_is_known_dll(base)) return;  /* KnownDLLs 无法侧加载 */
    for (j = 0; j < selection_carrier_count; ++j) if (!lstrcmpiW(selection_carrier_names[j], base)) return;
    if (selection_carrier_count >= SELECTION_MAX_CARRIERS) return;
    lstrcpynW(selection_carrier_names[selection_carrier_count], base, 32);
    ++selection_carrier_count;
}

static void selection_load_carriers(void) {
    WCHAR hostPath[MAX_PATH], dir[MAX_PATH], pattern[MAX_PATH];
    DWORD length, cut = 0, i, r;
    static const WCHAR *const rels[4] = { L"\\..\\hook\\", L"\\hook\\", L"\\..\\..\\native-build\\hook\\", L"\\" };
    selection_carrier_count = 0;
    if (GetModuleFileNameW(NULL, hostPath, MAX_PATH)) {
        length = (DWORD)lstrlenW(hostPath);
        for (i = 0; i < length; ++i) if (hostPath[i] == L'\\' || hostPath[i] == L'/') cut = i;
        if (cut) {
            for (r = 0; r < 4; ++r) {
                WIN32_FIND_DATAW data;
                HANDLE find;
                lstrcpynW(dir, hostPath, (int)(cut + 1));
                dir[cut] = 0;
                if (lstrlenW(dir) + lstrlenW(rels[r]) + 16 >= MAX_PATH) continue;
                lstrcpynW(pattern, dir, MAX_PATH);
                lstrcatW(pattern, rels[r]);
                lstrcatW(pattern, L"*.dll");
                find = FindFirstFileW(pattern, &data);
                if (find == INVALID_HANDLE_VALUE) continue;
                do {
                    if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                    selection_add_carrier(data.cFileName);
                } while (FindNextFileW(find, &data));
                FindClose(find);
            }
        }
    }
    /* 单 EXE 发布：内嵌代理也要出现在候选里，否则独立目录下 dll-proxy 会被误灰化。 */
    for (i = 0; i < cx_asset_proxy_count(); ++i) selection_add_carrier(cx_asset_proxy_name(i));
    selection_carriers_loaded = 1;
}

/* 载体列表既要供下拉框使用，也要供能力判定使用；首次用到时扫描一次即可。 */
static void selection_ensure_carriers(void) {
    if (selection_carriers_loaded) return;
    selection_load_carriers();
}

DWORD cx_selection_carrier_count(void) {
    selection_ensure_carriers();
    return (DWORD)selection_carrier_count;
}

const WCHAR *cx_selection_carrier_name(DWORD index) {
    selection_ensure_carriers();
    return index < (DWORD)selection_carrier_count ? selection_carrier_names[index] : NULL;
}

typedef struct SELECTION_CAPS {
    BOOL portOk;        /* 是否支持命令行开关（未加壳） */
    DWORD carrierMask;  /* 位 0..6 对应 selection_carrier_names */
    DWORD reasons;      /* 灰化原因：CX_SELECTION_REASON_* 组合 */
} SELECTION_CAPS;

/* 按 OptionalHeader.Magic 兼容读取 PE32 与 PE32+ 的头部信息与数据目录。 */
static BOOL selection_pe_read_header(HANDLE file, IMAGE_DOS_HEADER *dosOut,
    IMAGE_FILE_HEADER *fileHeaderOut, DWORD directoryIndex, DWORD *dirRvaOut, LONG *sectionsOffsetOut) {
    IMAGE_DOS_HEADER dos;
    DWORD signature = 0, read = 0;
    IMAGE_FILE_HEADER fileHeader;
    LONG optOffset;
    WORD magic = 0;
    DWORD dirRva = 0;
    if (dirRvaOut) *dirRvaOut = 0;
    if (!ReadFile(file, &dos, sizeof(dos), &read, NULL) || read != sizeof(dos)
        || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < (LONG)sizeof(IMAGE_DOS_HEADER)) return FALSE;
    if (SetFilePointer(file, dos.e_lfanew, NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER) return FALSE;
    if (!ReadFile(file, &signature, sizeof(signature), &read, NULL) || read != sizeof(signature)
        || signature != IMAGE_NT_SIGNATURE) return FALSE;
    if (!ReadFile(file, &fileHeader, sizeof(fileHeader), &read, NULL) || read != sizeof(fileHeader)) return FALSE;
    optOffset = dos.e_lfanew + (LONG)sizeof(DWORD) + (LONG)sizeof(IMAGE_FILE_HEADER);
    if (dirRvaOut) {
        if (directoryIndex >= IMAGE_NUMBEROF_DIRECTORY_ENTRIES || fileHeader.SizeOfOptionalHeader < sizeof(WORD)) return FALSE;
        if (!ReadFile(file, &magic, sizeof(magic), &read, NULL) || read != sizeof(magic)) return FALSE;
        if (SetFilePointer(file, optOffset, NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER) return FALSE;
        if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
            IMAGE_OPTIONAL_HEADER32 opt32;
            DWORD need = (DWORD)((const BYTE *)&opt32.DataDirectory[directoryIndex] - (const BYTE *)&opt32) + (DWORD)sizeof(IMAGE_DATA_DIRECTORY);
            if (fileHeader.SizeOfOptionalHeader < need || need > sizeof(opt32)) return FALSE;
            ZeroMemory(&opt32, sizeof(opt32));
            if (!ReadFile(file, &opt32, need, &read, NULL) || read != need) return FALSE;
            if (opt32.NumberOfRvaAndSizes > directoryIndex) dirRva = opt32.DataDirectory[directoryIndex].VirtualAddress;
        } else if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
            IMAGE_OPTIONAL_HEADER64 opt64;
            DWORD need = (DWORD)((const BYTE *)&opt64.DataDirectory[directoryIndex] - (const BYTE *)&opt64) + (DWORD)sizeof(IMAGE_DATA_DIRECTORY);
            if (fileHeader.SizeOfOptionalHeader < need || need > sizeof(opt64)) return FALSE;
            ZeroMemory(&opt64, sizeof(opt64));
            if (!ReadFile(file, &opt64, need, &read, NULL) || read != need) return FALSE;
            if (opt64.NumberOfRvaAndSizes > directoryIndex) dirRva = opt64.DataDirectory[directoryIndex].VirtualAddress;
        } else return FALSE;
        *dirRvaOut = dirRva;
    }
    if (dosOut) *dosOut = dos;
    if (fileHeaderOut) *fileHeaderOut = fileHeader;
    if (sectionsOffsetOut) *sectionsOffsetOut = optOffset + (LONG)fileHeader.SizeOfOptionalHeader;
    return TRUE;
}

static BOOL selection_pe_rva_to_offset(const IMAGE_SECTION_HEADER *sections, DWORD count, DWORD rva, DWORD *outOffset) {
    DWORD i;
    if (!sections || !outOffset) return FALSE;
    for (i = 0; i < count; ++i) {
        DWORD span = sections[i].Misc.VirtualSize ? sections[i].Misc.VirtualSize : sections[i].SizeOfRawData;
        if (rva >= sections[i].VirtualAddress && span && (rva - sections[i].VirtualAddress) < span) {
            DWORD delta = rva - sections[i].VirtualAddress;
            if (delta >= sections[i].SizeOfRawData) return FALSE;
            *outOffset = sections[i].PointerToRawData + delta;
            return TRUE;
        }
    }
    return FALSE;
}

static BOOL selection_pe_section(const WCHAR *path, const char *sectionName) {
    HANDLE file;
    IMAGE_FILE_HEADER fileHeader;
    LONG sectionsOffset = 0;
    DWORD read = 0, i;
    BOOL found = FALSE;
    if (!path || !sectionName) return FALSE;
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    if (selection_pe_read_header(file, NULL, &fileHeader, 0, NULL, &sectionsOffset) &&
        SetFilePointer(file, sectionsOffset, NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER) {
        IMAGE_SECTION_HEADER section;
        for (i = 0; i < fileHeader.NumberOfSections; ++i) {
            int k = 0, same = 1;
            if (!ReadFile(file, &section, sizeof(section), &read, NULL) || read != sizeof(section)) break;
            while (k < 8) {
                char a = (char)section.Name[k];
                char b = sectionName[k];
                if (a != b) { same = 0; break; }
                if (!b) break;
                ++k;
            }
            if (same) { found = TRUE; break; }
        }
    }
    CloseHandle(file);
    return found;
}

static BOOL selection_pe_imports(const WCHAR *path, const WCHAR *dllName) {
    HANDLE file;
    IMAGE_FILE_HEADER fileHeader;
    IMAGE_SECTION_HEADER *sections = NULL;
    LONG sectionsOffset = 0;
    DWORD read = 0, importRva = 0, importOffset = 0, count;
    BOOL found = FALSE;
    char target[64];
    int targetLength = 0, i;
    if (!path || !dllName) return FALSE;
    for (i = 0; dllName[i] && i < 63; ++i) {
        char ch = (char)dllName[i];
        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
        target[targetLength++] = ch;
    }
    target[targetLength] = 0;
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    if (selection_pe_read_header(file, NULL, &fileHeader, IMAGE_DIRECTORY_ENTRY_IMPORT, &importRva, &sectionsOffset)
        && importRva && fileHeader.NumberOfSections && fileHeader.NumberOfSections <= 256) {
        count = fileHeader.NumberOfSections;
        sections = (IMAGE_SECTION_HEADER *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)count * sizeof(IMAGE_SECTION_HEADER));
        if (sections && SetFilePointer(file, sectionsOffset, NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER
            && ReadFile(file, sections, (DWORD)(count * sizeof(IMAGE_SECTION_HEADER)), &read, NULL)
            && read == (DWORD)(count * sizeof(IMAGE_SECTION_HEADER))
            && selection_pe_rva_to_offset(sections, count, importRva, &importOffset)) {
            DWORD offset = importOffset, descIndex;
            for (descIndex = 0; descIndex < 4096; ++descIndex) {
                IMAGE_IMPORT_DESCRIPTOR descriptor;
                DWORD pos = 0;
                if (SetFilePointer(file, (LONG)offset, NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER) break;
                if (!ReadFile(file, &descriptor, sizeof(descriptor), &read, NULL) || read != sizeof(descriptor) || !descriptor.Name) break;
                if (selection_pe_rva_to_offset(sections, count, descriptor.Name, &pos)) {
                    char moduleName[64];
                    DWORD got = 0;
                    if (SetFilePointer(file, (LONG)pos, NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
                        ReadFile(file, moduleName, 63, &got, NULL) && got) {
                        int k = 0, same = 1;
                        moduleName[got] = 0;
                        while (moduleName[k] || target[k]) {
                            char a = moduleName[k];
                            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
                            if (a != target[k]) { same = 0; break; }
                            ++k;
                        }
                        if (same) { found = TRUE; break; }
                    }
                }
                offset += sizeof(descriptor);
            }
        }
    }
    if (sections) HeapFree(GetProcessHeap(), 0, sections);
    CloseHandle(file);
    return found;
}


/* 宿主目录里是否真有这个载体的代理 DLL（没有就没法安装，界面应灰化）。 */
static BOOL selection_proxy_source(int carrierIndex) {
    WCHAR hostPath[MAX_PATH];
    WCHAR dir[MAX_PATH];
    WCHAR candidate[MAX_PATH];
    static const WCHAR *const rel[4] = { L"\\hook\\", L"\\..\\hook\\", L"\\..\\..\\native-build\\hook\\", L"\\" };
    DWORD length, cut = 0, i;
    int r;
    /* 发布包只有单个 EXE：代理 DLL 内嵌在 EXE 里，运行时才释放到客户端目录。 */
    {
        WCHAR dll[32];
        int k = 0;
        while (selection_carrier_names[carrierIndex][k] && k < 24) { dll[k] = selection_carrier_names[carrierIndex][k]; ++k; }
        dll[k++] = L'.'; dll[k++] = L'd'; dll[k++] = L'l'; dll[k++] = L'l'; dll[k] = 0;
        if (cx_asset_proxy_exists(dll)) return TRUE;
    }
    if (!GetModuleFileNameW(NULL, hostPath, MAX_PATH)) return FALSE;
    length = (DWORD)lstrlenW(hostPath);
    for (i = 0; i < length; ++i) if (hostPath[i] == L'\\' || hostPath[i] == L'/') cut = i;
    if (!cut) return FALSE;
    for (r = 0; r < 4; ++r) {
        lstrcpynW(dir, hostPath, (int)(cut + 1));
        dir[cut] = 0;
        if (lstrlenW(dir) + lstrlenW(rel[r]) + 32 >= MAX_PATH) continue;
        lstrcatW(dir, rel[r]);
        lstrcpynW(candidate, dir, MAX_PATH);
        lstrcatW(candidate, selection_carrier_names[carrierIndex]);
        lstrcatW(candidate, L".dll");
        if (GetFileAttributesW(candidate) != INVALID_FILE_ATTRIBUTES) return TRUE;
    }
    return FALSE;
}

/* 客户端目录是否可写：dll-proxy 需要往里面放 DLL。 */
static BOOL selection_dir_writable(const WCHAR *clientPath) {
    WCHAR dir[MAX_PATH];
    WCHAR probe[MAX_PATH];
    HANDLE file;
    DWORD cut = 0, i;
    if (!clientPath || !*clientPath) return FALSE;
    lstrcpynW(dir, clientPath, MAX_PATH);
    for (i = 0; dir[i]; ++i) if (dir[i] == L'\\' || dir[i] == L'/') cut = i;
    if (!cut) return FALSE;
    dir[cut] = 0;
    if (lstrlenW(dir) + 32 >= MAX_PATH) return FALSE;
    lstrcpynW(probe, dir, MAX_PATH);
    lstrcatW(probe, L"\\cxhook-writetest.tmp");
    file = CreateFileW(probe, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    CloseHandle(file);
    return TRUE;
}

/* 已安装且可复用的代理：目录里存在安装标记与对应载体 DLL，且客户端导入该载体。
   客户端目录不可写时仍允许复用此代理，不应把 dll-proxy 误判为不可用。 */
static int selection_installed_proxy_carrier(const WCHAR *clientPath) {
    WCHAR dir[MAX_PATH], marker[MAX_PATH], dllPath[MAX_PATH], dllName[40], carrier[32];
    HANDLE file;
    char text[64];
    DWORD cut = 0, i, got = 0;
    int ci;
    static const char key[] = "carrier=";
    if (!clientPath || !*clientPath) return -1;
    lstrcpynW(dir, clientPath, MAX_PATH);
    for (i = 0; dir[i]; ++i) if (dir[i] == L'\\' || dir[i] == L'/') cut = i;
    if (!cut || lstrlenW(dir) + 32 >= MAX_PATH) return -1;
    dir[cut] = 0;
    lstrcpynW(marker, dir, MAX_PATH);
    lstrcatW(marker, L"\\cxhook-proxy.marker");
    file = CreateFileW(marker, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return -1;
    ZeroMemory(text, sizeof(text));
    if (!ReadFile(file, text, (DWORD)sizeof(text) - 1, &got, NULL) || !got) { CloseHandle(file); return -1; }
    CloseHandle(file);
    text[got] = 0;
    carrier[0] = 0;
    for (i = 0; i + 8 <= got; ++i) {
        int same = 1, k = 0;
        while (key[k]) { if (text[i + k] != key[k]) { same = 0; break; } ++k; }
        if (!same) continue;
        i += 8; k = 0;
        while (i < got && text[i] != '\r' && text[i] != '\n' && k < 31) carrier[k++] = (WCHAR)text[i++];
        carrier[k] = 0;
        break;
    }
    if (!carrier[0]) return -1;
    for (ci = 0; ci < selection_carrier_count; ++ci) {
        int k = 0;
        if (lstrcmpiW(selection_carrier_names[ci], carrier) != 0) continue;
        while (selection_carrier_names[ci][k] && k < 24) { dllName[k] = selection_carrier_names[ci][k]; ++k; }
        dllName[k++] = L'.'; dllName[k++] = L'd'; dllName[k++] = L'l'; dllName[k++] = L'l'; dllName[k] = 0;
        if (lstrlenW(dir) + lstrlenW(dllName) + 2 >= MAX_PATH) return -1;
        lstrcpynW(dllPath, dir, MAX_PATH);
        lstrcatW(dllPath, L"\\");
        lstrcatW(dllPath, dllName);
        if (GetFileAttributesW(dllPath) == INVALID_FILE_ATTRIBUTES) return -1;
        if (!selection_pe_imports(clientPath, dllName)) return -1;
        return ci;
    }
    return -1;
}

/* 代理 DLL 是 x86：客户端不是 x86 时无法侧加载。 */
static BOOL selection_client_is_x86(const WCHAR *path) {
    HANDLE file;
    IMAGE_DOS_HEADER dos;
    IMAGE_NT_HEADERS nt;
    DWORD read = 0;
    BOOL ok = FALSE;
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    if (ReadFile(file, &dos, sizeof(dos), &read, NULL) && read == sizeof(dos) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
        SetFilePointer(file, dos.e_lfanew, NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
        ReadFile(file, &nt, sizeof(nt), &read, NULL) && read == sizeof(nt) && nt.Signature == IMAGE_NT_SIGNATURE) {
        ok = nt.FileHeader.Machine == IMAGE_FILE_MACHINE_I386;
    }
    CloseHandle(file);
    return ok;
}

/* 通用加壳判定：扫描所有节名是否命中常见壳特征，而不是只认某一个名字。 */
static BOOL selection_pe_packed(const WCHAR *path, char *reason, int reasonCap) {
    static const char *const patterns[] = { "themida", "winlicense", "vmp", "upx", "aspack", "mpress",
                                            "enigma", "obsidium", "packed", "protect", ".boot" };
    HANDLE file;
    IMAGE_DOS_HEADER dos;
    IMAGE_NT_HEADERS nt;
    IMAGE_SECTION_HEADER section;
    DWORD read = 0, i;
    BOOL packed = FALSE;
    if (reason && reasonCap > 0) reason[0] = 0;
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    if (ReadFile(file, &dos, sizeof(dos), &read, NULL) && read == sizeof(dos) && dos.e_magic == IMAGE_DOS_SIGNATURE &&
        SetFilePointer(file, dos.e_lfanew, NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
        ReadFile(file, &nt, sizeof(nt), &read, NULL) && read == sizeof(nt) && nt.Signature == IMAGE_NT_SIGNATURE) {
        if (SetFilePointer(file, dos.e_lfanew + (LONG)sizeof(DWORD) + (LONG)sizeof(IMAGE_FILE_HEADER) +
                           (LONG)nt.FileHeader.SizeOfOptionalHeader, NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER) {
            for (i = 0; i < nt.FileHeader.NumberOfSections; ++i) {
                char name[9];
                int k;
                if (!ReadFile(file, &section, sizeof(section), &read, NULL) || read != sizeof(section)) break;
                for (k = 0; k < 8; ++k) name[k] = (char)section.Name[k];
                name[8] = 0;
                for (k = 0; k < (int)(sizeof(patterns) / sizeof(patterns[0])); ++k) {
                    const char *needle = patterns[k];
                    int nlen = (int)lstrlenA(needle), at;
                    for (at = 0; at + nlen <= 8; ++at) {
                        int m = 1, j;
                        for (j = 0; j < nlen; ++j) {
                            char a = name[at + j], b = needle[j];
                            if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
                            if (a != b) { m = 0; break; }
                        }
                        if (m) {
                            packed = TRUE;
                            if (reason && reasonCap > 0) lstrcpynA(reason, name, reasonCap);
                            break;
                        }
                    }
                    if (packed) break;
                }
                if (packed) break;
            }
        }
    }
    CloseHandle(file);
    return packed;
}
/* Read a client manifest to learn whether Windows will request UAC when the
   client starts. A requireAdministrator client will elevate the host before
   launch; highestAvailable only does so for a UAC-limited administrator. */
static BOOL selection_file_at(HANDLE file, DWORD offset, void *buffer, DWORD size) {
    DWORD read = 0;
    if (!file || file == INVALID_HANDLE_VALUE || !buffer) return FALSE;
    if (SetFilePointer(file, (LONG)offset, NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER) return FALSE;
    return ReadFile(file, buffer, size, &read, NULL) && read == size;
}

static BOOL selection_resource_rva(const IMAGE_SECTION_HEADER *sections, DWORD count, DWORD rva, DWORD *offset) {
    DWORD i;
    for (i = 0; i < count; ++i) {
        DWORD span = sections[i].Misc.VirtualSize;
        if (!span) span = sections[i].SizeOfRawData;
        if (rva >= sections[i].VirtualAddress && rva < sections[i].VirtualAddress + span) {
            *offset = sections[i].PointerToRawData + (rva - sections[i].VirtualAddress);
            return TRUE;
        }
    }
    return FALSE;
}

static BOOL selection_manifest_text_match(const WCHAR *text, int length, int at, const WCHAR *needle) {
    int k = 0;
    for (; needle[k]; ++k) {
        WCHAR a, b;
        if (at + k >= length) return FALSE;
        a = text[at + k]; b = needle[k];
        if (a >= L'A' && a <= L'Z') a = (WCHAR)(a + (L'a' - L'A'));
        if (b >= L'A' && b <= L'Z') b = (WCHAR)(b + (L'a' - L'A'));
        if (a != b) return FALSE;
    }
    return TRUE;
}

static BOOL selection_manifest_value_match(const WCHAR *text, int start, int length, const WCHAR *needle) {
    int k = 0;
    for (; needle[k]; ++k) {
        WCHAR a, b;
        if (k >= length) return FALSE;
        a = text[start + k]; b = needle[k];
        if (a >= L'A' && a <= L'Z') a = (WCHAR)(a + (L'a' - L'A'));
        if (b >= L'A' && b <= L'Z') b = (WCHAR)(b + (L'a' - L'A'));
        if (a != b) return FALSE;
    }
    return k == length;
}

static BOOL selection_manifest_level_text(const WCHAR *text, int length, int *level) {
    static const WCHAR tag[] = L"requestedExecutionLevel";
    static const WCHAR admin[] = L"requireAdministrator";
    static const WCHAR highest[] = L"highestAvailable";
    int i, end, j, k;
    for (i = 0; i + 23 <= length; ++i) {
        if (!selection_manifest_text_match(text, length, i, tag)) continue;
        end = i + 23;
        while (end < length && end < i + 23 + 512 && text[end] != L'>') ++end;
        if (end >= length) break;
        for (j = i + 23; j + 5 < end; ++j) {
            int start, valueLength;
            WCHAR quote;
            if (!selection_manifest_text_match(text, length, j, L"level")) continue;
            k = j + 5;
            while (k < end && (text[k] == L' ' || text[k] == L'\t' || text[k] == L'\r' || text[k] == L'\n')) ++k;
            if (k >= end || text[k] != L'=') continue;
            ++k;
            while (k < end && (text[k] == L' ' || text[k] == L'\t' || text[k] == L'\r' || text[k] == L'\n')) ++k;
            if (k >= end || (text[k] != L'"' && text[k] != L'\'')) continue;
            quote = text[k++];
            start = k;
            while (k < end && text[k] != quote) ++k;
            if (k >= end) break;
            valueLength = k - start;
            if (selection_manifest_value_match(text, start, valueLength, admin)) { *level = 2; return TRUE; }
            if (selection_manifest_value_match(text, start, valueLength, highest)) { *level = 1; return TRUE; }
            *level = 0; return TRUE;
        }
        i = end;
    }
    return FALSE;
}

static int selection_manifest_level_bytes(const BYTE *data, DWORD size) {
    WCHAR *text = NULL;
    int chars = 0, level = 0;
    BOOL found = FALSE;
    if (!data || !size || size > 65536) return 0;
    if (size >= 2 && data[0] == 0xFF && data[1] == 0xFE) {
        DWORD i;
        chars = (int)((size - 2) / 2);
        if (chars <= 0) return 0;
        text = (WCHAR *)HeapAlloc(GetProcessHeap(), 0, ((SIZE_T)chars + 1) * sizeof(WCHAR));
        if (!text) return 0;
        for (i = 0; i < (DWORD)chars; ++i)
            text[i] = (WCHAR)(data[2 + i * 2] | ((WCHAR)data[3 + i * 2] << 8));
        text[chars] = 0;
        found = selection_manifest_level_text(text, chars, &level);
    } else {
        DWORD offset = (size >= 3 && data[0] == 0xEF && data[1] == 0xBB && data[2] == 0xBF) ? 3 : 0;
        if (offset >= size) return 0;
        chars = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)data + offset,
            (int)(size - offset), NULL, 0);
        if (chars > 0) {
            text = (WCHAR *)HeapAlloc(GetProcessHeap(), 0, ((SIZE_T)chars + 1) * sizeof(WCHAR));
            if (!text) return 0;
            if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char *)data + offset,
                    (int)(size - offset), text, chars) != chars) {
                HeapFree(GetProcessHeap(), 0, text);
                return 0;
            }
        } else {
            DWORD i;
            chars = (int)(size - offset);
            text = (WCHAR *)HeapAlloc(GetProcessHeap(), 0, ((SIZE_T)chars + 1) * sizeof(WCHAR));
            if (!text) return 0;
            for (i = 0; i < (DWORD)chars; ++i) text[i] = (WCHAR)data[offset + i];
        }
        text[chars] = 0;
        found = selection_manifest_level_text(text, chars, &level);
    }
    HeapFree(GetProcessHeap(), 0, text);
    return found ? level : 0;
}

static BOOL selection_manifest_walk(HANDLE file, const IMAGE_SECTION_HEADER *sections, DWORD sectionCount,
    DWORD resourceOffset, DWORD directoryOffset, int depth, int *level, BOOL *manifestSeen) {
    IMAGE_RESOURCE_DIRECTORY directory;
    IMAGE_RESOURCE_DIRECTORY_ENTRY entry;
    DWORD count, i;
    if (depth > 4) return FALSE;
    if (!selection_file_at(file, resourceOffset + directoryOffset, &directory, sizeof(directory))) return FALSE;
    count = (DWORD)directory.NumberOfNamedEntries + directory.NumberOfIdEntries;
    if (count > 4096) return FALSE;
    for (i = 0; i < count; ++i) {
        if (!selection_file_at(file, resourceOffset + directoryOffset + sizeof(directory) + i * sizeof(entry),
                &entry, sizeof(entry))) return FALSE;
        if (depth == 0) {
            if ((entry.Name & 0x80000000u) || entry.Id != 24) continue; /* RT_MANIFEST */
        }
        if (entry.OffsetToData & 0x80000000u) {
            if (selection_manifest_walk(file, sections, sectionCount, resourceOffset,
                    entry.OffsetToData & 0x7fffffffu, depth + 1, level, manifestSeen)) return TRUE;
        } else if (depth >= 1) {
            IMAGE_RESOURCE_DATA_ENTRY data;
            DWORD fileOffset = 0;
            BYTE *bytes;
            if (!selection_file_at(file, resourceOffset + entry.OffsetToData, &data, sizeof(data))) continue;
            if (!data.Size || data.Size > 65536) continue;
            if (!selection_resource_rva(sections, sectionCount, data.OffsetToData, &fileOffset)) continue;
            bytes = (BYTE *)HeapAlloc(GetProcessHeap(), 0, data.Size);
            if (!bytes) return FALSE;
            if (selection_file_at(file, fileOffset, bytes, data.Size)) {
                int found;
                *manifestSeen = TRUE;
                found = selection_manifest_level_bytes(bytes, data.Size);
                HeapFree(GetProcessHeap(), 0, bytes);
                if (found) { *level = found; return TRUE; }
            } else HeapFree(GetProcessHeap(), 0, bytes);
        }
    }
    return FALSE;
}

static BOOL selection_external_manifest_level(const WCHAR *clientPath, int *level) {
    WCHAR path[MAX_PATH];
    HANDLE file;
    BYTE *bytes;
    DWORD size, got = 0;
    BOOL ok = FALSE;
    if (!clientPath || !*clientPath || lstrlenW(clientPath) + 12 >= MAX_PATH) return FALSE;
    lstrcpyW(path, clientPath);
    lstrcatW(path, L".manifest");
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    size = GetFileSize(file, NULL);
    if (!size || size == INVALID_FILE_SIZE || size > 65536) { CloseHandle(file); return FALSE; }
    bytes = (BYTE *)HeapAlloc(GetProcessHeap(), 0, size);
    if (!bytes) { CloseHandle(file); return FALSE; }
    if (ReadFile(file, bytes, size, &got, NULL) && got == size) {
        int found = selection_manifest_level_bytes(bytes, size);
        if (found) { *level = found; ok = TRUE; }
    }
    HeapFree(GetProcessHeap(), 0, bytes);
    CloseHandle(file);
    return ok;
}

int cx_selection_client_execution_level(const WCHAR *clientPath) {
    HANDLE file = INVALID_HANDLE_VALUE;
    IMAGE_FILE_HEADER fileHeader;
    IMAGE_SECTION_HEADER *sections = NULL;
    LONG sectionsOffset = 0;
    DWORD read = 0, sectionCount = 0, resourceRva = 0, resourceOffset = 0;
    int level = 0;
    BOOL manifestSeen = FALSE;
    if (!clientPath || !*clientPath) return 0;
    file = CreateFileW(clientPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    if (!selection_pe_read_header(file, NULL, &fileHeader, IMAGE_DIRECTORY_ENTRY_RESOURCE, &resourceRva, &sectionsOffset)) goto done;
    sectionCount = fileHeader.NumberOfSections;
    if (resourceRva && sectionCount && sectionCount <= 256) {
        sections = (IMAGE_SECTION_HEADER *)HeapAlloc(GetProcessHeap(), 0,
            (SIZE_T)sectionCount * sizeof(IMAGE_SECTION_HEADER));
        if (!sections) goto done;
        if (SetFilePointer(file, sectionsOffset, NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER
            && ReadFile(file, sections, (DWORD)(sectionCount * sizeof(IMAGE_SECTION_HEADER)), &read, NULL)
            && read == (DWORD)(sectionCount * sizeof(IMAGE_SECTION_HEADER))
            && selection_resource_rva(sections, sectionCount, resourceRva, &resourceOffset))
            (void)selection_manifest_walk(file, sections, sectionCount, resourceOffset, 0, 0, &level, &manifestSeen);
    }
done:
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    if (sections) HeapFree(GetProcessHeap(), 0, sections);
    if (!level && !manifestSeen) (void)selection_external_manifest_level(clientPath, &level);
    return level;
}

static BOOL selection_host_elevation(BOOL *elevated, BOOL *limited) {
    HANDLE token = NULL;
    TOKEN_ELEVATION elevation;
    TOKEN_ELEVATION_TYPE type;
    DWORD size = 0;
    BOOL ok = FALSE;
    if (!elevated || !limited) return FALSE;
    *elevated = FALSE; *limited = FALSE;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return FALSE;
    ZeroMemory(&elevation, sizeof(elevation));
    if (!GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size)) goto done;
    *elevated = elevation.TokenIsElevated != 0;
    ZeroMemory(&type, sizeof(type));
    if (GetTokenInformation(token, TokenElevationType, &type, sizeof(type), &size))
        *limited = type == TokenElevationTypeLimited;
    ok = TRUE;
done:
    CloseHandle(token);
    return ok;
}

/* A predicted elevated write is only valid when the directory has no deny ACE
   that would still apply to an elevated token. Program Files style directories
   simply omit write for the current user, which elevation fixes; an explicit
   deny for the user, Administrators, Users, Authenticated Users or Everyone
   survives elevation. */
static BOOL selection_ace_sid_matches(const void *sid, const SID *const *targets, DWORD targetCount) {
    DWORD i;
    for (i = 0; i < targetCount; ++i)
        if (targets[i] && EqualSid((PSID)sid, (PSID)targets[i])) return TRUE;
    return FALSE;
}

static BOOL selection_acl_denies_elevated_write(const WCHAR *clientPath) {
    WCHAR dir[MAX_PATH];
    PACL dacl = NULL;
    PSECURITY_DESCRIPTOR descriptor = NULL;
    ACL_SIZE_INFORMATION info;
    ACCESS_DENIED_ACE *ace;
    SID *targets[5];
    SID *userSid = NULL;
    BYTE adminBuffer[SECURITY_MAX_SID_SIZE], worldBuffer[SECURITY_MAX_SID_SIZE];
    BYTE authBuffer[SECURITY_MAX_SID_SIZE], usersBuffer[SECURITY_MAX_SID_SIZE];
    HANDLE token = NULL;
    BYTE *tokenInfo = NULL;
    DWORD i, need = 0, cut = 0, denied = 0;
    const DWORD mask = FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY | FILE_WRITE_DATA | FILE_APPEND_DATA
        | DELETE | WRITE_DAC | WRITE_OWNER | GENERIC_WRITE | GENERIC_ALL;
    if (!clientPath || !*clientPath) return FALSE;
    lstrcpynW(dir, clientPath, MAX_PATH);
    for (i = 0; dir[i]; ++i) if (dir[i] == L'\\' || dir[i] == L'/') cut = i;
    if (!cut) return FALSE;
    dir[cut] = 0;
    if (GetNamedSecurityInfoW(dir, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &dacl, NULL,
            &descriptor) != ERROR_SUCCESS || !dacl) {
        if (descriptor) LocalFree(descriptor);
        return FALSE;
    }
    ZeroMemory(targets, sizeof(targets));
    for (i = 0; i < 4; ++i) {
        BYTE *buffer = i == 0 ? adminBuffer : (i == 1 ? worldBuffer : (i == 2 ? authBuffer : usersBuffer));
        DWORD size = SECURITY_MAX_SID_SIZE;
        WELL_KNOWN_SID_TYPE type = i == 0 ? WinBuiltinAdministratorsSid
            : (i == 1 ? WinWorldSid : (i == 2 ? WinAuthenticatedUserSid : WinBuiltinUsersSid));
        if (CreateWellKnownSid(type, NULL, buffer, &size)) targets[i] = (SID *)buffer;
    }
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        GetTokenInformation(token, TokenUser, NULL, 0, &need);
        if (need) tokenInfo = (BYTE *)HeapAlloc(GetProcessHeap(), 0, need);
        if (tokenInfo && GetTokenInformation(token, TokenUser, tokenInfo, need, &need))
            userSid = ((TOKEN_USER *)tokenInfo)->User.Sid;
        CloseHandle(token);
    }
    targets[4] = userSid;
    ZeroMemory(&info, sizeof(info));
    if (GetAclInformation(dacl, &info, sizeof(info), AclSizeInformation)) {
        for (i = 0; i < info.AceCount && !denied; ++i) {
            PACE_HEADER header = NULL;
            if (!GetAce(dacl, i, (void **)&header) || !header) continue;
            if (header->AceType == ACCESS_DENIED_ACE_TYPE) {
                ace = (ACCESS_DENIED_ACE *)header;
                if (header->AceSize < sizeof(ACCESS_DENIED_ACE) || !(ace->Mask & mask)) continue;
                if (selection_ace_sid_matches(&ace->SidStart, (const SID *const *)targets, 5)) denied = 1;
            } else if (header->AceType == ACCESS_DENIED_OBJECT_ACE_TYPE) {
                ACCESS_DENIED_OBJECT_ACE *oace = (ACCESS_DENIED_OBJECT_ACE *)header;
                DWORD sidOffset = (DWORD)((const BYTE *)&oace->ObjectType - (const BYTE *)oace);
                PSID aceSid;
                if (header->AceSize < sidOffset || !(oace->Mask & mask)) continue;
                if (oace->Flags & ACE_OBJECT_TYPE_PRESENT) sidOffset += sizeof(GUID);
                if (oace->Flags & ACE_INHERITED_OBJECT_TYPE_PRESENT) sidOffset += sizeof(GUID);
                if (sidOffset + 8u > header->AceSize) continue;
                aceSid = (PSID)((const BYTE *)oace + sidOffset);
                if (IsValidSid(aceSid) && sidOffset + GetLengthSid(aceSid) <= header->AceSize
                    && selection_ace_sid_matches(aceSid, (const SID *const *)targets, 5))
                    denied = 1;
            }
        }
    }
    if (tokenInfo) HeapFree(GetProcessHeap(), 0, tokenInfo);
    if (descriptor) LocalFree(descriptor);
    return denied != 0;
}

BOOL cx_selection_client_will_elevate(const WCHAR *clientPath) {
    int level;
    BOOL elevated = FALSE, limited = FALSE;
    if (!selection_elevation_allowed) return FALSE;
    level = cx_selection_client_execution_level(clientPath);
    if (!level) return FALSE;
    if (!selection_host_elevation(&elevated, &limited) || elevated) return FALSE;
    if (level == 2) return TRUE; /* requireAdministrator */
    return level == 1 && limited; /* highestAvailable for a filtered admin */
}

static SELECTION_CAPS selection_client_caps(const WCHAR *path) {
    SELECTION_CAPS caps;
    int i, installed;
    BOOL writable;
    ZeroMemory(&caps, sizeof(caps));
    caps.portOk = TRUE;
    if (!path || !*path) return caps;
    /* 加壳客户端的 CEF 会忽略宿主追加的调试开关（4.3.0.4 实测），端口通道因此灰化。 */
    caps.portOk = !selection_pe_packed(path, NULL, 0);
    if (!caps.portOk) caps.reasons |= CX_SELECTION_REASON_PORT_PACKED;
    if (!selection_client_is_x86(path)) { caps.reasons |= CX_SELECTION_REASON_PROXY_ARCH; return caps; }
    installed = selection_installed_proxy_carrier(path);
    /* A client whose manifest requests UAC will launch under an elevated host;
       use that future token for the directory-write estimate. When the host is
       already elevated, or the client runs asInvoker, keep the actual check. */
    writable = selection_dir_writable(path)
        || (cx_selection_client_will_elevate(path) && !selection_acl_denies_elevated_write(path));
    if (!writable && installed < 0) { caps.reasons |= CX_SELECTION_REASON_PROXY_WRITABLE; return caps; }
    {
        BOOL imported = FALSE, dllForImport = FALSE;
        for (i = 0; i < selection_carrier_count; ++i) {
            WCHAR dll[32];
            int k = 0;
            while (selection_carrier_names[i][k] && k < 24) { dll[k] = selection_carrier_names[i][k]; ++k; }
            dll[k++] = L'.'; dll[k++] = L'd'; dll[k++] = L'l'; dll[k++] = L'l'; dll[k] = 0;
            if (!selection_pe_imports(path, dll)) continue;
            imported = TRUE;
            if (i == installed) {
                /* 已安装的代理不需要写目录，也不依赖当前宿主目录里是否带资源。 */
                caps.carrierMask |= (1u << i);
                dllForImport = TRUE;
                continue;
            }
            if (!writable || !selection_proxy_source(i)) continue;
            caps.carrierMask |= (1u << i);
            dllForImport = TRUE;
        }
        if (!imported) caps.reasons |= CX_SELECTION_REASON_PROXY_NO_IMPORT;
        else if (!dllForImport) caps.reasons |= writable ? CX_SELECTION_REASON_PROXY_NO_DLL : CX_SELECTION_REASON_PROXY_WRITABLE;
    }
    return caps;
}

BOOL cx_selection_client_caps(const WCHAR *clientPath, DWORD *injectDisabledMask,
                              DWORD *carrierDisabledMask, DWORD *reasons) {
    SELECTION_CAPS caps;
    DWORD inject = 0, carrier = 0;
    int ci;
    selection_ensure_carriers();
    caps = selection_client_caps(clientPath);
    if (!caps.portOk) inject |= 0x2u;
    if (caps.carrierMask == 0) inject |= 0x4u;
    for (ci = 0; ci < selection_carrier_count; ++ci) {
        if (!(caps.carrierMask & (1u << ci))) carrier |= (1u << (ci + 1));
    }
    if (injectDisabledMask) *injectDisabledMask = inject;
    if (carrierDisabledMask) *carrierDisabledMask = carrier;
    if (reasons) *reasons = caps.reasons;
    return TRUE;
}

/* 把原因位翻成界面文案；多项用全角分号连接，全部可用时返回空串。 */
static void selection_reason_text(DWORD reasons, WCHAR *out, DWORD cap) {
    static const DWORD bits[] = {
        CX_SELECTION_REASON_PORT_PACKED,
        CX_SELECTION_REASON_PROXY_ARCH,
        CX_SELECTION_REASON_PROXY_WRITABLE,
        CX_SELECTION_REASON_PROXY_NO_IMPORT,
        CX_SELECTION_REASON_PROXY_NO_DLL
    };
    static const WCHAR *const texts[] = {
        L"端口注入不可用：客户端已加壳，命令行调试开关会被忽略",
        L"DLL 代理不可用：客户端不是 x86 程序",
        L"DLL 代理不可用：客户端目录不可写",
        L"DLL 代理不可用：客户端没有导入可用代理载体",
        L"DLL 代理不可用：未找到代理 DLL（放到 hook\\<载体>.dll 后重开）"
    };
    DWORD used = 0;
    int i, k;
    if (!out || cap < 2) return;
    out[0] = 0;
    for (i = 0; i < (int)(sizeof(bits) / sizeof(bits[0])); ++i) {
        if (!(reasons & bits[i])) continue;
        if (used && used + 2 < cap) { out[used++] = L'；'; out[used] = 0; }
        for (k = 0; texts[i][k] && used + 1 < cap; ++k) out[used++] = texts[i][k];
        out[used] = 0;
    }
}
void cx_selection_reason_text(DWORD reasons, WCHAR *out, DWORD cap) {
    selection_reason_text(reasons, out, cap);
}
static void selection_layout(SELECTION_WINDOW *state) {
    RECT rect;
    int width, height, margin, right, top, titleHeight, headingTop, headingHeight;
    int columnsTop, columnsHeight, listTop, listHeight, buttonTop, buttonHeight;
    int buttonWidth, buttonGap, chooseWidth, cancelWidth, chooseX, cancelX;
    GetClientRect(state->window, &rect); width = rect.right; height = rect.bottom;
    margin = selection_scale(28);
    right = width - margin;
    top = selection_scale(20);
    titleHeight = selection_scale(34);
    headingTop = top + titleHeight + selection_scale(2);
    headingHeight = selection_scale(26);
    columnsTop = headingTop + headingHeight + selection_scale(14);
    columnsHeight = selection_scale(24);
    listTop = columnsTop + columnsHeight + selection_scale(6);
    buttonHeight = selection_scale(40);
    buttonTop = height - selection_scale(22) - buttonHeight;
    if (state->localFileOnly) listHeight = buttonTop - selection_scale(18) - listTop;
    else listHeight = buttonTop - selection_scale(98) - listTop;
    if (listHeight < selection_scale(72)) listHeight = selection_scale(72);
    MoveWindow(state->title, margin, top, right - margin, titleHeight, TRUE);
    MoveWindow(state->heading, margin, headingTop, right - margin, headingHeight, TRUE);
    MoveWindow(state->columns, margin, columnsTop, right - margin, columnsHeight, TRUE);
    MoveWindow(state->list, margin, listTop, right - margin, listHeight, TRUE);
    if (!state->localFileOnly) {
        int settingsTop = buttonTop - selection_scale(56);
        int statusTop = settingsTop - selection_scale(32);
        MoveWindow(state->status, margin, statusTop, right - margin, selection_scale(24), TRUE);
        MoveWindow(state->injectLabel, margin, settingsTop, selection_scale(80), selection_scale(28), TRUE);
        MoveWindow(state->injectCombo, margin + selection_scale(80), settingsTop, selection_scale(220), selection_scale(200), TRUE);
        SendMessageW(state->injectCombo, CB_SETDROPPEDWIDTH, (WPARAM)selection_scale(340), 0);
        MoveWindow(state->carrierLabel, margin + selection_scale(318), settingsTop, selection_scale(94), selection_scale(28), TRUE);
        MoveWindow(state->carrierCombo, margin + selection_scale(414), settingsTop, selection_scale(260), selection_scale(200), TRUE);
        SendMessageW(state->carrierCombo, CB_SETDROPPEDWIDTH, (WPARAM)selection_scale(340), 0);
    }
    buttonWidth = selection_scale(118);
    buttonGap = selection_scale(12);
    chooseWidth = selection_scale(126);
    cancelWidth = selection_scale(88);
    cancelX = right - cancelWidth;
    chooseX = cancelX - buttonGap - chooseWidth;
    MoveWindow(state->browse, margin, buttonTop, buttonWidth, buttonHeight, TRUE);
    MoveWindow(state->scanAll, margin + buttonWidth + buttonGap, buttonTop, buttonWidth, buttonHeight, TRUE);
    MoveWindow(state->choose, chooseX, buttonTop, chooseWidth, buttonHeight, TRUE);
    MoveWindow(state->cancel, cancelX, buttonTop, cancelWidth, buttonHeight, TRUE);
}

static HWND selection_control(SELECTION_WINDOW *state, DWORD style, const WCHAR *kind,
                               const WCHAR *title, int id) {
    HWND control = CreateWindowExW(0, kind, title, WS_CHILD | WS_VISIBLE | style,
        0, 0, 0, 0, state->window, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    if (control && state->font) SendMessageW(control, WM_SETFONT, (WPARAM)state->font, FALSE);
    return control;
}

/* 代理载体只对 dll-proxy 有意义：DLL 代理靠载体 DLL 侧加载，端口命令行走
   --remote-debugging-port，不装任何代理 DLL。auto 的载体也由宿主按导入表解析。
   因此只有显式 dll-proxy 展开载体列表；auto 与 cdp-port 都只剩"自动（按导入表）"并禁用。 */
static void selection_fill_carriers(SELECTION_WINDOW *state, BOOL includeCarriers) {
    int i;
    SendMessageW(state->carrierCombo, CB_RESETCONTENT, 0, 0);
    SendMessageW(state->carrierCombo, CB_ADDSTRING, 0, (LPARAM)L"自动（按导入表）");
    if (includeCarriers) {
        for (i = 0; i < selection_carrier_count; ++i) {
            WCHAR text[96];
            BOOL disabled = (state->carrierDisabledMask & (1u << (i + 1))) != 0;
            lstrcpynW(text, selection_carrier_names[i], 48);
            lstrcatW(text, L".dll");
            if (disabled) lstrcatW(text, L"（不可用）");
            SendMessageW(state->carrierCombo, CB_ADDSTRING, 0, (LPARAM)text);
        }
    }
    state->lastCarrierIndex = 0;
    lstrcpynW(state->proxyCarrier, L"auto", 16);
    SendMessageW(state->carrierCombo, CB_SETCURSEL, 0, 0);
}

/* 依据当前选中的客户端刷新两个下拉框的可选状态（0 位表示"自动"，永远可用）。 */
static void selection_apply_caps(SELECTION_WINDOW *state) {
    LRESULT index = SendMessageW(state->list, LB_GETCURSEL, 0, 0);
    DWORD reasons = 0;
    WCHAR reasonText[320];
    if (index == LB_ERR || !state->candidates || (DWORD)index >= state->candidates->count) return;
    cx_selection_client_caps(state->candidates->items[index].path, &state->injectDisabledMask,
                             &state->carrierDisabledMask, &reasons);
    state->statusReasons = reasons;
    /* 当前选择若被禁用，回退到自动 */
    {
        LRESULT inj = SendMessageW(state->injectCombo, CB_GETCURSEL, 0, 0);
        if (inj > 0 && (state->injectDisabledMask & (1u << inj))) {
            SendMessageW(state->injectCombo, CB_SETCURSEL, 0, 0);
            lstrcpynW(state->injectMode, L"auto", 16);
            inj = 0;
        }
        state->lastInjectIndex = (int)(inj >= 0 ? inj : 0);
    }
    {
        static const WCHAR *const injectLabels[3] = { L"自动（推荐）", L"端口命令行（cdp-port）", L"DLL 代理（dll-proxy）" };

        int i;
        for (i = 0; i < 3; ++i) {
            WCHAR text[96];
            BOOL disabled = (state->injectDisabledMask & (1u << i)) != 0;
            if (i == 0) lstrcpynW(text, injectLabels[i], 96);
            else wsprintfW(text, disabled ? L"%s（不可用）" : L"%s", injectLabels[i]);
            SendMessageW(state->injectCombo, CB_DELETESTRING, (WPARAM)i, 0);
            SendMessageW(state->injectCombo, CB_INSERTSTRING, (WPARAM)i, (LPARAM)text);
        }
        SendMessageW(state->injectCombo, CB_SETCURSEL, (WPARAM)state->lastInjectIndex, 0);
    }
    selection_fill_carriers(state, state->lastInjectIndex == 2);
    EnableWindow(state->carrierCombo, state->lastInjectIndex == 2);
    InvalidateRect(state->injectCombo, NULL, TRUE);
    InvalidateRect(state->carrierCombo, NULL, TRUE);
    /* 原因提示行默认关闭：只有 --show-inject-reasons 才解释灰化原因。 */
    selection_reason_text(reasons, reasonText, 320);
    if (state->status) {
        if (state->explainReasons) {
            SetWindowTextW(state->status, reasonText);
            ShowWindow(state->status, reasonText[0] ? SW_SHOW : SW_HIDE);
        } else {
            SetWindowTextW(state->status, L"");
            ShowWindow(state->status, SW_HIDE);
        }
    }
}
BOOL cx_selection_local_drive(const WCHAR *path) {
    WCHAR root[] = L"A:\\";
    UINT type;
    if (!path || !((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z'))
        || path[1] != L':' || path[2] != L'\\') return FALSE;
    root[0] = path[0];
    type = GetDriveTypeW(root);
    return type == DRIVE_FIXED || type == DRIVE_REMOVABLE || type == DRIVE_CDROM || type == DRIVE_RAMDISK;
}

static BOOL selection_accept(SELECTION_WINDOW *state, const WCHAR *path) {
    CX_DISCOVERY_RESULT checked;
    DWORD attributes;
    BOOL valid;
    if (state->localFileOnly && !cx_selection_local_drive(path)) {
        MessageBoxW(state->window, L"请选择本机磁盘上的 CXExam.exe。", selection_title(state), MB_OK | MB_ICONERROR);
        return FALSE;
    }
    cx_discovery_init(&checked);
    attributes = path ? GetFileAttributesW(path) : INVALID_FILE_ATTRIBUTES;
    valid = attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY)
        && cx_discovery_resolve_client(path, state->hostIs32Bit, &checked, state->error, state->errorCap)
        && checked.count == 1;
    if (valid && !selection_copy(state->out, state->outCap, checked.items[0].path)) {
        selection_error(state, L"客户端路径超出输出缓冲区长度。"); valid = FALSE;
    }
    cx_discovery_free(&checked);
    if (!valid) {
        if (!state->error || !state->errorCap || !state->error[0]) selection_error(state, L"请选择有效且架构兼容的 CXExam.exe 文件。");
        MessageBoxW(state->window, state->error && state->errorCap && state->error[0] ? state->error : L"无法使用该客户端。",
            selection_title(state), MB_OK | MB_ICONERROR);
        return FALSE;
    }
    if (!state->localFileOnly) {
        lstrcpynW(selection_last_inject_mode, state->injectMode[0] ? state->injectMode : L"auto", 16);
        lstrcpynW(selection_last_carrier, state->proxyCarrier[0] ? state->proxyCarrier : L"auto", 16);
    }
    state->result = CX_SELECTION_SELECTED;
    if (state->error && state->errorCap) state->error[0] = 0;
    DestroyWindow(state->window);
    return TRUE;
}

static void selection_browse(SELECTION_WINDOW *state) {
    OPENFILENAMEW dialog;
    WCHAR *path = (WCHAR *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_DISCOVERY_MAX_PATH * sizeof(WCHAR));
    if (!path) { selection_error(state, L"无法分配文件选择缓冲区。"); return; }
    ZeroMemory(&dialog, sizeof(dialog));
    dialog.lStructSize = sizeof(dialog); dialog.hwndOwner = state->window;
    dialog.lpstrFilter = L"考试客户端 (CXExam.exe)\0CXExam.exe\0可执行文件 (*.exe)\0*.exe\0\0";
    dialog.lpstrFile = path; dialog.nMaxFile = CX_DISCOVERY_MAX_PATH;
    dialog.lpstrTitle = L"选择 CXExam.exe";
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_EXPLORER | OFN_HIDEREADONLY;
    if (state->localFileOnly) dialog.Flags |= OFN_NONETWORKBUTTON | OFN_NODEREFERENCELINKS | OFN_DONTADDTORECENT;
    if (GetOpenFileNameW(&dialog)) selection_accept(state, path);
    else if (CommDlgExtendedError()) {
        selection_error(state, L"系统文件选择窗口无法打开。");
        MessageBoxW(state->window, state->error && state->errorCap && state->error[0] ? state->error : L"系统文件选择窗口无法打开。",
            selection_title(state), MB_OK | MB_ICONERROR);
    }
    HeapFree(GetProcessHeap(), 0, path);
}

static LRESULT CALLBACK selection_proc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    SELECTION_WINDOW *state = (SELECTION_WINDOW *)GetWindowLongPtrW(window, GWLP_USERDATA);
    if (message == WM_NCCREATE) {
        state = (SELECTION_WINDOW *)((CREATESTRUCTW *)lParam)->lpCreateParams;
        state->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, (LONG_PTR)state);
    }
    if (!state) return DefWindowProcW(window, message, wParam, lParam);
    if (message == WM_CREATE) {
        state->title = selection_control(state, 0, L"STATIC", L"选择考试客户端", -1);
        if (state->title && state->titleFont) SendMessageW(state->title, WM_SETFONT, (WPARAM)state->titleFont, FALSE);
        state->heading = selection_control(state, 0, L"STATIC",
            state->notice && state->notice[0] ? state->notice : selectionHeadingDefault, 0);
        state->columns = selection_control(state, 0, L"STATIC", L"序号 / 架构 / 文件版本 / 完整路径", 0);
        state->list = selection_control(state, WS_TABSTOP | WS_BORDER | WS_VSCROLL | WS_HSCROLL
            | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | LBS_USETABSTOPS, L"LISTBOX", L"", SELECTION_LIST);
        state->browse = selection_control(state, WS_TABSTOP | BS_PUSHBUTTON, L"BUTTON", L"手动浏览…", SELECTION_BROWSE);
        state->scanAll = selection_control(state, WS_TABSTOP | BS_PUSHBUTTON, L"BUTTON", L"全盘扫描", SELECTION_SCAN_ALL);
        state->choose = selection_control(state, WS_TABSTOP | BS_DEFPUSHBUTTON, L"BUTTON", L"确认并启动", IDOK);
        state->cancel = selection_control(state, WS_TABSTOP | BS_PUSHBUTTON, L"BUTTON", L"取消", IDCANCEL);
        cx_ui_button(state->browse, CX_UI_SECONDARY);
        cx_ui_button(state->scanAll, CX_UI_SECONDARY);
        cx_ui_button(state->choose, CX_UI_PRIMARY);
        cx_ui_button(state->cancel, CX_UI_QUIET);
        if (!state->title || !state->heading || !state->columns || !state->list || !state->browse || !state->scanAll || !state->choose || !state->cancel
            || !selection_fill(state)) { selection_error(state, L"无法创建原生客户端选择控件。"); return -1; }
        if (state->localFileOnly) { selection_layout(state); return 0; }
        state->injectLabel = selection_control(state, SS_LEFT, L"STATIC", L"注入方式：", -1);
        state->injectCombo = selection_control(state, CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL, L"COMBOBOX", L"", SELECTION_INJECT);
        if (state->injectLabel && state->injectCombo) {
            SendMessageW(state->injectCombo, CB_ADDSTRING, 0, (LPARAM)L"自动（推荐）");
            SendMessageW(state->injectCombo, CB_ADDSTRING, 0, (LPARAM)L"端口命令行（cdp-port）");
            SendMessageW(state->injectCombo, CB_ADDSTRING, 0, (LPARAM)L"DLL 代理（dll-proxy）");
            SendMessageW(state->injectCombo, CB_SETCURSEL, 0, 0);
            lstrcpynW(state->injectMode, L"auto", 16);
        } else { selection_error(state, L"无法创建注入方式选择控件。"); return -1; }
        state->carrierLabel = selection_control(state, SS_LEFT, L"STATIC", L"代理载体：", -1);
        state->carrierCombo = selection_control(state, CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL, L"COMBOBOX", L"", SELECTION_CARRIER);
        state->status = selection_control(state, SS_LEFT | SS_NOPREFIX, L"STATIC", L"", -1);
        if (state->carrierLabel && state->carrierCombo) {
            SendMessageW(state->carrierCombo, CB_ADDSTRING, 0, (LPARAM)L"自动（按导入表）");
            SendMessageW(state->carrierCombo, CB_SETCURSEL, 0, 0);
            lstrcpynW(state->proxyCarrier, L"auto", 16);
            EnableWindow(state->carrierCombo, FALSE);
        } else { selection_error(state, L"无法创建代理载体选择控件。"); return -1; }
        if (!state->status) { selection_error(state, L"无法创建注入方式提示控件。"); return -1; }
        ShowWindow(state->status, SW_HIDE);
        selection_apply_caps(state);
        selection_layout(state); return 0;
    }
    if (message == WM_CTLCOLORSTATIC) {
        HWND control = (HWND)lParam;
        COLORREF color = control == state->title || control == state->status ? CX_UI_TEXT : CX_UI_MUTED;
        return (LRESULT)cx_ui_static((HDC)wParam, color);
    }
    if (message == WM_SIZE) { selection_layout(state); return 0; }
    if (message == WM_GETMINMAXINFO) {
        MINMAXINFO *info = (MINMAXINFO *)lParam;
        info->ptMinTrackSize.x = selection_scale(640); info->ptMinTrackSize.y = selection_scale(420); return 0;
    }
    if (message == WM_MEASUREITEM) {
        MEASUREITEMSTRUCT *measure = (MEASUREITEMSTRUCT *)lParam;
        if (measure && (measure->CtlID == SELECTION_INJECT || measure->CtlID == SELECTION_CARRIER)) {
            measure->itemHeight = (UINT)selection_scale(22);
            return TRUE;
        }
    }
    if (message == WM_DRAWITEM) {
        DRAWITEMSTRUCT *drawItem = (DRAWITEMSTRUCT *)lParam;
        if (drawItem && (drawItem->CtlID == SELECTION_INJECT || drawItem->CtlID == SELECTION_CARRIER)) {
            WCHAR text[64];
            HGDIOBJ previous;
            DWORD mask = drawItem->CtlID == SELECTION_INJECT ? state->injectDisabledMask : state->carrierDisabledMask;
            BOOL disabled = (drawItem->itemState & ODS_DISABLED) != 0
                || (drawItem->itemID != (UINT)-1 && drawItem->itemID < 32 && (mask & (1u << drawItem->itemID)) != 0);
            text[0] = 0;
            if (drawItem->itemID != (UINT)-1) SendMessageW(drawItem->hwndItem, CB_GETLBTEXT, drawItem->itemID, (LPARAM)text);
            FillRect(drawItem->hDC, &drawItem->rcItem, (HBRUSH)(COLOR_WINDOW + 1));
            if ((drawItem->itemState & ODS_SELECTED) && !disabled) FillRect(drawItem->hDC, &drawItem->rcItem, (HBRUSH)(COLOR_HIGHLIGHT + 1));
            SetBkMode(drawItem->hDC, TRANSPARENT);
            SetTextColor(drawItem->hDC, disabled ? GetSysColor(COLOR_GRAYTEXT)
                : ((drawItem->itemState & ODS_SELECTED) ? GetSysColor(COLOR_HIGHLIGHTTEXT) : GetSysColor(COLOR_WINDOWTEXT)));
            previous = state->font ? SelectObject(drawItem->hDC, state->font) : NULL;
            {
                RECT textRect = drawItem->rcItem;
                textRect.left += selection_scale(6);
                DrawTextW(drawItem->hDC, text, -1, &textRect, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            }
            if (drawItem->itemState & ODS_FOCUS) DrawFocusRect(drawItem->hDC, &drawItem->rcItem);
            if (previous) SelectObject(drawItem->hDC, previous);
            return TRUE;
        }
    }
    if (message == WM_COMMAND) {
        int command = LOWORD(wParam);
        if (command == IDCANCEL) { DestroyWindow(window); return 0; }
        if (command == SELECTION_BROWSE) { selection_browse(state); return 0; }
        if (state->injectCombo && command == SELECTION_INJECT && HIWORD(wParam) == CBN_SELCHANGE) {
            LRESULT pick = SendMessageW(state->injectCombo, CB_GETCURSEL, 0, 0);
            if (pick > 0 && (state->injectDisabledMask & (1u << pick))) {
                MessageBeep(MB_ICONWARNING);
                SendMessageW(state->injectCombo, CB_SETCURSEL, (WPARAM)state->lastInjectIndex, 0);
                return 0;
            }
            state->lastInjectIndex = (int)(pick >= 0 ? pick : 0);
            lstrcpynW(state->injectMode, pick == 1 ? L"cdp-port" : (pick == 2 ? L"dll-proxy" : L"auto"), 16);
            /* 只有显式 dll-proxy 展开载体列表；自动与端口命令行都只剩"自动（按导入表）"。 */
            selection_fill_carriers(state, pick == 2);
            EnableWindow(state->carrierCombo, pick == 2);
            return 0;
        }
        if (state->carrierCombo && command == SELECTION_CARRIER && HIWORD(wParam) == CBN_SELCHANGE) {
            LRESULT pick = SendMessageW(state->carrierCombo, CB_GETCURSEL, 0, 0);
            if (pick < 0 || pick > selection_carrier_count) pick = 0;
            if (state->carrierDisabledMask & (1u << pick)) {
                MessageBeep(MB_ICONWARNING);
                SendMessageW(state->carrierCombo, CB_SETCURSEL, (WPARAM)state->lastCarrierIndex, 0);
                return 0;
            }
            state->lastCarrierIndex = (int)pick;
            lstrcpynW(state->proxyCarrier, pick == 0 ? L"auto" : selection_carrier_names[pick - 1], 16);
            return 0;
        }
        if (command == SELECTION_LIST && HIWORD(wParam) == LBN_SELCHANGE) {
            if (!state->localFileOnly) selection_apply_caps(state);
            return 0;
        }
        if (command == SELECTION_SCAN_ALL) {
            state->result = CX_SELECTION_SCAN_ALL; DestroyWindow(window); return 0;
        }
        if (command == IDOK || (command == SELECTION_LIST && HIWORD(wParam) == LBN_DBLCLK)) {
            LRESULT index = SendMessageW(state->list, LB_GETCURSEL, 0, 0);
            if (index != LB_ERR && state->candidates && (DWORD)index < state->candidates->count)
                selection_accept(state, state->candidates->items[index].path);
            return 0;
        }
    }
    if (message == WM_TIMER && wParam == SELECTION_TIMER) { DestroyWindow(window); return 0; }
    if (message == WM_CLOSE) { DestroyWindow(window); return 0; }
    if (message == WM_DESTROY) { KillTimer(window, SELECTION_TIMER); state->finished = TRUE; return 0; }
    return DefWindowProcW(window, message, wParam, lParam);
}

static BOOL selection_create(SELECTION_WINDOW *state) {
    WNDCLASSEXW windowClass;
    RECT work;
    int width = selection_scale(980), height = selection_scale(560);
    if (!state->localFileOnly) selection_ensure_carriers();
    ZeroMemory(&windowClass, sizeof(windowClass));
    windowClass.cbSize = sizeof(windowClass); windowClass.lpfnWndProc = selection_proc;
    windowClass.hInstance = GetModuleHandleW(NULL); windowClass.hCursor = LoadCursorW(NULL, IDC_ARROW);
    windowClass.hIcon = selection_app_icon(); windowClass.hIconSm = windowClass.hIcon;
    windowClass.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1); windowClass.lpszClassName = selectionClass;
    if (!RegisterClassExW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        selection_error(state, L"无法注册原生客户端选择窗口。"); return FALSE;
    }
    if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) {
        work.left = work.top = 0; work.right = GetSystemMetrics(SM_CXSCREEN); work.bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    if (width > work.right - work.left) width = work.right - work.left;
    if (height > work.bottom - work.top) height = work.bottom - work.top;
    state->font = cx_ui_font(selection_ui_dpi(), 16, FALSE);
    state->titleFont = cx_ui_font(selection_ui_dpi(), 22, TRUE);
    if (!state->font || !state->titleFont) return FALSE;
    state->window = CreateWindowExW(WS_EX_CONTROLPARENT, selectionClass, selection_title(state),
        WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX,
        work.left + (work.right - work.left - width) / 2, work.top + (work.bottom - work.top - height) / 2,
        width, height, NULL, NULL, GetModuleHandleW(NULL), state);
    if (!state->window) { selection_error(state, L"无法创建原生客户端选择窗口。"); return FALSE; }
    selection_window_icon(state->window);
    state->result = CX_SELECTION_CANCELLED;
    return TRUE;
}

static DWORD selection_auto_close(void) {
    WCHAR text[16]; DWORD length, value = 0, i;
    length = GetEnvironmentVariableW(L"CXPLUS_NATIVE_SELECTION_AUTO_CLOSE_MS", text, 16);
    if (!length || length >= 16) return 0;
    for (i = 0; i < length; ++i) {
        if (text[i] < L'0' || text[i] > L'9' || value > 6000) return 0;
        value = value * 10 + (DWORD)(text[i] - L'0');
    }
    return value >= 50 && value <= 60000 ? value : 0;
}

static void selection_dispose_fonts(SELECTION_WINDOW *state) {
    if (state->font) { DeleteObject(state->font); state->font = NULL; }
    if (state->titleFont) { DeleteObject(state->titleFont); state->titleFont = NULL; }
}

static CX_SELECTION_STATUS selection_show(const CX_DISCOVERY_RESULT *candidates,
                                          BOOL hostIs32Bit, const WCHAR *notice,
                                          BOOL localFileOnly, BOOL explainReasons,
                                          WCHAR *out, DWORD outCap,
                                          WCHAR *error, DWORD errorCap) {
    SELECTION_WINDOW state;
    MSG message;
    DWORD closeMs;
    int received;
    SYSTEM_INFO system;
    ZeroMemory(&state, sizeof(state));
    if (out && outCap) out[0] = 0;
    if (error && errorCap) error[0] = 0;
    state.error = error; state.errorCap = errorCap;
    if (!out || !outCap || (candidates && ((candidates->count && !candidates->items)
        || candidates->count > CX_DISCOVERY_MAX_CANDIDATES))) {
        selection_error(&state, L"客户端选择参数无效。"); return CX_SELECTION_ERROR;
    }
    state.candidates = candidates; state.hostIs32Bit = hostIs32Bit; state.notice = notice;
    state.localFileOnly = localFileOnly;
    state.explainReasons = explainReasons ? TRUE : FALSE;
    state.out = out; state.outCap = outCap;
    GetNativeSystemInfo(&system);
    if (system.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL) state.hostIs32Bit = TRUE;
    if (!selection_create(&state)) { selection_dispose_fonts(&state); return CX_SELECTION_ERROR; }
    closeMs = selection_auto_close();
    if (closeMs && !SetTimer(state.window, SELECTION_TIMER, closeMs, NULL)) {
        selection_error(&state, L"无法创建自动关闭测试计时器。");
        DestroyWindow(state.window); selection_dispose_fonts(&state); return CX_SELECTION_ERROR;
    }
    ShowWindow(state.window, SW_SHOWNORMAL); UpdateWindow(state.window);
    SetFocus(IsWindowEnabled(state.list) ? state.list : state.browse);
    while (!state.finished) {
        received = GetMessageW(&message, NULL, 0, 0);
        if (received <= 0) {
            if (received < 0) { selection_error(&state, L"原生客户端选择消息处理失败。"); state.result = CX_SELECTION_ERROR; }
            else PostQuitMessage((int)message.wParam);
            DestroyWindow(state.window); break;
        }
        if (!IsDialogMessageW(state.window, &message)) { TranslateMessage(&message); DispatchMessageW(&message); }
    }
    selection_dispose_fonts(&state);
    if (state.result == CX_SELECTION_CANCELLED && error && errorCap) error[0] = 0;
    return state.result;
}

CX_SELECTION_STATUS cx_select_client(const CX_DISCOVERY_RESULT *candidates,
                                     BOOL hostIs32Bit, const WCHAR *notice,
                                     BOOL explainReasons,
                                     WCHAR *out, DWORD outCap,
                                     WCHAR *error, DWORD errorCap) {
    return selection_show(candidates, hostIs32Bit, notice, FALSE, explainReasons, out, outCap, error, errorCap);
}

CX_SELECTION_STATUS cx_select_local_client(const CX_DISCOVERY_RESULT *candidates,
                                           BOOL hostIs32Bit, const WCHAR *notice,
                                           WCHAR *out, DWORD outCap,
                                           WCHAR *error, DWORD errorCap) {
    return selection_show(candidates, hostIs32Bit, notice, TRUE, FALSE, out, outCap, error, errorCap);
}

BOOL cx_selection_probe(const CX_DISCOVERY_RESULT *candidates, BOOL hostIs32Bit,
                         const WCHAR *notice, BOOL explainReasons,
                         CX_SELECTION_PROBE *probe,
                         WCHAR *error, DWORD errorCap) {
    SELECTION_WINDOW state;
    WCHAR title[128], heading[512];
    ZeroMemory(&state, sizeof(state)); state.candidates = candidates;
    state.hostIs32Bit = hostIs32Bit; state.notice = notice;
    state.explainReasons = explainReasons ? TRUE : FALSE;
    state.error = error; state.errorCap = errorCap;
    if (error && errorCap) error[0] = 0;
    if (!probe || (candidates && ((candidates->count && !candidates->items)
        || candidates->count > CX_DISCOVERY_MAX_CANDIDATES))) {
        selection_error(&state, L"客户端选择探针参数无效。"); return FALSE;
    }
    ZeroMemory(probe, sizeof(*probe));
    if (!selection_create(&state)) { selection_dispose_fonts(&state); return FALSE; }
    probe->itemCount = (DWORD)SendMessageW(state.list, LB_GETCOUNT, 0, 0);
    probe->selectedIndex = (LONG)SendMessageW(state.list, LB_GETCURSEL, 0, 0);
    probe->browseAvailable = IsWindow(state.browse) && IsWindowEnabled(state.browse);
    probe->scanAllAvailable = IsWindow(state.scanAll) && IsWindowEnabled(state.scanAll);
    probe->unicodeWindow = IsWindowUnicode(state.window);
    GetWindowTextW(state.window, title, 128); probe->titleMatches = lstrcmpW(title, selectionTitle) == 0;
    {
        HICON icon = selection_app_icon();
        probe->classIconsMatch = icon && (HICON)GetClassLongPtrW(state.window, GCLP_HICON) == icon
            && (HICON)GetClassLongPtrW(state.window, GCLP_HICONSM) == icon;
        probe->windowIconsMatch = icon && (HICON)SendMessageW(state.window, WM_GETICON, ICON_BIG, 0) == icon
            && (HICON)SendMessageW(state.window, WM_GETICON, ICON_SMALL, 0) == icon;
    }
    probe->layoutScale = selection_ui_dpi();
    {
        WCHAR titleText[64];
        LOGFONTW titleLog;
        HFONT titleHandle;
        HDC dc;
        probe->titlePresent = IsWindow(state.title) && GetWindowTextW(state.title, titleText, ARRAYSIZE(titleText)) > 0
            && !lstrcmpW(titleText, L"选择考试客户端");
        titleHandle = IsWindow(state.title) ? (HFONT)SendMessageW(state.title, WM_GETFONT, 0, 0) : NULL;
        ZeroMemory(&titleLog, sizeof(titleLog));
        probe->titleBold = titleHandle && GetObjectW(titleHandle, sizeof(titleLog), &titleLog) == sizeof(titleLog)
            && titleLog.lfWeight >= FW_BOLD;
        probe->buttonsThemed = (INT_PTR)GetPropW(state.browse, CX_UI_ROLE) == CX_UI_SECONDARY
            && (INT_PTR)GetPropW(state.scanAll, CX_UI_ROLE) == CX_UI_SECONDARY
            && (INT_PTR)GetPropW(state.choose, CX_UI_ROLE) == CX_UI_PRIMARY
            && (INT_PTR)GetPropW(state.cancel, CX_UI_ROLE) == CX_UI_QUIET;
        dc = GetDC(state.window);
        probe->staticUsesWindowBrush = dc && SendMessageW(state.window, WM_CTLCOLORSTATIC, (WPARAM)dc,
            (LPARAM)state.title) == (LRESULT)GetSysColorBrush(COLOR_WINDOW);
        if (dc) ReleaseDC(state.window, dc);
    }
    probe->injectOptionCount = IsWindow(state.injectCombo) ? (DWORD)SendMessageW(state.injectCombo, CB_GETCOUNT, 0, 0) : 0;
    probe->injectSelectedIndex = IsWindow(state.injectCombo) ? (LONG)SendMessageW(state.injectCombo, CB_GETCURSEL, 0, 0) : -1;
    probe->carrierOptionCount = IsWindow(state.carrierCombo) ? (DWORD)SendMessageW(state.carrierCombo, CB_GETCOUNT, 0, 0) : 0;
    probe->carrierSelectedIndex = IsWindow(state.carrierCombo) ? (LONG)SendMessageW(state.carrierCombo, CB_GETCURSEL, 0, 0) : -1;
    probe->statusControlPresent = IsWindow(state.status) != 0;
    /* 探针窗口本身不显示，IsWindowVisible 恒为假；这里看控件自身的 WS_VISIBLE。 */
    probe->statusShown = IsWindow(state.status) && (GetWindowLongW(state.status, GWL_STYLE) & WS_VISIBLE) != 0;
    probe->statusReasons = state.statusReasons;
    probe->carrierAutoOnly = probe->carrierOptionCount == 1;
    if (IsWindow(state.carrierCombo) && IsWindow(state.injectCombo)) {
        /* 通过真实切换路径核对端口命令行下载体下拉的项数与可用状态，随后恢复自动模式。 */
        SendMessageW(state.injectCombo, CB_SETCURSEL, 1, 0);
        SendMessageW(state.window, WM_COMMAND, MAKEWPARAM(SELECTION_INJECT, CBN_SELCHANGE), (LPARAM)state.injectCombo);
        probe->carrierOptionCountForCdpPort = (DWORD)SendMessageW(state.carrierCombo, CB_GETCOUNT, 0, 0);
        probe->carrierEnabledForCdpPort = IsWindowEnabled(state.carrierCombo) ? TRUE : FALSE;
        /* 注入方式切到端口命令行后，宿主实际收到的载体必须是 auto。 */
        probe->carrierForCdpPort = lstrcmpW(state.proxyCarrier, L"auto") == 0;
        SendMessageW(state.injectCombo, CB_SETCURSEL, 0, 0);
        SendMessageW(state.window, WM_COMMAND, MAKEWPARAM(SELECTION_INJECT, CBN_SELCHANGE), (LPARAM)state.injectCombo);
    }
    if (IsWindow(state.carrierCombo)) {
        /* 这里直接重建控件内容取计数，不改动用户选择。 */
        selection_fill_carriers(&state, TRUE);
        probe->carrierOptionCountForProxy = (DWORD)SendMessageW(state.carrierCombo, CB_GETCOUNT, 0, 0);
        selection_fill_carriers(&state, FALSE);
    }
    if (IsWindow(state.carrierCombo)) {
        WCHAR firstCarrier[64];
        LRESULT length = SendMessageW(state.carrierCombo, CB_GETLBTEXTLEN, 0, 0);
        if (length >= 0 && length < 64 && SendMessageW(state.carrierCombo, CB_GETLBTEXT, 0, (LPARAM)firstCarrier) != CB_ERR)
            probe->carrierAutoPresent = lstrcmpW(firstCarrier, L"自动（按导入表）") == 0;
    }
    {
        RECT comboRect = {0,0,0,0};
        if (IsWindow(state.injectCombo) && GetWindowRect(state.injectCombo, &comboRect)) {
            probe->injectComboWidth = comboRect.right - comboRect.left;
            probe->injectComboHeight = comboRect.bottom - comboRect.top;
        }
    }
    GetWindowTextW(state.heading, heading, 512);
    probe->noticeShown = notice && notice[0]
        ? lstrcmpW(heading, notice) == 0
        : lstrcmpW(heading, selectionHeadingDefault) == 0;
    DestroyWindow(state.window);
    selection_dispose_fonts(&state);
    return TRUE;
}

/* ---- Full disk scan progress window (own thread) ---- */

#define SCAN_PROGRESS_UPDATE (WM_APP + 1)
#define SCAN_PROGRESS_CANCEL_ID 1201
#define SCAN_PROGRESS_DETAIL_ID 1202
#define SCAN_PROGRESS_AUTO_TIMER 1203

struct CX_SCAN_PROGRESS {
    HANDLE thread;
    DWORD threadId;
    HANDLE ready;
    HWND window;
    HWND detailControl;
    HFONT font;
    volatile LONG directories;
    volatile LONG candidates;
    volatile LONG cancelRequested;
    volatile LONG finished;
    volatile LONG visible;
    BOOL hidden;
    DWORD autoCancelMs;
};

static BOOL scan_progress_registered;

static DWORD scan_progress_env_number(const WCHAR *name, DWORD fallback) {
    WCHAR text[32];
    DWORD value = 0, index = 0, length;
    length = GetEnvironmentVariableW(name, text, 32);
    if (!length || length >= 32) return fallback;
    while (index < length && text[index] >= L'0' && text[index] <= L'9') {
        value = value * 10 + (DWORD)(text[index] - L'0');
        if (value > 600000) return fallback;
        ++index;
    }
    if (!index || index != length) return fallback;
    return value;
}

static void scan_progress_detail(WCHAR *out, DWORD cap, DWORD directories, DWORD candidates) {
    WCHAR *at = out;
    if (!out || cap < 64) { if (out && cap) out[0] = 0; return; }
    at = selection_append(at, L"已检查 ");
    at = selection_number(at, directories);
    at = selection_append(at, L" 个目录，发现 ");
    at = selection_number(at, candidates);
    at = selection_append(at, L" 个候选。");
    *at = 0;
}

static LRESULT CALLBACK scan_progress_proc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    CX_SCAN_PROGRESS *state = (CX_SCAN_PROGRESS *)GetWindowLongPtrW(window, GWLP_USERDATA);
    if (message == WM_NCCREATE) {
        CREATESTRUCTW *create = (CREATESTRUCTW *)lParam;
        state = (CX_SCAN_PROGRESS *)create->lpCreateParams;
        SetWindowLongPtrW(window, GWLP_USERDATA, (LONG_PTR)state);
    }
    if (!state) return DefWindowProcW(window, message, wParam, lParam);
    if (message == WM_CREATE) {
        HINSTANCE instance = GetModuleHandleW(NULL);
        HFONT font;
        HWND heading, detail, cancel;
        WCHAR detailText[160];
        font = CreateFontW(-selection_scale(16), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
        if (!font) font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        state->font = font;
        heading = CreateWindowExW(0, L"STATIC", L"正在全盘扫描固定磁盘根目录…",
                                  WS_CHILD | WS_VISIBLE, selection_scale(18), selection_scale(16),
                                  selection_scale(420), selection_scale(26), window, NULL, instance, NULL);
        scan_progress_detail(detailText, 160, 0, 0);
        detail = CreateWindowExW(0, L"STATIC", detailText, WS_CHILD | WS_VISIBLE,
                                 selection_scale(18), selection_scale(52), selection_scale(420), selection_scale(40),
                                 window, (HMENU)(INT_PTR)SCAN_PROGRESS_DETAIL_ID, instance, NULL);
        cancel = CreateWindowExW(0, L"BUTTON", L"取消扫描",
                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                 selection_scale(326), selection_scale(108), selection_scale(116), selection_scale(34),
                                 window, (HMENU)(INT_PTR)SCAN_PROGRESS_CANCEL_ID, instance, NULL);
        if (heading) SendMessageW(heading, WM_SETFONT, (WPARAM)font, TRUE);
        if (detail) SendMessageW(detail, WM_SETFONT, (WPARAM)font, TRUE);
        if (cancel) SendMessageW(cancel, WM_SETFONT, (WPARAM)font, TRUE);
        state->detailControl = detail;
        state->window = window;
        if (state->autoCancelMs) SetTimer(window, SCAN_PROGRESS_AUTO_TIMER, state->autoCancelMs, NULL);
        return 0;
    }
    if (message == SCAN_PROGRESS_UPDATE) {
        WCHAR text[160];
        DWORD directories = (DWORD)InterlockedCompareExchange(&state->directories, 0, 0);
        DWORD candidates = (DWORD)InterlockedCompareExchange(&state->candidates, 0, 0);
        scan_progress_detail(text, 160, directories, candidates);
        if (state->detailControl) SetWindowTextW(state->detailControl, text);
        return 0;
    }
    if (message == WM_COMMAND && LOWORD(wParam) == SCAN_PROGRESS_CANCEL_ID) {
        InterlockedExchange(&state->cancelRequested, 1);
        DestroyWindow(window);
        return 0;
    }
    if (message == WM_TIMER && wParam == SCAN_PROGRESS_AUTO_TIMER) {
        InterlockedExchange(&state->cancelRequested, 1);
        DestroyWindow(window);
        return 0;
    }
    if (message == WM_CLOSE) {
        if (InterlockedCompareExchange(&state->finished, 0, 0) == 0)
            InterlockedExchange(&state->cancelRequested, 1);
        DestroyWindow(window);
        return 0;
    }
    if (message == WM_DESTROY) {
        KillTimer(window, SCAN_PROGRESS_AUTO_TIMER);
        if (state->font) DeleteObject(state->font);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

static DWORD WINAPI scan_progress_thread(void *parameter) {
    CX_SCAN_PROGRESS *state = (CX_SCAN_PROGRESS *)parameter;
    HINSTANCE instance = GetModuleHandleW(NULL);
    WNDCLASSEXW cls;
    MSG message;
    int width = selection_scale(460), height = selection_scale(170), x, y;
    if (!scan_progress_registered) {
        ZeroMemory(&cls, sizeof(cls));
        cls.cbSize = sizeof(cls);
        cls.lpfnWndProc = scan_progress_proc;
        cls.hInstance = instance;
        cls.hCursor = LoadCursorW(NULL, IDC_ARROW);
        cls.hIcon = selection_app_icon();
        cls.hIconSm = cls.hIcon;
        cls.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        cls.lpszClassName = CX_SCAN_PROGRESS_CLASS;
        if (!RegisterClassExW(&cls)) { SetEvent(state->ready); return 1; }
        scan_progress_registered = TRUE;
    }
    x = (GetSystemMetrics(SM_CXSCREEN) - width) / 2;
    y = (GetSystemMetrics(SM_CYSCREEN) - height) / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    state->window = CreateWindowExW(WS_EX_TOPMOST, CX_SCAN_PROGRESS_CLASS,
                                    L"超星学习助手 - 全盘扫描",
                                    WS_POPUP | WS_CAPTION | WS_SYSMENU, x, y, width, height,
                                    NULL, NULL, instance, state);
    if (!state->window) { SetEvent(state->ready); return 1; }
    selection_window_icon(state->window);
    if (!state->hidden) {
        /* The first ShowWindow in a process may be overridden by
           STARTUPINFO.wShowWindow (for example windowsHide:true under spawn);
           a second call with SW_SHOW makes the progress window truly visible. */
        ShowWindow(state->window, SW_SHOWNORMAL);
        if (!IsWindowVisible(state->window)) ShowWindow(state->window, SW_SHOW);
        UpdateWindow(state->window);
        SetForegroundWindow(state->window);
    }
    InterlockedExchange(&state->visible, IsWindowVisible(state->window) ? 1 : 0);
    SetEvent(state->ready);
    while (GetMessageW(&message, NULL, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return 0;
}

BOOL cx_scan_progress_begin(CX_SCAN_PROGRESS **progress, WCHAR *error, DWORD errorCap) {
    CX_SCAN_PROGRESS *state;
    DWORD wait;
    if (error && errorCap) error[0] = 0;
    if (!progress) return FALSE;
    *progress = NULL;
    state = (CX_SCAN_PROGRESS *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*state));
    if (!state) {
        if (error && errorCap) lstrcpynW(error, L"内存不足，无法创建全盘扫描进度窗口。", (int)errorCap);
        return FALSE;
    }
    state->ready = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!state->ready) {
        HeapFree(GetProcessHeap(), 0, state);
        if (error && errorCap) lstrcpynW(error, L"无法创建进度窗口同步事件。", (int)errorCap);
        return FALSE;
    }
    state->hidden = scan_progress_env_number(L"CXPLUS_NATIVE_SCAN_PROGRESS_HIDDEN", 0) != 0;
    state->autoCancelMs = scan_progress_env_number(L"CXPLUS_NATIVE_SCAN_PROGRESS_AUTOCANCEL_MS", 0);
    if (state->autoCancelMs < 10) state->autoCancelMs = 0;
    state->thread = CreateThread(NULL, 0, scan_progress_thread, state, 0, &state->threadId);
    if (!state->thread) {
        CloseHandle(state->ready);
        HeapFree(GetProcessHeap(), 0, state);
        if (error && errorCap) lstrcpynW(error, L"无法创建全盘扫描进度窗口线程。", (int)errorCap);
        return FALSE;
    }
    wait = WaitForSingleObject(state->ready, 5000);
    if (wait != WAIT_OBJECT_0 || !state->window) {
        WaitForSingleObject(state->thread, 2000);
        CloseHandle(state->thread);
        CloseHandle(state->ready);
        HeapFree(GetProcessHeap(), 0, state);
        if (error && errorCap) lstrcpynW(error, L"全盘扫描进度窗口创建失败。", (int)errorCap);
        return FALSE;
    }
    *progress = state;
    return TRUE;
}

static void scan_progress_update(void *context, DWORD directories, DWORD candidatesFound) {
    CX_SCAN_PROGRESS *state = (CX_SCAN_PROGRESS *)context;
    if (!state || InterlockedCompareExchange(&state->finished, 0, 0) != 0) return;
    InterlockedExchange(&state->directories, (LONG)directories);
    InterlockedExchange(&state->candidates, (LONG)candidatesFound);
    if (state->window) PostMessageW(state->window, SCAN_PROGRESS_UPDATE, 0, 0);
}

static BOOL scan_progress_cancel(void *context) {
    CX_SCAN_PROGRESS *state = (CX_SCAN_PROGRESS *)context;
    if (!state) return FALSE;
    return InterlockedCompareExchange(&state->cancelRequested, 0, 0) != 0;
}

void cx_scan_progress_bind(CX_DISCOVERY_OPTIONS *scan, CX_SCAN_PROGRESS *progress) {
    if (!scan) return;
    if (!progress) {
        scan->progressContext = NULL;
        scan->onProgress = NULL;
        scan->cancelRequested = NULL;
        return;
    }
    scan->progressContext = progress;
    scan->onProgress = scan_progress_update;
    scan->cancelRequested = scan_progress_cancel;
}

BOOL cx_scan_progress_end(CX_SCAN_PROGRESS *state, WCHAR *error, DWORD errorCap) {
    BOOL cancelled;
    if (error && errorCap) error[0] = 0;
    if (!state) return FALSE;
    InterlockedExchange(&state->finished, 1);
    if (state->window) PostMessageW(state->window, WM_CLOSE, 0, 0);
    if (state->thread) WaitForSingleObject(state->thread, 5000);
    cancelled = InterlockedCompareExchange(&state->cancelRequested, 0, 0) != 0;
    if (state->thread) CloseHandle(state->thread);
    if (state->ready) CloseHandle(state->ready);
    HeapFree(GetProcessHeap(), 0, state);
    return cancelled;
}








