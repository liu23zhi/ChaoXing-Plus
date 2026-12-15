#ifndef CX_NATIVE_DEVICE_QUOTA_H
#define CX_NATIVE_DEVICE_QUOTA_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

/*
   设备槽位（141 号文档 §5 / §8、R5-R8）。

   槽位口径（服务端）：used = Σ max(1, session_count)
     - 浏览器 profile（session_count=0）        -> 占 1
     - exe 宿主启动但没开会话（session_count=0） -> 占 1（R5）
     - exe 开 N 个临时会话                      -> 占 N（R6）
     - exe 全关（session_count=0）              -> 回落到 1（R7）

   本模块只做三件事：生成/沿用 device_id、查询配额、上报会话数。
   **不参与任何拦截判定** —— R8 要求「槽位占满仍允许新建浏览器，只提醒」，
   是否弹提醒由 home.c 的界面层决定，本模块只如实给出 over_limit 事实。
*/

#define CX_DEVICE_ID_CAP 64
#define CX_DEVICE_INSTANCE_CAP 64
#define CX_DEVICE_LIMIT_SOURCE_CAP 32

/*
   chrome.storage.local 的键名。必须与扩展侧（src/runtime/device-identity.ts）
   完全一致，否则注入到 chrome.storage 的值扩展读不到。
   两者都以字面量写在这里/测试里，改名字会让 scripts/device-quota.test.mjs 立刻变红。
*/
#define CX_DEVICE_ID_KEY "common.settings.device-id"
#define CX_DEVICE_INSTANCE_KEY "common.settings.device-instance"

typedef struct CX_DEVICE_QUOTA {
    BOOL known;                 /* FALSE = 还没取到过配额（fail-open，不得据此拦截） */
    int limit;                  /* 生效上限，0 = 不限 */
    int used;                   /* Saturated only for comparisons with the 32-bit limit. */
    WCHAR largeUsed[20];        /* Exact service total if it exceeds INT_MAX. */
    int available;              /* max(0, limit - used)；limit=0 时为 -1（不限） */
    WCHAR limitSource[CX_DEVICE_LIMIT_SOURCE_CAP];
    WCHAR error[256];           /* 最近一次失败原因；成功时清空 */
} CX_DEVICE_QUOTA;

/* RFC 4122 version 4，小写带连字符（36 字符 + NUL）。 */
BOOL cx_device_uuid_v4(WCHAR *out, DWORD cap);

/* 读取宿主共享配置里的 device_id；缺失则生成并写回。
   noDiskWrite 为 TRUE 时只在内存里给一个 id，绝不落盘（与 --no-disk-write 约定一致）。
   落盘走 cx_config_patch_file（config-store.c），即宿主既有的唯一配置写入路径。 */
BOOL cx_device_id_ensure(const WCHAR *configPath, BOOL noDiskWrite,
    WCHAR *out, DWORD cap, WCHAR *error, DWORD errorCap);

/* Pending is private recovery state, never a confirmed device ID or permission. */
#define CX_DEVICE_ADMISSION_PENDING_KEY "nativeDeviceAdmissionPending"
#define CX_DEVICE_ADMISSION_CONFIRMED_KEY "nativeDeviceAdmissionConfirmed"

typedef enum CX_DEVICE_HOST_MODE {
    CX_DEVICE_HOST_ORDINARY = 1,
    CX_DEVICE_HOST_SCRIPT = 2
} CX_DEVICE_HOST_MODE;

/* A trusted native verifier must check the current agreement for this exact
   candidate, account and configured service. Do not use page/local display
   state as authority. Called under the config lock; must not reenter it. */
#define CX_DEVICE_HOST_CONSENT_REQUIRED 1
typedef BOOL (*CX_DEVICE_HOST_CONSENT)(const WCHAR *candidate, void *context);

/* The admission engine stores a subject digest, never the private proof or bearer.
   Only the native host can supply the live verifier/first-party transport. */
#define CX_DEVICE_HOST_D04 1
#define CX_DEVICE_D04_INSTANCE_PIN 1
typedef enum CX_D04_ROUTE { CX_D04_NONE, CX_D04_REQUIRED, CX_D04_DENY } CX_D04_ROUTE;
typedef struct CX_DEVICE_D04_PIN { WCHAR subject[65], epoch[17]; } CX_DEVICE_D04_PIN;
struct CX_ADAPTER_REPLY;
typedef struct CX_DEVICE_D04_OPS {
    CX_D04_ROUTE (*select)(const WCHAR *device, const WCHAR *instance, void *context, CX_DEVICE_D04_PIN *pin);
    BOOL (*post)(const WCHAR *device, const WCHAR *instance, const CX_DEVICE_D04_PIN *pin, const char *json,
        void *context, struct CX_ADAPTER_REPLY *reply);
} CX_DEVICE_D04_OPS;
BOOL cx_device_host_d04_restore(const WCHAR *configPath, const WCHAR *base, const WCHAR *key,
    const WCHAR *device, const CX_DEVICE_D04_OPS *ops, void *context, BOOL explicitlyReaccepted, BOOL allowPost);

/* Read the private local marker for this scope. Not an authorization: callers
   must revalidate the current binding and agreement and never auto-register on failure. */
BOOL cx_device_host_confirmed(const WCHAR *configPath, const WCHAR *baseUrl, const WCHAR *ordinaryApiKey,
    WCHAR *id, DWORD cap);

/* Stable local candidate for ordinary agreement review without an API key.
   Not evidence of binding, admission or consent. Never call from the locked
   admission callback: that callback already receives its exact candidate. */
BOOL cx_device_host_agreement_id(const WCHAR *configPath, WCHAR *out, DWORD cap);
/* Read only. An empty result denotes a fresh profile, FALSE an unreadable one. */
BOOL cx_device_host_read_agreement_id(const WCHAR *configPath, WCHAR *out, DWORD cap);

/* Explicit ordinary-host admission.
   TRUE only after candidate consent, a matched server receipt and atomic
   local promotion. A rotated candidate needs its own consent; it does not
   inherit the prior candidate's result. FALSE leaves publishedId untouched.
   No verifier, diskless or script mode exits before file or HTTP activity. */
BOOL cx_device_host_admit(const WCHAR *configPath, const WCHAR *baseUrl,
    const WCHAR *ordinaryApiKey, CX_DEVICE_HOST_MODE mode, BOOL noDiskWrite,
    DWORD timeoutMs, CX_DEVICE_HOST_CONSENT verifyConsent, void *consentContext, const CX_DEVICE_D04_OPS *d04,
    WCHAR *publishedId, DWORD cap, WCHAR *error, DWORD errorCap);

/* 每个浏览器会话一个新的实例标识（141 §4.3：不持久化，用于区分「同 id 不同实例」）。 */
BOOL cx_device_instance_new(WCHAR *out, DWORD cap);

/* Pure path calculation. Explicit --config wins. Otherwise use the same
   <data-dir>\chaoxing root as the other ordinary host preferences. */
BOOL cx_device_config_path(const WCHAR *configPath, const WCHAR *dataDir,
    WCHAR *out, DWORD cap);

/* A read-only lookup may use the complete old profile directly and never
   creates directories, files or locks. A writable lookup imports only
   recognized legacy device files without replacing any different data. */
BOOL cx_device_resolve_config_path(const WCHAR *configPath, const WCHAR *dataDir,
    BOOL readOnly, WCHAR *out, DWORD cap);

/* 会话数与服务端单个设备的非负 INT 字段一致。 */
int cx_device_sessions_clamp(int count);

/* 解析 GET /api/user/device-quota 的响应体。成功时 quota->known = TRUE。 */
BOOL cx_device_quota_parse(const char *body, DWORD length, CX_DEVICE_QUOTA *quota);

typedef BOOL (*CX_DEVICE_PROBE)(const WCHAR *base, const WCHAR *auth, const WCHAR *device,
    BOOL quota, struct CX_ADAPTER_REPLY *reply);

/* GET /api/user/device-quota（Bearer <adapter key>）。
   FALSE 时 quota->error 给出可显示的原因；调用方必须 fail-open。 */
BOOL cx_device_quota_fetch(const WCHAR *baseUrl, const WCHAR *apiKey,
    const WCHAR *deviceId, CX_DEVICE_PROBE probe, CX_DEVICE_QUOTA *quota);

/* POST /api/user/device-sessions { deviceId, count }。失败不阻断本地操作。 */
BOOL cx_device_sessions_report(const WCHAR *baseUrl, const WCHAR *apiKey,
    const WCHAR *deviceId, int count, DWORD timeoutMs, WCHAR *error, DWORD errorCap);

/* R8 的唯一判据：已取到配额、上限有限、且已用满。
   只表示「该提醒」，绝不表示「要拦截」。 */
BOOL cx_device_over_limit(const CX_DEVICE_QUOTA *quota);

/* Only display fixed labels for trusted source values, including on denial. */
const WCHAR *cx_device_limit_label(const CX_DEVICE_QUOTA *quota);
void cx_device_limit_notice(const CX_DEVICE_QUOTA *quota, BOOL sessions, WCHAR *out, DWORD cap);

/* 首页状态栏文案（141 §8.1）：
   设备已用：X / Y　当前客户端占用：Z 个 */
BOOL cx_device_status_text(const CX_DEVICE_QUOTA *quota, int openSessions,
    WCHAR *out, DWORD cap);

#endif
