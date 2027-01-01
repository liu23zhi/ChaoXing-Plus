#ifndef CX_NATIVE_ADAPTER_ACCOUNT_H
#define CX_NATIVE_ADAPTER_ACCOUNT_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#define CX_ADAPTER_TOKEN_CAP 4096

/* LAN HTTP requires a user decision for the exact origin, held only in memory. */
void cx_adapter_approve_lan(const WCHAR *base);
BOOL cx_adapter_private_http(const WCHAR *base);
BOOL cx_adapter_script_http_allowed(const WCHAR *base);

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

/* Paths are relative API paths such as L"/api/user/device-quota".
   baseUrl is the site root (an optional /adapter-service suffix is accepted).
   Pass a complete authorization header value or NULL for public requests.
   No cookies, implicit Windows authentication, redirects, logging or disk I/O.
   TRUE means HTTP transport completed, including non-2xx status responses.
   The caller owns reply and must call cx_adapter_reply_free, including errors. */
BOOL cx_adapter_request(const WCHAR *baseUrl, const WCHAR *method,
    const WCHAR *path, const WCHAR *authorization, const char *json,
    DWORD timeoutMs, DWORD bodyLimit, CX_ADAPTER_REPLY *reply,
    WCHAR *error, DWORD errorCap);
void cx_adapter_reply_free(CX_ADAPTER_REPLY *reply);
/* Strict HTTPS canonicalizer shared with the exam and diagnostic paths. */
BOOL cx_adapter_agreement_base(const WCHAR *input, WCHAR *out, DWORD cap);
/* Same input rule for the native editors, startup and HTTP transport. */
BOOL cx_ordinary_personal_token(const WCHAR *token);
/* Ordinary quota and health also accept a personal token on literal 127.0.0.1. */
BOOL cx_adapter_client_decision(const WCHAR *base, const WCHAR *authorization, const WCHAR *proof,
    const WCHAR *device, CX_ADAPTER_REPLY *reply, HANDLE stop);
BOOL cx_adapter_practice_question(const WCHAR *base, const WCHAR *token, const WCHAR *device,
    const char *question, CX_ADAPTER_REPLY *reply);
BOOL cx_adapter_ordinary_device_probe(const WCHAR *base, const WCHAR *authorization, const WCHAR *device,
    BOOL quota, CX_ADAPTER_REPLY *reply);
/* Only this ordinary agreement API accepts NULL authorization. Enrollment
   uses no credentials. Status, pinned notice and decisions require a valid
   installation proof. These operations also support literal HTTP 127.0.0.1
   with an optional port, without following redirects or sending cookies. */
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
/* A verified script grant may report one fixed readiness signal after the
   service confirms the script's exact notice and policy. Requires a live
   caller-owned grant. No installation proof, device data or local queue. */
BOOL cx_adapter_report_script_ready(const CX_OWNED_RUN_GRANT *grant,
    BOOL (*current)(void *, const CX_OWNED_RUN_GRANT *), void *context);
/* A live leased script may upload the complete redacted host audit log once
   after the run. The server derives owner/device/launch from the grant. */
BOOL cx_adapter_report_script_run_log(const CX_OWNED_RUN_GRANT *grant,
    BOOL (*current)(void *, const CX_OWNED_RUN_GRANT *), void *context,
    const char *text, DWORD length, BOOL truncated);
/* Streaming variant: sends the cumulative snapshot with an explicit
   in_progress flag. The server may replace its own unfinished row only by an
   appended prefix; final=false seals that same launch row. */
BOOL cx_adapter_report_script_run_log_snapshot(const CX_OWNED_RUN_GRANT *grant,
    BOOL (*current)(void *, const CX_OWNED_RUN_GRANT *), void *context,
    const char *text, DWORD length, BOOL truncated, BOOL inProgress);
/* Only TRUE after the server confirms the active leased exam script signed the
   exact current v1.0 notice disclosing sanitized error types and own-script
   stack frames (CX_EXAM_STACK_HASH / CX_EXAM_AUX_DEVICE_HASH), or when
   administrator debugMode is active. */
BOOL cx_adapter_script_stack_diagnostics_allowed(void);
/* Only TRUE after the server confirms the active leased exam script signed the
   exact current v1.0 notice disclosing CH552 aux_device_sn reporting
   (CX_EXAM_AUX_DEVICE_HASH), or when administrator debugMode is active. */
BOOL cx_adapter_script_aux_device_diagnostics_allowed(void);
void cx_adapter_set_script_aux_device_sn(const char *sn);
void cx_adapter_reset_script_stack_diagnostics(void);
void cx_adapter_set_script_debug_mode(BOOL enabled);
BOOL cx_adapter_script_debug_mode(void);
/* A native-owned multi-browser session uploads its complete redacted host
   audit log (legacy one-shot or segmented delta chunks). The token +
   installation proof stay the same receipt-v1 authority; identifiers come
   from the verified session. */
#define CX_NATIVE_RUN_LOG_CHUNK_BYTES (32UL * 1024UL)
typedef enum CX_RUN_LOG_SEGMENT_STATUS {
    CX_RUN_LOG_SEG_RETRY = 0,
    CX_RUN_LOG_SEG_OK = 1,
    CX_RUN_LOG_SEG_MISMATCH = 2,
    CX_RUN_LOG_SEG_REJECTED = 3
} CX_RUN_LOG_SEGMENT_STATUS;
CX_RUN_LOG_SEGMENT_STATUS cx_adapter_report_native_browser_run_log_segment(
    const WCHAR *base, const WCHAR *token, const WCHAR *proof,
    const char *version, const char *device, const char *browser,
    const char *launch, const char *startedAt,
    DWORD offset, DWORD chunkIndex, BOOL inProgress,
    const char *text, DWORD length, BOOL truncated, DWORD *outExpectedOffset);
BOOL cx_adapter_report_native_browser_run_log(const WCHAR *base, const WCHAR *token,
    const WCHAR *proof, const char *version, const char *device, const char *browser,
    const char *launch, const char *startedAt, const char *text, DWORD length, BOOL truncated);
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

/* Downloads the same-origin package advertised by /extensions/{source}/latest.
   Validates advertised size and SHA-256 before handing data to the CRX loader.
   This public request never includes credentials. */
BOOL cx_adapter_extension_fetch(const WCHAR *baseUrl, const WCHAR *source,
    BYTE **data, DWORD *size, WCHAR *version, DWORD versionCap,
    WCHAR *error, DWORD errorCap);

typedef BOOL (*CX_EXTENSION_VERIFIER)(const BYTE *package, DWORD size,
    const WCHAR *expectedID, WCHAR *error, DWORD cap);
typedef struct CX_EXTENSION_TEST {
    WCHAR id[33];
    WCHAR sha256[65];
} CX_EXTENSION_TEST;

/* A test package is obtained afresh only from an eligible private origin.
   The cache contains only packages checked by the store verifier. */
BOOL cx_adapter_extension_fetch_cached(const WCHAR *baseUrl, const WCHAR *source,
    const WCHAR *cacheDir, BOOL noDiskWrite, BOOL forceRefresh,
    const WCHAR *expectedID, CX_EXTENSION_VERIFIER verify, CX_EXTENSION_TEST *test,
    BYTE **data, DWORD *size, WCHAR *version, DWORD versionCap,
    WCHAR *error, DWORD errorCap);

#endif
