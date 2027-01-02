/* Windows guest CH552 verification probe (/NODEFAULTLIB, CRT-free, Win32 x86):
 *   --check-sn <8HEX> [--out <file>]
 *   --check-vendor-hid <8HEX> [--out <file>]
 *   --listen-kbd <EXPECTED_ASCII> <TIMEOUT_MS> <READY_FILE> [--out <file>]
 *   --capture-then-wait-unplug <8HEX> <CAPTURED_FILE> <GO_FILE> [--out <file>]
 *   --verify-handoff <8HEX> --aux-device-sn <8HEX> [--out <file>]
 *   --check-unplugged [--out <file>]
 */
#include <windows.h>
#include <setupapi.h>
#include <shellapi.h>

#include "../aux-device-sn.h"

/* Self-contained ABI-frozen Win32 HID structs so /TC /W4 /NODEFAULTLIB compiles
 * identically across all Windows SDK versions without needing ntstatus.h/hidsdi.h. */
typedef struct CX_HIDD_ATTRIBUTES {
    ULONG Size;
    USHORT VendorID;
    USHORT ProductID;
    USHORT VersionNumber;
} CX_HIDD_ATTRIBUTES;

typedef struct CX_HIDP_CAPS {
    USHORT Usage;
    USHORT UsagePage;
    USHORT InputReportByteLength;
    USHORT OutputReportByteLength;
    USHORT FeatureReportByteLength;
    USHORT Reserved[17];
    USHORT NumberLinkCollectionNodes;
    USHORT NumberInputButtonCaps;
    USHORT NumberInputValueCaps;
    USHORT NumberInputDataIndices;
    USHORT NumberOutputButtonCaps;
    USHORT NumberOutputValueCaps;
    USHORT NumberOutputDataIndices;
    USHORT NumberFeatureButtonCaps;
    USHORT NumberFeatureValueCaps;
    USHORT NumberFeatureDataIndices;
} CX_HIDP_CAPS;

#define CX_HIDP_STATUS_SUCCESS ((LONG)0x00110000L)

#define CH552_VID         0x1209u
#define CH552_PID         0xC55Du
#define CH552_BCD_VER     0x0300u
#define CH552_USAGE_PAGE  0xFF52u
#define CH552_USAGE_ID    0x0002u

#define PROTOCOL_V3       0x30u
#define BOARD_CH552       0x52u
#define LAYOUT_ID         0x01u
#define ROLE_NORMAL       2u
#define INFO_FLAG_APP     0x04u
#define INFO_FLAG_CFG     0x08u

#define OBJ_CONFIG        2u
#define OBJ_NAME          3u
#define OBJ_IDENTITY      6u

#define OP_INFO           1u
#define OP_BEGIN          4u
#define OP_DATA           5u
#define OP_COMMIT         6u
#define OP_READ           8u

#define ST_OK             0u

#define HID_IO_TIMEOUT_MS 5000u

typedef void (WINAPI *PFN_HidD_GetHidGuid)(LPGUID);
typedef BOOLEAN (WINAPI *PFN_HidD_GetAttributes)(HANDLE, CX_HIDD_ATTRIBUTES *);
typedef BOOLEAN (WINAPI *PFN_HidD_GetSerialNumberString)(HANDLE, PVOID, ULONG);
typedef BOOLEAN (WINAPI *PFN_HidD_GetProductString)(HANDLE, PVOID, ULONG);
typedef BOOLEAN (WINAPI *PFN_HidD_GetPreparsedData)(HANDLE, PVOID *);
typedef BOOLEAN (WINAPI *PFN_HidD_FreePreparsedData)(PVOID);
typedef LONG (WINAPI *PFN_HidP_GetCaps)(PVOID, CX_HIDP_CAPS *);

typedef HDEVINFO (WINAPI *PFN_SetupDiGetClassDevsW)(const GUID *, PCWSTR, HWND, DWORD);
typedef BOOL (WINAPI *PFN_SetupDiEnumDeviceInterfaces)(HDEVINFO, PSP_DEVINFO_DATA, const GUID *, DWORD, PSP_DEVICE_INTERFACE_DATA);
typedef BOOL (WINAPI *PFN_SetupDiGetDeviceInterfaceDetailW)(HDEVINFO, PSP_DEVICE_INTERFACE_DATA, PSP_DEVICE_INTERFACE_DETAIL_DATA_W, DWORD, PDWORD, PSP_DEVINFO_DATA);
typedef BOOL (WINAPI *PFN_SetupDiDestroyDeviceInfoList)(HDEVINFO);

typedef struct HID_API_TABLE {
    HMODULE hHid;
    HMODULE hSetup;
    PFN_HidD_GetHidGuid getHidGuid;
    PFN_HidD_GetAttributes getAttributes;
    PFN_HidD_GetSerialNumberString getSerial;
    PFN_HidD_GetProductString getProduct;
    PFN_HidD_GetPreparsedData getPreparsed;
    PFN_HidD_FreePreparsedData freePreparsed;
    PFN_HidP_GetCaps getCaps;
    PFN_SetupDiGetClassDevsW getClassDevs;
    PFN_SetupDiEnumDeviceInterfaces enumIf;
    PFN_SetupDiGetDeviceInterfaceDetailW getDetail;
    PFN_SetupDiDestroyDeviceInfoList destroyList;
} HID_API_TABLE;

static HANDLE g_out_file = INVALID_HANDLE_VALUE;

static void log_write_raw_a(const char *s) {
    DWORD len, written;
    HANDLE hStd;
    if (!s) return;
    len = (DWORD)lstrlenA(s);
    if (!len) return;
    hStd = GetStdHandle(STD_OUTPUT_HANDLE);
    if (hStd && hStd != INVALID_HANDLE_VALUE) {
        WriteFile(hStd, s, len, &written, NULL);
    }
    if (g_out_file != INVALID_HANDLE_VALUE) {
        WriteFile(g_out_file, s, len, &written, NULL);
        FlushFileBuffers(g_out_file);
    }
}

static void log_line_a(const char *s) {
    log_write_raw_a(s);
    log_write_raw_a("\r\n");
}

static void log_line_w(const WCHAR *ws) {
    char buf[1024];
    int n;
    if (!ws) return;
    n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, buf, sizeof(buf), NULL, NULL);
    if (n > 1) {
        buf[sizeof(buf) - 1] = 0;
        log_line_a(buf);
    }
}

static BOOL open_out_file(const WCHAR *path) {
    if (!path || !path[0]) return TRUE;
    g_out_file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                             CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    return g_out_file != INVALID_HANDLE_VALUE;
}

static void close_out_file(void) {
    if (g_out_file != INVALID_HANDLE_VALUE) {
        FlushFileBuffers(g_out_file);
        CloseHandle(g_out_file);
        g_out_file = INVALID_HANDLE_VALUE;
    }
}

static BOOL write_text_file_a(const WCHAR *path, const char *text) {
    HANDLE h;
    DWORD written = 0, len;
    if (!path || !path[0] || !text) return FALSE;
    h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL,
                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    len = (DWORD)lstrlenA(text);
    WriteFile(h, text, len, &written, NULL);
    FlushFileBuffers(h);
    CloseHandle(h);
    return written == len;
}

static BOOL w_contains_ci(const WCHAR *haystack, const WCHAR *needle) {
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

static BOOL parse_u32_w(const WCHAR *s, DWORD *out) {
    DWORD v = 0;
    if (!s || !s[0] || !out) return FALSE;
    while (*s) {
        if (*s < L'0' || *s > L'9') return FALSE;
        v = v * 10u + (DWORD)(*s - L'0');
        ++s;
    }
    *out = v;
    return TRUE;
}

static BOOL wide_to_ascii_buf(const WCHAR *src, char *dst, DWORD cap) {
    DWORD i = 0;
    if (!src || !dst || !cap) return FALSE;
    while (src[i] && i + 1 < cap) {
        if (src[i] > 0x7Fu) return FALSE;
        dst[i] = (char)src[i];
        ++i;
    }
    dst[i] = 0;
    return src[i] == 0;
}

static BOOL hex8_to_bytes4(const char hex[9], BYTE out[4]) {
    DWORD i;
    for (i = 0; i < 4; ++i) {
        char hi = hex[i * 2];
        char lo = hex[i * 2 + 1];
        BYTE hv, lv;
        if (hi >= '0' && hi <= '9') hv = (BYTE)(hi - '0');
        else if (hi >= 'A' && hi <= 'F') hv = (BYTE)(hi - 'A' + 10);
        else return FALSE;
        if (lo >= '0' && lo <= '9') lv = (BYTE)(lo - '0');
        else if (lo >= 'A' && lo <= 'F') lv = (BYTE)(lo - 'A' + 10);
        else return FALSE;
        out[i] = (BYTE)((hv << 4) | lv);
    }
    return TRUE;
}

static void bytes4_to_hex8(const BYTE in[4], char out[9]) {
    static const char kHex[] = "0123456789ABCDEF";
    DWORD i;
    for (i = 0; i < 4; ++i) {
        out[i * 2] = kHex[in[i] >> 4];
        out[i * 2 + 1] = kHex[in[i] & 0x0Fu];
    }
    out[8] = 0;
}

static WORD crc16_ccitt(const BYTE *data, DWORD len) {
    WORD crc = 0xFFFFu;
    DWORD i, b;
    for (i = 0; i < len; ++i) {
        crc ^= (WORD)((WORD)data[i] << 8);
        for (b = 0; b < 8; ++b) {
            crc = (WORD)((crc << 1) ^ ((crc & 0x8000u) ? 0x1021u : 0u));
        }
    }
    return crc;
}

static BOOL hid_api_load(HID_API_TABLE *t) {
    ZeroMemory(t, sizeof(*t));
    t->hHid = LoadLibraryW(L"hid.dll");
    t->hSetup = LoadLibraryW(L"setupapi.dll");
    if (!t->hHid || !t->hSetup) return FALSE;
    t->getHidGuid = (PFN_HidD_GetHidGuid)(void *)GetProcAddress(t->hHid, "HidD_GetHidGuid");
    t->getAttributes = (PFN_HidD_GetAttributes)(void *)GetProcAddress(t->hHid, "HidD_GetAttributes");
    t->getSerial = (PFN_HidD_GetSerialNumberString)(void *)GetProcAddress(t->hHid, "HidD_GetSerialNumberString");
    t->getProduct = (PFN_HidD_GetProductString)(void *)GetProcAddress(t->hHid, "HidD_GetProductString");
    t->getPreparsed = (PFN_HidD_GetPreparsedData)(void *)GetProcAddress(t->hHid, "HidD_GetPreparsedData");
    t->freePreparsed = (PFN_HidD_FreePreparsedData)(void *)GetProcAddress(t->hHid, "HidD_FreePreparsedData");
    t->getCaps = (PFN_HidP_GetCaps)(void *)GetProcAddress(t->hHid, "HidP_GetCaps");
    t->getClassDevs = (PFN_SetupDiGetClassDevsW)(void *)GetProcAddress(t->hSetup, "SetupDiGetClassDevsW");
    t->enumIf = (PFN_SetupDiEnumDeviceInterfaces)(void *)GetProcAddress(t->hSetup, "SetupDiEnumDeviceInterfaces");
    t->getDetail = (PFN_SetupDiGetDeviceInterfaceDetailW)(void *)GetProcAddress(t->hSetup, "SetupDiGetDeviceInterfaceDetailW");
    t->destroyList = (PFN_SetupDiDestroyDeviceInfoList)(void *)GetProcAddress(t->hSetup, "SetupDiDestroyDeviceInfoList");
    return t->getHidGuid && t->getAttributes && t->getSerial && t->getProduct
        && t->getPreparsed && t->freePreparsed && t->getCaps
        && t->getClassDevs && t->enumIf && t->getDetail && t->destroyList;
}

static void hid_api_unload(HID_API_TABLE *t) {
    if (t->hSetup) FreeLibrary(t->hSetup);
    if (t->hHid) FreeLibrary(t->hHid);
    ZeroMemory(t, sizeof(*t));
}

typedef struct CH552_ENUM_RESULT {
    DWORD totalCount;
    BOOL hasKeyboard;
    BOOL hasVendor;
    WCHAR vendorPath[512];
} CH552_ENUM_RESULT;

static BOOL enum_ch552_hid_interfaces(const HID_API_TABLE *api, CH552_ENUM_RESULT *res, BOOL verbose) {
    GUID hidGuid;
    HDEVINFO devInfo;
    DWORD idx;

    ZeroMemory(res, sizeof(*res));
    api->getHidGuid(&hidGuid);
    devInfo = api->getClassDevs(&hidGuid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devInfo == INVALID_HANDLE_VALUE) return FALSE;

    for (idx = 0; ; ++idx) {
        SP_DEVICE_INTERFACE_DATA ifData;
        DWORD required = 0;
        PSP_DEVICE_INTERFACE_DETAIL_DATA_W detail;

        ZeroMemory(&ifData, sizeof(ifData));
        ifData.cbSize = sizeof(ifData);
        if (!api->enumIf(devInfo, NULL, &hidGuid, idx, &ifData)) break;

        api->getDetail(devInfo, &ifData, NULL, 0, &required, NULL);
        if (required == 0 || required > 8192) continue;
        detail = (PSP_DEVICE_INTERFACE_DETAIL_DATA_W)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, required);
        if (!detail) continue;
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

        if (api->getDetail(devInfo, &ifData, detail, required, NULL, NULL)
            && w_contains_ci(detail->DevicePath, L"vid_1209")
            && w_contains_ci(detail->DevicePath, L"pid_c55d")) {
            HANDLE h = CreateFileW(detail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                   NULL, OPEN_EXISTING, 0, NULL);
            if (h != INVALID_HANDLE_VALUE) {
                CX_HIDD_ATTRIBUTES attrs;
                PVOID preparsed = NULL;
                CX_HIDP_CAPS caps;
                WCHAR serialW[64];
                WCHAR prodW[128];
                BOOL gotCaps = FALSE;

                ZeroMemory(&attrs, sizeof(attrs));
                attrs.Size = sizeof(attrs);
                ZeroMemory(&caps, sizeof(caps));
                ZeroMemory(serialW, sizeof(serialW));
                ZeroMemory(prodW, sizeof(prodW));

                if (api->getAttributes(h, &attrs)
                    && attrs.VendorID == CH552_VID
                    && attrs.ProductID == CH552_PID) {
                    res->totalCount++;
                    api->getSerial(h, serialW, sizeof(serialW));
                    serialW[63] = 0;
                    api->getProduct(h, prodW, sizeof(prodW));
                    prodW[127] = 0;
                    if (api->getPreparsed(h, &preparsed) && preparsed) {
                        if (api->getCaps(preparsed, &caps) == CX_HIDP_STATUS_SUCCESS) {
                            gotCaps = TRUE;
                        }
                        api->freePreparsed(preparsed);
                    }
                    if (gotCaps && caps.UsagePage == 0x0001u && caps.Usage == 0x0006u) {
                        res->hasKeyboard = TRUE;
                    }
                    if (gotCaps && caps.UsagePage == CH552_USAGE_PAGE && caps.Usage == CH552_USAGE_ID
                        && caps.InputReportByteLength == 33u && caps.OutputReportByteLength == 33u) {
                        res->hasVendor = TRUE;
                        if (!res->vendorPath[0] && lstrlenW(detail->DevicePath) < ARRAYSIZE(res->vendorPath)) {
                            lstrcpyW(res->vendorPath, detail->DevicePath);
                        }
                    }
                    if (verbose) {
                        WCHAR lineW[512];
                        wsprintfW(lineW,
                                  L"HID_IFACE vid=0x%04X pid=0x%04X ver=0x%04X up=0x%04X usage=0x%04X in=%u out=%u sn=%s prod=%s",
                                  (unsigned)attrs.VendorID, (unsigned)attrs.ProductID, (unsigned)attrs.VersionNumber,
                                  (unsigned)caps.UsagePage, (unsigned)caps.Usage,
                                  (unsigned)caps.InputReportByteLength, (unsigned)caps.OutputReportByteLength,
                                  serialW[0] ? serialW : L"(none)",
                                  prodW[0] ? prodW : L"(none)");
                        log_line_w(lineW);
                    }
                }
                CloseHandle(h);
            }
        }
        HeapFree(GetProcessHeap(), 0, detail);
    }

    api->destroyList(devInfo);
    return TRUE;
}

static BOOL overlapped_write(HANDLE h, const BYTE *buf, DWORD len) {
    OVERLAPPED ov;
    DWORD done = 0;
    BOOL ok;
    ZeroMemory(&ov, sizeof(ov));
    ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ov.hEvent) return FALSE;
    ok = WriteFile(h, buf, len, &done, &ov);
    if (!ok) {
        DWORD err = GetLastError();
        if (err == ERROR_IO_PENDING) {
            if (WaitForSingleObject(ov.hEvent, HID_IO_TIMEOUT_MS) == WAIT_OBJECT_0) {
                ok = GetOverlappedResult(h, &ov, &done, FALSE);
            } else {
                CancelIo(h);
                ok = FALSE;
            }
        }
    }
    CloseHandle(ov.hEvent);
    return ok && done == len;
}

static BOOL overlapped_read(HANDLE h, BYTE *buf, DWORD len) {
    OVERLAPPED ov;
    DWORD done = 0;
    BOOL ok;
    ZeroMemory(&ov, sizeof(ov));
    ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ov.hEvent) return FALSE;
    ok = ReadFile(h, buf, len, &done, &ov);
    if (!ok) {
        DWORD err = GetLastError();
        if (err == ERROR_IO_PENDING) {
            if (WaitForSingleObject(ov.hEvent, HID_IO_TIMEOUT_MS) == WAIT_OBJECT_0) {
                ok = GetOverlappedResult(h, &ov, &done, FALSE);
            } else {
                CancelIo(h);
                ok = FALSE;
            }
        }
    }
    CloseHandle(ov.hEvent);
    return ok && done == len;
}

static void build_v3_pkt(BYTE pkt[32], BYTE op, WORD seq, BYTE obj, BYTE count,
                         WORD pos, WORD tx, const BYTE *payload, DWORD payloadLen) {
    WORD crc;
    ZeroMemory(pkt, 32);
    pkt[0] = 'T';
    pkt[1] = 'K';
    pkt[2] = PROTOCOL_V3;
    pkt[3] = op;
    pkt[4] = (BYTE)seq;
    pkt[5] = (BYTE)(seq >> 8);
    pkt[6] = obj;
    pkt[7] = count;
    pkt[8] = (BYTE)pos;
    pkt[9] = (BYTE)(pos >> 8);
    pkt[10] = (BYTE)tx;
    pkt[11] = (BYTE)(tx >> 8);
    if (payload && payloadLen > 0) {
        if (payloadLen > 18) payloadLen = 18;
        CopyMemory(pkt + 12, payload, payloadLen);
    }
    crc = crc16_ccitt(pkt, 30);
    pkt[30] = (BYTE)crc;
    pkt[31] = (BYTE)(crc >> 8);
}

static BOOL hid_v3_xchg(HANDLE h, const BYTE tx32[32], BYTE rx32[32]) {
    BYTE out33[33];
    BYTE in33[33];
    WORD rxCrc, calcCrc;
    out33[0] = 0x00;
    CopyMemory(out33 + 1, tx32, 32);
    if (!overlapped_write(h, out33, 33)) {
        log_line_a("ERROR: WriteFile on CH552 vendor HID failed");
        return FALSE;
    }
    ZeroMemory(in33, sizeof(in33));
    if (!overlapped_read(h, in33, 33)) {
        log_line_a("ERROR: ReadFile on CH552 vendor HID failed");
        return FALSE;
    }
    if (in33[0] != 0x00) {
        log_line_a("ERROR: unexpected HID report ID in reply");
        return FALSE;
    }
    CopyMemory(rx32, in33 + 1, 32);
    rxCrc = (WORD)rx32[30] | ((WORD)rx32[31] << 8);
    calcCrc = crc16_ccitt(rx32, 30);
    if (rx32[0] != 'T' || rx32[1] != 'K' || rx32[2] != PROTOCOL_V3
        || rx32[3] != (BYTE)(tx32[3] | 0x80u) || rxCrc != calcCrc) {
        char msg[160];
        wsprintfA(msg, "ERROR: invalid v3 reply hdr=%02X %02X %02X op=%02X crc=%04X calc=%04X",
                  rx32[0], rx32[1], rx32[2], rx32[3], rxCrc, calcCrc);
        log_line_a(msg);
        return FALSE;
    }
    return TRUE;
}

static int cmd_check_sn(const WCHAR *expectedW) {
    char expectedRaw[32], expected[9], got[9], msg[256];
    HID_API_TABLE api;
    CH552_ENUM_RESULT res;

    if (!wide_to_ascii_buf(expectedW, expectedRaw, sizeof(expectedRaw))
        || !cx_aux_device_sn_normalize_a(expectedRaw, expected)) {
        log_line_a("ERROR: invalid expected 8-hex SN argument");
        return 2;
    }

    SetEnvironmentVariableW(L"CXPLUS_AUX_DEVICE_SN", NULL);
    SetEnvironmentVariableW(L"TIKU_AUX_DEVICE_SN", NULL);
    cx_aux_device_sn_reset_for_test();
    cx_aux_device_sn_capture_first_step();

    if (!cx_aux_device_sn_get_a(got)) {
        log_line_a("ERROR: cx_aux_device_sn_capture_first_step returned no CH552 SN");
        return 10;
    }
    wsprintfA(msg, "CAPTURED_SN=%s EXPECTED_SN=%s", got, expected);
    log_line_a(msg);
    if (lstrcmpA(got, expected) != 0) {
        log_line_a("ERROR: captured CH552 SN mismatch");
        return 11;
    }

    if (!hid_api_load(&api)) {
        log_line_a("ERROR: failed to load hid.dll / setupapi.dll");
        return 12;
    }
    enum_ch552_hid_interfaces(&api, &res, TRUE);
    hid_api_unload(&api);

    wsprintfA(msg, "HID_SUMMARY count=%u keyboard=%u vendor=%u",
              (unsigned)res.totalCount, (unsigned)res.hasKeyboard, (unsigned)res.hasVendor);
    log_line_a(msg);
    if (!res.hasKeyboard || !res.hasVendor) {
        log_line_a("ERROR: missing expected CH552 composite HID interface(s)");
        return 13;
    }
    log_line_a("CHECK_SN=PASS");
    return 0;
}

static int cmd_check_vendor_hid(const WCHAR *expectedW) {
    static const char kTestCmd[] = "echo CH552_HID_VM_OK";
    static const WCHAR kTestName[] = L"CX-CH552-VM-OK";
    char expectedRaw[32], expected[9], uidHex[9], msg[256];
    BYTE expectUid[4];
    HID_API_TABLE api;
    CH552_ENUM_RESULT res;
    HANDLE h = INVALID_HANDLE_VALUE;
    BYTE tx[32], rx[32];
    BYTE cfgBlob[64], cfgRead[64];
    BYTE nameBytes[64], nameRead[64];
    BYTE beginPay[6];
    DWORD cmdLen, cfgTotal, nameBytesLen, off, chunk;
    WORD cfgCrc, nameCrc, seq = 1, cfgLenOut, maxUsesOut, remUsesOut;
    int rc = 20;

    if (!wide_to_ascii_buf(expectedW, expectedRaw, sizeof(expectedRaw))
        || !cx_aux_device_sn_normalize_a(expectedRaw, expected)
        || !hex8_to_bytes4(expected, expectUid)) {
        log_line_a("ERROR: invalid expected SN");
        return 2;
    }
    if (!hid_api_load(&api)) {
        log_line_a("ERROR: failed to load hid.dll / setupapi.dll");
        return 21;
    }
    enum_ch552_hid_interfaces(&api, &res, FALSE);
    hid_api_unload(&api);
    if (!res.hasVendor || !res.vendorPath[0]) {
        log_line_a("ERROR: CH552 vendor HID interface (0xFF52/0x02) not found");
        return 22;
    }
    log_line_w(res.vendorPath);

    h = CreateFileW(res.vendorPath, GENERIC_READ | GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                    FILE_FLAG_OVERLAPPED, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        wsprintfA(msg, "ERROR: CreateFileW on vendor HID failed err=%u", (unsigned)GetLastError());
        log_line_a(msg);
        return 23;
    }

    /* 1. OP_INFO */
    build_v3_pkt(tx, OP_INFO, seq++, 0, 0, 0, 0, NULL, 0);
    if (!hid_v3_xchg(h, tx, rx) || rx[6] != ST_OK) {
        log_line_a("ERROR: OP_INFO failed");
        rc = 24;
        goto done;
    }
    bytes4_to_hex8(rx + 12, uidHex);
    wsprintfA(msg, "V3_INFO role=%u flags=0x%02X uid=%s board=0x%02X layout=%u boot0=%u app=%u",
              (unsigned)(rx[7] & 0x03u), (unsigned)rx[7], uidHex,
              (unsigned)rx[16], (unsigned)rx[17], (unsigned)rx[18], (unsigned)rx[21]);
    log_line_a(msg);
    if (lstrcmpA(uidHex, expected) != 0 || rx[16] != BOARD_CH552 || rx[17] != LAYOUT_ID
        || (rx[7] & 0x03u) != ROLE_NORMAL || !(rx[7] & INFO_FLAG_APP)) {
        log_line_a("ERROR: OP_INFO identity or capabilities mismatch");
        rc = 25;
        goto done;
    }

    /* 1b. OP_READ(OBJ_IDENTITY) 64-bit Boot0 + OnlyA content digest check */
    build_v3_pkt(tx, OP_READ, seq++, OBJ_IDENTITY, 16, 0, 99, expectUid, 4);
    if (!hid_v3_xchg(h, tx, rx) || rx[6] != ST_OK) {
        log_line_a("ERROR: OP_READ(OBJ_IDENTITY) failed");
        rc = 25;
        goto done;
    }
    {
        char b0Lo[9], b0Hi[9], oaLo[9], oaHi[9];
        bytes4_to_hex8(rx + 12, b0Lo);
        bytes4_to_hex8(rx + 16, b0Hi);
        bytes4_to_hex8(rx + 20, oaLo);
        bytes4_to_hex8(rx + 24, oaHi);
        wsprintfA(msg, "V3_IDENTITY boot0=%s%s onlyA=%s%s", b0Lo, b0Hi, oaLo, oaHi);
        log_line_a(msg);
        if (lstrcmpA(b0Lo, "FFFFFFFF") == 0 && lstrcmpA(b0Hi, "FFFFFFFF") == 0) {
            log_line_a("ERROR: OP_READ(OBJ_IDENTITY) returned empty Boot0 digest");
            rc = 25;
            goto done;
        }
    }

    /* 2. Write & commit Config v2 (OBJ_CONFIG) */
    cmdLen = (DWORD)lstrlenA(kTestCmd);
    cfgTotal = 16u + cmdLen;
    ZeroMemory(cfgBlob, sizeof(cfgBlob));
    cfgBlob[0] = 'T'; cfgBlob[1] = 'K'; cfgBlob[2] = 'H'; cfgBlob[3] = 'W';
    cfgBlob[4] = 2u; /* CFG_VERSION */
    cfgBlob[5] = 1u; /* CFG_ACTION_SCRIPT */
    cfgBlob[6] = 4u; /* CFG_FMT_SHORT */
    cfgBlob[7] = 0u;
    cfgBlob[8] = (BYTE)cmdLen; cfgBlob[9] = (BYTE)(cmdLen >> 8);
    cfgBlob[10] = 3u; cfgBlob[11] = 0u; /* maxUses = 3 */
    CopyMemory(cfgBlob + 16, kTestCmd, cmdLen);
    /* CRC over [0..11] + payload */
    {
        BYTE crcBuf[64];
        CopyMemory(crcBuf, cfgBlob, 12);
        CopyMemory(crcBuf + 12, cfgBlob + 16, cmdLen);
        cfgCrc = crc16_ccitt(crcBuf, 12 + cmdLen);
    }
    cfgBlob[12] = (BYTE)cfgCrc; cfgBlob[13] = (BYTE)(cfgCrc >> 8);
    cfgBlob[14] = 0x00; cfgBlob[15] = 0x00;

    CopyMemory(beginPay, expectUid, 4);
    beginPay[4] = (BYTE)cfgCrc; beginPay[5] = (BYTE)(cfgCrc >> 8);
    build_v3_pkt(tx, OP_BEGIN, seq++, OBJ_CONFIG, 5, (WORD)cfgTotal, 100, beginPay, 6);
    if (!hid_v3_xchg(h, tx, rx) || rx[6] != ST_OK) {
        log_line_a("ERROR: OP_BEGIN(OBJ_CONFIG) failed");
        rc = 26;
        goto done;
    }
    for (off = 0; off < cfgTotal; off += 16u) {
        chunk = (cfgTotal - off > 16u) ? 16u : (cfgTotal - off);
        build_v3_pkt(tx, OP_DATA, seq++, OBJ_CONFIG, (BYTE)chunk, (WORD)off, 100, cfgBlob + off, chunk);
        if (!hid_v3_xchg(h, tx, rx) || rx[6] != ST_OK) {
            log_line_a("ERROR: OP_DATA(OBJ_CONFIG) failed");
            rc = 27;
            goto done;
        }
    }
    build_v3_pkt(tx, OP_COMMIT, seq++, OBJ_CONFIG, 0, 0, 100, expectUid, 4);
    if (!hid_v3_xchg(h, tx, rx) || rx[6] != ST_OK) {
        log_line_a("ERROR: OP_COMMIT(OBJ_CONFIG) failed");
        rc = 28;
        goto done;
    }

    /* 3. Verify OP_INFO reflects Config v2 + maxUses=3 + remUses=3 */
    build_v3_pkt(tx, OP_INFO, seq++, 0, 0, 0, 0, NULL, 0);
    if (!hid_v3_xchg(h, tx, rx) || rx[6] != ST_OK) {
        log_line_a("ERROR: OP_INFO after config commit failed");
        rc = 29;
        goto done;
    }
    cfgLenOut = (WORD)rx[24] | ((WORD)rx[25] << 8);
    maxUsesOut = (WORD)rx[26] | ((WORD)rx[27] << 8);
    remUsesOut = (WORD)rx[28] | ((WORD)rx[29] << 8);
    wsprintfA(msg, "V3_CFG_INFO flags=0x%02X cfgLen=%u maxUses=%u remUses=%u",
              (unsigned)rx[7], (unsigned)cfgLenOut, (unsigned)maxUsesOut, (unsigned)remUsesOut);
    log_line_a(msg);
    if (!(rx[7] & INFO_FLAG_CFG) || cfgLenOut != (WORD)cmdLen || maxUsesOut != 3u || remUsesOut != 3u) {
        log_line_a("ERROR: OP_INFO config metadata mismatch");
        rc = 30;
        goto done;
    }

    /* 4. Read back Config v2 via OP_READ */
    ZeroMemory(cfgRead, sizeof(cfgRead));
    for (off = 0; off < cfgTotal; off += 16u) {
        chunk = (cfgTotal - off > 16u) ? 16u : (cfgTotal - off);
        build_v3_pkt(tx, OP_READ, seq++, OBJ_CONFIG, (BYTE)chunk, (WORD)off, 101, expectUid, 4);
        if (!hid_v3_xchg(h, tx, rx) || rx[6] != ST_OK) {
            log_line_a("ERROR: OP_READ(OBJ_CONFIG) failed");
            rc = 31;
            goto done;
        }
        CopyMemory(cfgRead + off, rx + 12, chunk);
    }
    cfgBlob[14] = 0x5Au; cfgBlob[15] = 0xA5u;
    for (off = 0; off < cfgTotal; ++off) {
        if (cfgRead[off] != cfgBlob[off]) {
            log_line_a("ERROR: Config v2 readback mismatch");
            rc = 32;
            goto done;
        }
    }
    log_line_a("V3_CFG_READBACK=PASS");

    /* 5. Write & read back OBJ_NAME (UTF-16LE product string) */
    nameBytesLen = (DWORD)lstrlenW(kTestName) * sizeof(WCHAR);
    ZeroMemory(nameBytes, sizeof(nameBytes));
    CopyMemory(nameBytes, kTestName, nameBytesLen);
    nameCrc = crc16_ccitt(nameBytes, nameBytesLen);
    CopyMemory(beginPay, expectUid, 4);
    beginPay[4] = (BYTE)nameCrc; beginPay[5] = (BYTE)(nameCrc >> 8);
    build_v3_pkt(tx, OP_BEGIN, seq++, OBJ_NAME, 5, (WORD)nameBytesLen, 200, beginPay, 6);
    if (!hid_v3_xchg(h, tx, rx) || rx[6] != ST_OK) {
        log_line_a("ERROR: OP_BEGIN(OBJ_NAME) failed");
        rc = 33;
        goto done;
    }
    for (off = 0; off < nameBytesLen; off += 16u) {
        chunk = (nameBytesLen - off > 16u) ? 16u : (nameBytesLen - off);
        build_v3_pkt(tx, OP_DATA, seq++, OBJ_NAME, (BYTE)chunk, (WORD)off, 200, nameBytes + off, chunk);
        if (!hid_v3_xchg(h, tx, rx) || rx[6] != ST_OK) {
            log_line_a("ERROR: OP_DATA(OBJ_NAME) failed");
            rc = 34;
            goto done;
        }
    }
    build_v3_pkt(tx, OP_COMMIT, seq++, OBJ_NAME, 0, 0, 200, expectUid, 4);
    if (!hid_v3_xchg(h, tx, rx) || rx[6] != ST_OK) {
        log_line_a("ERROR: OP_COMMIT(OBJ_NAME) failed");
        rc = 35;
        goto done;
    }
    ZeroMemory(nameRead, sizeof(nameRead));
    for (off = 0; off < nameBytesLen; off += 16u) {
        chunk = (nameBytesLen - off > 16u) ? 16u : (nameBytesLen - off);
        build_v3_pkt(tx, OP_READ, seq++, OBJ_NAME, (BYTE)chunk, (WORD)off, 201, expectUid, 4);
        if (!hid_v3_xchg(h, tx, rx) || rx[6] != ST_OK) {
            log_line_a("ERROR: OP_READ(OBJ_NAME) failed");
            rc = 36;
            goto done;
        }
        CopyMemory(nameRead + off, rx + 12, chunk);
    }
    for (off = 0; off < nameBytesLen; ++off) {
        if (nameRead[off] != nameBytes[off]) {
            log_line_a("ERROR: OBJ_NAME readback mismatch");
            rc = 37;
            goto done;
        }
    }
    log_line_a("V3_NAME_READBACK=PASS");
    log_line_a("CHECK_VENDOR_HID=PASS");
    rc = 0;

done:
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    return rc;
}

typedef struct KBD_LISTENER_STATE {
    char expected[256];
    char received[256];
    DWORD recvLen;
    DWORD ch552DownCount;
    DWORD otherDownCount;
    DWORD capsEvents;
    BOOL shiftDown;
    BOOL capsOn;
    BOOL initialCaps;
    BOOL settleArmed;
    WCHAR matchedDevice[512];
} KBD_LISTENER_STATE;

static KBD_LISTENER_STATE g_kbd;

static BOOL raw_device_is_ch552(HANDLE hDevice, WCHAR outName[512]) {
    UINT sz = 512;
    if (!hDevice) return FALSE;
    outName[0] = 0;
    if (GetRawInputDeviceInfoW(hDevice, RIDI_DEVICENAME, outName, &sz) == (UINT)-1) {
        return FALSE;
    }
    outName[511] = 0;
    return w_contains_ci(outName, L"vid_1209") && w_contains_ci(outName, L"pid_c55d");
}

static LRESULT CALLBACK kbd_wnd_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_INPUT) {
        UINT size = 0;
        if (GetRawInputData((HRAWINPUT)lParam, RID_INPUT, NULL, &size, sizeof(RAWINPUTHEADER)) == 0
            && size > 0 && size <= 256) {
            BYTE buf[256];
            if (GetRawInputData((HRAWINPUT)lParam, RID_INPUT, buf, &size, sizeof(RAWINPUTHEADER)) == size) {
                RAWINPUT *raw = (RAWINPUT *)buf;
                if (raw->header.dwType == RIM_TYPEKEYBOARD) {
                    WCHAR devName[512];
                    BOOL isBreak = (raw->data.keyboard.Flags & RI_KEY_BREAK) != 0;
                    USHORT vkey = raw->data.keyboard.VKey;
                    USHORT make = raw->data.keyboard.MakeCode;
                    if (!raw_device_is_ch552(raw->header.hDevice, devName)) {
                        if (!isBreak) g_kbd.otherDownCount++;
                        return 0;
                    }
                    if (!g_kbd.matchedDevice[0]) lstrcpyW(g_kbd.matchedDevice, devName);
                    if (vkey == 0xFFu) return 0;
                    if (vkey == VK_SHIFT || vkey == VK_LSHIFT || vkey == VK_RSHIFT) {
                        g_kbd.shiftDown = !isBreak;
                        return 0;
                    }
                    if (isBreak) return 0;
                    g_kbd.ch552DownCount++;
                    if (vkey == VK_CAPITAL) {
                        g_kbd.capsOn = !g_kbd.capsOn;
                        g_kbd.capsEvents++;
                        if (lstrcmpA(g_kbd.received, g_kbd.expected) == 0
                            && g_kbd.capsOn == g_kbd.initialCaps) {
                            PostQuitMessage(0);
                        }
                        return 0;
                    }
                    {
                        BYTE ks[256];
                        WCHAR wchars[8];
                        int n, i;
                        ZeroMemory(ks, sizeof(ks));
                        if (g_kbd.shiftDown) {
                            ks[VK_SHIFT] = 0x80u;
                            ks[VK_LSHIFT] = 0x80u;
                        }
                        if (g_kbd.capsOn) ks[VK_CAPITAL] = 0x01u;
                        n = ToUnicode(vkey, make, ks, wchars, 8, 0);
                        if (n > 0) {
                            for (i = 0; i < n; ++i) {
                                if (wchars[i] >= 0x20u && wchars[i] <= 0x7Eu
                                    && g_kbd.recvLen + 1 < sizeof(g_kbd.received)) {
                                    g_kbd.received[g_kbd.recvLen++] = (char)wchars[i];
                                    g_kbd.received[g_kbd.recvLen] = 0;
                                }
                            }
                        }
                    }
                    if (lstrcmpA(g_kbd.received, g_kbd.expected) == 0) {
                        if (g_kbd.capsOn == g_kbd.initialCaps) {
                            PostQuitMessage(0);
                        } else if (!g_kbd.settleArmed) {
                            g_kbd.settleArmed = TRUE;
                            SetTimer(hwnd, 2, 3000, NULL);
                        }
                    }
                }
            }
        }
        return 0;
    }
    if (msg == WM_TIMER) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static int cmd_listen_kbd(const WCHAR *expectedW, const WCHAR *timeoutW, const WCHAR *readyFileW) {
    UINT numDevs = 0, i;
    PRAWINPUTDEVICELIST devList = NULL;
    BOOL foundKbd = FALSE;
    DWORD timeoutMs = 20000;
    WNDCLASSW wc;
    HWND hwnd;
    RAWINPUTDEVICE rid;
    MSG msg;
    char line[1024];

    ZeroMemory(&g_kbd, sizeof(g_kbd));
    if (!wide_to_ascii_buf(expectedW, g_kbd.expected, sizeof(g_kbd.expected))
        || !g_kbd.expected[0] || !parse_u32_w(timeoutW, &timeoutMs)) {
        log_line_a("ERROR: invalid --listen-kbd arguments");
        return 2;
    }

    if (GetRawInputDeviceList(NULL, &numDevs, sizeof(RAWINPUTDEVICELIST)) == 0 && numDevs > 0) {
        devList = (PRAWINPUTDEVICELIST)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                                 numDevs * sizeof(RAWINPUTDEVICELIST));
        if (devList) {
            UINT got = numDevs;
            if (GetRawInputDeviceList(devList, &got, sizeof(RAWINPUTDEVICELIST)) != (UINT)-1) {
                for (i = 0; i < got; ++i) {
                    if (devList[i].dwType == RIM_TYPEKEYBOARD) {
                        WCHAR nameW[512];
                        if (raw_device_is_ch552(devList[i].hDevice, nameW)) {
                            foundKbd = TRUE;
                            lstrcpyW(g_kbd.matchedDevice, nameW);
                            log_line_w(nameW);
                            break;
                        }
                    }
                }
            }
            HeapFree(GetProcessHeap(), 0, devList);
        }
    }
    if (!foundKbd) {
        log_line_a("ERROR: CH552 keyboard (VID_1209&PID_C55D) not found in GetRawInputDeviceList");
        return 40;
    }

    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = kbd_wnd_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"CxCh552KbdProbeWnd";
    RegisterClassW(&wc);

    hwnd = CreateWindowExW(0, wc.lpszClassName, L"CxCh552KbdProbe", 0,
                           0, 0, 0, 0, HWND_MESSAGE, NULL, wc.hInstance, NULL);
    if (!hwnd) {
        log_line_a("ERROR: CreateWindowExW(HWND_MESSAGE) failed");
        return 41;
    }

    rid.usUsagePage = 0x01;
    rid.usUsage = 0x06;
    rid.dwFlags = RIDEV_INPUTSINK;
    rid.hwndTarget = hwnd;
    if (!RegisterRawInputDevices(&rid, 1, sizeof(rid))) {
        wsprintfA(line, "ERROR: RegisterRawInputDevices failed err=%u", (unsigned)GetLastError());
        log_line_a(line);
        DestroyWindow(hwnd);
        return 42;
    }

    g_kbd.initialCaps = (GetKeyState(VK_CAPITAL) & 1) ? TRUE : FALSE;
    g_kbd.capsOn = g_kbd.initialCaps;
    SetTimer(hwnd, 1, timeoutMs, NULL);

    if (!write_text_file_a(readyFileW, "READY\r\n")) {
        log_line_a("ERROR: failed to write READY marker file");
        DestroyWindow(hwnd);
        return 43;
    }

    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    DestroyWindow(hwnd);
    wsprintfA(line, "KBD_EXPECTED=%s", g_kbd.expected);
    log_line_a(line);
    wsprintfA(line, "KBD_RECEIVED=%s", g_kbd.received);
    log_line_a(line);
    wsprintfA(line, "KBD_CH552_DOWNS=%u KBD_OTHER_DOWNS=%u KBD_CAPS_EVENTS=%u KBD_CAPS_INIT=%u KBD_CAPS_END=%u",
              (unsigned)g_kbd.ch552DownCount, (unsigned)g_kbd.otherDownCount,
              (unsigned)g_kbd.capsEvents, (unsigned)g_kbd.initialCaps, (unsigned)g_kbd.capsOn);
    log_line_a(line);

    if (lstrcmpA(g_kbd.received, g_kbd.expected) != 0) {
        log_line_a("LISTEN_KBD=FAIL");
        return 44;
    }
    log_line_a("LISTEN_KBD=PASS");
    return 0;
}

static int cmd_check_unplugged(void) {
    char got[9];
    SetEnvironmentVariableW(L"CXPLUS_AUX_DEVICE_SN", NULL);
    SetEnvironmentVariableW(L"TIKU_AUX_DEVICE_SN", NULL);
    cx_aux_device_sn_reset_for_test();
    cx_aux_device_sn_capture_first_step();
    if (cx_aux_device_sn_get_a(got)) {
        char msg[128];
        wsprintfA(msg, "ERROR: expected CH552 unplugged, but still captured SN=%s", got);
        log_line_a(msg);
        return 50;
    }
    log_line_a("CHECK_UNPLUGGED=PASS");
    return 0;
}

static int cmd_verify_handoff(const WCHAR *expectedW, const WCHAR *cliSnW) {
    char expectedRaw[32], expected[9], got[9], msg[256];
    HID_API_TABLE api;
    CH552_ENUM_RESULT res;

    if (!wide_to_ascii_buf(expectedW, expectedRaw, sizeof(expectedRaw))
        || !cx_aux_device_sn_normalize_a(expectedRaw, expected)) {
        log_line_a("ERROR: invalid expected SN");
        return 2;
    }
    if (hid_api_load(&api)) {
        enum_ch552_hid_interfaces(&api, &res, FALSE);
        hid_api_unload(&api);
        if (res.totalCount != 0) {
            log_line_a("ERROR: hardware must be unplugged during handoff check");
            return 60;
        }
    }

    /* 1. Verify env var handoff (CXPLUS_AUX_DEVICE_SN) while hardware is unplugged */
    cx_aux_device_sn_reset_for_test();
    cx_aux_device_sn_capture_first_step();
    if (!cx_aux_device_sn_get_a(got) || lstrcmpA(got, expected) != 0) {
        wsprintfA(msg, "ERROR: env handoff failed got=%s expected=%s", got[0] ? got : "(empty)", expected);
        log_line_a(msg);
        return 61;
    }

    /* 2. Verify CLI --aux-device-sn adopt handoff (simulating UAC ShellExecuteW) with empty env */
    SetEnvironmentVariableW(L"CXPLUS_AUX_DEVICE_SN", NULL);
    SetEnvironmentVariableW(L"TIKU_AUX_DEVICE_SN", NULL);
    cx_aux_device_sn_reset_for_test();
    cx_aux_device_sn_capture_first_step();
    if (cx_aux_device_sn_get_a(got)) {
        log_line_a("ERROR: expected empty SN before CLI adopt");
        return 62;
    }
    cx_aux_device_sn_adopt_w(cliSnW);
    if (!cx_aux_device_sn_get_a(got) || lstrcmpA(got, expected) != 0) {
        log_line_a("ERROR: CLI --aux-device-sn adopt handoff failed");
        return 63;
    }
    log_line_a("VERIFY_HANDOFF=PASS");
    return 0;
}

static BOOL run_self_child(const WCHAR *argsW, const WCHAR *envSnW, DWORD *exitCodeOut) {
    WCHAR exePath[MAX_PATH];
    WCHAR cmdLine[1024];
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    DWORD code = 99;

    if (!GetModuleFileNameW(NULL, exePath, ARRAYSIZE(exePath))) return FALSE;
    wsprintfW(cmdLine, L"\"%s\" %s", exePath, argsW);
    SetEnvironmentVariableW(L"CXPLUS_AUX_DEVICE_SN", envSnW);
    SetEnvironmentVariableW(L"TIKU_AUX_DEVICE_SN", NULL);

    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(exePath, cmdLine, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        return FALSE;
    }
    WaitForSingleObject(pi.hProcess, 15000);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (exitCodeOut) *exitCodeOut = code;
    return code == 0;
}

static int cmd_capture_then_wait_unplug(const WCHAR *expectedW, const WCHAR *capturedFileW, const WCHAR *goFileW) {
    char expectedRaw[32], expected[9], snBefore[9], snAfter[9], buf[128];
    WCHAR snBeforeW[9];
    DWORD waited = 0, childCode = 0;
    HID_API_TABLE api;
    CH552_ENUM_RESULT res;

    if (!wide_to_ascii_buf(expectedW, expectedRaw, sizeof(expectedRaw))
        || !cx_aux_device_sn_normalize_a(expectedRaw, expected)) {
        log_line_a("ERROR: invalid expected SN");
        return 2;
    }

    /* Step 1: capture immediately before unplug */
    SetEnvironmentVariableW(L"CXPLUS_AUX_DEVICE_SN", NULL);
    SetEnvironmentVariableW(L"TIKU_AUX_DEVICE_SN", NULL);
    cx_aux_device_sn_reset_for_test();
    cx_aux_device_sn_capture_first_step();
    if (!cx_aux_device_sn_get_a(snBefore) || !cx_aux_device_sn_get_w(snBeforeW)
        || lstrcmpA(snBefore, expected) != 0) {
        log_line_a("ERROR: initial step-1 capture failed before unplug");
        return 70;
    }
    wsprintfA(buf, "CAPTURED=%s\r\n", snBefore);
    if (!write_text_file_a(capturedFileW, buf)) {
        log_line_a("ERROR: failed to write CAPTURED marker file");
        return 71;
    }
    log_line_a("STEP1_CAPTURED=PASS");

    /* Step 2: wait for host to unplug virtual CH552 and create GO_FILE */
    while (GetFileAttributesW(goFileW) == INVALID_FILE_ATTRIBUTES) {
        Sleep(200);
        waited += 200;
        if (waited >= 60000) {
            log_line_a("ERROR: timed out waiting for unplug GO_FILE");
            return 72;
        }
    }

    /* Step 3: confirm live HID device is truly gone, while cached SN remains intact */
    if (!hid_api_load(&api)) return 73;
    enum_ch552_hid_interfaces(&api, &res, FALSE);
    hid_api_unload(&api);
    if (res.totalCount != 0) {
        log_line_a("ERROR: CH552 HID interface still present after unplug");
        return 74;
    }
    if (!cx_aux_device_sn_get_a(snAfter) || lstrcmpA(snAfter, expected) != 0) {
        log_line_a("ERROR: captured SN lost after CH552 unplug");
        return 75;
    }
    log_line_a("SURVIVED_UNPLUG_IN_MEMORY=PASS");

    /* Step 4: verify child handoff (UAC CLI + env) preserves SN with hardware unplugged */
    {
        WCHAR childArgs[256];
        wsprintfW(childArgs, L"--verify-handoff %s --aux-device-sn %s", expectedW, snBeforeW);
        if (!run_self_child(childArgs, snBeforeW, &childCode)) {
            wsprintfA(buf, "ERROR: child --verify-handoff failed exit=%u", (unsigned)childCode);
            log_line_a(buf);
            return 76;
        }
    }
    log_line_a("SURVIVED_UNPLUG_CHILD_HANDOFF=PASS");

    /* Step 5: verify fresh child without env/CLI sees unplugged state */
    if (!run_self_child(L"--check-unplugged", NULL, &childCode)) {
        wsprintfA(buf, "ERROR: child --check-unplugged failed exit=%u", (unsigned)childCode);
        log_line_a(buf);
        return 77;
    }
    log_line_a("CAPTURE_THEN_WAIT_UNPLUG=PASS");
    return 0;
}

void __stdcall Ch552HidProbeMain(void) {
    int argc = 0, i, rc = 2;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const WCHAR *outPath = NULL;
    const WCHAR *cliAuxSn = NULL;

    if (!argv || argc < 2) {
        log_line_a("Usage: ch552-hid-probe.exe --check-sn|--check-vendor-hid|--listen-kbd|--capture-then-wait-unplug|--verify-handoff|--check-unplugged");
        ExitProcess(2);
    }

    for (i = 1; i + 1 < argc; ++i) {
        if (lstrcmpiW(argv[i], L"--out") == 0) outPath = argv[i + 1];
        else if (lstrcmpiW(argv[i], L"--aux-device-sn") == 0) cliAuxSn = argv[i + 1];
    }
    if (!open_out_file(outPath)) {
        ExitProcess(3);
    }

    if (lstrcmpiW(argv[1], L"--check-sn") == 0 && argc >= 3) {
        rc = cmd_check_sn(argv[2]);
    } else if (lstrcmpiW(argv[1], L"--check-vendor-hid") == 0 && argc >= 3) {
        rc = cmd_check_vendor_hid(argv[2]);
    } else if (lstrcmpiW(argv[1], L"--listen-kbd") == 0 && argc >= 5) {
        rc = cmd_listen_kbd(argv[2], argv[3], argv[4]);
    } else if (lstrcmpiW(argv[1], L"--capture-then-wait-unplug") == 0 && argc >= 5) {
        rc = cmd_capture_then_wait_unplug(argv[2], argv[3], argv[4]);
    } else if (lstrcmpiW(argv[1], L"--verify-handoff") == 0 && argc >= 3 && cliAuxSn) {
        rc = cmd_verify_handoff(argv[2], cliAuxSn);
    } else if (lstrcmpiW(argv[1], L"--check-unplugged") == 0) {
        rc = cmd_check_unplugged();
    } else {
        log_line_a("ERROR: unknown or incomplete subcommand");
        rc = 2;
    }

    close_out_file();
    LocalFree(argv);
    ExitProcess((UINT)rc);
}
