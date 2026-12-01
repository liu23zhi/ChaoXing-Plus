#ifndef CX_NATIVE_D04_H
#define CX_NATIVE_D04_H
#include <windows.h>

/* Only the ordinary build operator can set this literal. A configured or
 * user-entered service URL by itself cannot opt a host into D04. */
#ifndef CX_D04_PROVIDER_ORIGIN
#define CX_D04_PROVIDER_ORIGIN L""
#endif
#define CX_D04_VERSION "v1.1"
#define CX_D04_HASH "e9c967cd8432aa719b6f3055548dbd7ec16055b54180ce7198813ba98dfd35d9"
#define CX_D04_SUMMARY "用户协议与必要运行日志告知"
#define CX_D04_ADMISSION_PATH L"api/extension-logs/status/admission?mode=native_browser"
#define CX_D04_STATUS_PREFIX L"api/extension-logs/status?mode=native_browser&device_id="

static __inline BOOL cx_d04_provider_matches(const WCHAR *base) {
    const WCHAR *pin = CX_D04_PROVIDER_ORIGIN;
    return pin[0] && base && CompareStringOrdinal(base, -1, pin, -1, FALSE) == CSTR_EQUAL;
}

/* A native runtime device is a lowercase UUID. Never allow escaping a path or
 * adding a query field, even on the one configured provider. */
static __inline BOOL cx_d04_transport_allowed(const WCHAR *base, const WCHAR *method,
                                             const WCHAR *path, const char *json) {
    DWORD i, prefix = ARRAYSIZE(CX_D04_STATUS_PREFIX) - 1;
    if (!cx_d04_provider_matches(base) || !method || !path || !json || !json[0]
        || CompareStringOrdinal(method, -1, L"POST", -1, FALSE) != CSTR_EQUAL) return FALSE;
    if (CompareStringOrdinal(path, -1, CX_D04_ADMISSION_PATH, -1, FALSE) == CSTR_EQUAL) return TRUE;
    if ((DWORD)lstrlenW(path) != prefix + 36 ||
        CompareStringOrdinal(path, prefix, CX_D04_STATUS_PREFIX, prefix, FALSE) != CSTR_EQUAL) return FALSE;
    for (i = 0; i < 36; ++i) {
        WCHAR c = path[prefix + i];
        if (i == 8 || i == 13 || i == 18 || i == 23) { if (c != L'-') return FALSE; }
        else if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f'))) return FALSE;
    }
    return TRUE;
}
#endif
