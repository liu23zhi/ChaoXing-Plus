/* Read the same sealed snapshots as src/ordinary-question-cache.js. The
   reader has no writer, browser callback or network operation. */
#include <bcrypt.h>

#define QC_VIEW_MAX_ROWS 200
#define QC_VIEW_MAX_BYTES (560UL * 1024)

typedef struct QC_VIEW_DATA {
    int count;
    WCHAR *text;
    DWORD units;
    const WCHAR *row[QC_VIEW_MAX_ROWS];
    const WCHAR *title[QC_VIEW_MAX_ROWS];
} QC_VIEW_DATA;

static void qc_view_free(void *p, SIZE_T bytes) {
    if (p) {
        SecureZeroMemory(p, bytes);
        HeapFree(GetProcessHeap(), 0, p);
    }
}

static void qc_view_clear(QC_VIEW_DATA *data) {
    qc_view_free(data->text, data->units * sizeof(WCHAR));
    SecureZeroMemory(data, sizeof(*data));
}

static DWORD qc_view_decode(const CX_QUESTION_CACHE *packet, BYTE *out) {
    DWORD i, bits = 0, count = 0, value = 0;
    if (!cx_qc_valid(packet)) return 0;
    for (i = 0; i < packet->length; ++i) {
        char c = packet->payload[i];
        DWORD digit = c >= 'A' && c <= 'Z'   ? c - 'A'
                      : c >= 'a' && c <= 'z' ? c - 'a' + 26
                      : c >= '0' && c <= '9' ? c - '0' + 52
                      : c == '-'             ? 62
                                             : 63;
        value = (value << 6) | digit;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[count++] = (BYTE)(value >> bits);
            value &= (1UL << bits) - 1;
        }
    }
    return value ? 0 : count;
}

/* JSON.stringify(["question-cache-key/v1", canonical service, personal token]).
   Service and token already passed the ordinary host's input validation. */
static BOOL qc_view_key(const HA_NATIVE_OWNER *owner, BYTE key[32]) {
    static const char prefix[] = "[\"question-cache-key/v1\",\"";
    const DWORD cap = 6 * (CX_HOME_ADAPTER_URL_CAP + CX_HOME_API_KEY_CAP) + 64;
    char *material = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, cap);
    char digest[65] = {0};
    DWORD i, n = sizeof(prefix) - 1;
    BOOL ok = FALSE;
    if (!material) return FALSE;
    CopyMemory(material, prefix, n);
    if (!home_json_append_utf8(material, cap, &n, owner->base) || n + 4 >= cap) goto done;
    CopyMemory(material + n, "\",\"", 3);
    n += 3;
    if (!home_json_append_utf8(material, cap, &n, owner->key) || n + 2 >= cap) goto done;
    CopyMemory(material + n, "\"]", 2);
    n += 2;
    if (!cx_adapter_agreement_sha256((const BYTE *)material, n, digest)) goto done;
    for (i = 0; i < 64; ++i) {
        char c = digest[i];
        BYTE digit = (BYTE)(c >= 'a' ? c - 'a' + 10 : c - '0');
        if (!(i & 1))
            key[i / 2] = (BYTE)(digit << 4);
        else
            key[i / 2] |= digit;
    }
    ok = TRUE;
done:
    SecureZeroMemory(digest, sizeof(digest));
    qc_view_free(material, cap);
    return ok;
}

typedef NTSTATUS(WINAPI *QC_ALG_OPEN)(BCRYPT_ALG_HANDLE *, LPCWSTR, LPCWSTR, ULONG);
typedef NTSTATUS(WINAPI *QC_ALG_SET)(BCRYPT_HANDLE, LPCWSTR, PUCHAR, ULONG, ULONG);
typedef NTSTATUS(WINAPI *QC_ALG_GET)(BCRYPT_HANDLE, LPCWSTR, PUCHAR, ULONG, ULONG *, ULONG);
typedef NTSTATUS(WINAPI *QC_KEY_MAKE)(BCRYPT_ALG_HANDLE, BCRYPT_KEY_HANDLE *, PUCHAR, ULONG, PUCHAR, ULONG, ULONG);
typedef NTSTATUS(WINAPI *QC_DECRYPT)(BCRYPT_KEY_HANDLE, PUCHAR, ULONG, VOID *, PUCHAR, ULONG, PUCHAR, ULONG, ULONG *,
                                     ULONG);
typedef NTSTATUS(WINAPI *QC_KEY_DROP)(BCRYPT_KEY_HANDLE);
typedef NTSTATUS(WINAPI *QC_ALG_DROP)(BCRYPT_ALG_HANDLE, ULONG);

static BOOL qc_view_decrypt(const HA_NATIVE_OWNER *owner, BYTE *wire, DWORD n, BYTE *plain) {
    static const char aad[] = "ordinary-question-cache/v1";
    WCHAR system[MAX_PATH];
    DWORD length;
    HMODULE library;
    BCRYPT_ALG_HANDLE algorithm = NULL;
    BCRYPT_KEY_HANDLE handle = NULL;
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO auth;
    BYTE key[32] = {0}, *object = NULL;
    ULONG objectBytes = 0, got = 0;
    BOOL ok = FALSE;
    QC_ALG_OPEN open;
    QC_ALG_SET set;
    QC_ALG_GET get;
    QC_KEY_MAKE make;
    QC_DECRYPT decrypt;
    QC_KEY_DROP drop;
    QC_ALG_DROP close;
    if (n <= 28 || n - 28 > QC_VIEW_MAX_BYTES) return FALSE;
    length = GetSystemDirectoryW(system, ARRAYSIZE(system));
    if (!length || length >= ARRAYSIZE(system) - 12) return FALSE;
    lstrcatW(system, L"\\bcrypt.dll");
    library = LoadLibraryW(system);
    if (!library) return FALSE;
    open = (QC_ALG_OPEN)GetProcAddress(library, "BCryptOpenAlgorithmProvider");
    set = (QC_ALG_SET)GetProcAddress(library, "BCryptSetProperty");
    get = (QC_ALG_GET)GetProcAddress(library, "BCryptGetProperty");
    make = (QC_KEY_MAKE)GetProcAddress(library, "BCryptGenerateSymmetricKey");
    decrypt = (QC_DECRYPT)GetProcAddress(library, "BCryptDecrypt");
    drop = (QC_KEY_DROP)GetProcAddress(library, "BCryptDestroyKey");
    close = (QC_ALG_DROP)GetProcAddress(library, "BCryptCloseAlgorithmProvider");
    if (!open || !set || !get || !make || !decrypt || !drop || !close || !qc_view_key(owner, key) ||
        open(&algorithm, BCRYPT_AES_ALGORITHM, NULL, 0) < 0 ||
        set(algorithm, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_GCM, sizeof(BCRYPT_CHAIN_MODE_GCM), 0) < 0 ||
        get(algorithm, BCRYPT_OBJECT_LENGTH, (PUCHAR)&objectBytes, sizeof(objectBytes), &got, 0) < 0 ||
        got != sizeof(objectBytes) || !objectBytes || objectBytes > 65536)
        goto done;
    object = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, objectBytes);
    if (!object || make(algorithm, &handle, object, objectBytes, key, sizeof(key), 0) < 0) goto done;
    BCRYPT_INIT_AUTH_MODE_INFO(auth);
    auth.pbNonce = wire;
    auth.cbNonce = 12;
    auth.pbTag = wire + n - 16;
    auth.cbTag = 16;
    auth.pbAuthData = (PUCHAR)aad;
    auth.cbAuthData = sizeof(aad) - 1;
    ok = decrypt(handle, wire + 12, n - 28, &auth, NULL, 0, plain, n - 28, &got, 0) >= 0 && got == n - 28;
done:
    if (handle) drop(handle);
    if (algorithm) close(algorithm, 0);
    SecureZeroMemory(key, sizeof(key));
    qc_view_free(object, objectBytes);
    FreeLibrary(library);
    return ok;
}

static BOOL qc_view_append(QC_VIEW_DATA *data, DWORD *at, const WCHAR *label, const WCHAR *text) {
    DWORD n = (DWORD)lstrlenW(label), i;
    if (*at + n >= data->units) return FALSE;
    CopyMemory(data->text + *at, label, n * sizeof(WCHAR));
    *at += n;
    for (i = 0; text[i]; ++i) {
        if (*at + 2 >= data->units) return FALSE;
        if (text[i] == L'\n' && (!i || text[i - 1] != L'\r')) data->text[(*at)++] = L'\r';
        data->text[(*at)++] = text[i];
    }
    return TRUE;
}

static BOOL qc_view_rows(const char *plain, DWORD length, QC_VIEW_DATA *data) {
    DWORD capacity = length / 2 + 4, at = 0;
    JT *tokens = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, capacity * sizeof(JT));
    WCHAR *value = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (length + 1) * sizeof(WCHAR));
    BOOL ok = FALSE;
    int rows, generation, item;
    if (!tokens || !value || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, plain, (int)length, NULL, 0) ||
        jparse(plain, (int)length, tokens, (int)capacity) < 1 || tokens[0].type != '{' || tokens[0].count != 4)
        goto done;
    rows = jkey(plain, tokens, 0, "rows");
    generation = jkey(plain, tokens, 0, "generation");
    if (rows < 0 || tokens[rows].type != '[' || tokens[rows].count > QC_VIEW_MAX_ROWS ||
        !jwstr(plain, tokens, generation, value, (int)length + 1) || (lstrcmpW(value, L"initial") && !ha_device(value)))
        goto done;
    data->units = 2 * length + QC_VIEW_MAX_ROWS * 96 + 1;
    data->text = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, data->units * sizeof(WCHAR));
    if (!data->text) goto done;
    for (item = rows + 1; item < tokens[rows].next; item = tokens[item].next) {
        int mode = jkey(plain, tokens, item, "mode");
        int options = jkey(plain, tokens, jkey(plain, tokens, item, "identity"), "options");
        int source = jkey(plain, tokens, item, "from");
        if (tokens[item].type != '{' || data->count >= QC_VIEW_MAX_ROWS || at + 40 >= data->units ||
            (mode >= 0 &&
             (tokens[mode].type != 's' || (!jeq(plain, tokens, mode, "normal") && !jeq(plain, tokens, mode, "deep")))))
            goto done;
        data->row[data->count] = data->text + at;
        at += (DWORD)wsprintfW(data->text + at, L"第 %d 题%s\r\n", data->count + 1,
                               mode >= 0 && jeq(plain, tokens, mode, "deep") ? L"  ·  深度思考" : L"");
        data->title[data->count] = data->text + at;
        if (!jwstr(plain, tokens, jkey(plain, tokens, item, "title"), value, (int)length + 1) || !value[0] ||
            !qc_view_append(data, &at, L"", value))
            goto done;
        if (options >= 0) {
            int index;
            if (tokens[options].type != '[') goto done;
            for (index = options + 1; index < tokens[options].next; index = tokens[index].next) {
                if (!jwstr(plain, tokens, index, value, (int)length + 1) ||
                    !qc_view_append(data, &at, L"\r\n· ", value))
                    goto done;
            }
        }
        if (!jwstr(plain, tokens, jkey(plain, tokens, item, "answer"), value, (int)length + 1) || !value[0] ||
            !qc_view_append(data, &at, L"\r\n\r\n答案\r\n", value))
            goto done;
        if (source >= 0 && (!jwstr(plain, tokens, source, value, (int)length + 1) ||
                            (value[0] && !qc_view_append(data, &at, L"\r\n\r\n来源\r\n", value))))
            goto done;
        data->text[at++] = 0;
        ++data->count;
    }
    ok = TRUE;
done:
    qc_view_free(tokens, capacity * sizeof(JT));
    qc_view_free(value, (length + 1) * sizeof(WCHAR));
    if (!ok) qc_view_clear(data);
    return ok;
}

static BOOL qc_view_unpack(const HA_NATIVE_OWNER *owner, const CX_QUESTION_CACHE *packet, QC_VIEW_DATA *data) {
    BYTE *wire = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_QC_MAX);
    BYTE *plain = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, QC_VIEW_MAX_BYTES);
    DWORD bytes;
    BOOL ok = FALSE;
    if (wire && plain && data && !data->text && !data->count) {
        bytes = qc_view_decode(packet, wire);
        ok = qc_view_decrypt(owner, wire, bytes, plain) && qc_view_rows((const char *)plain, bytes - 28, data);
    }
    qc_view_free(plain, QC_VIEW_MAX_BYTES);
    qc_view_free(wire, CX_QC_MAX);
    return ok;
}
