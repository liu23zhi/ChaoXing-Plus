#ifndef CX_ORDINARY_NETWORK_H
#define CX_ORDINARY_NETWORK_H
#include <windows.h>

typedef enum { CX_PUBLIC, CX_LOOPBACK, CX_LAN } CX_NETWORK;

static CX_NETWORK cx_ipv4_octets_network(DWORD a, DWORD b, DWORD c, DWORD d) {
    if (a == 127 && !b && !c && d == 1) return CX_LOOPBACK;
    if (a == 10 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168)) return CX_LAN;
    return CX_PUBLIC;
}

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
    return cx_ipv4_octets_network(ip[0], ip[1], ip[2], ip[3]);
}

typedef LONG (NTAPI *CX_NETWORK_PARSE_IPV6)(PCWSTR, PCWSTR *, void *);

/* Classify a bracketed IPv6 literal without DNS resolution. Accepts loopback
   (::1), unique-local (fc00::/7), and link-local (fe80::/10). An optional
   zone identifier is validated and ignored for classification; the canonical
   URL keeps it for WinHTTP. */
static CX_NETWORK cx_ipv6_network(const WCHAR *first, const WCHAR *end) {
    WCHAR text[64];
    USHORT words[8];
    const WCHAR *p, *parseEnd = NULL;
    HMODULE ntdll;
    CX_NETWORK_PARSE_IPV6 parse;
    DWORD n = 0, i;
    if (!first || !end || first >= end) return CX_PUBLIC;
    p = first;
    while (p < end && *p != L'%') {
        if (n >= ARRAYSIZE(text) - 1) return CX_PUBLIC;
        text[n++] = *p++;
    }
    if (!n) return CX_PUBLIC;
    if (p < end) {
        if (*p != L'%' || ++p >= end) return CX_PUBLIC;
        for (; p < end; ++p) {
            WCHAR ch = *p;
            if (!((ch >= L'0' && ch <= L'9') || (ch >= L'a' && ch <= L'z') ||
                (ch >= L'A' && ch <= L'Z') || ch == L'-' || ch == L'_' || ch == L'.' || ch == L'%'))
                return CX_PUBLIC;
        }
    }
    text[n] = 0;
    ntdll = GetModuleHandleW(L"ntdll.dll");
    parse = ntdll ? (CX_NETWORK_PARSE_IPV6)(void *)GetProcAddress(ntdll, "RtlIpv6StringToAddressW") : NULL;
    if (!parse || parse(text, &parseEnd, words) != 0 || !parseEnd || *parseEnd) return CX_PUBLIC;
    /* RtlIpv6StringToAddressW stores network-order bytes in the USHORT array. */
    for (i = 0; i < 8; ++i) words[i] = (USHORT)((words[i] << 8) | (words[i] >> 8));
    for (i = 0; i < 7 && !words[i]; ++i) { }
    if (i == 7 && words[7] == 1) return CX_LOOPBACK;
    if ((words[0] & 0xFE00) == 0xFC00 || (words[0] & 0xFFC0) == 0xFE80) return CX_LAN;
    return CX_PUBLIC;
}

/* Returns only test-capable service roots, with an optional historical
   API suffix. An untrusted or malformed address never qualifies. */
static CX_NETWORK cx_test_network(const WCHAR *base) {
    const WCHAR *host, *p, *end;
    DWORD port = 0;
    CX_NETWORK network;
    if (!base || lstrlenW(base) < 9) return CX_PUBLIC;
    if (CompareStringOrdinal(base, 7, L"http://", 7, TRUE) == CSTR_EQUAL) host = base + 7;
    else if (CompareStringOrdinal(base, 8, L"https://", 8, TRUE) == CSTR_EQUAL) host = base + 8;
    else return CX_PUBLIC;
    if (*host == L'[') {
        for (p = host + 1; *p && *p != L']' && *p != L'/'; ++p) { }
        if (*p != L']') return CX_PUBLIC;
        network = cx_ipv6_network(host + 1, p);
        ++p;
    } else {
        for (p = host; *p && *p != L':' && *p != L'/'; ++p) { }
        network = cx_numeric_network(host, p);
    }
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
