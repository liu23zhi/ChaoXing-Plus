#ifndef CX_NATIVE_ADAPTER_ACCOUNT_H
#define CX_NATIVE_ADAPTER_ACCOUNT_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#define CX_ADAPTER_TOKEN_CAP 4096
#define CX_ADAPTER_CAPTCHA_IMAGE_CAP 32768

// API 路径前缀（2026-11-14 后端改名 /adapter-service → /api）。
//
// 用户填的 base URL 可能带也可能不带前缀，两种历史形态都要能正确拼接：
//   https://host                 -> https://host/api/...
//   https://host/adapter-service -> https://host/api/...
// 所以「剥前缀」的匹配必须同时认新旧两个后缀，否则老用户存下来的
// base URL 会变成 https://host/adapter-service/api/...（双前缀，必 404）。
#define CX_ADAPTER_API_PREFIX_NEW L"/api"
#define CX_ADAPTER_API_PREFIX_LEGACY L"/adapter-service"

#include "owned-script-authority.h"
typedef struct CX_ADAPTER_REPLY {
    DWORD status;
    char *body;
    DWORD length;
} CX_ADAPTER_REPLY;

typedef struct CX_ADAPTER_CAPTCHA {
    WCHAR challengeId[128];
    char imageData[CX_ADAPTER_CAPTCHA_IMAGE_CAP];
    WCHAR expiresAt[64];
} CX_ADAPTER_CAPTCHA;

typedef struct CX_ADAPTER_AUTH_SETTINGS {
    WCHAR captchaProvider[32];
    WCHAR captchaApiBaseUrl[CX_ADAPTER_TOKEN_CAP];
    WCHAR captchaType[64];
} CX_ADAPTER_AUTH_SETTINGS;

typedef struct CX_ADAPTER_ACCOUNT {
    WCHAR jwt[CX_ADAPTER_TOKEN_CAP];
    WCHAR apiKey[CX_ADAPTER_TOKEN_CAP];
    WCHAR username[256];
    int accessTokenId;
} CX_ADAPTER_ACCOUNT;

/* Paths are relative API paths such as L"/public/captcha/challenge".
   baseUrl is the site root (an optional /adapter-service suffix is accepted).
   Authorization is the complete header value: raw JWT or L"Bearer <key>".
   No cookies, implicit Windows authentication, redirects, logging or disk I/O.
   TRUE means HTTP transport completed, including non-2xx status responses.
   The caller owns reply and must call cx_adapter_reply_free, including errors. */
BOOL cx_adapter_request(const WCHAR *baseUrl, const WCHAR *method,
    const WCHAR *path, const WCHAR *authorization, const char *json,
    DWORD timeoutMs, DWORD bodyLimit, CX_ADAPTER_REPLY *reply,
    WCHAR *error, DWORD errorCap);
void cx_adapter_reply_free(CX_ADAPTER_REPLY *reply);
/* Native ordinary agreement: fixed HTTPS transport, no redirects or proof logging. */
BOOL cx_adapter_agreement_base(const WCHAR *input, WCHAR *out, DWORD cap);
BOOL cx_adapter_ordinary_device_probe(const WCHAR *base, const WCHAR *authorization, const WCHAR *device,
    BOOL quota, CX_ADAPTER_REPLY *reply);
BOOL cx_adapter_agreement_request(const WCHAR *base, const WCHAR *method, const WCHAR *path,
    const WCHAR *authorization, const WCHAR *proof, const char *json, DWORD limit, CX_ADAPTER_REPLY *reply);
/* Only the ordinary diagnostic worker supplies stop (a manual-reset event
   owned by its caller through the return). A cancelled or ambiguous request
   returns FALSE with an empty reply; the caller must not assume no POST
   reached the server. NULL retains the matching synchronous transport. */
BOOL cx_adapter_diagnostic_device_probe(const WCHAR *base, const WCHAR *authorization, const WCHAR *device,
    BOOL quota, CX_ADAPTER_REPLY *reply, HANDLE stop);
BOOL cx_adapter_diagnostic_agreement_request(const WCHAR *base, const WCHAR *method, const WCHAR *path,
    const WCHAR *authorization, const WCHAR *proof, const char *json, DWORD limit, CX_ADAPTER_REPLY *reply, HANDLE stop);
BOOL cx_adapter_agreement_sha256(const BYTE *data, DWORD length, char out[65]);

typedef enum CX_EXAM_AGREEMENT_ROUTE {
    CX_EXAM_AGREEMENT_ENROLL, CX_EXAM_AGREEMENT_STATUS,
    CX_EXAM_AGREEMENT_NOTICE, CX_EXAM_AGREEMENT_DECISION
} CX_EXAM_AGREEMENT_ROUTE;

/* Fixed transport for the standalone first-party diagnostic-consent surface.
   trustedOrigin must come independently from that surface's first-party pin,
   never from a script URL, startup arguments, the lease itself, or a response.
   All actions require the same unexpired lease on that exact canonical HTTPS
   origin; enrollment sends no credentials. examProof must be separately
   enrolled for the exam surface; never load an ordinary agreement proof.
   version is required only for NOTICE; decisionJSON only for DECISION.
   No automatic retry, consent, collection, launcher access or lease change.
   The caller owns the reply; securely clear any enrollment response before
   cx_adapter_reply_free(). TRUE means the request completed, not consent. */
BOOL cx_adapter_exam_agreement_request(const WCHAR *trustedOrigin, const CX_OWNED_RUN_GRANT *grant,
    CX_EXAM_AGREEMENT_ROUTE route, const WCHAR *examProof, const char *version,
    const char *decisionJSON, CX_ADAPTER_REPLY *reply);

/* One fixed, first-party launcher event. The caller must have an explicit
   exam installation receipt for the configured HTTPS platform, separately
   scoped in memory to this live lease. Do not source proof from ordinary
   agreement state, settings or the script command. IDs and time are immutable
   across attempts; no URLs, text, or credentials can enter the event body. */
typedef struct CX_OWNED_EXAM_READY {
    const WCHAR *platform, *proof, *consentedIdentity, *device, *launch, *batch, *event;
    FILETIME observed;
} CX_OWNED_EXAM_READY;
BOOL cx_adapter_report_owned_exam_ready(const CX_OWNED_RUN_GRANT *grant, const CX_OWNED_EXAM_READY *ready);
BOOL cx_adapter_request_identity(const WCHAR *baseUrl, const WCHAR *method,
    const WCHAR *path, const WCHAR *authorization, const WCHAR *identity, const char *json,
    DWORD timeoutMs, DWORD bodyLimit, CX_ADAPTER_REPLY *reply, WCHAR *error, DWORD errorCap);
BOOL cx_adapter_same_origin_path(const WCHAR *baseUrl, const WCHAR *url, WCHAR *path, DWORD cap);
/* Read-only HEAD to an exact script URL or generated compact command. No
   credentials, redirect, script body, launch, or grant state is carried. */
BOOL cx_adapter_script_address_check(const WCHAR *address, WCHAR *error, DWORD errorCap);
/* Parse a compact command without executing it; HTTP is local-loopback only. */
BOOL cx_adapter_script_address_parts(const WCHAR *address, WCHAR *url, DWORD urlCap,
    WCHAR *origin, DWORD originCap, WCHAR *error, DWORD errorCap);
void cx_adapter_account_clear(CX_ADAPTER_ACCOUNT *account);

/* Public auth settings select the only captcha flow the native UI may use.
   Missing or unrecognized providers must not be treated as local. */
BOOL cx_adapter_auth_settings(const WCHAR *baseUrl, CX_ADAPTER_AUTH_SETTINGS *settings,
    WCHAR *error, DWORD errorCap);
/* Local image challenge; callers must first confirm captchaProvider == local. */
BOOL cx_adapter_captcha_begin(const WCHAR *baseUrl, CX_ADAPTER_CAPTCHA *captcha,
    WCHAR *error, DWORD errorCap);
/* The returned bitmap belongs to the caller (DeleteObject). No disk files. */
HBITMAP cx_adapter_captcha_bitmap(const CX_ADAPTER_CAPTCHA *captcha,
    WCHAR *error, DWORD errorCap);
BOOL cx_adapter_captcha_verify(const WCHAR *baseUrl, const WCHAR *challengeId,
    const WCHAR *answer, WCHAR *captchaToken, DWORD tokenCap,
    WCHAR *error, DWORD errorCap);
BOOL cx_adapter_account_login(const WCHAR *baseUrl, const WCHAR *username,
    const WCHAR *password, const WCHAR *captchaToken,
    CX_ADAPTER_ACCOUNT *account, WCHAR *error, DWORD errorCap);

/* Reuses the newest enabled, readable token from the existing account API.
   When there is no token, createIfMissing explicitly permits creating one.
   POST is never retried; a network failure may leave a token server-side. */
BOOL cx_adapter_account_token(const WCHAR *baseUrl, BOOL createIfMissing,
    CX_ADAPTER_ACCOUNT *account, WCHAR *error, DWORD errorCap);
BOOL cx_adapter_key_check(const WCHAR *baseUrl, const WCHAR *apiKey,
    WCHAR *error, DWORD errorCap);

/* Downloads the same-origin package advertised by /extensions/{source}/latest.
   Validates advertised size and SHA-256 before handing data to the CRX loader.
   This public request never includes the account JWT or API key. */
BOOL cx_adapter_extension_fetch(const WCHAR *baseUrl, const WCHAR *source,
    BYTE **data, DWORD *size, WCHAR *version, DWORD versionCap,
    WCHAR *error, DWORD errorCap);

/*
   Fetches a verified extension package and optionally reuses a local cache.
   cacheDir is a host-owned directory; no files are read or written when
   noDiskWrite is TRUE. forceRefresh bypasses a valid cache and replaces it
   with the newly verified online package. Cache failures are treated as
   misses/write diagnostics: a verified online package is still returned.
   The consumer must still verify the CRX signature and expected extension ID,
   including cache hits; on failure it may retry once with forceRefresh.
*/
BOOL cx_adapter_extension_fetch_cached(const WCHAR *baseUrl, const WCHAR *source,
    const WCHAR *cacheDir, BOOL noDiskWrite, BOOL forceRefresh,
    BYTE **data, DWORD *size, WCHAR *version, DWORD versionCap,
    WCHAR *error, DWORD errorCap);

#endif
