#ifndef CX_ORDINARY_DATA_H
#define CX_ORDINARY_DATA_H

#include "options.h"

/* Only the ordinary browser profile uses this layout. Paths are relative
   to a single root, never to the current working directory at the time of
   an individual read, write or asynchronous callback. */
#define CX_ORDINARY_ROOT L"chaoxing_plus_data"
#define CX_ORDINARY_PROVIDER L"settings\\server.txt"
#define CX_ORDINARY_CREDENTIAL L"settings\\token.dpapi"
#define CX_ORDINARY_DEVICE L"device\\identity.json"
#define CX_ORDINARY_AGREEMENTS L"agreements"
#define CX_ORDINARY_QUESTIONS L"cache\\questions"
#define CX_ORDINARY_EXTENSIONS L"cache\\extensions"
#define CX_ORDINARY_DIAGNOSTICS L"diagnostics"

/* cx_options_init also serves other modes and populates a generic fallback.
   Use only explicit data directories for the ordinary profile. */
static __inline const WCHAR *cx_ordinary_configured_root(const CX_OPTIONS *o) {
    return o && o->dataDirSet ? o->dataDir : NULL;
}

/* The built-in name is also the default exported by the parameter tools.
   Resolve other explicit paths once, following Windows path semantics. */
static __inline BOOL cx_ordinary_root(const WCHAR *configured, WCHAR *out, DWORD cap) {
    DWORD n;
    if (!out || !cap) return FALSE;
    if (cap < 4) goto fail;
    if (!configured || !*configured || !lstrcmpiW(configured, CX_ORDINARY_ROOT)) {
        n = GetModuleFileNameW(NULL, out, cap);
        if (!n || n >= cap) goto fail;
        while (n && out[n - 1] != L'\\') --n;
        if (!n || cap - n < ARRAYSIZE(CX_ORDINARY_ROOT)) goto fail;
        CopyMemory(out + n, CX_ORDINARY_ROOT, sizeof(CX_ORDINARY_ROOT));
        n += ARRAYSIZE(CX_ORDINARY_ROOT) - 1;
    } else {
        n = GetFullPathNameW(configured, cap, out, NULL);
        if (!n || n >= cap) goto fail;
    }
    if (n < 3 || out[1] != L':' || out[2] != L'\\') goto fail;
    while (n > 3 && out[n - 1] == L'\\') out[--n] = 0;
    return TRUE;
fail:
    out[0] = 0;
    SetLastError(ERROR_INVALID_NAME);
    return FALSE;
}

static __inline BOOL cx_ordinary_missing(DWORD code) {
    return code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND;
}

/* Only internal constants or digest-based file names are accepted as
   children. Missing parents are harmless on a cold read. A write creates
   just the required parents; never follow directory junctions or ADS. */
static __inline BOOL cx_ordinary_child(const WCHAR *root, const WCHAR *relative,
    WCHAR *out, DWORD cap, BOOL directory, BOOL create) {
    DWORD i, n, extra, attr, failure = ERROR_INVALID_NAME;
    if (!cx_ordinary_root(root, out, cap)) return FALSE;
    if (!relative || !*relative) goto fail;
    n = (DWORD)lstrlenW(out);
    extra = (DWORD)lstrlenW(relative);
    if (out[n - 1] != L'\\') ++n;
    if (n >= cap || extra >= cap - n || relative[0] == L'\\') goto fail;
    out[n - 1] = L'\\';
    lstrcpyW(out + n, relative);
    for (i = 3; out[i]; ++i) {
        if (out[i] == L':' || out[i] == L'/') goto fail;
        if (out[i] == L'.' && out[i - 1] == L'\\' &&
            (!out[i+1] || out[i+1] == L'\\' || (out[i+1] == L'.' && (!out[i+2] || out[i+2] == L'\\')))) goto fail;
    }
    for (i = 3; ; ++i) {
        WCHAR saved = out[i];
        if (saved && saved != L'\\') continue;
        out[i] = 0;
        attr = GetFileAttributesW(out);
        if (attr == INVALID_FILE_ATTRIBUTES) {
            DWORD code = GetLastError();
            if (!cx_ordinary_missing(code)) { failure = code; goto fail; }
            if (!create || (!saved && !directory)) {
                out[i] = saved;
                return TRUE;
            }
            if (!CreateDirectoryW(out, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) {
                failure = GetLastError();
                goto fail;
            }
            attr = GetFileAttributesW(out);
        }
        out[i] = saved;
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT) ||
            (!!(attr & FILE_ATTRIBUTE_DIRECTORY) != !!(saved || directory))) goto fail;
        if (!saved) return TRUE;
    }
fail:
    out[0] = 0;
    SetLastError(failure);
    return FALSE;
}

#endif
