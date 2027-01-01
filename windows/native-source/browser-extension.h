#ifndef CX_BROWSER_EXTENSION_H
#define CX_BROWSER_EXTENSION_H

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define CX_ORDINARY_SESSION_MARKER L"普通 Windows 原生通道 v1"
#define CX_EXTENSION_INCOMPATIBLE L"当前扩展不支持多浏览器模式。请在题库更新扩展后重试。"

/* Validates the complete package in memory without creating files. */
BOOL cx_browser_extension_verify(const BYTE *data, DWORD size,
                                 const WCHAR *expectedExtensionId,
                                 WCHAR *error, DWORD errorCapacity);

/* Also checks the signed ordinary-native manifest capability, before choosing cached bytes. */
BOOL cx_browser_extension_verify_ordinary(const BYTE *data, DWORD size,
    const WCHAR *expectedExtensionId, WCHAR *error, DWORD errorCapacity);
BOOL cx_browser_extension_ordinary_manifest(const BYTE *bytes, DWORD size, WCHAR *version, DWORD versionCapacity);

/* Extracts a signed CRX3 into a newly created, private session directory.
   The caller owns that directory. Archive paths, CRCs, sizes and the CRX
   developer signature are checked before any browser loads the result. */
BOOL cx_browser_extension_extract(const BYTE *data, DWORD size, const WCHAR *directory, const WCHAR *ordinaryID,
                                  WCHAR *extensionId, DWORD idCapacity,
                                  WCHAR *error, DWORD errorCapacity);
BOOL cx_browser_extension_extract_file(const WCHAR *file, const WCHAR *directory, const WCHAR *ordinaryID,
                                       WCHAR *extensionId, DWORD idCapacity,
                                       WCHAR *error, DWORD errorCapacity);

#endif
