#include "aux-device-sn.h"

#include <setupapi.h>

/* Dynamically resolve setupapi.dll + hid.dll so native host and all test
 * targets need zero extra link libraries and stay 100% CRT-free (/NODEFAULTLIB). */
typedef void (WINAPI *PFN_HidD_GetHidGuid)(LPGUID);
typedef BOOLEAN (WINAPI *PFN_HidD_GetSerialNumberString)(HANDLE, PVOID, ULONG);
typedef HDEVINFO (WINAPI *PFN_SetupDiGetClassDevsW)(const GUID *, PCWSTR, HWND, DWORD);
typedef BOOL (WINAPI *PFN_SetupDiEnumDeviceInterfaces)(HDEVINFO, PSP_DEVINFO_DATA, const GUID *, DWORD, PSP_DEVICE_INTERFACE_DATA);
typedef BOOL (WINAPI *PFN_SetupDiGetDeviceInterfaceDetailW)(HDEVINFO, PSP_DEVICE_INTERFACE_DATA, PSP_DEVICE_INTERFACE_DETAIL_DATA_W, DWORD, PDWORD, PSP_DEVINFO_DATA);
typedef BOOL (WINAPI *PFN_SetupDiGetDeviceInstanceIdW)(HDEVINFO, PSP_DEVINFO_DATA, PWSTR, DWORD, PDWORD);
typedef BOOL (WINAPI *PFN_SetupDiDestroyDeviceInfoList)(HDEVINFO);

static SRWLOCK g_aux_sn_lock = SRWLOCK_INIT;
static char g_aux_sn_a[9];
static WCHAR g_aux_sn_w[9];

static BOOL aux_is_space_a(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static BOOL aux_is_space_w(WCHAR c) {
    return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n';
}

static WCHAR aux_upper_hex_w(WCHAR c) {
    if (c >= L'0' && c <= L'9') return c;
    if (c >= L'A' && c <= L'F') return c;
    if (c >= L'a' && c <= L'f') return (WCHAR)(c - L'a' + L'A');
    return 0;
}

static char aux_upper_hex_a(char c) {
    if (c >= '0' && c <= '9') return c;
    if (c >= 'A' && c <= 'F') return c;
    if (c >= 'a' && c <= 'f') return (char)(c - 'a' + 'A');
    return 0;
}

BOOL cx_aux_device_sn_normalize_a(const char *raw, char out[9]) {
    DWORD i, len;
    char buf[9];
    if (!out) return FALSE;
    out[0] = 0;
    if (!raw) return FALSE;
    while (*raw && aux_is_space_a(*raw)) ++raw;
    len = (DWORD)lstrlenA(raw);
    while (len > 0 && aux_is_space_a(raw[len - 1])) --len;
    if (len != 8) return FALSE;
    for (i = 0; i < 8; ++i) {
        char u = aux_upper_hex_a(raw[i]);
        if (!u) return FALSE;
        buf[i] = u;
    }
    buf[8] = 0;
    if (lstrcmpA(buf, "00000000") == 0 || lstrcmpA(buf, "FFFFFFFF") == 0) return FALSE;
    CopyMemory(out, buf, 9);
    return TRUE;
}

BOOL cx_aux_device_sn_normalize_w(const WCHAR *raw, WCHAR out[9]) {
    DWORD i, len;
    WCHAR buf[9];
    if (!out) return FALSE;
    out[0] = 0;
    if (!raw) return FALSE;
    while (*raw && aux_is_space_w(*raw)) ++raw;
    len = (DWORD)lstrlenW(raw);
    while (len > 0 && aux_is_space_w(raw[len - 1])) --len;
    if (len != 8) return FALSE;
    for (i = 0; i < 8; ++i) {
        WCHAR u = aux_upper_hex_w(raw[i]);
        if (!u) return FALSE;
        buf[i] = u;
    }
    buf[8] = 0;
    if (lstrcmpW(buf, L"00000000") == 0 || lstrcmpW(buf, L"FFFFFFFF") == 0) return FALSE;
    CopyMemory(out, buf, 9 * sizeof(WCHAR));
    return TRUE;
}

static BOOL aux_contains_ci_w(const WCHAR *haystack, const WCHAR *needle) {
    DWORD hlen, nlen, i;
    if (!haystack || !needle) return FALSE;
    hlen = (DWORD)lstrlenW(haystack);
    nlen = (DWORD)lstrlenW(needle);
    if (!nlen || hlen < nlen) return FALSE;
    for (i = 0; i + nlen <= hlen; ++i) {
        if (CompareStringOrdinal(haystack + i, (int)nlen, needle, (int)nlen, TRUE) == CSTR_EQUAL) {
            return TRUE;
        }
    }
    return FALSE;
}

BOOL cx_aux_device_sn_extract_from_path_w(const WCHAR *path, WCHAR out[9]) {
    const WCHAR *p;
    WCHAR cand[9];
    if (!out) return FALSE;
    out[0] = 0;
    if (!path || !aux_contains_ci_w(path, L"vid_1209") || !aux_contains_ci_w(path, L"pid_c55d")) {
        return FALSE;
    }
    p = path;
    while (*p) {
        if (*p == L'\\' || *p == L'#') {
            const WCHAR *seg = p + 1;
            DWORD k = 0;
            while (seg[k] && seg[k] != L'\\' && seg[k] != L'#' && seg[k] != L'&') {
                ++k;
            }
            if (k == 8) {
                CopyMemory(cand, seg, 8 * sizeof(WCHAR));
                cand[8] = 0;
                if (cx_aux_device_sn_normalize_w(cand, out)) return TRUE;
            }
        }
        ++p;
    }
    return FALSE;
}

static void aux_store_w(const WCHAR sn[9]) {
    DWORD i;
    if (!sn || !sn[0]) return;
    AcquireSRWLockExclusive(&g_aux_sn_lock);
    if (!g_aux_sn_w[0]) {
        CopyMemory(g_aux_sn_w, sn, 9 * sizeof(WCHAR));
        for (i = 0; i < 8; ++i) g_aux_sn_a[i] = (char)sn[i];
        g_aux_sn_a[8] = 0;
    }
    ReleaseSRWLockExclusive(&g_aux_sn_lock);
}

static BOOL aux_query_live_hid_w(WCHAR out[9]) {
    HMODULE hHid = NULL, hSetup = NULL;
    PFN_HidD_GetHidGuid pGetHidGuid;
    PFN_HidD_GetSerialNumberString pGetSerial;
    PFN_SetupDiGetClassDevsW pGetClassDevs;
    PFN_SetupDiEnumDeviceInterfaces pEnumIf;
    PFN_SetupDiGetDeviceInterfaceDetailW pGetDetail;
    PFN_SetupDiGetDeviceInstanceIdW pGetInstId;
    PFN_SetupDiDestroyDeviceInfoList pDestroy;
    GUID hidGuid;
    HDEVINFO devInfo = INVALID_HANDLE_VALUE;
    DWORD idx;
    BOOL found = FALSE;

    out[0] = 0;
    hHid = LoadLibraryW(L"hid.dll");
    hSetup = LoadLibraryW(L"setupapi.dll");
    if (!hHid || !hSetup) goto cleanup;

    pGetHidGuid = (PFN_HidD_GetHidGuid)(void *)GetProcAddress(hHid, "HidD_GetHidGuid");
    pGetSerial = (PFN_HidD_GetSerialNumberString)(void *)GetProcAddress(hHid, "HidD_GetSerialNumberString");
    pGetClassDevs = (PFN_SetupDiGetClassDevsW)(void *)GetProcAddress(hSetup, "SetupDiGetClassDevsW");
    pEnumIf = (PFN_SetupDiEnumDeviceInterfaces)(void *)GetProcAddress(hSetup, "SetupDiEnumDeviceInterfaces");
    pGetDetail = (PFN_SetupDiGetDeviceInterfaceDetailW)(void *)GetProcAddress(hSetup, "SetupDiGetDeviceInterfaceDetailW");
    pGetInstId = (PFN_SetupDiGetDeviceInstanceIdW)(void *)GetProcAddress(hSetup, "SetupDiGetDeviceInstanceIdW");
    pDestroy = (PFN_SetupDiDestroyDeviceInfoList)(void *)GetProcAddress(hSetup, "SetupDiDestroyDeviceInfoList");
    if (!pGetHidGuid || !pGetSerial || !pGetClassDevs || !pEnumIf || !pGetDetail || !pGetInstId || !pDestroy) {
        goto cleanup;
    }

    pGetHidGuid(&hidGuid);
    devInfo = pGetClassDevs(&hidGuid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devInfo == INVALID_HANDLE_VALUE) goto cleanup;

    for (idx = 0; ; ++idx) {
        SP_DEVICE_INTERFACE_DATA ifData;
        SP_DEVINFO_DATA devData;
        DWORD required = 0;
        PSP_DEVICE_INTERFACE_DETAIL_DATA_W detail = NULL;

        ZeroMemory(&ifData, sizeof(ifData));
        ifData.cbSize = sizeof(ifData);
        if (!pEnumIf(devInfo, NULL, &hidGuid, idx, &ifData)) break;

        pGetDetail(devInfo, &ifData, NULL, 0, &required, NULL);
        if (required == 0 || required > 8192) continue;

        detail = (PSP_DEVICE_INTERFACE_DETAIL_DATA_W)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, required);
        if (!detail) continue;
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        ZeroMemory(&devData, sizeof(devData));
        devData.cbSize = sizeof(devData);

        if (pGetDetail(devInfo, &ifData, detail, required, NULL, &devData)
            && aux_contains_ci_w(detail->DevicePath, L"vid_1209")
            && aux_contains_ci_w(detail->DevicePath, L"pid_c55d")) {
            HANDLE h = CreateFileW(detail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   NULL, OPEN_EXISTING, 0, NULL);
            if (h != INVALID_HANDLE_VALUE) {
                WCHAR serialW[64];
                ZeroMemory(serialW, sizeof(serialW));
                if (pGetSerial(h, serialW, sizeof(serialW))) {
                    serialW[63] = 0;
                    if (cx_aux_device_sn_normalize_w(serialW, out)) found = TRUE;
                }
                CloseHandle(h);
            }
            if (!found && cx_aux_device_sn_extract_from_path_w(detail->DevicePath, out)) {
                found = TRUE;
            }
            if (!found) {
                WCHAR instW[512];
                ZeroMemory(instW, sizeof(instW));
                if (pGetInstId(devInfo, &devData, instW, 512, NULL)
                    && cx_aux_device_sn_extract_from_path_w(instW, out)) {
                    found = TRUE;
                }
            }
        }
        HeapFree(GetProcessHeap(), 0, detail);
        if (found) break;
    }

cleanup:
    if (devInfo != INVALID_HANDLE_VALUE && hSetup) {
        PFN_SetupDiDestroyDeviceInfoList pDel =
            (PFN_SetupDiDestroyDeviceInfoList)(void *)GetProcAddress(hSetup, "SetupDiDestroyDeviceInfoList");
        if (pDel) pDel(devInfo);
    }
    if (hSetup) FreeLibrary(hSetup);
    if (hHid) FreeLibrary(hHid);
    return found;
}

void cx_aux_device_sn_capture_first_step(void) {
    WCHAR sn[9];
    WCHAR envBuf[64];
    DWORD n;
    if (aux_query_live_hid_w(sn)) {
        aux_store_w(sn);
        return;
    }
    n = GetEnvironmentVariableW(L"CXPLUS_AUX_DEVICE_SN", envBuf, ARRAYSIZE(envBuf));
    if (n > 0 && n < ARRAYSIZE(envBuf) && cx_aux_device_sn_normalize_w(envBuf, sn)) {
        aux_store_w(sn);
        return;
    }
    n = GetEnvironmentVariableW(L"TIKU_AUX_DEVICE_SN", envBuf, ARRAYSIZE(envBuf));
    if (n > 0 && n < ARRAYSIZE(envBuf) && cx_aux_device_sn_normalize_w(envBuf, sn)) {
        aux_store_w(sn);
    }
}

void cx_aux_device_sn_adopt_w(const WCHAR *candidate) {
    WCHAR sn[9];
    if (cx_aux_device_sn_normalize_w(candidate, sn)) {
        aux_store_w(sn);
    }
}

void cx_aux_device_sn_adopt_a(const char *candidate) {
    char snA[9];
    WCHAR snW[9];
    DWORD i;
    if (cx_aux_device_sn_normalize_a(candidate, snA)) {
        for (i = 0; i < 9; ++i) snW[i] = (WCHAR)(BYTE)snA[i];
        aux_store_w(snW);
    }
}

BOOL cx_aux_device_sn_get_a(char out[9]) {
    BOOL ok = FALSE;
    if (!out) return FALSE;
    out[0] = 0;
    AcquireSRWLockShared(&g_aux_sn_lock);
    if (g_aux_sn_a[0]) {
        CopyMemory(out, g_aux_sn_a, 9);
        ok = TRUE;
    }
    ReleaseSRWLockShared(&g_aux_sn_lock);
    return ok;
}

BOOL cx_aux_device_sn_get_w(WCHAR out[9]) {
    BOOL ok = FALSE;
    if (!out) return FALSE;
    out[0] = 0;
    AcquireSRWLockShared(&g_aux_sn_lock);
    if (g_aux_sn_w[0]) {
        CopyMemory(out, g_aux_sn_w, 9 * sizeof(WCHAR));
        ok = TRUE;
    }
    ReleaseSRWLockShared(&g_aux_sn_lock);
    return ok;
}

void cx_aux_device_sn_reset_for_test(void) {
    AcquireSRWLockExclusive(&g_aux_sn_lock);
    ZeroMemory(g_aux_sn_a, sizeof(g_aux_sn_a));
    ZeroMemory(g_aux_sn_w, sizeof(g_aux_sn_w));
    ReleaseSRWLockExclusive(&g_aux_sn_lock);
}
