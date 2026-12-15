#ifndef CX_ORDINARY_NETWORK_H
#define CX_ORDINARY_NETWORK_H
#include <windows.h>

typedef enum { CX_PUBLIC, CX_LOOPBACK, CX_LAN } CX_NETWORK;

/* Match the raw authority before an OS URL parser can turn a shortened,
   octal, integer or escaped host into a different IPv4 address. */
static CX_NETWORK cx_numeric_network(const WCHAR *first, const WCHAR *end) {
    DWORD ip[4], i;
    for (i = 0; i < 4; ++i) {
        const WCHAR *start = first;
        DWORD n = 0;
        while (first < end && *first >= L'0' && *first <= L'9') {
            n = n * 10 + (*first++ - L'0');
            if (n > 255) return CX_PUBLIC;
        }
        if (first == start || (first - start > 1 && *start == L'0')) return CX_PUBLIC;
        ip[i] = n;
        if (i < 3 && (first == end || *first++ != L'.')) return CX_PUBLIC;
    }
    if (first != end) return CX_PUBLIC;
    if (ip[0] == 127 && !ip[1] && !ip[2] && ip[3] == 1) return CX_LOOPBACK;
    if (ip[0] == 10 || (ip[0] == 172 && ip[1] >= 16 && ip[1] <= 31) ||
        (ip[0] == 192 && ip[1] == 168)) return CX_LAN;
    return CX_PUBLIC;
}

/* Returns only test-capable service roots, with an optional historical
   API suffix. An untrusted or malformed address never qualifies. */
static CX_NETWORK cx_test_network(const WCHAR *base) {
    const WCHAR *host, *p, *end;
    DWORD port = 0;
    CX_NETWORK network;
    if (!base || lstrlenW(base) < 14) return CX_PUBLIC;
    if (CompareStringOrdinal(base, 7, L"http://", 7, TRUE) == CSTR_EQUAL) host = base + 7;
    else if (CompareStringOrdinal(base, 8, L"https://", 8, TRUE) == CSTR_EQUAL) host = base + 8;
    else return CX_PUBLIC;
    for (p = host; *p && *p != L':' && *p != L'/'; ++p) { }
    network = cx_numeric_network(host, p);
    if (network == CX_PUBLIC) return CX_PUBLIC;
    if (*p == L':') {
        if (*++p < L'1' || *p > L'9') return CX_PUBLIC;
        while (*p >= L'0' && *p <= L'9') {
            port = port * 10 + (*p++ - L'0');
            if (port > 65535) return CX_PUBLIC;
        }
    }
    if (*p && *p != L'/') return CX_PUBLIC;
    end = p + lstrlenW(p);
    while (end > p && end[-1] == L'/') --end;
    if (end == p || (end-p == 4 && CompareStringOrdinal(p,4,L"/api",4,TRUE) == CSTR_EQUAL)
        || (end-p == 16 && CompareStringOrdinal(p,16,L"/adapter-service",16,TRUE) == CSTR_EQUAL))
        return network;
    return CX_PUBLIC;
}
#endif
