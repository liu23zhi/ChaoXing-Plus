#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <limits.h>
#include "home.h"
#include "browser-session.h"
#include "browser-extension.h"
#include "adapter-account.h"
#include "account-window.h"
#include "ordinary-source.h"
#include "ordinary-source-store.h"
#include "config-store.h"
#include "device-quota.h"
#include "json.h"
#include "resource.h"
#include "script-lease.h"
#include "diagnostic-notice.h"
#include "ordinary-channel.h"
#include "ordinary-receipts.inc"

#define HOME_CLASS L"CXPlusNativeHome"
#define SETTINGS_CLASS L"CXPlusNativeHomeSettings"
#define HOME_DEVICE_PROMPT_CLASS L"CXPlusNativeHomeDevicePrompt"
#define HOME_MAX_SESSIONS 8
#define HOME_TIMER 1401

#define HOME_EDGE 1402
#define HOME_CHROME 1403
#define HOME_SEPARATE 1404
#define HOME_CLOSE_SESSION 1405
#define HOME_SETTINGS 1406
#define HOME_EXAM 1407
#define HOME_EXIT 1408
#define HOME_SESSION_LIST 1410
#define HOME_STATUS 1411
#define HOME_ACCOUNT 1412
#define HOME_UPDATE 1413
#define HOME_DEVICE 1414
#define HOME_SCRIPT_URL 1415
#define HOME_SCRIPT_CHECK 1416
#define HOME_EXAM_START 1417
#define HOME_EXAM_BACK 1418
#define HOME_EXAM_STATUS 1419
#define HOME_ORDINARY_ADMIT 1420
#define HOME_TITLE 1422
#define HOME_SESSION_HEADING 1423
#define HOME_NATIVE_WITHDRAW 1424
#define HOME_D04_INSPECT 1425
#define HOME_AGREEMENT_REVIEW 1428
#define HOME_GUIDE 1429
#define HOME_GUIDE_TOKEN 1430
#define HOME_GUIDE_THINKING 1431
#define HOME_GUIDE_TEXT 1432
#define HOME_GUIDE_REVIEW 1433
#define HOME_GUIDE_NEXT 1434
#define HOME_GUIDE_BACK 1435
#define HOME_GUIDE_SOURCE 1436
#define HOME_GUIDE_CACHE 1437
#define HOME_TITLE_CLICKS 5
#define HOME_TITLE_INTERVAL 3000
#define HOME_SCRIPT_RESOLVE 1426
#define HOME_FIXED_STYLE (WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX)
#define HOME_REFLOW_STYLE (WS_THICKFRAME | WS_VSCROLL | WS_CLIPCHILDREN)
#define HOME_ORDINARY_EXTENSION_ID L"lcmeenlnjihhjcjoakekikoaldigonac"
#define HOME_OPERATION_DONE (WM_APP + 24)
/* 设备线程完成一次配额查询/会话上报后回到 UI 线程的唯一通道：
   所有 state->quota 的读取都发生在 UI 线程，与设备线程之间只经这条消息交接。 */
#define HOME_DEVICE_DONE (WM_APP + 25)
#define HOME_PROMPT_PROCEED 1601
#define HOME_PROMPT_CANCEL 1602
/* 141 §5.4：每分钟心跳一次，服务端 3 分钟未收到即把 session_count 归 0。
   poll 循环本身是 500ms 一次，这里只是复用它做 60 秒分频，不新开 timer。 */
#define HOME_HEARTBEAT_MS 60000

#define SETTINGS_BASE_URL 1502
#define SETTINGS_API_KEY 1503
#define SETTINGS_BROWSER 1504
#define SETTINGS_SAVE 1506
#define SETTINGS_CANCEL 1507
#define SETTINGS_STATUS 1508
#define SETTINGS_PANEL_ENABLED 1510
#define SETTINGS_PANEL_COLLAPSED 1511
#define SETTINGS_PANEL_TOP 1512
#define SETTINGS_PANEL_RIGHT 1513
#define SETTINGS_PANEL_WIDTH 1514
#define SETTINGS_PANEL_THEME 1515
#define SETTINGS_ANSWER_MODE 1516
#define SETTINGS_ANSWER_KEY 1517
#define SETTINGS_ANSWER_THREADS 1518
#define SETTINGS_ANSWER_DIALOG 1519
#define SETTINGS_ANSWER_COUNTDOWN 1520
#define SETTINGS_ANSWER_RETRY 1521
#define SETTINGS_AUTO_SUBMIT 1522
#define SETTINGS_LOG_ENABLED 1523
#define SETTINGS_EXTENSION_ENABLED 1524
#define SETTINGS_ENABLE_ANSWER 1525
#define SETTINGS_AI_FALLBACK 1526
#define SETTINGS_ASYNC_SEARCH 1527
#define SETTINGS_DEEP_THINKING 1528
#define SETTINGS_AI_FAILURE 1529
#define SETTINGS_EXAM_AUTO_SUBMIT 1530
#define SETTINGS_LOCAL_CACHE 1531
#define SETTINGS_BASE_LABEL 1532
#define SETTINGS_KEY_LABEL 1533
#define SETTINGS_BROWSER_LABEL 1534
#define SETTINGS_EXTENSION_HEADING 1535
#define SETTINGS_PANEL_HEADING 1536
#define SETTINGS_TOP_LABEL 1537
#define SETTINGS_RIGHT_LABEL 1538
#define SETTINGS_WIDTH_LABEL 1539
#define SETTINGS_THEME_LABEL 1540
#define SETTINGS_HOST_HEADING 1541
#define SETTINGS_SHORTCUT_LABEL 1542
#define SETTINGS_THREADS_LABEL 1543
#define SETTINGS_COUNTDOWN_LABEL 1544
#define SETTINGS_RETRY_LABEL 1545

typedef struct HOME_VIEW { int offset, height, wheel; } HOME_VIEW;

typedef struct HOME_NATIVE_SCOPE HOME_NATIVE_SCOPE;
typedef struct HOME_SESSION_SLOT {
    CX_BROWSER_SESSION *session;
    HOME_NATIVE_SCOPE *native;
    WCHAR browser[16];
    WCHAR version[64];
    /* 该会话独有的 client_instance（141 §4.3：不持久化、不跨会话复用）。
       注入到 chrome.storage.local 的 common.settings.device-instance。 */
    WCHAR instance[CX_DEVICE_INSTANCE_CAP];
} HOME_SESSION_SLOT;

/* Trusted, never serialized to a profile, CDP or the shared settings bridge. */
typedef struct HA_NATIVE_OWNER {
    WCHAR base[CX_HOME_ADAPTER_URL_CAP];
    WCHAR key[CX_HOME_API_KEY_CAP];
    WCHAR device[CX_DEVICE_ID_CAP];
    WCHAR logicalDevice[37], proof[48];
    char version[49], hash[65], epoch[17];
    int d04Notice; /* -1 unavailable, 0 not reviewed, 1 freshly verified; never cached */
    BOOL deviceOnly; /* The agreement proof is independent of the business token. */
    BOOL d04Bound; /* host-private: never part of the child authorization result */
} HA_NATIVE_OWNER;

typedef struct HOME_NATIVE_READY {
    WCHAR instance[CX_DEVICE_INSTANCE_CAP], version[64];
    FILETIME observed;
    LONG epoch, scope; /* Local generations only; no credential copies. */
    BOOL heartbeatOnly; /* A pre-outbox UNKNOWN is retried in memory only. */
} HOME_NATIVE_READY;

typedef struct HOME_STATE {
    CX_OPTIONS *options;
    CX_HOME_CONFIG *config;
    CX_HOME_EXAM_RUN examRun;
    HWND window;
    HWND list;
    HWND status;
    HFONT font;
    HOME_SESSION_SLOT sessions[HOME_MAX_SESSIONS];
    WCHAR error[512];
    BOOL closing;
    BOOL endLeaseOnClose;
    BOOL exitDeviceCountConfirmed;
    volatile LONG agreementCancelled;
    volatile LONG agreementWithdrawalHold;
    volatile LONG diagnosticEpoch;
    volatile LONG diagnosticScope; /* changes only when the admitted proof scope changes */
    volatile LONG statusGeneration; /* D04 only; cancelling a status must not purge the receipt queue */
    volatile LONG readyGeneration; /* invalidates a bounded local no-event observation */
    HOME_NATIVE_READY diagnosticReady[HOME_MAX_SESSIONS];
    DWORD diagnosticReadyCount;
    struct HA_RECORD *agreementMemory;
    WCHAR agreementMemoryScope[65];
    HANDLE worker;
    DWORD operation;
    WCHAR pendingBrowser[16];
    WCHAR pendingScriptUrl[CX_HOME_ADAPTER_URL_CAP];
    WCHAR resolvedScriptUrl[CX_HOME_ADAPTER_URL_CAP];
    BOOL scriptCheckInvalidated;
    BOOL scriptInspectionShown;
    BOOL examPage;
    BOOL ordinaryLayout;
    BOOL editingSource;
    HWND guide;
    HFONT guideFont, guideHeading;
    DWORD guideStep, guideDpi;
    BOOL guidePreferencesReady;
    DWORD titleClicks, titleClickStart;
    HOME_VIEW view;
    RECT ordinaryBounds;
    BOOL deviceInitialized;
    HWND mainStatus;
    CX_HOME_CONFIG pendingConfig;
    CX_BROWSER_SESSION *pendingSession;
    FILETIME pendingReadyAt;
    DWORD pendingSlot;
    WCHAR extensionVersion[64];
    BOOL operationOK;
    /* ---- 设备槽位（141 §5/§8） ---- */
    WCHAR deviceId[CX_DEVICE_ID_CAP];
    HA_NATIVE_OWNER admittedOwner, pendingOwner;
    /* Never use this keyless receipt for business authorization. */
    HA_NATIVE_OWNER agreementOwner;
    WCHAR volatileAgreementId[CX_DEVICE_ID_CAP];
    BOOL pendingAdmitted;
    WCHAR injectDeviceId[CX_DEVICE_ID_CAP];
    /* 会话注入上下文：只在「启动临时浏览器会话」那一次调用前由 home_work 填好。
       injectDeviceKeys 为 FALSE 时 home_build_settings 不写设备两键 ——
       考试模式与设置对话框的预览/校验路径因此天然不参与设备判定（红线 2）。 */
    BOOL injectDeviceKeys;
    WCHAR injectInstance[CX_DEVICE_INSTANCE_CAP];
    /* Local notices and the independent outcomes of the ordinary device calls. */
    WCHAR deviceNotice[256];
    BOOL deviceQuotaFailed, deviceReportFailed;
    WCHAR deviceText[256];
    WCHAR statusNotice[512];
    CX_DEVICE_QUOTA quota;
    HANDLE deviceWorker;
    DWORD deviceOperation;      /* 位掩码 HOME_DEVICE_FETCH / HOME_DEVICE_REPORT */
    int deviceReportCount;
    struct HOME_DEVICE_JOB *deviceJob;
    BOOL devicePending;         /* TRUE = 有设备操作在飞，UI 线程不再派新的 */
    DWORD heartbeatAt;          /* 上次心跳的 GetTickCount，0 = 还没跑过 */
} HOME_STATE;

typedef enum { HOME_NATIVE_UNKNOWN, HOME_NATIVE_DENIED, HOME_NATIVE_CURRENT } HOME_NATIVE_DECISION;
struct HOME_NATIVE_SCOPE {
    HOME_STATE *home;
    HA_NATIVE_OWNER owner;
    CX_ORDINARY_CHANNEL *channel;
    volatile LONG revoked;
};
static HOME_NATIVE_DECISION home_ordinary_owner_decision(const HA_NATIVE_OWNER *owner, HANDLE stop);
static HOME_NATIVE_DECISION home_ordinary_consent_decision(const HA_NATIVE_OWNER *owner, HANDLE stop);
static BOOL home_ordinary_d04_notice_current(const HA_NATIVE_OWNER *owner, HANDLE stop);
typedef struct HOME_RECEIPT_GUARD {
    HOME_STATE *home;
    HANDLE stop; /* sticky for this job; UI signals it and closes only after join */
    LONG epoch, readyGeneration, statusGeneration, deferredScope;
    BOOL ordinaryStatus;
    BOOL checkDeferredScope;
    DWORD startedAt;
    BOOL observing;
} HOME_RECEIPT_GUARD;
static LONG home_diagnostic_epoch(HOME_STATE *state) {
    return InterlockedCompareExchange(&state->diagnosticEpoch, 0, 0);
}
static LONG home_diagnostic_scope(HOME_STATE *state) {
    return InterlockedCompareExchange(&state->diagnosticScope, 0, 0);
}
static BOOL home_ready_is_current(const HOME_NATIVE_READY *ready, LONG epoch, LONG scope) {
    return ready->instance[0] && ready->epoch == epoch && ready->scope == scope
        && (!ready->heartbeatOnly || cx_or_fresh(cx_or_ticks(&ready->observed)));
}
static DWORD home_ready_compact(HOME_NATIVE_READY *queue, DWORD count, LONG epoch, LONG scope) {
    DWORD i, kept = 0;
    for (i = 0; i < count; ++i) {
        if (!home_ready_is_current(&queue[i], epoch, scope)) continue;
        if (kept != i) queue[kept] = queue[i];
        ++kept;
    }
    if (kept < count) ZeroMemory(queue + kept, (count - kept) * sizeof(*queue));
    return kept;
}
static BOOL home_agreement_withdrawal_held(HOME_STATE *state) {
    return InterlockedCompareExchange(&state->agreementWithdrawalHold, 0, 0) != 0;
}
static BOOL home_diagnostic_current(void *opaque) {
    const HOME_RECEIPT_GUARD *guard = (const HOME_RECEIPT_GUARD *)opaque;
    return !home_agreement_withdrawal_held(guard->home) && guard->epoch == home_diagnostic_epoch(guard->home)
        && (!guard->checkDeferredScope || guard->deferredScope == home_diagnostic_scope(guard->home));
}
static BOOL home_diagnostic_status_current(void *opaque) {
    const HOME_RECEIPT_GUARD *g = (const HOME_RECEIPT_GUARD *)opaque;
    return g->ordinaryStatus && !cx_or_stopped(g->stop) && home_diagnostic_current(opaque)
        && g->statusGeneration == InterlockedCompareExchange(&g->home->statusGeneration, 0, 0);
}
/* Counts transitions even when a ready event cannot be admitted to the queue.
 * The observation is scoped to this host, not other processes or past runs. */
static BOOL home_diagnostic_no_event_current(void *opaque) {
    const HOME_RECEIPT_GUARD *guard = (const HOME_RECEIPT_GUARD *)opaque;
    DWORD age = GetTickCount() - guard->startedAt;
    return guard->observing && age >= 50 && age <= 5000 && home_diagnostic_status_current(opaque)
        && guard->readyGeneration == InterlockedCompareExchange(&guard->home->readyGeneration, 0, 0);
}
static void home_diagnostic_revoke(HOME_STATE *state) {
    InterlockedIncrement(&state->diagnosticEpoch);
    (void)cx_ordinary_receipts_discard(state->options->dataDir);
}

static void home_ordinary_close_channel(HOME_SESSION_SLOT *slot) {
    HOME_NATIVE_SCOPE *scope = slot->native;
    if (!scope) return;
    InterlockedExchange(&scope->revoked, 1);
    cx_ordinary_channel_close(scope->channel);
    SecureZeroMemory(scope, sizeof(*scope));
    HeapFree(GetProcessHeap(), 0, scope);
    slot->native = NULL;
}

typedef struct SETTINGS_STATE {
    HOME_STATE *home;
    HWND window;
    HWND baseUrl;
    HWND apiKey;
    HWND browser;
    HWND status;
    HWND panelEnabled;
    HWND panelCollapsed;
    HWND panelTop;
    HWND panelRight;
    HWND panelWidth;
    HWND panelTheme;
    HWND answerMode;
    HWND answerKey;
    HWND answerThreads;
    HWND answerDialog;
    HWND answerCountdown;
    HWND answerRetry;
    HWND autoSubmit;
    HWND logEnabled;
    HWND extensionEnabled;
    HWND enableAnswer;
    HWND aiFallback;
    HWND asyncSearch;
    HWND deepThinking;
    HWND aiFailure;
    HWND examAutoSubmit;
    HWND localCache;
    HFONT font;
    CX_HOME_CONFIG value;
    WCHAR browserKind[16];
    BOOL persist;
    BOOL accepted;
    HOME_VIEW view;
} SETTINGS_STATE;

static HINSTANCE home_instance;
static HFONT home_default_font;
static DWORD home_dpi = 96;
static const WCHAR home_default_url[] = CX_HOME_DEFAULT_URL;

static void home_copy(WCHAR *out, DWORD cap, const WCHAR *value) {
    if (!out || !cap) return;
    if (!value) value = L"";
    lstrcpynW(out, value, (int)cap);
}

static void home_append(WCHAR *out, DWORD cap, const WCHAR *value) {
    DWORD used;
    if (!out || !cap || !value) return;
    used = (DWORD)lstrlenW(out);
    if (used >= cap - 1) return;
    lstrcpynW(out + used, value, (int)(cap - used));
}

static BOOL home_json_append_char(char *out, DWORD cap, DWORD *at, char c);
static BOOL home_json_append_utf8(char *out, DWORD cap, DWORD *at, const WCHAR *value);
static BOOL home_json_append_pair(char *out, DWORD cap, DWORD *at, const char *key,
    const WCHAR *value, BOOL *first);
static void home_show_exam(HOME_STATE *state);
static void home_show_main(HOME_STATE *state);
static void home_exam(HOME_STATE *state);
static void home_initialize_device(HOME_STATE *state);
static void home_guide_render(HOME_STATE *state, const WCHAR *notice);
static BOOL home_signed_here(HOME_STATE *state);
static const WCHAR home_unsigned[] = L"用户协议未签署，暂时无法使用搜题等联网功能。";
static const HA_NATIVE_OWNER *home_agreement_subject(const HOME_STATE *state) {
    return state->agreementOwner.deviceOnly ? &state->agreementOwner : &state->admittedOwner;
}

static BOOL home_build_script_identity(WCHAR *out, DWORD cap) { return cx_script_identity(out, cap); }

static BOOL home_response_string(const CX_ADAPTER_REPLY *reply, const char *key,
                                 WCHAR *out, DWORD cap) {
    JT *tokens;
    int count, value;
    BOOL ok = FALSE;
    if (!reply || !reply->body || !key || !out || cap < 1) return FALSE;
    out[0] = 0;
    tokens = (JT *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 4096 * sizeof(JT));
    if (!tokens) return FALSE;
    count = jparse(reply->body, (int)reply->length, tokens, 4096);
    value = count > 0 ? jkey(reply->body, tokens, 0, key) : -1;
    if (value >= 0) ok = jwstr(reply->body, tokens, value, out, (int)cap);
    HeapFree(GetProcessHeap(), 0, tokens);
    return ok;
}

static BOOL home_script_escrow_denied(const CX_ADAPTER_REPLY *reply) {
    JT tokens[128];
    int code;
    if (reply->status != 402 || !reply->body) return FALSE;
    if (jparse(reply->body, (int)reply->length, tokens, ARRAYSIZE(tokens)) < 1) return FALSE;
    code = jkey(reply->body, tokens, 0, "code");
    return code >= 0 && tokens[code].type == 's'
        && jeq(reply->body, tokens, code, "SCRIPT_ESCROW_INSUFFICIENT");
}

typedef struct HOME_SCRIPT_ACTIVATION_WORK {
    WCHAR path[CX_OPTIONS_PATH_CAP];
    WCHAR identity[CX_HOME_SCRIPT_IDENTITY_CAP];
    WCHAR sessionToken[CX_HOME_API_KEY_CAP];
    WCHAR message[512];
    WCHAR expiresAt[64];
    WCHAR heartbeatUrl[CX_OPTIONS_PATH_CAP];
} HOME_SCRIPT_ACTIVATION_WORK;

/* A successful first-party script exchange is the only producer.
   It does not sign an agreement or invoke the legacy consent dialog.
   The service must confirm the exact notice on this script before POST. */
static BOOL home_script_receipt_current(void *unused, const CX_OWNED_RUN_GRANT *grant) {
    (void)unused;
    return cx_script_lease_current_grant(grant);
}

static DWORD WINAPI home_script_receipt_work(LPVOID data) {
    CX_OWNED_RUN_GRANT *grant = (CX_OWNED_RUN_GRANT *)data;
    if (home_script_receipt_current(NULL, grant))
        (void)cx_adapter_report_script_ready(grant, home_script_receipt_current, NULL);
    SecureZeroMemory(grant, sizeof(*grant));
    HeapFree(GetProcessHeap(), 0, grant);
    return 0;
}

static void home_report_script_ready(const CX_OWNED_RUN_GRANT *grant) {
    CX_OWNED_RUN_GRANT *copy;
    if (!grant || CompareStringOrdinal(grant->service, 8, L"https://", 8, TRUE) != CSTR_EQUAL
        || !home_script_receipt_current(NULL, grant)) return;
    /* User interface, short-lived issuer credentials and the lease worker
       have independent lifetimes. Never block startup on a diagnostic. */
    copy = HeapAlloc(GetProcessHeap(), 0, sizeof(*copy));
    if (!copy) return;
    CopyMemory(copy, grant, sizeof(*copy));
    if (!QueueUserWorkItem(home_script_receipt_work, copy, WT_EXECUTEDEFAULT)) {
        SecureZeroMemory(copy, sizeof(*copy));
        HeapFree(GetProcessHeap(), 0, copy);
    }
}

static BOOL home_activate_script(CX_HOME_CONFIG *config, const WCHAR *activationToken,
                                 const WCHAR *sessionUrl, BOOL *activationDenied,
                                 WCHAR *error, DWORD errorCap) {
    HOME_SCRIPT_ACTIVATION_WORK *work;
    WCHAR *path, *identity, *sessionToken, *message, *expiresAt, *heartbeatUrl;
    char *json = NULL;
    DWORD jsonLength = 0, used = 0, i;
    BOOL ok = FALSE;
    CX_ADAPTER_REPLY reply = {0};
    if (!config || !activationToken || !activationToken[0] || !sessionUrl || !sessionUrl[0]) return TRUE;
    work = (HOME_SCRIPT_ACTIVATION_WORK *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*work));
    if (!work) {
        home_copy(error, errorCap, L"脚本会话激活内存不足。");
        return FALSE;
    }
    path = work->path;
    identity = work->identity;
    sessionToken = work->sessionToken;
    message = work->message;
    expiresAt = work->expiresAt;
    heartbeatUrl = work->heartbeatUrl;
    if (!cx_adapter_same_origin_path(config->adapterBaseUrl, sessionUrl, path, CX_OPTIONS_PATH_CAP)) {
        home_copy(error, errorCap, L"脚本会话地址无效，无法激活。"); goto done;
    }
    if (!home_build_script_identity(identity, CX_HOME_SCRIPT_IDENTITY_CAP)) {
        home_copy(error, errorCap, L"无法生成安全的脚本身份码，未继续启动。"); goto done;
    }
    json = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 65536);
    if (!json) { home_copy(error, errorCap, L"脚本会话激活内存不足。"); goto done; }
    json[used++] = '{';
    if (!home_json_append_char(json, 65536, &used, '"')) goto done;
    for (i = 0; L"activationToken"[i]; ++i)
        if (!home_json_append_char(json, 65536, &used, (char)L"activationToken"[i])) goto done;
    if (!home_json_append_char(json, 65536, &used, '"') || !home_json_append_char(json, 65536, &used, ':')
        || !home_json_append_char(json, 65536, &used, '"')
        || !home_json_append_utf8(json, 65536, &used, activationToken)
        || !home_json_append_char(json, 65536, &used, '"')) goto done;
    if (!home_json_append_char(json, 65536, &used, ',') || !home_json_append_char(json, 65536, &used, '"')) goto done;
    for (i = 0; L"identity"[i]; ++i)
        if (!home_json_append_char(json, 65536, &used, (char)L"identity"[i])) goto done;
    if (!home_json_append_char(json, 65536, &used, '"') || !home_json_append_char(json, 65536, &used, ':')
        || !home_json_append_char(json, 65536, &used, '"')
        || !home_json_append_utf8(json, 65536, &used, identity)
        || !home_json_append_char(json, 65536, &used, '"')
        || !home_json_append_char(json, 65536, &used, '}')) goto done;
    json[used] = 0; jsonLength = used;
    ok = cx_adapter_request(config->adapterBaseUrl, L"POST", path, NULL, json,
        10000, 65536, &reply, error, errorCap);
    if (!ok || reply.status < 200 || reply.status >= 300) {
        if (ok) {
            if (activationDenied) *activationDenied = TRUE;
            if (!home_response_string(&reply, "message", message, ARRAYSIZE(work->message)) || !message[0]) {
                if (home_script_escrow_denied(&reply)) {
                    home_copy(message, ARRAYSIZE(work->message),
                        L"脚本冻结金不足，未启动。请联系脚本所有者补足冻结金额后重试。");
                } else {
                    wsprintfW(message, L"脚本启动授权被拒绝（HTTP %u）。", (UINT)reply.status);
                }
            }
            home_copy(error, errorCap, message);
        }
        ok = FALSE; goto done;
    }
    if (!home_response_string(&reply, "token", sessionToken, CX_HOME_API_KEY_CAP)
        || !sessionToken[0]) {
        home_copy(error, errorCap, L"脚本会话响应无效，未继续启动。"); ok = FALSE; goto done;
    }
    if (!home_response_string(&reply, "expiresAt", expiresAt, 64)
        || !home_response_string(&reply, "heartbeatUrl", heartbeatUrl, CX_OPTIONS_PATH_CAP)
        || !cx_grant_capture(&config->verifiedExam, config->adapterBaseUrl, sessionToken, identity, expiresAt)
        || !cx_script_lease_start(config->adapterBaseUrl, heartbeatUrl, sessionToken, identity, expiresAt, error, errorCap)) {
        if (error && errorCap && !error[0]) home_copy(error, errorCap, L"脚本未提供有效的短期访问令牌。");
        ok = FALSE; goto done;
    }
    home_copy(config->apiKey, CX_HOME_API_KEY_CAP, sessionToken);
    home_copy(config->scriptIdentity, CX_HOME_SCRIPT_IDENTITY_CAP, identity);
    home_report_script_ready(&config->verifiedExam);
    ok = TRUE;
done:
    cx_adapter_reply_free(&reply);
    if (json) { SecureZeroMemory(json, 65536); HeapFree(GetProcessHeap(), 0, json); }
    SecureZeroMemory(work, sizeof(*work));
    HeapFree(GetProcessHeap(), 0, work);
    (void)jsonLength;
    return ok;
}

static BOOL home_exists(const WCHAR *path) {
    DWORD attr = GetFileAttributesW(path);
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

void cx_home_config_init(CX_HOME_CONFIG *config) {
    if (!config) return;
    ZeroMemory(config, sizeof(*config));
    home_copy(config->adapterBaseUrl, CX_HOME_ADAPTER_URL_CAP, home_default_url);
    home_copy(config->settingsJson, CX_HOME_SETTINGS_CAP, L"{}");
}

void cx_home_config_clear(CX_HOME_CONFIG *config) {
    if (config) SecureZeroMemory(config, sizeof(*config));
}

static BOOL home_config_apply_options(CX_HOME_CONFIG *config, const CX_OPTIONS *options,
    WCHAR *error, DWORD errorCap, BOOL inspectOnly) {
    char *json; JT *tokens; DWORD length; int count, base, key, activation, sessionUrl, notify;
    BOOL ok = FALSE, activationDenied = FALSE, notifyOnDenied = FALSE;
    WCHAR *activationText = NULL, *sessionUrlText = NULL;
    CX_HOME_CONFIG *copy;
    if (!config || !options) return FALSE;
    length = options->sharedSettingsLength;
    if (!length) return TRUE;
    if (length > CX_OPTIONS_JSON_CAP - 3) return FALSE;
    json = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, length + 3);
    tokens = (JT *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 8192 * sizeof(JT));
    copy = (CX_HOME_CONFIG *)HeapAlloc(GetProcessHeap(), 0, sizeof(*copy));
    if (!json || !tokens || !copy) goto done;
    CopyMemory(copy, config, sizeof(*copy));
    json[0] = '{'; CopyMemory(json + 1, options->sharedSettingsJson, length); json[length + 1] = '}';
    count = jparse(json, (int)length + 2, tokens, 8192);
    if (count < 1 || tokens[0].type != '{') goto done;
    base = jkey(json, tokens, 0, "common.settings.tiku-adapter.baseurl");
    key = jkey(json, tokens, 0, "common.settings.tiku-adapter.key");
    if (base >= 0 && !jwstr(json, tokens, base, copy->adapterBaseUrl, CX_HOME_ADAPTER_URL_CAP)) goto done;
    if (key >= 0 && !jwstr(json, tokens, key, copy->apiKey, CX_HOME_API_KEY_CAP)) goto done;
    if (!inspectOnly) {
        activationText = (WCHAR *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
            (SIZE_T)CX_HOME_API_KEY_CAP * sizeof(WCHAR));
        sessionUrlText = (WCHAR *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
            (SIZE_T)CX_OPTIONS_PATH_CAP * sizeof(WCHAR));
        if (!activationText || !sessionUrlText) goto done;
        activation = jkey(json, tokens, 0, "common.settings.tiku-adapter.script-activation-token");
        sessionUrl = jkey(json, tokens, 0, "common.settings.tiku-adapter.script-session-url");
        notify = jkey(json, tokens, 0, "common.settings.tiku-adapter.script-notify-on-denied");
        notifyOnDenied = notify >= 0 && tokens[notify].type == 'p' && jeq(json, tokens, notify, "true");
        activationText[0] = 0; sessionUrlText[0] = 0;
        if ((activation >= 0 && !jwstr(json, tokens, activation, activationText, CX_HOME_API_KEY_CAP))
            || (sessionUrl >= 0 && !jwstr(json, tokens, sessionUrl, sessionUrlText, CX_OPTIONS_PATH_CAP))) goto done;
        if (activationText[0] || sessionUrlText[0]) {
            if (!activationText[0] || !sessionUrlText[0]
                || !home_activate_script(copy, activationText, sessionUrlText, &activationDenied, error, errorCap)) goto done;
        }
    }
    CopyMemory(config, copy, sizeof(*copy)); ok = TRUE;
done:
    if (copy) { SecureZeroMemory(copy, sizeof(*copy)); HeapFree(GetProcessHeap(), 0, copy); }
    if (json) { SecureZeroMemory(json, length + 3); HeapFree(GetProcessHeap(), 0, json); }
    if (tokens) HeapFree(GetProcessHeap(), 0, tokens);
    if (activationText) {
        SecureZeroMemory(activationText, (SIZE_T)CX_HOME_API_KEY_CAP * sizeof(WCHAR));
        HeapFree(GetProcessHeap(), 0, activationText);
    }
    if (sessionUrlText) {
        SecureZeroMemory(sessionUrlText, (SIZE_T)CX_OPTIONS_PATH_CAP * sizeof(WCHAR));
        HeapFree(GetProcessHeap(), 0, sessionUrlText);
    }
    if (!ok && activationDenied && (notifyOnDenied || options->debugMode)) {
        /* Explicit notification and debug mode both override quiet/silent flags.
           Keep the reason for the original PowerShell console in debug mode. */
        MessageBoxW(NULL,
            error && errorCap && error[0] ? error : L"脚本启动授权被拒绝，未继续启动。",
            options->debugMode ? L"超星学习助手 - 启动调试" : L"超星学习助手",
            MB_OK | MB_ICONWARNING);
        config->debugNoticeShown = TRUE;
        if (!options->debugMode && error && errorCap) error[0] = 0;
    } else if (!ok && error && errorCap && !error[0]) {
        home_copy(error, errorCap, L"已有题库服务设置无效，无法初始化首页。");
    }
    return ok;
}

BOOL cx_home_config_apply_options(CX_HOME_CONFIG *config, const CX_OPTIONS *options,
    WCHAR *error, DWORD errorCap) {
    return home_config_apply_options(config, options, error, errorCap, FALSE);
}

BOOL cx_home_config_apply_diagnostic_options(CX_HOME_CONFIG *config, const CX_OPTIONS *options) {
    return home_config_apply_options(config, options, NULL, 0, TRUE);
}

static HICON home_icon(void) {
    return LoadIconW(home_instance, MAKEINTRESOURCEW(CX_RESOURCE_APP_ICON));
}

static void home_set_icon(HWND window) {
    HICON icon = home_icon();
    if (icon) {
        SendMessageW(window, WM_SETICON, ICON_BIG, (LPARAM)icon);
        SendMessageW(window, WM_SETICON, ICON_SMALL, (LPARAM)icon);
    }
}

static HWND home_control(DWORD exStyle, const WCHAR *className, const WCHAR *text,
                         DWORD style, int x, int y, int width, int height,
                         HWND parent, int id) {
    BOOL input = lstrcmpW(className, L"STATIC") != 0;
    HWND control = CreateWindowExW(exStyle, className, text, style | (input ? WS_TABSTOP : 0),
        MulDiv(x, home_dpi, 96), MulDiv(y, home_dpi, 96), MulDiv(width, home_dpi, 96), MulDiv(height, home_dpi, 96),
        parent, (HMENU)(INT_PTR)id, home_instance, NULL);
    if (control && home_default_font) SendMessageW(control, WM_SETFONT, (WPARAM)home_default_font, TRUE);
    return control;
}


/* Ordinary HWNDs keep their original commands, tab order and form state.
   Reflow their existing children in client coordinates, then scroll vertically. */
static int home_px(int value) { return MulDiv(value, home_dpi, 96); }

static void home_fit_work_area(HWND window, HWND anchor) {
    MONITORINFO info;
    RECT frame; int width, height;
    info.cbSize = sizeof(info);
    if (!GetWindowRect(window, &frame) ||
        !GetMonitorInfoW(MonitorFromWindow(anchor ? anchor : window, MONITOR_DEFAULTTONEAREST), &info)) return;
    width = min(frame.right - frame.left, info.rcWork.right - info.rcWork.left);
    height = min(frame.bottom - frame.top, info.rcWork.bottom - info.rcWork.top);
    if (width <= 0 || height <= 0) return;
    SetWindowPos(window, NULL,
        max(info.rcWork.left, min(frame.left, info.rcWork.right - width)),
        max(info.rcWork.top, min(frame.top, info.rcWork.bottom - height)),
        width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

static RECT home_child_rect(HWND window, HWND child) {
    RECT rect = { 0, 0, 0, 0 };
    if (GetWindowRect(child, &rect)) MapWindowPoints(NULL, window, (POINT *)&rect, 2);
    return rect;
}

static void home_scroll_to(HWND window, HOME_VIEW *view, int position) {
    RECT client; SCROLLINFO info; int delta; HWND child;
    if (!view->height || IsIconic(window) || !GetClientRect(window, &client) || !client.bottom) return;
    ZeroMemory(&info, sizeof(info)); info.cbSize = sizeof(info);
    info.fMask = SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL;
    info.nMax = max(0, view->height - 1); info.nPage = (UINT)client.bottom; info.nPos = position;
    position = SetScrollInfo(window, SB_VERT, &info, TRUE);
    delta = view->offset - position; view->offset = position;
    if (!delta) return;
    for (child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        RECT rect = home_child_rect(window, child);
        SetWindowPos(child, NULL, rect.left, rect.top + delta, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

static BOOL home_scroll_message(HWND window, HOME_VIEW *view, UINT message, WPARAM wParam, LPARAM lParam) {
    RECT client; SCROLLINFO info; int position = view->offset;
    if (message == WM_MOUSEWHEEL) {
        int steps; UINT lines = 3;
        view->wheel += GET_WHEEL_DELTA_WPARAM(wParam);
        steps = view->wheel / WHEEL_DELTA; view->wheel %= WHEEL_DELTA;
        SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
        GetClientRect(window, &client);
        position -= steps * (lines == WHEEL_PAGESCROLL ? client.bottom : (int)lines * home_px(18));
    } else if (message == WM_VSCROLL && !lParam) {
        GetClientRect(window, &client);
        switch (LOWORD(wParam)) {
        case SB_TOP: position = 0; break;
        case SB_BOTTOM: position = view->height; break;
        case SB_LINEUP: position -= home_px(24); break;
        case SB_LINEDOWN: position += home_px(24); break;
        case SB_PAGEUP: position -= client.bottom; break;
        case SB_PAGEDOWN: position += client.bottom; break;
        case SB_THUMBPOSITION: case SB_THUMBTRACK:
            ZeroMemory(&info, sizeof(info)); info.cbSize = sizeof(info); info.fMask = SIF_TRACKPOS;
            if (GetScrollInfo(window, SB_VERT, &info)) position = info.nTrackPos;
            break;
        default: return TRUE;
        }
    } else return FALSE;
    home_scroll_to(window, view, position); return TRUE;
}

static void home_reveal_control(HWND window, HOME_VIEW *view, HWND control) {
    RECT client, rect;
    if (!control || GetParent(control) != window || !GetClientRect(window, &client)) return;
    rect = home_child_rect(window, control);
    if (rect.top < 0) home_scroll_to(window, view, view->offset + rect.top - home_px(8));
    else if (rect.bottom > client.bottom) home_scroll_to(window, view, view->offset + rect.bottom - client.bottom + home_px(8));
}

static void home_dispatch(HWND window, HOME_VIEW *view, MSG *message) {
    HWND previous = GetFocus(), focus;
    if (!IsDialogMessageW(window, message)) { TranslateMessage(message); DispatchMessageW(message); }
    focus = GetFocus();
    if (view && focus != previous && (GetWindowLongW(window, GWL_STYLE) & WS_VSCROLL))
        home_reveal_control(window, view, focus);
}

static int home_view_width(HWND window) {
    RECT client = { 0, 0, 0, 0 };
    GetClientRect(window, &client);
    return client.right;
}

static void home_place(HWND window, HOME_VIEW *view, int id, int x, int y, int width, int height) {
    HWND child = GetDlgItem(window, id);
    if (child) SetWindowPos(child, NULL, x, y - view->offset, max(1, width), height, SWP_NOZORDER | SWP_NOACTIVATE);
}

static int home_view_text(HWND window, HOME_VIEW *view, int id, int x, int y, int width, int height) {
    WCHAR text[512]; RECT extent = { 0, 0, 0, 0 };
    HWND control = GetDlgItem(window, id); HDC dc;
    if (control && GetWindowTextW(control, text, ARRAYSIZE(text)) && (dc = GetDC(control))) {
        HFONT font = (HFONT)SendMessageW(control, WM_GETFONT, 0, 0);
        HGDIOBJ old = font ? SelectObject(dc, font) : NULL;
        extent.right = width;
        DrawTextW(dc, text, -1, &extent, DT_CALCRECT | DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX);
        if (old) SelectObject(dc, old);
        ReleaseDC(control, dc);
        height = max(height, extent.bottom + home_px(2));
    }
    home_place(window, view, id, x, y, width, height);
    return y + height;
}

typedef struct HOME_CELL { int control, label, labelWidth, span; BOOL dropDown; } HOME_CELL;
#define HOME_BUTTON(id) { id, 0, 0, 1, FALSE }
#define HOME_EDIT(id, label, width, span) { id, label, width, span, FALSE }
#define HOME_COMBO(id, label, width, span) { id, label, width, span, TRUE }

static int home_view_grid(HWND window, HOME_VIEW *view, int x, int y, int width, int columns, int rowHeight,
    const HOME_CELL *cells, DWORD count) {
    int column = 0, gap = home_px(8);
    int step = max(1, (width + gap) / columns);
    DWORD i;
    for (i = 0; i < count; ++i) {
        const HOME_CELL *cell = &cells[i];
        int span = min(columns, cell->span), left, length, labelWidth;
        if (column + span > columns) { y += rowHeight + gap; column = 0; }
        left = x + step * column; length = column + span == columns ? x + width - left : step * span - gap;
        labelWidth = cell->label ? min(home_px(cell->labelWidth), length / 2) : 0;
        if (cell->label)
            home_place(window, view, cell->label, left, y + home_px(4), labelWidth, rowHeight - home_px(4));
        home_place(window, view, cell->control, left + labelWidth, y, length - labelWidth,
            cell->dropDown ? home_px(112) : rowHeight);
        column += span;
    }
    return y + rowHeight + gap;
}

static void home_layout_main(HOME_STATE *state) {
    static const HOME_CELL actions[] = {
        HOME_BUTTON(HOME_EDGE), HOME_BUTTON(HOME_SEPARATE), HOME_BUTTON(HOME_CLOSE_SESSION), HOME_BUTTON(HOME_SETTINGS),
        HOME_BUTTON(HOME_ACCOUNT), HOME_BUTTON(HOME_UPDATE), HOME_BUTTON(HOME_EXIT), HOME_BUTTON(HOME_EXAM)
    };
    static const HOME_CELL consent[] = {
        HOME_BUTTON(HOME_GUIDE), HOME_BUTTON(HOME_AGREEMENT_REVIEW), HOME_BUTTON(HOME_NATIVE_WITHDRAW)
    };
    HWND window = state->window; HOME_VIEW *view = &state->view;
    int width = home_view_width(window), margin = home_px(12), gap = home_px(8), y = margin, columns, listHeight;
    if (!state->ordinaryLayout || state->examPage || !state->list || !state->status || IsIconic(window) || width <= 2 * margin)
        return;
    width -= 2 * margin;
    columns = max(1, min(4, (width + gap) / home_px(144)));
    y = home_view_text(window, view, HOME_TITLE, margin, y, width, home_px(20)) + gap;
    y = home_view_text(window, view, HOME_STATUS, margin, y, width, home_px(22)) + gap;
    y = home_view_text(window, view, HOME_DEVICE, margin, y, width, home_px(22)) + gap;
    y = home_view_text(window, view, HOME_SESSION_HEADING, margin, y, width, home_px(20)) + gap / 2;
    listHeight = home_px(columns >= 4 ? 192 : 86);
    home_place(window, view, HOME_SESSION_LIST, margin, y, width, listHeight);
    y = home_view_grid(window, view, margin, y + listHeight + gap, width, columns, home_px(36), actions,
        ARRAYSIZE(actions) - (GetDlgItem(window, HOME_EXAM) ? 0 : 1));
    y = home_view_grid(window, view, margin, y, width, columns >= 3 ? 3 : 1, home_px(34), consent,
        ARRAYSIZE(consent));
    if (GetDlgItem(window, HOME_D04_INSPECT)) {
        home_place(window, view, HOME_D04_INSPECT, margin, y, width, home_px(34));
        y += home_px(34) + gap;
    }
    view->height = y + margin;
    home_scroll_to(window, view, view->offset);
}

static void settings_layout(SETTINGS_STATE *state) {
    static const HOME_CELL owner[] = {
        HOME_EDIT(SETTINGS_BASE_URL, SETTINGS_BASE_LABEL, 124, 1),
        HOME_EDIT(SETTINGS_API_KEY, SETTINGS_KEY_LABEL, 124, 1),
        HOME_COMBO(SETTINGS_BROWSER, SETTINGS_BROWSER_LABEL, 124, 1)
    };
    static const HOME_CELL extension[] = {
        HOME_BUTTON(SETTINGS_EXTENSION_ENABLED), HOME_BUTTON(SETTINGS_ENABLE_ANSWER),
        HOME_BUTTON(SETTINGS_AI_FALLBACK), HOME_BUTTON(SETTINGS_DEEP_THINKING),
        HOME_COMBO(SETTINGS_ASYNC_SEARCH, 0, 0, 1), HOME_COMBO(SETTINGS_AI_FAILURE, 0, 0, 2),
        HOME_BUTTON(SETTINGS_EXAM_AUTO_SUBMIT), HOME_BUTTON(SETTINGS_LOCAL_CACHE)
    };
    static const HOME_CELL panel[] = {
        HOME_BUTTON(SETTINGS_PANEL_ENABLED), HOME_BUTTON(SETTINGS_PANEL_COLLAPSED),
        HOME_EDIT(SETTINGS_PANEL_TOP, SETTINGS_TOP_LABEL, 49, 1),
        HOME_EDIT(SETTINGS_PANEL_RIGHT, SETTINGS_RIGHT_LABEL, 49, 1),
        HOME_EDIT(SETTINGS_PANEL_WIDTH, SETTINGS_WIDTH_LABEL, 49, 1),
        HOME_COMBO(SETTINGS_PANEL_THEME, SETTINGS_THEME_LABEL, 40, 1)
    };
    static const HOME_CELL host[] = {
        HOME_COMBO(SETTINGS_ANSWER_MODE, 0, 0, 1), HOME_EDIT(SETTINGS_ANSWER_KEY, SETTINGS_SHORTCUT_LABEL, 82, 2),
        HOME_EDIT(SETTINGS_ANSWER_THREADS, SETTINGS_THREADS_LABEL, 58, 1),
        HOME_BUTTON(SETTINGS_ANSWER_DIALOG), HOME_BUTTON(SETTINGS_AUTO_SUBMIT),
        HOME_EDIT(SETTINGS_ANSWER_COUNTDOWN, SETTINGS_COUNTDOWN_LABEL, 85, 1),
        HOME_EDIT(SETTINGS_ANSWER_RETRY, SETTINGS_RETRY_LABEL, 70, 1), HOME_BUTTON(SETTINGS_LOG_ENABLED)
    };
    static const HOME_CELL actions[] = { HOME_BUTTON(SETTINGS_SAVE), HOME_BUTTON(SETTINGS_CANCEL) };
    HWND window = state->window; HOME_VIEW *view = &state->view;
    int width = home_view_width(window), margin = home_px(12), gap = home_px(8), y = margin, columns, actionWidth;
    if (!state->home->ordinaryLayout || !state->status || IsIconic(window) || width <= 2 * margin) return;
    width -= 2 * margin;
    columns = max(1, min(6, (width + gap) / home_px(144)));
    y = home_view_grid(window, view, margin, y, width, 1, home_px(28), owner, ARRAYSIZE(owner));
    y = home_view_text(window, view, SETTINGS_EXTENSION_HEADING, margin, y, width, home_px(20)) + gap / 2;
    y = home_view_grid(window, view, margin, y, width, columns, home_px(28), extension, ARRAYSIZE(extension));
    y = home_view_text(window, view, SETTINGS_PANEL_HEADING, margin, y, width, home_px(20)) + gap / 2;
    y = home_view_grid(window, view, margin, y, width, columns, home_px(28), panel, ARRAYSIZE(panel));
    y = home_view_text(window, view, SETTINGS_HOST_HEADING, margin, y, width, home_px(20)) + gap / 2;
    y = home_view_grid(window, view, margin, y, width, columns, home_px(28), host, ARRAYSIZE(host));
    y = home_view_text(window, view, SETTINGS_STATUS, margin, y, width, home_px(24)) + gap;
    actionWidth = min(width, home_px(248));
    y = home_view_grid(window, view, margin + width - actionWidth, y, actionWidth, min(2, columns), home_px(32),
        actions, ARRAYSIZE(actions));
    view->height = y + margin;
    home_scroll_to(window, view, view->offset);
}

#undef HOME_BUTTON
#undef HOME_EDIT
#undef HOME_COMBO

static BOOL home_find_browser(const WCHAR *browser, WCHAR *out, DWORD cap) {
    static const WCHAR *roots[] = { L"LOCALAPPDATA", L"ProgramW6432", L"ProgramFiles", L"ProgramFiles(x86)" };
    WCHAR *path; DWORD length, i; BOOL found = FALSE;
    path = (WCHAR *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_HOME_EXTENSION_PATH_CAP * sizeof(WCHAR));
    if (!path) return FALSE;
    for (i = 0; i < sizeof(roots) / sizeof(roots[0]); ++i) {
        length = GetEnvironmentVariableW(roots[i], path, CX_HOME_EXTENSION_PATH_CAP);
        if (!length || length >= CX_HOME_EXTENSION_PATH_CAP) continue;
        home_append(path, CX_HOME_EXTENSION_PATH_CAP,
            lstrcmpiW(browser, L"edge") == 0 ? L"\\Microsoft\\Edge\\Application\\msedge.exe" : L"\\Google\\Chrome\\Application\\chrome.exe");
        if (home_exists(path)) { home_copy(out, cap, path); found = TRUE; break; }
    }
    if (!found) {
        const WCHAR *keyName = lstrcmpiW(browser, L"edge") == 0 ? L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\msedge.exe"
            : L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\chrome.exe";
        HKEY key; DWORD type, bytes;
        for (i = 0; i < 4; ++i) {
            if (RegOpenKeyExW(i < 2 ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE, keyName, 0,
                KEY_QUERY_VALUE | (i % 2 ? KEY_WOW64_32KEY : KEY_WOW64_64KEY), &key) != ERROR_SUCCESS) continue;
            bytes = CX_HOME_EXTENSION_PATH_CAP * sizeof(WCHAR); path[0] = 0;
            if (RegQueryValueExW(key, NULL, NULL, &type, (BYTE *)path, &bytes) == ERROR_SUCCESS && type == REG_SZ
                && bytes < CX_HOME_EXTENSION_PATH_CAP * sizeof(WCHAR)) {
                path[bytes / sizeof(WCHAR)] = 0;
                if (home_exists(path)) { home_copy(out, cap, path); found = TRUE; }
            }
            RegCloseKey(key); if (found) break;
        }
    }
    HeapFree(GetProcessHeap(), 0, path); return found;
}

typedef BOOL (*HOME_BROWSER_LOOKUP)(const WCHAR *browser, WCHAR *out, DWORD cap);
static BOOL home_find_default_browser(HOME_BROWSER_LOOKUP lookup, WCHAR *browserOut, DWORD browserCap,
    WCHAR *pathOut, DWORD pathCap) {
    if (lookup(L"edge", pathOut, pathCap)) { home_copy(browserOut, browserCap, L"edge"); return TRUE; }
    if (lookup(L"chrome", pathOut, pathCap)) { home_copy(browserOut, browserCap, L"chrome"); return TRUE; }
    return FALSE;
}

static BOOL home_json_append_char(char *out, DWORD cap, DWORD *at, char c) {
    if (!out || !at || *at + 1 >= cap) return FALSE;
    out[(*at)++] = c; out[*at] = 0; return TRUE;
}

static BOOL home_json_append_utf8(char *out, DWORD cap, DWORD *at, const WCHAR *value) {
    char *utf8;
    int length, i;
    BOOL ok = FALSE;
    utf8 = (char *)HeapAlloc(GetProcessHeap(), 0, CX_HOME_API_KEY_CAP * 3);
    if (!utf8) return FALSE;
    length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value ? value : L"", -1,
        utf8, CX_HOME_API_KEY_CAP * 3, NULL, NULL);
    if (!length) goto done;
    for (i = 0; i < length - 1; ++i) {
        unsigned char c = (unsigned char)utf8[i];
        if (c == '"' || c == '\\') {
            if (!home_json_append_char(out, cap, at, '\\')) goto done;
        } else if (c < 0x20) {
            if (!home_json_append_char(out, cap, at, ' ')) goto done;
            continue;
        }
        if (!home_json_append_char(out, cap, at, (char)c)) goto done;
    }
    ok = TRUE;
done:
    SecureZeroMemory(utf8, CX_HOME_API_KEY_CAP * 3); HeapFree(GetProcessHeap(), 0, utf8);
    return ok;
}

static BOOL home_json_append_pair(char *out, DWORD cap, DWORD *at,
                                  const char *key, const WCHAR *value, BOOL *first) {
    DWORD i;
    if (!out || !at || !key || !value || !first) return FALSE;
    if (!*first && !home_json_append_char(out, cap, at, ',')) return FALSE;
    if (!home_json_append_char(out, cap, at, '"')) return FALSE;
    for (i = 0; key[i]; ++i) if (!home_json_append_char(out, cap, at, key[i])) return FALSE;
    if (!home_json_append_char(out, cap, at, '"') || !home_json_append_char(out, cap, at, ':')
        || !home_json_append_char(out, cap, at, '"')
        || !home_json_append_utf8(out, cap, at, value)
        || !home_json_append_char(out, cap, at, '"')) return FALSE;
    *first = FALSE;
    return TRUE;
}

static BOOL home_adapter_patch(const CX_HOME_CONFIG *config, char *patch, DWORD cap) {
    DWORD n = 0;
    BOOL first = TRUE;
    if (!config || !patch || cap < 8 || !home_json_append_char(patch, cap, &n, '{')) return FALSE;
    if (!home_json_append_pair(patch, cap, &n, "common.settings.tiku-adapter.baseurl", config->adapterBaseUrl, &first)
        || !home_json_append_pair(patch, cap, &n, "common.settings.tiku-adapter.key", config->apiKey, &first)) return FALSE;
    /* A script activation ticket is single-use. Never expose the consumed
       ticket or activation endpoint to the browser's runtime settings. */
    if (!home_json_append_pair(patch, cap, &n, "common.settings.tiku-adapter.script-activation-token", L"", &first)
        || !home_json_append_pair(patch, cap, &n, "common.settings.tiku-adapter.script-session-url", L"", &first)) return FALSE;
    if (config->scriptIdentity[0]
        && !home_json_append_pair(patch, cap, &n, "common.settings.tiku-adapter.script-identity", config->scriptIdentity, &first)) return FALSE;
    return home_json_append_char(patch, cap, &n, '}');
}

typedef struct { const char *wire; const WCHAR *label; } HOME_INSPECT_LABEL;

static const WCHAR *home_inspect_label(const char *json, const JT *tokens, int index,
    const HOME_INSPECT_LABEL *labels, DWORD count) {
    DWORD i;
    if (index < 0 || tokens[index].type != 's') return NULL;
    for (i = 0; i < count; ++i)
        if (jeq(json, tokens, index, labels[i].wire)) return labels[i].label;
    return NULL;
}

static BOOL home_inspect_render(const CX_ADAPTER_REPLY *reply, WCHAR *text, DWORD cap, BOOL *ready) {
    static const HOME_INSPECT_LABEL statuses[] = {
        {"active", L"有效"}, {"scheduled", L"未到开始时间"}, {"paused", L"已暂停"},
        {"expired", L"已过期"}, {"exhausted", L"次数已用完"}, {"disabled", L"已停用"},
        {"unavailable", L"不可用"}
    };
    static const HOME_INSPECT_LABEL occupancies[] = {
        {"free", L"未占用"}, {"pending", L"授权待领取"}, {"occupied", L"已占用"}
    };
    const WCHAR *status, *occupancy;
    WCHAR mask[8], expiry[21];
    JT tokens[16]; int field, i, n;
    if (!reply->body || jparse(reply->body, (int)reply->length, tokens, ARRAYSIZE(tokens)) < 1
        || tokens[0].type != '{' || tokens[0].count != 8) return FALSE; /* four key/value pairs */
    field = jkey(reply->body, tokens, 0, "maskedIdentity");
    if (field < 0 || tokens[field].type != 's' || !jwstr(reply->body, tokens, field, mask, ARRAYSIZE(mask))) return FALSE;
    n = lstrlenW(mask);
    if (n != 7) return FALSE;
    for (i = 0; i < n; ++i)
        if (i < 4 ? mask[i] != L'*' : (mask[i] < L'0' || mask[i] > L'9')) return FALSE;
    status = home_inspect_label(reply->body, tokens, jkey(reply->body, tokens, 0, "status"),
        statuses, ARRAYSIZE(statuses));
    occupancy = home_inspect_label(reply->body, tokens, jkey(reply->body, tokens, 0, "occupancy"),
        occupancies, ARRAYSIZE(occupancies));
    field = jkey(reply->body, tokens, 0, "expiresAt");
    if (!status || !occupancy || field < 0) return FALSE;
    expiry[0] = 0;
    if (tokens[field].type == 's') {
        static const WCHAR format[] = L"0000-00-00T00:00:00Z";
        static const BYTE monthDays[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
        unsigned year, month, day, days;
        if (!jwstr(reply->body, tokens, field, expiry, ARRAYSIZE(expiry)) || lstrlenW(expiry) != 20) return FALSE;
        for (i = 0; i < 20; ++i)
            if (format[i] == L'0' ? (expiry[i] < L'0' || expiry[i] > L'9') : expiry[i] != format[i]) return FALSE;
        /* The provider sends whole-second RFC3339 UTC. Reject impossible
           dates before showing the inspection; don't compare local clocks. */
        year = cx_grant_number(expiry, 0, 4);
        month = cx_grant_number(expiry, 5, 2);
        day = cx_grant_number(expiry, 8, 2);
        if (!year || !month || month > ARRAYSIZE(monthDays) || !day) return FALSE;
        days = monthDays[month - 1];
        if (month == 2 && (!(year % 400) || (!(year % 4) && year % 100))) ++days;
        if (day > days || cx_grant_number(expiry, 11, 2) > 23 || cx_grant_number(expiry, 14, 2) > 59
            || cx_grant_number(expiry, 17, 2) > 59) return FALSE;
    } else if (tokens[field].type != 'p' || !jeq(reply->body, tokens, field, "null")) return FALSE;
    home_copy(text, cap, L"脚本 "); home_append(text, cap, mask);
    home_append(text, cap, L"："); home_append(text, cap, status);
    home_append(text, cap, L"；"); home_append(text, cap, occupancy);
    if (expiry[0]) { home_append(text, cap, L"；到期 UTC "); home_append(text, cap, expiry); }
    home_append(text, cap, L"。此检查不授予启动权限。");
    if (ready) *ready = status == statuses[0].label && occupancy == occupancies[0].label;
    return TRUE;
}

static BOOL home_inspect_script(const CX_HOME_CONFIG *config, const WCHAR *input,
    WCHAR *text, DWORD cap, BOOL *ready) {
    WCHAR *buffers = NULL, *base, *address, *discardOrigin, *authorization;
    const DWORD count = 3 * CX_HOME_ADAPTER_URL_CAP + CX_HOME_API_KEY_CAP + 8;
    DWORD i, keyLength, at = 0;
    char *json = NULL;
    BOOL first = TRUE, ok = FALSE;
    CX_ADAPTER_REPLY reply = {0};
    if (ready) *ready = FALSE;
    if (!config || config->scriptIdentity[0] || lstrlenW(config->apiKey) <= 3
        || CompareStringOrdinal(config->apiKey, 3, L"tk_", 3, FALSE) != CSTR_EQUAL) {
        home_copy(text, cap, L"请先在「服务与令牌」中填写个人访问令牌。"); return FALSE;
    }
    keyLength = (DWORD)lstrlenW(config->apiKey);
    for (i = 3; i < keyLength; ++i) {
        WCHAR c = config->apiKey[i];
        if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z')
            || c == L'_' || c == L'-')) {
            home_copy(text, cap, L"个人访问令牌无效。"); return FALSE;
        }
    }
    buffers = (WCHAR *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, count * sizeof(WCHAR));
    json = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 8192);
    home_copy(text, cap, L"无法完成脚本地址检查。");
    if (!buffers || !json) goto done;
    base = buffers; address = base + CX_HOME_ADAPTER_URL_CAP; discardOrigin = address + CX_HOME_ADAPTER_URL_CAP;
    authorization = discardOrigin + CX_HOME_ADAPTER_URL_CAP;
    if (!cx_adapter_agreement_base(config->adapterBaseUrl, base, CX_HOME_ADAPTER_URL_CAP)) {
        home_copy(text, cap, L"请配置可信的 HTTPS 题库服务地址。"); goto done;
    }
    if (!cx_adapter_script_address_parts(input, address, CX_HOME_ADAPTER_URL_CAP,
        discardOrigin, CX_HOME_ADAPTER_URL_CAP, NULL, 0)
        || CompareStringOrdinal(address, 8, L"https://", 8, TRUE) != CSTR_EQUAL) {
        home_copy(text, cap, L"请填写有效的 HTTPS 脚本 URL 或题库生成的指令。"); goto done;
    }
    lstrcpyW(authorization, L"Bearer "); lstrcpyW(authorization + 7, config->apiKey);
    if (!home_json_append_char(json, 8192, &at, '{')
        || !home_json_append_pair(json, 8192, &at, "address", address, &first)
        || !home_json_append_char(json, 8192, &at, '}')) goto done;
    /* The pasted input is a JSON parameter, never the network destination.
       No cookies, redirects, script identity headers, or launch credentials. */
    if (!cx_adapter_request(base, L"POST", L"/api/script-launch/inspect", authorization, json,
        5000, 2048, &reply, NULL, 0)) {
        home_copy(text, cap, L"无法连接题库服务或请求超时。"); goto done;
    }
    if (reply.status == 200) {
        ok = home_inspect_render(&reply, text, cap, ready);
        if (!ok) home_copy(text, cap, L"题库服务的检查响应无效。");
    } else if (reply.status == 401 || reply.status == 403) {
        home_copy(text, cap, L"普通题库账户无法进行检查，请检查 API Key。");
    } else if (reply.status == 400 || reply.status == 404) {
        home_copy(text, cap, L"脚本地址不可用或服务未启用检查。");
    }
done:
    cx_adapter_reply_free(&reply);
    if (json) { SecureZeroMemory(json, 8192); HeapFree(GetProcessHeap(), 0, json); }
    if (buffers) { SecureZeroMemory(buffers, count * sizeof(WCHAR)); HeapFree(GetProcessHeap(), 0, buffers); }
    return ok;
}

BOOL cx_home_config_resolve_script(CX_HOME_CONFIG *config, const WCHAR *input,
    WCHAR *error, DWORD errorCap) {
    CX_ADAPTER_REPLY reply; CX_HOME_CONFIG *candidate = NULL;
    JT *tokens = NULL; char *json = NULL;
    WCHAR *buffers = NULL, *url, *origin, *returnedOrigin, *identity, *returnedIdentity, *token, *expiry, *heartbeat;
    DWORD n = 0; BOOL first = TRUE, ok = FALSE; int count, parameters, converted;
    if (error && errorCap) error[0] = 0;
    ZeroMemory(&reply, sizeof(reply));
    if (!config || !input || !input[0]) {
        home_copy(error, errorCap, L"请填写脚本 URL 或系统生成的简短 PowerShell 指令。");
        return FALSE;
    }
    candidate = (CX_HOME_CONFIG *)HeapAlloc(GetProcessHeap(), 0, sizeof(*candidate));
    buffers = (WCHAR *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
        (4 * CX_HOME_ADAPTER_URL_CAP + 256 + CX_HOME_API_KEY_CAP + 64) * sizeof(WCHAR));
    if (!candidate || !buffers) goto done;
    CopyMemory(candidate, config, sizeof(*candidate));
    url = buffers; origin = url + CX_HOME_ADAPTER_URL_CAP; returnedOrigin = origin + CX_HOME_ADAPTER_URL_CAP;
    identity = returnedOrigin + CX_HOME_ADAPTER_URL_CAP; returnedIdentity = identity + 128;
    token = returnedIdentity + 128; expiry = token + CX_HOME_API_KEY_CAP; heartbeat = expiry + 64;
    if (!cx_adapter_script_address_parts(input, url, CX_HOME_ADAPTER_URL_CAP,
        origin, CX_HOME_ADAPTER_URL_CAP, error, errorCap) || !cx_script_identity(identity, 128)) goto done;
    json = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 16384);
    tokens = (JT *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 8192 * sizeof(JT));
    if (!json || !tokens || !home_json_append_char(json, 16384, &n, '{')
        || !home_json_append_pair(json, 16384, &n, "address", url, &first)
        || !home_json_append_pair(json, 16384, &n, "identity", identity, &first)
        || !home_json_append_char(json, 16384, &n, '}')) goto done;
    if (!cx_adapter_request(origin, L"POST", L"/api/script-launch/resolve", NULL, json,
        15000, CX_OPTIONS_JSON_CAP, &reply, error, errorCap)) goto done;
    if (reply.status < 200 || reply.status >= 300) {
        (void)home_response_string(&reply, "message", error, errorCap); goto done;
    }
    if (!home_response_string(&reply, "origin", returnedOrigin, CX_HOME_ADAPTER_URL_CAP)
        || lstrcmpiW(returnedOrigin, origin)
        || !home_response_string(&reply, "identity", returnedIdentity, 128) || lstrcmpW(returnedIdentity, identity)
        || !home_response_string(&reply, "token", token, CX_HOME_API_KEY_CAP)
        || !home_response_string(&reply, "expiresAt", expiry, 64)
        || !home_response_string(&reply, "heartbeatUrl", heartbeat, CX_HOME_ADAPTER_URL_CAP)) goto done;
    count = jparse(reply.body, (int)reply.length, tokens, 8192);
    parameters = count > 0 ? jkey(reply.body, tokens, 0, "parameters") : -1;
    if (parameters < 0 || tokens[parameters].type != '{') goto done;
    converted = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, reply.body + tokens[parameters].start,
        tokens[parameters].end - tokens[parameters].start, candidate->settingsJson, CX_HOME_SETTINGS_CAP - 1);
    if (!converted) goto done;
    candidate->settingsJson[converted] = 0;
    home_copy(candidate->adapterBaseUrl, CX_HOME_ADAPTER_URL_CAP, origin);
    home_copy(candidate->apiKey, CX_HOME_API_KEY_CAP, token);
    home_copy(candidate->scriptIdentity, CX_HOME_SCRIPT_IDENTITY_CAP, identity);
    if (!cx_grant_capture(&candidate->verifiedExam, origin, token, identity, expiry)
        || !cx_script_lease_start(origin, heartbeat, token, identity, expiry, error, errorCap)) goto done;
    CopyMemory(config, candidate, sizeof(*config));
    home_report_script_ready(&config->verifiedExam);
    ok = TRUE;
done:
    if (!ok && error && errorCap && !error[0]) home_copy(error, errorCap, L"脚本授权响应无效，未启动客户端。");
    cx_adapter_reply_free(&reply);
    if (json) { SecureZeroMemory(json, 16384); HeapFree(GetProcessHeap(), 0, json); }
    if (tokens) HeapFree(GetProcessHeap(), 0, tokens);
    if (candidate) { cx_home_config_clear(candidate); HeapFree(GetProcessHeap(), 0, candidate); }
    if (buffers) {
        SecureZeroMemory(buffers, (4 * CX_HOME_ADAPTER_URL_CAP + 256 + CX_HOME_API_KEY_CAP + 64) * sizeof(WCHAR));
        HeapFree(GetProcessHeap(), 0, buffers);
    }
    return ok;
}

BOOL cx_home_config_apply_session(const CX_HOME_CONFIG *config, CX_OPTIONS *options,
    WCHAR *error, DWORD errorCap) {
    char *patch; CX_OPTIONS *copy; DWORD n, length; int converted; BOOL ok = FALSE;
    if (!config || !options) return FALSE;
    if (!config->scriptIdentity[0]) return TRUE;
    patch = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_OPTIONS_JSON_CAP);
    copy = (CX_OPTIONS *)HeapAlloc(GetProcessHeap(), 0, sizeof(*copy));
    if (!patch || !copy) goto done;
    CopyMemory(copy, options, sizeof(*copy));
    /* URL redemption supplies the same page parameters as the GUI exam path.
       Apply them before the private session patch so they cannot replace auth. */
    CopyMemory(patch, "{\"settings\":", 12);
    converted = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, config->settingsJson, -1,
        patch + 12, CX_OPTIONS_JSON_CAP - 14, NULL, NULL);
    if (!converted) goto done;
    patch[11 + converted] = '}'; patch[12 + converted] = 0;
    if (!cx_options_apply_json_utf8(copy, patch, converted + 12, error, errorCap)) goto done;
    SecureZeroMemory(patch, CX_OPTIONS_JSON_CAP);
    CopyMemory(patch, "{\"settings\":", 12);
    if (home_adapter_patch(config, patch + 12, CX_OPTIONS_JSON_CAP - 64)) {
        n = (DWORD)lstrlenA(patch);
        CopyMemory(patch + n, ",\"noDiskWrite\":true}", 21); length = n + 20;
        ok = cx_options_apply_json_utf8(copy, patch, (int)length, error, errorCap)
            && cx_options_finalize(copy, error, errorCap);
        if (ok) CopyMemory(options, copy, sizeof(*options));
    }
done:
    if (copy) { SecureZeroMemory(copy, sizeof(*copy)); HeapFree(GetProcessHeap(), 0, copy); }
    if (patch) { SecureZeroMemory(patch, CX_OPTIONS_JSON_CAP); HeapFree(GetProcessHeap(), 0, patch); }
    return ok;
}

/*
   设备两键（141 §5.2 / §4.3）：
     device_id        = 宿主 device_id   ← 所有会话相同（R7 要求全关能回落到 1）
     client_instance  = 该会话新生成的    ← 每个会话必须不同
   只在 injectDeviceKeys 为 TRUE（= 正在为临时浏览器会话构造 settings）时写入。
   这两个键名必须与扩展侧 src/runtime/device-identity.ts 逐字一致。
*/
static BOOL home_device_patch(const HOME_STATE *state, char *patch, DWORD cap) {
    DWORD n = 0;
    BOOL first = TRUE;
    if (!state || !patch || cap < 8 || !home_json_append_char(patch, cap, &n, '{')) return FALSE;
    if (!state->injectDeviceKeys) return home_json_append_char(patch, cap, &n, '}');
    if (!home_json_append_pair(patch, cap, &n, CX_DEVICE_ID_KEY, state->injectDeviceId, &first)) return FALSE;
    if (!home_json_append_pair(patch, cap, &n, CX_DEVICE_INSTANCE_KEY, state->injectInstance, &first)) return FALSE;
    return home_json_append_char(patch, cap, &n, '}');
}

static BOOL home_build_settings(const HOME_STATE *state, const CX_HOME_CONFIG *config,
    char *out, DWORD cap, DWORD *length, WCHAR *error, DWORD errorCap) {
    char *buffers; char *base, *custom, *patch, *device;
    DWORD shared = state->options->sharedSettingsLength, merged = 0; int converted;
    BOOL ok = FALSE;
    if (shared > CX_OPTIONS_JSON_CAP - 3) return FALSE;
    buffers = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_OPTIONS_JSON_CAP * 4);
    if (!buffers) return FALSE;
    base = buffers; custom = base + CX_OPTIONS_JSON_CAP; patch = custom + CX_OPTIONS_JSON_CAP;
    device = patch + CX_OPTIONS_JSON_CAP;
    base[0] = '{'; CopyMemory(base + 1, state->options->sharedSettingsJson, shared); base[shared + 1] = '}';
    converted = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, config->settingsJson, -1, custom, CX_OPTIONS_JSON_CAP, NULL, NULL);
    if (!converted) goto done;
    if (state->injectDeviceKeys) {
        if (!cx_options_merge_ordinary_browser_settings(state->options, base, shared + 2, custom,
            (DWORD)converted - 1, out, cap, &merged, error, errorCap)) goto done;
    } else if (!cx_config_merge_settings(base, shared + 2, custom, (DWORD)converted - 1,
        out, cap, &merged, error, errorCap)) goto done;
    if (!home_adapter_patch(config, patch, CX_OPTIONS_JSON_CAP)) goto done;
    if (!cx_config_merge_settings(out, merged, patch, (DWORD)lstrlenA(patch), out, cap, &merged, error, errorCap)) goto done;
    /* 设备两键放在最后一步合并：即使前面任何一层带了同名键，也会被这里的宿主值覆盖，
       保证「device_id 一定是宿主的、client_instance 一定是本会话的」。 */
    if (!home_device_patch(state, device, CX_OPTIONS_JSON_CAP)) goto done;
    ok = cx_config_merge_settings(out, merged, device, (DWORD)lstrlenA(device), out, cap, length, error, errorCap);
done:
    SecureZeroMemory(buffers, CX_OPTIONS_JSON_CAP * 4); HeapFree(GetProcessHeap(), 0, buffers); return ok;
}

static BOOL home_apply_typed_settings(CX_OPTIONS *options, const char *settings,
    DWORD settingsLength, WCHAR *error, DWORD errorCap) {
    char *wrapped; DWORD rawLength, prefixLength, suffixLength; BOOL fullObject, ok = FALSE;
    if (!options || !settings || settingsLength > CX_OPTIONS_JSON_CAP - 16) return FALSE;
    rawLength = (DWORD)lstrlenA(settings);
    if (rawLength != settingsLength) settingsLength = rawLength;
    fullObject = settingsLength >= 2 && settings[0] == '{' && settings[settingsLength - 1] == '}';
    prefixLength = fullObject ? 12 : 13;
    suffixLength = fullObject ? 1 : 2;
    wrapped = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_OPTIONS_JSON_CAP + 32);
    if (!wrapped) goto done;
    CopyMemory(wrapped, fullObject ? "{\"settings\":" : "{\"settings\":{", prefixLength);
    CopyMemory(wrapped + prefixLength, settings, settingsLength);
    if (!fullObject) wrapped[prefixLength + settingsLength] = '}';
    wrapped[prefixLength + settingsLength + (fullObject ? 0 : 1)] = '}';
    wrapped[prefixLength + settingsLength + suffixLength] = 0;
    ok = cx_options_apply_json_utf8(options, wrapped,
        (int)(prefixLength + settingsLength + suffixLength), error, errorCap);
done:
    if (wrapped) { SecureZeroMemory(wrapped, CX_OPTIONS_JSON_CAP + 32); HeapFree(GetProcessHeap(), 0, wrapped); }
    return ok;
}

static void home_status(HOME_STATE *state, const WCHAR *text) {
    if (!state || !state->status) return;
    state->scriptInspectionShown = FALSE;
    SetWindowTextW(state->status, text ? text : L"");
    if (state->ordinaryLayout && !state->examPage) home_layout_main(state);
}

static const WCHAR home_script_recheck_notice[] = L"输入已修改，请重新检查脚本地址。";

static int home_script_edit_length(HWND input) {
    int length;
    if (!input) return -1;
    SetLastError(ERROR_SUCCESS);
    length = GetWindowTextLengthW(input);
    return !length && GetLastError() != ERROR_SUCCESS ? -1 : length;
}

static BOOL home_read_pending_script(HOME_STATE *state) {
    HWND input = GetDlgItem(state->window, HOME_SCRIPT_URL);
    const int cap = ARRAYSIZE(state->pendingScriptUrl);
    int length = home_script_edit_length(input), copied;
    SecureZeroMemory(state->pendingScriptUrl, sizeof(state->pendingScriptUrl));
    if (length >= 0 && length < cap) {
        SetLastError(ERROR_SUCCESS);
        copied = GetWindowTextW(input, state->pendingScriptUrl, cap);
        if (copied == length && (copied || GetLastError() == ERROR_SUCCESS)) {
            length = home_script_edit_length(input);
            if (length == copied) return TRUE;
        }
    }
    /* Do not allow a truncated prefix or an unreadable EDIT to act as input. */
    SecureZeroMemory(state->pendingScriptUrl, sizeof(state->pendingScriptUrl));
    state->operationOK = FALSE;
    home_status(state, length >= cap ? L"脚本 URL 或命令过长，请缩短后重试。"
                                      : L"无法读取完整的脚本 URL 或命令，请重新输入。");
    return FALSE;
}

static BOOL home_script_check_matches_input(const HOME_STATE *state) {
    WCHAR current[CX_HOME_ADAPTER_URL_CAP];
    HWND input = GetDlgItem(state->window, HOME_SCRIPT_URL);
    int expected = lstrlenW(state->pendingScriptUrl);
    BOOL match;
    /* Do not rely on the disabled control or on delivery of EN_CHANGE. */
    if (state->scriptCheckInvalidated || !input || !expected || GetWindowTextLengthW(input) != expected)
        return FALSE;
    match = GetWindowTextW(input, current, ARRAYSIZE(current)) == expected
        && !state->scriptCheckInvalidated && !lstrcmpW(current, state->pendingScriptUrl);
    SecureZeroMemory(current, sizeof(current));
    return match;
}

/* ============================================================================
   设备槽位（141 §5 / §8）
   ----------------------------------------------------------------------------
   两条硬约束决定了这里的结构：

   1. **上报失败不阻断本地**（红线 3）：所有网络调用都在独立线程里跑，
      结果经 HOME_DEVICE_DONE 回到 UI 线程；失败只改文案，绝不改变控制流。
   2. **C5-2 只提醒不拦截**（红线 1 / R8）：over_limit 只决定「要不要弹提醒」，
      「仍然新建」走的是和普通新建完全相同的 home_begin 分支。
   ========================================================================== */

#define HOME_DEVICE_FETCH  0x1u
#define HOME_DEVICE_REPORT 0x2u
#define HOME_DEVICE_RECEIPTS 0x4u
#define HOME_DEVICE_INSPECT 0x8u
#define HOME_DEVICE_HEARTBEAT 0x10u /* Only the existing poll heartbeat sets this. */

typedef struct HOME_DEVICE_JOB {
    HA_NATIVE_OWNER owner;
    DWORD operation;
    LONG count;
    HOME_RECEIPT_GUARD diagnosticGuard;
    HOME_NATIVE_READY ready;
    BOOL retryBeforeOutbox;
    CX_DEVICE_QUOTA quota;
    BOOL quotaOk;
    BOOL reportOk;
    WCHAR reportError[256];
} HOME_DEVICE_JOB;

static void home_device_stop_diagnostics(HOME_STATE *state) {
    if (!state) return;
    state->deviceOperation &= ~(HOME_DEVICE_RECEIPTS | HOME_DEVICE_INSPECT);
    if (state->deviceJob && state->deviceJob->diagnosticGuard.stop)
        SetEvent(state->deviceJob->diagnosticGuard.stop);
}

static void home_device_release_stop(HOME_DEVICE_JOB *job) {
    if (job && job->diagnosticGuard.stop) {
        CloseHandle(job->diagnosticGuard.stop);
        job->diagnosticGuard.stop = NULL;
    }
}

/* Keep the legacy local setting intact. Only the matching, confirmed notice
   replaces that choice, and only for its own receipt generation. */
static BOOL home_receipts_enabled(const HOME_STATE *state, const HA_NATIVE_OWNER *owner) {
    WCHAR generation[82];
    if (lstrcmpA(owner->hash, CX_AUTO_DIAGNOSTIC_HASH) && lstrcmpA(owner->hash, CX_PREVIOUS_AUTO_DIAGNOSTIC_HASH))
        return cx_ordinary_receipts_local_enabled(state->options->dataDir);
    if (lstrcmpA(owner->version, "v1.0")) return FALSE;
    wsprintfW(generation, L"%S:%S", owner->hash, owner->epoch);
    return cx_ordinary_receipts_enabled_for_generation(state->options->dataDir, generation);
}

static BOOL home_ready_retry_enabled(HOME_STATE *state) {
    return state->ordinaryLayout && !state->examPage && !state->closing
        && !home_agreement_withdrawal_held(state) && home_receipts_enabled(state, &state->admittedOwner);
}

/* UI-thread only. The worker never took the outbox lock or appended this
   ready. Preserve its original timestamp and scope at the old FIFO head. */
static BOOL home_defer_ready(HOME_STATE *state, const HOME_DEVICE_JOB *job) {
    LONG epoch = home_diagnostic_epoch(state), scope = home_diagnostic_scope(state);
    DWORD i;
    if (!home_ready_is_current(&job->ready, epoch, scope) || !cx_or_fresh(cx_or_ticks(&job->ready.observed))
        || !home_ready_retry_enabled(state)) return FALSE;
    state->diagnosticReadyCount = home_ready_compact(state->diagnosticReady, state->diagnosticReadyCount, epoch, scope);
    if (state->diagnosticReadyCount == ARRAYSIZE(state->diagnosticReady)) return FALSE;
    for (i = state->diagnosticReadyCount; i > 0; --i) state->diagnosticReady[i] = state->diagnosticReady[i - 1];
    ++state->diagnosticReadyCount;
    state->diagnosticReady[0] = job->ready;
    state->diagnosticReady[0].heartbeatOnly = TRUE;
    return TRUE;
}

/* 当前实际打开的浏览器会话数（state->sessions 里非 NULL 的个数）。 */
static int home_open_sessions(const HOME_STATE *state) {
    DWORD i;
    int count = 0;
    if (!state) return 0;
    for (i = 0; i < HOME_MAX_SESSIONS; ++i) if (state->sessions[i].session) ++count;
    return count;
}

/* 设备配置路径：--config 显式路径 > dataDir > cwd\windows\data\config.json。 */
static BOOL home_device_config_path(const HOME_STATE *state, WCHAR *out, DWORD cap) {
    return cx_device_config_path(state->options->configPathSet ? state->options->configPath : NULL,
        state->options->dataDir, out, cap);
}

/* 状态栏文案：设备行 + （可能有的）宿主提示。 */
static void home_refresh_status(HOME_STATE *state) {
    WCHAR text[512];
    int sessions;
    if (!state || state->examPage) return;
    sessions = home_open_sessions(state);
    if (!cx_device_status_text(&state->quota, sessions, text, 512)) return;
    home_copy(state->deviceText, 256, text);
    text[0] = 0;
    home_append(text, 512, state->deviceText);
    if (state->ordinaryLayout && state->deviceQuotaFailed)
        home_append(text, 512, L"\r\n设备配额检查失败；稍后会自动重试。");
    if (state->ordinaryLayout && state->deviceReportFailed)
        home_append(text, 512, L"\r\n会话状态同步失败；稍后会自动重试。");
    if (state->deviceNotice[0]) {
        home_append(text, 512, L"\r\n");
        home_append(text, 512, state->deviceNotice);
    }
    if (state->ordinaryLayout && GetDlgItem(state->window, HOME_DEVICE)) {
        const WCHAR *display = text;
        if (home_agreement_withdrawal_held(state))
            display = L"已停止搜题等联网功能。可点击“查看用户协议”重新签署。";
        else if (state->operation == HOME_AGREEMENT_REVIEW && !state->operationOK && !lstrcmpW(state->error, home_unsigned))
            display = L"点击“查看用户协议”即可阅读并签署，无需访问令牌。";
        else if (!home_signed_here(state) && !state->deviceInitialized)
            display = L"请先查看并签署用户协议。未签署前无法使用搜题等联网功能。";
        else if (!state->config->apiKey[0])
            display = L"请在“服务与令牌”中填写个人访问令牌，验证后即可新建会话。";
        else if (!state->deviceInitialized && state->options->noDiskWrite)
            display = L"设备状态：本次运行未检查。";
        else if (!state->quota.known &&
            ((state->worker && state->operation == HOME_ORDINARY_ADMIT) ||
                (state->devicePending && !state->deviceNotice[0] && !state->deviceQuotaFailed && !state->deviceReportFailed)))
            display = L"正在检查设备状态…";
        SetDlgItemTextW(state->window, HOME_DEVICE, display);
        home_layout_main(state);
    } else home_status(state, text);
}

static void home_device_notice(HOME_STATE *state, const WCHAR *notice) {
    if (!state) return;
    home_copy(state->deviceNotice, 256, notice ? notice : L"");
    home_refresh_status(state);
}

static void home_clear_ordinary_device_notices(HOME_STATE *state) {
    if (!state->ordinaryLayout) return;
    state->deviceQuotaFailed = state->deviceReportFailed = FALSE;
    state->deviceNotice[0] = 0;
}

/* 设备线程主体：一次只做一件事（查询配额 或 上报会话数），避免线程排队。 */
static DWORD WINAPI home_device_work(LPVOID context) {
    HOME_STATE *state = (HOME_STATE *)context;
    HOME_DEVICE_JOB *job = state ? state->deviceJob : NULL;
    if (!state || !job) { if (state) PostMessageW(state->window, HOME_DEVICE_DONE, 0, 0); return 0; }
    /* An old quota response must not authorize another report. */
    if ((job->operation & (HOME_DEVICE_FETCH | HOME_DEVICE_REPORT)) &&
        !home_agreement_withdrawal_held(state) &&
        home_ordinary_consent_decision(&job->owner, job->diagnosticGuard.stop) == HOME_NATIVE_CURRENT) {
        if ((job->operation & HOME_DEVICE_FETCH) && !home_agreement_withdrawal_held(state)) {
            job->quotaOk = cx_device_quota_fetch(job->owner.base, job->owner.key, 8000, &job->quota);
        }
        if ((job->operation & HOME_DEVICE_REPORT) && !home_agreement_withdrawal_held(state)) {
            WCHAR error[256] = {0};
            job->reportOk = cx_device_sessions_report(job->owner.base, job->owner.key, job->owner.device, job->count, 8000, error, 256);
            home_copy(job->reportError, 256, error);
        }
    }
    if ((job->operation & HOME_DEVICE_RECEIPTS) && !cx_or_stopped(job->diagnosticGuard.stop)
        && home_diagnostic_current(&job->diagnosticGuard)
        && home_receipts_enabled(state, &job->owner)) {
        HOME_NATIVE_DECISION decision;
        HANDLE stop = job->diagnosticGuard.stop;
        if (job->diagnosticGuard.observing) {
            if (stop) (void)WaitForSingleObject(stop, 50);
            else Sleep(50); /* worker only, before any outbox or DB lock */
        }
        decision = home_ordinary_owner_decision(&job->owner, stop);
        if (decision == HOME_NATIVE_DENIED && home_diagnostic_current(&job->diagnosticGuard)) home_diagnostic_revoke(state);
        else if (decision == HOME_NATIVE_UNKNOWN && job->ready.instance[0] && job->owner.epoch[0])
            job->retryBeforeOutbox = TRUE;
        else if (decision == HOME_NATIVE_CURRENT && job->owner.epoch[0] && !cx_or_stopped(stop)
            && home_diagnostic_current(&job->diagnosticGuard)) {
            WCHAR generation[82];
            const HOME_NATIVE_READY *ready;
            BOOL d04Bound = job->owner.d04Bound && home_diagnostic_status_current(&job->diagnosticGuard)
                && home_ordinary_d04_notice_current(&job->owner, stop);
            wsprintfW(generation, L"%S:%S", job->owner.hash, job->owner.epoch);
            /* The admitted scope can change while this worker is in flight. */
            ready = home_ready_is_current(&job->ready, job->diagnosticGuard.epoch, home_diagnostic_scope(state))
                && home_diagnostic_current(&job->diagnosticGuard) ? &job->ready : NULL;
            (void)cx_ordinary_receipts_pump_d04_until(state->options->dataDir, job->owner.base, job->owner.key,
                job->owner.proof, job->owner.device, generation, ready ? ready->instance : NULL,
                ready ? ready->version : NULL, ready ? &ready->observed : NULL,
                home_diagnostic_current, &job->diagnosticGuard, d04Bound,
                home_diagnostic_status_current, job->diagnosticGuard.observing ? home_diagnostic_no_event_current : NULL,
                stop, &job->retryBeforeOutbox);
        }
    }
    PostMessageW(state->window, HOME_DEVICE_DONE, 0, 0);
    return 0;
}

/*
   派一次设备操作。已有操作在飞时只更新 deviceOperation（合并请求），不新开线程 ——
   否则频繁开关会话会产生线程风暴，而每次上报都只是「把当前会话数告诉服务端」，
   最新的一次天然覆盖旧的。
*/
static void home_device_kick(HOME_STATE *state, DWORD operation, int count) {
    if (!state || !state->deviceInitialized || !state->admittedOwner.key[0]
        || state->examPage || home_agreement_withdrawal_held(state)) return;
    if (state->closing) operation &= ~(HOME_DEVICE_RECEIPTS | HOME_DEVICE_INSPECT);
    if (operation & HOME_DEVICE_REPORT) {
        /* 没有 device_id 时上报无意义（服务端无从定位设备）；查询配额仍可做。 */
        if (!state->deviceId[0]) operation &= ~HOME_DEVICE_REPORT;
        else state->deviceReportCount = cx_device_sessions_clamp(count);
    }
    if (!operation) return;
    /* Never defer/replay a zero observation after a busy worker or old ready event. */
    if ((operation & HOME_DEVICE_INSPECT) && (state->worker || state->devicePending || state->deviceOperation ||
        state->diagnosticReadyCount || state->closing || state->examPage || home_open_sessions(state))) return;
    state->deviceOperation |= operation;
    if (state->devicePending) return;
    if (!state->deviceJob) {
        state->deviceJob = (HOME_DEVICE_JOB *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(HOME_DEVICE_JOB));
        if (!state->deviceJob) { state->deviceOperation = 0; return; }
    }
    home_device_release_stop(state->deviceJob);
    ZeroMemory(state->deviceJob, sizeof(*state->deviceJob));
    CopyMemory(&state->deviceJob->owner, &state->admittedOwner, sizeof(state->admittedOwner));
    state->deviceJob->operation = state->deviceOperation;
    state->deviceJob->count = state->deviceReportCount;
    state->deviceJob->diagnosticGuard.home = state;
    state->deviceJob->diagnosticGuard.epoch = home_diagnostic_epoch(state);
    state->deviceJob->diagnosticGuard.ordinaryStatus = state->ordinaryLayout && !state->examPage && !state->closing;
    state->deviceJob->diagnosticGuard.statusGeneration = InterlockedCompareExchange(&state->statusGeneration, 0, 0);
    state->deviceOperation = 0;
    if (state->deviceJob->operation & HOME_DEVICE_RECEIPTS) {
        state->deviceJob->diagnosticGuard.stop = CreateEventW(NULL, TRUE, FALSE, NULL);
        /* No synchronous fallback when a normal close could not stop it. */
        if (!state->deviceJob->diagnosticGuard.stop)
            state->deviceJob->operation &= ~(HOME_DEVICE_RECEIPTS | HOME_DEVICE_INSPECT);
    }
    if (!(state->deviceJob->operation & (HOME_DEVICE_FETCH | HOME_DEVICE_REPORT | HOME_DEVICE_RECEIPTS))) return;
    if ((state->deviceJob->operation & HOME_DEVICE_INSPECT) && state->admittedOwner.d04Bound) {
        state->deviceJob->diagnosticGuard.observing = TRUE;
        state->deviceJob->diagnosticGuard.startedAt = GetTickCount();
        state->deviceJob->diagnosticGuard.readyGeneration = InterlockedCompareExchange(&state->readyGeneration, 0, 0);
    }
    if ((state->deviceJob->operation & HOME_DEVICE_RECEIPTS) && state->diagnosticReadyCount) {
        state->diagnosticReadyCount = home_ready_compact(state->diagnosticReady, state->diagnosticReadyCount,
            state->deviceJob->diagnosticGuard.epoch, home_diagnostic_scope(state));
        if (state->diagnosticReadyCount && state->diagnosticReady[0].heartbeatOnly && !home_ready_retry_enabled(state)) {
            ZeroMemory(state->diagnosticReady, sizeof(state->diagnosticReady));
            state->diagnosticReadyCount = 0;
        }
        if (state->diagnosticReadyCount && (!state->diagnosticReady[0].heartbeatOnly
            || (state->deviceJob->operation & HOME_DEVICE_HEARTBEAT))) {
            state->deviceJob->ready = state->diagnosticReady[0];
            state->deviceJob->diagnosticGuard.checkDeferredScope = state->deviceJob->ready.heartbeatOnly;
            state->deviceJob->diagnosticGuard.deferredScope = state->deviceJob->ready.scope;
        }
    }
    state->devicePending = TRUE;
    state->deviceWorker = CreateThread(NULL, 0, home_device_work, state, 0, NULL);
    if (!state->deviceWorker) {
        home_device_release_stop(state->deviceJob);
        state->devicePending = FALSE; state->deviceOperation = 0;
        home_device_notice(state, L"无法创建设备状态线程");
        return;
    }
    /* Only the UI thread owns the FIFO. Keep the original ready event until
       the worker exists and owns its copy, so a failed start loses nothing. */
    if (state->deviceJob->ready.instance[0]) {
        DWORD i;
        for (i = 1; i < state->diagnosticReadyCount; ++i) state->diagnosticReady[i - 1] = state->diagnosticReady[i];
        --state->diagnosticReadyCount;
        ZeroMemory(&state->diagnosticReady[state->diagnosticReadyCount], sizeof(HOME_NATIVE_READY));
        if (state->diagnosticReadyCount) state->deviceOperation |= HOME_DEVICE_RECEIPTS;
    }
}

/* 会话数变化后立即上报（四个时机统一走这里）。 */
static void home_device_report(HOME_STATE *state) {
    home_device_kick(state, HOME_DEVICE_REPORT, home_open_sessions(state));
}

/*
   同步等设备线程做完。只用于「窗口即将销毁」的那一刻（HOME_EXIT）：此时已经不能
   靠 HOME_DEVICE_DONE 回到 UI 线程，必须就地收尾，否则 count=0 永远发不出去，
   服务端会一直把崩溃前的 3 记成 3（R7 就不生效了）。
   这次最多等 12 秒；超时不接管仍在执行的 job，最后清理前仍须 join。
   诊断的停止信号独立于归零以及正在执行的普通配额／会话请求。
*/
static void home_device_wait(HOME_STATE *state) {
    if (!state || !state->deviceWorker) return;
    if (WaitForSingleObject(state->deviceWorker, 12000) == WAIT_OBJECT_0) {
        CloseHandle(state->deviceWorker);
        state->deviceWorker = NULL;
        state->devicePending = FALSE;
        state->deviceOperation = 0;
    }
}

/*
   退出前把 count=0 真正发出去（R7 的灵魂：全关必须回落到 1，那 1 个是宿主自己）。

   为什么必须同步：HOME_EXIT 紧接着 DestroyWindow，之后 HOME_DEVICE_DONE 再也
   回不到 UI 线程，异步上报必然丢失 —— 服务端会把崩溃/退出前的 N 一直记成 N。
   所以这里：先把手上的设备线程收干净，再就地同步发一次 0。
   超时上限 3 秒：等不到也不阻断退出（fail-open，与 137 一致）。
*/
static BOOL home_device_flush_exit(HOME_STATE *state) {
    WCHAR error[256];
    BOOL confirmed;
    if (!state || !state->deviceInitialized || !state->admittedOwner.device[0]) return FALSE;
    /* The worker owns the job until exit, even when its deadline elapsed. */
    home_device_stop_diagnostics(state);
    home_device_wait(state);
    if (state->deviceWorker) return FALSE;
    if (state->deviceJob) {
        home_device_release_stop(state->deviceJob);
        SecureZeroMemory(state->deviceJob, sizeof(*state->deviceJob));
        HeapFree(GetProcessHeap(), 0, state->deviceJob);
        state->deviceJob = NULL;
    }
    error[0] = 0;
    if (home_agreement_withdrawal_held(state) || state->examPage
        || !state->admittedOwner.epoch[0]) return FALSE;
    confirmed = cx_device_sessions_report(state->admittedOwner.base, state->admittedOwner.key, state->admittedOwner.device, 0, 3000, error, 256);
    if (error[0]) home_device_notice(state, error);
    return confirmed;
}

/* HOME_DEVICE_DONE：把设备线程结果搬到 UI 线程的 state 上。 */
static void home_device_settle(HOME_STATE *state) {
    HOME_DEVICE_JOB *job = state->deviceJob;
    DWORD operation = job ? job->operation : 0, queued = state->deviceOperation;
    if (state->deviceWorker) { WaitForSingleObject(state->deviceWorker, INFINITE); CloseHandle(state->deviceWorker); state->deviceWorker = NULL; }
    state->devicePending = FALSE;
    state->deviceOperation = 0;
    if (!job) { home_refresh_status(state); return; }
    if (home_agreement_withdrawal_held(state) || state->examPage) {
        home_device_release_stop(job);
        return;
    }
    if (job->retryBeforeOutbox) {
        job->retryBeforeOutbox = FALSE;
        /* A heartbeat queued before this result is not a new retry opportunity. */
        if (home_defer_ready(state, job)) queued &= ~HOME_DEVICE_HEARTBEAT;
    }
    if ((operation & HOME_DEVICE_INSPECT) && !state->worker && home_diagnostic_status_current(&job->diagnosticGuard))
        home_status(state, L"本次检查已结束；未确认的状态不视为已接收。");
    if (state->ordinaryLayout) {
        /* A quota response cannot acknowledge a heartbeat, or vice versa. */
        if (operation & HOME_DEVICE_FETCH) {
            state->deviceQuotaFailed = !job->quotaOk;
            if (job->quotaOk) state->quota = job->quota;
        }
        if (operation & HOME_DEVICE_REPORT) state->deviceReportFailed = !job->reportOk;
        if (operation & (HOME_DEVICE_FETCH | HOME_DEVICE_REPORT)) state->deviceNotice[0] = 0;
        home_refresh_status(state);
    } else {
        if (operation & HOME_DEVICE_FETCH) {
            if (job->quotaOk) {
                state->quota = job->quota;
                home_device_notice(state, L"");
            } else {
                /* Preserve the older layout's single status with its details. */
                WCHAR notice[256];
                home_copy(notice, 256, L"无法获取设备配额");
                if (job->quota.error[0]) {
                    home_append(notice, 256, L"："); home_append(notice, 256, job->quota.error);
                }
                home_device_notice(state, notice);
            }
        }
        if (operation & HOME_DEVICE_REPORT) {
            if (job->reportOk) home_device_notice(state, L"");
            else if (job->reportError[0]) {
                WCHAR notice[256];
                notice[0] = 0;
                home_append(notice, 256, L"会话数未能上报：");
                home_append(notice, 256, job->reportError);
                home_device_notice(state, notice);
            }
        }
        if (!(operation & HOME_DEVICE_FETCH)) home_refresh_status(state);
    }
    home_device_release_stop(job);
    if (queued && !state->closing) home_device_kick(state, queued, home_open_sessions(state));
}

/*
   超限提醒（R8）。

   ⚠️ 返回值只表示「用户主动选择了仍然新建」，**不表示「允许」**。调用方无论走哪条
   分支都会照常 home_begin —— 这正是 R8：**提醒，绝不拦截**。
   这个对话框没有「禁止」语义：取消只是用户放弃本次点击。

   为什么不用 MessageBoxW：默认按钮无法显式指定为「取消」以外的可测形态，
   而且 MessageBoxW 是系统模态，测试无法用 WM_COMMAND 驱动。
   自绘对话框把「默认焦点在取消」变成可断言的事实（DM_GETDEFID / BS_DEFPUSHBUTTON）。
*/
typedef struct HOME_PROMPT_STATE {
    HWND window;
    HWND text;
    HWND proceed;
    HWND cancel;
    HFONT font;
    BOOL accepted;              /* TRUE = 仍然新建 */
    int inspections;            /* 供测试观察：对话框确实起来了 */
} HOME_PROMPT_STATE;

static LRESULT CALLBACK home_prompt_proc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    HOME_PROMPT_STATE *state = (HOME_PROMPT_STATE *)GetWindowLongPtrW(window, GWLP_USERDATA);
    if (message == WM_NCCREATE) {
        CREATESTRUCTW *create = (CREATESTRUCTW *)lParam;
        state = (HOME_PROMPT_STATE *)create->lpCreateParams;
        state->window = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, (LONG_PTR)state);
        home_set_icon(window);
    }
    if (!state) return DefWindowProcW(window, message, wParam, lParam);
    if (message == WM_COMMAND) {
        switch (LOWORD(wParam)) {
        case HOME_PROMPT_PROCEED: state->accepted = TRUE; DestroyWindow(window); return 0;
        case HOME_PROMPT_CANCEL:
        case IDCANCEL: DestroyWindow(window); return 0;
        default: break;
        }
    }
    if (message == WM_CLOSE) { DestroyWindow(window); return 0; }
    return DefWindowProcW(window, message, wParam, lParam);
}

static BOOL home_prompt_register(void) {
    WNDCLASSW klass;
    ZeroMemory(&klass, sizeof(klass));
    klass.lpfnWndProc = home_prompt_proc;
    klass.hInstance = home_instance;
    klass.hIcon = home_icon();
    klass.hCursor = LoadCursorW(NULL, IDC_ARROW);
    klass.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    klass.lpszClassName = HOME_DEVICE_PROMPT_CLASS;
    return RegisterClassW(&klass) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

/* 返回 TRUE = 仍然新建。超限以外的任何情况都直接返回 TRUE（不打扰用户）。 */
static BOOL home_device_prompt_modal(HOME_STATE *state) {
    HOME_PROMPT_STATE *prompt;
    WCHAR heading[128], body[768], line[256];
    MSG message = {0};
    int got = 1;
    if (!state || !cx_device_over_limit(&state->quota)) return TRUE;
    prompt = (HOME_PROMPT_STATE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*prompt));
    if (!prompt) return TRUE; /* 分配失败按「继续」处理：绝不因为提示而挡住用户 */
    prompt->font = state->font;
    prompt->window = CreateWindowExW(WS_EX_DLGMODALFRAME, HOME_DEVICE_PROMPT_CLASS, L"设备数量已达上限",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_POPUP,
        CW_USEDEFAULT, CW_USEDEFAULT, MulDiv(520, home_dpi, 96), MulDiv(250, home_dpi, 96),
        state->window, NULL, home_instance, prompt);
    if (!prompt->window) { HeapFree(GetProcessHeap(), 0, prompt); return TRUE; }
    wsprintfW(heading, L"设备数量已达上限（%d / %d）。", state->quota.used, state->quota.limit);
    body[0] = 0;
    home_append(body, 768, L"仍可新建浏览器，但可能无法正常使用：\r\n");
    home_append(body, 768, L"搜题请求可能被拒绝，导致答题失败。\r\n\r\n");
    home_append(body, 768, L"请到网页端「我的设备」移除不用的设备。");
    line[0] = 0;
    home_append(line, 256, heading);
    home_append(line, 256, L"\r\n\r\n");
    home_append(line, 256, body);
    prompt->text = home_control(0, L"STATIC", line, WS_CHILD | WS_VISIBLE, 20, 16, 470, 140, prompt->window, 0);
    prompt->proceed = home_control(0, L"BUTTON", L"仍然新建", WS_CHILD | WS_VISIBLE, 220, 175, 130, 32, prompt->window, HOME_PROMPT_PROCEED);
    prompt->cancel = home_control(0, L"BUTTON", L"取消", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, 365, 175, 130, 32, prompt->window, HOME_PROMPT_CANCEL);
    if (prompt->font) {
        if (prompt->text) SendMessageW(prompt->text, WM_SETFONT, (WPARAM)prompt->font, TRUE);
        if (prompt->proceed) SendMessageW(prompt->proceed, WM_SETFONT, (WPARAM)prompt->font, TRUE);
        if (prompt->cancel) SendMessageW(prompt->cancel, WM_SETFONT, (WPARAM)prompt->font, TRUE);
    }
    ShowWindow(prompt->window, SW_SHOW); ShowWindow(prompt->window, SW_SHOW);
    UpdateWindow(prompt->window);
    /* 默认焦点在「取消」（危险操作不设默认）。BS_DEFPUSHBUTTON 只是视觉默认，
       键盘焦点必须显式给到 cancel，两者都做才算「默认焦点在取消」。 */
    if (prompt->cancel) SetFocus(prompt->cancel);
    EnableWindow(state->window, FALSE);
    ++prompt->inspections;
    while (IsWindow(prompt->window) && (got = GetMessageW(&message, NULL, 0, 0)) > 0) {
        if (!IsDialogMessageW(prompt->window, &message)) { TranslateMessage(&message); DispatchMessageW(&message); }
    }
    if (IsWindow(prompt->window)) DestroyWindow(prompt->window);
    if (!got) PostQuitMessage((int)message.wParam);
    EnableWindow(state->window, TRUE);
    SetForegroundWindow(state->window);
    got = prompt->accepted;
    SecureZeroMemory(prompt, sizeof(*prompt));
    HeapFree(GetProcessHeap(), 0, prompt);
    return got ? TRUE : FALSE;
}

/*
   超限提醒的统一入口：判定在上，模态在 home_device_prompt_modal。

   两个可注入点（home-tests.c 以文本 include 方式编译本文件，能直接改这两个静态变量）：
     home_device_prompt_auto_proceed = TRUE  → 等价于用户点「仍然新建」
     home_device_prompt_count               → 断言「每次点击只提醒一次」
   生产路径两者都是初值，不改变行为。
*/
static int home_device_prompt_count;
static BOOL home_device_prompt_auto_proceed;

static BOOL home_device_confirm_over_limit(HOME_STATE *state) {
    if (!state || !cx_device_over_limit(&state->quota)) return TRUE;
    ++home_device_prompt_count;
    if (home_device_prompt_auto_proceed) return TRUE;   /* 等价于用户点「仍然新建」 */
    return home_device_prompt_modal(state);
}

/*
   为一个即将启动的临时浏览器会话准备注入上下文。

   抽成函数而不是内联在 home_work 里，是为了让 home-tests.c 能直接执行这段原文
   来断言「不同会话不同 instance」—— 若测试自己去调 cx_device_instance_new，
   把这里改成固定值时用例仍会绿（假钉子，2026-11-13 t143 踩过）。
*/
static BOOL home_device_begin_injection(HOME_STATE *state, const WCHAR *confirmedId) {
    if (!state || !confirmedId || !confirmedId[0] || lstrlenW(confirmedId) >= ARRAYSIZE(state->injectDeviceId)) return FALSE;
    home_copy(state->injectDeviceId, ARRAYSIZE(state->injectDeviceId), confirmedId);
    state->injectDeviceKeys = TRUE;
    if (!cx_device_instance_new(state->injectInstance, CX_DEVICE_INSTANCE_CAP)) {
        /* 拿不到随机源时宁可不注入，也不要让多个会话共用同一个 instance
           （那会让服务端把不同会话判成同一实例）。 */
        state->injectDeviceKeys = FALSE;
        state->injectInstance[0] = 0;
        return FALSE;
    }
    return TRUE;
}

static void home_device_end_injection(HOME_STATE *state) {
    if (!state) return;
    state->injectDeviceKeys = FALSE;
    SecureZeroMemory(state->injectInstance, sizeof(state->injectInstance));
    SecureZeroMemory(state->injectDeviceId, sizeof(state->injectDeviceId));
}

static void home_session_label(const HOME_SESSION_SLOT *slot, WCHAR *line, DWORD cap) {
    WCHAR pid[24];
    line[0] = 0;
    home_append(line, cap, lstrcmpiW(slot->browser, L"edge") == 0 ? L"Edge" : L"Chrome");
    home_append(line, cap, L" 临时会话  PID ");
    wsprintfW(pid, L"%lu", (unsigned long)cx_browser_pid(slot->session));
    home_append(line, cap, pid);
    home_append(line, cap, L"  扩展版本 ");
    home_append(line, cap, slot->version);
}

static BOOL home_list_rows_match(const HOME_STATE *state, LRESULT count) {
    WCHAR label[512], shown[512]; DWORD i; LRESULT row = 0;
    for (i = 0; i < HOME_MAX_SESSIONS; ++i) {
        int length;
        if (!state->sessions[i].session) continue;
        if (row >= count || SendMessageW(state->list, LB_GETITEMDATA, row, 0) != (LRESULT)i) return FALSE;
        home_session_label(&state->sessions[i], label, ARRAYSIZE(label));
        length = lstrlenW(label);
        if (SendMessageW(state->list, LB_GETTEXTLEN, row, 0) != length ||
            SendMessageW(state->list, LB_GETTEXT, row, (LPARAM)shown) != length ||
            CompareStringOrdinal(label, length, shown, length, FALSE) != CSTR_EQUAL) return FALSE;
        ++row;
    }
    return row == count;
}

static void home_update_session_heading(HOME_STATE *state, LRESULT count) {
    const WCHAR *heading = !count && !home_open_sessions(state) ? L"暂无普通会话" : L"普通会话";
    HWND control = GetDlgItem(state->window, HOME_SESSION_HEADING);
    WCHAR current[32];
    EnableWindow(GetDlgItem(state->window, HOME_CLOSE_SESSION), count > 0 && !state->worker && !state->closing);
    if (control && GetWindowTextW(control, current, ARRAYSIZE(current)) && lstrcmpW(heading, current))
        SetWindowTextW(control, heading);
}

static void home_refresh_list(HOME_STATE *state) {
    DWORD i; WCHAR line[512]; LRESULT selected, oldSlot = LB_ERR, count;
    BOOL ordinary, restored = FALSE; HDC dc = NULL; HGDIOBJ old = NULL; int extent = 0;
    if (!state || !state->list) return;
    ordinary = state->ordinaryLayout && !state->examPage;
    if (ordinary) {
        count = SendMessageW(state->list, LB_GETCOUNT, 0, 0);
        /* The 500ms idle poll must not reset Win32's horizontal origin or top row. */
        if (home_list_rows_match(state, count)) {
            home_update_session_heading(state, count);
            return;
        }
        dc = GetDC(state->list);
        if (dc) {
            HFONT font = (HFONT)SendMessageW(state->list, WM_GETFONT, 0, 0);
            if (font) old = SelectObject(dc, font);
        }
    }
    selected = SendMessageW(state->list, LB_GETCURSEL, 0, 0);
    if (selected != LB_ERR) oldSlot = SendMessageW(state->list, LB_GETITEMDATA, selected, 0);
    SendMessageW(state->list, LB_RESETCONTENT, 0, 0);
    for (i = 0; i < HOME_MAX_SESSIONS; ++i) {
        if (state->sessions[i].session) {
            home_session_label(&state->sessions[i], line, ARRAYSIZE(line));
            if (dc) {
                SIZE size;
                if (GetTextExtentPoint32W(dc, line, lstrlenW(line), &size)) extent = max(extent, size.cx + home_px(8));
            }
            selected = SendMessageW(state->list, LB_ADDSTRING, 0, (LPARAM)line);
            if (selected != LB_ERR) {
                SendMessageW(state->list, LB_SETITEMDATA, selected, i);
                if ((LRESULT)i == oldSlot) {
                    SendMessageW(state->list, LB_SETCURSEL, selected, 0); restored = TRUE;
                }
            }
        }
    }
    count = SendMessageW(state->list, LB_GETCOUNT, 0, 0);
    if (!restored && count > 0) SendMessageW(state->list, LB_SETCURSEL, 0, 0);
    if (dc) {
        if (old) SelectObject(dc, old);
        ReleaseDC(state->list, dc);
        SendMessageW(state->list, LB_SETHORIZONTALEXTENT, extent, 0);
    }
    if (ordinary) home_update_session_heading(state, count);
}

static void home_poll_sessions(HOME_STATE *state) {
    DWORD i; BOOL running, changed = FALSE;
    WCHAR error[256];
    /* 远程自毁（TiKuHelper 2026-12-07）：窗口模式独立于 CDP 轮询；收到指令即关闭窗口，
       让宿主退出。本模式的删除目标由程序的既有自毁配置决定，这里不另开删除面。 */
    if (cx_script_lease_destroyed() && !state->closing) {
        SendMessageW(state->window, WM_CLOSE, 0, 0); return;
    }
    if (!cx_script_lease_valid() && !state->closing) {
        SendMessageW(state->window, WM_CLOSE, 0, 0); return;
    }
    if (state->worker) return;
    for (i = 0; i < HOME_MAX_SESSIONS; ++i) {
        if (!state->sessions[i].session) continue;
        error[0] = 0;
        if (!cx_browser_poll(state->sessions[i].session, &running, error, 256)) {
            if (error[0]) home_status(state, error);
        } else if (!running) {
            /* 时机 2/4（141 §5.3）：进程自己退出 → 会话数 -1 后立即上报。 */
            home_ordinary_close_channel(&state->sessions[i]);
            cx_browser_destroy(state->sessions[i].session);
            state->sessions[i].session = NULL;
            state->sessions[i].instance[0] = 0;
            changed = TRUE;
            if (error[0]) home_status(state, error);
        }
    }
    home_refresh_list(state);
    if (changed) {
        home_device_report(state);
        home_refresh_status(state);
    }
    /* 时机 5：心跳。复用本 500ms 的 poll 循环做 60 秒分频（不新开 timer）。
       心跳同时刷新配额，服务端 3 分钟收不到就把它记 0（141 §5.4）。 */
    if (state->deviceInitialized && !state->examPage && !state->closing && !home_agreement_withdrawal_held(state)) {
        DWORD now = GetTickCount();
        if (!state->heartbeatAt || now - state->heartbeatAt >= HOME_HEARTBEAT_MS) {
            state->heartbeatAt = now;
            home_device_kick(state, HOME_DEVICE_REPORT | HOME_DEVICE_FETCH | HOME_DEVICE_RECEIPTS | HOME_DEVICE_HEARTBEAT,
                home_open_sessions(state));
        }
    }
}

#include "home-agreement.inc"
#include "home-native-admission.inc"

static BOOL home_ready_same_wide(const WCHAR *a, const WCHAR *b) {
    return CompareStringOrdinal(a, -1, b, -1, FALSE) == CSTR_EQUAL;
}
static BOOL home_ready_same_ascii(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}
static BOOL home_ready_same_scope(const HA_NATIVE_OWNER *a, const HA_NATIVE_OWNER *b) {
    return a->key[0] && b->key[0] && home_ready_same_wide(a->base, b->base) && home_ready_same_wide(a->key, b->key)
        && home_ready_same_wide(a->device, b->device) && home_ready_same_wide(a->logicalDevice, b->logicalDevice)
        && home_ready_same_wide(a->proof, b->proof) && home_ready_same_ascii(a->version, b->version)
        && home_ready_same_ascii(a->hash, b->hash) && home_ready_same_ascii(a->epoch, b->epoch);
}

static BOOL home_ready_enqueue(HOME_STATE *state, const HOME_SESSION_SLOT *slot) {
    LONG epoch = home_diagnostic_epoch(state), scope = home_diagnostic_scope(state);
    HOME_NATIVE_READY *ready;
    if (state->closing || !slot->native || !slot->instance[0]
        || InterlockedCompareExchange(&slot->native->revoked, 0, 0)
        || !home_ready_same_scope(&slot->native->owner, &state->admittedOwner)
        || home_agreement_withdrawal_held(state) || !home_receipts_enabled(state, &state->admittedOwner)) return FALSE;
    state->diagnosticReadyCount = home_ready_compact(state->diagnosticReady, state->diagnosticReadyCount, epoch, scope);
    if (state->diagnosticReadyCount == ARRAYSIZE(state->diagnosticReady)) return FALSE;
    ready = &state->diagnosticReady[state->diagnosticReadyCount++];
    home_copy(ready->instance, ARRAYSIZE(ready->instance), slot->instance);
    home_copy(ready->version, ARRAYSIZE(ready->version), slot->version);
    ready->observed = state->pendingReadyAt;
    ready->epoch = epoch;
    ready->scope = scope;
    ready->heartbeatOnly = FALSE;
    return TRUE;
}

static DWORD WINAPI home_work(LPVOID context) {
    HOME_STATE *state = (HOME_STATE *)context;
    WCHAR *browserPath = NULL, *cacheDir = NULL;
    char *settings = NULL;
    BYTE *data = NULL; DWORD size = 0, settingsLength = 0, i;
    CX_BROWSER_OPTIONS options;
    CX_BROWSER_ORDINARY native;
    HOME_NATIVE_SCOPE *scope = NULL;
    BOOL forceRefresh;
    state->operationOK = FALSE; state->error[0] = 0;
    if (state->operation == HOME_AGREEMENT_REVIEW) {
        state->operationOK = home_review_agreement(state);
        goto done;
    }
    if (state->operation == HOME_SCRIPT_CHECK || state->operation == HOME_SCRIPT_RESOLVE) {
        if (state->ordinaryLayout && (!state->deviceInitialized || home_agreement_withdrawal_held(state)
            || !home_ordinary_config_matches(&state->admittedOwner, state->config)
            || !home_ordinary_owner_current(&state->admittedOwner))) {
            home_copy(state->error, 512, L"请先在多浏览器中签署当前用户协议并配置访问令牌。");
        } else if (state->operation == HOME_SCRIPT_CHECK) {
            state->operationOK = home_inspect_script(state->config, state->pendingScriptUrl, state->error, 512, NULL);
        } else if (state->examRun) {
            BOOL ready = FALSE;
            /* Pasted URLs in the ordinary home need a fresh owner-scoped
               policy response, not a prior UI status. Explicit formal launch
               entries keep their original grant and lease checks. */
            if (state->config->autoStartExam
                || (home_inspect_script(state->config, state->pendingScriptUrl, state->error, 512, &ready) && ready)) {
                CopyMemory(&state->pendingConfig, state->config, sizeof(state->pendingConfig));
                state->operationOK = cx_home_config_resolve_script(&state->pendingConfig,
                    state->pendingScriptUrl, state->error, 512);
            }
        }
        PostMessageW(state->window, HOME_OPERATION_DONE, 0, 0);
        return 0;
    }
    if (state->operation == HOME_CLOSE_SESSION || state->operation == HOME_EXIT) {
        state->operationOK = TRUE;
        for (i = 0; i < HOME_MAX_SESSIONS; ++i) {
            if (state->operation == HOME_CLOSE_SESSION && i != state->pendingSlot) continue;
            if (!state->sessions[i].session) continue;
            home_ordinary_close_channel(&state->sessions[i]);
            if (cx_browser_close(state->sessions[i].session, state->error, 512)) {
                cx_browser_destroy(state->sessions[i].session); state->sessions[i].session = NULL;
            } else state->operationOK = FALSE;
        }
        goto done;
    }
    if (state->operation == HOME_NATIVE_WITHDRAW) {
        state->operationOK = home_ordinary_withdraw(state);
        goto done;
    }
    if (state->operation == HOME_UPDATE) {
        if (state->examPage || !state->deviceInitialized || home_agreement_withdrawal_held(state)
            || !home_ordinary_config_matches(&state->admittedOwner, &state->pendingConfig)
            || !home_ordinary_owner_current(&state->admittedOwner)) {
            home_copy(state->error, 512, L"请先确认当前用户协议，再检查扩展更新。");
            goto done;
        }
    } else {
        if (!home_ordinary_device_admit(state)) goto done;
        if (state->operation == HOME_ORDINARY_ADMIT) {
            state->operationOK = TRUE;
            goto done;
        }
    }
    browserPath = (WCHAR *)HeapAlloc(GetProcessHeap(), 0, CX_HOME_EXTENSION_PATH_CAP * sizeof(WCHAR));
    cacheDir = (WCHAR *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_HOME_EXTENSION_PATH_CAP * sizeof(WCHAR));
    settings = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_OPTIONS_JSON_CAP);
    if (!browserPath || !cacheDir || !settings) goto done;
    home_copy(cacheDir, CX_HOME_EXTENSION_PATH_CAP, state->options->dataDir);
    if (cacheDir[0] && cacheDir[lstrlenW(cacheDir) - 1] != L'\\' && cacheDir[lstrlenW(cacheDir) - 1] != L'/')
        home_append(cacheDir, CX_HOME_EXTENSION_PATH_CAP, L"\\");
    home_append(cacheDir, CX_HOME_EXTENSION_PATH_CAP, L"chaoxing\\extension-cache");
    if (state->operation != HOME_UPDATE && lstrcmpiW(state->pendingBrowser, L"auto") == 0) {
        if (!home_find_default_browser(home_find_browser, state->pendingBrowser, 16,
            browserPath, CX_HOME_EXTENSION_PATH_CAP)) {
            home_copy(state->error, 512, L"未找到 Microsoft Edge 或 Google Chrome，请先安装其中一个浏览器。");
            goto done;
        }
    } else if (state->operation != HOME_UPDATE
        && !home_find_browser(state->pendingBrowser, browserPath, CX_HOME_EXTENSION_PATH_CAP)) {
        home_copy(state->error, 512, L"未找到所选浏览器，请先安装 Microsoft Edge 或 Google Chrome。"); goto done;
    }
    forceRefresh = state->operation == HOME_UPDATE;
    if (!cx_adapter_extension_fetch_cached(state->pendingConfig.adapterBaseUrl, L"edge", cacheDir,
        state->options->noDiskWrite, forceRefresh, &data, &size, state->extensionVersion, 64,
        state->error, 512)) goto done;
    if (forceRefresh ? !cx_browser_extension_verify(data, size, HOME_ORDINARY_EXTENSION_ID, state->error, 512)
        : !cx_browser_extension_verify_ordinary(data, size, HOME_ORDINARY_EXTENSION_ID, state->error, 512)) {
        if (forceRefresh) goto done;
        if (data) { HeapFree(GetProcessHeap(), 0, data); data = NULL; size = 0; }
        state->error[0] = 0;
        if (!cx_adapter_extension_fetch_cached(state->pendingConfig.adapterBaseUrl, L"edge", cacheDir,
            state->options->noDiskWrite, TRUE, &data, &size, state->extensionVersion, 64,
            state->error, 512)) goto done;
        if (!cx_browser_extension_verify_ordinary(data, size, HOME_ORDINARY_EXTENSION_ID, state->error, 512)) goto done;
    }
    if (state->operation == HOME_UPDATE) { state->operationOK = TRUE; goto done; }
    /* 注入上下文只在这里填：这就是「临时浏览器会话」那一次构造。
       考试模式（home_exam）与设置对话框的预览/校验都走 home_build_settings，
       但它们不会置 injectDeviceKeys，所以天然不带设备两键（红线 2）。
       实例标识每次点击都新生成 —— 不同会话一定不同值（141 §4.3）。 */
    if (ha_cancelled(state) || !home_device_begin_injection(state, state->pendingOwner.device)) goto done;
    if (!home_build_settings(state, &state->pendingConfig, settings, CX_OPTIONS_JSON_CAP, &settingsLength, state->error, 512)) goto done;
    ZeroMemory(&options, sizeof(options)); options.browserPath = browserPath;
    options.crxData = data; options.crxSize = size; options.initialUrl = L"https://www.chaoxing.com/";
    options.settingsJsonUTF8 = settings;
    if (!cx_script_lease_valid() || ha_cancelled(state) || !home_ordinary_owner_current(&state->pendingOwner)) goto done;
    scope = (HOME_NATIVE_SCOPE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*scope));
    if (!scope || state->pendingSlot >= HOME_MAX_SESSIONS) goto done;
    scope->home = state;
    CopyMemory(&scope->owner, &state->pendingOwner, sizeof(scope->owner));
    if (!cx_ordinary_channel_open(state->injectInstance, HOME_ORDINARY_EXTENSION_ID, state->pendingBrowser,
        home_ordinary_verify_channel, scope, &scope->channel)) {
        home_copy(state->error, ARRAYSIZE(state->error), L"无法启动独立的 Windows 授权通道。"); goto done;
    }
    native.hostName = cx_ordinary_channel_name(scope->channel);
    native.instance = state->injectInstance;
    native.attach = home_ordinary_attach_channel;
    native.context = scope->channel;
    options.ordinary = &native;
    state->operationOK = cx_browser_start(&options, &state->pendingSession, state->error, 512);
    if (state->operationOK) {
        HOME_SESSION_SLOT *slot = &state->sessions[state->pendingSlot];
        GetSystemTimeAsFileTime(&state->pendingReadyAt);
        slot->native = scope;
        scope = NULL;
        home_copy(slot->instance, ARRAYSIZE(slot->instance), state->injectInstance);
        home_copy(state->extensionVersion, ARRAYSIZE(state->extensionVersion), cx_browser_extension_version(state->pendingSession));
    }
done:
    if (scope) {
        cx_ordinary_channel_close(scope->channel);
        SecureZeroMemory(scope, sizeof(*scope));
        HeapFree(GetProcessHeap(), 0, scope);
    }
    /* 注入上下文只在本次调用内有效：任何后续（设置对话框预览、考试模式）
       都不得意外带上设备两键。 */
    home_device_end_injection(state);
    if (settings) { SecureZeroMemory(settings, CX_OPTIONS_JSON_CAP); HeapFree(GetProcessHeap(), 0, settings); }
    if (browserPath) HeapFree(GetProcessHeap(), 0, browserPath);
    if (cacheDir) HeapFree(GetProcessHeap(), 0, cacheDir);
    if (data) HeapFree(GetProcessHeap(), 0, data);
    if (!state->operationOK && !state->error[0]) home_copy(state->error, 512, L"操作失败，无法准备浏览器会话。");
    PostMessageW(state->window, HOME_OPERATION_DONE, 0, 0); return 0;
}

/* This is presentation state, never authority to send requests. A saved
   token, a cached document or an agreement for a previous site is insufficient. */
static BOOL home_signed_here(HOME_STATE *state) {
    const HA_NATIVE_OWNER *owner = home_agreement_subject(state);
    WCHAR base[CX_HOME_ADAPTER_URL_CAP];
    return state->ordinaryLayout && !state->examPage && !state->closing
        && !home_agreement_withdrawal_held(state)
        && (owner->deviceOnly || (state->deviceInitialized && home_ordinary_config_matches(owner, state->config)))
        && ha_device(owner->logicalDevice) && ha_proof(owner->proof)
        && ha_version(owner->version) && ha_digest(owner->hash)
        && ha_valid_epoch(owner->epoch) && owner->epoch[0] != '0'
        && cx_ordinary_source_base(state->config->adapterBaseUrl, base, ARRAYSIZE(base))
        && CompareStringOrdinal(owner->base, -1, base, -1, FALSE) == CSTR_EQUAL;
}

static BOOL home_ordinary_ready(HOME_STATE *state) {
    return home_signed_here(state) && state->deviceInitialized && state->config->apiKey[0]
        && home_ordinary_config_matches(&state->admittedOwner, state->config);
}

static void home_buttons(HOME_STATE *state, BOOL enabled) {
    static const int ids[] = { HOME_ACCOUNT, HOME_GUIDE, HOME_EXAM, HOME_SCRIPT_URL, HOME_SCRIPT_CHECK, HOME_EXAM_START, HOME_EXAM_BACK };
    BOOL ordinary = state->ordinaryLayout && !state->examPage && !state->closing;
    BOOL signedHere = enabled && ordinary && home_signed_here(state);
    BOOL ready = signedHere && home_ordinary_ready(state);
    DWORD i;
    for (i = 0; i < ARRAYSIZE(ids); ++i) EnableWindow(GetDlgItem(state->window, ids[i]), enabled);
    EnableWindow(GetDlgItem(state->window, HOME_EDGE), ready);
    EnableWindow(GetDlgItem(state->window, HOME_CHROME), ready);
    EnableWindow(GetDlgItem(state->window, HOME_SEPARATE), ready);
    EnableWindow(GetDlgItem(state->window, HOME_CLOSE_SESSION), enabled && home_open_sessions(state) > 0);
    EnableWindow(GetDlgItem(state->window, HOME_SETTINGS), signedHere);
    EnableWindow(GetDlgItem(state->window, HOME_AGREEMENT_REVIEW), enabled && ordinary);
    EnableWindow(GetDlgItem(state->window, HOME_UPDATE), ready);
    EnableWindow(GetDlgItem(state->window, HOME_D04_INSPECT),
        ready && !state->options->noDiskWrite && state->admittedOwner.d04Bound);
    /* A failed withdrawal still needs an explicit way to verify or retry it. */
    EnableWindow(GetDlgItem(state->window, HOME_NATIVE_WITHDRAW),
        enabled && ordinary && home_agreement_subject(state)->epoch[0]
        && (state->agreementOwner.deviceOnly || (state->deviceInitialized && state->admittedOwner.key[0])));
}

static void home_begin(HOME_STATE *state, DWORD operation, const WCHAR *browser, const CX_HOME_CONFIG *config) {
    DWORD i; LRESULT selected;
    BOOL isNewSession;
    if (state->worker) return;
    if (operation == HOME_SCRIPT_CHECK) state->scriptCheckInvalidated = FALSE;
    InterlockedIncrement(&state->readyGeneration);
    isNewSession = operation == HOME_EDGE || operation == HOME_CHROME;
    if (isNewSession && !cx_script_lease_valid()) { SendMessageW(state->window, WM_CLOSE, 0, 0); return; }
    if (isNewSession || operation == HOME_ORDINARY_ADMIT || operation == HOME_AGREEMENT_REVIEW) {
        InterlockedExchange(&state->agreementCancelled, 0);
        ZeroMemory(&state->pendingOwner, sizeof(state->pendingOwner));
        state->pendingAdmitted = FALSE;
    }
    state->pendingSlot = HOME_MAX_SESSIONS;
    if (operation == HOME_CLOSE_SESSION) {
        selected = SendMessageW(state->list, LB_GETCURSEL, 0, 0);
        if (selected != LB_ERR) state->pendingSlot = (DWORD)SendMessageW(state->list, LB_GETITEMDATA, selected, 0);
        if (state->pendingSlot >= HOME_MAX_SESSIONS) { home_status(state, L"请先选择一个临时会话"); return; }
    } else if (isNewSession) {
        for (i = 0; i < HOME_MAX_SESSIONS; ++i) if (!state->sessions[i].session) break;
        if (i == HOME_MAX_SESSIONS) { home_status(state, L"临时会话已达到 8 个上限"); return; }
        state->pendingSlot = i;
        /*
           C5-2 / R8：超限只提醒，绝不拦截。

           ⚠️ 这里刻意写成「先提示、无论结果都往下走」：home_device_confirm_over_limit
           返回 FALSE 只代表用户自己点了取消（一次用户主动放弃），不是程序拦住了他。
           任何「if (!confirm) return;」以外的校验都不要往这里加 —— 变异 S10 会把这条
           改成拦截，scripts/device-quota.test.mjs 必须因此变红。
        */
        home_device_confirm_over_limit(state);
    }
    if (config) CopyMemory(&state->pendingConfig, config, sizeof(*config));
    home_copy(state->pendingBrowser, 16, browser); state->operation = operation;
    home_buttons(state, FALSE);
    home_status(state, operation == HOME_NATIVE_WITHDRAW ? L"正在核对本机协议同意…"
        : operation == HOME_AGREEMENT_REVIEW ? L"正在核对本机用户协议…"
        : operation == HOME_ORDINARY_ADMIT ? L"正在确认普通宿主协议与设备登记…"
        : state->ordinaryLayout && !state->examPage && operation == HOME_UPDATE ? L"正在检查扩展更新…"
        : operation == HOME_SCRIPT_CHECK ? L"正在只读检查脚本地址…"
        : operation == HOME_SCRIPT_RESOLVE ? L"正在获取脚本授权…"
        : operation == HOME_EXIT || operation == HOME_CLOSE_SESSION ? L"正在关闭并清理临时会话..." : L"正在获取浏览器扩展…");
    state->worker = CreateThread(NULL, 0, home_work, state, 0, NULL);
    if (!state->worker) { home_buttons(state, TRUE); state->closing = FALSE; home_status(state, L"无法创建工作线程"); }
    if (state->guide && !state->closing) home_guide_render(state, state->worker ? NULL : L"暂时无法开始，请重试。");
}

static void settings_copy(CX_HOME_CONFIG *out, const CX_HOME_CONFIG *in) {
    if (!out || !in) return;
    CopyMemory(out, in, sizeof(*out));
}

static void settings_set_status(SETTINGS_STATE *state, const WCHAR *text) {
    if (!state || !state->status) return;
    SetWindowTextW(state->status, text ? text : L"");
    if (state->home->ordinaryLayout) {
        settings_layout(state);
        home_reveal_control(state->window, &state->view, state->status);
    }
}

static BOOL settings_read_int(HWND control, int minimum, int maximum, int *value) {
    WCHAR text[32]; DWORD i; int parsed = 0;
    if (!control || !value || !GetWindowTextW(control, text, 32) || !text[0]) return FALSE;
    for (i = 0; text[i]; ++i) {
        if (text[i] < L'0' || text[i] > L'9') return FALSE;
        parsed = parsed * 10 + (int)(text[i] - L'0');
        if (parsed > maximum) return FALSE;
    }
    if (parsed < minimum) return FALSE;
    *value = parsed; return TRUE;
}

static BOOL settings_token_eq(const WCHAR *start, int length, const WCHAR *value) {
    int i = 0; WCHAR current;
    while (value[i] && i < length) {
        current = start[i];
        if (current >= L'a' && current <= L'z') current = (WCHAR)(current - L'a' + L'A');
        if (current != value[i]) break;
        ++i;
    }
    return i == length && value[i] == 0;
}

static BOOL settings_shortcut_valid(const WCHAR *value) {
    int i = 0, begin = 0, bases = 0, modifiers = 0, modifierMask = 0;
    if (!value || !value[0]) return FALSE;
    for (;;) {
        int end = i, k, fnum = 0, base = 0;
        while (value[end] && value[end] != L'+') ++end;
        if (end == begin) return FALSE;
        if (settings_token_eq(value + begin, end - begin, L"CTRL") ||
            settings_token_eq(value + begin, end - begin, L"ALT") ||
            settings_token_eq(value + begin, end - begin, L"SHIFT") ||
            settings_token_eq(value + begin, end - begin, L"WIN")) {
            int bit = settings_token_eq(value + begin, end - begin, L"CTRL") ? 1 :
                settings_token_eq(value + begin, end - begin, L"ALT") ? 2 :
                settings_token_eq(value + begin, end - begin, L"SHIFT") ? 4 : 8;
            if (modifierMask & bit) return FALSE;
            modifierMask |= bit; ++modifiers;
        } else {
            if (end - begin == 1 && ((value[begin] >= L'A' && value[begin] <= L'Z') ||
                (value[begin] >= L'a' && value[begin] <= L'z') ||
                (value[begin] >= L'0' && value[begin] <= L'9'))) base = 1;
            if (settings_token_eq(value + begin, end - begin, L"SPACE") ||
                settings_token_eq(value + begin, end - begin, L"ENTER") ||
                settings_token_eq(value + begin, end - begin, L"ESCAPE") ||
                settings_token_eq(value + begin, end - begin, L"TAB") ||
                settings_token_eq(value + begin, end - begin, L"INSERT") ||
                settings_token_eq(value + begin, end - begin, L"DELETE") ||
                settings_token_eq(value + begin, end - begin, L"HOME") ||
                settings_token_eq(value + begin, end - begin, L"END") ||
                settings_token_eq(value + begin, end - begin, L"PAGEUP") ||
                settings_token_eq(value + begin, end - begin, L"PAGEDOWN") ||
                settings_token_eq(value + begin, end - begin, L"ARROWUP") ||
                settings_token_eq(value + begin, end - begin, L"ARROWDOWN") ||
                settings_token_eq(value + begin, end - begin, L"ARROWLEFT") ||
                settings_token_eq(value + begin, end - begin, L"ARROWRIGHT") ||
                settings_token_eq(value + begin, end - begin, L"UP") ||
                settings_token_eq(value + begin, end - begin, L"DOWN") ||
                settings_token_eq(value + begin, end - begin, L"LEFT") ||
                settings_token_eq(value + begin, end - begin, L"RIGHT")) base = 1;
            if (end - begin >= 2 && end - begin <= 3 && (value[begin] == L'F' || value[begin] == L'f') &&
                value[begin + 1] >= L'1' && value[begin + 1] <= L'9') {
                for (k = begin + 1; k < end; ++k) {
                    if (value[k] < L'0' || value[k] > L'9') break;
                    fnum = fnum * 10 + (value[k] - L'0');
                }
                if (k == end && fnum >= 1 && fnum <= 24) base = 1;
            }
            if (!base) return FALSE;
            ++bases;
        }
        if (!value[end]) break;
        i = end + 1; begin = i;
    }
    return bases == 1 && modifiers <= 4;
}

static BOOL settings_patch_key(char *patch, DWORD cap, DWORD *at, BOOL *first, const WCHAR *key) {
    if (!*first && !home_json_append_char(patch, cap, at, ',')) return FALSE;
    *first = FALSE;
    return home_json_append_char(patch, cap, at, '"') && home_json_append_utf8(patch, cap, at, key)
        && home_json_append_char(patch, cap, at, '"') && home_json_append_char(patch, cap, at, ':');
}

static BOOL settings_patch_string(char *patch, DWORD cap, DWORD *at, BOOL *first,
    const WCHAR *key, const WCHAR *value) {
    return settings_patch_key(patch, cap, at, first, key) && home_json_append_char(patch, cap, at, '"')
        && home_json_append_utf8(patch, cap, at, value) && home_json_append_char(patch, cap, at, '"');
}

static BOOL settings_patch_bool(char *patch, DWORD cap, DWORD *at, BOOL *first,
    const WCHAR *key, BOOL value) {
    const char *text = value ? "true" : "false";
    DWORD i;
    if (!settings_patch_key(patch, cap, at, first, key)) return FALSE;
    for (i = 0; text[i]; ++i) if (!home_json_append_char(patch, cap, at, text[i])) return FALSE;
    return TRUE;
}

static BOOL settings_patch_int(char *patch, DWORD cap, DWORD *at, BOOL *first,
    const WCHAR *key, int value) {
    char text[16]; int length, i;
    if (!settings_patch_key(patch, cap, at, first, key)) return FALSE;
    length = wsprintfA(text, "%d", value);
    for (i = 0; i < length; ++i) if (!home_json_append_char(patch, cap, at, text[i])) return FALSE;
    return TRUE;
}

static BOOL settings_make_patch(SETTINGS_STATE *state, char *patch, DWORD cap, DWORD *length) {
    DWORD at = 0; BOOL first = TRUE; WCHAR answerKey[CX_OPTIONS_SHORT_CAP];
    int top, right, width, threads, countdown, retry, theme, mode, asyncMode, failureMode;
    BOOL panel, collapsed, dialog, submit, log, extension, answer, aiFallback, deepThinking, examSubmit, localCache;
    GetWindowTextW(state->answerKey, answerKey, CX_OPTIONS_SHORT_CAP);
    if (!settings_read_int(state->panelTop, 0, 10000, &top) ||
        !settings_read_int(state->panelRight, 0, 10000, &right) ||
        !settings_read_int(state->panelWidth, 320, 800, &width) ||
        !settings_read_int(state->answerThreads, 1, 4, &threads) ||
        !settings_read_int(state->answerCountdown, 0, 3600, &countdown) ||
        !settings_read_int(state->answerRetry, 0, 20, &retry)) {
        settings_set_status(state, L"数值超出范围：位置 0-10000、宽度 320-800、线程 1-4、倒计时 0-3600、重试 0-20。");
        return FALSE;
    }
    if (!settings_shortcut_valid(answerKey)) {
        settings_set_status(state, L"答题快捷键格式无效，需包含一个基础按键，可组合 Ctrl/Alt/Shift/Win。");
        return FALSE;
    }
    theme = (int)SendMessageW(state->panelTheme, CB_GETCURSEL, 0, 0);
    mode = (int)SendMessageW(state->answerMode, CB_GETCURSEL, 0, 0);
    asyncMode = (int)SendMessageW(state->asyncSearch, CB_GETCURSEL, 0, 0);
    failureMode = (int)SendMessageW(state->aiFailure, CB_GETCURSEL, 0, 0);
    if (theme < 0 || theme > 2 || mode < 0 || mode > 1 || asyncMode < 0 || asyncMode > 1 || failureMode < 0 || failureMode > 1) {
        settings_set_status(state, L"面板主题或答题模式无效。"); return FALSE;
    }
    panel = SendMessageW(state->panelEnabled, BM_GETCHECK, 0, 0) == BST_CHECKED;
    collapsed = SendMessageW(state->panelCollapsed, BM_GETCHECK, 0, 0) == BST_CHECKED;
    dialog = SendMessageW(state->answerDialog, BM_GETCHECK, 0, 0) == BST_CHECKED;
    submit = SendMessageW(state->autoSubmit, BM_GETCHECK, 0, 0) == BST_CHECKED;
    log = !state->home->options->noDiskWrite && SendMessageW(state->logEnabled, BM_GETCHECK, 0, 0) == BST_CHECKED;
    extension = SendMessageW(state->extensionEnabled, BM_GETCHECK, 0, 0) == BST_CHECKED;
    answer = SendMessageW(state->enableAnswer, BM_GETCHECK, 0, 0) == BST_CHECKED;
    aiFallback = SendMessageW(state->aiFallback, BM_GETCHECK, 0, 0) == BST_CHECKED;
    deepThinking = SendMessageW(state->deepThinking, BM_GETCHECK, 0, 0) == BST_CHECKED;
    examSubmit = SendMessageW(state->examAutoSubmit, BM_GETCHECK, 0, 0) == BST_CHECKED;
    localCache = SendMessageW(state->localCache, BM_GETCHECK, 0, 0) == BST_CHECKED;
    patch[0] = 0;
    if (!home_json_append_char(patch, cap, &at, '{') ||
        !settings_patch_bool(patch, cap, &at, &first, L"common.settings.extension-enabled", extension) ||
        !settings_patch_bool(patch, cap, &at, &first, L"cx.new.study.enableAnswer", answer) ||
        !settings_patch_bool(patch, cap, &at, &first, L"cx.new.study.enableAIFallbackAnswer", aiFallback) ||
        !settings_patch_bool(patch, cap, &at, &first, L"cx.new.study.useAsyncTikuSearch", asyncMode == 0) ||
        !settings_patch_bool(patch, cap, &at, &first, L"cx.new.study.deepThinking", deepThinking) ||
        !settings_patch_string(patch, cap, &at, &first, L"cx.new.study.aiFallbackFailureAction", failureMode == 0 ? L"pause" : L"skip") ||
        !settings_patch_bool(patch, cap, &at, &first, L"cx.new.study.enableExamAutoSubmit", examSubmit) ||
        !settings_patch_bool(patch, cap, &at, &first, L"cx.new.study.enableLocalQuestionCache", localCache) ||
        !settings_patch_bool(patch, cap, &at, &first, L"common.settings.windows-panel-enabled", panel) ||
        !settings_patch_bool(patch, cap, &at, &first, L"common.settings.windows-panel-collapsed", collapsed) ||
        !settings_patch_int(patch, cap, &at, &first, L"common.settings.windows-panel-top", top) ||
        !settings_patch_int(patch, cap, &at, &first, L"common.settings.windows-panel-right", right) ||
        !settings_patch_int(patch, cap, &at, &first, L"common.settings.windows-panel-width", width) ||
        !settings_patch_string(patch, cap, &at, &first, L"common.settings.windows-panel-theme",
            theme == 1 ? L"blue" : theme == 2 ? L"green" : L"pink") ||
        !settings_patch_string(patch, cap, &at, &first, L"common.settings.windows-answer-mode", mode == 1 ? L"manual" : L"auto") ||
        !settings_patch_string(patch, cap, &at, &first, L"common.settings.windows-answer-key", answerKey) ||
        !settings_patch_int(patch, cap, &at, &first, L"common.settings.windows-answer-threads", threads) ||
        !settings_patch_bool(patch, cap, &at, &first, L"common.settings.windows-show-answer-dialog", dialog) ||
        !settings_patch_int(patch, cap, &at, &first, L"common.settings.windows-answer-countdown", countdown) ||
        !settings_patch_int(patch, cap, &at, &first, L"common.settings.windows-answer-retry", retry) ||
        !settings_patch_bool(patch, cap, &at, &first, L"common.settings.windows-auto-submit", submit) ||
        !settings_patch_bool(patch, cap, &at, &first, L"common.settings.windows-log-enabled", log) ||
        !home_json_append_char(patch, cap, &at, '}')) return FALSE;
    *length = at; return TRUE;
}

static BOOL settings_populate(SETTINGS_STATE *state) {
    char *json; JT *tokens; DWORD length = 0; int count, value; WCHAR text[32], wide[CX_OPTIONS_SHORT_CAP];
    CX_OPTIONS *options = state->home->options; BOOL panel = options->panelEnabled, collapsed = options->panelCollapsed;
    BOOL dialog = options->showAnswerDialog, submit = options->autoSubmit, log = options->logFileEnabled && !options->noDiskWrite;
    BOOL extension = options->extensionEnabled, answer = TRUE, aiFallback = TRUE, asyncSearch = TRUE;
    BOOL deepThinking = FALSE, examSubmit = FALSE, localCache = TRUE;
    int failureMode = 0;
    int theme = state->home->ordinaryLayout
        ? (!lstrcmpiW(options->panelTheme, L"blue") ? 1 : !lstrcmpiW(options->panelTheme, L"green") ? 2 : 0)
        : -1;
    int top = options->panelTop, right = options->panelRight, width = options->panelWidth;
    int threads = options->answerThreads, countdown = options->answerCountdown, retry = options->answerRetry;
    BOOL autoMode = options->answerModeAuto; home_copy(wide, CX_OPTIONS_SHORT_CAP, options->answerKey);
    json = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_OPTIONS_JSON_CAP);
    tokens = (JT *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 8192 * sizeof(JT));
    if (json && tokens && home_build_settings(state->home, &state->value, json, CX_OPTIONS_JSON_CAP, &length, NULL, 0)) {
        count = jparse(json, (int)length, tokens, 8192);
        if (count > 0 && tokens[0].type == '{') {
#define SETTINGS_READ_BOOL(key, target) do { value = jkey(json, tokens, 0, key); if (value >= 0) (target) = jeq(json, tokens, value, "true"); } while (0)
#define SETTINGS_READ_INT(key, target) do { value = jkey(json, tokens, 0, key); if (value >= 0) (target) = jint(json, tokens, value, (target)); } while (0)
            SETTINGS_READ_BOOL("common.settings.extension-enabled", extension);
            SETTINGS_READ_BOOL("cx.new.study.enableAnswer", answer);
            SETTINGS_READ_BOOL("cx.new.study.enableAIFallbackAnswer", aiFallback);
            SETTINGS_READ_BOOL("cx.new.study.useAsyncTikuSearch", asyncSearch);
            SETTINGS_READ_BOOL("cx.new.study.deepThinking", deepThinking);
            SETTINGS_READ_BOOL("cx.new.study.enableExamAutoSubmit", examSubmit);
            SETTINGS_READ_BOOL("cx.new.study.enableLocalQuestionCache", localCache);
            SETTINGS_READ_BOOL("common.settings.windows-panel-enabled", panel);
            SETTINGS_READ_BOOL("common.settings.windows-panel-collapsed", collapsed);
            SETTINGS_READ_BOOL("common.settings.windows-show-answer-dialog", dialog);
            SETTINGS_READ_BOOL("common.settings.windows-auto-submit", submit);
            SETTINGS_READ_BOOL("common.settings.windows-log-enabled", log);
            SETTINGS_READ_INT("common.settings.windows-panel-top", top);
            SETTINGS_READ_INT("common.settings.windows-panel-right", right);
            SETTINGS_READ_INT("common.settings.windows-panel-width", width);
            SETTINGS_READ_INT("common.settings.windows-answer-threads", threads);
            SETTINGS_READ_INT("common.settings.windows-answer-countdown", countdown);
            SETTINGS_READ_INT("common.settings.windows-answer-retry", retry);
            value = jkey(json, tokens, 0, "common.settings.windows-answer-mode");
            if (value >= 0) { if (jwstr(json, tokens, value, text, 32)) autoMode = lstrcmpiW(text, L"manual") != 0; }
            value = jkey(json, tokens, 0, "common.settings.windows-answer-key");
            if (value >= 0) jwstr(json, tokens, value, wide, CX_OPTIONS_SHORT_CAP);
            value = jkey(json, tokens, 0, "common.settings.windows-panel-theme");
            if (value >= 0 && jwstr(json, tokens, value, text, 32)) {
                if (!lstrcmpiW(text, L"pink")) theme = 0;
                else if (!lstrcmpiW(text, L"blue")) theme = 1;
                else if (!lstrcmpiW(text, L"green")) theme = 2;
                else if (!state->home->ordinaryLayout) theme = 0;
            }
            value = jkey(json, tokens, 0, "cx.new.study.aiFallbackFailureAction");
            if (value >= 0 && jwstr(json, tokens, value, text, 32)) failureMode = lstrcmpiW(text, L"skip") == 0 ? 1 : 0;
#undef SETTINGS_READ_BOOL
#undef SETTINGS_READ_INT
        }
    }
    if (json) { SecureZeroMemory(json, CX_OPTIONS_JSON_CAP); HeapFree(GetProcessHeap(), 0, json); }
    if (tokens) HeapFree(GetProcessHeap(), 0, tokens);
    SendMessageW(state->panelEnabled, BM_SETCHECK, panel ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(state->panelCollapsed, BM_SETCHECK, collapsed ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(state->extensionEnabled, BM_SETCHECK, extension ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(state->enableAnswer, BM_SETCHECK, answer ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(state->aiFallback, BM_SETCHECK, aiFallback ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(state->asyncSearch, CB_SETCURSEL, asyncSearch ? 0 : 1, 0);
    SendMessageW(state->deepThinking, BM_SETCHECK, deepThinking ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(state->aiFailure, CB_SETCURSEL, failureMode, 0);
    SendMessageW(state->examAutoSubmit, BM_SETCHECK, examSubmit ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(state->localCache, BM_SETCHECK, localCache ? BST_CHECKED : BST_UNCHECKED, 0);
    wsprintfW(text, L"%d", top); SetWindowTextW(state->panelTop, text);
    wsprintfW(text, L"%d", right); SetWindowTextW(state->panelRight, text);
    wsprintfW(text, L"%d", width); SetWindowTextW(state->panelWidth, text);
    wsprintfW(text, L"%d", threads); SetWindowTextW(state->answerThreads, text);
    wsprintfW(text, L"%d", countdown); SetWindowTextW(state->answerCountdown, text);
    wsprintfW(text, L"%d", retry); SetWindowTextW(state->answerRetry, text);
    if (theme >= 0) SendMessageW(state->panelTheme, CB_SETCURSEL, theme, 0);
    SendMessageW(state->answerMode, CB_SETCURSEL, autoMode ? 0 : 1, 0);
    SetWindowTextW(state->answerKey, wide);
    SendMessageW(state->answerDialog, BM_SETCHECK, dialog ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(state->autoSubmit, BM_SETCHECK, submit ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(state->logEnabled, BM_SETCHECK, log ? BST_CHECKED : BST_UNCHECKED, 0);
    EnableWindow(state->logEnabled, !options->noDiskWrite);
    return TRUE;
}

static BOOL settings_merge_patch(HOME_STATE *home, CX_HOME_CONFIG *value, const char *patch,
    DWORD patchLength, WCHAR *error, DWORD errorCap) {
    char *buffers = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_OPTIONS_JSON_CAP * 3);
    DWORD mergedLength = 0, length = 0;
    int converted, wideLength;
    BOOL ok = FALSE;
    if (!buffers) return FALSE;
    converted = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value->settingsJson, -1,
        buffers, CX_OPTIONS_JSON_CAP, NULL, NULL);
    if (converted && cx_config_merge_settings(buffers, (DWORD)converted - 1, patch, patchLength,
        buffers + CX_OPTIONS_JSON_CAP, CX_OPTIONS_JSON_CAP, &mergedLength, error, errorCap)) {
        wideLength = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, buffers + CX_OPTIONS_JSON_CAP,
            (int)mergedLength, value->settingsJson, CX_HOME_SETTINGS_CAP - 1);
        if (wideLength <= 0 || wideLength >= CX_HOME_SETTINGS_CAP - 1)
            home_copy(error, errorCap, L"合并后的设置过长，无法保存。");
        else {
            value->settingsJson[wideLength] = 0;
            ok = home_build_settings(home, value, buffers + 2 * CX_OPTIONS_JSON_CAP, CX_OPTIONS_JSON_CAP,
                &length, error, errorCap);
        }
    }
    SecureZeroMemory(buffers, CX_OPTIONS_JSON_CAP * 3);
    HeapFree(GetProcessHeap(), 0, buffers);
    return ok;
}

static BOOL settings_read(SETTINGS_STATE *state) {
    char *patch;
    DWORD patchLength = 0;
    WCHAR error[256] = {0}; BOOL ok;
    if (state->home->ordinaryLayout && !home_signed_here(state->home)) {
        settings_set_status(state, home_unsigned);
        return FALSE;
    }
    if (state->persist) {
        WCHAR address[CX_HOME_ADAPTER_URL_CAP];
        WCHAR *token;
        if (GetWindowTextLengthW(state->baseUrl) >= CX_HOME_ADAPTER_URL_CAP ||
            GetWindowTextLengthW(state->apiKey) >= CX_HOME_API_KEY_CAP) {
            settings_set_status(state, L"服务地址或访问令牌过长。"); return FALSE;
        }
        token = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_HOME_API_KEY_CAP * sizeof(WCHAR));
        if (!token) return FALSE;
        GetWindowTextW(state->baseUrl, address, ARRAYSIZE(address));
        GetWindowTextW(state->apiKey, token, CX_HOME_API_KEY_CAP);
        if (state->home->ordinaryLayout && token[0] && !cx_ordinary_same_input(state->baseUrl, state->home->config)) {
            SecureZeroMemory(token, CX_HOME_API_KEY_CAP * sizeof(WCHAR));
            HeapFree(GetProcessHeap(), 0, token);
            settings_set_status(state, L"请先签署当前服务的用户协议。");
            return FALSE;
        }
        settings_copy(&state->value, state->home->config);
        error[0] = 0;
        ok = cx_ordinary_source_apply(&state->value, address, token[0] ? token : NULL, error, ARRAYSIZE(error));
        SecureZeroMemory(token, CX_HOME_API_KEY_CAP * sizeof(WCHAR));
        HeapFree(GetProcessHeap(), 0, token);
        if (!ok) { settings_set_status(state, error); return FALSE; }
    }
    patch = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_OPTIONS_JSON_CAP);
    if (!patch) return FALSE;
    ok = settings_make_patch(state, patch, CX_OPTIONS_JSON_CAP, &patchLength);
    if (ok) {
        ok = settings_merge_patch(state->home, &state->value, patch, patchLength, error, ARRAYSIZE(error));
        if (!ok) settings_set_status(state, error[0] ? error : L"共享设置无效");
    }
    SecureZeroMemory(patch, CX_OPTIONS_JSON_CAP);
    HeapFree(GetProcessHeap(), 0, patch);
    if (!ok) return FALSE;
    if (SendMessageW(state->browser, CB_GETCURSEL, 0, 0) == 1) home_copy(state->browserKind, 16, L"chrome");
    else home_copy(state->browserKind, 16, L"edge");
    return TRUE;
}

static LRESULT CALLBACK settings_proc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    SETTINGS_STATE *state = (SETTINGS_STATE *)GetWindowLongPtrW(window, GWLP_USERDATA);
    if (message == WM_NCCREATE) {
        CREATESTRUCTW *create = (CREATESTRUCTW *)lParam;
        state = (SETTINGS_STATE *)create->lpCreateParams;
        state->window = window; SetWindowLongPtrW(window, GWLP_USERDATA, (LONG_PTR)state);
        home_set_icon(window);
    }
    if (!state) return DefWindowProcW(window, message, wParam, lParam);
    if (state->home->ordinaryLayout) {
        if (message == WM_COMMAND && state->persist && state->apiKey && state->status &&
            LOWORD(wParam) == SETTINGS_BASE_URL && HIWORD(wParam) == EN_CHANGE) {
            BOOL same = home_signed_here(state->home) && cx_ordinary_same_input(state->baseUrl, state->home->config);
            cx_ordinary_token_field(state->apiKey, same);
            SetWindowTextW(state->status, same ? L"留空则继续使用原令牌。如需更新，请输入新令牌。"
                : L"请先签署当前服务的用户协议。");
            return 0;
        }
        if (message == WM_SIZE) { settings_layout(state); return 0; }
        if (home_scroll_message(window, &state->view, message, wParam, lParam)) return 0;
    }
    if (message == WM_COMMAND) {
        switch (LOWORD(wParam)) {
        case SETTINGS_SAVE:
            if (settings_read(state)) { state->accepted = TRUE; DestroyWindow(window); }
            return 0;
        case IDCANCEL:
        case SETTINGS_CANCEL: DestroyWindow(window); return 0;
        default: break;
        }
    }
    if (message == WM_CLOSE) { DestroyWindow(window); return 0; }
    return DefWindowProcW(window, message, wParam, lParam);
}

static BOOL settings_register(void) {
    WNDCLASSW klass;
    ZeroMemory(&klass, sizeof(klass)); klass.lpfnWndProc = settings_proc; klass.hInstance = home_instance;
    klass.hIcon = home_icon();
    klass.hCursor = LoadCursorW(NULL, IDC_ARROW); klass.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1); klass.lpszClassName = SETTINGS_CLASS;
    return RegisterClassW(&klass) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

static BOOL home_settings_dialog(HOME_STATE *home, BOOL persist, const WCHAR *browser,
                                 CX_HOME_CONFIG *out, WCHAR *browserOut, DWORD browserCap) {
    SETTINGS_STATE *state; MSG message; HWND parent = home->window; BOOL accepted; int got = 1;
    if (home->ordinaryLayout && !(persist ? home_signed_here(home) : home_ordinary_ready(home))) return FALSE;
    ZeroMemory(&message, sizeof(message));
    state = (SETTINGS_STATE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*state));
    if (!state) return FALSE;
    state->home = home; state->persist = persist; settings_copy(&state->value, home->config);
    home_copy(state->browserKind, 16, browser && browser[0] ? browser : L"edge");
    if (!settings_register()) { HeapFree(GetProcessHeap(), 0, state); return FALSE; }
    state->window = CreateWindowExW(WS_EX_DLGMODALFRAME, SETTINGS_CLASS, L"超星学习助手 - 答题与面板设置",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | (home->ordinaryLayout ? HOME_REFLOW_STYLE : 0),
        CW_USEDEFAULT, CW_USEDEFAULT, home_px(940), home_px(540), parent, NULL, home_instance, state);
    if (!state->window) { HeapFree(GetProcessHeap(), 0, state); return FALSE; }
    if (home->ordinaryLayout) home_fit_work_area(state->window, parent);
    state->font = home_default_font;
    home_control(0, L"STATIC", L"服务地址", WS_CHILD | WS_VISIBLE, 24, 24, 120, 24, state->window, SETTINGS_BASE_LABEL);
    state->baseUrl = home_control(WS_EX_CLIENTEDGE, L"EDIT", state->value.adapterBaseUrl, WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 150, 20, 760, 28, state->window, SETTINGS_BASE_URL);
    home_control(0, L"STATIC", L"访问令牌", WS_CHILD | WS_VISIBLE, 24, 64, 120, 24, state->window, SETTINGS_KEY_LABEL);
    state->apiKey = home_control(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_PASSWORD, 150, 60, 760, 28, state->window, SETTINGS_API_KEY);
    home_control(0, L"STATIC", L"单独会话浏览器", WS_CHILD | WS_VISIBLE, 24, 104, 120, 24, state->window, SETTINGS_BROWSER_LABEL);
    state->browser = home_control(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, 150, 100, 260, 120, state->window, SETTINGS_BROWSER);
    SendMessageW(state->browser, CB_ADDSTRING, 0, (LPARAM)L"Microsoft Edge"); SendMessageW(state->browser, CB_ADDSTRING, 0, (LPARAM)L"Google Chrome");
    SendMessageW(state->browser, CB_SETCURSEL, lstrcmpiW(state->browserKind, L"chrome") == 0 ? 1 : 0, 0);
    home_control(0, L"STATIC", L"扩展考试设置（与悬浮面板同步）", WS_CHILD | WS_VISIBLE, 24, 140, 360, 24, state->window, SETTINGS_EXTENSION_HEADING);
    state->extensionEnabled = home_control(0, L"BUTTON", L"启用注入/扩展", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 24, 164, 150, 26, state->window, SETTINGS_EXTENSION_ENABLED);
    state->enableAnswer = home_control(0, L"BUTTON", L"自动答题", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 184, 164, 115, 26, state->window, SETTINGS_ENABLE_ANSWER);
    state->aiFallback = home_control(0, L"BUTTON", L"AI 兜底搜题", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 309, 164, 135, 26, state->window, SETTINGS_AI_FALLBACK);
    state->deepThinking = home_control(0, L"BUTTON", L"深度思考", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 454, 164, 105, 26, state->window, SETTINGS_DEEP_THINKING);
    state->asyncSearch = home_control(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, 569, 162, 125, 90, state->window, SETTINGS_ASYNC_SEARCH);
    SendMessageW(state->asyncSearch, CB_ADDSTRING, 0, (LPARAM)L"异步搜题");
    SendMessageW(state->asyncSearch, CB_ADDSTRING, 0, (LPARAM)L"同步搜题");
    state->aiFailure = home_control(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, 704, 162, 206, 90, state->window, SETTINGS_AI_FAILURE);
    SendMessageW(state->aiFailure, CB_ADDSTRING, 0, (LPARAM)L"AI 失败后停留当前页");
    SendMessageW(state->aiFailure, CB_ADDSTRING, 0, (LPARAM)L"AI 失败后继续后续流程");
    state->examAutoSubmit = home_control(0, L"BUTTON", L"考试自动交卷", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 24, 202, 145, 26, state->window, SETTINGS_EXAM_AUTO_SUBMIT);
    state->localCache = home_control(0, L"BUTTON", L"本地题库缓存", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 184, 202, 135, 26, state->window, SETTINGS_LOCAL_CACHE);
    home_control(0, L"STATIC", L"悬浮面板", WS_CHILD | WS_VISIBLE, 24, 240, 120, 24, state->window, SETTINGS_PANEL_HEADING);
    state->panelEnabled = home_control(0, L"BUTTON", L"显示面板", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 24, 264, 130, 26, state->window, SETTINGS_PANEL_ENABLED);
    state->panelCollapsed = home_control(0, L"BUTTON", L"默认折叠", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 170, 264, 130, 26, state->window, SETTINGS_PANEL_COLLAPSED);
    home_control(0, L"STATIC", L"Top", WS_CHILD | WS_VISIBLE, 325, 266, 40, 22, state->window, SETTINGS_TOP_LABEL);
    state->panelTop = home_control(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 365, 262, 70, 27, state->window, SETTINGS_PANEL_TOP);
    home_control(0, L"STATIC", L"Right", WS_CHILD | WS_VISIBLE, 455, 266, 45, 22, state->window, SETTINGS_RIGHT_LABEL);
    state->panelRight = home_control(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 500, 262, 70, 27, state->window, SETTINGS_PANEL_RIGHT);
    home_control(0, L"STATIC", L"Width", WS_CHILD | WS_VISIBLE, 590, 266, 45, 22, state->window, SETTINGS_WIDTH_LABEL);
    state->panelWidth = home_control(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 635, 262, 70, 27, state->window, SETTINGS_PANEL_WIDTH);
    home_control(0, L"STATIC", L"主题", WS_CHILD | WS_VISIBLE, 725, 266, 35, 22, state->window, SETTINGS_THEME_LABEL);
    state->panelTheme = home_control(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, 765, 262, 145, 90, state->window, SETTINGS_PANEL_THEME);
    SendMessageW(state->panelTheme, CB_ADDSTRING, 0, (LPARAM)L"Pink");
    SendMessageW(state->panelTheme, CB_ADDSTRING, 0, (LPARAM)L"Blue");
    SendMessageW(state->panelTheme, CB_ADDSTRING, 0, (LPARAM)L"Green");
    home_control(0, L"STATIC", L"宿主答题调度", WS_CHILD | WS_VISIBLE, 24, 304, 160, 24, state->window, SETTINGS_HOST_HEADING);
    state->answerMode = home_control(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, 24, 328, 110, 90, state->window, SETTINGS_ANSWER_MODE);
    SendMessageW(state->answerMode, CB_ADDSTRING, 0, (LPARAM)L"自动答题");
    SendMessageW(state->answerMode, CB_ADDSTRING, 0, (LPARAM)L"快捷键答题");
    home_control(0, L"STATIC", L"答题快捷键", WS_CHILD | WS_VISIBLE, 155, 332, 90, 22, state->window, SETTINGS_SHORTCUT_LABEL);
    state->answerKey = home_control(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 245, 328, 210, 27, state->window, SETTINGS_ANSWER_KEY);
    home_control(0, L"STATIC", L"线程数", WS_CHILD | WS_VISIBLE, 480, 332, 60, 22, state->window, SETTINGS_THREADS_LABEL);
    state->answerThreads = home_control(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 540, 328, 54, 27, state->window, SETTINGS_ANSWER_THREADS);
    state->answerDialog = home_control(0, L"BUTTON", L"显示答题弹窗", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 615, 328, 140, 26, state->window, SETTINGS_ANSWER_DIALOG);
    state->autoSubmit = home_control(0, L"BUTTON", L"自动提交", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 770, 328, 125, 26, state->window, SETTINGS_AUTO_SUBMIT);
    home_control(0, L"STATIC", L"倒计时（秒）", WS_CHILD | WS_VISIBLE, 24, 368, 90, 22, state->window, SETTINGS_COUNTDOWN_LABEL);
    state->answerCountdown = home_control(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 115, 364, 65, 27, state->window, SETTINGS_ANSWER_COUNTDOWN);
    home_control(0, L"STATIC", L"失败重试", WS_CHILD | WS_VISIBLE, 205, 368, 70, 22, state->window, SETTINGS_RETRY_LABEL);
    state->answerRetry = home_control(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 275, 364, 65, 27, state->window, SETTINGS_ANSWER_RETRY);
    state->logEnabled = home_control(0, L"BUTTON", L"写入宿主日志", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 380, 364, 150, 26, state->window, SETTINGS_LOG_ENABLED);
    settings_populate(state);
    SendMessageW(state->baseUrl, EM_SETLIMITTEXT, CX_HOME_ADAPTER_URL_CAP, 0);
    SendMessageW(state->apiKey, EM_SETLIMITTEXT, CX_HOME_API_KEY_CAP, 0);
    if (!persist) {
        EnableWindow(state->baseUrl, FALSE);
        EnableWindow(state->apiKey, FALSE);
    }
    SendMessageW(state->answerKey, EM_SETLIMITTEXT, CX_OPTIONS_SHORT_CAP - 1, 0);
    SendMessageW(state->panelTop, EM_SETLIMITTEXT, 5, 0); SendMessageW(state->panelRight, EM_SETLIMITTEXT, 5, 0);
    SendMessageW(state->panelWidth, EM_SETLIMITTEXT, 3, 0); SendMessageW(state->answerThreads, EM_SETLIMITTEXT, 1, 0);
    SendMessageW(state->answerCountdown, EM_SETLIMITTEXT, 4, 0); SendMessageW(state->answerRetry, EM_SETLIMITTEXT, 2, 0);
    state->status = home_control(0, L"STATIC", persist
        ? L"留空则继续使用原令牌。如需更新，请输入新令牌。"
        : L"单独会话只改变此会话的浏览器和非鉴权偏好；服务地址与令牌沿用宿主公共设置。",
        WS_CHILD | WS_VISIBLE | (home->ordinaryLayout ? SS_NOPREFIX | SS_EDITCONTROL : 0), 24, 410, 886, 42, state->window, SETTINGS_STATUS);
    home_control(0, L"BUTTON", persist ? L"保存" : L"启动此会话", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, 670, 470, 110, 30, state->window, SETTINGS_SAVE);
    home_control(0, L"BUTTON", L"取消", WS_CHILD | WS_VISIBLE, 800, 470, 110, 30, state->window, SETTINGS_CANCEL);
    settings_layout(state);
    ShowWindow(state->window, SW_SHOW); ShowWindow(state->window, SW_SHOW); UpdateWindow(state->window); EnableWindow(parent, FALSE);
    while (IsWindow(state->window) && (got = GetMessageW(&message, NULL, 0, 0)) > 0) {
        home_dispatch(state->window, home->ordinaryLayout ? &state->view : NULL, &message);
    }
    if (IsWindow(state->window)) DestroyWindow(state->window);
    if (!got) PostQuitMessage((int)message.wParam);
    EnableWindow(parent, TRUE); SetForegroundWindow(parent);
    accepted = state->accepted;
    if (accepted) {
        if (persist && !out) settings_copy(home->config, &state->value);
        if (out) {
            settings_copy(out, &state->value);
            if (!persist) {
                home_copy(out->adapterBaseUrl, ARRAYSIZE(out->adapterBaseUrl), home->config->adapterBaseUrl);
                home_copy(out->apiKey, ARRAYSIZE(out->apiKey), home->config->apiKey);
            }
        }
        if (browserOut) home_copy(browserOut, browserCap, state->browserKind);
    }
    SecureZeroMemory(state, sizeof(*state)); HeapFree(GetProcessHeap(), 0, state);
    return accepted;
}

static void home_authorized_exam(void *context) {
    HOME_STATE *state=(HOME_STATE *)context;
    CX_OPTIONS *options; char *settings; DWORD length = 0;
    if (!state->examRun) return;
    if (!cx_script_lease_valid()) { SendMessageW(state->window, WM_CLOSE, 0, 0); return; }
    options = (CX_OPTIONS *)HeapAlloc(GetProcessHeap(), 0, sizeof(*options));
    settings = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_OPTIONS_JSON_CAP);
    if (!options || !settings) goto done;
    state->error[0] = 0;
    if (!home_build_settings(state, state->config, settings, CX_OPTIONS_JSON_CAP, &length, state->error, 512)) {
        home_status(state, state->error); goto done;
    }
    CopyMemory(options, state->options, sizeof(*options));
    if (length >= 2) {
        if (!home_apply_typed_settings(options, settings, length,
            state->error, 512)) { home_status(state, state->error); goto done; }
    }
    if (state->closing || !cx_script_lease_valid()) goto done;
    ShowWindow(state->window, SW_HIDE);
    state->examRun(options, state->error, 512);
    if (options->selfDestructCompleted) {
        /* The assistant is leaving; the exam process remains independent. */
        SendMessageW(state->window, WM_CLOSE, 0, 0);
        goto done;
    }
    home_status(state, state->error[0] ? state->error : L"考试客户端流程已返回");
    ShowWindow(state->window, SW_SHOW); SetForegroundWindow(state->window);
done:
    if (settings) { SecureZeroMemory(settings, CX_OPTIONS_JSON_CAP); HeapFree(GetProcessHeap(), 0, settings); }
    if (options) { SecureZeroMemory(options, sizeof(*options)); HeapFree(GetProcessHeap(), 0, options); }
}

static void home_exam(HOME_STATE *state) {
    if (!state || !state->config || !state->examRun) return;
    if (!cx_script_lease_current_grant(&state->config->verifiedExam) ||
        !cx_grant_dispatch(&state->config->verifiedExam, state->config->adapterBaseUrl, state->config->apiKey, state->config->scriptIdentity,
                           home_authorized_exam, state)) {
        home_status(state, L"需要有效的脚本短期访问令牌，请填写已签收协议的脚本指令。");
        SetFocus(GetDlgItem(state->window, HOME_SCRIPT_URL));
    }
}

static void home_reset_title(HOME_STATE *state) {
    state->titleClicks = 0;
}

/* The heading expands a menu item only. No navigation or authorization is
   performed by a click sequence, and its state belongs to this HWND only. */
static void home_title_click(HOME_STATE *state, DWORD now) {
    HWND window = state->window;
    if (!state->ordinaryLayout || state->examPage || state->worker || state->closing
        || state->editingSource || GetDlgItem(window, HOME_EXAM)) return;
    if (now - state->titleClickStart > HOME_TITLE_INTERVAL) state->titleClicks = 0;
    if (!state->titleClicks) state->titleClickStart = now;
    if (++state->titleClicks < HOME_TITLE_CLICKS) return;
    home_reset_title(state);
    if (home_control(0, L"BUTTON", L"考试客户端", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, window, HOME_EXAM)) {
        home_layout_main(state);
        home_reveal_control(window, &state->view, GetDlgItem(window, HOME_EXAM));
    }
}

static BOOL home_edit_source(HOME_STATE *state, BOOL sourceDialog) {
    CX_HOME_CONFIG *candidate;
    BOOL accepted, different, removed, applied = FALSE;
    WCHAR error[256] = {0};
    if (!state->ordinaryLayout || state->examPage || state->closing || state->editingSource
        || state->worker || cx_script_lease_active()) return FALSE;
    if (!sourceDialog && !home_signed_here(state)) return FALSE;
    if (home_open_sessions(state)) {
        home_status(state, L"请先关闭普通会话，再修改设置。"); return FALSE;
    }
    if (state->devicePending) {
        home_status(state, L"正在核对设备与诊断回执，请稍后修改设置。"); return FALSE;
    }
    candidate = HeapAlloc(GetProcessHeap(), 0, sizeof(*candidate));
    if (!candidate) {
        home_status(state, L"无法打开服务设置。");
        if (state->guide) home_guide_render(state, L"无法打开服务设置。");
        return FALSE;
    }
    settings_copy(candidate, state->config);
    state->editingSource = TRUE;
    accepted = sourceDialog ? cx_account_window(state->guide ? state->guide : state->window, candidate, home_signed_here(state))
        : home_settings_dialog(state, TRUE, L"edge", candidate, NULL, 0);
    state->editingSource = FALSE;
    if (!accepted || state->closing || state->devicePending || state->worker) goto done;
    different = CompareStringOrdinal(state->config->adapterBaseUrl, -1, candidate->adapterBaseUrl, -1, FALSE) != CSTR_EQUAL;
    /* Removing the in-process token never depends on a writable preferences file. */
    removed = sourceDialog && !different && state->config->apiKey[0] && !candidate->apiKey[0];
    if (!removed && (sourceDialog || different) && !cx_ordinary_source_save(state->options, candidate, error, ARRAYSIZE(error))) {
        home_status(state, error[0] ? error : L"地址保存失败，原设置未变。");
        if (state->guide) home_guide_render(state, L"保存失败，原设置未变。请检查本机配置目录。");
        goto done;
    }
    if (different) {
        WCHAR previous[CX_HOME_ADAPTER_URL_CAP];
        if (!cx_ordinary_source_base(state->config->adapterBaseUrl, previous, ARRAYSIZE(previous)) ||
            CompareStringOrdinal(previous, -1, candidate->adapterBaseUrl, -1, FALSE) != CSTR_EQUAL) {
            SecureZeroMemory(&state->agreementOwner, sizeof(state->agreementOwner));
            ha_free_record(state->agreementMemory);
            state->agreementMemory = NULL;
            SecureZeroMemory(state->agreementMemoryScope, sizeof(state->agreementMemoryScope));
            InterlockedExchange(&state->agreementWithdrawalHold, 0);
        }
    }
    if (removed || (state->admittedOwner.key[0] && !home_ordinary_config_matches(&state->admittedOwner, candidate))) {
        state->diagnosticReadyCount = 0;
        if (!state->options->noDiskWrite && !state->options->executionModeMemory) home_diagnostic_revoke(state);
        SecureZeroMemory(&state->admittedOwner, sizeof(state->admittedOwner));
        SecureZeroMemory(state->deviceId, sizeof(state->deviceId));
        ZeroMemory(&state->quota, sizeof(state->quota));
        home_clear_ordinary_device_notices(state);
        state->deviceInitialized = FALSE;
    }
    settings_copy(state->config, candidate);
    applied = TRUE;
    if (removed) {
        home_status(state, L"已删除本次运行的访问令牌，网站上的令牌未撤销。");
    } else if (!candidate->apiKey[0] && !sourceDialog && !different) {
        home_status(state, L"设置已更新。");
    } else if (!candidate->apiKey[0]) {
        home_status(state, state->options->noDiskWrite || state->options->executionModeMemory ? L"服务地址已应用，仅本次运行有效。"
            : L"服务地址已保存。");
    } else if (state->deviceInitialized) home_status(state, L"设置已更新。");
    if (home_signed_here(state)) home_initialize_device(state);
    else {
        home_buttons(state, TRUE);
        home_refresh_status(state);
    }
done:
    cx_home_config_clear(candidate);
    HeapFree(GetProcessHeap(), 0, candidate);
    return applied;
}

#include "home-setup-guide.inc"

static LRESULT CALLBACK home_proc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    HOME_STATE *state = (HOME_STATE *)GetWindowLongPtrW(window, GWLP_USERDATA);
    if (message == WM_NCCREATE) {
        CREATESTRUCTW *create = (CREATESTRUCTW *)lParam; state = (HOME_STATE *)create->lpCreateParams;
        state->window = window; SetWindowLongPtrW(window, GWLP_USERDATA, (LONG_PTR)state); home_set_icon(window);
    }
    if (!state) return DefWindowProcW(window, message, wParam, lParam);
    if (state->ordinaryLayout && !state->examPage) {
        if (state->guide && message == WM_COMMAND && LOWORD(wParam) != HOME_EXIT) return 0;
        if (message == WM_COMMAND && LOWORD(wParam) == HOME_TITLE && lParam
            && (HWND)lParam == GetDlgItem(window, HOME_TITLE)
            && (HIWORD(wParam) == STN_CLICKED || HIWORD(wParam) == STN_DBLCLK)) {
            home_title_click(state, GetTickCount());
            return 0;
        }
        if (message == WM_COMMAND || message == WM_LBUTTONDOWN || (message == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE)
            || (message == WM_TIMER && GetTickCount() - state->titleClickStart > HOME_TITLE_INTERVAL))
            home_reset_title(state);
        if (state->editingSource && (message == WM_TIMER || message == WM_COMMAND)) return 0;
        if (message == WM_SIZE) { home_layout_main(state); return 0; }
        if (home_scroll_message(window, &state->view, message, wParam, lParam)) return 0;
    }
    if (message == HOME_OPERATION_DONE) {
        if (state->worker) { WaitForSingleObject(state->worker, INFINITE); CloseHandle(state->worker); state->worker = NULL; }
        if (state->operation == HOME_SCRIPT_CHECK || state->operation == HOME_SCRIPT_RESOLVE) {
            home_buttons(state, TRUE);
            if (state->operation == HOME_SCRIPT_CHECK) {
                BOOL current = !state->closing && home_script_check_matches_input(state);
                SecureZeroMemory(state->pendingScriptUrl, sizeof(state->pendingScriptUrl));
                if (!current) {
                    state->operationOK = FALSE;
                    SecureZeroMemory(state->error, sizeof(state->error));
                }
                if (state->closing) {
                    if (state->examRun) home_begin(state, HOME_EXIT, NULL, NULL);
                    else DestroyWindow(window);
                } else {
                    home_status(state, current ? state->error : home_script_recheck_notice);
                    state->scriptInspectionShown = current;
                }
                return 0;
            }
            if (state->operationOK && !state->closing) {
                CopyMemory(state->config, &state->pendingConfig, sizeof(*state->config));
                home_copy(state->resolvedScriptUrl, CX_HOME_ADAPTER_URL_CAP, state->pendingScriptUrl);
            }
            SecureZeroMemory(state->pendingScriptUrl, sizeof(state->pendingScriptUrl));
            cx_home_config_clear(&state->pendingConfig);
            home_status(state, state->operationOK ? L"脚本授权已就绪，可以启动考试客户端。" : state->error);
            if (state->operationOK && !state->closing) home_exam(state);
            if (state->closing) home_begin(state, HOME_EXIT, NULL, NULL);
            return 0;
        }
        /* A new or unconfirmed document invalidates the previous business
           authorization. The device receipt itself cannot replace it. */
        if (state->operation == HOME_AGREEMENT_REVIEW && state->deviceInitialized
            && (!state->operationOK || !home_ready_same_scope(&state->admittedOwner, &state->pendingOwner))) {
            state->deviceInitialized = FALSE;
            state->diagnosticReadyCount = 0;
            InterlockedIncrement(&state->diagnosticScope);
            InterlockedIncrement(&state->statusGeneration);
            ZeroMemory(&state->quota, sizeof(state->quota));
            home_clear_ordinary_device_notices(state);
        }
        if (state->pendingOwner.deviceOnly && state->pendingOwner.epoch[0]) {
            CopyMemory(&state->agreementOwner, &state->pendingOwner, sizeof(state->agreementOwner));
            SecureZeroMemory(state->agreementOwner.key, sizeof(state->agreementOwner.key));
        } else if (state->operation == HOME_AGREEMENT_REVIEW || state->pendingAdmitted
            || (!state->operationOK && !lstrcmpW(state->error, home_unsigned))) {
            SecureZeroMemory(&state->agreementOwner, sizeof(state->agreementOwner));
        }
        if (state->pendingAdmitted) {
            BOOL scopeChanged = !home_ordinary_same_owner(&state->admittedOwner, &state->pendingOwner);
            if (scopeChanged) {
                ZeroMemory(&state->quota, sizeof(state->quota));
                home_clear_ordinary_device_notices(state);
            }
            if (!home_ready_same_scope(&state->admittedOwner, &state->pendingOwner))
                InterlockedIncrement(&state->diagnosticScope);
            CopyMemory(&state->admittedOwner, &state->pendingOwner, sizeof(state->admittedOwner));
            home_copy(state->deviceId, ARRAYSIZE(state->deviceId), state->admittedOwner.device);
            state->deviceInitialized = TRUE; state->pendingAdmitted = FALSE;
        }
        SecureZeroMemory(&state->pendingOwner, sizeof(state->pendingOwner));
        if (state->operation == HOME_ORDINARY_ADMIT && state->operationOK && !state->closing)
            home_device_kick(state, HOME_DEVICE_FETCH | HOME_DEVICE_RECEIPTS, 0);
        if (state->pendingSession) {
            InterlockedIncrement(&state->readyGeneration);
            state->sessions[state->pendingSlot].session = state->pendingSession;
            home_copy(state->sessions[state->pendingSlot].browser, 16, state->pendingBrowser); state->pendingSession = NULL;
            home_copy(state->sessions[state->pendingSlot].version, 64, state->extensionVersion);
            /* 时机 1（141 §5.3）：cx_browser_start 成功 → 会话数 +1，立即上报。
               只有真拿到 session 才计数，失败路径不虚增。 */
            if (home_ready_enqueue(state, &state->sessions[state->pendingSlot])) {
                home_device_kick(state, HOME_DEVICE_REPORT | HOME_DEVICE_RECEIPTS, home_open_sessions(state));
            } else home_device_report(state);
            ZeroMemory(&state->pendingReadyAt, sizeof(state->pendingReadyAt));
        }
        if (state->operation == HOME_NATIVE_WITHDRAW && home_agreement_withdrawal_held(state)) {
            if (state->operationOK) {
                SecureZeroMemory(&state->agreementOwner, sizeof(state->agreementOwner));
                state->admittedOwner.epoch[0] = 0;
            }
            state->deviceInitialized = FALSE;
            state->diagnosticReadyCount = 0;
            state->deviceOperation = 0;
            ZeroMemory(&state->quota, sizeof(state->quota));
            home_clear_ordinary_device_notices(state);
            home_refresh_status(state);
        }
        cx_home_config_clear(&state->pendingConfig); home_buttons(state, TRUE); home_refresh_list(state);
        if (!state->operationOK) {
            if (state->operation == HOME_AGREEMENT_REVIEW || state->operation == HOME_ORDINARY_ADMIT)
                home_refresh_status(state);
            home_status(state, state->ordinaryLayout && !state->examPage && state->operation == HOME_UPDATE
                ? L"扩展更新检查失败；请检查连接后重试。" : state->error);
            if (state->guide) home_guide_after_work(state, FALSE);
            if (state->closing && state->operation != HOME_EXIT) home_begin(state, HOME_EXIT, NULL, NULL);
            else state->closing = FALSE;
            return 0;
        }
        /* 时机 3（141 §5.3）：主动关闭单个会话成功 → 会话数 -1，立即上报。 */
        if (state->operation == HOME_CLOSE_SESSION) home_device_report(state);
        /* 时机 4（141 §5.3）：退出全部 → 归 0，且必须真的发出去（R7 回落）。
           HOME_EXIT 会销毁窗口，之后无法再走 HOME_DEVICE_DONE，所以同步发。 */
        if (state->operation == HOME_EXIT) {
            state->exitDeviceCountConfirmed = home_device_flush_exit(state);
            KillTimer(window, HOME_TIMER); DestroyWindow(window); return 0;
        }
        if (state->operation == HOME_UPDATE) {
            home_copy(state->error, 512, L"已校验在线扩展 "); home_append(state->error, 512, state->extensionVersion);
            home_append(state->error, 512, L"；新会话将获取当前发布版本。"); home_status(state, state->error);
        } else home_status(state, state->operation == HOME_NATIVE_WITHDRAW ? L"已撤回本机对当前用户协议的同意。"
            : state->operation == HOME_CLOSE_SESSION ? L"已关闭并清理临时会话"
            : state->operation == HOME_AGREEMENT_REVIEW ? L"本机已签署当前用户协议。"
            : state->operation == HOME_ORDINARY_ADMIT ? L"访问令牌和设备已验证，可以新建会话。"
            : L"临时会话已启动；关闭浏览器窗口后资料会自动清理");
        home_refresh_status(state);
        if (state->guide) home_guide_after_work(state, TRUE);
        if (state->closing) home_begin(state, HOME_EXIT, NULL, NULL);
        else if (state->operation == HOME_AGREEMENT_REVIEW && !state->deviceInitialized && state->config->apiKey[0])
            home_initialize_device(state);
        return 0;
    }
    if (message == WM_TIMER) { home_poll_sessions(state); return 0; }
    if (message == HOME_DEVICE_DONE) {
        home_device_settle(state);
        if (state->guide && !state->worker && !state->editingSource) home_guide_render(state, NULL);
        return 0;
    }
    if (message == WM_COMMAND && LOWORD(wParam) == HOME_SCRIPT_URL && HIWORD(wParam) == EN_CHANGE &&
        lParam && (HWND)lParam == GetDlgItem(window, HOME_SCRIPT_URL)) {
        if (!state->closing) {
            BOOL checking = state->worker && state->operation == HOME_SCRIPT_CHECK;
            if (checking) state->scriptCheckInvalidated = TRUE;
            if (checking || state->scriptInspectionShown) home_status(state, home_script_recheck_notice);
        }
        return 0;
    }
    if (message == WM_COMMAND && HIWORD(wParam) == BN_CLICKED) {
        CX_HOME_CONFIG *separate; WCHAR browser[16];
        if (state->worker && LOWORD(wParam) != HOME_EXIT) return 0;
        if (state->ordinaryLayout && (LOWORD(wParam) == HOME_EDGE || LOWORD(wParam) == HOME_CHROME
            || LOWORD(wParam) == HOME_SEPARATE || LOWORD(wParam) == HOME_UPDATE) && !home_ordinary_ready(state))
            return 0;
        if (LOWORD(wParam) != HOME_D04_INSPECT) InterlockedIncrement(&state->readyGeneration);
        switch (LOWORD(wParam)) {
        case HOME_SCRIPT_CHECK:
            if (state->closing || (state->examRun && !state->examPage)) return 0;
            if (!home_read_pending_script(state)) return 0;
            if (!state->pendingScriptUrl[0]) { home_status(state, L"请填写脚本 URL 或题库生成的命令。"); return 0; }
            home_begin(state, HOME_SCRIPT_CHECK, NULL, NULL);
            if (!state->worker) SecureZeroMemory(state->pendingScriptUrl, sizeof(state->pendingScriptUrl));
            return 0;
        case HOME_EDGE: home_begin(state, HOME_EDGE, L"auto", state->config); return 0;
        case HOME_CHROME: home_begin(state, HOME_CHROME, L"chrome", state->config); return 0;
        case HOME_UPDATE:
            if (!state->deviceInitialized || state->examPage || home_agreement_withdrawal_held(state)) {
                home_status(state, L"请先确认当前用户协议，再检查扩展更新。"); return 0;
            }
            home_begin(state, HOME_UPDATE, NULL, state->config); return 0;
        case HOME_SEPARATE:
            separate = (CX_HOME_CONFIG *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*separate));
            if (!separate) return 0;
            if (home_settings_dialog(state, FALSE, L"edge", separate, browser, 16)) home_begin(state,
                lstrcmpiW(browser, L"chrome") == 0 ? HOME_CHROME : HOME_EDGE, browser, separate);
            cx_home_config_clear(separate); HeapFree(GetProcessHeap(), 0, separate);
            return 0;
        case HOME_CLOSE_SESSION: home_begin(state, HOME_CLOSE_SESSION, NULL, NULL); return 0;
        case HOME_D04_INSPECT:
            if (!lParam || (HWND)lParam != GetDlgItem(window, HOME_D04_INSPECT) || HIWORD(wParam) != BN_CLICKED ||
                !state->ordinaryLayout || state->examPage || state->closing || state->options->noDiskWrite ||
                !state->deviceInitialized || !state->admittedOwner.d04Bound || home_agreement_withdrawal_held(state) ||
                !cx_ordinary_receipts_local_enabled(state->options->dataDir)) return 0;
            if (state->worker || state->devicePending || state->deviceOperation || state->diagnosticReadyCount || home_open_sessions(state)) {
                home_status(state, L"宿主正在使用中，本次不判断未产生。"); return 0;
            }
            home_status(state, L"正在检查本宿主的诊断状态；证据不足时不报零。");
            home_device_kick(state, HOME_DEVICE_INSPECT | HOME_DEVICE_RECEIPTS, 0); return 0;
        case HOME_AGREEMENT_REVIEW:
            if (!lParam || (HWND)lParam != GetDlgItem(window, HOME_AGREEMENT_REVIEW)
                || !state->ordinaryLayout || state->examPage || state->closing) return 0;
            home_begin(state, HOME_AGREEMENT_REVIEW, NULL, state->config);
            return 0;
        case HOME_NATIVE_WITHDRAW:
            if (!lParam || (HWND)lParam != GetDlgItem(window, HOME_NATIVE_WITHDRAW)
                || !state->ordinaryLayout || state->examPage || state->closing) return 0;
            home_begin(state, HOME_NATIVE_WITHDRAW, NULL, state->config); return 0;
        case HOME_GUIDE:
            if (lParam && (HWND)lParam == GetDlgItem(window, HOME_GUIDE)) home_guide_open(state);
            return 0;
        case HOME_SETTINGS:
        case HOME_ACCOUNT:
            home_edit_source(state, LOWORD(wParam) == HOME_ACCOUNT);
            return 0;
        case HOME_EXAM:
            if (!state->ordinaryLayout || state->examPage || state->closing || !lParam ||
                (HWND)lParam != GetDlgItem(window, HOME_EXAM)) return 0;
            if (home_open_sessions(state)) home_status(state, L"请先关闭普通会话。");
            else home_show_exam(state);
            return 0;
        case HOME_EXAM_BACK: home_show_main(state); return 0;
        case HOME_EXAM_START:
            if (!state->examRun || !state->examPage || state->closing) return 0;
            if (!home_read_pending_script(state)) return 0;
            if (state->pendingScriptUrl[0] && (lstrcmpW(state->pendingScriptUrl, state->resolvedScriptUrl)
                || !cx_script_lease_active() || !cx_script_lease_valid())) {
                home_begin(state, HOME_SCRIPT_RESOLVE, NULL, NULL);
                if (!state->worker) SecureZeroMemory(state->pendingScriptUrl, sizeof(state->pendingScriptUrl));
            } else {
                SecureZeroMemory(state->pendingScriptUrl, sizeof(state->pendingScriptUrl));
                home_exam(state);
            }
            return 0;
        case HOME_EXIT: SendMessageW(window, WM_CLOSE, 0, 0); return 0;
        default: break;
        }
    }
    if (message == WM_CLOSE) {
        if (state->guide) DestroyWindow(state->guide);
        home_device_stop_diagnostics(state);
        InterlockedIncrement(&state->statusGeneration);
        InterlockedIncrement(&state->readyGeneration);
        InterlockedExchange(&state->agreementCancelled, 1);
        if (!state->examRun) {
            state->closing = TRUE;
            if (state->worker) home_status(state, L"检查结束后将关闭窗口…");
            else DestroyWindow(window);
            return 0;
        }
        if (!state->closing) {
            state->endLeaseOnClose = !state->worker && state->config->verifiedExam.token[0] && IsWindowVisible(window)
                && cx_script_lease_active() && cx_script_lease_valid();
            if (!state->endLeaseOnClose) cx_script_lease_cancel();
        }
        state->closing = TRUE;
        if (state->worker) home_status(state, L"正在等待当前操作结束，随后关闭并清理所有临时会话...");
        else home_begin(state, HOME_EXIT, NULL, NULL);
        return 0;
    }
    if (message == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(window, message, wParam, lParam);
}

static BOOL home_register_class(void) {
    WNDCLASSW klass; ZeroMemory(&klass, sizeof(klass)); klass.lpfnWndProc = home_proc; klass.hInstance = home_instance;
    klass.hIcon = home_icon();
    klass.hCursor = LoadCursorW(NULL, IDC_ARROW); klass.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1); klass.lpszClassName = HOME_CLASS;
    return RegisterClassW(&klass) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

static void home_script_controls(HWND window, int y) {
    HWND url;
    home_control(0, L"STATIC", L"脚本 URL / 命令", WS_CHILD | WS_VISIBLE, 24, y + 5, 131, 25, window, 0);
    url = home_control(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_PASSWORD | ES_AUTOHSCROLL,
        158, y, 512, 30, window, HOME_SCRIPT_URL);
    /* Keep one over-limit character so a capped edit/paste cannot become a
       silently truncated, otherwise valid script address. */
    SendMessageW(url, EM_SETLIMITTEXT, CX_HOME_ADAPTER_URL_CAP, 0);
    home_control(0, L"BUTTON", L"检查脚本地址", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 680, y, 124, 30, window, HOME_SCRIPT_CHECK);
}

static BOOL CALLBACK home_hide_main_control(HWND child, LPARAM unused) {
    (void)unused; SetPropW(child, L"CXPlusMainControl", (HANDLE)1); ShowWindow(child, SW_HIDE); return TRUE;
}
static BOOL CALLBACK home_restore_main_control(HWND child, LPARAM unused) {
    (void)unused;
    if (RemovePropW(child, L"CXPlusMainControl")) ShowWindow(child, SW_SHOW);
    else DestroyWindow(child);
    return TRUE;
}
static void home_initialize_device(HOME_STATE *state) {
    if (!state || !state->ordinaryLayout || state->worker || state->examPage) return;
    home_buttons(state, TRUE);
    if (state->deviceInitialized) return;
    if (state->config->apiKey[0] && !home_agreement_withdrawal_held(state)
        && !ha_memory_only(state) && !cx_script_lease_active())
        home_begin(state, HOME_ORDINARY_ADMIT, NULL, state->config);
    else home_refresh_status(state);
}

static void home_show_exam(HOME_STATE *state) {
    if (!state || state->examPage) return;
    InterlockedIncrement(&state->statusGeneration);
    state->mainStatus = state->status;
    EnumChildWindows(state->window, home_hide_main_control, 0); state->examPage = TRUE;
    /* Keep the pre-existing fixed frame for the separate exam page. */
    if (state->ordinaryLayout) {
        GetWindowRect(state->window, &state->ordinaryBounds);
        SetWindowLongW(state->window, GWL_STYLE, GetWindowLongW(state->window, GWL_STYLE) & ~HOME_REFLOW_STYLE);
        SetWindowPos(state->window, NULL, 0, 0, home_px(840), home_px(572),
            SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
    SetWindowTextW(state->window, L"考试客户端 · 脚本授权");
    home_control(0, L"STATIC", L"考试客户端", WS_CHILD | WS_VISIBLE, 24, 20, 700, 32, state->window, 0);
    home_control(0, L"STATIC", L"检查地址不会启动客户端；填入脚本后点击启动才会按正式流程获取授权。", WS_CHILD | WS_VISIBLE, 24, 56, 780, 28, state->window, 0);
    home_script_controls(state->window, 96);
    state->status = home_control(0, L"STATIC", cx_script_lease_active()
        ? L"当前脚本授权仍有效；长短命令共用本次运行会话。"
        : L"请填写已签收协议的脚本指令，取得短期访问令牌后方可启动。", WS_CHILD | WS_VISIBLE, 24, 142, 780, 72, state->window, HOME_EXAM_STATUS);
    home_control(0, L"BUTTON", L"启动考试客户端", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 24, 230, 160, 34, state->window, HOME_EXAM_START);
    home_control(0, L"BUTTON", L"返回多浏览器", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 200, 230, 140, 34, state->window, HOME_EXAM_BACK);
    home_control(0, L"STATIC", L"诊断回传按创建脚本时签收的协议和管理员策略自动执行，不包含题目、答案或页面内容。",
        WS_CHILD | WS_VISIBLE | SS_NOPREFIX, 24, 278, 780, 50, state->window, 0);
    SetDlgItemTextW(state->window, HOME_SCRIPT_URL, state->config->diagnosticScriptInput[0]
        ? state->config->diagnosticScriptInput : state->resolvedScriptUrl);
    SecureZeroMemory(state->config->diagnosticScriptInput, sizeof(state->config->diagnosticScriptInput));
}
static void home_show_main(HOME_STATE *state) {
    if (!state || !state->examPage) return;
    state->scriptInspectionShown = FALSE;
    EnumChildWindows(state->window, home_restore_main_control, 0); state->examPage = FALSE;
    state->status = state->mainStatus; SetWindowTextW(state->window, L"超星学习助手");
    if (state->ordinaryLayout) {
        RECT bounds = state->ordinaryBounds;
        SetWindowLongW(state->window, GWL_STYLE, GetWindowLongW(state->window, GWL_STYLE) | HOME_REFLOW_STYLE);
        SetWindowPos(state->window, NULL, bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top,
            SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        home_fit_work_area(state->window, NULL);
        home_layout_main(state);
    }
    home_initialize_device(state);
    home_refresh_list(state); home_refresh_status(state);
}

BOOL cx_home_run(CX_OPTIONS *options, CX_HOME_CONFIG *config,
                 CX_HOME_EXAM_RUN examRun, WCHAR *error, DWORD errorCap) {
    HOME_STATE *state; MSG message; HWND window; int got = 1;
    HDC screen; HMODULE user32; WCHAR dpiText[16]; DWORD dpiLength, dpiOverride = 0, i;
    typedef UINT (WINAPI *HOME_GET_DPI)(void);
    HOME_GET_DPI getDpi;
    if (!options || !config) return FALSE;
    state = (HOME_STATE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*state));
    if (!state) return FALSE;
    state->options = options; state->config = config; state->examRun = examRun;
    state->ordinaryLayout = examRun && !config->examTestPage && !config->autoStartExam && !cx_script_lease_active();
    home_instance = GetModuleHandleW(NULL);
    user32 = GetModuleHandleW(L"user32.dll"); getDpi = (HOME_GET_DPI)GetProcAddress(user32, "GetDpiForSystem");
    home_dpi = getDpi ? getDpi() : 0;
    if (!home_dpi) { screen = GetDC(NULL); home_dpi = screen ? GetDeviceCaps(screen, LOGPIXELSX) : 96; if (screen) ReleaseDC(NULL, screen); }
    dpiLength = GetEnvironmentVariableW(L"CXPLUS_NATIVE_UI_DPI", dpiText, 16);
    if (dpiLength && dpiLength < 16) {
        for (i = 0; i < dpiLength && dpiText[i] >= L'0' && dpiText[i] <= L'9'; ++i) dpiOverride = dpiOverride * 10 + dpiText[i] - L'0';
        if (i == dpiLength && dpiOverride >= 96 && dpiOverride <= 480) home_dpi = dpiOverride;
    }
    home_default_font = CreateFontW(-MulDiv(14, home_dpi, 96), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    if (!home_register_class() || !home_prompt_register()) {
        if (error && errorCap) lstrcpynW(error, L"无法注册原生主页窗口", (int)errorCap);
        if (home_default_font) DeleteObject(home_default_font); HeapFree(GetProcessHeap(), 0, state); return FALSE;
    }
    window = CreateWindowExW(0, HOME_CLASS, examRun ? L"超星学习助手" : L"考试客户端 · 脚本地址测试",
        HOME_FIXED_STYLE | (state->ordinaryLayout ? HOME_REFLOW_STYLE : 0),
        CW_USEDEFAULT, CW_USEDEFAULT, home_px(840), home_px(examRun ? 572 : 220), NULL, NULL, home_instance, state);
    if (!window) {
        if (error && errorCap) lstrcpynW(error, L"无法创建原生主页窗口", (int)errorCap);
        if (home_default_font) DeleteObject(home_default_font); HeapFree(GetProcessHeap(), 0, state); return FALSE;
    }
    state->font = home_default_font;
    if (!examRun) {
        home_control(0, L"STATIC", L"粘贴题库生成的脚本 URL 或 PowerShell 命令，检查地址是否可用。", WS_CHILD | WS_VISIBLE, 24, 20, 780, 28, window, 0);
        home_script_controls(window, 56);
        state->status = home_control(0, L"STATIC", L"测试不启动客户端，也不消耗脚本使用次数。", WS_CHILD | WS_VISIBLE, 24, 100, 780, 52, window, HOME_STATUS);
        SetDlgItemTextW(window, HOME_SCRIPT_URL, config->diagnosticScriptInput);
        SecureZeroMemory(config->diagnosticScriptInput, sizeof(config->diagnosticScriptInput));
        ShowWindow(window, SW_SHOW); ShowWindow(window, SW_SHOW); UpdateWindow(window);
        SetFocus(GetDlgItem(window, HOME_SCRIPT_URL));
        if (GetWindowTextLengthW(GetDlgItem(window, HOME_SCRIPT_URL)))
            PostMessageW(window, WM_COMMAND, MAKEWPARAM(HOME_SCRIPT_CHECK, BN_CLICKED), 0);
        goto message_loop;
    }
    if (state->ordinaryLayout) {
        (void)cx_ordinary_source_load(options, config);
        /* An invalid startup credential must not trigger enrollment or be
           forwarded to the service selected by the ordinary home. */
        if (config->apiKey[0] && !cx_ordinary_personal_token(config->apiKey))
            SecureZeroMemory(config->apiKey, sizeof(config->apiKey));
        home_fit_work_area(window, NULL);
    }
    home_control(0, L"STATIC", L"超星学习助手", WS_CHILD | WS_VISIBLE | SS_NOTIFY, 24, 20, 300, 34, window, HOME_TITLE);
    home_control(0, L"STATIC", state->ordinaryLayout ? L"普通会话" : L"创建互相隔离的浏览器临时会话，也可打开考试客户端。",
        WS_CHILD | WS_VISIBLE, 24, 52, 700, 24, window, HOME_SESSION_HEADING);
    state->list = home_control(WS_EX_CLIENTEDGE, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | LBS_NOTIFY | WS_VSCROLL |
        (state->ordinaryLayout ? WS_HSCROLL : 0), 24, 88, 780, 230, window, HOME_SESSION_LIST);
    state->status = home_control(0, L"STATIC", L"关闭会话后会自动清理临时资料。",
        WS_CHILD | WS_VISIBLE | (state->ordinaryLayout ? SS_NOPREFIX | SS_EDITCONTROL : 0), 24, 330, 780, 55, window, HOME_STATUS);
    if (state->ordinaryLayout)
        home_control(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_NOPREFIX | SS_EDITCONTROL, 0, 0, 0, 0, window, HOME_DEVICE);
    home_control(0, L"BUTTON", L"新会话（Edge优先）", WS_CHILD | WS_VISIBLE, 24, 395, 150, 32, window, HOME_EDGE);
    home_control(0, L"BUTTON", L"单独配置会话", WS_CHILD | WS_VISIBLE, 182, 395, 120, 32, window, HOME_SEPARATE);
    home_control(0, L"BUTTON", L"关闭选中会话", WS_CHILD | WS_VISIBLE, 310, 395, 120, 32, window, HOME_CLOSE_SESSION);
    home_control(0, L"BUTTON", L"答题与面板设置", WS_CHILD | WS_VISIBLE, 438, 395, 100, 32, window, HOME_SETTINGS);
    home_control(0, L"BUTTON", L"退出", WS_CHILD | WS_VISIBLE, 650, 395, 52, 32, window, HOME_EXIT);
    home_control(0, L"BUTTON", L"服务与令牌", WS_CHILD | WS_VISIBLE, 24, 435, 150, 30, window, HOME_ACCOUNT);
    home_control(0, L"BUTTON", L"检查扩展更新", WS_CHILD | WS_VISIBLE, 185, 435, 150, 30, window, HOME_UPDATE);
    if (!options->noDiskWrite && !config->examTestPage && options->dataDir[0]
        && GetFileAttributesW(options->dataDir) == INVALID_FILE_ATTRIBUTES)
        (void)CreateDirectoryW(options->dataDir, NULL);
    if (state->ordinaryLayout) home_control(0, L"BUTTON", L"打开设置向导",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP, 0, 0, 0, 0, window, HOME_GUIDE);
    if (state->ordinaryLayout && CX_D04_PROVIDER_ORIGIN[0]) home_control(0, L"BUTTON", L"检查本宿主诊断状态",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_DISABLED, 0, 0, 0, 0, window, HOME_D04_INSPECT);
    if (state->ordinaryLayout) home_control(0, L"BUTTON", L"查看用户协议",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_DISABLED, 0, 0, 0, 0, window, HOME_AGREEMENT_REVIEW);
    if (state->ordinaryLayout) home_control(0, L"BUTTON", L"撤回本机协议同意",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_DISABLED, 0, 0, 0, 0, window, HOME_NATIVE_WITHDRAW);
    if (config->examTestPage) home_show_exam(state);
    home_layout_main(state);
    ShowWindow(window, SW_SHOW); ShowWindow(window, SW_SHOW); UpdateWindow(window); SetTimer(window, HOME_TIMER, 500, NULL);
    if (config->autoStartExam) PostMessageW(window, WM_COMMAND, MAKEWPARAM(HOME_EXAM_START, BN_CLICKED), 0);
    home_refresh_list(state);
    /* Start the agreement flow before enabling ordinary network actions. */
    home_buttons(state, TRUE);
    if (state->ordinaryLayout && !options->quiet && !options->silentScenario) home_guide_open(state);
    if (!config->examTestPage && !state->guide) home_initialize_device(state);
    else if (state->guide) home_refresh_status(state);
message_loop:
    while ((got = GetMessageW(&message, NULL, 0, 0)) > 0) {
        if (state->guide && (message.hwnd == state->guide || IsChild(state->guide, message.hwnd)))
            home_dispatch(state->guide, NULL, &message);
        else home_dispatch(window, state->ordinaryLayout && !state->examPage ? &state->view : NULL, &message);
    }
    home_device_stop_diagnostics(state);
    if (state->worker) { WaitForSingleObject(state->worker, INFINITE); CloseHandle(state->worker); state->worker = NULL; }
    if (state->guide) DestroyWindow(state->guide);
    /* Only retry count=0 if shutdown did not get the endpoint's empty 204. */
    if (examRun && !state->exitDeviceCountConfirmed) (void)home_device_flush_exit(state);
    if (state->deviceWorker) { WaitForSingleObject(state->deviceWorker, INFINITE); CloseHandle(state->deviceWorker); state->deviceWorker = NULL; }
    if (state->deviceJob) { home_device_release_stop(state->deviceJob); SecureZeroMemory(state->deviceJob, sizeof(*state->deviceJob)); HeapFree(GetProcessHeap(), 0, state->deviceJob); state->deviceJob = NULL; }
    for (i = 0; i < HOME_MAX_SESSIONS; ++i) {
        home_ordinary_close_channel(&state->sessions[i]);
        if (state->sessions[i].session) cx_browser_destroy(state->sessions[i].session);
    }
    if (state->pendingSession) cx_browser_destroy(state->pendingSession);
    if (IsWindow(window)) DestroyWindow(window);
    if (home_default_font) DeleteObject(home_default_font); home_default_font = NULL;
    if (examRun) {
        if (got == 0 && state->endLeaseOnClose) (void)cx_script_lease_end(&config->verifiedExam);
        else cx_script_lease_stop();
    }
    ha_free_record(state->agreementMemory);
    SecureZeroMemory(state, sizeof(*state)); HeapFree(GetProcessHeap(), 0, state);
    cx_home_config_clear(config);
    if (got < 0) { if (error && errorCap) lstrcpynW(error, L"主页消息循环失败", (int)errorCap); return FALSE; }
    return TRUE;
}
