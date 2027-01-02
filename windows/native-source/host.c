#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <winsock2.h>
#include "options.h"
#include "discovery.h"
#include "process.h"
#include "net.h"
#include "json.h"
#include "assets.h"
#include "session.h"
#include "selection.h"
#include "audit.h"
#include "crash-log-util.h"
#include "silent.h"
#include "purge.h"
#include "wipe.h"
#include "config-store.h"
#include "diagnostics.h"
#include "elevation.h"
#include "dpi.h"
#include "home.h"
#include "aux-device-sn.h"
#include "adapter-account.h"
#include "script-lease.h"
#include "resource.h"
#include "ordinary-channel.inc"

/* 前置声明：定义在文件后部，早期调用点需要原型，避免隐式声明（C4013）。 */
static BOOL h_same(const WCHAR *a, const WCHAR *b);
static BOOL h_run(CX_OPTIONS *options, WCHAR *error, DWORD errorCap);
static BOOL h_append_bytes(char *out, DWORD cap, DWORD *at, const char *text, DWORD length);
static BOOL h_json_quote(char *out, DWORD cap, DWORD *at, const char *text, DWORD length);
static BOOL h_build_page_config(const CX_OPTIONS *options, const char *style, DWORD styleLength,
                                char **expression, DWORD *expressionLength, WCHAR *error, DWORD errorCap);

#define HOST_PATH_CAP 32768
#define HOST_ERROR_CAP 512
#define HOST_EXIT_INCOMPLETE_RESTART 5
#define HOST_URL_CAP 2048
#define HOST_SOURCE_CAP (8UL * 1024UL * 1024UL)
#define HOST_COMMAND_CAP (8UL * 1024UL * 1024UL)
#define HOST_EVAL_SOURCE_CAP ((HOST_COMMAND_CAP - 1024UL) / 6UL)
#define HOST_REPLY_TOKENS 8192
#define HOST_MAX_PAGES 16
#define HOST_DIAGNOSTIC_JSON_CAP 65536
#define HOST_UI_HISTORY_CAP 100
#define HOST_UI_EXPRESSION_CAP 24576

typedef struct H_NATIVE_PAGE {
    char id[128];
    char url[HOST_URL_CAP];
    char websocket[HOST_URL_CAP];
    NET_WS *ws;
    CX_SESSION *state;
    DWORD nextId;
    DWORD ensureAt;
    DWORD ensureStage;
    DWORD retryAt;
    BOOL ensurePending;
    BOOL seen;
    BOOL openedBefore;
    BOOL uiReady;
    int uiContext;
    DWORD uiEpoch, uiDelivered, uiRetryAt;
    /* t89：bundle 落地哨兵的重试状态。bundle ACK 只代表源码已送达，
       不代表它执行完；ACK 后立刻探一次必然探不到（实测 13ms–1.77s 就失败，
       而超时是 120000ms）。所以改成「延迟首探 + 有限次重探」。 */
    DWORD bundleProbeAt;   /* 下次允许探测的时刻；0 = 还没排期 */
    DWORD bundleProbeCount; /* 已经探测过几次 */
    /* t95：bundle ACK 时的 contextId —— 探针必须**定向到当初注入 bundle 的那个 frame**。
       0 = 未知（退化到默认执行上下文，与 t95 之前的旧行为一致）。
       为什么必须记：主 frame 不一定是被注入 bundle 的 frame。实测（v4.3.0.4-2）bundle
       同时注入了 about:blank 与 passport2.chaoxing.com/login 等多个 frame，而
       `__CX_WIN_BUNDLE_LOADED__` 只在被注入的那个 frame 里为 true。
       在默认上下文里读它必然是 undefined ⇒ bundleInPage 误报 false
       （用户截图证明面板其实已经显示，即 bundle 确实执行了）。 */
    int bundleContextId;
    CX_SESSION_STATS reported;
} H_NATIVE_PAGE;

/* 先声明后使用：host-session.inc 在后面才包含，避免隐式 int 声明（C4013/C4211）。 */
static BOOL h_send_command(H_NATIVE_PAGE *page, const char *method, const char *params,
                           char **reply, DWORD *replyLength, WCHAR *error, DWORD errorCap);
static void h_hide_injected_panels(H_NATIVE_PAGE *pages);

typedef struct H_UI_ENTRY {
    DWORD sequence, elapsed;
    const char *level, *code;
} H_UI_ENTRY;
static H_UI_ENTRY h_ui_entries[HOST_UI_HISTORY_CAP];
static DWORD h_ui_count, h_ui_head, h_ui_sequence, h_ui_started, h_ui_epoch;
static BOOL h_ui_active, h_ui_sending;
static char h_ui_expression[HOST_UI_EXPRESSION_CAP];
static JT h_ui_tokens[HOST_REPLY_TOKENS];

static H_NATIVE_PAGE *h_current_page;
static CX_SESSION_TASK h_current_task;
static BOOL h_task_pending;
static int h_current_context;
static DWORD h_command_timeout = 10000;
/* 最近一次 requireTrue 求值的三态结果。
   t89：这里以前是一个 BOOL h_last_eval_rejected，把三种完全不同的情形压成两态，
   导致「我没问到」被记成「页面说没跑」——正是在 CI 上观察到
   bundleInPage=false 且 bundleSentinelRejected=false 却仍然红的那条路径的来源。
   三态语义：
     EVAL_CONFIRMED    页面回了应答且值为 true    → 成功
     EVAL_REJECTED     页面**明确**回了 false/抛异常/非 boolean 值
                       → 可以判定「页面说没跑」，允许升级为失败
     EVAL_UNCONFIRMED  没拿到有效应答（超时/断连/取消/JSON 解析失败/应答缺 result）
                       → 只能说「我没问到」，**不允许**当成页面否定 */
typedef enum H_EVAL_STATE {
    H_EVAL_UNCONFIRMED = 0,
    H_EVAL_CONFIRMED,
    H_EVAL_REJECTED
} H_EVAL_STATE;
static H_EVAL_STATE h_last_eval_state = H_EVAL_UNCONFIRMED;
static DWORD h_client_pid, h_started, h_duration;
static HANDLE h_client_handle = NULL;
static DWORD h_bundles_completed;
static const char *h_active_stage = "初始化";
static DWORD h_last_client_exit_code = 0;
static BOOL h_last_client_exit_known = FALSE;
static BOOL h_client_exit_diagnosed = FALSE;
static BOOL h_client_alive_at_stop = FALSE;
static DWORD h_tree_crashed_seen = 0;
static DWORD h_last_health_check_at = 0;
static DWORD h_last_client_handles = 0;
static DWORD h_last_client_ws_mb = 0;
static char h_exit_attribution[160];
static char h_last_critical_event[24];
static char h_last_critical_msg[224];
static DWORD h_last_critical_at = 0;
static DWORD h_run_log_last_urgent_tick = 0;
static volatile LONG h_crash_filter_entered = 0;
static volatile LONG h_ctrl_signal_logged = 0;
static int h_exit_code;
static CX_AUDIT *h_audit;
static CX_DIAGNOSTICS *h_diagnostics;
static BOOL h_diagnostics_sampled;
static CX_AUDIT_REPORT h_report;
static BOOL h_capture_console;
static BOOL h_debug_mode;
static BOOL h_quiet;
static BOOL h_needs_elevation;
static BOOL h_default_gui;
/* --open-local-client <choose|auto|common>: the six local shortcuts select a
   local CXExam.exe and then start it through the normal injected host path.
   Panel visibility follows the loaded panel settings (default: shown). */
enum { H_LOCAL_OPEN_NONE = 0, H_LOCAL_OPEN_CHOOSE, H_LOCAL_OPEN_AUTO, H_LOCAL_OPEN_COMMON };
static int h_local_open_mode = H_LOCAL_OPEN_NONE;
static BOOL h_local_open_debug = FALSE;
static void h_capture_window_diagnostics(void);
typedef struct H_CONFIG H_CONFIG;
static H_CONFIG *h_config;
static char h_instance[64] = "native";
static void h_config_queue(const char *json, DWORD length);
static const char *h_config_json(DWORD *length);
static BOOL h_config_enabled(const CX_OPTIONS *options);

/* Keep the large fixed-size option/path buffers out of the 1 MiB Windows
   thread stack.  The native host deliberately has no CRT startup, so this
   static storage is also deterministic across the x86/x64 launch paths. */
static CX_OPTIONS h_base_options;
static CX_OPTIONS h_cli_options;
static CX_OPTIONS h_config_options;
static CX_OPTIONS h_json_options;
static CX_OPTIONS h_audit_options;
static WCHAR h_main_error[HOST_ERROR_CAP];
static WCHAR h_exe_path[HOST_PATH_CAP];
static char h_settings[CX_OPTIONS_JSON_CAP];
static WCHAR h_selected_path[HOST_PATH_CAP];
static WCHAR h_scan_cache_path[CX_OPTIONS_PATH_CAP + 64];
static WCHAR h_script_bootstrap_b64[CX_OPTIONS_JSON_CAP * 2];
static char h_script_bootstrap_json[CX_OPTIONS_JSON_CAP + 1];
static BOOL h_script_bootstrap_present;
/* 提权重启时需要把尚未消费的一次性票据与参数快照交给管理员子进程。 */
static WCHAR h_script_bootstrap_reexport[CX_OPTIONS_JSON_CAP * 2];
static WCHAR h_script_bootstrap_pipe[128];
/* 静默脚本会话延后激活：一次性票据只在客户端真的启动成功之后才消费。
   740 提权重启和启动失败都不该吃掉一次性资格，也不该把票据变成不可转交的已消费票据。 */
static BOOL h_script_session_pending;
static CX_OPTIONS *h_script_session_options;
static struct CX_HOME_CONFIG *h_script_session_config;
static BOOL h_exam_test;
static WCHAR h_script_test_input[CX_HOME_ADAPTER_URL_CAP];
/* Artifacts created by this run, captured so --no-retain-data can remove only
   the files this process wrote; pre-existing user data stays untouched. */
static WCHAR h_created_log_path[HOST_PATH_CAP];
static WCHAR h_created_report_path[HOST_PATH_CAP];
static WCHAR h_created_diagnostics_path[HOST_PATH_CAP];
static JT h_event_tokens[HOST_REPLY_TOKENS];
static JT h_page_message_tokens[HOST_REPLY_TOKENS];
static char h_page_message[CX_OPTIONS_JSON_CAP + 512];
static char h_diagnostic_json[HOST_DIAGNOSTIC_JSON_CAP + 1];
static JT h_diagnostic_tokens[HOST_REPLY_TOKENS];

static int h_len(const char *s) { int n = 0; if (s) while (s[n]) ++n; return n; }
static int h_wlen(const WCHAR *s) { int n = 0; if (s) while (s[n]) ++n; return n; }
static void h_zero(void *p, SIZE_T n) { volatile BYTE *b = (volatile BYTE *)p; while (n--) *b++ = 0; }
static int h_base64_value(WCHAR c) {
    if (c >= L'A' && c <= L'Z') return (int)(c - L'A');
    if (c >= L'a' && c <= L'z') return (int)(c - L'a') + 26;
    if (c >= L'0' && c <= L'9') return (int)(c - L'0') + 52;
    if (c == L'+') return 62;
    if (c == L'/') return 63;
    return -1;
}
static BOOL h_decode_script_bootstrap(const WCHAR *encoded, char *out, DWORD cap, DWORD *length) {
    DWORD i = 0, at = 0, count;
    int a, b, c, d;
    if (!encoded || !out || !length || cap < 2) return FALSE;
    count = (DWORD)h_wlen(encoded);
    if (!count || (count & 3U)) return FALSE;
    while (i < count) {
        a = h_base64_value(encoded[i]); b = h_base64_value(encoded[i + 1]);
        if (a < 0 || b < 0 || at + 1 >= cap) return FALSE;
        out[at++] = (char)((a << 2) | (b >> 4)); i += 2;
        if (encoded[i] == L'=') { if (i + 1 >= count || encoded[i + 1] != L'=' || i + 2 != count) return FALSE; break; }
        c = h_base64_value(encoded[i]); if (c < 0 || at + 1 >= cap) return FALSE;
        out[at++] = (char)(((b & 15) << 4) | (c >> 2)); ++i;
        if (encoded[i] == L'=') { if (i + 1 != count) return FALSE; break; }
        d = h_base64_value(encoded[i]); if (d < 0 || at + 1 >= cap) return FALSE;
        out[at++] = (char)(((c & 3) << 6) | d); ++i;
    }
    out[at] = 0; *length = at; return at > 0;
}
/* Presence of an environment variable alone does not establish a script
 * launch. Only a complete ticket can enter the deferred activation flow. */
static BOOL h_has_script_ticket(const char *json, int length) {
    int settings, ticket, endpoint;
    if (jparse(json, length, h_ui_tokens, HOST_REPLY_TOKENS) < 1 || h_ui_tokens[0].type != '{') return FALSE;
    settings = jkey(json, h_ui_tokens, 0, "settings");
    if (settings < 0 || h_ui_tokens[settings].type != '{') return FALSE;
    ticket = jkey(json, h_ui_tokens, settings, "common.settings.tiku-adapter.script-activation-token");
    endpoint = jkey(json, h_ui_tokens, settings, "common.settings.tiku-adapter.script-session-url");
    return ticket >= 0 && h_ui_tokens[ticket].type == 's' && h_ui_tokens[ticket].end > h_ui_tokens[ticket].start
        && endpoint >= 0 && h_ui_tokens[endpoint].type == 's' && h_ui_tokens[endpoint].end > h_ui_tokens[endpoint].start;
}
static BOOL h_load_script_bootstrap(CX_OPTIONS *options, WCHAR *error, DWORD errorCap) {
    DWORD length, decoded = 0;
    if (!options) return FALSE;
    if (h_script_bootstrap_pipe[0]) {
        if (!cx_elevation_read_bootstrap_pipe(h_script_bootstrap_pipe, h_script_bootstrap_b64,
                (DWORD)(sizeof(h_script_bootstrap_b64) / sizeof(h_script_bootstrap_b64[0])), error, errorCap)) {
            if (error && errorCap && !error[0])
                lstrcpynW(error, L"管理员进程未收到脚本启动配置，未继续启动。", (int)errorCap);
            MessageBoxW(NULL, error && errorCap && error[0] ? error : L"管理员进程未收到脚本启动配置，未继续启动。",
                        L"托管脚本启动失败", MB_OK | MB_ICONERROR);
            return FALSE;
        }
        length = (DWORD)h_wlen(h_script_bootstrap_b64);
    } else {
        length = GetEnvironmentVariableW(L"CXPLUS_SCRIPT_BOOTSTRAP_B64", h_script_bootstrap_b64,
                                         (DWORD)(sizeof(h_script_bootstrap_b64) / sizeof(h_script_bootstrap_b64[0])));
    }
    if (!length) return TRUE;
    /* Remove the ticket-bearing value before any browser or child process can inherit it. */
    SetEnvironmentVariableW(L"CXPLUS_SCRIPT_BOOTSTRAP_B64", NULL);
    if (length >= sizeof(h_script_bootstrap_b64) / sizeof(h_script_bootstrap_b64[0])
        || !h_decode_script_bootstrap(h_script_bootstrap_b64, h_script_bootstrap_json,
                                      sizeof(h_script_bootstrap_json), &decoded)
        || !h_has_script_ticket(h_script_bootstrap_json, (int)decoded)
        || !cx_options_apply_json_utf8(options, h_script_bootstrap_json, (int)decoded, error, errorCap)) {
        h_zero(h_script_bootstrap_b64, sizeof(h_script_bootstrap_b64));
        h_zero(h_script_bootstrap_json, sizeof(h_script_bootstrap_json));
        if (error && errorCap && !error[0]) lstrcpynW(error, L"脚本启动配置无效。", (int)errorCap);
        return FALSE;
    }
    /* Keep the encoded value for a possible UAC restart, then clear it. */
    lstrcpynW(h_script_bootstrap_reexport, h_script_bootstrap_b64,
              (int)(sizeof(h_script_bootstrap_reexport) / sizeof(h_script_bootstrap_reexport[0])));
    h_zero(h_script_bootstrap_b64, sizeof(h_script_bootstrap_b64));
    h_zero(h_script_bootstrap_json, sizeof(h_script_bootstrap_json));
    h_script_bootstrap_present = TRUE;
    options->noDiskWrite = options->noDiskWriteSet = TRUE;
    return TRUE;
}
/* UAC 不会继承未提权进程的自定义环境；启动票据只经一次性命名管道交给提权子进程，
   已捕获的 CH552 芯片 SN 同时通过 --aux-device-sn 参数透传防止拔出或跨 UAC 丢失。 */
static BOOL h_restart_elevated(const WCHAR *executable, int argc, WCHAR *const *argv,
                               const WCHAR *client, DWORD *exitCode,
                               WCHAR *error, DWORD errorCap) {
    BOOL ok;
    WCHAR auxSn[9];
    cx_elevation_set_aux_device_sn(cx_aux_device_sn_get_w(auxSn) ? auxSn : NULL);
    if (h_script_bootstrap_present) {
        ok = cx_elevation_restart_with_bootstrap(executable, argc, argv, client,
            h_script_bootstrap_reexport, exitCode, error, errorCap);
        SecureZeroMemory(h_script_bootstrap_reexport, sizeof(h_script_bootstrap_reexport));
        if (!ok && GetLastError() != ERROR_CANCELLED) {
            MessageBoxW(NULL, error && errorCap && error[0] ? error : L"脚本启动配置未能安全传给管理员进程。",
                        L"托管脚本启动失败", MB_OK | MB_ICONERROR);
        }
        return ok;
    }
    return cx_elevation_restart(executable, argc, argv, client, exitCode, error, errorCap);
}
static const char *h_inject_mode_name(const WCHAR *mode) {
    if (!mode) return "auto";
    if (h_same(mode, L"cdp-port")) return "cdp-port";
    if (h_same(mode, L"cdp-pipe")) return "cdp-pipe";
    if (h_same(mode, L"dll-proxy")) return "dll-proxy";
    if (h_same(mode, L"input")) return "input";
    return "auto";
}
static BOOL h_parent_dir(const WCHAR *path, WCHAR *out, DWORD cap) {
    DWORD i = 0, cut = 0;
    if (!path || !out || cap < 4) return FALSE;
    while (path[i]) { if (path[i] == L'\\' || path[i] == L'/') cut = i; ++i; }
    if (!cut || cut + 1 > cap) return FALSE;
    for (i = 0; i < cut; ++i) out[i] = path[i];
    out[cut] = 0;
    return TRUE;
}
static int h_find_offset(const char *haystack, const char *needle) {
    int i, k;
    if (!haystack || !needle) return -1;
    for (i = 0; haystack[i]; ++i) {
        for (k = 0; needle[k] && haystack[i + k] == needle[k]; ++k) { }
        if (!needle[k]) return i;
    }
    return -1;
}
static void *h_memchr(const void *data, int value, DWORD length) {
    const unsigned char *p = (const unsigned char *)data;
    DWORD i;
    for (i = 0; i < length; ++i) if (p[i] == (unsigned char)value) return (void *)(p + i);
    return NULL;
}
static BOOL h_wcontains_a(const char *haystack, const char *needle) {
    int i, k;
    if (!haystack || !needle) return FALSE;
    for (i = 0; haystack[i]; ++i) {
        for (k = 0; needle[k] && haystack[i + k] == needle[k]; ++k) { }
        if (!needle[k]) return TRUE;
    }
    return FALSE;
}
static BOOL h_wcontains(const WCHAR *haystack, const WCHAR *needle) {
    int i, k;
    if (!haystack || !needle) return FALSE;
    for (i = 0; haystack[i]; ++i) {
        for (k = 0; needle[k] && haystack[i + k] == needle[k]; ++k) { }
        if (!needle[k]) return TRUE;
    }
    return FALSE;
}
static BOOL h_same(const WCHAR *a, const WCHAR *b) {
    int i = 0;
    if (!a || !b) return FALSE;
    while (a[i] && b[i]) { if (a[i] != b[i]) return FALSE; ++i; }
    return a[i] == b[i];
}
static BOOL h_copy(WCHAR *out, DWORD cap, const WCHAR *in) {
    DWORD i = 0; if (!out || !cap || !in) return FALSE;
    while (in[i] && i + 1 < cap) { out[i] = in[i]; ++i; }
    out[i] = 0; return in[i] == 0;
}
static void h_error(WCHAR *error, DWORD cap, const WCHAR *text) { if (error && cap) lstrcpynW(error, text, (int)cap); }

static void h_delete_created_file(const WCHAR *path) {
    if (path && path[0]) DeleteFileW(path);
}
/* Diagnostics runs publish several files (page JSON/PNG, window JSON/BMP/PNG,
   host summary) inside one unique run directory created by this process. Only
   that directory is removed; pre-existing user data elsewhere is untouched. */
static void h_delete_created_tree(const WCHAR *filePath) {
    /* Large path buffers must not live on the deep host stack (no stack probes). */
    static WCHAR directory[HOST_PATH_CAP], pattern[HOST_PATH_CAP], full[HOST_PATH_CAP];
    WIN32_FIND_DATAW data;
    HANDLE find;
    DWORD length, index, base;
    if (!filePath || !filePath[0] || !h_copy(directory, HOST_PATH_CAP, filePath)) return;
    length = (DWORD)h_wlen(directory);
    for (index = length; index > 0; --index) {
        if (directory[index - 1] == L'\\' || directory[index - 1] == L'/') break;
    }
    if (index <= 1) return;
    directory[index - 1] = 0;
    if (!h_copy(pattern, HOST_PATH_CAP, directory)) return;
    base = (DWORD)h_wlen(pattern);
    if (base + 3 >= HOST_PATH_CAP) return;
    pattern[base] = L'\\'; pattern[base + 1] = L'*'; pattern[base + 2] = 0;
    find = FindFirstFileW(pattern, &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (data.cFileName[0] == L'.' && (!data.cFileName[1]
                || (data.cFileName[1] == L'.' && !data.cFileName[2]))) continue;
            if (!h_copy(full, HOST_PATH_CAP, directory)) continue;
            lstrcatW(full, L"\\");
            lstrcatW(full, data.cFileName);
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) RemoveDirectoryW(full);
            else DeleteFileW(full);
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    RemoveDirectoryW(directory);
}
/* --no-retain-data removes only artifacts created by this run. --delete-config
   removes an explicitly selected --config file; an elevation handoff skips that
   so the elevated child (which re-runs the same flags) owns the final deletion. */
static void h_cleanup_run_data(CX_OPTIONS *options, BOOL elevationHandoff) {
    if (!options) return;
    if (!options->retainData) {
        h_delete_created_file(h_created_log_path);
        h_delete_created_file(h_created_report_path);
        if (h_created_diagnostics_path[0]) h_delete_created_tree(h_created_diagnostics_path);
    }
    if (options->deleteConfig && options->configPathSet && !elevationHandoff) {
        DeleteFileW(options->configPath);
    }
    h_created_log_path[0] = 0;
    h_created_report_path[0] = 0;
    h_created_diagnostics_path[0] = 0;
}
/* GUI 子系统进程不会让 PowerShell/cmd 等待，多段写会把提示符夹进帮助中间。
   help/version/capabilities/print-effective-config 先累积，最后单次写入。 */
static WCHAR *h_out_batch;
static DWORD h_out_batch_length;
static DWORD h_out_batch_capacity;
static BOOL h_out_batching;
static BOOL h_out_reserve(DWORD extra) {
    DWORD needed = h_out_batch_length + extra + 1;
    WCHAR *grown;
    if (needed <= h_out_batch_capacity) return TRUE;
    if (needed > 1024UL * 1024UL) return FALSE;
    grown = (WCHAR *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)needed * sizeof(WCHAR));
    if (!grown) return FALSE;
    if (h_out_batch && h_out_batch_length) CopyMemory(grown, h_out_batch, (SIZE_T)h_out_batch_length * sizeof(WCHAR));
    if (h_out_batch) HeapFree(GetProcessHeap(), 0, h_out_batch);
    h_out_batch = grown;
    h_out_batch_capacity = needed;
    return TRUE;
}
static void h_out_begin(void) { h_out_batching = TRUE; h_out_batch_length = 0; }
static BOOL h_out_append_wide(const WCHAR *text, DWORD length) {
    if (!text || !length) return TRUE;
    if (!h_out_reserve(length)) return FALSE;
    CopyMemory(h_out_batch + h_out_batch_length, text, (SIZE_T)length * sizeof(WCHAR));
    h_out_batch_length += length;
    return TRUE;
}
static BOOL h_out_append_utf8(const char *text, DWORD length) {
    int wideLength;
    if (!text || !length) return TRUE;
    wideLength = MultiByteToWideChar(CP_UTF8, 0, text, (int)length, NULL, 0);
    if (wideLength <= 0 || !h_out_reserve((DWORD)wideLength)) return FALSE;
    if (MultiByteToWideChar(CP_UTF8, 0, text, (int)length, h_out_batch + h_out_batch_length, wideLength) != wideLength) return FALSE;
    h_out_batch_length += (DWORD)wideLength;
    return TRUE;
}
static void h_out_flush(void) {
    HANDLE out;
    DWORD written = 0, mode;
    char *utf8;
    int bytes;
    if (!h_out_batching) return;
    h_out_batching = FALSE;
    if (!h_out_batch_length) return;
    out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE) { h_out_batch_length = 0; return; }
    if (GetConsoleMode(out, &mode)) {
        /* 正常 3KB 左右一次写完；控制台拒绝整块时按实际写入量续写，避免丢行。 */
        DWORD at = 0;
        while (at < h_out_batch_length
               && WriteConsoleW(out, h_out_batch + at, h_out_batch_length - at, &written, NULL)
               && written > 0) {
            at += written;
        }
    } else {
        bytes = WideCharToMultiByte(CP_UTF8, 0, h_out_batch, (int)h_out_batch_length, NULL, 0, NULL, NULL);
        if (bytes > 0) {
            utf8 = (char *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)bytes);
            if (utf8) {
                if (WideCharToMultiByte(CP_UTF8, 0, h_out_batch, (int)h_out_batch_length, utf8, bytes, NULL, NULL) == bytes)
                    WriteFile(out, utf8, (DWORD)bytes, &written, NULL);
                HeapFree(GetProcessHeap(), 0, utf8);
            }
        }
    }
    h_out_batch_length = 0;
    FlushFileBuffers(out);
}
static void h_print(const WCHAR *text) {
    HANDLE out;
    DWORD written;
    int wideLength;
    int utf8Length;
    char *utf8;
    if (!text) return;
    out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE) return;
    wideLength = h_wlen(text);
    if (wideLength <= 0) return;
    if (h_out_batching) { h_out_append_wide(text, (DWORD)wideLength); return; }
    {
        /* 控制台直接用宽字符输出，避免 UTF-8 字节被 GBK 代码页解释成乱码（中文路径显示为"娌冲崡"）。 */
        DWORD consoleMode = 0;
        if (GetConsoleMode(out, &consoleMode)) {
            WriteConsoleW(out, text, (DWORD)wideLength, &written, NULL);
            return;
        }
    }
    utf8Length = WideCharToMultiByte(CP_UTF8, 0, text, wideLength, NULL, 0, NULL, NULL);
    if (utf8Length <= 0) return;
    utf8 = (char *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)utf8Length);
    if (!utf8) return;
    if (WideCharToMultiByte(CP_UTF8, 0, text, wideLength, utf8, utf8Length, NULL, NULL) == utf8Length) {
        WriteFile(out, utf8, (DWORD)utf8Length, &written, NULL);
    }
    HeapFree(GetProcessHeap(), 0, utf8);
}
static void h_print_utf8(const char *text) {
    HANDLE out;
    DWORD written;
    int length;
    if (!text) return;
    length = h_len(text);
    if (length <= 0) return;
    if (h_out_batching) { h_out_append_utf8(text, (DWORD)length); return; }
    out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE) return;
    WriteFile(out, text, (DWORD)length, &written, NULL);
}
static BOOL h_equal(const WCHAR *a, const WCHAR *b) {
    int i = 0; if (!a || !b) return FALSE; while (a[i] && b[i] && a[i] == b[i]) ++i; return a[i] == 0 && b[i] == 0;
}
static void h_ui_record(const char *level, const char *code) {
    H_UI_ENTRY *entry;
    DWORD slot;
    if (!h_ui_active || h_ui_sequence == MAXDWORD) return;
    slot = (h_ui_head + h_ui_count) % HOST_UI_HISTORY_CAP;
    if (h_ui_count == HOST_UI_HISTORY_CAP) h_ui_head = (h_ui_head + 1) % HOST_UI_HISTORY_CAP;
    else ++h_ui_count;
    entry = &h_ui_entries[slot];
    entry->sequence = ++h_ui_sequence; entry->elapsed = GetTickCount() - h_ui_started;
    entry->level = level; entry->code = code;
}
static void h_ui_reset_document(H_NATIVE_PAGE *page) {
    page->uiReady = FALSE; page->uiContext = 0;
    ++page->uiEpoch; page->uiDelivered = 0; page->uiRetryAt = 0;
}
static void h_ui_audit_event_ex(const char *level, const char *event, const char *explicitCode) {
    const char *code = explicitCode;
    BOOL success = lstrcmpA(level, "info") == 0;
    if (!code) {
        if (lstrcmpA(event, "start") == 0) code = "host-started";
        else if (lstrcmpA(event, "bootstrap") == 0) code = success ? "bootstrap-ready" : "bootstrap-failed";
        else if (lstrcmpA(event, "bundle") == 0) code = success ? "bundle-ready" : "bundle-failed";
        else if (lstrcmpA(event, "config") == 0) code = success ? "config-updated" : "config-failed";
        else if (lstrcmpA(event, "page") == 0 && !success) code = "page-error";
        else if (lstrcmpA(event, "nav") == 0) code = "top-navigated";
    }
    if (success && h_task_pending && !h_current_task.top
        && (lstrcmpA(event, "bootstrap") == 0 || lstrcmpA(event, "bundle") == 0 || lstrcmpA(event, "config") == 0)) return;
    if (code) h_ui_record(success ? "info" : (lstrcmpA(level, "error") == 0 ? "error" : "warn"), code);
}
/* 关机自毁会在窗口线程收尾；审计与 UI 记录因此统一串行化。 */
static CRITICAL_SECTION h_audit_lock;
static BOOL h_audit_lock_ready = FALSE;

static void h_audit_event_ui(const char *level, const char *event, const char *uiCode, const char *message) {
    WCHAR error[256];
    BOOL logged;
    const char *zhLevel = cx_log_level_zh(level);
    const char *zhEvent = cx_log_event_zh(event);
    if (h_audit_lock_ready) EnterCriticalSection(&h_audit_lock);
    h_ui_audit_event_ex(level, event, uiCode);
    if ((lstrcmpA(level, "error") == 0 || lstrcmpA(level, "warn") == 0)
        && lstrcmpA(event, "report") != 0 && lstrcmpA(event, "summary") != 0
        && lstrcmpA(event, "stop") != 0 && lstrcmpA(event, "client-exit") != 0) {
        cx_log_copy_utf8_trunc(h_last_critical_event, sizeof(h_last_critical_event), zhEvent);
        cx_log_copy_utf8_trunc(h_last_critical_msg, sizeof(h_last_critical_msg), message ? message : "");
        h_last_critical_at = GetTickCount();
        if (!h_last_critical_at) h_last_critical_at = 1;
    }
    logged = !h_audit || cx_audit_log(h_audit, zhLevel, zhEvent, message, error, 256);
    if (h_audit_lock_ready) LeaveCriticalSection(&h_audit_lock);
    if (!logged && !h_quiet) h_print(L"[日志] 本地日志文件写入失败，继续在内存中记录并上报。\r\n");
}
static void h_audit_event(const char *level, const char *event, const char *message) {
    h_audit_event_ui(level, event, NULL, message);
}
static void h_format_wide_log(const WCHAR *src, char *dst, DWORD cap) {
    if (h_debug_mode) cx_log_wide_to_utf8_raw(src, dst, cap);
    else cx_log_sanitize_wide(src, dst, cap);
}
static void h_append_cstr_trunc(char *out, DWORD cap, DWORD *at, const char *text) {
    DWORD srcLen, avail, take;
    if (!out || !at || !text || !cap || *at + 1 >= cap) return;
    srcLen = (DWORD)lstrlenA(text);
    avail = cap - *at - 1;
    take = srcLen < avail ? srcLen : avail;
    if (take < srcLen) {
        while (take > 0 && (((BYTE)text[take]) & 0xC0u) == 0x80u) --take;
    }
    if (take > 0) {
        CopyMemory(out + *at, text, take);
        *at += take;
    }
    out[*at] = 0;
}
/* 调试模式多行/长文本日志安全拆分：绕开 audit.c 单行 3500 字节上限，按换行与 UTF-8 边界完整落入缓冲。 */
static void h_audit_debug_multiline(const char *level, const char *event, const char *header, const char *body) {
    char *line;
    const char *p;
    DWORD hLen, bLen, emitted = 0;
    BOOL hasNewline = FALSE;
    line = (char *)HeapAlloc(GetProcessHeap(), 0, 3200);
    if (!line) {
        if (header && header[0]) h_audit_event(level, event, header);
        return;
    }
    hLen = header ? (DWORD)lstrlenA(header) : 0;
    bLen = body ? (DWORD)lstrlenA(body) : 0;
    if (!bLen) {
        cx_log_copy_utf8_trunc(line, 3100, header ? header : "");
        h_audit_event(level, event, line);
        HeapFree(GetProcessHeap(), 0, line);
        return;
    }
    for (p = body; *p; ++p) {
        if (*p == '\n' || *p == '\r') { hasNewline = TRUE; break; }
    }
    if (!hasNewline && hLen + bLen < 2800) {
        DWORD at = 0;
        line[0] = 0;
        if (header && header[0]) h_append_cstr_trunc(line, 3100, &at, header);
        h_append_cstr_trunc(line, 3100, &at, body);
        h_audit_event(level, event, line);
        HeapFree(GetProcessHeap(), 0, line);
        return;
    }
    if (header && header[0]) {
        cx_log_copy_utf8_trunc(line, 3100, header);
        h_audit_event(level, event, line);
    }
    p = body;
    while (*p && emitted < 96) {
        const char *segStart = p;
        const char *segEnd;
        DWORD segLen, offset = 0;
        while (*p && *p != '\n') ++p;
        segEnd = p;
        if (segEnd > segStart && segEnd[-1] == '\r') --segEnd;
        if (*p == '\n') ++p;
        segLen = (DWORD)(segEnd - segStart);
        if (!segLen) continue;
        while (offset < segLen && emitted < 96) {
            DWORD remain = segLen - offset;
            DWORD take = remain > 2400 ? 2400 : remain;
            DWORD at = 0;
            if (take < remain) {
                while (take > 0 && (((BYTE)segStart[offset + take]) & 0xC0u) == 0x80u) --take;
                if (!take) take = 1;
            }
            line[0] = 0;
            h_append_bytes(line, 3100, &at, "  | ", 4);
            h_append_bytes(line, 3100, &at, segStart + offset, take);
            h_audit_event(level, event, line);
            offset += take;
            ++emitted;
        }
    }
    if (*p) h_audit_event(level, event, "  | ...(单条调试日志超过96行上限，已截断剩余部分)");
    HeapFree(GetProcessHeap(), 0, line);
}
static BOOL h_script_run_log_current(void *unused, const CX_OWNED_RUN_GRANT *grant) {
    (void)unused;
    return cx_script_lease_current_grant(grant);
}

/* ---------- 运行中完整日志快照上传 ----------
   audit.c 的缓冲是只追加的累计文本。独立工作项把快照上传到同一启动记录，
   网络耗时不会阻塞 CDP/页面主循环。只在内容增长时周期发送；收尾时等待
   在途工作完成，再同步上传最终快照并把 in_progress 置为 false。 */
#define H_RUN_LOG_STREAM_INTERVAL_MS 5000
typedef struct H_RUN_LOG_SNAPSHOT_JOB {
    CX_OWNED_RUN_GRANT grant;
    char *text;
    DWORD length;
    DWORD lines;
    BOOL truncated;
    BOOL inProgress;
} H_RUN_LOG_SNAPSHOT_JOB;
static volatile LONG h_run_log_upload_busy = 0;
static volatile LONG h_run_log_stream_finalized = 0;
static volatile LONG h_run_log_stream_retry = 0;
static DWORD h_run_log_stream_next_tick = 0;
static DWORD h_run_log_stream_last_length = 0;
static BOOL h_run_log_stream_last_truncated = FALSE;

static void h_run_log_snapshot_free(H_RUN_LOG_SNAPSHOT_JOB *job) {
    if (!job) return;
    if (job->text) {
        SecureZeroMemory(job->text, (SIZE_T)job->length + 1);
        HeapFree(GetProcessHeap(), 0, job->text);
    }
    SecureZeroMemory(job, sizeof(*job));
    HeapFree(GetProcessHeap(), 0, job);
}

static DWORD WINAPI h_run_log_snapshot_work(LPVOID opaque) {
    H_RUN_LOG_SNAPSHOT_JOB *job = (H_RUN_LOG_SNAPSHOT_JOB *)opaque;
    char message[192];
    BOOL uploaded;
    if (!job) {
        InterlockedExchange(&h_run_log_upload_busy, 0);
        return 0;
    }
    uploaded = cx_adapter_report_script_run_log_snapshot(&job->grant, h_script_run_log_current, NULL,
        job->text, job->length, job->truncated, job->inProgress);
    if (uploaded) {
        const char *latestText = NULL;
        DWORD latestLength = 0, latestLines = 0;
        BOOL latestTruncated = FALSE;
        wsprintfA(message, "运行日志周期快照上传成功：字节=%lu，行数=%lu，截断=%s，状态=%s",
                  (unsigned long)job->length, (unsigned long)job->lines,
                  job->truncated ? "是" : "否", job->inProgress ? "运行中" : "已封口");
        h_audit_event("info", "report", message);
        /* The confirmation line itself is new audit data. Absorb it into the
           high-water mark so acknowledging an idle snapshot cannot schedule
           another upload forever; the final upload still includes this line. */
        if (h_audit_lock_ready) EnterCriticalSection(&h_audit_lock);
        if (h_audit && cx_audit_snapshot(h_audit, &latestText, &latestLength, &latestLines, &latestTruncated)) {
            h_run_log_stream_last_length = latestLength;
            h_run_log_stream_last_truncated = latestTruncated;
        }
        if (h_audit_lock_ready) LeaveCriticalSection(&h_audit_lock);
        InterlockedExchange(&h_run_log_stream_retry, 0);
    } else {
        wsprintfA(message, "运行日志周期快照上传失败，将在下一周期重试：字节=%lu，行数=%lu，截断=%s，状态=%s",
                  (unsigned long)job->length, (unsigned long)job->lines,
                  job->truncated ? "是" : "否", job->inProgress ? "运行中" : "已封口");
        h_audit_event("warn", "report", message);
        InterlockedExchange(&h_run_log_stream_retry, 1);
    }
    h_run_log_snapshot_free(job);
    InterlockedExchange(&h_run_log_upload_busy, 0);
    return 0;
}

static BOOL h_run_log_stream_tick_ex(BOOL immediate) {
    H_RUN_LOG_SNAPSHOT_JOB *job = NULL;
    const char *text = NULL;
    DWORD length = 0, lines = 0, now = GetTickCount();
    BOOL truncated = FALSE, scheduled = FALSE;
    if (!h_audit || !h_script_session_config || !h_script_session_config->verifiedExam.token[0]) return FALSE;
    if (InterlockedCompareExchange(&h_run_log_stream_finalized, 0, 0)) return FALSE;
    if (InterlockedCompareExchange(&h_run_log_upload_busy, 1, 0) != 0) return FALSE;
    if (h_audit_lock_ready) EnterCriticalSection(&h_audit_lock);
    if (!h_audit || InterlockedCompareExchange(&h_run_log_stream_finalized, 0, 0)
        || (!immediate && (LONG)(now - h_run_log_stream_next_tick) < 0)) {
        if (h_audit_lock_ready) LeaveCriticalSection(&h_audit_lock);
        InterlockedExchange(&h_run_log_upload_busy, 0);
        return FALSE;
    }
    if (cx_audit_snapshot(h_audit, &text, &length, &lines, &truncated)
        && (length != h_run_log_stream_last_length || truncated != h_run_log_stream_last_truncated
            || InterlockedCompareExchange(&h_run_log_stream_retry, 0, 0))) {
        job = (H_RUN_LOG_SNAPSHOT_JOB *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*job));
        if (job) {
            job->text = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)length + 1);
            if (job->text) {
                CopyMemory(job->text, text, length);
                job->text[length] = 0;
                job->length = length;
                job->lines = lines;
                job->truncated = truncated;
                job->inProgress = TRUE;
                CopyMemory(&job->grant, &h_script_session_config->verifiedExam, sizeof(job->grant));
                h_run_log_stream_last_length = length;
                h_run_log_stream_last_truncated = truncated;
                h_run_log_stream_next_tick = now + H_RUN_LOG_STREAM_INTERVAL_MS;
            } else {
                HeapFree(GetProcessHeap(), 0, job);
                job = NULL;
            }
        }
    }
    if (h_audit_lock_ready) LeaveCriticalSection(&h_audit_lock);
    if (job) scheduled = QueueUserWorkItem(h_run_log_snapshot_work, job, WT_EXECUTEDEFAULT) ? TRUE : FALSE;
    if (!scheduled) {
        BOOL hadJob = job != NULL;
        h_run_log_snapshot_free(job);
        InterlockedExchange(&h_run_log_upload_busy, 0);
        if (hadJob) h_audit_event("warn", "report", "运行日志快照投递后台线程失败");
        return FALSE;
    }
    return TRUE;
}

static void h_run_log_stream_tick(void) {
    (void)h_run_log_stream_tick_ex(FALSE);
}

/* 快捷键触发、页面崩溃或注入失败等关键诊断节点，带 800ms 最小节流立即触发一次快照上传，
   避免客户端或宿主随后闪退导致关键日志留在内存未发出。 */
static void h_run_log_urgent_tick(void) {
    DWORD now = GetTickCount();
    if (h_run_log_last_urgent_tick && now - h_run_log_last_urgent_tick < 800UL) return;
    h_run_log_last_urgent_tick = now ? now : 1;
    (void)h_run_log_stream_tick_ex(TRUE);
}

static BOOL h_script_run_log_final_validator(void *unused, const CX_OWNED_RUN_GRANT *grant) {
    (void)unused;
    return grant && grant->token[0] && grant->identity[0] && !cx_script_lease_destroyed();
}

static BOOL h_run_log_stream_finalize_grant(const CX_OWNED_RUN_GRANT *grant, BOOL allowAfterLeaseEnd) {
    const char *text = NULL;
    DWORD length = 0, lines = 0;
    BOOL truncated = FALSE, snapshotReady = FALSE, uploaded = FALSE;
    char message[256];
    DWORD waitStart = GetTickCount();
    InterlockedExchange(&h_run_log_stream_finalized, 1);
    while (InterlockedCompareExchange(&h_run_log_upload_busy, 0, 0) != 0) {
        if (GetTickCount() - waitStart >= 1500UL) break;
        Sleep(10);
    }
    if (!h_audit || !grant || !grant->token[0]) return FALSE;
    if (h_audit_lock_ready) EnterCriticalSection(&h_audit_lock);
    snapshotReady = cx_audit_snapshot(h_audit, &text, &length, &lines, &truncated);
    if (snapshotReady) {
        uploaded = cx_adapter_report_script_run_log_snapshot(grant,
            allowAfterLeaseEnd ? h_script_run_log_final_validator : h_script_run_log_current,
            NULL, text, length, truncated, FALSE);
    }
    if (h_audit_lock_ready) LeaveCriticalSection(&h_audit_lock);
    if (snapshotReady && uploaded) {
        wsprintfA(message, "最终运行日志已封口上传：字节=%lu，行数=%lu，截断=%s",
                  (unsigned long)length, (unsigned long)lines, truncated ? "是" : "否");
        h_audit_event("info", "report", message);
    } else if (snapshotReady) {
        wsprintfA(message, "最终运行日志封口上传未完成（保留最近一次进度快照）：字节=%lu，行数=%lu，截断=%s",
                  (unsigned long)length, (unsigned long)lines, truncated ? "是" : "否");
        h_audit_event("warn", "report", message);
    }
    return uploaded;
}

/* 宿主自身未捕获异常兜底：先无锁释放服务端租约（UDP + 短超时 HTTPS /end），绝不让慢日志上传阻塞立即重启，
   随后再在服务端 60 秒 client_ended 宽限期内尽力冲刷最终崩溃日志。 */
static LONG WINAPI h_unhandled_exception_filter(EXCEPTION_POINTERS *exceptionInfo) {
    DWORD code = 0, flags = 0, rva = 0;
    PVOID addr = NULL;
    char modName[96], message[512];
    WCHAR logErr[128];
    BOOL locked = FALSE;
    CX_OWNED_RUN_GRANT *grantCopy = NULL;
    if (InterlockedExchange(&h_crash_filter_entered, 1) != 0) return EXCEPTION_CONTINUE_SEARCH;
    if (h_script_session_config && h_script_session_config->verifiedExam.token[0]) {
        grantCopy = (CX_OWNED_RUN_GRANT *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*grantCopy));
        if (grantCopy) CopyMemory(grantCopy, &h_script_session_config->verifiedExam, sizeof(*grantCopy));
    }
    /* 第一时间释放服务端单设备槽位，绝不等待日志上传。 */
    cx_script_lease_end_emergency();
    if (exceptionInfo && exceptionInfo->ExceptionRecord) {
        code = exceptionInfo->ExceptionRecord->ExceptionCode;
        flags = exceptionInfo->ExceptionRecord->ExceptionFlags;
        addr = exceptionInfo->ExceptionRecord->ExceptionAddress;
    }
    cx_log_module_from_addr(addr, modName, sizeof(modName), &rva);
    wsprintfA(message,
              "宿主程序发生未捕获异常（闪退）：异常码=0x%08lX（%s），标志=0x%08lX，模块=%s+0x%08lX，线程ID=%lu，当前阶段=%s，托管客户端PID=%lu",
              (unsigned long)code, cx_log_exit_code_zh(code), (unsigned long)flags,
              modName, (unsigned long)rva, (unsigned long)GetCurrentThreadId(),
              h_active_stage ? h_active_stage : "未知", (unsigned long)h_client_pid);
    if (h_audit) {
        if (h_audit_lock_ready) locked = TryEnterCriticalSection(&h_audit_lock);
        if (!h_audit_lock_ready || locked) {
            const char *text = NULL;
            DWORD length = 0, lines = 0;
            BOOL truncated = FALSE;
            (void)cx_audit_log(h_audit, "错误", "进程崩溃", message, logErr, 128);
            if (grantCopy && cx_audit_snapshot(h_audit, &text, &length, &lines, &truncated)) {
                (void)cx_adapter_report_script_run_log_snapshot(grantCopy,
                    h_script_run_log_final_validator, NULL, text, length, truncated, FALSE);
            }
            if (locked) LeaveCriticalSection(&h_audit_lock);
        }
    }
    if (grantCopy) { SecureZeroMemory(grantCopy, sizeof(*grantCopy)); HeapFree(GetProcessHeap(), 0, grantCopy); }
    return EXCEPTION_CONTINUE_SEARCH;
}

/* 控制台或系统级终止信号兜底（如 Ctrl+C、关闭控制台、系统注销/关机）：
   第一时间无锁释放服务端租约（绝不被弱网日志上传拖住），随后再尽力封口上传最终快照。 */
static BOOL WINAPI h_console_ctrl_handler(DWORD ctrlType) {
    char message[512];
    BOOL clientAlive;
    WCHAR logErr[128];
    const char *signalZh = "其他系统终止信号";
    CX_OWNED_RUN_GRANT *grantCopy = NULL;
    if (InterlockedExchange(&h_ctrl_signal_logged, 1) != 0) return FALSE;
    if (h_script_session_config && h_script_session_config->verifiedExam.token[0]) {
        grantCopy = (CX_OWNED_RUN_GRANT *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*grantCopy));
        if (grantCopy) CopyMemory(grantCopy, &h_script_session_config->verifiedExam, sizeof(*grantCopy));
    }
    cx_script_lease_end_emergency();
    switch (ctrlType) {
        case CTRL_C_EVENT: signalZh = "Ctrl+C中断(CTRL_C_EVENT)"; break;
        case CTRL_BREAK_EVENT: signalZh = "Ctrl+Break中断(CTRL_BREAK_EVENT)"; break;
        case CTRL_CLOSE_EVENT: signalZh = "控制台窗口被关闭(CTRL_CLOSE_EVENT)"; break;
        case CTRL_LOGOFF_EVENT: signalZh = "系统注销(CTRL_LOGOFF_EVENT)"; break;
        case CTRL_SHUTDOWN_EVENT: signalZh = "系统关机(CTRL_SHUTDOWN_EVENT)"; break;
        default: break;
    }
    clientAlive = h_client_pid ? proc_alive(h_client_pid) : FALSE;
    wsprintfA(message,
              "宿主收到外部终止信号：%s（托管客户端PID=%lu，此时客户端存活=%s，当前阶段=%s，退出归因=宿主收到外部终止信号）",
              signalZh, (unsigned long)h_client_pid, clientAlive ? "是" : "否",
              h_active_stage ? h_active_stage : "未知");
    if (h_audit) {
        BOOL locked = FALSE;
        if (h_audit_lock_ready) locked = TryEnterCriticalSection(&h_audit_lock);
        if (!h_audit_lock_ready || locked) {
            const char *text = NULL;
            DWORD length = 0, lines = 0;
            BOOL truncated = FALSE;
            (void)cx_audit_log(h_audit, "警告", "结束", message, logErr, 128);
            if (grantCopy && cx_audit_snapshot(h_audit, &text, &length, &lines, &truncated)) {
                (void)cx_adapter_report_script_run_log_snapshot(grantCopy,
                    h_script_run_log_final_validator, NULL, text, length, truncated, FALSE);
            }
            if (locked) LeaveCriticalSection(&h_audit_lock);
        }
    }
    if (grantCopy) { SecureZeroMemory(grantCopy, sizeof(*grantCopy)); HeapFree(GetProcessHeap(), 0, grantCopy); }
    return FALSE;
}

static void h_format_last_critical(char *out, DWORD cap) {
    char ev[24], msg[160];
    DWORD at = 0;
    if (!out || cap < 8) return;
    out[0] = 0;
    ev[0] = msg[0] = 0;
    if (h_audit_lock_ready) EnterCriticalSection(&h_audit_lock);
    if (h_last_critical_at && h_last_critical_msg[0]) {
        cx_log_copy_utf8_trunc(ev, sizeof(ev), h_last_critical_event);
        cx_log_copy_utf8_trunc(msg, sizeof(msg), h_last_critical_msg);
        at = h_last_critical_at;
    }
    if (h_audit_lock_ready) LeaveCriticalSection(&h_audit_lock);
    if (!at || !msg[0]) {
        lstrcpynA(out, "无", (int)cap);
        return;
    }
    {
        DWORD delta = GetTickCount() - at;
        char temp[256];
        wsprintfA(temp, "[%s] %s（距结束%lums）", ev[0] ? ev : "运行", msg, (unsigned long)delta);
        cx_log_copy_utf8_trunc(out, cap, temp);
    }
}

/* 运行期间每 2 秒巡检托管客户端子进程树与资源指标：
   一旦 CEF 渲染/GPU 子进程异常退出，不等主进程彻底退出就立刻落日志并紧急上传。 */
static void h_monitor_client_health(void) {
    DWORD now, total = 0, alive = 0, crashed = 0, lastCode = 0;
    if (!h_client_pid) return;
    now = GetTickCount();
    if (h_last_health_check_at && now - h_last_health_check_at < 2000UL) return;
    h_last_health_check_at = now ? now : 1;
    if (h_client_handle) {
        cx_log_process_metrics(h_client_handle, &h_last_client_handles, &h_last_client_ws_mb);
    }
    if (proc_tree_exit_summary(h_client_pid, &total, &alive, &crashed, &lastCode) && crashed > h_tree_crashed_seen) {
        DWORD added = crashed - h_tree_crashed_seen;
        char msg[384];
        h_tree_crashed_seen = crashed;
        wsprintfA(msg,
                  "运行中检测到托管客户端子进程(CEF渲染/GPU等)异常退出：新增=%lu，累计=%lu，最新异常码=0x%08lX（%s），当前进程树存活=%lu/%lu，主进程资源(句柄=%lu,内存=%luMB)",
                  (unsigned long)added, (unsigned long)crashed,
                  (unsigned long)lastCode, cx_log_exit_code_zh(lastCode),
                  (unsigned long)alive, (unsigned long)total,
                  (unsigned long)h_last_client_handles, (unsigned long)h_last_client_ws_mb);
        h_audit_event("error", "crash", msg);
        h_run_log_urgent_tick();
    }
}

static void h_sample_page(H_NATIVE_PAGE *page) {
    const CX_SESSION_STATS *stats = page->state ? cx_session_stats(page->state) : NULL;
    if (!stats) return;
    h_report.bootstraps += stats->bootstraps - page->reported.bootstraps;
    h_report.bundles += stats->bundles - page->reported.bundles;
    h_report.errors += stats->errors - page->reported.errors;
    page->reported = *stats;
}
/* ---------- 原生静默场景：程序痕迹清理 + 自毁接线 ---------- */
static CX_SILENT h_silent;
static BOOL h_silent_active = FALSE;
/* 自毁兜底状态：关机自毁、开机续删登记与强制关机保障共用一份待删清单。 */
static CX_PURGE h_purge;
static BOOL h_purge_ready = FALSE;
static BOOL h_shutdown_pending = FALSE;
static volatile LONG h_purge_dispatching = 0;
static CRITICAL_SECTION h_destruct_lock;
static BOOL h_destruct_lock_ready = FALSE;
static CX_WIPE h_wipe;
static BOOL h_wipe_ready = FALSE;
static BOOL h_dll_proxy_mode = FALSE;
/* 客户端静态导入表里确实有代理载体 DLL（= plan.proxyUsable）。host-session.inc 结尾判定
   「代理日志缺失是否等于失败」时必须靠它区分两种完全不同的情形，所以提到全局。 */
static BOOL h_proxy_carrier_expected = FALSE;
static WCHAR h_pipe_extra_args[512];
static BOOL h_proxy_auto_installed;
static DWORD h_proxy_install_error;
static WCHAR h_gui_inject_mode[16];
static WCHAR h_gui_proxy_carrier[16];
static BOOL h_gui_mode_chosen;
static BOOL h_same(const WCHAR *a, const WCHAR *b);
static BOOL h_json_quote(char *out, DWORD cap, DWORD *at, const char *text, DWORD length);
static BOOL h_build_page_config(const CX_OPTIONS *options, const char *style, DWORD styleLength,
                                char **expression, DWORD *expressionLength, WCHAR *error, DWORD errorCap);
static BOOL h_proxy_target_auto;
static const WCHAR *const h_proxy_carriers[] = { L"winmm", L"version", L"uxtheme", L"msimg32", L"sensapi", L"oledlg", L"wtsapi32", L"wininet", L"crypt32", L"iphlpapi", L"oleacc" };
static const int h_proxy_carrier_count = 11;

static WCHAR h_proxy_target[16] = L"winmm";
static const WCHAR *h_proxy_dll_suffix(void) {
    static WCHAR suffix[32];
    int at = 0, i = 0;
    suffix[at++] = L'\\';
    while (h_proxy_target[i] && at < 24) suffix[at++] = h_proxy_target[i++];
    suffix[at++] = L'.'; suffix[at++] = L'd'; suffix[at++] = L'l'; suffix[at++] = L'l';
    suffix[at] = 0;
    return suffix;
}
static const WCHAR *h_proxy_marker_suffix(void) { return L"\\cxhook-proxy.marker"; }

static BOOL h_silent_simulate = FALSE;
static BOOL h_silent_done = FALSE;
static volatile LONG h_silent_destruct_requested = FALSE;
static CX_CLEANUP_PLAN *h_silent_plan = NULL;
static DWORD h_silent_next_tick = 0;
static BOOL h_destroy_ignored_reported = FALSE;
static WCHAR h_silent_parked[CX_CLEANUP_PATH_CAP];

static BOOL h_silent_join(WCHAR *dst, DWORD cap, const WCHAR *base, const WCHAR *suffix) {
    DWORD length;
    if (!h_copy(dst, cap, base)) return FALSE;
    length = (DWORD)h_wlen(dst);
    if (length + (DWORD)h_wlen(suffix) + 1 > cap) return FALSE;
    h_copy(dst + length, cap - length, suffix);
    return TRUE;
}

/* 程序痕迹根目录 = EXE 所在目录。 */
static BOOL h_silent_root(WCHAR *root, DWORD cap) {
    DWORD i = 0, last = 0;
    if (!h_exe_path[0]) return FALSE;
    while (h_exe_path[i]) { if (h_exe_path[i] == L'\\' || h_exe_path[i] == L'/') last = i; ++i; }
    if (!last || last + 1 > cap) return FALSE;
    for (i = 0; i < last; ++i) root[i] = h_exe_path[i];
    root[last] = 0;
    return TRUE;
}

/* 只信任发布包布局（EXE 同级有 SHA256SUMS.txt）：源码/构建目录只允许模拟，
   绝不把仓库里的构建产物当成程序痕迹删掉。判定逻辑在 silent.c，便于单测。 */

static BOOL h_cat(WCHAR *dst, DWORD cap, const WCHAR *src) {
    DWORD len = 0;
    if (!dst || !src || cap == 0) return FALSE;
    while (dst[len]) ++len;
    while (*src) { if (len + 1 >= cap) return FALSE; dst[len++] = *src++; }
    dst[len] = 0;
    return TRUE;
}

/* 生成随机文件名主干（8 位十六进制），避免固定 s.exe 被针对性查找。 */
static void h_random_stem(WCHAR *out, DWORD cap) {
    LARGE_INTEGER counter;
    DWORD seed, value;
    int i;
    if (!out || cap < 9) { if (out && cap) out[0] = 0; return; }
    QueryPerformanceCounter(&counter);
    seed = GetTickCount() ^ (GetCurrentProcessId() * 2654435761u) ^ (DWORD)counter.LowPart ^ (DWORD)counter.HighPart;
    if (!seed) seed = 0x9E3779B9u;
    value = seed;
    for (i = 0; i < 8; ++i) {
        static const WCHAR hex[] = L"0123456789abcdef";
        value ^= value << 13; value ^= value >> 17; value ^= value << 5;
        out[i] = hex[value & 0xF];
    }
    out[8] = 0;
}
/* 把自身复制到 %TEMP%\cx-<pid>\<随机>.exe，用原参数拉起副本（追加 --staged-boot）。 */
/* 镜像已经位于 %TEMP%\cx-* 时说明本进程就是副本：绝不再复制，避免无限递归。 */
static BOOL h_stage_under_temp(void) {
    WCHAR prefix[CX_CLEANUP_PATH_CAP];
    DWORD got, i = 0;
    if (!h_exe_path[0]) return FALSE;
    got = GetTempPathW(CX_CLEANUP_PATH_CAP, prefix);
    if (!got || got >= CX_CLEANUP_PATH_CAP - 4) return FALSE;
    prefix[got] = L'c'; prefix[got + 1] = L'x'; prefix[got + 2] = L'-'; prefix[got + 3] = 0;
    while (prefix[i] && h_exe_path[i]) {
        WCHAR a = prefix[i], b = h_exe_path[i];
        if (a >= L'A' && a <= L'Z') a = (WCHAR)(a - L'A' + L'a');
        if (b >= L'A' && b <= L'Z') b = (WCHAR)(b - L'A' + L'a');
        if (a != b) return FALSE;
        ++i;
    }
    return prefix[i] == 0;
}
static BOOL h_silent_stage(void) {
    WCHAR temp[CX_CLEANUP_PATH_CAP], dir[CX_CLEANUP_PATH_CAP], staged[CX_CLEANUP_PATH_CAP];
    WCHAR command[CX_CLEANUP_PATH_CAP * 3], number[16];
    LPWSTR *argv;
    int argc = 0;
    int i;
    BOOL ok = FALSE, created = FALSE;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    DWORD got;
    if (!h_exe_path[0]) return FALSE;
    got = GetTempPathW(CX_CLEANUP_PATH_CAP, temp);
    if (!got || got >= CX_CLEANUP_PATH_CAP) return FALSE;
    if (!h_copy(dir, CX_CLEANUP_PATH_CAP, temp) || !h_cat(dir, CX_CLEANUP_PATH_CAP, L"cx-")) return FALSE;
    wsprintfW(number, L"%lu", (unsigned long)GetCurrentProcessId());
    if (!h_cat(dir, CX_CLEANUP_PATH_CAP, number)) return FALSE;
    if (!CreateDirectoryW(dir, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return FALSE;
    if (!h_copy(staged, CX_CLEANUP_PATH_CAP, dir)) return FALSE;
    {
        WCHAR stem[16];
        h_random_stem(stem, 16);
        if (!h_cat(staged, CX_CLEANUP_PATH_CAP, L"\\") ||
            !h_cat(staged, CX_CLEANUP_PATH_CAP, stem) ||
            !h_cat(staged, CX_CLEANUP_PATH_CAP, L".exe")) return FALSE;
    }
    if (!CopyFileW(h_exe_path, staged, FALSE)) { RemoveDirectoryW(dir); return FALSE; }
    /* 副本打上 隐藏+系统 双属性：资源管理器默认（含"显示隐藏项"但未取消"隐藏受保护的操作系统文件"）都看不到；任务管理器/EDR 仍可见。 */
    SetFileAttributesW(staged, FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM);
    /* 原位配置（chaoxing-plus.json）必须跟着副本走，否则暂存启动会丢掉 clientPath 而转为全盘扫描。 */
    {
        WCHAR srcCfg[CX_CLEANUP_PATH_CAP], dstCfg[CX_CLEANUP_PATH_CAP], srcRoot[CX_CLEANUP_PATH_CAP];
        if (h_silent_root(srcRoot, CX_CLEANUP_PATH_CAP) &&
            h_copy(srcCfg, CX_CLEANUP_PATH_CAP, srcRoot) &&
            h_cat(srcCfg, CX_CLEANUP_PATH_CAP, L"\\chaoxing-plus.json") &&
            GetFileAttributesW(srcCfg) != INVALID_FILE_ATTRIBUTES &&
            h_copy(dstCfg, CX_CLEANUP_PATH_CAP, dir) &&
            h_cat(dstCfg, CX_CLEANUP_PATH_CAP, L"\\chaoxing-plus.json")) {
            CopyFileW(srcCfg, dstCfg, FALSE);
        }
    }
    argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) { DeleteFileW(staged); RemoveDirectoryW(dir); return FALSE; }
    if (h_copy(command, CX_CLEANUP_PATH_CAP * 3, L"\"") &&
        h_cat(command, CX_CLEANUP_PATH_CAP * 3, staged) &&
        h_cat(command, CX_CLEANUP_PATH_CAP * 3, L"\"")) {
        for (i = 1; i < argc; ++i) {
            if (!h_cat(command, CX_CLEANUP_PATH_CAP * 3, L" \"") ||
                !h_cat(command, CX_CLEANUP_PATH_CAP * 3, argv[i]) ||
                !h_cat(command, CX_CLEANUP_PATH_CAP * 3, L"\"")) { command[0] = 0; break; }
        }
    {
        /* 不复制配置文件：副本通过 --config 直接读原目录的 chaoxing-plus.json（用户显式传 --config 时不覆盖）。 */
        BOOL hasConfig = FALSE;
        WCHAR cfgRoot[CX_CLEANUP_PATH_CAP], cfgPath[CX_CLEANUP_PATH_CAP];
        for (i = 1; i < argc; ++i) {
            const WCHAR *a = argv[i];
            if (a[0] == L'-' && a[1] == L'-' && a[2] == L'c' && a[3] == L'o' && a[4] == L'n' &&
                a[5] == L'f' && a[6] == L'i' && a[7] == L'g' && a[8] == 0) hasConfig = TRUE;
        }
        if (!hasConfig && h_silent_root(cfgRoot, CX_CLEANUP_PATH_CAP) &&
            h_copy(cfgPath, CX_CLEANUP_PATH_CAP, cfgRoot) &&
            h_cat(cfgPath, CX_CLEANUP_PATH_CAP, L"\\chaoxing-plus.json") &&
            GetFileAttributesW(cfgPath) != INVALID_FILE_ATTRIBUTES) {
            if (h_cat(command, CX_CLEANUP_PATH_CAP * 3, L" --config \"")) {
                if (h_cat(command, CX_CLEANUP_PATH_CAP * 3, cfgPath)) {
                    h_cat(command, CX_CLEANUP_PATH_CAP * 3, L"\"");
                }
            }
        }
    }
        if (command[0] && h_cat(command, CX_CLEANUP_PATH_CAP * 3, L" --staged-boot")) {
            WCHAR auxSn[9];
            BOOL hasAuxSn = cx_aux_device_sn_get_w(auxSn);
            if (hasAuxSn) {
                (void)(h_cat(command, CX_CLEANUP_PATH_CAP * 3, L" --aux-device-sn ") &&
                       h_cat(command, CX_CLEANUP_PATH_CAP * 3, auxSn));
            }
            ZeroMemory(&si, sizeof(si));
            si.cb = sizeof(si);
                si.dwFlags = STARTF_USESTDHANDLES;
                si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
                si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
                si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
            ZeroMemory(&pi, sizeof(pi));
            if (h_script_bootstrap_present && h_script_bootstrap_reexport[0])
                SetEnvironmentVariableW(L"CXPLUS_SCRIPT_BOOTSTRAP_B64", h_script_bootstrap_reexport);
            if (hasAuxSn)
                SetEnvironmentVariableW(L"CXPLUS_AUX_DEVICE_SN", auxSn);
            created = CreateProcessW(staged, command, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
            if (h_script_bootstrap_present) {
                SetEnvironmentVariableW(L"CXPLUS_SCRIPT_BOOTSTRAP_B64", NULL);
                if (created) SecureZeroMemory(h_script_bootstrap_reexport, sizeof(h_script_bootstrap_reexport));
            }
            if (created) {
                CloseHandle(pi.hThread);
                /* 模拟/调试模式：父进程等待副本，否则副本还没附加控制台父进程就已退出，日志全丢。 */
                /* 副本通过 STARTF_USESTDHANDLES 继承控制台，父进程无需等待，避免以编译目录路径常驻。 */
                CloseHandle(pi.hProcess);
                ok = TRUE;
            }
        }
    }
    if (!ok) { DeleteFileW(staged); RemoveDirectoryW(dir); }
    LocalFree(argv);
    return ok;
}
/* 诊断用：用匿名管道启动 cmd 并读回 stdout，验证"继承句柄启动"在本机可用。 */
/* 诊断：以 --remote-debugging-pipe 启动客户端，发一条 Browser.getVersion 并读回响应。 */
static int h_pipe_client_test(const WCHAR *clientPath) {
    WCHAR command[1024];
    SECURITY_ATTRIBUTES sa;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    HANDLE childIn = NULL, parentWrite = NULL, parentRead = NULL, childOut = NULL;
    char *reply = NULL;
    DWORD replyLength = 0;
    DWORD index = 0;
    int status;
    BOOL ok = FALSE;
    int elevationRequired = 0;
    static const char request[] = "{\"id\":1,\"method\":\"Browser.getVersion\"}";
    if (!clientPath || !*clientPath) { h_print(L"pipe-client: missing client path"); return 0; }
    {
        static const WCHAR tail[] = L" --remote-debugging-pipe";
        DWORD k = 0;
        index = 0;
        command[index++] = L'"';
        for (k = 0; clientPath[k] && index < 800; ++k) command[index++] = clientPath[k];
        command[index++] = L'"';
        for (k = 0; tail[k] && index < 1000; ++k) command[index++] = tail[k];
        command[index] = 0;
    }
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;
    if (!CreatePipe(&childIn, &parentWrite, &sa, 65536)) { h_print(L"pipe-client: stdin pipe failed"); return 0; }
    if (!CreatePipe(&parentRead, &childOut, &sa, 65536)) { h_print(L"pipe-client: stdout pipe failed"); CloseHandle(childIn); CloseHandle(parentWrite); return 0; }
    SetHandleInformation(parentWrite, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(parentRead, HANDLE_FLAG_INHERIT, 0);
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = childIn;
    si.hStdOutput = childOut;
    si.hStdError = childOut;
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(NULL, command, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        WCHAR msg[96];
        DWORD launchCode = GetLastError();
        wsprintfW(msg, L"pipe-client: CreateProcess failed (%lu): ", (unsigned long)launchCode); h_print(msg); h_print(command);
        if (launchCode == ERROR_ELEVATION_REQUIRED) { elevationRequired = 1; goto done; }
        if (msg[0]) h_print(msg);
        goto done;
    }
    CloseHandle(pi.hThread);
    CloseHandle(childIn); childIn = NULL;
    CloseHandle(childOut); childOut = NULL;
    Sleep(1500);
    if (!net_pipe_send_frame(parentWrite, request, (DWORD)sizeof(request) - 1)) {
        h_print(L"pipe-client: send failed");
        goto done;
    }
    status = net_pipe_recv_frame(parentRead, &reply, &replyLength, 8000);
    if (status == 1 && reply && replyLength) {
        WCHAR wide[512];
        int wideLength = MultiByteToWideChar(CP_UTF8, 0, reply, (int)replyLength, wide, 500);
        if (wideLength > 0) { wide[wideLength] = 0; h_print(L"pipe-client: "); h_print(wide); }
        ok = TRUE;
    } else if (status == 0) {
        h_print(L"pipe-client: timeout waiting for response");
    } else {
        h_print(L"pipe-client: read failed");
    }
done:
    if (pi.hProcess) {
        TerminateProcess(pi.hProcess, 0);
        CloseHandle(pi.hProcess);
        pi.hProcess = NULL;
    }
    if (reply) net_free(reply);
    if (childIn) CloseHandle(childIn);
    if (childOut) CloseHandle(childOut);
    if (parentWrite) CloseHandle(parentWrite);
    if (parentRead) CloseHandle(parentRead);
    if (elevationRequired) return 740;
    return ok ? 1 : 0;
}

static BOOL h_pe_rva_to_offset(const IMAGE_SECTION_HEADER *sections, DWORD count, DWORD rva, DWORD *outOffset) {
    DWORD i;
    if (!sections || !outOffset) return FALSE;
    for (i = 0; i < count; ++i) {
        DWORD span = sections[i].Misc.VirtualSize ? sections[i].Misc.VirtualSize : sections[i].SizeOfRawData;
        if (rva >= sections[i].VirtualAddress && span && (rva - sections[i].VirtualAddress) < span) {
            DWORD delta = rva - sections[i].VirtualAddress;
            if (delta >= sections[i].SizeOfRawData) return FALSE;
            *outOffset = sections[i].PointerToRawData + delta;
            return TRUE;
        }
    }
    return FALSE;
}

/* 判断 PE 的导入表里是否引用了指定 DLL（兼容 PE32/PE32+，不区分大小写，含链式导入忽略）。 */
static BOOL h_pe_imports_dll(const WCHAR *path, const WCHAR *dllName) {
    HANDLE file;
    IMAGE_DOS_HEADER dos;
    DWORD signature = 0, read = 0, importRva = 0, importOffset = 0, sectionCount = 0;
    IMAGE_FILE_HEADER fileHeader;
    IMAGE_SECTION_HEADER *sections = NULL;
    LONG optOffset, sectionsOffset;
    WORD magic = 0;
    BOOL found = FALSE;
    char target[64];
    int targetLength = 0;
    if (!path || !dllName) return FALSE;
    {
        int i;
        for (i = 0; dllName[i] && i < 63; ++i) {
            char ch = (char)dllName[i];
            if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
            target[targetLength++] = ch;
        }
        target[targetLength] = 0;
    }
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    if (!ReadFile(file, &dos, sizeof(dos), &read, NULL) || read != sizeof(dos)
        || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < (LONG)sizeof(IMAGE_DOS_HEADER)) goto done;
    if (SetFilePointer(file, dos.e_lfanew, NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER) goto done;
    if (!ReadFile(file, &signature, sizeof(signature), &read, NULL) || read != sizeof(signature)
        || signature != IMAGE_NT_SIGNATURE) goto done;
    if (!ReadFile(file, &fileHeader, sizeof(fileHeader), &read, NULL) || read != sizeof(fileHeader)) goto done;
    optOffset = dos.e_lfanew + (LONG)sizeof(DWORD) + (LONG)sizeof(IMAGE_FILE_HEADER);
    if (fileHeader.SizeOfOptionalHeader < sizeof(WORD)) goto done;
    if (!ReadFile(file, &magic, sizeof(magic), &read, NULL) || read != sizeof(magic)) goto done;
    if (SetFilePointer(file, optOffset, NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER) goto done;
    if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
        IMAGE_OPTIONAL_HEADER32 opt32;
        DWORD need = (DWORD)((const BYTE *)&opt32.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT] - (const BYTE *)&opt32) + (DWORD)sizeof(IMAGE_DATA_DIRECTORY);
        if (fileHeader.SizeOfOptionalHeader < need || need > sizeof(opt32)) goto done;
        ZeroMemory(&opt32, sizeof(opt32));
        if (!ReadFile(file, &opt32, need, &read, NULL) || read != need) goto done;
        if (opt32.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_IMPORT)
            importRva = opt32.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    } else if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        IMAGE_OPTIONAL_HEADER64 opt64;
        DWORD need = (DWORD)((const BYTE *)&opt64.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT] - (const BYTE *)&opt64) + (DWORD)sizeof(IMAGE_DATA_DIRECTORY);
        if (fileHeader.SizeOfOptionalHeader < need || need > sizeof(opt64)) goto done;
        ZeroMemory(&opt64, sizeof(opt64));
        if (!ReadFile(file, &opt64, need, &read, NULL) || read != need) goto done;
        if (opt64.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_IMPORT)
            importRva = opt64.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress;
    } else goto done;
    sectionCount = fileHeader.NumberOfSections;
    sectionsOffset = optOffset + (LONG)fileHeader.SizeOfOptionalHeader;
    if (importRva && sectionCount && sectionCount <= 256) {
        DWORD offset, descIndex;
        sections = (IMAGE_SECTION_HEADER *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)sectionCount * sizeof(IMAGE_SECTION_HEADER));
        if (!sections) goto done;
        if (SetFilePointer(file, sectionsOffset, NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER) goto done;
        if (!ReadFile(file, sections, (DWORD)(sectionCount * sizeof(IMAGE_SECTION_HEADER)), &read, NULL)
            || read != (DWORD)(sectionCount * sizeof(IMAGE_SECTION_HEADER))) goto done;
        if (!h_pe_rva_to_offset(sections, sectionCount, importRva, &importOffset)) goto done;
        offset = importOffset;
        for (descIndex = 0; descIndex < 4096; ++descIndex) {
            IMAGE_IMPORT_DESCRIPTOR descriptor;
            DWORD pos = 0;
            if (SetFilePointer(file, (LONG)offset, NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER) break;
            if (!ReadFile(file, &descriptor, sizeof(descriptor), &read, NULL) || read != sizeof(descriptor) || !descriptor.Name) break;
            if (h_pe_rva_to_offset(sections, sectionCount, descriptor.Name, &pos)) {
                char moduleName[64];
                DWORD got = 0;
                if (SetFilePointer(file, (LONG)pos, NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER &&
                    ReadFile(file, moduleName, 63, &got, NULL) && got) {
                    int k = 0, same = 1;
                    moduleName[got < 63 ? got : 63] = 0;
                    while (moduleName[k] || target[k]) {
                        char a = moduleName[k];
                        if (a >= 'A' && a <= 'Z') a = (char)(a - 'A' + 'a');
                        if (a != target[k]) { same = 0; break; }
                        ++k;
                    }
                    if (same) { found = TRUE; break; }
                }
            }
            offset += sizeof(descriptor);
        }
    }
done:
    if (sections) HeapFree(GetProcessHeap(), 0, sections);
    CloseHandle(file);
    return found;
}
/* 把 winmm 代理安装到客户端目录（默认取宿主同目录的 winmm.dll）。 */
static BOOL h_proxy_file_present(const WCHAR *clientPath) {
    WCHAR path[CX_CLEANUP_PATH_CAP];
    DWORD cut = 0, k;
    if (!clientPath || !h_copy(path, CX_CLEANUP_PATH_CAP, clientPath)) return FALSE;
    for (k = 0; path[k]; ++k) if (path[k] == L'\\') cut = k;
    for (k = 0; k < cut && k + 1 < CX_CLEANUP_PATH_CAP; ++k) { }
    path[cut] = 0;
    if (!h_cat(path, CX_CLEANUP_PATH_CAP, h_proxy_dll_suffix())) return FALSE;
    return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}
/* KnownDLLs 里的名字会被系统强制从 System32 加载，应用目录的同名 DLL 不起作用。
   这里维护一份实测清单（imm32 已在 KnownDLLs 中，无法作为载体）。 */
static BOOL h_carrier_is_known_dll(const WCHAR *name) {
    /* 先查注册表（系统真实名单），失败再回退下面的内置表。 */
    {
        HKEY key;
        WCHAR expected[64];
        DWORD index = 0;
        int at = 0;
        if (name && *name) {
            while (name[at] && at < 56) { expected[at] = name[at]; ++at; }
            expected[at++] = L'.'; expected[at++] = L'd'; expected[at++] = L'l'; expected[at++] = L'l'; expected[at] = 0;
            if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\KnownDLLs",
                              0, KEY_READ, &key) == ERROR_SUCCESS) {
                for (;;) {
                    WCHAR valueName[64];
                    WCHAR valueData[128];
                    DWORD nameLength = 64, dataLength = sizeof(valueData) - sizeof(WCHAR), type = 0;
                    if (RegEnumValueW(key, index++, valueName, &nameLength, NULL, &type,
                                      (LPBYTE)valueData, &dataLength) != ERROR_SUCCESS) break;
                    if (type != REG_SZ && type != REG_EXPAND_SZ) continue;
                    valueData[dataLength / sizeof(WCHAR)] = 0;
                    if (h_same(valueData, expected)) { RegCloseKey(key); return TRUE; }
                }
                RegCloseKey(key);
            }
        }
    }
    static const WCHAR *const denied[] = {
        L"imm32", L"kernel32", L"user32", L"gdi32", L"advapi32", L"ole32", L"oleaut32",
        L"shell32", L"shlwapi", L"comdlg32", L"comctl32", L"rpcrt4", L"ws2_32", L"msvcrt",
        L"ntdll", L"userenv", L"msvcrt20"
    };
    int i;
    if (!name) return FALSE;
    for (i = 0; i < (int)(sizeof(denied) / sizeof(denied[0])); ++i) {
        if (h_same(name, denied[i])) return TRUE;
    }
    return FALSE;
}
/* auto 载体选择：按客户端导入表挑一个能用的代理 DLL（跳过 KnownDLLs）。 */
static BOOL h_proxy_payload_available(const WCHAR *carrier);
static BOOL h_proxy_dll_name(const WCHAR *carrier, WCHAR *dll, DWORD cap);
static void h_resolve_proxy_target(const WCHAR *clientPath) {
    int i;
    for (i = 0; i < h_proxy_carrier_count; ++i) {
        WCHAR dll[32];
        int k = 0;
        while (h_proxy_carriers[i][k] && k < 24) { dll[k] = h_proxy_carriers[i][k]; ++k; }
        dll[k++] = L'.'; dll[k++] = L'd'; dll[k++] = L'l'; dll[k++] = L'l'; dll[k] = 0;
        if (h_carrier_is_known_dll(h_proxy_carriers[i])) continue;
        if (!h_proxy_payload_available(h_proxy_carriers[i])) continue;
        if (h_pe_imports_dll(clientPath, dll)) { h_copy(h_proxy_target, 16, h_proxy_carriers[i]); return; }
    }
    h_copy(h_proxy_target, 16, L"winmm");
}
/* 目标位置的 <carrier>.dll 是否可被我们使用：不存在，或存在且 marker 是我们写的。 */
static BOOL h_proxy_destination_free(const WCHAR *targetDir) {
    WCHAR path[CX_CLEANUP_PATH_CAP];
    WCHAR marker[CX_CLEANUP_PATH_CAP];
    if (!h_copy(path, CX_CLEANUP_PATH_CAP, targetDir) || !h_cat(path, CX_CLEANUP_PATH_CAP, h_proxy_dll_suffix())) return FALSE;
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return TRUE;
    if (!h_copy(marker, CX_CLEANUP_PATH_CAP, targetDir) || !h_cat(marker, CX_CLEANUP_PATH_CAP, L"\\cxhook-proxy.marker")) return FALSE;
    return GetFileAttributesW(marker) != INVALID_FILE_ATTRIBUTES;
}
static BOOL h_proxy_named_destination_free(const WCHAR *targetDir, const WCHAR *carrier) {
    WCHAR path[CX_CLEANUP_PATH_CAP];
    WCHAR marker[CX_CLEANUP_PATH_CAP];
    WCHAR dll[32];
    if (!targetDir || !carrier || !carrier[0] || !h_proxy_dll_name(carrier, dll, 32)) return FALSE;
    if (!h_copy(path, CX_CLEANUP_PATH_CAP, targetDir) || !h_cat(path, CX_CLEANUP_PATH_CAP, L"\\") ||
        !h_cat(path, CX_CLEANUP_PATH_CAP, dll)) return FALSE;
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) return TRUE;
    if (!h_copy(marker, CX_CLEANUP_PATH_CAP, targetDir) || !h_cat(marker, CX_CLEANUP_PATH_CAP, L"\\cxhook-proxy.marker")) return FALSE;
    return GetFileAttributesW(marker) != INVALID_FILE_ATTRIBUTES;
}
static BOOL h_install_proxy(const CX_OPTIONS *options);
/* A denied proxy install is only worth a UAC restart when the client itself
   will run elevated anyway; otherwise the denial is a real, reportable
   failure that elevation would not fix for this launch. */
static BOOL h_proxy_needs_elevation(const CX_OPTIONS *options, DWORD installError);
/* 内嵌代理：发布包只有单个 EXE，winmm 代理作为 RCDATA 随 EXE 发布，
   用到 dll-proxy 时才释放到客户端目录。 */
static BOOL h_proxy_dll_name(const WCHAR *carrier, WCHAR *dll, DWORD cap) {
    int k = 0;
    if (!carrier || !carrier[0] || !dll || cap < 12) return FALSE;
    while (carrier[k] && k < 24 && (DWORD)(k + 6) < cap) { dll[k] = carrier[k]; ++k; }
    dll[k++] = L'.'; dll[k++] = L'd'; dll[k++] = L'l'; dll[k++] = L'l'; dll[k] = 0;
    return TRUE;
}
static BOOL h_embedded_proxy_available(const WCHAR *carrier) {
    WCHAR dll[32];
    return h_proxy_dll_name(carrier, dll, 32) && cx_asset_proxy_exists(dll);
}
static BOOL h_write_embedded_proxy(const WCHAR *carrier, const WCHAR *target) {
    WCHAR dll[32];
    char *data = NULL;
    DWORD length = 0, written = 0, writeError = 0;
    HANDLE file;
    BOOL ok;
    if (!h_proxy_dll_name(carrier, dll, 32)) return FALSE;
    if (!cx_asset_load_proxy(dll, &data, &length, NULL, 0)) return FALSE;
    file = CreateFileW(target, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        h_proxy_install_error = GetLastError();
        HeapFree(GetProcessHeap(), 0, data);
        return FALSE;
    }
    ok = WriteFile(file, data, length, &written, NULL) != 0 && written == length;
    if (!ok) writeError = GetLastError();
    CloseHandle(file);
    HeapFree(GetProcessHeap(), 0, data);
    if (!ok) {
        h_proxy_install_error = writeError;
        DeleteFileW(target);
    }
    return ok;
}
/* 开发树/旧布局的外置代理优先；找不到就回退内嵌资源。 */
static BOOL h_find_external_proxy(const WCHAR *carrier, WCHAR *source, DWORD cap) {
    static const WCHAR *const forms[] = {
        L"\\%s-proxy.dll", L"\\%s.dll", L"\\hook\\%s.dll",
        L"\\..\\hook\\%s.dll", L"\\..\\..\\native-build\\hook\\%s.dll"
    };
    WCHAR hostDir[CX_CLEANUP_PATH_CAP];
    WCHAR name[16];
    int i, k = 0;
    if (!carrier || !carrier[0] || !source || cap < 2) return FALSE;
    while (carrier[k] && k < 15) { name[k] = carrier[k]; ++k; }
    name[k] = 0;
    if (!h_parent_dir(h_exe_path, hostDir, CX_CLEANUP_PATH_CAP)) return FALSE;
    for (i = 0; i < (int)(sizeof(forms) / sizeof(forms[0])); ++i) {
        WCHAR tail[CX_CLEANUP_PATH_CAP];
        wsprintfW(tail, forms[i], name);
        if (!h_copy(source, cap, hostDir) || !h_cat(source, cap, tail)) continue;
        if (GetFileAttributesW(source) != INVALID_FILE_ATTRIBUTES) return TRUE;
    }
    source[0] = 0;
    return FALSE;
}
static BOOL h_proxy_payload_available(const WCHAR *carrier) {
    static WCHAR probe[CX_CLEANUP_PATH_CAP];
    return h_find_external_proxy(carrier, probe, CX_CLEANUP_PATH_CAP) || h_embedded_proxy_available(carrier);
}
/* 自愈是否有意义：端口被别的进程占用时不要重试（换代理也没用，还可能干扰别人）。 */
static BOOL h_selfheal_worthwhile(void) {
    if (h_silent_done && InterlockedCompareExchange(&h_silent_destruct_requested, FALSE, FALSE)) return FALSE;
    if (h_report.stopReason && (!lstrcmpA(h_report.stopReason, "client-exit")
        || !lstrcmpA(h_report.stopReason, "client-exit-before-endpoint"))) return FALSE;
    if (h_report.endpointProbe.listenerSeen) return FALSE;
    if (h_report.endpointProbe.reasonCounts[CX_ENDPOINT_LISTENER_NOT_OWNED] > 0) return FALSE;
    if (h_report.endpointProbe.reasonCounts[CX_ENDPOINT_HTTP_FAILED] > 0) return FALSE;
    return TRUE;
}
/* 端口方式没拿到端点时，尝试改用 settings-only 代理重试一次（自愈）。 */
static BOOL h_selfheal_retry(const CX_OPTIONS *options, HANDLE *clientProcess) {
    if (h_dll_proxy_mode) return FALSE;
    if (options->injectModeSet && !h_same(options->injectMode, L"auto")) return FALSE;
    if (options->attachPortSet) return FALSE;
    /* 先停掉本次启动的客户端并关闭旧句柄，避免两个实例并存或句柄泄漏。 */
    if (clientProcess && *clientProcess) {
        TerminateProcess(*clientProcess, 0);
        WaitForSingleObject(*clientProcess, 5000);
        CloseHandle(*clientProcess);
        *clientProcess = NULL;
    }
    /* 等实例彻底退出，否则启动前的实例检查会判定为"已在运行"。 */
    {
        int wait = 0;
        DWORD running = 1;
        WCHAR waitError[256];
        while (wait < 25) {
            if (!proc_check_instances(h_selected_path, &running, waitError, 256)) break;
            if (!running) break;
            Sleep(200);
            ++wait;
        }
    }
    if (!h_install_proxy(options)) return FALSE;
    h_proxy_auto_installed = TRUE;
    h_dll_proxy_mode = TRUE;
    h_report.injectMode = "dll-proxy";
    /* 自愈同样要按代理通道验收：没有 cef_initialize 钩子证据就不算注入成功。 */
    h_report.injectEvidence.proxyHookRequired = TRUE;
    return TRUE;
}
static BOOL h_install_proxy(const CX_OPTIONS *options) {
    h_proxy_install_error = 0;
    if (options->proxyTarget[0]) h_copy(h_proxy_target, 16, options->proxyTarget);
    else if (h_gui_proxy_carrier[0] && !h_same(h_gui_proxy_carrier, L"auto")) h_copy(h_proxy_target, 16, h_gui_proxy_carrier);
    h_proxy_target_auto = (options->proxyTarget[0] == 0) || h_same(h_proxy_target, L"auto");
    if (h_proxy_target_auto) h_resolve_proxy_target(options->clientPath[0] ? options->clientPath : h_selected_path);
    else if (h_carrier_is_known_dll(h_proxy_target)) {
        h_print(L"install-proxy: 该名字在 KnownDLLs 里（系统强制从 System32 加载），应用目录放同名 DLL 无效；请换一个载体\n");
        return FALSE;
    }
    WCHAR source[CX_CLEANUP_PATH_CAP], targetDir[CX_CLEANUP_PATH_CAP], target[CX_CLEANUP_PATH_CAP];
    BOOL useEmbedded = FALSE;
    BOOL ok;
    source[0] = 0;
    if (options->proxySourceSet) {
        if (!h_copy(source, CX_CLEANUP_PATH_CAP, options->proxySource)) { h_print(L"install-proxy: invalid --proxy-source"); return FALSE; }
    } else if (h_find_external_proxy(h_proxy_target, source, CX_CLEANUP_PATH_CAP)) {
        useEmbedded = FALSE;
    } else if (h_embedded_proxy_available(h_proxy_target)) {
        useEmbedded = TRUE;
    } else {
        h_print(L"install-proxy: 内嵌代理不包含该载体；请用 --proxy-target 选择其他载体，或通过 --proxy-source 指定该载体的 DLL\n");
        return FALSE;
    }
    if (!useEmbedded && GetFileAttributesW(source) == INVALID_FILE_ATTRIBUTES) {
        h_print(L"install-proxy: proxy DLL not found at ");
        h_print(source);
        h_print(L"; build it with windows\\hook-source\\build-proxy.ps1 or pass --proxy-source");
        return FALSE;
    }
    if (options->clientPath[0]) {
        if (!h_parent_dir(options->clientPath, targetDir, CX_CLEANUP_PATH_CAP)) { h_print(L"install-proxy: cannot resolve client directory"); return FALSE; }
    } else if (h_selected_path[0]) {
        if (!h_parent_dir(h_selected_path, targetDir, CX_CLEANUP_PATH_CAP)) { h_print(L"install-proxy: cannot resolve client directory"); return FALSE; }
    } else {
        h_print(L"install-proxy: pass --client <CXExam.exe> to select the target client");
        return FALSE;
    }
    if (!h_copy(target, CX_CLEANUP_PATH_CAP, targetDir) || !h_cat(target, CX_CLEANUP_PATH_CAP, h_proxy_dll_suffix())) { h_print(L"install-proxy: path too long"); return FALSE; }
    /* 载体冲突：目标位置已有第三方同名 DLL 时，auto 模式换下一个可用载体，显式模式直接报错。 */
    if (!h_proxy_destination_free(targetDir)) {
        BOOL autoTarget = h_proxy_target_auto;
        int i, picked = -1;
        if (options->proxySourceSet) {
            h_print(L"install-proxy: 目标位置已有同名第三方 DLL，而 --proxy-source 指定了固定文件，无法换载体；请先清理或换目录\n");
            return FALSE;
        }
        if (autoTarget) {
            const WCHAR *conflictClient = options->clientPath[0] ? options->clientPath : h_selected_path;
            for (i = 0; i < h_proxy_carrier_count; ++i) {
                WCHAR dll[32];
                if (!h_proxy_named_destination_free(targetDir, h_proxy_carriers[i])) continue;
                if (!h_proxy_payload_available(h_proxy_carriers[i])) continue;
                if (h_carrier_is_known_dll(h_proxy_carriers[i])) continue;
                if (!h_proxy_dll_name(h_proxy_carriers[i], dll, 32)) continue;
                if (!h_pe_imports_dll(conflictClient, dll)) continue;
                h_copy(h_proxy_target, 16, h_proxy_carriers[i]);
                picked = i;
                break;
            }
        }
        if (picked < 0) {
            h_print(L"install-proxy: 目标位置已有同名的第三方 DLL，且没有我们的 marker；请换 --proxy-target 或先手工清理\n");
            return FALSE;
        }
        if (h_find_external_proxy(h_proxy_target, source, CX_CLEANUP_PATH_CAP)) useEmbedded = FALSE;
        else useEmbedded = h_embedded_proxy_available(h_proxy_target);
        if (!h_copy(target, CX_CLEANUP_PATH_CAP, targetDir) || !h_cat(target, CX_CLEANUP_PATH_CAP, h_proxy_dll_suffix())) { h_print(L"install-proxy: path too long"); return FALSE; }
        if (!options->quiet) { h_print(L"install-proxy: 载体冲突，改用 "); h_print(h_proxy_target); h_print(L"\n"); }
    }
    ok = useEmbedded ? h_write_embedded_proxy(h_proxy_target, target) : (CopyFileW(source, target, FALSE) != 0);
    if (!ok && !h_proxy_install_error) h_proxy_install_error = GetLastError();
    if (ok && options->proxyPortSet) {
        WCHAR portPath[CX_CLEANUP_PATH_CAP];
        HANDLE portFile;
        if (h_copy(portPath, CX_CLEANUP_PATH_CAP, targetDir) && h_cat(portPath, CX_CLEANUP_PATH_CAP, L"\\cxhook-port.txt")) {
            portFile = CreateFileW(portPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
            if (portFile != INVALID_HANDLE_VALUE) {
                char text[16];
                DWORD length = 0, written = 0;
                int value = options->proxyPort ? options->proxyPort : 9222;
                char digits[8];
                int n = 0;
                while (value > 0 && n < 7) { digits[n++] = (char)('0' + value % 10); value /= 10; }
                while (n > 0) text[length++] = digits[--n];
                text[length++] = '\r';
                text[length++] = '\n';
                WriteFile(portFile, text, length, &written, NULL);
                CloseHandle(portFile);
            }
        }
    }
    if (ok) {
        WCHAR markerPath[CX_CLEANUP_PATH_CAP];
        HANDLE markerFile;
        if (h_copy(markerPath, CX_CLEANUP_PATH_CAP, targetDir) && h_cat(markerPath, CX_CLEANUP_PATH_CAP, L"\\cxhook-proxy.marker")) {
            markerFile = CreateFileW(markerPath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
            if (markerFile != INVALID_HANDLE_VALUE) {
                DWORD written = 0;
                {
                    char markerText[64];
                    DWORD at = 0, k = 0;
                    static const char prefix[] = "cxhook-proxy\r\ncarrier=";
                    while (prefix[at]) { markerText[at] = prefix[at]; ++at; }
                    while (h_proxy_target[k] && at < 56) { markerText[at++] = (char)h_proxy_target[k++]; }
                    markerText[at++] = '\r'; markerText[at++] = '\n';
                    WriteFile(markerFile, markerText, at, &written, NULL);
                }
                CloseHandle(markerFile);
            }
        }
    }
    if (ok) {
        if (useEmbedded) {
            h_print(L"install-proxy: 已释放内嵌代理 -> ");
            h_print(target);
        } else {
            h_print(L"install-proxy: copied ");
            h_print(source);
            h_print(L" -> ");
            h_print(target);
        }
        h_print(L"\n");
    } else {
        DWORD code = h_proxy_install_error ? h_proxy_install_error : GetLastError();
        if (code == ERROR_ACCESS_DENIED || code == ERROR_PRIVILEGE_NOT_HELD || code == ERROR_WRITE_PROTECT) {
            h_print(L"install-proxy: access denied writing ");
            h_print(target);
            h_print(L" (run the host as administrator, or pick a user-writable client copy)\n");
        } else {
            WCHAR codeBuf[32];
            wsprintfW(codeBuf, L"%lu", (unsigned long)code);
            h_print(L"install-proxy: copy failed (");
            h_print(codeBuf);
            h_print(L") -> ");
            h_print(target);
            h_print(L"\n");
        }
    }
    return ok;
}
static BOOL h_proxy_needs_elevation(const CX_OPTIONS *options, DWORD installError) {
    if (!options || !h_selected_path[0]) return FALSE;
    if (installError != ERROR_ACCESS_DENIED && installError != ERROR_PRIVILEGE_NOT_HELD
        && installError != ERROR_WRITE_PROTECT) return FALSE;
    if (!cx_selection_client_will_elevate(h_selected_path)) return FALSE;
    return cx_elevation_can_restart(ERROR_ELEVATION_REQUIRED, options->noElevate, options->elevated);
}
/* 卸载代理：只有当目录里有安装标记时才删除，避免误删第三方的 winmm.dll。 */
static BOOL h_uninstall_proxy(const CX_OPTIONS *options) {
    if (options->proxyTarget[0]) h_copy(h_proxy_target, 16, options->proxyTarget);
    else if (h_gui_proxy_carrier[0] && !h_same(h_gui_proxy_carrier, L"auto")) h_copy(h_proxy_target, 16, h_gui_proxy_carrier);
    h_proxy_target_auto = (options->proxyTarget[0] == 0) || h_same(h_proxy_target, L"auto");
    if (h_proxy_target_auto) h_resolve_proxy_target(options->clientPath[0] ? options->clientPath : h_selected_path);
    WCHAR targetDir[CX_CLEANUP_PATH_CAP], dll[CX_CLEANUP_PATH_CAP], marker[CX_CLEANUP_PATH_CAP];
    BOOL removed = FALSE;
    if (options->clientPath[0]) {
        if (!h_parent_dir(options->clientPath, targetDir, CX_CLEANUP_PATH_CAP)) { h_print(L"uninstall-proxy: cannot resolve client directory"); return FALSE; }
    } else if (h_selected_path[0]) {
        if (!h_parent_dir(h_selected_path, targetDir, CX_CLEANUP_PATH_CAP)) { h_print(L"uninstall-proxy: cannot resolve client directory"); return FALSE; }
    } else {
        h_print(L"uninstall-proxy: pass --client <CXExam.exe> to select the target client");
        return FALSE;
    }
    if (!h_copy(marker, CX_CLEANUP_PATH_CAP, targetDir) || !h_cat(marker, CX_CLEANUP_PATH_CAP, L"\\cxhook-proxy.marker")) return FALSE;
    if (GetFileAttributesW(marker) == INVALID_FILE_ATTRIBUTES) {
        h_print(L"uninstall-proxy: marker not found; refusing to delete an unknown winmm.dll (use --install-proxy to place ours)");
        return FALSE;
    }
    /* marker 里记录了载体名（旧版 marker 无此行，则回落到当前目标）。 */
    {
        HANDLE markerRead = CreateFileW(marker, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (markerRead != INVALID_HANDLE_VALUE) {
            char text[128];
            DWORD got = 0;
            if (ReadFile(markerRead, text, 127, &got, NULL) && got > 0) {
                DWORD i;
                text[got] = 0;
                for (i = 0; i + 8 < got; ++i) {
                    if (text[i] == 'c' && text[i + 1] == 'a' && text[i + 2] == 'r' && text[i + 3] == 'r') {
                        DWORD j = i + 8, k = 0;
                        WCHAR name[16];
                        while (text[j] && text[j] != '\r' && text[j] != '\n' && k < 15) { name[k++] = (WCHAR)text[j++]; }
                        name[k] = 0;
                        if (k) h_copy(h_proxy_target, 16, name);
                        break;
                    }
                }
            }
            CloseHandle(markerRead);
        }
    }
    if (!h_copy(dll, CX_CLEANUP_PATH_CAP, targetDir) || !h_cat(dll, CX_CLEANUP_PATH_CAP, h_proxy_dll_suffix())) return FALSE;
    /* 客户端子进程可能短暂占用 winmm.dll：重试约 5 秒再判定失败。 */
    {
        int attempt;
        for (attempt = 0; attempt < 25 && !removed; ++attempt) {
            if (DeleteFileW(dll)) { removed = TRUE; break; }
            if (GetLastError() == ERROR_FILE_NOT_FOUND) { removed = TRUE; break; }
            Sleep(200);
        }
    }
    if (!removed) {
        DWORD code = GetLastError();
        if (code == ERROR_ACCESS_DENIED) {
            h_print(L"uninstall-proxy: winmm.dll 仍被占用（客户端仍在运行？），请关闭客户端后重试，或以管理员身份运行\n");
            return FALSE;
        }
    }
    DeleteFileW(marker);
    { WCHAR portPath[CX_CLEANUP_PATH_CAP]; if (h_copy(portPath, CX_CLEANUP_PATH_CAP, targetDir) && h_cat(portPath, CX_CLEANUP_PATH_CAP, L"\\cxhook-port.txt")) DeleteFileW(portPath); }
    if (removed) { h_print(L"uninstall-proxy: removed "); h_print(dll); }
    else { h_print(L"uninstall-proxy: winmm.dll was already absent"); }
    return TRUE;
}
/* 诊断第一步：spawn + 单次 Browser.getVersion，带阶段打印，用于定位管道链路阻塞点。 */
/* 管道 CDP 客户端：spawn / 单次调用 / 完整诊断序列。 */
typedef struct {
    HANDLE toChild;
    HANDLE fromChild;
    HANDLE process;
    DWORD pid;
    DWORD nextId;
    char sessionId[80];
} H_PIPE_CDP;

static DWORD h_pipe_open_error;
static BOOL h_pipe_open(H_PIPE_CDP *state, const WCHAR *clientPath) {
    SECURITY_ATTRIBUTES inherit;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    WCHAR command[1024];
    DWORD at = 0, k = 0;
    HANDLE childIn = NULL, childOut = NULL;
    if (!state || !clientPath || !*clientPath) return FALSE;
    ZeroMemory(state, sizeof(*state));
    state->nextId = 1;
    h_pipe_open_error = 0;
    command[at++] = L'"';
    for (k = 0; clientPath[k] && at < 900; ++k) command[at++] = clientPath[k];
    command[at++] = L'"';
    {
        static const WCHAR tail[] = L" --remote-debugging-pipe";
        for (k = 0; tail[k] && at < 1000; ++k) command[at++] = tail[k];
    }
    if (h_pipe_extra_args[0]) {
        DWORD e = 0;
        if (at + 1 < ARRAYSIZE(command)) command[at++] = L' ';
        while (h_pipe_extra_args[e] && at + 1 < ARRAYSIZE(command)) command[at++] = h_pipe_extra_args[e++];
    }
    command[at] = 0;
    inherit.nLength = sizeof(inherit);
    inherit.lpSecurityDescriptor = NULL;
    inherit.bInheritHandle = TRUE;
    if (!CreatePipe(&childIn, &state->toChild, &inherit, 65536)) return FALSE;
    if (!CreatePipe(&state->fromChild, &childOut, &inherit, 65536)) {
        CloseHandle(childIn); CloseHandle(state->toChild); state->toChild = NULL;
        return FALSE;
    }
    SetHandleInformation(state->toChild, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(state->fromChild, HANDLE_FLAG_INHERIT, 0);
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = childIn;
    si.hStdOutput = childOut;
    si.hStdError = childOut;
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(NULL, command, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        h_pipe_open_error = GetLastError();
        CloseHandle(childIn); CloseHandle(childOut);
        CloseHandle(state->toChild); CloseHandle(state->fromChild);
        state->toChild = NULL; state->fromChild = NULL;
        return FALSE;
    }
    CloseHandle(pi.hThread);
    CloseHandle(childIn);
    CloseHandle(childOut);
    state->process = pi.hProcess;
    state->pid = pi.dwProcessId;
    return TRUE;
}

static void h_pipe_close(H_PIPE_CDP *state) {
    if (!state) return;
    if (state->toChild) { CloseHandle(state->toChild); state->toChild = NULL; }
    if (state->fromChild) { CloseHandle(state->fromChild); state->fromChild = NULL; }
    if (state->process) { TerminateProcess(state->process, 0); CloseHandle(state->process); state->process = NULL; }
}

/* 严格校验 JSON 顶层整型字段 "id" 是否等于期望的请求 id。 */
static BOOL h_pipe_frame_matches_id(const char *frame, DWORD length, int expectedId) {
    JT *tokens;
    int count, idToken;
    BOOL matched = FALSE;
    if (!frame || !length) return FALSE;
    tokens = (JT *)HeapAlloc(GetProcessHeap(), 0, sizeof(JT) * 1024);
    if (!tokens) return FALSE;
    count = jparse(frame, (int)length, tokens, 1024);
    if (count > 0 && tokens[0].type == '{') {
        idToken = jkey(frame, tokens, 0, "id");
        if (idToken >= 0 && tokens[idToken].type == 'p'
            && jint(frame, tokens, idToken, -1) == expectedId) {
            matched = TRUE;
        }
    }
    HeapFree(GetProcessHeap(), 0, tokens);
    return matched;
}

/* 1 = 拿到对应 id 的响应；0 = 超时；-1 = 错误 */
static int h_pipe_call(H_PIPE_CDP *state, const char *method, const char *params, char **reply, DWORD timeoutMs) {
    char command[4096];
    char digits[16];
    DWORD at = 0, k;
    DWORD start;
    const char *cursor;
    int id;
    if (reply) *reply = NULL;
    if (!state || !state->toChild || !state->fromChild || !method) return -1;
    id = (int)state->nextId++;
    wsprintfA(digits, "%d", id);
    command[at++] = '{';
    command[at++] = '"'; command[at++] = 'i'; command[at++] = 'd'; command[at++] = '"'; command[at++] = ':';
    for (k = 0; digits[k]; ++k) command[at++] = digits[k];
    {
        static const char mid[] = ",\"method\":\"";
        for (k = 0; mid[k]; ++k) command[at++] = mid[k];
    }
    for (cursor = method; *cursor && at < 3900; ++cursor) command[at++] = *cursor;
    command[at++] = '"';
    if (state->sessionId[0]) {
        static const char sessionPrefix[] = ",\"sessionId\":\"";
        for (k = 0; sessionPrefix[k]; ++k) command[at++] = sessionPrefix[k];
        for (cursor = state->sessionId; *cursor && at < 3950; ++cursor) command[at++] = *cursor;
        command[at++] = '"';
    }
    if (params && *params) {
        static const char paramsPrefix[] = ",\"params\":";
        for (k = 0; paramsPrefix[k]; ++k) command[at++] = paramsPrefix[k];
        for (cursor = params; *cursor && at < 4000; ++cursor) command[at++] = *cursor;
    }
    command[at++] = '}';
    command[at] = 0;
    if (!net_pipe_send_frame(state->toChild, command, at)) return -1;
    start = GetTickCount();
    for (;;) {
        char *frame = NULL;
        DWORD frameLength = 0;
        DWORD elapsed, left;
        int status;
        elapsed = (DWORD)(GetTickCount() - start);
        if (timeoutMs && elapsed >= timeoutMs) return 0;
        left = timeoutMs ? (timeoutMs - elapsed) : 0;
        status = net_pipe_recv_frame(state->fromChild, &frame, &frameLength, left);
        if (status == 0) return 0;
        if (status < 0) return -1;
        if (frame && h_pipe_frame_matches_id(frame, frameLength, id)) {
            if (reply) *reply = frame; else net_free(frame);
            return 1;
        }
        if (frame) net_free(frame);
        if (timeoutMs && (DWORD)(GetTickCount() - start) >= timeoutMs) return 0;
    }
}

static void h_pipe_stage(const WCHAR *name) {
    h_print(L"stage: ");
    h_print(name);
    h_print(L"\n");
}

static BOOL h_pipe_stage2(const WCHAR *clientPath, const WCHAR *expression) {
    H_PIPE_CDP state;
    char *reply = NULL;
    if (!clientPath || !*clientPath) { h_print(L"pipe-call: missing path"); return FALSE; }
    h_pipe_stage(L"open");
    if (!h_pipe_open(&state, clientPath)) { h_print(L"pipe-call: open failed"); return FALSE; }
    Sleep(800);
    h_pipe_stage(L"getVersion");
    if (h_pipe_call(&state, "Browser.getVersion", NULL, &reply, 8000) != 1) { h_print(L"pipe-call: getVersion failed"); h_pipe_close(&state); return FALSE; }
    net_free(reply); reply = NULL;
    h_pipe_stage(L"getTargets");
    if (h_pipe_call(&state, "Target.getTargets", NULL, &reply, 8000) != 1) { h_print(L"pipe-call: getTargets failed"); h_pipe_close(&state); return FALSE; }
    net_free(reply); reply = NULL;
    h_pipe_stage(L"attach");
    if (h_pipe_call(&state, "Target.attachToTarget", "{\"targetId\":\"CXFIXTURE\",\"flatten\":true}", &reply, 8000) != 1) { h_print(L"pipe-call: attach failed"); h_pipe_close(&state); return FALSE; }
    {
        static const char marker[] = "\"sessionId\":\"";
        int offset = reply ? h_find_offset(reply, marker) : -1;
        char *found = (offset >= 0) ? reply + offset + (int)sizeof(marker) - 1 : NULL;
        if (found) {
            int n = 0;
            while (found[n] && found[n] != '"' && n < (int)sizeof(state.sessionId) - 1) { state.sessionId[n] = found[n]; ++n; }
            state.sessionId[n] = 0;
            h_print(L"stage: session=");
            {
                WCHAR wide[80];
                int wideLength = MultiByteToWideChar(CP_UTF8, 0, state.sessionId, -1, wide, 79);
                if (wideLength > 0) { wide[wideLength] = 0; h_print(wide); }
            }
            h_print(L"\n");
        }
    }
    net_free(reply); reply = NULL;
    h_pipe_stage(L"evaluate");
    {
        char evalParams[2048];
        char expressionA[1024];
        int copied = 0;
        if (expression && *expression) copied = WideCharToMultiByte(CP_UTF8, 0, expression, -1, expressionA, 1000, NULL, NULL);
        if (copied <= 1) lstrcpyA(expressionA, "1+1");
        wsprintfA(evalParams, "{\"expression\":\"%s\",\"returnByValue\":true}", expressionA);
        if (h_pipe_call(&state, "Runtime.evaluate", evalParams, &reply, 8000) != 1) { h_print(L"pipe-call: evaluate failed"); h_pipe_close(&state); return FALSE; }
    }
    net_free(reply);
    h_pipe_stage(L"done");
    h_pipe_close(&state);
    return TRUE;
}
static char *h_bundle_source(const char *bundle, DWORD length, DWORD *outLength);

/* cdp-pipe 主流程（第一阶段）：管道启动客户端、attach 目标、注入 bootstrap 源码。 */

/* Chromium 的 --remote-debugging-pipe 采用 NUL 结尾的 JSON 帧（Puppeteer 同款），
   与 4 字节长度前缀的管道帧不同。这里实现 NUL 帧的请求/响应。 */
static int h_pipe_write_nul(HANDLE handle, const char *payload, DWORD length) {
    DWORD written = 0;
    if (!handle || !payload) return 0;
    if (!WriteFile(handle, payload, length, &written, NULL) || written != length) return 0;
    {
        char terminator = 0;
        if (!WriteFile(handle, &terminator, 1, &written, NULL) || written != 1) return 0;
    }
    return 1;
}

static int h_pipe_call_nul(H_PIPE_CDP *state, const char *method, const char *params, char **reply, DWORD timeoutMs) {
    char *command;
    DWORD capacity, at = 0;
    DWORD start;
    char digits[16];
    int id;
    const char *cursor;
    DWORD k;
    if (reply) *reply = NULL;
    if (!state || !state->toChild || !state->fromChild || !method) return -1;
    capacity = (DWORD)(lstrlenA(method) + (params ? lstrlenA(params) : 0) + 512);
    command = (char *)HeapAlloc(GetProcessHeap(), 0, capacity);
    if (!command) return -1;
    id = (int)state->nextId++;
    wsprintfA(digits, "%d", id);
    command[at++] = '{';
    command[at++] = '"'; command[at++] = 'i'; command[at++] = 'd'; command[at++] = '"'; command[at++] = ':';
    for (k = 0; digits[k]; ++k) command[at++] = digits[k];
    {
        static const char mid[] = ",\"method\":\"";
        for (k = 0; mid[k]; ++k) command[at++] = mid[k];
    }
    for (cursor = method; *cursor && at + 512 < capacity; ++cursor) command[at++] = *cursor;
    command[at++] = '"';
    if (state->sessionId[0]) {
        static const char sessionPrefix[] = ",\"sessionId\":\"";
        for (k = 0; sessionPrefix[k]; ++k) command[at++] = sessionPrefix[k];
        for (cursor = state->sessionId; *cursor && at + 256 < capacity; ++cursor) command[at++] = *cursor;
        command[at++] = '"';
    }
    if (params && *params) {
        static const char paramsPrefix[] = ",\"params\":";
        for (k = 0; paramsPrefix[k]; ++k) command[at++] = paramsPrefix[k];
        for (cursor = params; *cursor && at + 8 < capacity; ++cursor) command[at++] = *cursor;
    }
    command[at++] = '}';
    command[at] = 0;
    if (!h_pipe_write_nul(state->toChild, command, at)) { HeapFree(GetProcessHeap(), 0, command); return -1; }
    HeapFree(GetProcessHeap(), 0, command);
    start = GetTickCount();
    {
        const DWORD bufferCap = (1u << 20);
        char *buffer = (char *)HeapAlloc(GetProcessHeap(), 0, bufferCap);
        DWORD used = 0;
        if (!buffer) return -1;
        for (;;) {
            DWORD available = 0, got = 0;
            if (!PeekNamedPipe(state->fromChild, NULL, 0, NULL, &available, NULL)) { HeapFree(GetProcessHeap(), 0, buffer); return -1; }
            if (available > 0) {
                DWORD want = available;
                if (used + want > bufferCap - 1) want = bufferCap - 1 - used;
                if (want == 0) { HeapFree(GetProcessHeap(), 0, buffer); return -1; }
                if (ReadFile(state->fromChild, buffer + used, want, &got, NULL) && got) {
                    used += got;
                    buffer[used] = 0;
                    for (;;) {
                        char *nul = (char *)h_memchr(buffer, 0, used);
                        DWORD frameLen, remaining, moveIdx;
                        if (!nul) break;
                        frameLen = (DWORD)(nul - buffer);
                        if (frameLen > 0 && h_pipe_frame_matches_id(buffer, frameLen, id)) {
                            char *out = (char *)HeapAlloc(GetProcessHeap(), 0, frameLen + 1);
                            if (out) { CopyMemory(out, buffer, frameLen); out[frameLen] = 0; }
                            HeapFree(GetProcessHeap(), 0, buffer);
                            if (reply) *reply = out; else if (out) HeapFree(GetProcessHeap(), 0, out);
                            return 1;
                        }
                        /* 逐帧消费：仅移除当前 NUL 帧，保留同一批读入的后续帧，避免吞掉紧随其后的响应。 */
                        remaining = used - (frameLen + 1);
                        for (moveIdx = 0; moveIdx < remaining; ++moveIdx) {
                            buffer[moveIdx] = buffer[frameLen + 1 + moveIdx];
                        }
                        used = remaining;
                        buffer[used] = 0;
                    }
                }
            }
            if (timeoutMs && (DWORD)(GetTickCount() - start) >= timeoutMs) {
                HeapFree(GetProcessHeap(), 0, buffer);
                return 0;
            }
            Sleep(5);
        }
    }
}
// h_pipe_bootstrap —— cdp-pipe 注入主流程。
//
// ⚠️ 状态说明（t129 IG5 复核实测，2026-11-13）：**已完整接线，但当前不可用**。
//
//	这条链路本身是完整的：分派（本文件 inject-mode 分支）→ h_pipe_open →
//	h_pipe_call → 本函数（launch → Target.getTargets → Target.attachToTarget →
//	bootstrap → bundle → 三次 Runtime.evaluate）。之前文档里「cdp-pipe 未接线」
//	的说法不准确 —— 未接线的外观来自它一直失败，而不是代码缺失。
//
//	真正的失败原因是**帧协议不符**：
//	  目标 libcef.dll 的 DevToolsPipeHandler 要求 CBOR envelope 封装
//	  （字符串证据：devtools_pipe_handler.cc 的 "Unexpected start of CBOR envelope"、
//	   devtools_session_encoding.cc 的 ConvertCBORToJSON / ConvertJSONToCBOR），
//	  而本函数发出的帧是**裸 JSON**（见 h_pipe_call 里手工拼 {"id":..,"method":..}）。
//	  ⇒ 服务端在解析首个字节时就拒绝，表现为连接建立后立刻失败。
//
//	注意这代 libcef 是**打过 CBOR 补丁的定制版**：CBOR DevTools 编码是 Chromium 79+
//	才引入的，不能按上游 Chromium 75 的行为推断。
//
//	要启用 cdp-pipe 需要实现 CBOR 编码（含字符串/整数/map/array 四种主类型），
//	成本高于收益（cdp-port 与 dll-proxy 已覆盖三代样本），故保持禁用。
//	injectModeSupport 里 cdp-pipe 报 false 是**准确的能力声明**，不是遗漏。
static BOOL h_pipe_bootstrap(const CX_OPTIONS *options, const char *bootstrap, DWORD bootstrapLength, const char *bundle, DWORD bundleLength, const char *style, DWORD styleLength, WCHAR *error, DWORD errorCap) {
    H_PIPE_CDP state;
    char *reply = NULL;
    char targetId[80];
    char *params = NULL;
    DWORD paramsCap, at = 0;
    int offset;
    BOOL ok = FALSE;
    targetId[0] = 0;
    if (!options->quiet) h_print(L"cdp-pipe: launching client with --remote-debugging-pipe\n");
    if (!h_pipe_open(&state, h_selected_path)) {
        if (h_pipe_open_error == ERROR_ELEVATION_REQUIRED) {
            h_needs_elevation = TRUE;
            h_error(error, errorCap, L"cdp-pipe: client requires administrator rights; requesting UAC");
        } else {
            {
                WCHAR diag[128];
                wsprintfW(diag, L"cdp-pipe: launch failed (Win32 %lu)", (unsigned long)h_pipe_open_error);
                h_error(error, errorCap, diag);
            }
        }
        return FALSE;
    }
    h_client_pid = state.pid;
    Sleep(1200);
    {
        int tryIndex = 0, status = 0;
        for (tryIndex = 0; tryIndex < 4; ++tryIndex) {
            status = h_pipe_call_nul(&state, "Target.getTargets", NULL, &reply, 6000);
            if (status != 1) status = h_pipe_call(&state, "Target.getTargets", NULL, &reply, 3000);
            if (status == 1) break;
            if (!options->quiet) {
                WCHAR diag[96];
                wsprintfW(diag, L"cdp-pipe: Target.getTargets attempt %d status %d\n", tryIndex + 1, status);
                h_print(diag);
            }
            Sleep(1500);
        }
        if (status != 1) { h_error(error, errorCap, L"cdp-pipe: Target.getTargets failed"); goto done; }
    }
    offset = h_find_offset(reply, "\"targetId\":\"");
    if (offset >= 0) {
        const char *cursor = reply + offset + (int)sizeof("\"targetId\":\"") - 1;
        int n = 0;
        while (cursor[n] && cursor[n] != '"' && n < (int)sizeof(targetId) - 1) { targetId[n] = cursor[n]; ++n; }
        targetId[n] = 0;
    }
    net_free(reply); reply = NULL;
    if (!targetId[0]) { h_error(error, errorCap, L"cdp-pipe: no page target found"); goto done; }
    paramsCap = (DWORD)lstrlenA(targetId) + 64;
    params = (char *)HeapAlloc(GetProcessHeap(), 0, paramsCap);
    if (!params) { h_error(error, errorCap, L"cdp-pipe: out of memory"); goto done; }
    at = 0;
    {
        static const char head[] = "{\"targetId\":\"";
        DWORD k;
        for (k = 0; head[k]; ++k) params[at++] = head[k];
        for (k = 0; targetId[k]; ++k) params[at++] = targetId[k];
        static const char tail[] = "\",\"flatten\":true}";
        for (k = 0; tail[k]; ++k) params[at++] = tail[k];
        params[at] = 0;
    }
    if (h_pipe_call_nul(&state, "Target.attachToTarget", params, &reply, 8000) != 1 && h_pipe_call(&state, "Target.attachToTarget", params, &reply, 4000) != 1) { h_error(error, errorCap, L"cdp-pipe: attachToTarget failed"); goto done; }
    offset = h_find_offset(reply, "\"sessionId\":\"");
    if (offset >= 0) {
        const char *cursor = reply + offset + (int)sizeof("\"sessionId\":\"") - 1;
        int n = 0;
        while (cursor[n] && cursor[n] != '"' && n < (int)sizeof(state.sessionId) - 1) { state.sessionId[n] = cursor[n]; ++n; }
        state.sessionId[n] = 0;
    }
    net_free(reply); reply = NULL;
    if (!state.sessionId[0]) { h_error(error, errorCap, L"cdp-pipe: attach returned no sessionId"); goto done; }
    /* 先下发页面配置（与 WebSocket 通道同一份表达式），再注入 bootstrap。 */
    if (state.sessionId[0]) {
        char *configExpression = NULL;
        DWORD configLength = 0;
        if (h_build_page_config(options, style, styleLength, &configExpression, &configLength, error, errorCap)) {
            DWORD cap2 = configLength * 6 + 256;
            char *configParams = (char *)HeapAlloc(GetProcessHeap(), 0, cap2);
            if (configParams) {
                DWORD at2 = 0, k2 = 0;
                static const char head[] = "{\"expression\":";
                static const char tail[] = ",\"returnByValue\":true}";
                for (k2 = 0; head[k2]; ++k2) configParams[at2++] = head[k2];
                if (h_json_quote(configParams, cap2, &at2, configExpression, configLength)) {
                    for (k2 = 0; tail[k2]; ++k2) configParams[at2++] = tail[k2];
                    configParams[at2] = 0;
                    if (h_pipe_call(&state, "Runtime.evaluate", configParams, &reply, 10000) == 1) {
                        net_free(reply);
                        reply = NULL;
                        h_ui_record("info", "pipe-config");
                    }
                }
                HeapFree(GetProcessHeap(), 0, configParams);
            }
            HeapFree(GetProcessHeap(), 0, configExpression);
        }
    }
    HeapFree(GetProcessHeap(), 0, params);
    paramsCap = bootstrapLength * 6 + 256;
    params = (char *)HeapAlloc(GetProcessHeap(), 0, paramsCap);
    if (!params) { h_error(error, errorCap, L"cdp-pipe: out of memory"); goto done; }
    at = 0;
    {
        static const char head[] = "{\"expression\":";
        DWORD k;
        for (k = 0; head[k]; ++k) params[at++] = head[k];
    }
    if (!h_json_quote(params, paramsCap, &at, bootstrap, bootstrapLength)) { h_error(error, errorCap, L"cdp-pipe: bootstrap too large"); goto done; }
    {
        static const char tail[] = ",\"returnByValue\":true}";
        DWORD k;
        for (k = 0; tail[k]; ++k) params[at++] = tail[k];
        params[at] = 0;
    }
    if (h_pipe_call(&state, "Runtime.evaluate", params, &reply, 15000) != 1) { h_error(error, errorCap, L"cdp-pipe: bootstrap evaluate failed"); goto done; }
    net_free(reply); reply = NULL;
    if (options->panelAllPages) {
        static const char panelExpr[] = "{\"expression\":\"window.__CX_WIN_PANEL_ALL_PAGES__=true\",\"returnByValue\":true}";
        char *panelReply = NULL;
        h_pipe_call(&state, "Runtime.evaluate", panelExpr, &panelReply, 8000);
        if (panelReply) net_free(panelReply);
    }    h_report.bootstraps += 1;
    if (!options->quiet) h_print(L"cdp-pipe: bootstrap injected\n");
    if (bundle && bundleLength) {
        char *wrapped = NULL;
        DWORD wrappedLength = 0;
        HeapFree(GetProcessHeap(), 0, params);
        params = NULL;
        wrapped = h_bundle_source(bundle, bundleLength, &wrappedLength);
        if (!wrapped) { h_error(error, errorCap, L"cdp-pipe: bundle wrap failed"); goto done; }
        paramsCap = wrappedLength * 6 + 256;
        params = (char *)HeapAlloc(GetProcessHeap(), 0, paramsCap);
        if (!params) { net_free(wrapped); h_error(error, errorCap, L"cdp-pipe: out of memory"); goto done; }
        at = 0;
        {
            static const char head[] = "{\"expression\":";
            DWORD k;
            for (k = 0; head[k]; ++k) params[at++] = head[k];
        }
        if (!h_json_quote(params, paramsCap, &at, wrapped, wrappedLength)) { net_free(wrapped); h_error(error, errorCap, L"cdp-pipe: bundle too large"); goto done; }
        net_free(wrapped);
        {
            static const char tail[] = ",\"returnByValue\":true}";
            DWORD k;
            for (k = 0; tail[k]; ++k) params[at++] = tail[k];
            params[at] = 0;
        }
        if (h_pipe_call(&state, "Runtime.evaluate", params, &reply, 15000) != 1) { h_error(error, errorCap, L"cdp-pipe: bundle evaluate failed"); goto done; }
        net_free(reply); reply = NULL;
        h_report.bundles += 1;
        if (!options->quiet) h_print(L"cdp-pipe: bundle injected\n");
    }
    ok = TRUE;
done:
    if (params) HeapFree(GetProcessHeap(), 0, params);
    if (reply) net_free(reply);
    h_pipe_close(&state);
    return ok;
}
/* 离线兼容性探测：不启动客户端，只读文件判断可用的注入通道。 */

/* 检查 PE 是否包含指定节（例如 Themida 加壳的 .themida）。 */
static BOOL h_pe_section_named(const WCHAR *path, const char *sectionName) {
    HANDLE file;
    IMAGE_DOS_HEADER dos;
    IMAGE_NT_HEADERS nt;
    DWORD read = 0, i;
    BOOL found = FALSE;
    if (!path || !sectionName) return FALSE;
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    if (!ReadFile(file, &dos, sizeof(dos), &read, NULL) || read != sizeof(dos) || dos.e_magic != IMAGE_DOS_SIGNATURE) { CloseHandle(file); return FALSE; }
    if (SetFilePointer(file, dos.e_lfanew, NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER) { CloseHandle(file); return FALSE; }
    if (!ReadFile(file, &nt, sizeof(nt), &read, NULL) || read != sizeof(nt) || nt.Signature != IMAGE_NT_SIGNATURE) { CloseHandle(file); return FALSE; }
    {
        IMAGE_SECTION_HEADER section;
        for (i = 0; i < nt.FileHeader.NumberOfSections; ++i) {
            if (!ReadFile(file, &section, sizeof(section), &read, NULL) || read != sizeof(section)) break;
            {
                int k = 0, same = 1;
                for (k = 0; k < 8; ++k) {
                    char a = (char)section.Name[k];
                    char b = sectionName[k];
                    if (a != b) { same = 0; break; }
                    if (!b) break;
                }
                if (same) { found = TRUE; break; }
            }
        }
    }
    CloseHandle(file);
    return found;
}
static BOOL h_file_contains(const WCHAR *path, const char *needle) {
    static char buffer[1 << 20];
    HANDLE file;
    DWORD got = 0, keep = 0;
    int needleLength;
    BOOL found = FALSE;
    if (!path || !needle) return FALSE;
    needleLength = (int)lstrlenA(needle);
    if (needleLength <= 0 || needleLength > 256) return FALSE;
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    for (;;) {
        DWORD chunk = 0;
        DWORD i;
        if (!ReadFile(file, buffer + keep, (DWORD)sizeof(buffer) - keep, &chunk, NULL) || chunk == 0) break;
        got = keep + chunk;
        for (i = 0; i + (DWORD)needleLength <= got; ++i) {
            int k = 0;
            while (k < needleLength && buffer[i + k] == needle[k]) ++k;
            if (k == needleLength) { found = TRUE; break; }
        }
        if (found) break;
        keep = (DWORD)(needleLength - 1);
        if (got > keep) CopyMemory(buffer, buffer + got - keep, keep);
    }
    CloseHandle(file);
    return found;
}

/* 大小写不敏感的文件内容查找（用于探测 PE 导入表里的 DLL 名）。 */
static BOOL h_file_contains_ci(const WCHAR *path, const char *needle) {
    static char buffer[1 << 20];
    static char lowerNeedle[256];
    HANDLE file;
    DWORD got = 0, keep = 0;
    int needleLength = 0, i;
    BOOL found = FALSE;
    if (!path || !needle) return FALSE;
    while (needle[needleLength] && needleLength < 255) {
        char ch = needle[needleLength];
        lowerNeedle[needleLength] = (ch >= 'A' && ch <= 'Z') ? (char)(ch - 'A' + 'a') : ch;
        ++needleLength;
    }
    lowerNeedle[needleLength] = 0;
    if (!needleLength) return FALSE;
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    for (;;) {
        DWORD chunk = 0;
        if (!ReadFile(file, buffer + keep, (DWORD)sizeof(buffer) - keep, &chunk, NULL) || chunk == 0) break;
        got = keep + chunk;
        for (i = 0; i + needleLength <= (int)got; ++i) {
            int k = 0;
            while (k < needleLength) {
                char ch = buffer[i + k];
                if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
                if (ch != lowerNeedle[k]) break;
                ++k;
            }
            if (k == needleLength) { found = TRUE; break; }
        }
        if (found) break;
        keep = (DWORD)(needleLength - 1);
        if (got > keep) CopyMemory(buffer, buffer + got - keep, keep);
    }
    CloseHandle(file);
    return found;
}
/* ---------- 注入通道规划：唯一的 auto 分派真源 ---------- */

/* auto 三段式（按三代真实客户端实测结论固定）：
   1. 客户端目录已有我们的代理（载体 DLL + cxhook-proxy.marker）→ 直接复用 dll-proxy，绝不覆盖；
   2. 客户端有 .themida 节（Themida 加壳吞掉命令行开关）→ 临时安装 dll-proxy，结束还原；
   3. 其余 → cdp-port（--remote-debugging-port 只在 libcef 开关表，宿主 EXE 无命中，可外部传入）。
   cdp-pipe 与 input 三代均不可用，auto 永不退回它们；显式选择会明确失败。 */
typedef enum H_INJECT_CHANNEL {
    H_INJECT_CHANNEL_CDP_PORT = 0,
    H_INJECT_CHANNEL_DLL_PROXY = 1
} H_INJECT_CHANNEL;

typedef enum H_INJECT_PLAN_REASON {
    H_INJECT_PLAN_PORTABLE = 0,      /* 未加壳：命令行端口 */
    H_INJECT_PLAN_PROXY_INSTALLED,   /* 已有我们的代理：复用 */
    H_INJECT_PLAN_PROXY_REQUIRED     /* 加壳：必须用代理 */
} H_INJECT_PLAN_REASON;

typedef struct H_INJECT_PLAN {
    H_INJECT_CHANNEL channel;
    H_INJECT_PLAN_REASON reason;
    BOOL proxyPresent;
    BOOL markerPresent;
    BOOL proxyUsable;   /* 客户端真的导入该载体，DLL 才会被加载 */
    BOOL packed;
} H_INJECT_PLAN;

static const char *h_inject_plan_reason_name(H_INJECT_PLAN_REASON reason) {
    switch (reason) {
        case H_INJECT_PLAN_PROXY_INSTALLED: return "proxy-installed";
        case H_INJECT_PLAN_PROXY_REQUIRED: return "proxy-required";
        default: return "portable";
    }
}
static const char *h_inject_channel_name(H_INJECT_CHANNEL channel) {
    return channel == H_INJECT_CHANNEL_DLL_PROXY ? "dll-proxy" : "cdp-port";
}
/* 从 cxhook-proxy.marker 读出载体名（"cxhook-proxy\r\ncarrier=winmm\r\n"）。
   返回 FALSE 表示 marker 缺失或格式不符——那种情况下不能认定"这是我们的代理"。 */
static BOOL h_read_proxy_carrier(const WCHAR *markerPath, WCHAR *carrier, DWORD cap) {
    HANDLE file;
    char text[64];
    DWORD got = 0, at, k = 0;
    static const char key[] = "carrier=";
    if (!markerPath || !carrier || cap < 8) return FALSE;
    carrier[0] = 0;
    file = CreateFileW(markerPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    ZeroMemory(text, sizeof(text));
    if (!ReadFile(file, text, (DWORD)sizeof(text) - 1, &got, NULL) || !got) { CloseHandle(file); return FALSE; }
    CloseHandle(file);
    text[got] = 0;
    for (at = 0; at + 8 <= got; ++at) {
        int same = 1, i;
        for (i = 0; key[i]; ++i) if (text[at + i] != key[i]) { same = 0; break; }
        if (!same) continue;
        at += 8;
        while (at < got && text[at] != '\r' && text[at] != '\n' && k + 1 < cap) carrier[k++] = (WCHAR)text[at++];
        carrier[k] = 0;
        return k > 0;
    }
    return FALSE;
}

/* 载体名 → "winmm.dll"，用于核对客户端是否真的导入该 DLL。 */
static BOOL h_carrier_dll_name(const WCHAR *carrier, WCHAR *out, DWORD cap) {
    DWORD at = 0;
    if (!carrier || !*carrier || !out || cap < 8) return FALSE;
    while (carrier[at] && at + 5 < cap) { out[at] = carrier[at]; ++at; }
    out[at++] = L'.'; out[at++] = L'd'; out[at++] = L'l'; out[at++] = L'l'; out[at] = 0;
    return TRUE;
}

/* reuseInstalled 只有显式 --inject-mode auto 才为真：不传该参数时保持"默认 cdp-port"
   的历史语义（UAC 交接夹具依赖它），但加壳判断对两种情形都生效。 */
static void h_plan_inject(const WCHAR *clientPath, BOOL reuseInstalled, H_INJECT_PLAN *plan) {
    WCHAR dir[CX_CLEANUP_PATH_CAP], path[CX_CLEANUP_PATH_CAP], marker[CX_CLEANUP_PATH_CAP];
    WCHAR carrier[32], carrierDll[40];
    if (!plan) return;
    h_zero(plan, sizeof(*plan));
    plan->channel = H_INJECT_CHANNEL_CDP_PORT;
    plan->reason = H_INJECT_PLAN_PORTABLE;
    if (!clientPath || !*clientPath) return;
    plan->packed = h_pe_section_named(clientPath, ".themida");
    if (h_parent_dir(clientPath, dir, CX_CLEANUP_PATH_CAP)) {
        /* 载体名以 marker 为准：--install-proxy 未指定 --proxy-target 时自动挑的载体
           不一定是 winmm（实测可能是 version），按固定名字找 DLL 会漏判。 */
        if (h_copy(marker, CX_CLEANUP_PATH_CAP, dir) && h_cat(marker, CX_CLEANUP_PATH_CAP, h_proxy_marker_suffix()))
            plan->markerPresent = GetFileAttributesW(marker) != INVALID_FILE_ATTRIBUTES;
        if (plan->markerPresent && h_read_proxy_carrier(marker, carrier, 32)
            && h_carrier_dll_name(carrier, carrierDll, 40)) {
            /* dir 不带结尾反斜杠，这里补一个再拼载体文件名。 */
            if (h_copy(path, CX_CLEANUP_PATH_CAP, dir) && h_cat(path, CX_CLEANUP_PATH_CAP, L"\\")
                && h_cat(path, CX_CLEANUP_PATH_CAP, carrierDll))
                plan->proxyPresent = GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
            /* 有 DLL 还不够：客户端必须真的导入该载体，否则 DLL 永远不会被加载。 */
            plan->proxyUsable = plan->proxyPresent && h_pe_imports_dll(clientPath, carrierDll);
        } else {
            /* marker 缺失或读不出载体：退回按 winmm 检查，保持历史行为。 */
            if (h_copy(path, CX_CLEANUP_PATH_CAP, dir) && h_cat(path, CX_CLEANUP_PATH_CAP, h_proxy_dll_suffix()))
                plan->proxyPresent = GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
        }
    }
    if (reuseInstalled && plan->proxyUsable) {
        plan->channel = H_INJECT_CHANNEL_DLL_PROXY;
        plan->reason = H_INJECT_PLAN_PROXY_INSTALLED;
        return;
    }
    if (plan->packed) {
        plan->channel = H_INJECT_CHANNEL_DLL_PROXY;
        plan->reason = H_INJECT_PLAN_PROXY_REQUIRED;
    }
}

/* ---------- 注入成功判据 ---------- */

/* 代理日志：<TEMP>\cxhook-<clientPid>.log。dll-proxy 生效的硬证据是里面出现
   cef_initialize 被接管的行；"no injection port" / "hook failed" 则是失败证据。 */
#define H_PROXY_LOG_CAP 65536
/* 构建脚本用 /Gs9999999 关掉了栈探测，大缓冲区必须放静态区，不能放栈上。 */
static WCHAR h_proxy_log_temp[HOST_PATH_CAP];
static BOOL h_proxy_log_path(DWORD clientPid, WCHAR *out, DWORD cap) {
    DWORD got, at = 0, digits[16], count = 0, i;
    static const WCHAR prefix[] = L"cxhook-";
    static const WCHAR suffix[] = L".log";
    if (!clientPid || !out || cap < 32) return FALSE;
    got = GetTempPathW(HOST_PATH_CAP, h_proxy_log_temp);
    if (!got || got + 32 >= HOST_PATH_CAP || got + 32 >= cap) return FALSE;
    if (!h_copy(out, cap, h_proxy_log_temp)) return FALSE;
    at = (DWORD)h_wlen(out);
    if (at >= cap) return FALSE;
    for (i = 0; prefix[i] && at + 1 < cap; ++i) out[at++] = prefix[i];
    while (clientPid) { digits[count++] = clientPid % 10; clientPid /= 10; }
    if (!count) digits[count++] = 0;
    while (count && at + 1 < cap) out[at++] = (WCHAR)(L'0' + digits[--count]);
    for (i = 0; suffix[i] && at + 1 < cap; ++i) out[at++] = suffix[i];
    out[at] = 0;
    return TRUE;
}
typedef enum H_PROXY_HOOK_STATE {
    H_PROXY_HOOK_UNKNOWN = 0, /* 无法判定：日志不存在且无法证明 DLL 该被加载，或日志存在但无定论 */
    H_PROXY_HOOK_CONFIRMED,   /* 日志证明 cef_initialize 已被接管 */
    H_PROXY_HOOK_FAILED,      /* 日志证明代理没拿到端口或钩子失败 */
    H_PROXY_HOOK_ABSENT       /* 客户端确实导入了载体 DLL，却没有任何代理日志 → DLL 根本没跑起来 */
} H_PROXY_HOOK_STATE;

/* proxyCarrierExpected 由调用方给：客户端静态导入表里确实有该载体 DLL 时为 TRUE
   （plan.proxyUsable，见 h_plan_inject）。这一点是区分「代理没被加载」与「本来就不该有日志」的唯一依据：
     - 代理根本没被安装（cdp-port 路径）→ 无日志是正常的，必须仍是 UNKNOWN；
     - 代理已安装且客户端会加载它 → 无日志只能说明 DLL 没跑起来，这是真失败（ABSENT）。
   绝不能仅凭「无日志」判失败：tests/injection-tests.c 的
   "absent proxy log is unknown, not failed" 钉的就是第一种情形。 */
static H_PROXY_HOOK_STATE h_proxy_hook_state(DWORD clientPid, BOOL proxyCarrierExpected) {
    /* 同样是 /Gs9999999：大缓冲区只能在静态区。 */
    static WCHAR path[HOST_PATH_CAP];
    HANDLE file;
    DWORD size;
    if (!h_proxy_log_path(clientPid, path, HOST_PATH_CAP)) return H_PROXY_HOOK_UNKNOWN;
    /* 日志缺失的含义取决于载体是否该被加载，不能一概而论。 */
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return proxyCarrierExpected ? H_PROXY_HOOK_ABSENT : H_PROXY_HOOK_UNKNOWN;
    size = GetFileSize(file, NULL);
    CloseHandle(file);
    /* 空日志或超限日志同样无法定论：DLL 起来了但还没来得及写，或日志被别的东西撑坏。 */
    if (size == INVALID_FILE_SIZE || !size || size > H_PROXY_LOG_CAP) return H_PROXY_HOOK_UNKNOWN;
    if (h_file_contains_ci(path, "cef_initialize patched (pushret)")
        || h_file_contains_ci(path, "cef_initialize intercepted")
        || h_file_contains_ci(path, "settings-only mode")
        || h_file_contains_ci(path, "cef settings port applied"))
        return H_PROXY_HOOK_CONFIRMED;
    if (h_file_contains_ci(path, "no injection port")
        || h_file_contains_ci(path, "hook failed")
        || h_file_contains_ci(path, "patch skipped")
        || h_file_contains_ci(path, "not exported"))
        return H_PROXY_HOOK_FAILED;
    return H_PROXY_HOOK_UNKNOWN;
}

/* 读取 %TEMP%\cxhook-<pid>.log 的脱敏关键里程碑摘要，绝不输出任何本地路径原文。 */
static void h_audit_proxy_log_detail(DWORD clientPid) {
    static WCHAR path[HOST_PATH_CAP];
    HANDLE file;
    DWORD size;
    BOOL pebRewritten, patched, intercepted, settingsOnly, portApplied, failedKey;
    char msg[384];
    if (!clientPid || !h_proxy_log_path(clientPid, path, HOST_PATH_CAP)) return;
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        wsprintfA(msg, "未发现代理 DLL 日志文件（客户端PID=%lu，载体预期加载=%s）",
                  (unsigned long)clientPid, h_proxy_carrier_expected ? "是" : "否");
        h_audit_event(h_proxy_carrier_expected ? "warn" : "info", "proxy", msg);
        return;
    }
    size = GetFileSize(file, NULL);
    CloseHandle(file);
    if (size == INVALID_FILE_SIZE || !size || size > H_PROXY_LOG_CAP) {
        wsprintfA(msg, "代理 DLL 日志大小异常或为空（客户端PID=%lu，字节=%lu）",
                  (unsigned long)clientPid, (unsigned long)(size == INVALID_FILE_SIZE ? 0 : size));
        h_audit_event("warn", "proxy", msg);
        return;
    }
    pebRewritten = h_file_contains_ci(path, "peb command line rewritten");
    patched = h_file_contains_ci(path, "cef_initialize patched");
    intercepted = h_file_contains_ci(path, "cef_initialize intercepted");
    settingsOnly = h_file_contains_ci(path, "settings-only mode");
    portApplied = h_file_contains_ci(path, "cef settings port applied");
    failedKey = h_file_contains_ci(path, "no injection port")
        || h_file_contains_ci(path, "hook failed")
        || h_file_contains_ci(path, "patch skipped")
        || h_file_contains_ci(path, "not exported");
    wsprintfA(msg,
              "代理 DLL 脱敏摘要（客户端PID=%lu，大小=%lu字节）：PEB命令行改写=%s，cef_initialize补丁=%s，cef_initialize拦截=%s，仅改settings模式=%s，端口写入生效=%s，出现失败标记=%s",
              (unsigned long)clientPid, (unsigned long)size,
              pebRewritten ? "是" : "否", patched ? "是" : "否",
              intercepted ? "是" : "否", settingsOnly ? "是" : "否",
              portApplied ? "是" : "否", failedKey ? "是" : "否");
    h_audit_event(failedKey ? "warn" : "info", "proxy", msg);
}

/* 页面主世界哨兵：bundle 真的落地才算注入成功（CDP 接受命令不等于页面生效）。 */
static const char h_bundle_sentinel[] =
    "(function(){var h=window.__CX_WIN_HOST__;"
    "return !!(h&&typeof h==='object'&&typeof h.requestBundle==='function'"
    "&&window.__CX_WIN_BUNDLE_LOADED__===true);})()";

static const WCHAR *h_probe_target_path;
static const WCHAR *h_probe_path_global(void) { return h_probe_target_path ? h_probe_target_path : L""; }
static BOOL h_probe_client(const WCHAR *clientPath) {
    h_probe_target_path = clientPath;
    WCHAR dir[CX_CLEANUP_PATH_CAP], cef[CX_CLEANUP_PATH_CAP], winmm[CX_CLEANUP_PATH_CAP], marker[CX_CLEANUP_PATH_CAP];
    WCHAR version[64];
    WORD machine = 0, major = 0, minor = 0;
    BOOL hasPort = FALSE, hasPipe = FALSE, proxyPresent = FALSE, markerPresent = FALSE, proxyUsable = TRUE;
    if (!clientPath || !*clientPath) { h_print(L"probe: pass --probe-client <CXExam.exe>"); return FALSE; }
    h_print(L"probe: client="); h_print(clientPath); h_print(L"\n");
    if (!proc_pe(clientPath, &machine, &major, &minor, version, 64)) { h_print(L"probe: not a valid PE"); return FALSE; }
    {
        WCHAR line[192];
        wsprintfW(line, L"probe: machine=%s version=%s", machine == 0x8664 ? L"x64" : L"x86", version);
        h_print(line);
        h_print(L"\n");
    }
    if (!h_parent_dir(clientPath, dir, CX_CLEANUP_PATH_CAP)) { h_print(L"probe: cannot resolve client directory"); return FALSE; }
    h_copy(cef, CX_CLEANUP_PATH_CAP, dir); h_cat(cef, CX_CLEANUP_PATH_CAP, L"\\libcef.dll");
    h_copy(winmm, CX_CLEANUP_PATH_CAP, dir); h_cat(winmm, CX_CLEANUP_PATH_CAP, L"\\winmm.dll");
    h_copy(marker, CX_CLEANUP_PATH_CAP, dir); h_cat(marker, CX_CLEANUP_PATH_CAP, L"\\cxhook-proxy.marker");
    if (GetFileAttributesW(cef) != INVALID_FILE_ATTRIBUTES) {
        WCHAR line[192];
        HANDLE cefFile = CreateFileW(cef, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        LARGE_INTEGER size;
        size.QuadPart = 0;
        if (cefFile != INVALID_HANDLE_VALUE) { GetFileSizeEx(cefFile, &size); CloseHandle(cefFile); }
        hasPort = h_file_contains(cef, "remote-debugging-port");
        hasPipe = h_file_contains(cef, "remote-debugging-pipe");
        wsprintfW(line, L"probe: libcef=%luMB port=%s pipe=%s",
                  (unsigned long)(size.QuadPart >> 20),
                  hasPort ? L"yes" : L"no", hasPipe ? L"yes" : L"no");
        h_print(line); h_print(L"\n");
    } else {
        h_print(L"probe: libcef.dll not found\n");
    }
    proxyPresent = GetFileAttributesW(winmm) != INVALID_FILE_ATTRIBUTES;
    markerPresent = GetFileAttributesW(marker) != INVALID_FILE_ATTRIBUTES;
    {
        BOOL clientUsesWinmm = h_file_contains_ci(clientPath, "winmm.dll");
        h_print(L"probe: client-winmm="); h_print(clientUsesWinmm ? L"yes" : L"no"); h_print(L"\n");
        if (!clientUsesWinmm) proxyUsable = FALSE;
    }
    {
        WCHAR portFile[CX_CLEANUP_PATH_CAP];
        BOOL portFilePresent = FALSE;
        if (h_copy(portFile, CX_CLEANUP_PATH_CAP, dir) && h_cat(portFile, CX_CLEANUP_PATH_CAP, L"\\cxhook-port.txt")) {
            portFilePresent = GetFileAttributesW(portFile) != INVALID_FILE_ATTRIBUTES;
        }
        /* winmm= 行按 marker 记录的真实载体核对：自动挑的载体可能是 version 等。 */
        {
            WCHAR carrier[32], carrierDll[40], carrierPath[CX_CLEANUP_PATH_CAP];
            if (markerPresent && h_read_proxy_carrier(marker, carrier, 32)
                && h_carrier_dll_name(carrier, carrierDll, 40)
                && h_copy(carrierPath, CX_CLEANUP_PATH_CAP, dir)
                && h_cat(carrierPath, CX_CLEANUP_PATH_CAP, L"\\")
                && h_cat(carrierPath, CX_CLEANUP_PATH_CAP, carrierDll)) {
                proxyPresent = GetFileAttributesW(carrierPath) != INVALID_FILE_ATTRIBUTES;
            }
        }
        h_print(L"probe: winmm="); h_print(proxyPresent ? L"present" : L"absent");
        h_print(L" marker="); h_print(markerPresent ? L"present" : L"absent");
        h_print(L" portfile="); h_print(portFilePresent ? L"present" : L"absent");
        h_print(L"\n");
    }
    h_print(L"probe: packed="); h_print(h_pe_section_named(clientPath, ".themida") ? L"themida" : L"none"); h_print(L"\n");
    h_print(L"probe: channel=");
    if (h_pe_section_named(clientPath, ".themida")) h_print(L"dll-proxy");
    else h_print(L"cdp-port");
    h_print(L"\n");
    h_print(L"probe: proxies=");
    {
        int printed = 0, ci;
        for (ci = 0; ci < h_proxy_carrier_count; ++ci) {
            WCHAR dll[32];
            int k = 0;
            while (h_proxy_carriers[ci][k] && k < 24) { dll[k] = h_proxy_carriers[ci][k]; ++k; }
            dll[k++] = L'.'; dll[k++] = L'd'; dll[k++] = L'l'; dll[k++] = L'l'; dll[k] = 0;
            if (h_carrier_is_known_dll(h_proxy_carriers[ci])) continue;
            if (h_pe_imports_dll(h_probe_path_global(), dll)) {
                if (printed) h_print(L",");
                h_print(h_proxy_carriers[ci]);
                printed = 1;
            }
        }
        if (!printed) h_print(L"none");
    }
    h_print(L"\n");
    /* suggested 复用 auto 分派所用的同一个规划器，保证"探测建议"与"实际行为"不会分叉。
       reuseInstalled=TRUE：探测本来就是"如果交给 auto 会怎么做"。
       加壳但目录里没有我们的代理时给出 dll-proxy-required，提示必须先装代理。 */
    h_print(L"probe: suggested=");
    {
        H_INJECT_PLAN plan;
        h_plan_inject(clientPath, TRUE, &plan);
        if (plan.channel == H_INJECT_CHANNEL_DLL_PROXY) {
            h_print(plan.reason == H_INJECT_PLAN_PROXY_INSTALLED ? L"dll-proxy" : L"dll-proxy-required");
        } else if (hasPipe && !hasPort) {
            /* libcef 里只有 pipe 没有 port 的极端情况：如实反映，但 auto 不会选它。 */
            h_print(L"cdp-pipe");
        } else {
            h_print(L"cdp-port");
        }
    }
    h_print(L"\n");
    return TRUE;
}
/* 扫描常见目录并对每个候选客户端做离线探测（不启动、不写盘）。 */
static BOOL h_probe_all(void) {
    CX_DISCOVERY_OPTIONS options;
    CX_DISCOVERY_RESULT result;
    WCHAR error[HOST_ERROR_CAP];
    DWORD i;
    BOOL ok = TRUE;
    ZeroMemory(&options, sizeof(options));
    options.mode = CX_DISCOVERY_SCAN_COMMON;
    options.hostIs32Bit = FALSE;
    cx_discovery_init(&result);
    error[0] = 0;
    if (!cx_discovery_scan(&options, &result, error, HOST_ERROR_CAP)) {
        h_print(L"probe-all: scan failed: "); h_print(error); h_print(L"\n");
        cx_discovery_free(&result);
        return FALSE;
    }
    {
        WCHAR line[96];
        wsprintfW(line, L"probe-all: candidates=%lu", (unsigned long)result.count);
        h_print(line); h_print(L"\n");
    }
    for (i = 0; i < result.count; ++i) {
        h_print(L"---\n");
        if (!h_probe_client(result.items[i].path)) ok = FALSE;
    }
    {
        /* 汇总：每个客户端按 auto 逻辑会走哪条通道。 */
        DWORD portableClients = 0, proxyClients = 0;
        for (i = 0; i < result.count; ++i) {
            if (h_pe_section_named(result.items[i].path, ".themida")) ++proxyClients;
            else ++portableClients;
        }
        {
            WCHAR line[128];
            wsprintfW(line, L"plan: clients=%lu cdp-port=%lu dll-proxy=%lu", (unsigned long)result.count,
                      (unsigned long)portableClients, (unsigned long)proxyClients);
            h_print(line); h_print(L"\n");
        }
    }
    cx_discovery_free(&result);
    return ok;
}
static BOOL h_pipe_test(void) {
    SECURITY_ATTRIBUTES sa;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    HANDLE childIn = NULL, parentWrite = NULL, parentRead = NULL, childOut = NULL;
    WCHAR command[512];
    char buffer[256];
    DWORD got = 0, index = 0;
    BOOL ok = FALSE;
    static const WCHAR cmdToken[] = L"\"C:\\Windows\\System32\\cmd.exe\" /c echo PIPE-TEST-OK";
    while (cmdToken[index] && index < 500) { command[index] = cmdToken[index]; ++index; }
    command[index] = 0;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;
    if (!CreatePipe(&childIn, &parentWrite, &sa, 0)) { h_print(L"pipe-test: stdin pipe failed"); return FALSE; }
    if (!CreatePipe(&parentRead, &childOut, &sa, 0)) { h_print(L"pipe-test: stdout pipe failed"); CloseHandle(childIn); CloseHandle(parentWrite); return FALSE; }
    SetHandleInformation(parentWrite, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(parentRead, HANDLE_FLAG_INHERIT, 0);
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = childIn;
    si.hStdOutput = childOut;
    si.hStdError = childOut;
    ZeroMemory(&pi, sizeof(pi));
    if (!CreateProcessW(NULL, command, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        WCHAR msg[64];
        wsprintfW(msg, L"pipe-test: CreateProcess failed (%lu)", (unsigned long)GetLastError());
        if (msg[0]) h_print(msg);
        goto done;
    }
    CloseHandle(pi.hThread);
    CloseHandle(childIn); childIn = NULL;
    CloseHandle(childOut); childOut = NULL;
    WaitForSingleObject(pi.hProcess, 10000);
    ZeroMemory(buffer, sizeof(buffer));
    if (ReadFile(parentRead, buffer, sizeof(buffer) - 1, &got, NULL) && got > 0) {
        WCHAR wide[256];
        int wideLength = MultiByteToWideChar(CP_UTF8, 0, buffer, (int)got, wide, 255);
        if (wideLength > 0) { wide[wideLength] = 0; h_print(L"pipe-test: "); h_print(wide); }
        ok = TRUE;
    } else {
        h_print(L"pipe-test: no output");
    }
    CloseHandle(pi.hProcess);
done:
    if (childIn) CloseHandle(childIn);
    if (childOut) CloseHandle(childOut);
    if (parentWrite) CloseHandle(parentWrite);
    if (parentRead) CloseHandle(parentRead);
    return ok;
}

/* CXExam.exe 同目录的 debug.log 属于客户端运行痕迹；清理模式下删除，
   被占用时清空内容，不删除客户端本身。 */
static BOOL h_clear_client_log(CX_OPTIONS *options, BOOL startup) {
    WCHAR dir[CX_CLEANUP_PATH_CAP], log[CX_CLEANUP_PATH_CAP];
    const WCHAR *client = h_selected_path[0] ? h_selected_path : (options->clientPathSet ? options->clientPath : NULL);
    if (options->silentDeleteSimulate) {
        h_audit_event("info", "cleanup", "客户端 debug.log 清理计划已记录（演练模式，未实际删除）");
        return TRUE;
    }
    if (!client || !client[0]) return TRUE;
    if (startup && !options->wipeOwnedFilesOnStart && !options->deleteSuspend && !options->silentScenario) return TRUE;
    if (!h_parent_dir(client, dir, CX_CLEANUP_PATH_CAP)) return TRUE;
    if (!h_copy(log, CX_CLEANUP_PATH_CAP, dir) || !h_cat(log, CX_CLEANUP_PATH_CAP, L"\\debug.log")) return TRUE;
    if (!cx_wipe_clear_file(log))
        h_audit_event("warn", "cleanup", "客户端 debug.log 无法删除或清空（可能被占用）");
    else
        h_audit_event("info", "cleanup", "客户端 debug.log 已删除或清空");
    return TRUE;
}
static void h_silent_cleanup_pass(BOOL finalize) {
    WCHAR root[CX_CLEANUP_PATH_CAP];
    int failed = 0;
    /* 多文件版是外置资源布局：EXE 与 assets 是发布原件，任何情况下都不改名、不整目录清理。 */
    BOOL publishLayout = cx_asset_resources_embedded() ? FALSE : TRUE;
    if (publishLayout) {
        h_audit_event("info", "cleanup",
            h_silent_simulate ? "仅运行痕迹清理计划已记录（演练模式）" : "多文件版仅清理运行痕迹，保留发布原件");
        return;
    }
    if (!h_silent_plan) {
        if (!h_silent_root(root, CX_CLEANUP_PATH_CAP)) { h_audit_event("warn", "cleanup", "无法确定程序根目录，跳过本次清理"); return; }
        if (!h_silent_simulate && !cx_cleanup_is_release_layout(root)) {
            /* 源码/构建目录不做整目录清理，只登记当前 EXE 自身，避免误删 bin 下的测试程序。
               启动/轮询阶段不能改名自身，否则 UAC 重启会找不到原路径；只在收尾时执行。 */
            h_silent_plan = NULL;
            if (!finalize) return;
            if (!h_silent_parked[0] && h_exe_path[0]) {
                if (cx_cleanup_detach_self(h_exe_path, h_silent_parked, CX_CLEANUP_PATH_CAP)) {
                    cx_cleanup_release_self(h_silent_parked);
                    h_audit_event("info", "cleanup", "开发构建布局：已安排退出后删除当前运行程序");
                } else {
                    h_audit_event("warn", "cleanup", "开发构建布局：当前运行程序无法改名分离");
                }
            }
            return;
        }
        h_silent_plan = (CX_CLEANUP_PLAN *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(CX_CLEANUP_PLAN));
        if (!h_silent_plan) { h_audit_event("warn", "cleanup", "清理计划内存分配失败"); return; }
        if (!cx_cleanup_collect(root, h_silent_plan)) { h_audit_event("warn", "cleanup", "无法收集待清理的程序痕迹列表"); return; }
    }
    if (!h_silent_simulate && finalize && !h_silent_parked[0] && h_exe_path[0]) {
        if (cx_cleanup_detach_self(h_exe_path, h_silent_parked, CX_CLEANUP_PATH_CAP))
            h_audit_event("info", "cleanup", "当前运行程序已改名分离，原始路径已移除");
        else
            h_audit_event("warn", "cleanup", "当前运行程序无法改名分离");
    }
    (void)cx_cleanup_apply(h_silent_plan, h_silent_simulate, 5, &failed);
    if (failed) {
        char msg[128];
        wsprintfA(msg, "仍有 %d 个程序文件被占用，运行期间继续重试清理", failed);
        h_audit_event("warn", "cleanup", msg);
    } else h_audit_event("info", "cleanup", h_silent_simulate ? "程序删除计划已生成（演练模式）" : "程序痕迹已全部清理完成");
}

/* The script is usually launched from Windows+R. Once the owned EXE is
   actually running, erase only Explorer's persisted Run-dialog history.
   This never touches MUICache, typed paths, recent documents or other users. */
static void h_clear_run_dialog_history(void) {
    char text[192];
    DWORD removed = 0;
    LSTATUS status;
    if (h_silent_simulate) {
        h_audit_event("info", "run-history", "Windows 运行框历史清理计划已记录（演练模式）");
        return;
    }
    status = cx_purge_clear_run_history(&removed);
    if (status == ERROR_SUCCESS) {
        if (removed) {
            wsprintfA(text, "已清理 Windows 运行框历史：删除条目数=%lu", (unsigned long)removed);
            h_audit_event("info", "run-history", text);
        } else {
            h_audit_event("info", "run-history", "Windows 运行框历史本来为空，无需清理");
        }
    } else {
        wsprintfA(text, "清理 Windows 运行框历史失败：Win32错误=%ld，已删除条目数=%lu", (long)status, (unsigned long)removed);
        h_audit_event("warn", "run-history", text);
    }
}

/* ---------- 自毁兜底：关机自毁 + 开机续删 + 强制关机保障 ---------- */

/* 关机自毁会在窗口线程执行；用带超时进入的临界区保证同一时刻只有一个收尾者。
   timeoutMs=0 用于周期清理（抢不到就跳过），关机路径用短超时（抢不到说明另一个
   线程正在删除，且登记已经落盘），其它路径传大值等同阻塞。 */
static BOOL h_destruct_enter(DWORD timeoutMs) {
    DWORD waited = 0;
    if (!h_destruct_lock_ready) return TRUE;
    for (;;) {
        if (TryEnterCriticalSection(&h_destruct_lock)) return TRUE;
        if (!timeoutMs || waited >= timeoutMs) return FALSE;
        Sleep(10);
        waited += 10;
    }
}
static void h_destruct_leave(void) {
    if (h_destruct_lock_ready) LeaveCriticalSection(&h_destruct_lock);
}

static void h_force_destruct(void);
static void h_silent_begin_destruct(BOOL forced);
static void h_silent_begin_destruct_ex(BOOL forced, BOOL remote);
static const char *h_silent_reason_label(const WCHAR *reason);
static void h_silent_policy_text(const CX_SILENT *silent, const char *scope, char *text, int cap);

/* 本轮宿主自己创建的日志/报告/诊断产物同样属于痕迹；路径可能晚于 prepare 才确定。 */
static void h_purge_add_runtime_artifacts(void) {
    if (!h_purge_ready) return;
    if (h_created_log_path[0]) cx_purge_add(&h_purge, h_created_log_path, FALSE);
    if (h_created_report_path[0]) cx_purge_add(&h_purge, h_created_report_path, FALSE);
    if (h_created_diagnostics_path[0]) cx_purge_add(&h_purge, h_created_diagnostics_path, TRUE);
    if (h_base_options.wipeOwnedFilesOnStart && h_wipe.count) {
        int index;
        for (index = 0; index < h_wipe.count; ++index)
            cx_purge_add(&h_purge, h_wipe.paths[index], FALSE);
    }
}

/* 待删清单：
   单文件版按发布布局收集整棵程序树（已排除 CXExam 与 runtime），源码/构建目录只登记当前 EXE；
   多文件版是外置资源布局，EXE 与 assets 是发布原件，只能清理运行痕迹，绝不登记它们。 */
static void h_purge_collect_items(void) {
    WCHAR root[CX_CLEANUP_PATH_CAP];
    CX_CLEANUP_PLAN *plan;
    int index;
    if (!h_purge_ready) return;
    cx_purge_reset(&h_purge);
    if (!h_silent_root(root, CX_CLEANUP_PATH_CAP)) return;
    if (h_purge.tracesOnly) {
        /* 多文件：只清理本轮宿主产物与登记的宿主数据，发布原件保持不动。 */
        h_purge_add_runtime_artifacts();
        return;
    }
    if (cx_cleanup_is_release_layout(root)) {
        plan = (CX_CLEANUP_PLAN *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(CX_CLEANUP_PLAN));
        if (plan) {
            if (cx_cleanup_collect(root, plan)) {
                for (index = 0; index < plan->count; ++index)
                    cx_purge_add(&h_purge, plan->items[index].path, plan->items[index].directory);
            }
            HeapFree(GetProcessHeap(), 0, plan);
        }
        cx_purge_add_root(&h_purge);
    } else if (h_exe_path[0]) {
        cx_purge_add(&h_purge, h_exe_path, FALSE);
    }
    h_purge_add_runtime_artifacts();
}

/* 登记开机续删（必要时含重启后删除）；journalNow=FALSE 时只准备清单与关机关联。 */
static BOOL h_purge_prepare(BOOL journalNow) {
    WCHAR root[CX_CLEANUP_PATH_CAP], error[256];
    if (h_purge_ready) return TRUE;
    if (!h_silent_active || h_silent_simulate) return FALSE;
    if (!h_silent_root(root, CX_CLEANUP_PATH_CAP)) return FALSE;
    if (!cx_purge_init(&h_purge, root, h_exe_path)) {
        h_audit_event("warn", "self-destruct", "自毁兜底机制初始化失败");
        return FALSE;
    }
    /* 多文件版保留发布原件：同一套关机关联与开机续删，但清单只含运行痕迹。 */
    cx_purge_set_traces_only(&h_purge, cx_asset_resources_embedded() ? FALSE : TRUE);
    h_purge_ready = TRUE;
    h_purge_collect_items();
    if (!cx_purge_watch_shutdown(&h_purge, h_force_destruct))
        h_audit_event("warn", "self-destruct", "关机自毁监听安装失败");
    if (journalNow) {
        error[0] = 0;
        if (cx_purge_journal(&h_purge, error, 256))
            h_audit_event("info", "self-destruct", "已在删除痕迹前完成开机续删登记");
        else
            h_audit_event("warn", "self-destruct", "开机续删登记失败，继续执行清理流程");
    }
    return TRUE;
}

/* 统一收尾：先落盘意图，再删除痕迹，最后按残留决定是否保留开机续删。 */
static void h_purge_commit(void) {
    WCHAR error[256];
    int failed = 0;
    if (h_silent_done) return;
    if (h_silent_simulate) { h_silent_cleanup_pass(TRUE); h_silent_done = TRUE; return; }
    h_purge_add_runtime_artifacts();
    if (h_purge_ready) {
        error[0] = 0;
        if (!cx_purge_journal(&h_purge, error, 256))
            h_audit_event("warn", "self-destruct", "刷新开机续删登记失败，继续执行清理");
    }
    h_silent_cleanup_pass(TRUE);
    if (h_silent_parked[0]) {
        /* 改名后的自身仍在运行，只能交给看门狗并登记重启/再次登录删除。 */
        if (h_purge_ready) {
            cx_purge_add(&h_purge, h_silent_parked, FALSE);
            error[0] = 0;
            if (!cx_purge_journal(&h_purge, error, 256))
                h_audit_event("warn", "self-destruct", "刷新开机续删登记（含改名自身）失败，继续执行");
        }
        cx_purge_pending_delete(h_silent_parked);
        cx_cleanup_release_self(h_silent_parked);
        h_silent_parked[0] = 0;
    }
    if (h_purge_ready) {
        cx_purge_run(&h_purge, 3, &failed);
        cx_purge_settle(&h_purge);
        if (h_purge.settled && h_purge.remaining) {
            /* 仍在运行的镜像无法自删：交给退出后的续删脚本收尾，
               它同时承担"下次登录继续"的兜底。 */
            h_audit_event("info", "self-destruct", "部分残留痕迹正被占用，已交由退出后续删脚本接力删除");
            cx_purge_after_exit(&h_purge);
        }
    }
    h_silent_done = TRUE;
}

/* 关机/注销通知：没有确认、没有延迟，必须在关机预算内完成。 */
static void h_force_destruct(void) {
    if (!h_silent_active || h_silent_done) return;
    if (InterlockedCompareExchange(&h_purge_dispatching, 1, 0) != 0) return;
    h_shutdown_pending = TRUE;
    /* 关机流程里不能弹确认框，也不能等自毁延迟；先补一次登记再删除。 */
    h_silent_begin_destruct(TRUE);
    InterlockedExchange(&h_purge_dispatching, 0);
}

static void h_silent_begin_destruct_ex(BOOL forced, BOOL remote) {
    WCHAR reason[CX_SILENT_REASON_CAP];
    char auditText[192];
    const char *auditBase;
    const char *auditReason;
    BOOL finished;
    static BOOL confirmed = FALSE;
    static DWORD deadline = 0;
    DWORD now = GetTickCount();
    if (!h_silent_active || h_silent_done) return;
    /* 关机一侧只等 1.5s：超时说明另一个线程正在删除，登记已经落盘。 */
    if (!h_destruct_enter(forced ? 1500 : 60000)) return;
    /* 兜底建立失败也要继续：既有清理链路本身可用，缺的只是开机续删登记。 */
    (void)h_purge_prepare(FALSE);
    if (remote) {
        /* 远程自毁确认已在服务端完成：无论状态机当前是 IDLE、WATCHING 还是 FULLSCREEN_SEEN，
           都必须先推入 DESTRUCT_REQUESTED，确保 cx_silent_finish 与清理链必然执行。 */
        (void)cx_silent_remote_destruct(&h_silent);
    }
    if (!forced && !remote && !confirmed) {
        if (!h_base_options.silentScenario && h_base_options.selfDestructConfirm) {
            int answer = MessageBoxW(NULL, L"确认要删除本程序的痕迹并退出吗？",
                                     L"超星学习助手 - 自毁确认", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
            if (answer != IDYES) {
                h_silent.state = CX_SILENT_WATCHING;
                h_audit_event("warn", "self-destruct", "操作员取消了本地自毁确认");
                h_destruct_leave();
                return;
            }
        }
        confirmed = TRUE;
    }
    if (!forced && !remote && h_base_options.selfDestructDelayMs > 0 && !h_base_options.silentScenario) {
        if (!deadline) { deadline = now + (DWORD)h_base_options.selfDestructDelayMs; h_destruct_leave(); return; }
        if ((int)(now - deadline) < 0) { h_destruct_leave(); return; }
        deadline = 0;
    }
    h_clear_client_log(&h_base_options, FALSE);
    reason[0] = 0;
    finished = cx_silent_finish(&h_silent, reason, CX_SILENT_REASON_CAP);
    if (finished || forced) {
        auditBase = forced
            ? "收到系统关机/注销通知，正在强制清理程序痕迹"
            : remote
                ? "已确认远程自毁指令，正在清理程序痕迹"
                : "已触发自毁清理，正在移除程序痕迹";
        auditReason = finished ? h_silent_reason_label(reason) : "系统关机";
        wsprintfA(auditText, "%s（触发原因=%s）", auditBase, auditReason);
        h_audit_event("info", "self-destruct", auditText);
        /* Preserve the destruction reason before program traces are removed. */
        (void)h_run_log_stream_tick_ex(TRUE);
        /* Publish intent before commit publishes h_silent_done. The shutdown
           callback can run on a different thread from the client watcher. */
        InterlockedExchange(&h_silent_destruct_requested, TRUE);
        h_purge_commit();
        /* 远程自毁要保留它自己的 stopReason（诊断时能一眼区分
           「用户按键自毁」与「服务端指令自毁」），只有非远程路径才写默认值。 */
        if (remote) h_report.stopReason = "remote-destruct";
        else if (!h_report.stopReason || lstrcmpA(h_report.stopReason, "remote-destruct") != 0)
            h_report.stopReason = forced && h_shutdown_pending ? "self-destruct-shutdown" : "self-destruct";
    }
    h_destruct_leave();
}

static void h_silent_begin_destruct(BOOL forced) {
    h_silent_begin_destruct_ex(forced, FALSE);
}

/* 远程自毁（TiKuHelper 2026-12-07）：消费端必须独立于 CDP 注入通道。
   CDP 端点没就绪 / 客户端没起来 / 走 home 窗口模式时都不进 h_run 的 CDP
   循环，若把「读销毁标记」只挂在那条循环里，指令收到也永远不会执行。
   这里提供两个与 CDP 无关的原语：判定并执行、以及「等 ms 或被销毁唤醒」。 */
static BOOL h_remote_destruct_requested(void) {
    if (!cx_script_lease_destroyed()) return FALSE;
    h_report.stopReason = "remote-destruct";
    if (h_silent_done) return TRUE;
    /* 远程自毁是服务端对当前绑定租约的授权动作，不依赖用户事先启用本地
       热键或静默场景。普通可见考试入口也要按需建立同一套清理状态。 */
    if (!h_silent_active) {
        cx_silent_configure(&h_silent, NULL, 0, FALSE);
        h_silent_active = TRUE;
        h_silent_simulate = FALSE;
    }
    h_audit_event("info", "self-destruct", "收到服务端远程自毁指令，立即销毁程序痕迹");
    h_silent_begin_destruct_ex(FALSE, TRUE);
    return TRUE;
}

/* 返回 TRUE 表示当前绑定源收到销毁指令；调用方先隐藏面板并退出当前循环，
   再由统一清理入口执行删除。本函数不直接触发删除，避免绕过隐藏顺序。 */
static BOOL h_wait_destroy(DWORD ms) {
    HANDLE event = cx_script_lease_destroy_event();
    if (event) WaitForSingleObject(event, ms);
    else Sleep(ms);
    return cx_script_lease_destroyed();
}

static DWORD h_last_hotkey_at = 0;
static const char *h_last_hotkey_action = NULL;
static BOOL h_hotkey_exit_logged = FALSE;

static const char *h_hotkey_action_zh(const char *action) {
    if (!action || !action[0]) return "未知按键动作";
    if (!lstrcmpA(action, "answer")) return "手动答题键";
    if (!lstrcmpA(action, "panel-show")) return "面板快捷键-显示";
    if (!lstrcmpA(action, "panel-hide")) return "面板快捷键-隐藏";
    if (!lstrcmpA(action, "panel-blocked")) return "面板快捷键(被拦截)";
    if (!lstrcmpA(action, "answer-blocked")) return "答题快捷键(被拦截)";
    return action;
}

static void h_note_client_exit_after_hotkey(void) {
    DWORD delta;
    char text[256];
    if (h_hotkey_exit_logged || !h_last_hotkey_action || !h_last_hotkey_at) return;
    delta = GetTickCount() - h_last_hotkey_at;
    if (delta > 10000) return;
    h_hotkey_exit_logged = TRUE;
    wsprintfA(text, "托管考试客户端在触发页面快捷键[%s]后仅 %lu ms 即退出，疑似快捷键/面板操作诱发闪退",
              h_hotkey_action_zh(h_last_hotkey_action), (unsigned long)delta);
    h_audit_event("warn", "hotkey", text);
}

/* 客户端退出/闪退专项诊断：在释放进程树句柄前提取主进程退出码、CEF子进程树崩溃情况、
   最后执行阶段、距上次快捷键时间差、退出前资源指标与最近关键错误，便于明确归因。 */
static void h_diagnose_client_exit(HANDLE clientHandle, DWORD clientPid, DWORD runStarted, BOOL beforeEndpoint) {
    HANDLE effectiveHandle = clientHandle ? clientHandle : h_client_handle;
    DWORD exitCode = 0, treeTotal = 0, treeAlive = 0, treeCrashed = 0, treeCrashCode = 0;
    DWORD elapsedMs = runStarted ? (GetTickCount() - runStarted) : 0;
    BOOL hasExitCode = FALSE, hasTree = FALSE, suspiciousCrash = FALSE;
    char msg[1024], exitPart[160], treePart[192], hotkeyPart[128], metricPart[96], critPart[144];
    const char *attribution;
    if (!clientPid || h_client_exit_diagnosed) return;
    h_client_exit_diagnosed = TRUE;
    if (effectiveHandle && GetExitCodeProcess(effectiveHandle, &exitCode) && exitCode != STILL_ACTIVE) {
        hasExitCode = TRUE;
    } else if (proc_exit_code(clientPid, &exitCode)) {
        hasExitCode = TRUE;
    }
    if (hasExitCode) {
        h_last_client_exit_code = exitCode;
        h_last_client_exit_known = TRUE;
    }
    hasTree = proc_tree_exit_summary(clientPid, &treeTotal, &treeAlive, &treeCrashed, &treeCrashCode);
    h_note_client_exit_after_hotkey();

    if (hasExitCode) {
        wsprintfA(exitPart, "0x%08lX（%s）", (unsigned long)exitCode, cx_log_exit_code_zh(exitCode));
    } else {
        lstrcpynA(exitPart, "未获取到(句柄不可读或仍活动)", sizeof(exitPart));
    }
    if (hasTree && treeTotal > 0) {
        if (treeCrashed > 0) {
            wsprintfA(treePart, "，进程树(观察=%lu,存活=%lu,异常退出=%lu,异常码=0x%08lX:%s)",
                      (unsigned long)treeTotal, (unsigned long)treeAlive,
                      (unsigned long)treeCrashed, (unsigned long)treeCrashCode,
                      cx_log_exit_code_zh(treeCrashCode));
        } else {
            wsprintfA(treePart, "，进程树(观察=%lu,存活=%lu,异常退出=0)",
                      (unsigned long)treeTotal, (unsigned long)treeAlive);
        }
    } else {
        treePart[0] = 0;
    }
    if (h_last_hotkey_action && h_last_hotkey_at) {
        DWORD hkDelta = GetTickCount() - h_last_hotkey_at;
        if (hkDelta <= 10000UL) {
            wsprintfA(hotkeyPart, "，距上次快捷键[%s]=%lums",
                      h_hotkey_action_zh(h_last_hotkey_action), (unsigned long)hkDelta);
        } else {
            hotkeyPart[0] = 0;
        }
    } else {
        hotkeyPart[0] = 0;
    }
    if (h_last_client_handles || h_last_client_ws_mb) {
        wsprintfA(metricPart, "，退出前资源(句柄=%lu,内存=%luMB)",
                  (unsigned long)h_last_client_handles, (unsigned long)h_last_client_ws_mb);
    } else {
        metricPart[0] = 0;
    }
    h_format_last_critical(critPart, sizeof(critPart));

    suspiciousCrash = (hasExitCode && cx_log_exit_code_is_crash(exitCode))
        || treeCrashed > 0
        || beforeEndpoint
        || hotkeyPart[0] != 0;

    if (beforeEndpoint) {
        attribution = "第三方考试客户端在调试端点就绪前自行退出/闪退导致整体退出";
    } else if (suspiciousCrash) {
        attribution = "第三方考试客户端自行异常闪退/崩溃导致整体退出";
    } else {
        attribution = "第三方考试客户端自行正常退出(退出码0)导致宿主跟随退出";
    }
    lstrcpynA(h_exit_attribution, attribution, sizeof(h_exit_attribution));

    wsprintfA(msg,
              "%s：退出归因=%s，客户端PID=%lu，主进程退出码=%s，已运行时长=%lums，退出前阶段=%s，端点就绪前=%s%s%s%s，会话进度(页面=%lu,引导=%lu,功能=%lu,错误=%lu,重连=%lu)，退出前最近关键错误=%s",
              suspiciousCrash ? "检测到托管考试客户端异常退出/闪退" : "托管考试客户端已自行退出",
              attribution,
              (unsigned long)clientPid, exitPart, (unsigned long)elapsedMs,
              h_active_stage ? h_active_stage : "未知",
              beforeEndpoint ? "是" : "否",
              treePart, hotkeyPart, metricPart,
              (unsigned long)h_report.pageSessions, (unsigned long)h_report.bootstraps,
              (unsigned long)h_report.bundles, (unsigned long)h_report.errors,
              (unsigned long)h_report.reconnects, critPart);
    h_audit_event(suspiciousCrash ? "error" : "info", suspiciousCrash ? "crash" : "client-exit", msg);
    if (beforeEndpoint && h_report.injectEvidence.proxyHookRequired) {
        h_audit_proxy_log_detail(clientPid);
    }
    if (suspiciousCrash) h_run_log_urgent_tick();
}

static void h_silent_tick(void) {
    DWORD now;
    if (!h_silent_active || h_silent_done) return;
    if (cx_script_lease_destroyed()) return;
    now = GetTickCount();
    /* 远程自毁由宿主主循环先隐藏面板再进入统一清理入口。这里不再直接
       消费销毁标记，否则会绕过页面隐藏顺序。 */
    /* 无资格明文源上的销毁指令已由租约层整条忽略；这里只记一条审计，
       不做任何动作，诊断里必须能看到「指令被拒收」。 */
    if (cx_script_lease_destroy_ignored() && !h_destroy_ignored_reported) {
        h_destroy_ignored_reported = TRUE;
        h_audit_event("warn", "self-destruct", "已忽略来自非测试明文源的远程自毁指令（仅已激活受信任源可下发销毁）");
    }
    if (h_client_pid && !proc_alive(h_client_pid)) {
        h_diagnose_client_exit(NULL, h_client_pid, h_started, !h_report.injectEvidence.endpointReady);
        if (cx_silent_client_exited(&h_silent, h_client_pid))
            h_audit_event("warn", "silent", "静默监控触发：托管考试客户端进程已退出，发起清理（原因=client-exited）");
    }
    if (h_silent.state == CX_SILENT_DESTRUCT_REQUESTED) { h_silent_begin_destruct(FALSE); return; }
    if (h_silent_next_tick && now - h_silent_next_tick < 5000) return;
    h_silent_next_tick = now;
    if (!h_destruct_enter(0)) return;
    h_silent_cleanup_pass(FALSE);
    h_destruct_leave();
}

static void h_silent_widen(const char *src, WCHAR *dst, DWORD cap) {
    DWORD i = 0;
    if (!dst || cap == 0) return;
    while (src && src[i] && i + 1 < cap) { dst[i] = (WCHAR)(unsigned char)src[i]; ++i; }
    dst[i] = 0;
}

static const char *h_silent_state_label(int state) {
    switch (state) {
        case CX_SILENT_IDLE: return "空闲";
        case CX_SILENT_WATCHING: return "监控中";
        case CX_SILENT_FULLSCREEN_SEEN: return "已确认全屏";
        case CX_SILENT_DESTRUCT_REQUESTED: return "待自毁";
        case CX_SILENT_FINISHED: return "已完成";
        default: return "未知";
    }
}

static const char *h_silent_reason_label(const WCHAR *reason) {
    if (!reason || !reason[0]) return "未指定";
    if (!lstrcmpW(reason, L"shortcut")) return "自毁快捷键";
    if (!lstrcmpW(reason, L"fullscreen-exit")) return "退出全屏";
    if (!lstrcmpW(reason, L"client-exited")) return "客户端退出";
    if (!lstrcmpW(reason, L"remote-destruct")) return "远程自毁指令";
    return "其他";
}

static void h_silent_copy_ascii(const WCHAR *src, char *dst, int cap) {
    int i = 0;
    if (!dst || cap <= 0) return;
    while (src && src[i] && i + 1 < cap) {
        dst[i] = src[i] < 128 ? (char)src[i] : '?';
        ++i;
    }
    dst[i] = 0;
}

static void h_silent_policy_text(const CX_SILENT *silent, const char *scope, char *text, int cap) {
    char keys[300];
    char one[CX_SILENT_KEY_CAP];
    int at = 0, index;
    keys[0] = 0;
    for (index = 0; index < silent->keyCount; ++index) {
        int j = 0;
        h_silent_copy_ascii(silent->keys[index], one, (int)sizeof(one));
        if (index && at + 1 < (int)sizeof(keys)) keys[at++] = ',';
        while (one[j] && at + 1 < (int)sizeof(keys)) keys[at++] = one[j++];
        keys[at] = 0;
    }
    wsprintfA(text, "%s：退全屏自毁=%s，自毁快捷键(%d)=%s", scope,
              silent->fullscreenExit ? "开启" : "关闭", silent->keyCount, keys[0] ? keys : "无");
    text[cap - 1] = 0;
}

static BOOL h_safe_enum_token(const char *src, char *dst, DWORD cap) {
    DWORD i = 0;
    if (!dst || cap < 2) return FALSE;
    dst[0] = 0;
    if (!src || !src[0]) return FALSE;
    while (src[i] && i + 1 < cap) {
        char c = src[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.')) return FALSE;
        dst[i++] = c;
    }
    if (src[i] != 0) return FALSE;
    dst[i] = 0;
    return i > 0;
}

static const char *h_search_reason_zh(const char *reason) {
    if (!reason || !reason[0] || !lstrcmpA(reason, "none")) return "无";
    if (!lstrcmpA(reason, "no-key") || !lstrcmpA(reason, "missing-key")) return "缺少题库密钥";
    if (!lstrcmpA(reason, "missing-baseurl")) return "未配置题库服务地址";
    if (!lstrcmpA(reason, "invalid-baseurl")) return "题库服务地址格式无效";
    if (!lstrcmpA(reason, "timeout")) return "题库请求超时";
    if (!lstrcmpA(reason, "network")) return "网络连接失败或中断";
    if (!lstrcmpA(reason, "unauthorized")) return "身份鉴权失败或令牌失效";
    if (!lstrcmpA(reason, "quota")) return "访问令牌额度已耗尽";
    if (!lstrcmpA(reason, "balance")) return "账户余额不足";
    if (!lstrcmpA(reason, "ai-unavailable")) return "服务端未开启AI兜底";
    if (!lstrcmpA(reason, "invalid-input")) return "题目数据无效";
    if (!lstrcmpA(reason, "unsafe")) return "AI判定不满足安全作答条件";
    if (!lstrcmpA(reason, "no-answer") || !lstrcmpA(reason, "empty")) return "题库未命中答案";
    if (!lstrcmpA(reason, "http-error")) return "服务端返回HTTP错误";
    if (!lstrcmpA(reason, "parse-error")) return "题库响应解析失败";
    if (!lstrcmpA(reason, "upstream-error")) return "上游题库服务异常";
    return "其他搜题异常";
}

static const char *h_page_runtime_stage_zh(const char *stage) {
    if (!stage || !stage[0]) return "未知阶段";
    if (!lstrcmpA(stage, "bundle-start")) return "业务包开始启动";
    if (!lstrcmpA(stage, "bundle-ready")) return "业务包启动完成";
    if (!lstrcmpA(stage, "bundle-failed")) return "业务包启动异常";
    if (!lstrcmpA(stage, "panel-mounted")) return "答题悬浮面板已挂载";
    if (!lstrcmpA(stage, "panel-toggled")) return "悬浮面板展开/折叠状态切换";
    if (!lstrcmpA(stage, "window-error")) return "页面全局未捕获JS错误";
    if (!lstrcmpA(stage, "unhandled-rejection")) return "页面未处理的Promise拒绝";
    return stage;
}

static BOOL h_append_uint(char *dst, DWORD cap, DWORD *at, DWORD value) {
    char digits[12];
    DWORD used = 0, i;
    do { digits[used++] = (char)('0' + value % 10); value /= 10; } while (value);
    if (*at + used + 1 > cap) return FALSE;
    for (i = 0; i < used; ++i) dst[(*at)++] = digits[used - 1 - i];
    dst[*at] = 0;
    return TRUE;
}
static BOOL h_audit_page_message(const char *json, const JT *tokens, int params) {
    const char prefix[] = "__CX_WIN_MSG__";
    int args = jkey(json, tokens, params, "args"), arg, i, length;
    if (args < 0 || tokens[args].type != '[') return FALSE;
    for (arg = args + 1; arg < tokens[args].next; arg = tokens[arg].next) {
        int kindTok;
        if (!jeq(json, tokens, jkey(json, tokens, arg, "type"), "string")) continue;
        h_page_message[0] = 0;
        (void)jstr(json, tokens, jkey(json, tokens, arg, "value"), h_page_message, sizeof(h_page_message));
        if (!h_page_message[0]) continue;
        for (i = 0; prefix[i] && h_page_message[i] == prefix[i]; ++i) { }
        if (prefix[i]) continue;
        length = h_len(h_page_message + i);
        if (jparse(h_page_message + i, length, h_page_message_tokens, HOST_REPLY_TOKENS) <= 0) {
            if (h_debug_mode) h_audit_debug_multiline("warn", "debug", "页面消息JSON解析失败：", h_page_message + i);
            return TRUE;
        }
        kindTok = jkey(h_page_message + i, h_page_message_tokens, 0, "kind");
        if (jeq(h_page_message + i, h_page_message_tokens, kindTok, "bootstrap-error")) {
            int errDetail = jkey(h_page_message + i, h_page_message_tokens, 0, "detail");
            char rawStage[64], safeStage[48], msg[256];
            rawStage[0] = 0; safeStage[0] = 0;
            if (errDetail >= 0 && h_page_message_tokens[errDetail].type == '{') {
                (void)jstr(h_page_message + i, h_page_message_tokens,
                           jkey(h_page_message + i, h_page_message_tokens, errDetail, "stage"),
                           rawStage, sizeof(rawStage));
                (void)h_safe_enum_token(rawStage, safeStage, sizeof(safeStage));
            }
            ++h_report.errors;
            if (h_debug_mode) {
                char *rawMsg = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 4096);
                char *rawStack = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 4096);
                wsprintfA(msg, "引导脚本报告异常（调试模式；阶段=%s）：",
                          rawStage[0] ? rawStage : "未标注");
                if (errDetail >= 0 && h_page_message_tokens[errDetail].type == '{') {
                    if (rawMsg) (void)jstr(h_page_message + i, h_page_message_tokens,
                                           jkey(h_page_message + i, h_page_message_tokens, errDetail, "message"),
                                           rawMsg, 4096);
                    if (rawStack) (void)jstr(h_page_message + i, h_page_message_tokens,
                                             jkey(h_page_message + i, h_page_message_tokens, errDetail, "stack"),
                                             rawStack, 4096);
                }
                h_audit_debug_multiline("warn", "bootstrap", msg, (rawMsg && rawMsg[0]) ? rawMsg : "无消息");
                if (rawStack && rawStack[0]) h_audit_debug_multiline("warn", "bootstrap", "引导脚本异常堆栈：", rawStack);
                if (rawMsg) HeapFree(GetProcessHeap(), 0, rawMsg);
                if (rawStack) HeapFree(GetProcessHeap(), 0, rawStack);
            } else {
                wsprintfA(msg, "引导脚本报告异常（阶段=%s，私密明细已省略）",
                          safeStage[0] ? safeStage : "未标注");
                h_audit_event("warn", "bootstrap", msg);
            }
            h_run_log_urgent_tick();
        } else if (jeq(h_page_message + i, h_page_message_tokens, kindTok, "config-sync")) {
            int detail = jkey(h_page_message + i, h_page_message_tokens, 0, "detail");
            if (detail >= 0 && h_page_message_tokens[detail].type == '{'
                && jeq(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, 0, "source"), "chaoxing-plus-windows")
                && jeq(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, 0, "instance"), h_instance)
                && cx_session_can_sync_config(h_current_page->state, jint(json, tokens, jkey(json, tokens, params, "executionContextId"), -1)))
                h_config_queue(h_page_message + i + h_page_message_tokens[detail].start,
                    (DWORD)(h_page_message_tokens[detail].end - h_page_message_tokens[detail].start));
        } else if (jeq(h_page_message + i, h_page_message_tokens, kindTok, "hotkey")) {
            /* 页面侧按键命中上报：正常模式只记动作类别；调试模式附带原始按键名与物理键码。 */
            int hotkeyDetail = jkey(h_page_message + i, h_page_message_tokens, 0, "detail");
            if (hotkeyDetail >= 0 && h_page_message_tokens[hotkeyDetail].type == '{'
                && jeq(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, 0, "instance"), h_instance)) {
                int action = jkey(h_page_message + i, h_page_message_tokens, hotkeyDetail, "action");
                char keyExtra[128];
                keyExtra[0] = 0;
                if (h_debug_mode) {
                    char rawKey[48], rawCode[48];
                    rawKey[0] = rawCode[0] = 0;
                    (void)jstr(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, hotkeyDetail, "key"), rawKey, sizeof(rawKey));
                    (void)jstr(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, hotkeyDetail, "code"), rawCode, sizeof(rawCode));
                    if (rawKey[0] || rawCode[0]) wsprintfA(keyExtra, "（key=%s，code=%s）", rawKey[0] ? rawKey : "-", rawCode[0] ? rawCode : "-");
                }
                if (jeq(h_page_message + i, h_page_message_tokens, action, "answer")) {
                    char hMsg[224];
                    h_last_hotkey_at = GetTickCount();
                    h_last_hotkey_action = "answer";
                    h_hotkey_exit_logged = FALSE;
                    wsprintfA(hMsg, "页面收到手动答题快捷键触发%s", keyExtra);
                    h_audit_event("info", "hotkey", hMsg);
                    h_run_log_urgent_tick();
                } else if (jeq(h_page_message + i, h_page_message_tokens, action, "panel-show")) {
                    char hMsg[224];
                    h_last_hotkey_at = GetTickCount();
                    h_last_hotkey_action = "panel-show";
                    h_hotkey_exit_logged = FALSE;
                    wsprintfA(hMsg, "页面收到面板快捷键，已切换为显示面板%s", keyExtra);
                    h_audit_event("info", "hotkey", hMsg);
                    h_run_log_urgent_tick();
                } else if (jeq(h_page_message + i, h_page_message_tokens, action, "panel-hide")) {
                    char hMsg[224];
                    h_last_hotkey_at = GetTickCount();
                    h_last_hotkey_action = "panel-hide";
                    h_hotkey_exit_logged = FALSE;
                    wsprintfA(hMsg, "页面收到面板快捷键，已隐藏面板%s", keyExtra);
                    h_audit_event("info", "hotkey", hMsg);
                    h_run_log_urgent_tick();
                } else if (jeq(h_page_message + i, h_page_message_tokens, action, "panel-blocked")) {
                    h_audit_event("warn", "hotkey", "面板快捷键命中危险组合规则，已阻止启用以防客户端闪退或误退出");
                } else if (jeq(h_page_message + i, h_page_message_tokens, action, "answer-blocked")) {
                    h_audit_event("warn", "hotkey", "答题快捷键命中危险组合规则，已阻止启用以防客户端闪退或误退出");
                } else if (h_debug_mode) {
                    char rawAct[64], hMsg[256];
                    rawAct[0] = 0;
                    (void)jstr(h_page_message + i, h_page_message_tokens, action, rawAct, sizeof(rawAct));
                    wsprintfA(hMsg, "页面快捷键调试事件：action=%s%s", rawAct[0] ? rawAct : "未知", keyExtra);
                    h_audit_event("info", "hotkey", hMsg);
                }
            }
        } else if (jeq(h_page_message + i, h_page_message_tokens, kindTok, "page-config")) {
            /* 页面报告它拿到的凭据有无（正常模式不含值；调试模式附带页面URL、题库地址与按键等完整信息）。 */
            int pageDetail = jkey(h_page_message + i, h_page_message_tokens, 0, "detail");
            if (pageDetail >= 0 && h_page_message_tokens[pageDetail].type == '{'
                && jeq(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, 0, "instance"), h_instance)) {
                int flag;
                BOOL hasKey = FALSE, hasIdentity = FALSE, hasBaseurl = FALSE, noDisk = FALSE, answerBlocked = FALSE;
                char panelMode[20], safeMode[20], text[320];
                flag = jkey(h_page_message + i, h_page_message_tokens, pageDetail, "hasKey");
                hasKey = flag >= 0 && h_page_message_tokens[flag].type == 'p'
                    && jeq(h_page_message + i, h_page_message_tokens, flag, "true");
                flag = jkey(h_page_message + i, h_page_message_tokens, pageDetail, "hasIdentity");
                hasIdentity = flag >= 0 && h_page_message_tokens[flag].type == 'p'
                    && jeq(h_page_message + i, h_page_message_tokens, flag, "true");
                flag = jkey(h_page_message + i, h_page_message_tokens, pageDetail, "hasBaseurl");
                hasBaseurl = flag >= 0 && h_page_message_tokens[flag].type == 'p'
                    && jeq(h_page_message + i, h_page_message_tokens, flag, "true");
                flag = jkey(h_page_message + i, h_page_message_tokens, pageDetail, "noDiskWrite");
                noDisk = flag >= 0 && h_page_message_tokens[flag].type == 'p'
                    && jeq(h_page_message + i, h_page_message_tokens, flag, "true");
                flag = jkey(h_page_message + i, h_page_message_tokens, pageDetail, "answerBlocked");
                answerBlocked = flag >= 0 && h_page_message_tokens[flag].type == 'p'
                    && jeq(h_page_message + i, h_page_message_tokens, flag, "true");
                panelMode[0] = 0; safeMode[0] = 0;
                (void)jstr(h_page_message + i, h_page_message_tokens,
                           jkey(h_page_message + i, h_page_message_tokens, pageDetail, "panelMode"),
                           panelMode, sizeof(panelMode));
                (void)h_safe_enum_token(panelMode, safeMode, sizeof(safeMode));
                wsprintfA(text, "页面凭据核对：题库密钥=%s，脚本身份=%s，题库地址=%s，面板模式=%s，无盘模式=%s%s",
                          hasKey ? "已下发" : "缺失", hasIdentity ? "已下发" : "缺失",
                          hasBaseurl ? "已下发" : "缺失",
                          !lstrcmpA(safeMode, "hold") ? "按一次切换（长按紧急隐藏）"
                              : (!lstrcmpA(safeMode, "always") ? "常显"
                              : (!lstrcmpA(safeMode, "never") ? "隐藏" : "默认")),
                          noDisk ? "是" : "否",
                          answerBlocked ? "，答题快捷键=因安全限制已阻止" : "");
                h_audit_event((hasKey && !answerBlocked) ? "info" : "warn", "config", text);
                if (h_debug_mode) {
                    char *dbgBuf = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 2048);
                    if (dbgBuf) {
                        DWORD at = 0;
                        char tmp[512];
                        h_append_cstr_trunc(dbgBuf, 2048, &at, "页面调试配置详情：");
                        tmp[0] = 0;
                        (void)jstr(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, pageDetail, "href"), tmp, sizeof(tmp));
                        if (tmp[0]) { h_append_cstr_trunc(dbgBuf, 2048, &at, "href="); h_append_cstr_trunc(dbgBuf, 2048, &at, tmp); h_append_cstr_trunc(dbgBuf, 2048, &at, "，"); }
                        tmp[0] = 0;
                        (void)jstr(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, pageDetail, "baseurl"), tmp, sizeof(tmp));
                        if (tmp[0]) { h_append_cstr_trunc(dbgBuf, 2048, &at, "baseurl="); h_append_cstr_trunc(dbgBuf, 2048, &at, tmp); h_append_cstr_trunc(dbgBuf, 2048, &at, "，"); }
                        tmp[0] = 0;
                        (void)jstr(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, pageDetail, "answerMode"), tmp, sizeof(tmp));
                        if (tmp[0]) { h_append_cstr_trunc(dbgBuf, 2048, &at, "answerMode="); h_append_cstr_trunc(dbgBuf, 2048, &at, tmp); h_append_cstr_trunc(dbgBuf, 2048, &at, "，"); }
                        tmp[0] = 0;
                        (void)jstr(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, pageDetail, "answerKey"), tmp, sizeof(tmp));
                        if (tmp[0]) { h_append_cstr_trunc(dbgBuf, 2048, &at, "answerKey="); h_append_cstr_trunc(dbgBuf, 2048, &at, tmp); h_append_cstr_trunc(dbgBuf, 2048, &at, "，"); }
                        tmp[0] = 0;
                        (void)jstr(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, pageDetail, "panelShortcut"), tmp, sizeof(tmp));
                        if (tmp[0]) { h_append_cstr_trunc(dbgBuf, 2048, &at, "panelShortcut="); h_append_cstr_trunc(dbgBuf, 2048, &at, tmp); }
                        h_audit_debug_multiline("info", "config", dbgBuf, NULL);
                        HeapFree(GetProcessHeap(), 0, dbgBuf);
                    }
                }
            }
        } else if (jeq(h_page_message + i, h_page_message_tokens, kindTok, "panel-mode")) {
            /* 页面报告它实际拿到的面板显示模式：hold 下发失败或按键缺失时，
               这里能直接看出是哪一环（值只记模式名与布尔，不落按键）。 */
            int panelDetail = jkey(h_page_message + i, h_page_message_tokens, 0, "detail");
            if (panelDetail >= 0 && h_page_message_tokens[panelDetail].type == '{'
                && jeq(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, 0, "instance"), h_instance)) {
                char mode[16];
                int hasKey = jkey(h_page_message + i, h_page_message_tokens, panelDetail, "hasKey");
                int hasShortcut = jkey(h_page_message + i, h_page_message_tokens, panelDetail, "hasShortcut");
                BOOL keyPresent = hasKey >= 0 && h_page_message_tokens[hasKey].type == 'p'
                    && jeq(h_page_message + i, h_page_message_tokens, hasKey, "true");
                BOOL shortcutConfigured = hasShortcut >= 0 && h_page_message_tokens[hasShortcut].type == 'p'
                    && jeq(h_page_message + i, h_page_message_tokens, hasShortcut, "true");
                if (!jstr(h_page_message + i, h_page_message_tokens,
                          jkey(h_page_message + i, h_page_message_tokens, panelDetail, "mode"), mode, 16)) mode[0] = 0;
                if (!lstrcmpA(mode, "hold"))
                    h_audit_event(keyPresent ? "info" : "warn", "panel", keyPresent
                        ? "面板模式生效：按一次切换显示/隐藏，长按紧急隐藏（快捷键有效可用）"
                        : (shortcutConfigured
                            ? "面板模式生效：按一次切换显示/隐藏，长按紧急隐藏，但配置的快捷键因安全限制不可用，面板将保持隐藏"
                            : "面板模式生效：按一次切换显示/隐藏，长按紧急隐藏，但未配置面板快捷键，面板将保持隐藏"));
                else if (!lstrcmpA(mode, "always")) h_audit_event("info", "panel", "面板模式生效：始终显示悬浮面板");
                else if (!lstrcmpA(mode, "never")) h_audit_event("info", "panel", "面板模式生效：始终隐藏悬浮面板");
                else h_audit_event("warn", "panel", "未下发指定面板显示模式，沿用宿主默认策略");
            }
        } else if (jeq(h_page_message + i, h_page_message_tokens, kindTok, "panel-shell")) {
            int shellDetail = jkey(h_page_message + i, h_page_message_tokens, 0, "detail");
            if (shellDetail >= 0 && h_page_message_tokens[shellDetail].type == '{'
                && jeq(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, 0, "instance"), h_instance)) {
                int collapsed = jkey(h_page_message + i, h_page_message_tokens, shellDetail, "collapsed");
                BOOL isCollapsed = collapsed >= 0 && h_page_message_tokens[collapsed].type == 'p'
                    && jeq(h_page_message + i, h_page_message_tokens, collapsed, "true");
                if (h_debug_mode) {
                    char urlBuf[512];
                    urlBuf[0] = 0;
                    (void)jstr(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, shellDetail, "url"), urlBuf, sizeof(urlBuf));
                    h_audit_debug_multiline("info", "panel",
                        isCollapsed ? "折叠面板占位壳已挂载（初始状态=折叠），URL=" : "面板占位壳已挂载（初始状态=展开），URL=",
                        urlBuf[0] ? urlBuf : "(无)");
                } else {
                    h_audit_event("info", "panel", isCollapsed
                        ? "折叠面板占位壳已挂载（初始状态=折叠）"
                        : "面板占位壳已挂载（初始状态=展开）");
                }
            }
        } else if (jeq(h_page_message + i, h_page_message_tokens, kindTok, "panel-state")) {
            int stateDetail = jkey(h_page_message + i, h_page_message_tokens, 0, "detail");
            if (stateDetail >= 0 && h_page_message_tokens[stateDetail].type == '{'
                && jeq(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, 0, "instance"), h_instance)) {
                int cnt = jint(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, stateDetail, "count"), 0);
                int vis = jint(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, stateDetail, "visible"), 0);
                int prevCnt = jint(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, stateDetail, "previousCount"), -1);
                int removed = jint(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, stateDetail, "removed"), 0);
                int initTok = jkey(h_page_message + i, h_page_message_tokens, stateDetail, "initial");
                BOOL isInit = initTok >= 0 && h_page_message_tokens[initTok].type == 'p'
                    && jeq(h_page_message + i, h_page_message_tokens, initTok, "true");
                char msg[224];
                if (isInit) {
                    wsprintfA(msg, "面板生命周期观测启动：当前面板数=%d，可见数=%d", cnt, vis);
                } else {
                    wsprintfA(msg, "面板 DOM 状态变化：当前面板数=%d，可见数=%d，上次数量=%d，被移除=%d",
                              cnt, vis, prevCnt, removed);
                }
                h_audit_event(removed > 0 ? "warn" : "info", "panel", msg);
            }
        } else if (jeq(h_page_message + i, h_page_message_tokens, kindTok, "panel-owner-change")) {
            int ownerDetail = jkey(h_page_message + i, h_page_message_tokens, 0, "detail");
            if (ownerDetail >= 0 && h_page_message_tokens[ownerDetail].type == '{'
                && jeq(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, 0, "instance"), h_instance)) {
                int cnt = jint(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, ownerDetail, "count"), 0);
                int ownerTok = jkey(h_page_message + i, h_page_message_tokens, ownerDetail, "owner");
                BOOL hasOwner = ownerTok >= 0 && h_page_message_tokens[ownerTok].type == 's'
                    && h_page_message_tokens[ownerTok].end > h_page_message_tokens[ownerTok].start;
                char msg[160];
                if (h_debug_mode && hasOwner) {
                    char ownerBuf[512];
                    ownerBuf[0] = 0;
                    (void)jstr(h_page_message + i, h_page_message_tokens, ownerTok, ownerBuf, sizeof(ownerBuf));
                    wsprintfA(msg, "面板文档归属标记变更：当前面板数=%d，归属=", cnt);
                    h_audit_debug_multiline("info", "panel", msg, ownerBuf);
                } else {
                    wsprintfA(msg, "面板文档归属标记变更：当前面板数=%d，归属标记=%s",
                              cnt, hasOwner ? "已设置" : "已清空");
                    h_audit_event("info", "panel", msg);
                }
            }
        } else if (jeq(h_page_message + i, h_page_message_tokens, kindTok, "search-status")) {
            /* 业务搜题状态：正常模式仅记枚举/耗时/计数；调试模式附带完整未脱敏原始响应与错误详情。 */
            int sDetail = jkey(h_page_message + i, h_page_message_tokens, 0, "detail");
            if (sDetail >= 0 && h_page_message_tokens[sDetail].type == '{'
                && jeq(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, 0, "instance"), h_instance)) {
                char rawKind[24], safeKind[24], rawStatus[24], safeStatus[24], rawReason[40], safeReason[40], msg[256];
                int durationMs, cnt;
                rawKind[0] = safeKind[0] = rawStatus[0] = safeStatus[0] = rawReason[0] = safeReason[0] = 0;
                (void)jstr(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, sDetail, "kind"), rawKind, sizeof(rawKind));
                (void)jstr(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, sDetail, "status"), rawStatus, sizeof(rawStatus));
                (void)jstr(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, sDetail, "reason"), rawReason, sizeof(rawReason));
                (void)h_safe_enum_token(rawKind, safeKind, sizeof(safeKind));
                (void)h_safe_enum_token(rawStatus, safeStatus, sizeof(safeStatus));
                (void)h_safe_enum_token(rawReason, safeReason, sizeof(safeReason));
                durationMs = jint(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, sDetail, "durationMs"), -1);
                cnt = jint(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, sDetail, "count"), 0);
                if (durationMs < 0 || durationMs > 86400000) durationMs = 0;
                if (cnt < 0 || cnt > 10000) cnt = 0;
                wsprintfA(msg, "%s%s：结果数=%d，耗时=%dms，说明=%s",
                          !lstrcmpA(safeKind, "ai-fallback") ? "AI兜底搜题" : "普通搜题",
                          !lstrcmpA(safeStatus, "ok") ? "成功"
                              : (!lstrcmpA(safeStatus, "empty") ? "未命中答案" : "失败"),
                          cnt, durationMs, h_search_reason_zh(safeReason));
                h_audit_event(!lstrcmpA(safeStatus, "error") ? "warn" : "info", "search", msg);
                if (h_debug_mode) {
                    int rawDetailTok = jkey(h_page_message + i, h_page_message_tokens, sDetail, "rawDetail");
                    if (rawDetailTok >= 0 && h_page_message_tokens[rawDetailTok].type == 's') {
                        char *rawBuf = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 4096);
                        if (rawBuf) {
                            (void)jstr(h_page_message + i, h_page_message_tokens, rawDetailTok, rawBuf, 4096);
                            if (rawBuf[0]) {
                                h_audit_debug_multiline(!lstrcmpA(safeStatus, "error") ? "warn" : "info", "search",
                                    "搜题原始调试详情：", rawBuf);
                            }
                            HeapFree(GetProcessHeap(), 0, rawBuf);
                        }
                    }
                }
                if (!lstrcmpA(safeStatus, "error")) h_run_log_urgent_tick();
            }
        } else if (jeq(h_page_message + i, h_page_message_tokens, kindTok, "page-runtime")) {
            /* 页面业务运行时里程碑与错误上报：正常模式严格受白名单与协议门禁控制；
               调试模式忽略白名单与协议过滤，完整记录原始阶段、错误类型、错误消息、位置与完整堆栈。 */
            int rDetail = jkey(h_page_message + i, h_page_message_tokens, 0, "detail");
            if (rDetail >= 0 && h_page_message_tokens[rDetail].type == '{'
                && jeq(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, 0, "instance"), h_instance)) {
                char rawStage[64], safeStage[40], rawReason[128], safeReason[40];
                int topTok, durationMs;
                BOOL isTop, isErr, isPageJsErr;
                rawStage[0] = safeStage[0] = rawReason[0] = safeReason[0] = 0;
                (void)jstr(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, rDetail, "stage"), rawStage, sizeof(rawStage));
                (void)jstr(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, rDetail, "reason"), rawReason, sizeof(rawReason));
                (void)h_safe_enum_token(rawStage, safeStage, sizeof(safeStage));
                (void)h_safe_enum_token(rawReason, safeReason, sizeof(safeReason));
                topTok = jkey(h_page_message + i, h_page_message_tokens, rDetail, "top");
                isTop = topTok >= 0 && h_page_message_tokens[topTok].type == 'p'
                    && jeq(h_page_message + i, h_page_message_tokens, topTok, "true");
                durationMs = jint(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, rDetail, "durationMs"), -1);
                isPageJsErr = !lstrcmpA(safeStage, "window-error") || !lstrcmpA(safeStage, "unhandled-rejection");
                if (isPageJsErr && !h_capture_console && !h_debug_mode) return TRUE;
                isErr = !lstrcmpA(safeStage, "bundle-failed") || isPageJsErr;
                if (h_debug_mode) {
                    char rawErrType[96], rawFile[384], rawHref[384], header[768];
                    char *rawMsg = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 4096);
                    char *rawStack = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 6144);
                    int lineNo = jint(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, rDetail, "lineno"), -1);
                    int colNo = jint(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, rDetail, "colno"), -1);
                    DWORD at = 0;
                    rawErrType[0] = rawFile[0] = rawHref[0] = header[0] = 0;
                    (void)jstr(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, rDetail, "errorType"), rawErrType, sizeof(rawErrType));
                    (void)jstr(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, rDetail, "filename"), rawFile, sizeof(rawFile));
                    (void)jstr(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, rDetail, "href"), rawHref, sizeof(rawHref));
                    if (rawMsg) (void)jstr(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, rDetail, "message"), rawMsg, 4096);
                    if (rawStack) (void)jstr(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, rDetail, "stack"), rawStack, 6144);
                    h_append_cstr_trunc(header, sizeof(header), &at, h_page_runtime_stage_zh(rawStage[0] ? rawStage : safeStage));
                    h_append_cstr_trunc(header, sizeof(header), &at, isTop ? "（位置=顶层页面" : "（位置=子框架");
                    if (durationMs >= 0 && durationMs <= 86400000) {
                        char num[24];
                        wsprintfA(num, "，耗时=%dms", durationMs);
                        h_append_cstr_trunc(header, sizeof(header), &at, num);
                    }
                    if (rawReason[0]) { h_append_cstr_trunc(header, sizeof(header), &at, "，明细="); h_append_cstr_trunc(header, sizeof(header), &at, rawReason); }
                    if (rawErrType[0]) { h_append_cstr_trunc(header, sizeof(header), &at, "，错误类型="); h_append_cstr_trunc(header, sizeof(header), &at, rawErrType); }
                    if (rawFile[0]) {
                        char pos[32];
                        h_append_cstr_trunc(header, sizeof(header), &at, "，文件=");
                        h_append_cstr_trunc(header, sizeof(header), &at, rawFile);
                        if (lineNo >= 0) {
                            wsprintfA(pos, ":%d:%d", lineNo, colNo >= 0 ? colNo : 0);
                            h_append_cstr_trunc(header, sizeof(header), &at, pos);
                        }
                    }
                    if (rawHref[0]) { h_append_cstr_trunc(header, sizeof(header), &at, "，页面="); h_append_cstr_trunc(header, sizeof(header), &at, rawHref); }
                    h_append_cstr_trunc(header, sizeof(header), &at, "）");
                    if (rawMsg && rawMsg[0]) {
                        h_append_cstr_trunc(header, sizeof(header), &at, " 消息=");
                        h_audit_debug_multiline(isErr ? "warn" : "info", "runtime", header, rawMsg);
                    } else {
                        h_audit_debug_multiline(isErr ? "warn" : "info", "runtime", header, NULL);
                    }
                    if (rawStack && rawStack[0]) {
                        h_audit_debug_multiline(isErr ? "warn" : "info", "runtime", "完整JS调用堆栈：", rawStack);
                    }
                    if (rawMsg) HeapFree(GetProcessHeap(), 0, rawMsg);
                    if (rawStack) HeapFree(GetProcessHeap(), 0, rawStack);
                } else {
                    char rawErrType[40], rawStack[320], safeStack[288], errExtra[384], msg[640];
                    const char *safeErrType = NULL;
                    BOOL stackAllowed = isErr && cx_adapter_script_stack_diagnostics_allowed();
                    rawErrType[0] = rawStack[0] = safeStack[0] = errExtra[0] = 0;
                    if (stackAllowed) {
                        (void)jstr(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, rDetail, "errorType"), rawErrType, sizeof(rawErrType));
                        (void)jstr(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, rDetail, "stack"), rawStack, sizeof(rawStack));
                        safeErrType = cx_log_error_type_safe(rawErrType);
                        (void)cx_log_sanitize_stack_frames(rawStack, safeStack, sizeof(safeStack));
                        if (safeErrType && safeStack[0]) {
                            wsprintfA(errExtra, "，错误类型=%s，调用帧=%s", safeErrType, safeStack);
                        } else if (safeErrType) {
                            wsprintfA(errExtra, "，错误类型=%s", safeErrType);
                        } else if (safeStack[0]) {
                            wsprintfA(errExtra, "，调用帧=%s", safeStack);
                        }
                    }
                    if (durationMs >= 0 && durationMs <= 86400000) {
                        wsprintfA(msg, "%s（位置=%s，耗时=%dms，明细=%s%s）",
                                  h_page_runtime_stage_zh(safeStage), isTop ? "顶层页面" : "子框架",
                                  durationMs, safeReason[0] ? safeReason : "无", errExtra);
                    } else {
                        wsprintfA(msg, "%s（位置=%s，明细=%s%s）",
                                  h_page_runtime_stage_zh(safeStage), isTop ? "顶层页面" : "子框架",
                                  safeReason[0] ? safeReason : "无", errExtra);
                    }
                    h_audit_event(isErr ? "warn" : "info", "runtime", msg);
                }
                if (isErr) h_run_log_urgent_tick();
            }
        } else if (h_silent_active
            && (jeq(h_page_message + i, h_page_message_tokens, kindTok, "silent-hotkey")
                || jeq(h_page_message + i, h_page_message_tokens, kindTok, "silent-fullscreen"))) {
            int silentDetail = jkey(h_page_message + i, h_page_message_tokens, 0, "detail");
            if (silentDetail >= 0 && h_page_message_tokens[silentDetail].type == '{'
                && jeq(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, 0, "source"), "chaoxing-plus-windows")
                && jeq(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, 0, "instance"), h_instance)) {
                if (jeq(h_page_message + i, h_page_message_tokens, kindTok, "silent-hotkey")) {
                    char rawShortcut[CX_SILENT_KEY_CAP];
                    char silentText[256];
                    WCHAR shortcut[CX_SILENT_KEY_CAP];
                    if (jstr(h_page_message + i, h_page_message_tokens,
                             jkey(h_page_message + i, h_page_message_tokens, silentDetail, "shortcut"),
                             rawShortcut, CX_SILENT_KEY_CAP)) {
                        BOOL matched;
                        int stateBefore = (int)h_silent.state;
                        h_silent_widen(rawShortcut, shortcut, CX_SILENT_KEY_CAP);
                        matched = cx_silent_hotkey(&h_silent, shortcut);
                        wsprintfA(silentText, "静默自毁快捷键上报：快捷键=%s，命中=%s，状态=%s->%s",
                                  rawShortcut, matched ? "是" : "否", h_silent_state_label(stateBefore),
                                  h_silent_state_label((int)h_silent.state));
                        h_audit_event("info", "silent", silentText);
                        if (matched) h_silent_begin_destruct(FALSE);
                    }
                } else {
                    int flag = jkey(h_page_message + i, h_page_message_tokens, silentDetail, "fullscreen");
                    int width, height, screenWidth, screenHeight, stateBefore;
                    char readyState[32];
                    char silentText[256];
                    BOOL fullscreen = FALSE;
                    BOOL accepted;
                    if (flag >= 0 && h_page_message_tokens[flag].type == 'p'
                        && jeq(h_page_message + i, h_page_message_tokens, flag, "true")) fullscreen = TRUE;
                    width = jint(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, silentDetail, "width"), -1);
                    height = jint(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, silentDetail, "height"), -1);
                    screenWidth = jint(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, silentDetail, "screenWidth"), -1);
                    screenHeight = jint(h_page_message + i, h_page_message_tokens, jkey(h_page_message + i, h_page_message_tokens, silentDetail, "screenHeight"), -1);
                    readyState[0] = 0;
                    if (!jstr(h_page_message + i, h_page_message_tokens,
                              jkey(h_page_message + i, h_page_message_tokens, silentDetail, "readyState"),
                              readyState, (DWORD)sizeof(readyState))) readyState[0] = 0;
                    stateBefore = (int)h_silent.state;
                    accepted = cx_silent_fullscreen(&h_silent, fullscreen, h_client_pid);
                    wsprintfA(silentText,
                              "静默全屏状态变化：全屏=%s，视口=%dx%d，屏幕=%dx%d，文档状态=%s，状态=%s->%s，已采纳=%s",
                              fullscreen ? "是" : "否", width, height, screenWidth, screenHeight,
                              readyState[0] ? readyState : "未知",
                              h_silent_state_label(stateBefore), h_silent_state_label((int)h_silent.state), accepted ? "是" : "否");
                    h_audit_event(accepted && h_silent.state == CX_SILENT_DESTRUCT_REQUESTED ? "warn" : "info", "silent", silentText);
                    if (accepted && h_silent.state == CX_SILENT_DESTRUCT_REQUESTED) h_silent_begin_destruct(FALSE);
                }
            }
        } else if (h_debug_mode) {
            /* 调试模式：捕获白名单之外的全部页面桥接消息（如 log / ready / disabled / pong 等）。 */
            char rawKind[64], header[160];
            int detailTok = jkey(h_page_message + i, h_page_message_tokens, 0, "detail");
            rawKind[0] = 0;
            (void)jstr(h_page_message + i, h_page_message_tokens, kindTok, rawKind, sizeof(rawKind));
            wsprintfA(header, "页面桥接消息（kind=%s）：", rawKind[0] ? rawKind : "未知");
            if (detailTok >= 0 && h_page_message_tokens[detailTok].end > h_page_message_tokens[detailTok].start) {
                DWORD dLen = (DWORD)(h_page_message_tokens[detailTok].end - h_page_message_tokens[detailTok].start);
                DWORD copyLen = dLen < 4095 ? dLen : 4095;
                char *detailBuf = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, copyLen + 1);
                if (detailBuf) {
                    CopyMemory(detailBuf, h_page_message + i + h_page_message_tokens[detailTok].start, copyLen);
                    detailBuf[copyLen] = 0;
                    h_audit_debug_multiline("info", "debug", header, detailBuf);
                    HeapFree(GetProcessHeap(), 0, detailBuf);
                }
            } else {
                h_audit_event("info", "debug", header);
            }
        }
        return TRUE;
    }
    return FALSE;
}
static BOOL h_operation_active(void) {
    if (!cx_script_lease_valid()) return FALSE;
    if (h_silent_done) return FALSE;
    if (h_client_pid && !proc_alive(h_client_pid)) { h_note_client_exit_after_hotkey(); return FALSE; }
    if (h_duration && GetTickCount() - h_started >= h_duration) return FALSE;
    if (h_ui_sending && (!h_current_page || !h_current_page->uiReady || h_current_page->uiEpoch != h_ui_epoch
        || !cx_session_can_sync_config(h_current_page->state, h_current_page->uiContext))) return FALSE;
    return !h_task_pending || !h_current_page || cx_session_task_active(h_current_page->state, &h_current_task);
}
/* 从 CDP Runtime.exceptionThrown.exceptionDetails 仅提取本客户端自身脚本的脱敏调用帧。
   严格过滤掉所有网页自身/第三方脚本帧，绝不输出域名、路径、查询串或异常原文。 */
static BOOL h_extract_cdp_own_stack(const char *json, const JT *tokens, int details, char *out, DWORD cap) {
    int stackTok, framesTok, frame, frames = 0;
    DWORD outAt = 0;
    if (!out || cap < 16) return FALSE;
    out[0] = 0;
    if (details < 0 || tokens[details].type != '{') return FALSE;
    stackTok = jkey(json, tokens, details, "stackTrace");
    framesTok = (stackTok >= 0 && tokens[stackTok].type == '{')
        ? jkey(json, tokens, stackTok, "callFrames") : -1;
    if (framesTok >= 0 && tokens[framesTok].type == '[') {
        for (frame = framesTok + 1; frame < tokens[framesTok].next && frames < 6; frame = tokens[frame].next) {
            char rawUrl[128], rawFn[64], safeFn[44], frameBuf[112];
            const char *ownScript;
            int lineNo, colNo;
            DWORD fLen;
            if (tokens[frame].type != '{') continue;
            rawUrl[0] = rawFn[0] = safeFn[0] = 0;
            if (!jstr(json, tokens, jkey(json, tokens, frame, "url"), rawUrl, sizeof(rawUrl))) continue;
            ownScript = cx_log_own_script_name(rawUrl);
            if (!ownScript) continue;
            lineNo = jint(json, tokens, jkey(json, tokens, frame, "lineNumber"), -1);
            colNo = jint(json, tokens, jkey(json, tokens, frame, "columnNumber"), -1);
            if (lineNo < 0 || lineNo > 999999 || colNo < 0 || colNo > 999999) continue;
            (void)jstr(json, tokens, jkey(json, tokens, frame, "functionName"), rawFn, sizeof(rawFn));
            (void)cx_log_sanitize_fn_name(rawFn, safeFn, sizeof(safeFn));
            if (safeFn[0]) wsprintfA(frameBuf, "%s@%s:%d:%d", safeFn, ownScript, lineNo + 1, colNo + 1);
            else wsprintfA(frameBuf, "%s:%d:%d", ownScript, lineNo + 1, colNo + 1);
            fLen = (DWORD)lstrlenA(frameBuf);
            if (frames > 0) {
                if (outAt + 4 + fLen + 1 > cap) break;
                CopyMemory(out + outAt, " <- ", 4);
                outAt += 4;
            } else {
                if (outAt + fLen + 1 > cap) return FALSE;
            }
            CopyMemory(out + outAt, frameBuf, fLen);
            outAt += fLen;
            out[outAt] = 0;
            ++frames;
        }
    }
    if (frames == 0) {
        char rawUrl[128];
        const char *ownScript;
        int lineNo = jint(json, tokens, jkey(json, tokens, details, "lineNumber"), -1);
        int colNo = jint(json, tokens, jkey(json, tokens, details, "columnNumber"), -1);
        rawUrl[0] = 0;
        if (jstr(json, tokens, jkey(json, tokens, details, "url"), rawUrl, sizeof(rawUrl))
            && (ownScript = cx_log_own_script_name(rawUrl)) != NULL
            && lineNo >= 0 && lineNo <= 999999 && colNo >= 0 && colNo <= 999999) {
            wsprintfA(out, "%s:%d:%d", ownScript, lineNo + 1, colNo + 1);
            return TRUE;
        }
        return FALSE;
    }
    return TRUE;
}

/* 调试模式专用：从 CDP stackTrace/exceptionDetails 提取全部调用帧（不限自身脚本、不过滤域名与函数名）。 */
static BOOL h_extract_cdp_full_stack(const char *json, const JT *tokens, int container, char *out, DWORD cap) {
    int stackTok, framesTok, frame, frames = 0;
    DWORD at = 0;
    if (!out || cap < 32) return FALSE;
    out[0] = 0;
    if (container < 0 || tokens[container].type != '{') return FALSE;
    stackTok = jkey(json, tokens, container, "stackTrace");
    framesTok = (stackTok >= 0 && tokens[stackTok].type == '{')
        ? jkey(json, tokens, stackTok, "callFrames") : -1;
    if (framesTok >= 0 && tokens[framesTok].type == '[') {
        for (frame = framesTok + 1; frame < tokens[framesTok].next && frames < 32; frame = tokens[frame].next) {
            char rawUrl[512], rawFn[128], posBuf[32];
            int lineNo, colNo;
            if (tokens[frame].type != '{') continue;
            rawUrl[0] = rawFn[0] = posBuf[0] = 0;
            (void)jstr(json, tokens, jkey(json, tokens, frame, "url"), rawUrl, sizeof(rawUrl));
            (void)jstr(json, tokens, jkey(json, tokens, frame, "functionName"), rawFn, sizeof(rawFn));
            lineNo = jint(json, tokens, jkey(json, tokens, frame, "lineNumber"), -1);
            colNo = jint(json, tokens, jkey(json, tokens, frame, "columnNumber"), -1);
            if (frames > 0) h_append_cstr_trunc(out, cap, &at, "\n");
            h_append_cstr_trunc(out, cap, &at, "at ");
            if (rawFn[0]) {
                h_append_cstr_trunc(out, cap, &at, rawFn);
                h_append_cstr_trunc(out, cap, &at, " (");
            }
            h_append_cstr_trunc(out, cap, &at, rawUrl[0] ? rawUrl : "<anonymous>");
            if (lineNo >= 0) {
                wsprintfA(posBuf, ":%d:%d", lineNo + 1, colNo >= 0 ? colNo + 1 : 0);
                h_append_cstr_trunc(out, cap, &at, posBuf);
            }
            if (rawFn[0]) h_append_cstr_trunc(out, cap, &at, ")");
            ++frames;
        }
    }
    if (frames == 0) {
        char rawUrl[512], posBuf[32];
        int lineNo = jint(json, tokens, jkey(json, tokens, container, "lineNumber"), -1);
        int colNo = jint(json, tokens, jkey(json, tokens, container, "columnNumber"), -1);
        rawUrl[0] = 0;
        (void)jstr(json, tokens, jkey(json, tokens, container, "url"), rawUrl, sizeof(rawUrl));
        if (rawUrl[0]) {
            h_append_cstr_trunc(out, cap, &at, rawUrl);
            if (lineNo >= 0) {
                wsprintfA(posBuf, ":%d:%d", lineNo + 1, colNo >= 0 ? colNo + 1 : 0);
                h_append_cstr_trunc(out, cap, &at, posBuf);
            }
            return TRUE;
        }
        return FALSE;
    }
    return TRUE;
}

/* 调试模式专用：将 Runtime.consoleAPICalled.args 全部格式化为原始文本（不省略任何参数）。 */
static void h_format_cdp_console_args(const char *json, const JT *tokens, int argsTok, char *out, DWORD cap) {
    char *tmp;
    int arg, count = 0;
    DWORD at = 0;
    if (!out || cap < 8) return;
    out[0] = 0;
    if (argsTok < 0 || tokens[argsTok].type != '[') return;
    tmp = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 4096);
    if (!tmp) return;
    for (arg = argsTok + 1; arg < tokens[argsTok].next && at + 16 < cap; arg = tokens[arg].next) {
        int valTok, descTok, typeTok, classTok, unserialTok, previewTok, propsTok;
        if (tokens[arg].type != '{') continue;
        if (count > 0) h_append_cstr_trunc(out, cap, &at, " ");
        ++count;
        valTok = jkey(json, tokens, arg, "value");
        descTok = jkey(json, tokens, arg, "description");
        typeTok = jkey(json, tokens, arg, "type");
        classTok = jkey(json, tokens, arg, "className");
        unserialTok = jkey(json, tokens, arg, "unserializableValue");
        previewTok = jkey(json, tokens, arg, "preview");
        if (valTok >= 0) {
            if (tokens[valTok].type == 's') {
                tmp[0] = 0;
                (void)jstr(json, tokens, valTok, tmp, 4096);
                h_append_cstr_trunc(out, cap, &at, tmp);
            } else {
                int len = tokens[valTok].end - tokens[valTok].start;
                if (len > 0) {
                    DWORD take = (DWORD)(len < 4095 ? len : 4095);
                    CopyMemory(tmp, json + tokens[valTok].start, take);
                    tmp[take] = 0;
                    h_append_cstr_trunc(out, cap, &at, tmp);
                }
            }
        } else if (previewTok >= 0 && tokens[previewTok].type == '{'
            && (propsTok = jkey(json, tokens, previewTok, "properties")) >= 0
            && tokens[propsTok].type == '[') {
            int prop, pCount = 0;
            h_append_cstr_trunc(out, cap, &at, "{");
            for (prop = propsTok + 1; prop < tokens[propsTok].next && at + 24 < cap; prop = tokens[prop].next) {
                char pName[128], pVal[256];
                if (tokens[prop].type != '{') continue;
                pName[0] = pVal[0] = 0;
                (void)jstr(json, tokens, jkey(json, tokens, prop, "name"), pName, sizeof(pName));
                (void)jstr(json, tokens, jkey(json, tokens, prop, "value"), pVal, sizeof(pVal));
                if (pCount > 0) h_append_cstr_trunc(out, cap, &at, ", ");
                if (pName[0]) {
                    h_append_cstr_trunc(out, cap, &at, pName);
                    h_append_cstr_trunc(out, cap, &at, ": ");
                }
                h_append_cstr_trunc(out, cap, &at, pVal[0] ? pVal : "...");
                ++pCount;
            }
            h_append_cstr_trunc(out, cap, &at, "}");
        } else if (descTok >= 0 && tokens[descTok].type == 's') {
            tmp[0] = 0;
            (void)jstr(json, tokens, descTok, tmp, 4096);
            h_append_cstr_trunc(out, cap, &at, tmp);
        } else if (unserialTok >= 0 && tokens[unserialTok].type == 's') {
            tmp[0] = 0;
            (void)jstr(json, tokens, unserialTok, tmp, 4096);
            h_append_cstr_trunc(out, cap, &at, tmp);
        } else if (jeq(json, tokens, typeTok, "undefined")) {
            h_append_cstr_trunc(out, cap, &at, "undefined");
        } else {
            char label[96];
            label[0] = 0;
            if (classTok >= 0) (void)jstr(json, tokens, classTok, label, sizeof(label));
            if (!label[0] && typeTok >= 0) (void)jstr(json, tokens, typeTok, label, sizeof(label));
            h_append_cstr_trunc(out, cap, &at, "[");
            h_append_cstr_trunc(out, cap, &at, label[0] ? label : "object");
            h_append_cstr_trunc(out, cap, &at, "]");
        }
    }
    HeapFree(GetProcessHeap(), 0, tmp);
}

static void h_dispatch_event(const char *json, DWORD length) {
    JT *tokens = h_event_tokens;
    int params, frame, method;
    if (!h_current_page || !h_current_page->state) return;
    cx_session_feed(h_current_page->state, json, length);
    if (h_current_page->uiReady && !cx_session_can_sync_config(h_current_page->state, h_current_page->uiContext))
        h_ui_reset_document(h_current_page);
    h_sample_page(h_current_page);
    if (jparse(json, (int)length, tokens, HOST_REPLY_TOKENS) <= 0) return;
    method = jkey(json, tokens, 0, "method");
    if (jeq(json, tokens, method, "Page.frameNavigated")) {
        params = jkey(json, tokens, 0, "params");
        frame = jkey(json, tokens, params, "frame");
        if (frame >= 0 && jkey(json, tokens, frame, "parentId") < 0) {
            h_ui_reset_document(h_current_page);
            h_current_page->ensureAt = GetTickCount() + 2500;
            h_current_page->ensureStage = 0;
            h_current_page->ensurePending = TRUE;
            if (h_debug_mode) {
                char urlBuf[512];
                urlBuf[0] = 0;
                (void)jstr(json, tokens, jkey(json, tokens, frame, "url"), urlBuf, sizeof(urlBuf));
                h_audit_debug_multiline("info", "nav", "顶层文档发生页面跳转（已重置界面日志并安排注入补检），URL=", urlBuf[0] ? urlBuf : "(无)");
            } else {
                h_audit_event("info", "nav", "顶层文档发生页面跳转，已重置界面日志并安排注入补检");
            }
        }
    } else if (jeq(json, tokens, method, "Page.domContentEventFired") || jeq(json, tokens, method, "Page.loadEventFired")) {
        /* 弱网页面加载超过 2.5s 后才真正触发 DOMContentLoaded/load；若尚未确认
           bundle 落地，立即安排一次补检，避免首轮 ensure 跑早了以后永久不注。 */
        if (!h_report.injectEvidence.bundleInPage) {
            h_current_page->ensureAt = GetTickCount();
            h_current_page->ensurePending = TRUE;
        }
    } else if (jeq(json, tokens, method, "Inspector.targetCrashed")) {
        ++h_report.errors;
        h_audit_event("error", "crash", "检测到客户端页面渲染进程崩溃（Inspector.targetCrashed），页面可能已白屏或闪退");
        h_run_log_urgent_tick();
    } else if (jeq(json, tokens, method, "Inspector.detached")) {
        char rawReason[128], safeReason[48], msg[256];
        params = jkey(json, tokens, 0, "params");
        rawReason[0] = safeReason[0] = 0;
        if (params >= 0) {
            (void)jstr(json, tokens, jkey(json, tokens, params, "reason"), rawReason, sizeof(rawReason));
            (void)h_safe_enum_token(rawReason, safeReason, sizeof(safeReason));
        }
        wsprintfA(msg, "CDP 调试器连接被分离（Inspector.detached，原因=%s）",
                  h_debug_mode ? (rawReason[0] ? rawReason : "目标已关闭或未知")
                               : (safeReason[0] ? safeReason : "目标已关闭或未知"));
        h_audit_event("warn", "session", msg);
        h_run_log_urgent_tick();
    } else if ((h_capture_console || h_debug_mode) && jeq(json, tokens, method, "Runtime.exceptionThrown")) {
        int details, excObj, lineNo = -1, colNo = -1, ctxId = -1;
        params = jkey(json, tokens, 0, "params");
        details = params >= 0 ? jkey(json, tokens, params, "exceptionDetails") : -1;
        if (details >= 0) {
            lineNo = jint(json, tokens, jkey(json, tokens, details, "lineNumber"), -1);
            colNo = jint(json, tokens, jkey(json, tokens, details, "columnNumber"), -1);
            ctxId = jint(json, tokens, jkey(json, tokens, details, "executionContextId"), -1);
        }
        ++h_report.errors;
        if (h_debug_mode) {
            char rawClass[96], rawText[384], rawUrl[512], header[768];
            char *excDesc = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 6144);
            char *fullStack = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 6144);
            DWORD at = 0;
            rawClass[0] = rawText[0] = rawUrl[0] = header[0] = 0;
            if (details >= 0) {
                (void)jstr(json, tokens, jkey(json, tokens, details, "text"), rawText, sizeof(rawText));
                (void)jstr(json, tokens, jkey(json, tokens, details, "url"), rawUrl, sizeof(rawUrl));
                excObj = jkey(json, tokens, details, "exception");
                if (excObj >= 0 && tokens[excObj].type == '{') {
                    (void)jstr(json, tokens, jkey(json, tokens, excObj, "className"), rawClass, sizeof(rawClass));
                    if (excDesc) (void)jstr(json, tokens, jkey(json, tokens, excObj, "description"), excDesc, 6144);
                }
                if (fullStack) (void)h_extract_cdp_full_stack(json, tokens, details, fullStack, 6144);
            }
            {
                char headPart[160];
                wsprintfA(headPart, "捕获页面脚本异常（调试模式；上下文=%d，行=%d，列=%d",
                          ctxId, lineNo >= 0 ? lineNo + 1 : lineNo, colNo >= 0 ? colNo + 1 : colNo);
                h_append_cstr_trunc(header, sizeof(header), &at, headPart);
            }
            if (rawClass[0]) { h_append_cstr_trunc(header, sizeof(header), &at, "，类型="); h_append_cstr_trunc(header, sizeof(header), &at, rawClass); }
            if (rawUrl[0]) { h_append_cstr_trunc(header, sizeof(header), &at, "，脚本="); h_append_cstr_trunc(header, sizeof(header), &at, rawUrl); }
            h_append_cstr_trunc(header, sizeof(header), &at, "）：");
            if (excDesc && excDesc[0]) {
                h_audit_debug_multiline("error", "page", header, excDesc);
            } else {
                h_audit_debug_multiline("error", "page", header, rawText[0] ? rawText : "无异常描述");
            }
            if (fullStack && fullStack[0]) {
                h_audit_debug_multiline("error", "page", "CDP 完整调用栈：", fullStack);
            }
            if (excDesc) HeapFree(GetProcessHeap(), 0, excDesc);
            if (fullStack) HeapFree(GetProcessHeap(), 0, fullStack);
            h_run_log_urgent_tick();
        } else {
            char rawClass[40], ownStack[288], msg[512];
            const char *safeErrType = NULL;
            rawClass[0] = ownStack[0] = 0;
            if (details >= 0 && cx_adapter_script_stack_diagnostics_allowed()) {
                excObj = jkey(json, tokens, details, "exception");
                if (excObj >= 0 && tokens[excObj].type == '{') {
                    (void)jstr(json, tokens, jkey(json, tokens, excObj, "className"), rawClass, sizeof(rawClass));
                    safeErrType = cx_log_error_type_safe(rawClass);
                }
                (void)h_extract_cdp_own_stack(json, tokens, details, ownStack, sizeof(ownStack));
            }
            if (cx_adapter_script_stack_diagnostics_allowed()) {
                wsprintfA(msg, "捕获页面脚本异常（私密原文已省略；上下文=%d，行=%d，列=%d，错误类型=%s，调用帧=%s）",
                          ctxId, lineNo, colNo,
                          safeErrType ? safeErrType : "UnknownError",
                          ownStack[0] ? ownStack : "非本客户端脚本(已省略)");
            } else {
                wsprintfA(msg, "捕获页面脚本异常（私密原文已省略；上下文=%d，行=%d，列=%d）", ctxId, lineNo, colNo);
            }
            h_audit_event("warn", "page", msg);
        }
    } else if (jeq(json, tokens, method, "Runtime.consoleAPICalled")) {
        BOOL isBridgeMsg;
        params = jkey(json, tokens, 0, "params");
        isBridgeMsg = h_audit_page_message(json, tokens, params);
        if (h_debug_mode) {
            if (!isBridgeMsg) {
                char consoleType[32], header[160];
                int ctxId = jint(json, tokens, jkey(json, tokens, params, "executionContextId"), -1);
                int argsTok = jkey(json, tokens, params, "args");
                const char *auditLevel = "info";
                char *argsText = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 6144);
                consoleType[0] = 0;
                (void)jstr(json, tokens, jkey(json, tokens, params, "type"), consoleType, sizeof(consoleType));
                if (!lstrcmpA(consoleType, "error") || !lstrcmpA(consoleType, "assert")) auditLevel = "error";
                else if (!lstrcmpA(consoleType, "warning") || !lstrcmpA(consoleType, "warn")) auditLevel = "warn";
                wsprintfA(header, "console.%s（上下文=%d）：", consoleType[0] ? consoleType : "log", ctxId);
                if (argsText) {
                    h_format_cdp_console_args(json, tokens, argsTok, argsText, 6144);
                    h_audit_debug_multiline(auditLevel, "console", header, argsText[0] ? argsText : "(无参数)");
                    HeapFree(GetProcessHeap(), 0, argsText);
                } else {
                    h_audit_event(auditLevel, "console", header);
                }
                if (!lstrcmpA(consoleType, "error") || !lstrcmpA(consoleType, "assert") || !lstrcmpA(consoleType, "trace")) {
                    char *traceBuf = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 4096);
                    if (traceBuf) {
                        if (h_extract_cdp_full_stack(json, tokens, params, traceBuf, 4096)) {
                            h_audit_debug_multiline(auditLevel, "console", "控制台调用栈：", traceBuf);
                        }
                        HeapFree(GetProcessHeap(), 0, traceBuf);
                    }
                    if (!lstrcmpA(consoleType, "error") || !lstrcmpA(consoleType, "assert")) h_run_log_urgent_tick();
                }
            }
        } else if (h_capture_console && jeq(json, tokens, jkey(json, tokens, params, "type"), "error")) {
            int ctxId = jint(json, tokens, jkey(json, tokens, params, "executionContextId"), -1);
            int argsTok = jkey(json, tokens, params, "args");
            int argCount = (argsTok >= 0 && tokens[argsTok].type == '[') ? tokens[argsTok].count : 0;
            char msg[192];
            wsprintfA(msg, "捕获页面控制台错误（私密原文已省略；上下文=%d，参数数=%d）", ctxId, argCount);
            h_audit_event("warn", "page", msg);
        }
    } else if (h_debug_mode && jeq(json, tokens, method, "Log.entryAdded")) {
        int entryTok;
        params = jkey(json, tokens, 0, "params");
        entryTok = params >= 0 ? jkey(json, tokens, params, "entry") : -1;
        if (entryTok >= 0 && tokens[entryTok].type == '{') {
            char src[48], lvl[32], urlBuf[512], header[768];
            char *textBuf = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, 4096);
            int lineNo = jint(json, tokens, jkey(json, tokens, entryTok, "lineNumber"), -1);
            const char *auditLevel = "info";
            DWORD at = 0;
            src[0] = lvl[0] = urlBuf[0] = header[0] = 0;
            (void)jstr(json, tokens, jkey(json, tokens, entryTok, "source"), src, sizeof(src));
            (void)jstr(json, tokens, jkey(json, tokens, entryTok, "level"), lvl, sizeof(lvl));
            (void)jstr(json, tokens, jkey(json, tokens, entryTok, "url"), urlBuf, sizeof(urlBuf));
            if (textBuf) (void)jstr(json, tokens, jkey(json, tokens, entryTok, "text"), textBuf, 4096);
            if (!lstrcmpA(lvl, "error")) auditLevel = "error";
            else if (!lstrcmpA(lvl, "warning")) auditLevel = "warn";
            {
                char headPart[144];
                wsprintfA(headPart, "浏览器内核日志（来源=%s，级别=%s", src[0] ? src : "unknown", lvl[0] ? lvl : "info");
                h_append_cstr_trunc(header, sizeof(header), &at, headPart);
            }
            if (urlBuf[0]) {
                h_append_cstr_trunc(header, sizeof(header), &at, "，URL=");
                h_append_cstr_trunc(header, sizeof(header), &at, urlBuf);
                if (lineNo >= 0) {
                    char pos[24];
                    wsprintfA(pos, ":%d", lineNo + 1);
                    h_append_cstr_trunc(header, sizeof(header), &at, pos);
                }
            }
            h_append_cstr_trunc(header, sizeof(header), &at, "）：");
            h_audit_debug_multiline(auditLevel, "browser-log", header, (textBuf && textBuf[0]) ? textBuf : "(空)");
            if (textBuf) HeapFree(GetProcessHeap(), 0, textBuf);
        }
    }
}
static BOOL h_append_bytes(char *out, DWORD cap, DWORD *at, const char *text, DWORD length) {
    if (!out || !at || !text || *at >= cap || length >= cap - *at) return FALSE;
    CopyMemory(out + *at, text, length); *at += length; out[*at] = 0; return TRUE;
}
static BOOL h_json_quote(char *out, DWORD cap, DWORD *at, const char *text, DWORD length) {
    static const char hex[] = "0123456789abcdef";
    DWORD i, need; unsigned char c;
    if (!out || !at || !text || *at >= cap || cap - *at < 2) return FALSE; out[(*at)++] = '"';
    for (i = 0; i < length; ++i) {
        c = (unsigned char)text[i];
        need = (c == '"' || c == '\\' || c == '\r' || c == '\n' || c == '\t') ? 2 : (c < 32 ? 6 : 1);
        if (*at > cap - need - 1) return FALSE;
        if (c == '"' || c == '\\') { out[(*at)++] = '\\'; out[(*at)++] = (char)c; }
        else if (c == '\r') { out[(*at)++] = '\\'; out[(*at)++] = 'r'; }
        else if (c == '\n') { out[(*at)++] = '\\'; out[(*at)++] = 'n'; }
        else if (c == '\t') { out[(*at)++] = '\\'; out[(*at)++] = 't'; }
        else if (c < 32) { out[(*at)++] = '\\'; out[(*at)++] = 'u'; out[(*at)++] = '0'; out[(*at)++] = '0'; out[(*at)++] = hex[c >> 4]; out[(*at)++] = hex[c & 15]; }
        else out[(*at)++] = (char)c;
    }
    if (*at >= cap) return FALSE; out[(*at)++] = '"'; out[*at] = 0; return TRUE;
}
static BOOL h_wait_reply(NET_WS *ws, DWORD id, BOOL requireTrue, char **replyOut, DWORD *lengthOut, WCHAR *error, DWORD errorCap) {
    JT *tokens;
    char *reply = NULL;
    DWORD started = GetTickCount(), length = 0, elapsed, wait;
    int received, count, result, exception, remote, type, value;
    if (replyOut) *replyOut = NULL;
    if (lengthOut) *lengthOut = 0;
    h_last_eval_state = H_EVAL_UNCONFIRMED;
    tokens = (JT *)HeapAlloc(GetProcessHeap(), 0, sizeof(JT) * HOST_REPLY_TOKENS);
    if (!tokens) { h_error(error, errorCap, L"out of memory parsing CDP response"); return FALSE; }
    for (;;) {
        elapsed = GetTickCount() - started;
        if (!h_operation_active()) { h_error(error, errorCap, L"CDP operation cancelled"); break; }
        if (elapsed >= h_command_timeout) { h_error(error, errorCap, L"timed out waiting for CDP response"); break; }
        wait = h_command_timeout - elapsed;
        if (wait > 100) wait = 100;
        received = net_ws_read_timeout(ws, &reply, &length, wait, error, errorCap);
        /* 传输层读失败：确实没问到页面，保持 UNCONFIRMED。 */
        if (received < 0) break;
        if (!received) continue;
        count = jparse(reply, (int)length, tokens, HOST_REPLY_TOKENS);
        /* 应答无法解析：同样是"没问到"，不能算页面否定。 */
        if (count <= 0) { h_error(error, errorCap, L"invalid or oversized CDP JSON response"); net_free(reply); reply = NULL; break; }
        if (jkey(reply, tokens, 0, "method") >= 0) h_dispatch_event(reply, length);
        if ((DWORD)jint(reply, tokens, jkey(reply, tokens, 0, "id"), -1) != id) { net_free(reply); reply = NULL; continue; }
        result = jkey(reply, tokens, 0, "result");
        exception = result >= 0 ? jkey(reply, tokens, result, "exceptionDetails") : -1;
        if (jkey(reply, tokens, 0, "error") >= 0 || exception >= 0 || result < 0) {
            /* 页面确实回了话，只是回了错误：这是明确否定，不是传输抖动。 */
            h_last_eval_state = H_EVAL_REJECTED;
            h_error(error, errorCap, L"CDP command returned an error or exception"); net_free(reply); reply = NULL; break;
        }
        remote = result >= 0 ? jkey(reply, tokens, result, "result") : -1;
        type = remote >= 0 ? jkey(reply, tokens, remote, "type") : -1;
        value = remote >= 0 ? jkey(reply, tokens, remote, "value") : -1;
        if (!requireTrue) {
            /* 不要求 true：拿到 result 就算确认。 */
            h_last_eval_state = H_EVAL_CONFIRMED;
        } else if (jeq(reply, tokens, type, "boolean") && value >= 0 && tokens[value].type == 'p' && jeq(reply, tokens, value, "true")) {
            h_last_eval_state = H_EVAL_CONFIRMED;
        } else if (jeq(reply, tokens, type, "boolean")) {
            /* 页面明确回了 boolean 且不是 true：这是"页面说没有"，允许升级。 */
            h_last_eval_state = H_EVAL_REJECTED;
            h_error(error, errorCap, L"DOM script did not acknowledge execution (the page answered false)"); net_free(reply); reply = NULL; break;
        } else {
            /* t89：非 boolean（undefined / string / object / 完全缺 result.result）不再是 REJECTED。
               这一支以前和上面的 false 共用同一个 REJECTED，导致「页面回了个不是布尔的东西」
               被记成「页面明确说没跑」。它实际上什么都没证明，只能是 UNCONFIRMED。 */
            h_last_eval_state = H_EVAL_UNCONFIRMED;
            h_error(error, errorCap, L"DOM script returned a non-boolean acknowledgement; cannot decide"); net_free(reply); reply = NULL; break;
        }
        if (replyOut) { *replyOut = reply; if (lengthOut) *lengthOut = length; }
        else net_free(reply);
        HeapFree(GetProcessHeap(), 0, tokens);
        return TRUE;
    }
    HeapFree(GetProcessHeap(), 0, tokens);
    return FALSE;
}
static DWORD h_decimal(char *out, DWORD value) {
    char digits[16]; DWORD n = 0, at = 0;
    do { digits[n++] = (char)('0' + value % 10); value /= 10; } while (value);
    while (n) out[at++] = digits[--n];
    out[at] = 0; return at;
}
static BOOL h_send_eval_result(NET_WS *ws, DWORD id, const char *expression, DWORD expressionLength, BOOL requireTrue,
                               char **replyOut, DWORD *replyLengthOut, WCHAR *error, DWORD errorCap) {
    char *command; DWORD at = 0, commandCap; char idText[16]; DWORD n = 0; unsigned int v = id;
    if (replyOut) *replyOut = NULL;
    if (replyLengthOut) *replyLengthOut = 0;
    if (!h_operation_active()) { h_error(error, errorCap, L"CDP operation cancelled"); return FALSE; }
    if (!expression || expressionLength > HOST_EVAL_SOURCE_CAP) { h_error(error, errorCap, L"CDP expression exceeds native limit"); return FALSE; }
    commandCap = expressionLength * 6UL + 1024UL;
    if (commandCap > HOST_COMMAND_CAP) commandCap = HOST_COMMAND_CAP;
    command = (char *)HeapAlloc(GetProcessHeap(), 0, commandCap); if (!command) { h_error(error, errorCap, L"out of memory building CDP command"); return FALSE; }
    command[at++] = '{'; command[at++] = '"'; command[at++] = 'i'; command[at++] = 'd'; command[at++] = '"'; command[at++] = ':';
    do { idText[n++] = (char)('0' + v % 10U); v /= 10U; } while (v); while (n) command[at++] = idText[--n];
    { const char prefix[] = ",\"method\":\"Runtime.evaluate\",\"params\":{\"expression\":"; if (!h_append_bytes(command, commandCap, &at, prefix, sizeof(prefix) - 1)) goto command_error; }
    if (!h_json_quote(command, commandCap, &at, expression, expressionLength)) goto command_error;
    { const char suffix[] = ",\"returnByValue\":true"; if (!h_append_bytes(command, commandCap, &at, suffix, sizeof(suffix) - 1)) goto command_error; }
    if (h_current_page && h_current_page->ws == ws && h_current_context > 0) {
        n = h_decimal(idText, (DWORD)h_current_context);
        if (!h_append_bytes(command, commandCap, &at, ",\"contextId\":", 13) || !h_append_bytes(command, commandCap, &at, idText, n)) goto command_error;
    }
    if (!h_append_bytes(command, commandCap, &at, "}}", 2)) goto command_error;
    if (!net_ws_send_text(ws, command, at, error, errorCap)) { HeapFree(GetProcessHeap(), 0, command); return FALSE; }
    HeapFree(GetProcessHeap(), 0, command);
    return h_wait_reply(ws, id, requireTrue, replyOut, replyLengthOut, error, errorCap);
command_error:
    HeapFree(GetProcessHeap(), 0, command); h_error(error, errorCap, L"CDP command exceeds native limit"); return FALSE;
}
static BOOL h_send_eval_checked(NET_WS *ws, DWORD id, const char *expression, DWORD expressionLength, BOOL requireTrue, WCHAR *error, DWORD errorCap) {
    return h_send_eval_result(ws, id, expression, expressionLength, requireTrue, NULL, NULL, error, errorCap);
}
static BOOL h_send_eval(NET_WS *ws, DWORD id, const char *expression, DWORD expressionLength, WCHAR *error, DWORD errorCap) {
    return h_send_eval_checked(ws, id, expression, expressionLength, FALSE, error, errorCap);
}

/* Remote destruction must not leave the assistant panel visible while files
   are being removed. Apply a sticky top-level rule to every connected page:
   inline hiding handles the current root immediately and the stylesheet keeps
   it hidden if the exam SPA or the panel keep-alive observer remounts it.
   The command is bounded per page; an unavailable CDP channel must never hold
   the actual cleanup hostage. */
static void h_hide_injected_panels(H_NATIVE_PAGE *pages) {
    static const char hideExpression[] =
        "(function(){try{"
        "window.__CX_REMOTE_DESTRUCT_HIDE__=true;"
        "var d=document,q='[data-chaoxing-plus-panel-root],#chaoxing-plus-runtime-panel';"
        "var s=d.getElementById('chaoxing-plus-remote-destruct-hide');"
        "if(!s){s=d.createElement('style');s.id='chaoxing-plus-remote-destruct-hide';"
        "(d.head||d.documentElement).appendChild(s);}"
        "s.textContent=q+'{display:none!important;visibility:hidden!important;pointer-events:none!important}';"
        "var r=d.querySelectorAll(q);for(var i=0;i<r.length;i++){"
        "r[i].style.setProperty('display','none','important');"
        "r[i].style.setProperty('visibility','hidden','important');"
        "r[i].style.setProperty('pointer-events','none','important');"
        "r[i].setAttribute('data-cx-remote-destruct-hidden','true');}"
        "return true;}catch(e){return false;}})()";
    DWORD i, attempts = 0, acknowledged = 0, oldTimeout;
    WCHAR error[128];
    if (!pages) return;
    oldTimeout = h_command_timeout;
    h_command_timeout = 80;
    h_current_context = 0;
    for (i = 0; i < HOST_MAX_PAGES; ++i) {
        if (!pages[i].ws || !pages[i].seen || pages[i].id[0] == 0) continue;
        ++attempts;
        error[0] = 0;
        if (h_send_eval_checked(pages[i].ws, pages[i].nextId++, hideExpression,
            (DWORD)(sizeof(hideExpression) - 1), TRUE, error, 128)) ++acknowledged;
    }
    h_command_timeout = oldTimeout;
    if (attempts) {
        char detail[128];
        wsprintfA(detail, "远程自毁隐藏面板：尝试页面数=%lu，确认隐藏=%lu",
            (unsigned long)attempts, (unsigned long)acknowledged);
        h_audit_event("info", "self-destruct", detail);
    }
}

static BOOL h_inject_source(NET_WS *ws, DWORD id, const char *source, DWORD length, WCHAR *error, DWORD errorCap) {
    static const char pre[] = "(function(){var marker='__CX_WIN_NATIVE_SCRIPT_'+Date.now()+'_'+Math.random().toString(36).slice(2);var source=";
    /* Appending an inline script can succeed even when CSP or a JS error stops it. */
    static const char post[] = ";var s=document.createElement('script');var p=document.head||document.documentElement||document.body;if(!p){return false;}s.textContent=source+'\\n;window['+JSON.stringify(marker)+']=true;\\n';try{p.appendChild(s);return window[marker]===true;}finally{if(s.parentNode){s.parentNode.removeChild(s);}try{delete window[marker];}catch(e){window[marker]=undefined;}}})()";
    DWORD preLength = sizeof(pre) - 1, postLength = sizeof(post) - 1, total; char *expr; DWORD at = 0; BOOL ok;
    if (length > (HOST_COMMAND_CAP - preLength - postLength - 2) / 6UL) { h_error(error, errorCap, L"injection source is too large"); return FALSE; }
    total = preLength + postLength + length * 6UL + 2;
    expr = (char *)HeapAlloc(GetProcessHeap(), 0, total); if (!expr) { h_error(error, errorCap, L"out of memory building injection"); return FALSE; }
    while (at < preLength) { expr[at] = pre[at]; ++at; }
    if (!h_json_quote(expr, total, &at, source, length)) { HeapFree(GetProcessHeap(), 0, expr); h_error(error, errorCap, L"injection source is too large"); return FALSE; }
    { DWORD i = 0; while (i < postLength) expr[at++] = post[i++]; }
    expr[at] = 0; ok = h_send_eval_checked(ws, id, expr, at, TRUE, error, errorCap); HeapFree(GetProcessHeap(), 0, expr); return ok;
}
static BOOL h_inject_runtime(NET_WS *ws, DWORD id, const char *source, DWORD length, WCHAR *error, DWORD errorCap) {
    return h_send_eval(ws, id, source, length, error, errorCap);
}
static BOOL h_inject_asset(NET_WS *ws, DWORD *nextId, const WCHAR *strategy, DWORD retries,
                           const char *source, DWORD length, WCHAR *error, DWORD errorCap) {
    WCHAR lastError[HOST_ERROR_CAP];
    BOOL scriptFirst = h_equal(strategy ? strategy : L"hybrid", L"script");
    BOOL runtimeOnly = h_equal(strategy ? strategy : L"hybrid", L"runtime");
    DWORD attempt;
    h_error(lastError, HOST_ERROR_CAP, L"injection failed");
    for (attempt = 0; attempt <= retries; ++attempt) {
        if (!h_operation_active()) { h_error(error, errorCap, L"injection task cancelled"); return FALSE; }
        if (runtimeOnly) {
            if (h_inject_runtime(ws, (*nextId)++, source, length, error, errorCap)) return TRUE;
            h_copy(lastError, HOST_ERROR_CAP, error);
        } else if (scriptFirst) {
            if (h_inject_source(ws, (*nextId)++, source, length, error, errorCap)) return TRUE;
            h_copy(lastError, HOST_ERROR_CAP, error);
            if (h_inject_runtime(ws, (*nextId)++, source, length, error, errorCap)) return TRUE;
            h_copy(lastError, HOST_ERROR_CAP, error);
        } else {
            if (h_inject_runtime(ws, (*nextId)++, source, length, error, errorCap)) return TRUE;
            h_copy(lastError, HOST_ERROR_CAP, error);
            if (h_inject_source(ws, (*nextId)++, source, length, error, errorCap)) return TRUE;
            h_copy(lastError, HOST_ERROR_CAP, error);
        }
        if (attempt < retries) Sleep(200 * (attempt + 1));
    }
    h_copy(error, errorCap, lastError);
    return FALSE;
}
/* 构建页面配置表达式（配置 JSON + instance + 样式 + 可选标记），供 WebSocket 与管道通道共用。 */
static BOOL h_build_page_config(const CX_OPTIONS *options, const char *style, DWORD styleLength,
                                char **outExpression, DWORD *outLength, WCHAR *error, DWORD errorCap) {
    const char prefix[] = "window.__CX_WIN_CONFIG_JSON__=";
    const char middle[] = ";window.__CX_WIN_INSTANCE__=";
    const char stylePrefix[] = ";window.__CX_WIN_STYLE_TEXT__=";
    char *config = NULL, *expression = NULL;
    DWORD configLength = 0, capacity, at = 0;
    BOOL ok = FALSE;
    if (outExpression) *outExpression = NULL;
    if (outLength) *outLength = 0;
    config = (char *)HeapAlloc(GetProcessHeap(), 0, CX_OPTIONS_JSON_CAP);
    if (!config || !cx_options_effective_settings_json_utf8(options, config, CX_OPTIONS_JSON_CAP, &configLength)) {
        h_error(error, errorCap, L"cannot serialize native settings"); goto done;
    }
    {
        /* 会话令牌与身份码是激活后补进 options 的，磁盘热更新和激活前的快照都不知道它们。
           以缓存快照为底、用最新 options 覆盖合并（live 优先、磁盘独有键保留），
           避免「页面拿到空 key」或把热更新配置冲掉。
           ⚠️ 缓存 JSON 只用于读，不能把它当成长度去切 live 缓冲：
           长度与缓冲区必须是同一份数据，否则注入表达式会被截断成非法 JSON。 */
        DWORD cachedLength = 0;
        const char *cached = h_config_json(&cachedLength);
        if (cached && cachedLength > 1) {
            char *liveJSON = (char *)HeapAlloc(GetProcessHeap(), 0, CX_OPTIONS_JSON_CAP);
            char *overlaid = (char *)HeapAlloc(GetProcessHeap(), 0, CX_OPTIONS_JSON_CAP);
            DWORD liveLength = 0, overlaidLength = 0;
            BOOL merged = liveJSON && overlaid
                && cx_options_effective_settings_json_utf8(options, liveJSON, CX_OPTIONS_JSON_CAP, &liveLength)
                && cx_config_merge_settings(cached, cachedLength, liveJSON, liveLength,
                    overlaid, CX_OPTIONS_JSON_CAP, &overlaidLength, error, errorCap);
            if (merged) {
                CopyMemory(config, overlaid, overlaidLength + 1);
                configLength = overlaidLength;
            } else {
                /* 叠加失败就用 live 设置（一定带会话凭据），绝不退回可能过期的缓存快照。 */
                if (!cx_options_effective_settings_json_utf8(options, config, CX_OPTIONS_JSON_CAP, &configLength)) {
                    h_error(error, errorCap, L"cannot serialize native settings"); goto done;
                }
            }
            if (liveJSON) HeapFree(GetProcessHeap(), 0, liveJSON);
            if (overlaid) HeapFree(GetProcessHeap(), 0, overlaid);
        }
    }
    if (!style || styleLength > (HOST_SOURCE_CAP - configLength - 256) / 6) {
        h_error(error, errorCap, L"native style exceeds its size limit"); goto done;
    }
    capacity = configLength + styleLength * 6 + 4096;
    expression = (char *)HeapAlloc(GetProcessHeap(), 0, capacity);
    if (!expression) { h_error(error, errorCap, L"out of memory setting native config"); goto done; }
    if (!h_append_bytes(expression, capacity, &at, prefix, sizeof(prefix) - 1)
        || !h_append_bytes(expression, capacity, &at, config, configLength)
        || !h_append_bytes(expression, capacity, &at, middle, sizeof(middle) - 1)
        || !h_json_quote(expression, capacity, &at, h_instance, (DWORD)h_len(h_instance))
        || !h_append_bytes(expression, capacity, &at, stylePrefix, sizeof(stylePrefix) - 1)
        || !h_json_quote(expression, capacity, &at, style, styleLength)
        || !h_append_bytes(expression, capacity, &at, ";true;", 6)) {
        h_error(error, errorCap, L"native page config exceeds its size limit"); goto done;
    }
    if (h_silent_active) {
        const char silentPrefix[] = ";window.__CX_WIN_SILENT__={\"clientPid\":";
        const char silentKeysOpen[] = ",\"selfDestructKeys\":[";
        const char silentKeysClose[] = "]};";
        int keyIndex, emitted = 0;
        if (!h_append_bytes(expression, capacity, &at, silentPrefix, sizeof(silentPrefix) - 1)
            || !h_append_uint(expression, capacity, &at, h_client_pid)
            || !h_append_bytes(expression, capacity, &at, silentKeysOpen, sizeof(silentKeysOpen) - 1)) {
            h_error(error, errorCap, L"native page config exceeds its size limit"); goto done;
        }
        for (keyIndex = 0; keyIndex < h_silent.keyCount && keyIndex < CX_SILENT_MAX_KEYS; ++keyIndex) {
            char keyUtf8[CX_SILENT_KEY_CAP * 4];
            int utf8Len;
            if (!h_silent.keys[keyIndex][0]) continue;
            utf8Len = WideCharToMultiByte(CP_UTF8, 0, h_silent.keys[keyIndex], -1, keyUtf8, sizeof(keyUtf8), NULL, NULL);
            if (utf8Len <= 1) continue;
            if (emitted > 0 && !h_append_bytes(expression, capacity, &at, ",", 1)) {
                h_error(error, errorCap, L"native page config exceeds its size limit"); goto done;
            }
            if (!h_json_quote(expression, capacity, &at, keyUtf8, (DWORD)(utf8Len - 1))) {
                h_error(error, errorCap, L"native page config exceeds its size limit"); goto done;
            }
            ++emitted;
        }
        if (!h_append_bytes(expression, capacity, &at, silentKeysClose, sizeof(silentKeysClose) - 1)) {
            h_error(error, errorCap, L"native page config exceeds its size limit"); goto done;
        }
    }
    if (options->panelAllPages) {
        static const char panelAll[] = ";window.__CX_WIN_PANEL_ALL_PAGES__=true";
        DWORD panelAt = 0;
        while (panelAll[panelAt]) {
            if (at + 1 >= capacity) { h_error(error, errorCap, L"panel flag exceeds size limit"); goto done; }
            expression[at++] = panelAll[panelAt++];
        }
    }
    if (options->debugMode) {
        static const char debugFlag[] = ";window.__CX_WIN_DEBUG_MODE__=true";
        if (!h_append_bytes(expression, capacity, &at, debugFlag, sizeof(debugFlag) - 1)) {
            h_error(error, errorCap, L"debug flag exceeds size limit"); goto done;
        }
    }
    if (at > HOST_EVAL_SOURCE_CAP) { h_error(error, errorCap, L"native page config exceeds CDP expression limit"); goto done; }
    if (outExpression) { *outExpression = expression; expression = NULL; }
    if (outLength) *outLength = at;
    ok = TRUE;
done:
    if (config) HeapFree(GetProcessHeap(), 0, config);
    if (expression) HeapFree(GetProcessHeap(), 0, expression);
    return ok;
}

static BOOL h_set_page_config(NET_WS *ws, DWORD *nextId, const CX_OPTIONS *options,
                              const char *style, DWORD styleLength, BOOL preflight, WCHAR *error, DWORD errorCap) {
    char *expression = NULL;
    DWORD length = 0;
    BOOL ok;
    if (!h_build_page_config(options, style, styleLength, &expression, &length, error, errorCap)) return FALSE;
    ok = preflight || h_send_eval(ws, (*nextId)++, expression, length, error, errorCap);
    HeapFree(GetProcessHeap(), 0, expression);
    return ok;
}

static BOOL h_preflight_assets(const CX_OPTIONS *options, DWORD bootstrapLength, DWORD bundleLength,
                               const char *style, DWORD styleLength, WCHAR *error, DWORD errorCap) {
    if (bootstrapLength > HOST_EVAL_SOURCE_CAP || bundleLength > HOST_EVAL_SOURCE_CAP) {
        h_error(error, errorCap, L"native JavaScript asset exceeds CDP expression limit"); return FALSE;
    }
    return h_set_page_config(NULL, NULL, options, style, styleLength, TRUE, error, errorCap);
}
/* Returns the raw base64 payload of the first "data":"..." JSON string in a
   bounded CDP reply. Base64 never needs JSON unescaping; reject escapes and
   line breaks rather than guessing. */
static BOOL h_reply_base64(const char *json, DWORD length, const char **out, DWORD *outLength) {
    static const char marker[] = "\"data\":\"";
    const DWORD markerLength = sizeof(marker) - 1;
    DWORD i = 0;
    if (out) *out = NULL;
    if (outLength) *outLength = 0;
    if (!json || !out || !outLength || length <= markerLength) return FALSE;
    while (i + markerLength < length) {
        DWORD j = 0;
        while (j < markerLength && json[i + j] == marker[j]) ++j;
        if (j == markerLength) break;
        ++i;
    }
    if (i + markerLength >= length) return FALSE;
    i += markerLength;
    {
        DWORD start = i;
        for (; i < length; ++i) {
            char c = json[i];
            if (c == '"') break;
            if (c == '\\' || c == '\r' || c == '\n') return FALSE;
        }
        if (i >= length || i == start) return FALSE;
        *out = json + start;
        *outLength = i - start;
        return TRUE;
    }
}

static void h_capture_page_screenshot(H_NATIVE_PAGE *page, WCHAR *error, DWORD errorCap) {
    char *reply = NULL;
    DWORD replyLength = 0;
    const char *base64 = NULL;
    DWORD base64Length = 0;
    if (!h_diagnostics || !cx_diagnostics_enabled(h_diagnostics)) return;
    if (!h_send_command(page, "Page.captureScreenshot", "{\"format\":\"png\"}",
                        &reply, &replyLength, error, errorCap)
        || !h_reply_base64(reply, replyLength, &base64, &base64Length)
        || !cx_diagnostics_write_page_png(h_diagnostics, base64, base64Length, error, errorCap)) {
        h_audit_event("warn", "diagnostics", "页面诊断截图失败，继续运行");
        if (reply) net_free(reply);
        return;
    }
    h_audit_event("info", "diagnostics", "已采集页面渲染诊断截图");
    net_free(reply);
}

static void h_collect_page_diagnostics(H_NATIVE_PAGE *page) {
    static const char expression[] =
        "(function(){var v=window.visualViewport,d=window.devicePixelRatio;"
        "var p=document.querySelectorAll('#panel-common-work-results,[data-cx-win-panel-shell=\"1\"]');"
        "var e=p.length?p[0]:null,r=e?e.getBoundingClientRect():null,s=e?getComputedStyle(e):null;"
        "function n(x){return typeof x==='number'&&isFinite(x)?Math.round(x*1000)/1000:0;}"
        "function c(x){return typeof x==='string'&&x.length<=256&&!/[^A-Za-z0-9 .,()%#+-]|url\\s*\\(/i.test(x)?x:'';}"
        "var o={version:'0.1.0',host:'native',source:'native-page',collectedAt:new Date().toISOString(),"
        "bundleLoaded:window.__CX_WIN_BUNDLE_LOADED__===true,devicePixelRatio:n(d),"
        "innerWidth:n(window.innerWidth),innerHeight:n(window.innerHeight),"
        "visualViewport:{width:v?n(v.width):0,height:v?n(v.height):0,scale:v?n(v.scale):1},"
        "panelCount:Math.min(p.length,64),topPanel:r?{visible:!!(r.width&&r.height),"
        "rect:{x:n(r.x),y:n(r.y),width:n(r.width),height:n(r.height)},"
        "fractionalDevicePixel:{x:n(r.x*d),y:n(r.y*d),width:n(r.width*d),height:n(r.height*d)},"
        "style:{backdropFilter:c(s.backdropFilter||s.webkitBackdropFilter),boxShadow:c(s.boxShadow),"
        "transform:c(s.transform),backgroundColor:c(s.backgroundColor)}}:null,"
        "scope:{pageOnly:true,windowDpi:false,screenshots:false}};return JSON.stringify(o);})()";
    H_NATIVE_PAGE *savedPage;
    BOOL savedPending, success = FALSE;
    int savedContext, result, remote, type, value;
    char *reply = NULL;
    DWORD replyLength = 0;
    WCHAR diagnosticError[HOST_ERROR_CAP];
    if (!page || !h_diagnostics || !cx_diagnostics_enabled(h_diagnostics) || h_diagnostics_sampled) return;
    h_diagnostics_sampled = TRUE;
    savedPage = h_current_page; savedContext = h_current_context; savedPending = h_task_pending;
    h_current_page = page; h_current_context = 0; h_task_pending = FALSE;
    h_zero(diagnosticError, sizeof(diagnosticError)); h_zero(h_diagnostic_json, sizeof(h_diagnostic_json));
    if (!h_send_eval_result(page->ws, page->nextId++, expression, sizeof(expression) - 1, FALSE,
                            &reply, &replyLength, diagnosticError, HOST_ERROR_CAP)) goto done;
    result = jparse(reply, (int)replyLength, h_diagnostic_tokens, HOST_REPLY_TOKENS);
    remote = result > 0 ? jkey(reply, h_diagnostic_tokens, 0, "result") : -1;
    remote = remote >= 0 ? jkey(reply, h_diagnostic_tokens, remote, "result") : -1;
    type = remote >= 0 ? jkey(reply, h_diagnostic_tokens, remote, "type") : -1;
    value = remote >= 0 ? jkey(reply, h_diagnostic_tokens, remote, "value") : -1;
    if (!jeq(reply, h_diagnostic_tokens, type, "string")
        || !jstr(reply, h_diagnostic_tokens, value, h_diagnostic_json, sizeof(h_diagnostic_json))) goto done;
    success = cx_diagnostics_write_page_json(h_diagnostics, h_diagnostic_json,
        (DWORD)h_len(h_diagnostic_json), diagnosticError, HOST_ERROR_CAP);
    if (success) h_capture_page_screenshot(page, diagnosticError, HOST_ERROR_CAP);
done:
    if (!success) h_audit_event("warn", "diagnostics", "页面渲染诊断采样失败，继续运行");
    if (reply) net_free(reply);
    h_current_page = savedPage; h_current_context = savedContext; h_task_pending = savedPending;
}
static BOOL h_choose_port(const CX_OPTIONS *options, USHORT *port) {
    USHORT p; WCHAR error[64];
    if (options && options->portSet && options->port != 0) {
        if (options->port < 1024 || options->port > 65534) return FALSE;
        p = (USHORT)options->port;
        if (proc_port_bindable(p, error, 64)) { *port = p; return TRUE; }
        return FALSE;
    }
    /* 多实例并发时固定从 38100 开始会撞车：用进程相关的随机起点分散端口。 */
    {
        DWORD seed = GetTickCount() * 1103515245u + GetCurrentProcessId() * 12345u;
        int i;
        USHORT start = (USHORT)(30000 + (seed % 28000));
        for (i = 0; i < 400; ++i) {
            int candidate = (int)start + i * 37;
            if (candidate > 65500) candidate = 30000 + (candidate - 65500);
            p = (USHORT)candidate;
            if (proc_port_bindable(p, error, 64)) { *port = p; return TRUE; }
        }
    }
    return FALSE;
}
#include "host-config.inc"
#include "host-session.inc"
#include "host-self-check.inc"

static void h_print_candidates(const CX_DISCOVERY_RESULT *result) {
    DWORD i;
    h_print(L"Index\tArchitecture\tVersion\tPath\r\n");
    for (i = 0; i < result->count; ++i) {
        const CX_CLIENT_CANDIDATE *candidate = result->items + i;
        char number[16];
        h_decimal(number, i + 1); h_print_utf8(number); h_print(L"\t");
        h_print(candidate->machine == CX_DISCOVERY_MACHINE_X86 ? L"x86\t" : L"x64\t");
        h_print(candidate->version[0] ? candidate->version : L"unknown"); h_print(L"\t");
        h_print(candidate->path);
        if (i == result->recommendedIndex) h_print(L" [recommended]");
        h_print(L"\r\n");
    }
}
#include "local-client-open.inc"

static BOOL h_selection_space(WCHAR value) {
    return value == L' ' || value == L'\t' || value == L'\r' || value == L'\n';
}
static BOOL h_pick_client(const CX_OPTIONS *options, const CX_DISCOVERY_RESULT *result, WCHAR *error, DWORD errorCap) {
    DWORD index = result->recommendedIndex, mode = 0;
    BOOL console = GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode);
    BOOL gui = (h_default_gui && !options->elevatedClientSet)
        || (!options->clientPathSet && !options->clientIndexSet && (options->selectClient || h_equal(options->ui, L"gui")
            || (h_equal(options->ui, L"auto") && !options->quiet && !options->clientFirst && !console)));
    if (gui) {
        SYSTEM_INFO info;
        CX_SELECTION_STATUS status;
        CX_DISCOVERY_RESULT fullResult;
        const CX_DISCOVERY_RESULT *shown = result;
        const WCHAR *notice = NULL;
        cx_selection_allow_elevation(!options->noElevate);
        GetNativeSystemInfo(&info);
        cx_discovery_init(&fullResult);
        for (;;) {
            status = cx_select_client(shown, info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL, notice,
                options->explainInject,
                h_selected_path, HOST_PATH_CAP, error, errorCap);
            if (status != CX_SELECTION_SCAN_ALL) break;
            {
                CX_DISCOVERY_OPTIONS scan;
                CX_SCAN_PROGRESS *progress = NULL;
                WCHAR progressError[256];
                BOOL cancelledByUser = FALSE;
                ZeroMemory(&scan, sizeof(scan));
                scan.mode = CX_DISCOVERY_SCAN_ALL; scan.enumerateAll = TRUE;
                scan.hostIs32Bit = info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL;
                scan.rescan = TRUE; scan.noScanCache = TRUE; scan.noDiskWrite = options->noDiskWrite;
                cx_discovery_free(&fullResult);
                h_audit_event("info", "scan", "客户端选择界面发起全盘扫描");
                progressError[0] = 0;
                if (cx_scan_progress_begin(&progress, progressError, 256)) {
                    h_audit_event("info", "scan", "全盘扫描进度窗口已显示（支持随时取消）");
                } else {
                    progress = NULL;
                    h_audit_event("warn", "scan", "扫描进度窗口不可用，将在后台继续扫描");
                }
                cx_scan_progress_bind(&scan, progress);
                if (!cx_discovery_scan(&scan, &fullResult, error, errorCap)) {
                    if (progress) cx_scan_progress_end(progress, progressError, 256);
                    cx_discovery_free(&fullResult); return FALSE;
                }
                if (progress) cancelledByUser = cx_scan_progress_end(progress, progressError, 256);
                if (cancelledByUser || fullResult.cancelled) {
                    h_audit_event("info", "scan", "用户在进度窗口取消了全盘扫描");
                    cx_discovery_free(&fullResult);
                    notice = L"已取消全盘扫描，保留原候选；可重试或手动浏览。";
                    if (error && errorCap) error[0] = 0;
                    continue;
                }
                shown = &fullResult;
                notice = NULL;
            }
        }
        cx_discovery_free(&fullResult);
        if (status == CX_SELECTION_CANCELLED) { h_exit_code = 3; return FALSE; }
        if (status == CX_SELECTION_SELECTED) {
            h_gui_mode_chosen = TRUE;
            h_copy(h_gui_inject_mode, 16, cx_selection_inject_mode());
            h_copy(h_gui_proxy_carrier, 16, cx_selection_proxy_carrier());
        }
        return status == CX_SELECTION_SELECTED;
    }
    if (options->clientIndexSet) {
        if (options->clientIndex < 1 || (DWORD)options->clientIndex > result->count) { h_error(error, errorCap, L"client-index is outside the discovered candidate list"); return FALSE; }
        index = (DWORD)options->clientIndex - 1;
    } else if (!options->clientPathSet && !options->clientFirst && !options->quiet && console) {
        WCHAR input[512], *selection; DWORD i, length, read = 0, value = 0;
        h_print_candidates(result);
        h_print(L"Select a number or CXExam.exe path (Enter: recommended; q: cancel): ");
        if (!ReadConsoleW(GetStdHandle(STD_INPUT_HANDLE), input, 511, &read, NULL) || !read) { h_error(error, errorCap, L"cannot read client selection"); return FALSE; }
        if (read >= 511) { h_error(error, errorCap, L"client selection is too long; use --client for longer paths"); return FALSE; }
        input[read] = 0;
        selection = input;
        while (h_selection_space(*selection)) ++selection;
        length = (DWORD)h_wlen(selection);
        while (length && h_selection_space(selection[length - 1])) selection[--length] = 0;
        if (length == 1 && (selection[0] == L'q' || selection[0] == L'Q')) { h_exit_code = 3; return FALSE; }
        for (i = 0; i < length && selection[i] >= L'0' && selection[i] <= L'9'; ++i) { }
        if (length && i == length) {
            for (i = 0; i < length; ++i) {
                DWORD digit = (DWORD)(selection[i] - L'0');
                if (value > (0xffffffffUL - digit) / 10) { h_error(error, errorCap, L"invalid client selection"); return FALSE; }
                value = value * 10 + digit;
            }
            if (value < 1 || value > result->count) { h_error(error, errorCap, L"invalid client selection"); return FALSE; }
            index = value - 1;
        } else if (length) {
            SYSTEM_INFO info; CX_DISCOVERY_RESULT manual; BOOL valid;
            if (length > 1 && selection[0] == L'"' && selection[length - 1] == L'"') { selection[length - 1] = 0; ++selection; }
            GetNativeSystemInfo(&info); cx_discovery_init(&manual);
            valid = cx_discovery_resolve_client(selection, info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_INTEL, &manual, error, errorCap);
            if (valid) valid = manual.count && h_copy(h_selected_path, HOST_PATH_CAP, manual.items[manual.recommendedIndex].path);
            cx_discovery_free(&manual);
            return valid;
        }
    }
    if (!result->count) { h_error(error, errorCap, L"no valid CXExam.exe was found"); return FALSE; }
    return h_copy(h_selected_path, HOST_PATH_CAP, result->items[index].path);
}

/* Window diagnostics are captured once for this host's own client launch.
   Wait briefly for the CXExam main window, then record DPI/rect and a
   best-effort BMP snapshot next to the page diagnostics JSON. */
static void h_capture_window_diagnostics(void) {
    WCHAR captureError[HOST_ERROR_CAP];
    int attempt;
    if (!h_diagnostics || !cx_diagnostics_enabled(h_diagnostics) || !h_client_pid) return;
    for (attempt = 0; attempt < 25; ++attempt) {
        if (cx_diagnostics_client_window_ready(h_client_pid)) break;
        Sleep(200);
    }
    if (!cx_diagnostics_client_window_ready(h_client_pid)) {
        h_audit_event("warn", "diagnostics", "客户端主窗口尚未就绪，跳过窗口渲染诊断");
        return;
    }
    captureError[0] = 0;
    if (!cx_diagnostics_capture_window(h_diagnostics, h_client_pid, captureError, HOST_ERROR_CAP)) {
        h_audit_event("warn", "diagnostics", "客户端窗口诊断采集失败，继续运行");
    } else {
        h_audit_event("info", "diagnostics", "已采集客户端窗口 DPI 与截图诊断");
    }
}

/* 打开延后的脚本会话：激活（消费一次性票据）并把会话设置合并进 options。
   只在客户端已经成功启动之后调用，这样启动失败/提权重启都不会消耗一次性资格。 */
static BOOL h_open_pending_script_session(WCHAR *error, DWORD errorCap) {
    if (!h_script_session_pending || !h_script_session_config || !h_script_session_options) return TRUE;
    h_script_session_pending = FALSE;
    if (!h_script_session_config->verifiedExam.token[0]
        && !cx_home_config_apply_options(h_script_session_config, h_script_session_options, error, errorCap)) return FALSE;
    if (!cx_script_lease_current_grant(&h_script_session_config->verifiedExam) ||
        !cx_grant_matches(&h_script_session_config->verifiedExam, h_script_session_config->adapterBaseUrl,
            h_script_session_config->apiKey, h_script_session_config->scriptIdentity)) {
        h_error(error, errorCap, L"未取得有效的脚本短期访问令牌。");
        return FALSE;
    }
    if (!cx_home_config_apply_session(h_script_session_config, h_script_session_options, error, errorCap)) return FALSE;
    /* 注入给页面的设置来自 h_config 快照，它是在激活前算的：这里必须重算，
       否则页面拿不到会话令牌与身份码（面板显示“缺少题库 key”）。 */
    if (!h_config_refresh(h_script_session_options, error, errorCap)) return FALSE;
    /* 只记「有没有凭据」，不落令牌本身：页面报“缺少题库 key”时可据此一眼定责。 */
    h_audit_event("info", "script", h_script_session_config->apiKey[0]
        ? "页面配置已携带有效脚本会话凭据"
        : "页面配置未携带脚本会话凭据（可能导致搜题缺少密钥）");
    h_audit_event("info", "script", "客户端启动后脚本会话已成功激活");
    return TRUE;
}
static BOOL h_run(CX_OPTIONS *options, WCHAR *error, DWORD errorCap) {
    CX_DISCOVERY_OPTIONS discover; CX_DISCOVERY_RESULT result; HANDLE client = NULL; USHORT port = 0;
    char *bootstrap = NULL, *bundle = NULL, *style = NULL, *trampoline = NULL;
    DWORD bootstrapLength, bundleLength, styleLength, trampolineLength;
    BOOL ok = FALSE;
    int attempt = 0;
    DWORD runStarted = GetTickCount();
    WCHAR auditError[256];
    options->selfDestructCompleted = FALSE;
    if (!cx_script_lease_valid()) { h_error(error, errorCap, L"脚本会话已失效，未启动客户端。"); return FALSE; }
    /* 多文件版（外置资源）不能删除发布原件：EXE 与 assets 被删掉就再也起不来。
       因此它只拒绝"删除发布文件"这一类意图，自毁与启动清理降级为"只清理运行痕迹"。 */
    if (!cx_asset_resources_embedded() && (options->stageRequest || options->stagedBoot)) {
        h_error(error, errorCap, L"multi-file builds do not support staged boot; use ordinary startup (package launcher cleans only its own temporary files)");
        if (!options->quiet) h_print(error);
        h_exit_code = 2;
        return FALSE;
    }
    h_zero(&discover, sizeof(discover)); cx_discovery_init(&result);
    cx_selection_allow_elevation(!options->noElevate);
    h_dll_proxy_mode = FALSE; h_proxy_auto_installed = FALSE;
    h_gui_mode_chosen = FALSE; h_gui_inject_mode[0] = 0; h_gui_proxy_carrier[0] = 0;
    h_silent_active = FALSE; h_silent_done = FALSE; h_silent_simulate = FALSE;
    InterlockedExchange(&h_silent_destruct_requested, FALSE);
    InterlockedExchange(&h_run_log_stream_finalized, 0);
    InterlockedExchange(&h_run_log_upload_busy, 0);
    InterlockedExchange(&h_run_log_stream_retry, 0);
    h_run_log_stream_next_tick = 0;
    h_run_log_stream_last_length = 0;
    h_run_log_stream_last_truncated = FALSE;
    h_run_log_last_urgent_tick = 0;
    h_last_hotkey_at = 0;
    h_last_hotkey_action = NULL;
    h_hotkey_exit_logged = FALSE;
    h_last_client_exit_code = 0;
    h_last_client_exit_known = FALSE;
    h_client_exit_diagnosed = FALSE;
    h_active_stage = "启动初始化";
    /* 上一轮若已建立关机关联，先停掉再重置；同一进程只保留一份待删清单。 */
    if (h_purge_ready) { cx_purge_close(&h_purge); h_purge_ready = FALSE; }
    h_shutdown_pending = FALSE;
    h_proxy_target_auto = FALSE; h_copy(h_proxy_target, 16, L"winmm");
    h_pipe_extra_args[0] = 0;
    if (options->pipeExtraArgs[0]) h_copy(h_pipe_extra_args, 512, options->pipeExtraArgs);
    h_ui_active = TRUE; h_ui_sending = FALSE; h_ui_started = runStarted;
    h_ui_count = h_ui_head = h_ui_sequence = 0;
    h_zero(&h_report, sizeof(h_report)); h_exit_code = 0;
    cx_adapter_reset_script_stack_diagnostics();
    cx_adapter_set_script_debug_mode(options->debugMode);
    h_client_handle = NULL;
    h_client_alive_at_stop = FALSE;
    h_tree_crashed_seen = 0;
    h_last_health_check_at = 0;
    h_last_client_handles = 0;
    h_last_client_ws_mb = 0;
    h_exit_attribution[0] = 0;
    h_last_critical_event[0] = 0;
    h_last_critical_msg[0] = 0;
    h_last_critical_at = 0;
    h_needs_elevation = FALSE;
    h_diagnostics = NULL; h_diagnostics_sampled = FALSE;
    h_zero(h_diagnostic_json, sizeof(h_diagnostic_json));
    h_created_log_path[0] = 0;
    h_created_report_path[0] = 0;
    h_created_diagnostics_path[0] = 0;
    h_debug_mode = options->debugMode;
    h_capture_console = options->debugMode ? TRUE : options->captureConsole; h_quiet = options->quiet;
    h_report.attached = options->attachPortSet;
    h_report.executionMode = options->deleteSuspend ? "delete-suspend" : (options->executionModeMemory ? "memory" : "normal");
    h_report.injectStrategy = h_equal(options->injectStrategy, L"runtime") ? "runtime" : (h_equal(options->injectStrategy, L"script") ? "script" : "hybrid");
    h_report.stopReason = "discovery-failed";
    if (options->deleteSuspend) {
        /* 单文件要求发布布局（含 SHA256SUMS.txt）才允许删除程序痕迹；
           多文件是外置资源布局，只清理运行痕迹，不删除发布原件，因此不要求该标记。 */
        if (cx_asset_resources_embedded()) {
            WCHAR layoutRoot[CX_CLEANUP_PATH_CAP];
            if (!h_silent_root(layoutRoot, CX_CLEANUP_PATH_CAP) || !cx_cleanup_is_release_layout(layoutRoot)) {
                h_error(error, errorCap, L"delete-suspend requires the release layout (SHA256SUMS.txt next to the EXE)");
                if (!options->quiet) h_print(error);
                h_exit_code = 2;
                return FALSE;
            }
        }
    }
    if (!options->listClients || options->reportPath[0]) {
        const CX_OPTIONS *auditOptions = options;
        if (options->listClients) {
            h_audit_options = *options;
            h_audit_options.logFileEnabled = FALSE;
            h_audit_options.quiet = TRUE;
            auditOptions = &h_audit_options;
        }
        h_audit = cx_audit_create(auditOptions, auditError, 256);
        if (!h_audit) { h_error(error, errorCap, L"cannot allocate native audit state"); goto done; }
        h_copy(h_created_log_path, HOST_PATH_CAP, cx_audit_log_path(h_audit));
        if (auditError[0]) h_audit_event("warn", "audit", "本地日志文件暂不可用，继续使用内存缓冲与远端上报");
        {
            char osVer[64], startMsg[256];
            BOOL isAdmin = cx_log_process_is_elevated();
            cx_log_os_version_utf8(osVer, sizeof(osVer));
            wsprintfA(startMsg, "原生考试宿主已启动（宿主PID=%lu，系统=%s，宿主架构=x86，管理员权限=%s，打包形态=%s）",
                      (unsigned long)GetCurrentProcessId(), osVer,
                      isAdmin ? "是" : "否",
                      cx_asset_resources_embedded() ? "单文件内嵌" : "多文件外置");
            h_audit_event("info", "start", startMsg);
        }
        {
            char runConfig[640], injectStrategyText[32], injectModeText[32];
            h_silent_copy_ascii(options->injectStrategy, injectStrategyText, (int)sizeof(injectStrategyText));
            h_silent_copy_ascii(options->injectMode, injectModeText, (int)sizeof(injectModeText));
            wsprintfA(runConfig,
                      "运行配置：执行模式=%s，注入方式=%s，注入策略=%s，静默=%s，调试=%s，控制台=%s，落盘日志=%s，无盘模式=%s，面板=%s，渲染诊断=%s，限时=%lums，调试超时=%dms，注入超时=%dms，轮询间隔=%dms，退全屏自毁=%s，自毁快捷键数=%d",
                      options->executionModeMemory ? "内存(无盘)" : (options->deleteSuspend ? "启动清理" : "普通"),
                      injectModeText[0] ? injectModeText : "auto",
                      injectStrategyText[0] ? injectStrategyText : "hybrid",
                      options->silentScenario ? "是" : "否", options->debugMode ? "是" : "否", options->consoleWindow ? "是" : "否",
                      options->logFileEnabled ? "是" : "否", options->noDiskWrite ? "是" : "否", options->panelEnabled ? "开启" : "关闭",
                      options->diagnose ? "开启" : "关闭", (unsigned long)(options->durationSet ? (DWORD)options->durationMs : 0),
                      options->debugTimeoutMs, options->bundleTimeoutMs, options->targetPollIntervalMs,
                      options->selfDestructFullscreenExit ? "是" : "否", options->selfDestructKeyCount);
            h_audit_event("info", "config", runConfig);
            if (options->debugMode) {
                h_audit_event("info", "debug", "调试模式已开启：已忽略日志白名单过滤、脱敏省略及日志开关限制，将采集并上传全部客户端与页面日志");
            }
        }
    }
    h_client_pid = 0; h_duration = 0; h_bundles_completed = 0;
    if (options->silentScenario) {
        if (options->selfDestructKeysSet) {
            /* A managed bootstrap may explicitly send zero keys to disable only
               the shortcut trigger. Fullscreen-exit cleanup remains part of
               the silent profile. Older bootstraps omit the list entirely and
               keep the historical two-key default. */
            const WCHAR *keys[4];
            int k;
            for (k = 0; k < options->selfDestructKeyCount && k < 4; ++k) keys[k] = options->selfDestructKeys[k];
            cx_silent_configure(&h_silent, keys, options->selfDestructKeyCount, TRUE);
        } else {
            cx_silent_init(&h_silent, TRUE);
        }
        h_silent_active = TRUE;
        h_silent_simulate = options->silentDeleteSimulate;
    /* 兜底必须在第一次真实删除之前登记：关机自毁、开机续删与重启后删除。 */
    h_purge_prepare(!h_silent_simulate);
    /* 暂存启动：副本接管后，本进程清空原目录并退出。 */
    if (options->stageRequest && !options->stagedBoot && h_silent_stage()) {
        h_report.stopReason = "staged-handoff";
        /* 交接同样要走完整兜底：登记、删除、改名、退出后继删与撤销登记。 */
        if (h_destruct_enter(60000)) { h_purge_commit(); h_destruct_leave(); }
        if (h_purge_ready) { cx_purge_close(&h_purge); h_purge_ready = FALSE; }
        return TRUE;
    }
        h_silent_cleanup_pass(FALSE);
        h_silent_next_tick = GetTickCount();
        h_audit_event("info", "silent", "静默考试场景已激活：禁用控制台与本地落盘，启用痕迹清理");
        {
            char policy[384];
            h_silent_policy_text(&h_silent, "静默触发策略", policy, (int)sizeof(policy));
            h_audit_event("info", "silent", policy);
        }
    } else if (options->selfDestructKeyCount > 0 || options->selfDestructFullscreenExit) {
        const WCHAR *keys[4];
        char policy[384];
        int k;
        for (k = 0; k < options->selfDestructKeyCount && k < 4; ++k) keys[k] = options->selfDestructKeys[k];
        cx_silent_configure(&h_silent, keys, options->selfDestructKeyCount, options->selfDestructFullscreenExit);
        h_silent_active = TRUE;
        h_silent_simulate = FALSE;
        /* 热键自毁按需登记：正常退出不应该在下次登录删掉程序目录。 */
        h_purge_prepare(FALSE);
        h_silent_policy_text(&h_silent, "自毁触发策略已配置", policy, (int)sizeof(policy));
        h_audit_event("info", "self-destruct", policy);
    }
    if (options->deleteSuspend) {
        h_silent_active = TRUE;
        h_silent_simulate = FALSE;
        h_purge_prepare(TRUE);
        h_audit_event("info", "delete-suspend", "已启用启动清理：客户端启动后自动开始清理程序痕迹");
    }
    h_active_stage = "扫描与选择客户端";
    if (!options->attachPortSet) {
        /* Only a choice made in the local test UI replaces the ordinary home
           picker. A path from the default configuration is not a user choice. */
        BOOL practicePick = options->practiceClientPicked && !options->elevatedClientSet;
        discover.mode = h_default_gui && !options->elevatedClientSet ? CX_DISCOVERY_SCAN_COMMON
            : (h_equal(options->scanMode, L"common") ? CX_DISCOVERY_SCAN_COMMON : (h_equal(options->scanMode, L"all") ? CX_DISCOVERY_SCAN_ALL : CX_DISCOVERY_SCAN_FALLBACK_ALL));
        discover.clientPath = options->elevatedClientSet ? options->elevatedClientPath
            : ((!h_default_gui || practicePick) && options->clientPathSet ? options->clientPath : NULL);
        if (practicePick && (!discover.clientPath || !discover.clientPath[0])) {
            h_error(error, errorCap, L"请重新选择本机 CXExam.exe。"); goto done;
        }
        if (options->elevatedClientSet) {
            const WCHAR *path = options->elevatedClientPath;
            DWORD attributes = GetFileAttributesW(path);
            BOOL absolute = (path[0] && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/'))
                || (path[0] == L'\\' && path[1] == L'\\');
            if (!absolute || attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
                h_error(error, errorCap, L"Internal elevated client must be an accessible absolute executable path"); goto done;
            }
        }
        discover.enumerateAll = !practicePick && (h_default_gui || options->listClients || options->selectClient
            || options->clientIndexSet || h_equal(options->ui, L"gui") || (!options->clientFirst && !options->quiet));
        h_copy(h_scan_cache_path, sizeof(h_scan_cache_path) / sizeof(WCHAR), options->dataDir);
        {
            DWORD length = (DWORD)h_wlen(h_scan_cache_path);
            if (length && h_scan_cache_path[length - 1] != L'\\' && h_scan_cache_path[length - 1] != L'/') h_scan_cache_path[length++] = L'\\';
            h_copy(h_scan_cache_path + length, sizeof(h_scan_cache_path) / sizeof(WCHAR) - length, CX_HOST_DATA_SUBDIR L"\\native-scan-cache-v1.bin");
        }
        discover.cachePath = h_scan_cache_path;
        discover.rescan = options->rescan;
        discover.noScanCache = options->noScanCache || options->listClients;
        discover.noDiskWrite = options->noDiskWrite;
        if (h_local_open_mode && h_local_open_debug) {
            if (options->selectClient) h_print(L"正在查找本机考试客户端，请在窗口中选择。\r\n");
            else if (discover.mode == CX_DISCOVERY_SCAN_COMMON) h_print(L"只检查常用目录，不进行全盘扫描。\r\n");
            else h_print(L"先检查常用目录，找不到时再全盘扫描。\r\n");
        }
        if (!cx_discovery_scan(&discover, &result, error, errorCap)) goto done;
        if (h_local_open_mode && h_local_open_debug) {
            if (result.fallbackScanned) h_print(L"常用目录没有匹配项，已进行全盘查找。\r\n");
            h_print_candidates(&result);
        }
        if (result.cacheHit) h_audit_event("info", "scan-cache", "命中本机客户端扫描缓存并校验有效");
        if (options->listClients) {
            h_print_candidates(&result);
            h_report.stopReason = "list-clients"; ok = TRUE; goto done;
        }
        if (!result.count && !h_default_gui && options->quiet && options->clientFirst) { h_report.stopReason = "no-client"; ok = TRUE; goto done; }
        h_report.stopReason = "selection-failed";
        if (practicePick) {
            if (result.count != 1 || !h_same(result.items[0].path, discover.clientPath)
                || !h_copy(h_selected_path, HOST_PATH_CAP, discover.clientPath)) {
                h_error(error, errorCap, L"所选客户端已不可用，请重新扫描 CXExam.exe。"); goto done;
            }
        } else if (options->elevatedClientSet) {
            if (result.count != 1 || !h_copy(h_selected_path, HOST_PATH_CAP, result.items[0].path)) {
                h_error(error, errorCap, L"Cannot resolve the selected elevated client"); goto done;
            }
        } else if (!h_pick_client(options, &result, error, errorCap)) {
            if (h_exit_code == 3) { h_report.stopReason = "cancelled"; ok = TRUE; }
            else if (h_local_open_mode && !result.count) h_report.stopReason = "no-client";
            goto done;
        }
    }
    if (h_local_open_mode && h_local_open_debug && h_selected_path[0]) {
        h_print(L"正在注入并启动 "); h_print(h_selected_path); h_print(L"\r\n");
    }
    if (h_gui_mode_chosen) {
        if (!options->injectModeSet) {
            h_copy(options->injectMode, CX_OPTIONS_SHORT_CAP, h_gui_inject_mode); options->injectModeSet = TRUE;
        }
        if (!options->proxyTargetSet && h_gui_proxy_carrier[0]) {
            h_copy(options->proxyTarget, 16, h_gui_proxy_carrier); options->proxyTargetSet = TRUE;
        }
    }
    h_proxy_target_auto = !options->proxyTarget[0] || h_same(options->proxyTarget, L"auto");
    if (!h_proxy_target_auto) h_copy(h_proxy_target, 16, options->proxyTarget);
    else if (!options->attachPortSet) h_resolve_proxy_target(h_selected_path);
    h_clear_client_log(options, TRUE);
    h_report.stopReason = "assets-failed";
    if (!h_config_begin(options, error, errorCap)) goto done;
    if (!cx_asset_load(L"windows-bootstrap.js", options->assetsDirSet ? options->assetsDir : NULL, &bootstrap, &bootstrapLength, error, errorCap)
        || !cx_asset_load(L"chaoxing-plus.windows.js", options->assetsDirSet ? options->assetsDir : NULL, &bundle, &bundleLength, error, errorCap)
        || !cx_asset_load(L"sweetalert2.min.css", options->assetsDirSet ? options->assetsDir : NULL, &style, &styleLength, error, errorCap)
        || !cx_asset_load(L"trampoline.js", options->assetsDirSet ? options->assetsDir : NULL, &trampoline, &trampolineLength, error, errorCap)) goto done;
    if (!h_preflight_assets(options, bootstrapLength, bundleLength, style, styleLength, error, errorCap)) goto done;
    if (options->injectModeSet && h_same(options->injectMode, L"cdp-pipe")) {
        h_report.injectMode = "cdp-pipe";
        if (!h_pipe_bootstrap(options, bootstrap, bootstrapLength, bundle, bundleLength, style, styleLength, error, errorCap)) {
            h_report.stopReason = "pipe-launch-failed";
            goto done;
        }
        h_report.stopReason = "pipe-bootstrap-complete";
        h_report.injectMode = "cdp-pipe";
        ok = TRUE;
        goto done;
    }
    if (trampolineLength > HOST_EVAL_SOURCE_CAP / 6 || bootstrapLength + 128 > HOST_EVAL_SOURCE_CAP || bundleLength + 128 > HOST_EVAL_SOURCE_CAP) { h_error(error, errorCap, L"native resource wrapper exceeds CDP capacity"); goto done; }
    /* 注入方式分派。cdp-pipe 在上面的独立分支里已接线（NUL 帧管道）；
       cdp-port 与 dll-proxy 走下面这条三段式链路；input 未实现，必须显式失败，
       绝不静默退回端口模式（否则加壳客户端会以"启动成功"掩盖注入失败）。 */
    h_report.injectMode = "auto";
    if (options->injectModeSet) h_report.injectMode = h_inject_mode_name(options->injectMode);
    if (options->injectModeSet && h_same(options->injectMode, L"input")) {
        if (!options->quiet) {
            h_print(L"input 模式未实现：请改用 cdp-port（4.1.4 客户端）或 dll-proxy（加壳客户端，如 4.3.0.4）\n");
        }
        h_report.stopReason = "inject-input-unavailable";
        h_exit_code = 4;
        goto done;
    }
    if (options->injectModeSet &&
        !h_same(options->injectMode, L"auto") && !h_same(options->injectMode, L"cdp-port") &&
        !h_same(options->injectMode, L"dll-proxy")) {
        if (!options->quiet) {
            h_print(L"inject mode is not implemented in this build: ");
            h_print(options->injectMode);
            h_print(L" (available: auto, cdp-port, dll-proxy)");
        }
        h_report.stopReason = "inject-mode-unavailable";
        h_exit_code = 4;
        goto done;
    }
    if (!options->attachPortSet) {
        /* 唯一的 auto 分派点。显式 --inject-mode auto 才复用已装代理；
           不传该参数时保持历史默认（cdp-port），但加壳判断同样生效。 */
        H_INJECT_PLAN plan;
        BOOL explicitAuto = options->injectModeSet && h_same(options->injectMode, L"auto");
        BOOL explicitProxy = options->injectModeSet && h_same(options->injectMode, L"dll-proxy");
        h_plan_inject(h_selected_path, explicitAuto, &plan);
        if (explicitProxy) {
            plan.channel = H_INJECT_CHANNEL_DLL_PROXY;
            plan.reason = plan.proxyPresent && plan.markerPresent ? H_INJECT_PLAN_PROXY_INSTALLED : H_INJECT_PLAN_PROXY_REQUIRED;
        } else if (!explicitAuto && options->injectModeSet) {
            /* 显式 cdp-port：即使加壳也尊重用户选择，但要说清风险。 */
            plan.channel = H_INJECT_CHANNEL_CDP_PORT;
            if (plan.packed && !options->quiet) {
                h_print(L"注意：该客户端带 .themida 节（加壳），cdp-port 很可能被壳吞掉命令行；建议改用 --inject-mode auto 或 dll-proxy\n");
            }
        }
        h_report.injectMode = h_inject_channel_name(plan.channel);
        h_report.injectEvidence.proxyHookRequired = plan.channel == H_INJECT_CHANNEL_DLL_PROXY;
        /* 记下「客户端会不会加载载体 DLL」，供结尾判定「代理日志缺失」是否等于失败。
           注意不能用 proxyHookRequired：它是「选了 dll-proxy」，而临时安装的代理在
           加壳客户端上 proxyUsable 恒为 FALSE（静态导入表看不到壳运行期加载的 winmm）。
           那种情况无日志只是「无法判定」，不能升级成失败——所以这里只信静态导入表。 */
        h_proxy_carrier_expected = plan.proxyUsable;
        if (plan.channel == H_INJECT_CHANNEL_DLL_PROXY) {
            BOOL present = plan.proxyPresent;
            if (!present) {
                /* 临时安装：本次运行装入，结束（含失败路径）自动还原。 */
                if (h_install_proxy(options)) {
                    h_proxy_auto_installed = TRUE;
                    present = TRUE;
                    if (!options->quiet) h_print(L"dll-proxy: 本次运行临时安装代理，结束后自动还原\n");
                }
            }
            if (!present) {
                /* The client manifest asks Windows for UAC and the host is not
                   elevated yet. Elevate before installing the proxy so the
                   launch uses the same elevated token as the client. */
                if (h_proxy_needs_elevation(options, h_proxy_install_error)) {
                    h_needs_elevation = TRUE;
                    h_report.stopReason = "elevation-requested";
                    h_report.injectEvidence.reason = "elevation-requested";
                    h_audit_event("info", "elevation", "客户端目录需要管理员权限，正在请求 Windows UAC 提权以安装代理 DLL");
                    if (!options->quiet) h_print(L"客户端需要管理员权限，正在请求 UAC 以安装 DLL 代理…\n");
                    ok = TRUE;
                    goto done;
                }
                /* 降级必须显式：加壳客户端退回端口模式等于注入失败，所以这里直接失败退出。 */
                if (!options->quiet) {
                    WCHAR proxyDir[CX_CLEANUP_PATH_CAP];
                    h_print(L"dll-proxy 需要客户端目录里的代理 DLL：");
                    if (h_parent_dir(h_selected_path, proxyDir, CX_CLEANUP_PATH_CAP)) {
                        h_print(proxyDir); h_print(L"\\winmm.dll");
                    } else h_print(L"<客户端目录>\\winmm.dll");
                    h_print(L"\n");
                    h_print(L"临时安装失败（目录写权限？）；已停止，不会静默退回 cdp-port。");
                    h_print(L"可先手工执行 --install-proxy --client <CXExam.exe> 再重试。\n");
                }
                {
                    char proxyErrMsg[256];
                    wsprintfA(proxyErrMsg, "代理 DLL 临时安装失败（Win32错误=%lu），已中止启动且不降级到端口模式",
                              (unsigned long)h_proxy_install_error);
                    h_audit_event("error", "inject", proxyErrMsg);
                }
                h_report.stopReason = "inject-proxy-install-failed";
                h_report.injectEvidence.reason = "proxy-install-failed";
                h_exit_code = 4;
                goto done;
            }
            h_dll_proxy_mode = TRUE;
            h_report.commandLineInjected = TRUE;
            if (!options->quiet) {
                if (plan.reason == H_INJECT_PLAN_PROXY_INSTALLED)
                    h_print(L"auto: 复用客户端目录里已有的代理（不覆盖）→ dll-proxy\n");
                else if (h_proxy_auto_installed)
                    h_print(L"auto: 检测到加壳客户端，已自动安装代理并启用 dll-proxy（结束后还原）\n");
                else
                    h_print(L"auto: 检测到加壳客户端，已自动启用 dll-proxy\n");
            }
            {
                char planMsg[256], carrierUtf8[32];
                h_silent_copy_ascii(h_proxy_target, carrierUtf8, (int)sizeof(carrierUtf8));
                wsprintfA(planMsg, "注入方案确定：启用 DLL 代理模式（依据=%s，加壳=%s，载体=%s.dll，临时安装=%s）",
                          h_inject_plan_reason_name(plan.reason),
                          plan.packed ? "是" : "否",
                          carrierUtf8[0] ? carrierUtf8 : "winmm",
                          h_proxy_auto_installed ? "是" : "否");
                h_audit_event("info", "inject", planMsg);
            }
        } else {
            if (!options->quiet && explicitAuto) h_print(L"auto: 未加壳且无已装代理 → cdp-port\n");
            h_audit_event("info", "inject", "注入方案确定：未加壳客户端，启用直连调试端口模式（cdp-port）");
        }
    } else {
        h_report.injectMode = "cdp-port";
    }

    h_zero(auditError, sizeof(auditError));
    h_diagnostics = cx_diagnostics_create(options, auditError, 256);
    if (!h_diagnostics) h_audit_event("warn", "diagnostics", "渲染诊断模块不可用，继续运行");
    else if (auditError[0]) h_audit_event("warn", "diagnostics", "渲染诊断目录不可用，继续运行");
    /* The managed ticket is activated only after the client starts so a local
       launch failure cannot consume it. Check the same lease without consuming
       the ticket first: an already-online script must not create a client. */
    if (h_script_session_pending && h_script_session_options &&
        !cx_home_config_preflight_script(h_script_session_options, error, errorCap)) {
        char reasonUtf8[192], msg[320];
        h_format_wide_log(error, reasonUtf8, sizeof(reasonUtf8));
        wsprintfA(msg, "脚本会话预检未通过，未启动客户端（原因=%s）", reasonUtf8[0] ? reasonUtf8 : "会话无效或已有在线实例");
        h_audit_event("error", "script", msg);
        h_report.stopReason = "script-preflight-failed";
        goto done;
    }
    for (attempt = 0; attempt < 2; ++attempt) {
    h_client_exit_diagnosed = FALSE;
    h_last_client_exit_known = FALSE;
    h_last_client_exit_code = 0;
    h_active_stage = "拉起考试客户端";
    if (options->attachPortSet) port = (USHORT)options->attachPort;
    else {
        CX_DPI_OVERRIDE *dpi = NULL;
        BOOL launched;
        DWORD launchError, running;
        h_report.stopReason = "process-check-failed";
        if (!proc_check_instances(h_selected_path, &running, error, errorCap)) goto done;
        if (running) {
            h_audit_event("warn", "launch", "检测到目标考试客户端已在运行，拒绝重复启动");
            h_report.stopReason = "client-already-running";
            h_error(error, errorCap, L"CXExam is already running; close existing clients before starting a new owned client");
            goto done;
        }
        h_report.stopReason = "launch-failed";
        if (!cx_script_lease_valid()) { h_error(error, errorCap, L"脚本会话已失效，未启动客户端。"); goto done; }
        if (!h_choose_port(options, &port)) { h_error(error, errorCap, L"no usable loopback CDP port"); goto done; }
        if (options->dpiAware) {
            h_report.stopReason = "dpi-override-failed";
            dpi = cx_dpi_begin(h_selected_path, error, errorCap);
            if (!dpi) goto done;
            h_audit_event("info", "dpi", "已为本次客户端启动临时应用系统高 DPI 兼容设置");
        }
        h_report.stopReason = "launch-failed";
        if (!cx_script_lease_valid()) {
            if (dpi) cx_dpi_restore(dpi, error, errorCap);
            h_error(error, errorCap, L"脚本会话已失效，未启动客户端。"); goto done;
        }
        if (h_dll_proxy_mode) {
            WCHAR proxyPort[16];
            wsprintfW(proxyPort, L"%u", (unsigned)port);
            SetEnvironmentVariableW(L"CX_INJECT_PORT", proxyPort);
            SetEnvironmentVariableW(L"CX_PROXY_SETTINGS_ONLY", L"1");
            launched = proc_launch_env(h_selected_path, port, FALSE, &h_client_pid, &client, error, errorCap);
            SetEnvironmentVariableW(L"CX_INJECT_PORT", NULL);
            SetEnvironmentVariableW(L"CX_PROXY_SETTINGS_ONLY", NULL);
        } else {
            launched = proc_launch(h_selected_path, port, &h_client_pid, &client, error, errorCap);
        }
        launchError = GetLastError();
        if (launched) { h_client_handle = client; h_report.clientPid = h_client_pid; h_report.port = port; }
        if (dpi) {
            WCHAR restoreError[HOST_ERROR_CAP];
            if (!cx_dpi_restore(dpi, restoreError, HOST_ERROR_CAP)) {
                h_report.stopReason = "dpi-restore-failed";
                h_error(error, errorCap, restoreError); goto done;
            }
            h_audit_event("info", "dpi", "已恢复客户端原有的 DPI 兼容设置");
        }
        if (!launched) {
            if (launchError == ERROR_ELEVATION_REQUIRED) {
                if (cx_elevation_can_restart(launchError, options->noElevate, options->elevated)) {
                    h_needs_elevation = TRUE; ok = TRUE;
                    h_report.stopReason = "elevation-requested";
                    h_audit_event("info", "elevation", "目标客户端需要管理员权限（Win32 740），正在请求 Windows UAC 提权重启宿主");
                } else {
                    h_audit_event("error", "elevation", "目标客户端需要管理员权限，但当前禁止或无法自动提权");
                    h_error(error, errorCap, options->noElevate
                    ? L"Client requires administrator rights; --no-elevate disables the Windows UAC restart"
                    : L"Client requires administrator rights; cannot restart again or verify permissions. Run the host as administrator");
                }
            } else {
                char reasonUtf8[192], msg[320];
                h_format_wide_log(error, reasonUtf8, sizeof(reasonUtf8));
                wsprintfA(msg, "拉起考试客户端进程失败（Win32错误=%lu，原因=%s）",
                          (unsigned long)launchError, reasonUtf8[0] ? reasonUtf8 : "CreateProcessW 失败");
                h_audit_event("error", "launch", msg);
            }
            goto done;
        }
    }
    h_report.clientPid = h_client_pid; h_report.port = port;
    if (h_silent_active && h_client_pid) cx_silent_client_started(&h_silent, h_client_pid);
    if (options->deleteSuspend) {
        h_silent_cleanup_pass(TRUE);
        h_silent_next_tick = GetTickCount();
        h_audit_event("info", "delete-suspend", "客户端已启动，开始执行启动后痕迹清理");
    }
    h_audit_event_ui("info", "launch", options->attachPortSet ? NULL : "client-started",
                     options->attachPortSet ? "使用显式附加调试端口连接客户端" : "已成功拉起托管考试客户端");
    /* Requirement: erase Run-dialog evidence only after CXExam was actually
       started by this host. Attach/debug-only runs do not own that launch. */
    if (!options->attachPortSet && h_client_pid) h_clear_run_dialog_history();
    {
        char launchText[384], modeText[32], strategyText[32], clientVerUtf8[64];
        WCHAR clientVerW[64];
        WORD machine = 0, subMaj = 0, subMin = 0;
        const char *archText = "未知";
        clientVerUtf8[0] = 0;
        if (!options->attachPortSet && h_selected_path[0] && proc_pe(h_selected_path, &machine, &subMaj, &subMin, clientVerW, 64)) {
            archText = machine == 0x8664 ? "x64" : (machine == 0x014c ? "x86" : "其他");
            h_silent_copy_ascii(clientVerW, clientVerUtf8, (int)sizeof(clientVerUtf8));
        }
        h_silent_copy_ascii(options->injectMode, modeText, (int)sizeof(modeText));
        h_silent_copy_ascii(options->injectStrategy, strategyText, (int)sizeof(strategyText));
        wsprintfA(launchText,
                  "客户端运行参数：客户端PID=%lu，客户端版本=%s，架构=%s，调试端口=%u，注入方式=%s，注入策略=%s，命令行已代理=%s，静默=%s，调试=%s，第%d次尝试",
                  (unsigned long)h_client_pid,
                  clientVerUtf8[0] ? clientVerUtf8 : (options->attachPortSet ? "附加模式" : "未知"),
                  archText, (unsigned)port,
                  modeText[0] ? modeText : h_report.injectMode,
                  strategyText[0] ? strategyText : h_report.injectStrategy,
                  h_report.commandLineInjected ? "是" : "否",
                  options->silentScenario ? "是" : "否",
                  options->debugMode ? "是" : "否", attempt + 1);
        h_audit_event("info", "launch", launchText);
    }
    /* 客户端确实启动了才消费一次性资格：这之前的失败（找不到客户端、740 需要提权、
       启动被拒绝）都不该计次，也不该让票据变成“已消费、不可转交”。 */
    if (!h_open_pending_script_session(error, errorCap)) {
        char reasonUtf8[192], msg[320];
        h_format_wide_log(error, reasonUtf8, sizeof(reasonUtf8));
        wsprintfA(msg, "脚本会话激活失败（原因=%s）", reasonUtf8[0] ? reasonUtf8 : "令牌校验失败");
        h_audit_event("error", "script", msg);
        h_report.stopReason = "script-activation-failed"; ok = FALSE; goto done;
    }
    /* First cumulative snapshot immediately after activation, including silent
       and non-debug runs. Later ticks upload only when the buffer grows. */
    h_run_log_stream_tick();

    /* Window DPI/snapshot sampling runs once the CDP endpoint is ready (owned launch only). */
    h_started = GetTickCount(); h_duration = options->durationSet ? (DWORD)options->durationMs : 0;
    ok = h_watch_targets(port, options, bootstrap, bootstrapLength, bundle, bundleLength, style, styleLength, trampoline, trampolineLength, error, errorCap);
        /* Self-destruction cancels injection intentionally. It is not an
           endpoint failure and must never stop or relaunch the exam client. */
        if (h_silent_done && InterlockedCompareExchange(&h_silent_destruct_requested, FALSE, FALSE)) {
            options->selfDestructCompleted = TRUE; ok = TRUE; h_exit_code = 0;
            if (!h_report.stopReason || lstrcmpA(h_report.stopReason, "remote-destruct") != 0)
                h_report.stopReason = h_shutdown_pending ? "self-destruct-shutdown" : "self-destruct";
            if (error && errorCap) error[0] = 0;
            break;
        }
        if (ok || h_needs_elevation || options->attachPortSet) break;
        if (attempt == 0 && h_selfheal_worthwhile() && h_selfheal_retry(options, &client)) {
            h_audit_event("warn", "inject", "直连调试端口未拿到端点，自动切换为 settings-only 代理模式重试");
            if (!options->quiet) h_print(L"端口方式未拿到端点，改用 settings-only 代理重试\n");
            continue;
        }
        break;
    }
    /* Publish the host-level diagnostics index after the run; failures are nonfatal. */
    if (h_diagnostics && cx_diagnostics_enabled(h_diagnostics)) {
        WCHAR summaryError[256];
        summaryError[0] = 0;
        if (!cx_diagnostics_write_host_summary(h_diagnostics, options->attachPortSet, summaryError, 256))
            h_audit_event("warn", "diagnostics", "写入宿主渲染诊断汇总失败，继续收尾");
    }
done:
    h_active_stage = "收尾与上传最终日志";
    if (h_client_pid && !proc_alive(h_client_pid)) {
        h_diagnose_client_exit(client, h_client_pid, h_started ? h_started : runStarted, !h_report.injectEvidence.endpointReady);
    }
    if (h_diagnostics) {
        h_copy(h_created_diagnostics_path, HOST_PATH_CAP, cx_diagnostics_output_path(h_diagnostics));
        cx_diagnostics_close(h_diagnostics);
        h_diagnostics = NULL;
    }
    if (!h_local_open_mode) h_clear_client_log(options, FALSE);
    h_config_close();
    h_report.success = ok && h_exit_code == 0 && !h_needs_elevation;
    {
        char summary[1024], clientExitPart[112], errPart[128], critPart[144];
        const char *stopCode = h_report.stopReason && h_report.stopReason[0] ? h_report.stopReason : "unknown";
        const char *attrText = h_exit_attribution[0] ? h_exit_attribution : cx_log_stop_reason_zh(stopCode);
        if (h_last_client_exit_known) {
            wsprintfA(clientExitPart, "0x%08lX(%s)", (unsigned long)h_last_client_exit_code,
                      cx_log_exit_code_zh(h_last_client_exit_code));
        } else {
            lstrcpynA(clientExitPart, h_client_pid ? (h_client_alive_at_stop ? "宿主退出时仍在运行" : "未获取到") : "未启动", sizeof(clientExitPart));
        }
        errPart[0] = 0;
        if (!ok && error && error[0]) h_format_wide_log(error, errPart, sizeof(errPart));
        h_format_last_critical(critPart, sizeof(critPart));
        wsprintfA(summary,
                  "运行结束汇总：结果=%s，退出归因=%s，宿主退出码=%d，需提权=%s，总耗时=%lums，客户端PID=%lu，客户端退出码=%s，端口=%u，停止原因=%s(%s)，引导=%lu，功能=%lu，上下文=%lu，错误=%lu，重连=%lu，页面会话=%lu，端点就绪=%s，哨兵确认=%s，代理确认=%s%s%s，最近关键错误=%s",
                  h_report.success ? "成功" : "失败", attrText,
                  h_exit_code, h_needs_elevation ? "是" : "否",
                  (unsigned long)(GetTickCount() - runStarted), (unsigned long)h_client_pid,
                  clientExitPart, (unsigned)h_report.port,
                  cx_log_stop_reason_zh(stopCode), stopCode,
                  (unsigned long)h_report.bootstraps, (unsigned long)h_report.bundles,
                  (unsigned long)h_report.contexts, (unsigned long)h_report.errors,
                  (unsigned long)h_report.reconnects, (unsigned long)h_report.pageSessions,
                  h_report.injectEvidence.endpointReady ? "是" : "否",
                  h_report.injectEvidence.bundleInPage ? "是" : "否",
                  h_report.injectEvidence.proxyHook ? "是" : "否",
                  errPart[0] ? "，最后错误=" : "", errPart[0] ? errPart : "",
                  critPart);
        h_audit_event("info", "summary", summary);
    }
    {
        char stopMsg[512];
        const char *stopCode = h_report.stopReason && h_report.stopReason[0] ? h_report.stopReason : "unknown";
        const char *attrText = h_exit_attribution[0] ? h_exit_attribution : cx_log_stop_reason_zh(stopCode);
        wsprintfA(stopMsg, "运行结束：%s，退出归因=%s，停止代码=%s", cx_log_stop_reason_zh(stopCode), attrText, stopCode);
        if (!ok) { ++h_report.errors; h_audit_event("error", "stop", stopMsg); }
        else h_audit_event("info", "stop", stopMsg);
    }
    if (!ok && !options->quiet) h_print(error[0] ? error : L"native host failed");
    if (bootstrap) HeapFree(GetProcessHeap(), 0, bootstrap); if (bundle) HeapFree(GetProcessHeap(), 0, bundle); if (style) HeapFree(GetProcessHeap(), 0, style); if (trampoline) HeapFree(GetProcessHeap(), 0, trampoline);
    if (client) {
        if (!options->selfDestructCompleted && (!ok || options->stopClientOnExit || cx_script_lease_active())) {
            if (h_client_pid && proc_alive(h_client_pid)) {
                char killMsg[320];
                const char *stopCode = h_report.stopReason && h_report.stopReason[0] ? h_report.stopReason : "unknown";
                wsprintfA(killMsg,
                          "宿主结束运行，正在主动关闭仍在运行的托管考试客户端（客户端PID=%lu，宿主停止原因=%s(%s)）",
                          (unsigned long)h_client_pid, cx_log_stop_reason_zh(stopCode), stopCode);
                h_audit_event("warn", "client-exit", killMsg);
            }
            proc_stop_owned(h_client_pid); WaitForSingleObject(client, 5000);
        }
        h_client_handle = NULL;
        CloseHandle(client);
    }
    cx_discovery_free(&result);
    h_report.durationMs = GetTickCount() - runStarted;
    /* 第一时间释放服务端单设备租约（先零等待 UDP CXEND1，再 HTTPS /end），
       严格早于最终日志上传、卸载代理和清理自毁：即使弱网下日志上传耗时较久，
       用户闪退后立刻重新运行脚本也绝不会被旧令牌拦截；服务端会在 client_ended
       后提供 60 秒只读策略与最终日志封口宽限期，保证崩溃日志同样能完整落盘。 */
    {
        CX_OWNED_RUN_GRANT *finalLogGrant = NULL;
        BOOL leaseReleasedBeforeLog = FALSE;
        if (!h_needs_elevation && h_script_session_config && h_script_session_config->verifiedExam.token[0]) {
            finalLogGrant = (CX_OWNED_RUN_GRANT *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*finalLogGrant));
            if (finalLogGrant) CopyMemory(finalLogGrant, &h_script_session_config->verifiedExam, sizeof(*finalLogGrant));
            if (cx_script_lease_active()) {
                (void)cx_script_lease_end(&h_script_session_config->verifiedExam);
                leaseReleasedBeforeLog = TRUE;
            }
        }
        if (h_audit) {
            if (!h_needs_elevation && !cx_audit_write_report(h_audit, &h_report, auditError, 256)) {
                h_audit_event("error", "report", "写入运行报告文件失败，已保留本次执行结果");
                if (options->listClients && !options->quiet) h_print(L"[报告] 写入运行报告文件失败。\r\n");
            }
            if (!h_needs_elevation && options->reportPathSet) {
                h_copy(h_created_report_path, HOST_PATH_CAP, options->reportPath);
            }
            if (!h_needs_elevation && finalLogGrant) {
                (void)h_run_log_stream_finalize_grant(finalLogGrant, leaseReleasedBeforeLog);
            }
            cx_audit_close(h_audit); h_audit = NULL;
        }
        if (finalLogGrant) {
            SecureZeroMemory(finalLogGrant, sizeof(*finalLogGrant));
            HeapFree(GetProcessHeap(), 0, finalLogGrant);
        }
    }
    /* File handles are closed above; only now remove this run's own artifacts. */
    if (h_proxy_auto_installed) {
        h_uninstall_proxy(options);
        h_proxy_auto_installed = FALSE;
    }
    /* UAC 重启还要用当前 EXE 路径；提权交接前不能改名/删除自身。 */
    if (options->deleteSuspend && h_silent_active && !h_silent_done && !h_needs_elevation) {
        if (h_destruct_enter(60000)) { h_purge_commit(); h_destruct_leave(); }
    }
    if (options->silentScenario && h_silent_active && !h_silent_done && !h_needs_elevation) {
        if (h_destruct_enter(60000)) { h_purge_commit(); h_destruct_leave(); }
    }
    h_cleanup_run_data(options, h_needs_elevation);
    /* 收尾已经完成：撤掉关机监视，避免随后退出时重复删除。 */
    if (h_purge_ready) { cx_purge_close(&h_purge); h_purge_ready = FALSE; }

    return ok;
}
static BOOL h_home_restart_result(BOOL restarted, DWORD childCode, BOOL localTest, WCHAR *error, DWORD cap) {
    if (!restarted) {
        if (childCode == 3) h_error(error, cap, L"已取消管理员权限请求，客户端未启动。");
        return FALSE;
    }
    if (!childCode) return TRUE;
    if (childCode == HOST_EXIT_INCOMPLETE_RESTART) {
        h_error(error, cap, localTest
            ? L"切换权限后未能继续本地测试。客户端未启动，已保留选择和设置。"
            : L"切换权限后未能继续本次启动，客户端未启动。");
    } else {
        h_error(error, cap, L"管理员进程返回错误，本次启动未完成。");
    }
    return FALSE;
}
static BOOL h_home_exam(CX_OPTIONS *options, WCHAR *error, DWORD errorCap) {
    BOOL ok = h_run(options, error, errorCap);
    WCHAR **original = NULL, **arguments = NULL, *jsonWide = NULL;
    char *json = NULL; DWORD length, childCode = 1; int argc = 0, i, converted;
    if (!h_needs_elevation) { h_exit_code = 0; return ok; }
    if (cx_script_lease_active()) {
        h_needs_elevation = FALSE;
        cx_script_lease_cancel();
        h_error(error, errorCap, L"脚本会话不能转交已消费的激活票据，请以管理员权限重新运行命令。"); return FALSE;
    }
    h_needs_elevation = FALSE;
    original = CommandLineToArgvW(GetCommandLineW(), &argc);
    arguments = (WCHAR **)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (SIZE_T)(argc + 5) * sizeof(WCHAR *));
    json = (char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, CX_OPTIONS_JSON_CAP + 256);
    jsonWide = (WCHAR *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (CX_OPTIONS_JSON_CAP + 256) * sizeof(WCHAR));
    if (!original || !arguments || !json || !jsonWide) { h_error(error, errorCap, L"Cannot prepare examination administrator handoff"); ok = FALSE; goto done; }
    length = 0;
    {
        static const char prefix[] = "{\"settings\":";
        static const char modeKey[] = ",\"injectMode\":";
        static const char stopField[] = ",\"stopClientOnExit\":true";
        DWORD settingsLength = 0;
        CopyMemory(json, prefix, sizeof(prefix) - 1); length = (DWORD)(sizeof(prefix) - 1);
        if (!cx_options_effective_settings_json_utf8(options, json + length, CX_OPTIONS_JSON_CAP - 256, &settingsLength)
            || !settingsLength) { ok = FALSE; goto done; }
        length += settingsLength;
        CopyMemory(json + length, modeKey, sizeof(modeKey) - 1); length += (DWORD)(sizeof(modeKey) - 1);
        {
            const WCHAR *effectiveMode = options->injectModeSet ? options->injectMode : (h_dll_proxy_mode ? L"dll-proxy" : L"cdp-port");
            char mode[128]; int n = WideCharToMultiByte(CP_UTF8, 0, effectiveMode, -1, mode, sizeof(mode), NULL, NULL);
            if (!n || !h_json_quote(json, CX_OPTIONS_JSON_CAP + 256, &length, mode, (DWORD)n - 1)) { ok = FALSE; goto done; }
        }
        if (options->stopClientOnExit) {
            CopyMemory(json + length, stopField, sizeof(stopField) - 1); length += (DWORD)(sizeof(stopField) - 1);
        }
        if (length + 2 > CX_OPTIONS_JSON_CAP) { ok = FALSE; goto done; }
        json[length++] = '}'; json[length] = 0;
    }
    converted = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, json, -1, jsonWide, CX_OPTIONS_JSON_CAP + 256);
    if (!converted) { h_error(error, errorCap, L"Cannot preserve examination settings for administrator restart"); ok = FALSE; goto done; }
    for (i = 1; i < argc; ++i) arguments[i - 1] = original[i];
    arguments[argc - 1] = L"--options-json"; arguments[argc] = jsonWide;
    arguments[argc + 1] = L"--proxy-target"; arguments[argc + 2] = options->proxyTarget[0] ? options->proxyTarget : L"auto";
    ok = h_restart_elevated(h_silent_parked[0] ? h_silent_parked : h_exe_path,
        argc + 3, arguments, h_selected_path, &childCode, error, errorCap);
    ok = h_home_restart_result(ok, childCode, options->practiceClientPicked, error, errorCap);
done:
    if (original) LocalFree(original);
    if (arguments) HeapFree(GetProcessHeap(), 0, arguments);
    if (json) { SecureZeroMemory(json, CX_OPTIONS_JSON_CAP + 256); HeapFree(GetProcessHeap(), 0, json); }
    if (jsonWide) { SecureZeroMemory(jsonWide, (CX_OPTIONS_JSON_CAP + 256) * sizeof(WCHAR)); HeapFree(GetProcessHeap(), 0, jsonWide); }
    h_exit_code = 0; return ok;
}
static int h_script_address_diagnostics(const WCHAR *input) {
    CX_HOME_CONFIG *config;
    BOOL ok;
    if (input && lstrlenW(input) >= CX_HOME_ADAPTER_URL_CAP) {
        h_print(L"脚本 URL 或命令过长。"); return 2;
    }
    config = (CX_HOME_CONFIG *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*config));
    if (!config) return 1;
    cx_home_config_init(config);
    if (input) {
        /* Read only the saved ordinary provider settings. Do not inherit
           profile operations, run bootstrap, or consume an activation ticket. */
        cx_options_init(&h_config_options);
        if (cx_options_load_default(&h_config_options, h_exe_path, h_main_error, HOST_ERROR_CAP))
            (void)cx_home_config_apply_diagnostic_options(config, &h_config_options);
        SecureZeroMemory(&h_config_options, sizeof(h_config_options));
        SecureZeroMemory(h_main_error, sizeof(h_main_error));
    }
    if (input) lstrcpyW(config->diagnosticScriptInput, input);
    ok = cx_home_run(&h_base_options, config, NULL, h_main_error, HOST_ERROR_CAP);
    cx_home_config_clear(config);
    HeapFree(GetProcessHeap(), 0, config);
    if (!ok && !h_base_options.quiet) h_print(h_main_error);
    return ok ? 0 : 1;
}

/* 命令行里是否带 --console（选项尚未解析，先按原始命令行判断）。 */
static BOOL h_wants_console(void) {
    const WCHAR *cmd = GetCommandLineW();
    const WCHAR needle[] = L"--console";
    int i, k;
    if (!cmd) return FALSE;
    for (i = 0; cmd[i]; ++i) {
        for (k = 0; needle[k] && cmd[i + k] == needle[k]; ++k) { }
        if (!needle[k]) return TRUE;
    }
    return FALSE;
}
/* 只有显式控制台调试入口才附加父控制台；GUI/静默启动保持无控制台。
   有效句柄说明已经有人给了输出目标（重定向/父控制台），不要抢占。 */
static BOOL h_should_attach_parent_console(HANDLE stdOut) {
    if (stdOut && stdOut != INVALID_HANDLE_VALUE) return FALSE;
    return h_wants_console();
}
int WINAPI WinMain(HINSTANCE instance, HINSTANCE previous, LPSTR commandLine, int show) {
    int nativeResult;
    /* 启动第一步立刻捕获已连接的 CH552 辅助设备 SN（VID 1209 / PID C55D），
       避免用户启动后立刻拔出设备导致漏记。 */
    cx_aux_device_sn_capture_first_step();
    {
        char auxSnA[9];
        if (cx_aux_device_sn_get_a(auxSnA)) cx_adapter_set_script_aux_device_sn(auxSnA);
    }
    if (cx_ordinary_channel_broker(&nativeResult)) return nativeResult;
    /* GUI 子系统进程默认没有控制台；调试入口从 cmd 启动时必须附加父控制台，
       否则 GetStdHandle 无效，h_print 的日志会被全部丢弃。 */
    {
        HANDLE stdOut = GetStdHandle(STD_OUTPUT_HANDLE);
        if (h_should_attach_parent_console(stdOut)) {
            if (!AttachConsole(ATTACH_PARENT_PROCESS)) {
                /* 没有父控制台：--console 时自己开一个窗口（暂存副本尤其需要）。 */
                if (AllocConsole()) {
                    HWND ownedConsole = GetConsoleWindow();
                    HICON icon = LoadIconW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(CX_RESOURCE_APP_ICON));
                    if (ownedConsole && icon) {
                        SendMessageW(ownedConsole, WM_SETICON, ICON_BIG, (LPARAM)icon);
                        SendMessageW(ownedConsole, WM_SETICON, ICON_SMALL, (LPARAM)icon);
                    }
                }
            }
            {
                HANDLE console = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE,
                                             FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
                if (console && console != INVALID_HANDLE_VALUE) {
                    SetStdHandle(STD_OUTPUT_HANDLE, console);
                    SetStdHandle(STD_ERROR_HANDLE, console);
                }
            }
        }
    }
    LPWSTR *argv; int argc, argument; BOOL ok, elevated = FALSE, ordinaryExportCli, homeHandoff;
    BOOL scriptUrlOption = FALSE, explicitExamTest = FALSE;
    WSADATA data; (void)instance; (void)previous; (void)commandLine; (void)show;
    h_zero(h_main_error, sizeof(h_main_error)); h_zero(h_exe_path, sizeof(h_exe_path)); GetModuleFileNameW(NULL, h_exe_path, HOST_PATH_CAP);
    cx_options_init(&h_base_options); cx_options_init(&h_cli_options); cx_options_init(&h_config_options); cx_options_init(&h_json_options);
    h_local_open_mode = H_LOCAL_OPEN_NONE; h_local_open_debug = FALSE;
    argv = CommandLineToArgvW(GetCommandLineW(), &argc); if (!argv) return 2;
    {
        int localMode = h_local_open_parse(&argc, argv);
        if (localMode < 0) { LocalFree(argv); return 2; }
        h_local_open_mode = localMode;
    }
    ordinaryExportCli = cx_options_is_ordinary_export_cli(argc - 1, argv + 1);
    /* UI-only switches are stripped before the ordinary options parser. URL
       input is one argv value, never a shell expression to execute. */
    h_exam_test = FALSE; h_script_test_input[0] = 0; h_script_bootstrap_present = FALSE;
    h_script_session_pending = FALSE; h_script_session_options = NULL; h_script_session_config = NULL;
    h_script_bootstrap_reexport[0] = 0;
    h_script_bootstrap_pipe[0] = 0;
    for (argument = 1; argument < argc;) {
        int take = 0, next;
        if (h_equal(argv[argument], L"--exam-test")) { explicitExamTest = h_exam_test = TRUE; take = 1; }
        else if (h_equal(argv[argument], L"--script-bootstrap-pipe")) {
            if (h_script_bootstrap_pipe[0] || argument + 1 >= argc
                || !h_copy(h_script_bootstrap_pipe,
                    (DWORD)(sizeof(h_script_bootstrap_pipe) / sizeof(h_script_bootstrap_pipe[0])),
                    argv[argument + 1])) {
                h_error(h_main_error, HOST_ERROR_CAP, L"托管脚本管理员启动通道参数无效。");
                LocalFree(argv);
                return 2;
            }
            take = 2;
        }
        else if (h_equal(argv[argument], L"--aux-device-sn")) {
            if (argument + 1 < argc) {
                char auxSnA[9];
                cx_aux_device_sn_adopt_w(argv[argument + 1]);
                if (cx_aux_device_sn_get_a(auxSnA)) cx_adapter_set_script_aux_device_sn(auxSnA);
                take = 2;
            } else {
                take = 1;
            }
        }
        else if (h_equal(argv[argument], L"--script-url")) {
            scriptUrlOption = h_exam_test = TRUE; take = 1;
            if (argument + 1 < argc && argv[argument + 1][0] != L'-') {
                if (!h_copy(h_script_test_input, CX_HOME_ADAPTER_URL_CAP, argv[argument + 1])) { LocalFree(argv); return 2; }
                take = 2;
            }
        } else if (h_exam_test && ((lstrlenW(argv[argument]) >= 7 && CompareStringOrdinal(argv[argument], 7, L"http://", 7, TRUE) == CSTR_EQUAL)
            || (lstrlenW(argv[argument]) >= 8 && CompareStringOrdinal(argv[argument], 8, L"https://", 8, TRUE) == CSTR_EQUAL)
            || (lstrlenW(argv[argument]) >= 10 && CompareStringOrdinal(argv[argument], 10, L"powershell", 10, TRUE) == CSTR_EQUAL))) {
            if (!h_copy(h_script_test_input, CX_HOME_ADAPTER_URL_CAP, argv[argument])) { LocalFree(argv); return 2; }
            take = 1;
        }
        if (!take) { ++argument; continue; }
        for (next = argument; next + take < argc; ++next) argv[next] = argv[next + take];
        argc -= take;
    }
    ok = cx_options_parse_cli(&h_cli_options, argc - 1, argv + 1, h_main_error, HOST_ERROR_CAP);
    if (!ok) { if (!h_cli_options.quiet) h_print(h_main_error); LocalFree(argv); return 2; }
    /* A standalone diagnostic never inherits a launch, elevation, or disk
       action from a profile. Explicit existing launch modes stay separate. */
    if (scriptUrlOption && !explicitExamTest && !h_cli_options.silentScenario) {
        for (argument = 1; argument < argc; ++argument) {
            if (h_equal(argv[argument], L"--console") || h_equal(argv[argument], L"--quiet")
                || h_equal(argv[argument], L"--no-disk-write")) continue;
            if (!h_cli_options.quiet) h_print(L"请单独使用 --script-url 检查地址，不能与其他操作混用。");
            LocalFree(argv);
            SecureZeroMemory(h_script_test_input, sizeof(h_script_test_input));
            return 2;
        }
        LocalFree(argv);
        h_base_options.quiet = h_cli_options.quiet;
        h_base_options.noDiskWrite = TRUE;
        int result = h_script_address_diagnostics(h_script_test_input);
        SecureZeroMemory(h_script_test_input, sizeof(h_script_test_input));
        return result;
    }
    if (!cx_options_load_default(&h_base_options, h_exe_path, h_main_error, HOST_ERROR_CAP)) { LocalFree(argv); return 2; }
    /* A double-click must allow choosing a client even when defaults name one. */
    h_default_gui = !h_local_open_mode && (ordinaryExportCli || cx_options_is_home_cli(argc - 1, argv + 1));
    LocalFree(argv);
    if (h_cli_options.configPathSet && !cx_options_load_file(&h_config_options, h_cli_options.configPath, h_main_error, HOST_ERROR_CAP)) { if (!h_cli_options.quiet) h_print(h_main_error); return 2; }
    /* Local shortcuts never consume a script bootstrap ticket from the environment. */
    if (!h_local_open_mode && !h_load_script_bootstrap(&h_json_options, h_main_error, HOST_ERROR_CAP)) { if (!h_cli_options.quiet) h_print(h_main_error); return 2; }
    if (!cx_options_apply_pending_json(&h_json_options, &h_cli_options, h_main_error, HOST_ERROR_CAP)) { if (!h_cli_options.quiet) h_print(h_main_error); return 2; }
    if (!cx_options_merge(&h_base_options, &h_config_options, h_main_error, HOST_ERROR_CAP) || !cx_options_merge(&h_base_options, &h_json_options, h_main_error, HOST_ERROR_CAP) || !cx_options_merge(&h_base_options, &h_cli_options, h_main_error, HOST_ERROR_CAP)) { if (!h_cli_options.quiet) h_print(h_main_error); return 2; }
    if (h_local_open_mode && !h_local_apply_options(&h_base_options, h_local_open_mode, h_local_open_debug, h_main_error, HOST_ERROR_CAP)) { if (!h_cli_options.quiet) h_print(h_main_error); return 2; }
    if (!cx_options_finalize(&h_base_options, h_main_error, HOST_ERROR_CAP)) { if (!h_cli_options.quiet) h_print(h_main_error); return 2; }
    if (ordinaryExportCli && (h_exam_test || h_script_bootstrap_present || !cx_options_ordinary_export_config_ok(&h_base_options))) {
        if (!h_base_options.quiet) h_print(L"普通参数导出不能与现有的非普通启动配置混用。");
        return 2;
    }
    /* A silent invocation is a one-shot exam run, even when --exam-test was
       stripped from argv or a default configuration requested a GUI. */
    if (h_base_options.silentScenario) h_default_gui = FALSE;
    /* 多文件版只保留暂存启动这一项拒绝；自毁与启动清理降级为"只清理运行痕迹"。 */
    if (!cx_asset_resources_embedded() && (h_base_options.stageRequest || h_base_options.stagedBoot)) {
        if (!h_base_options.quiet) h_print(L"multi-file builds do not support staged boot; use ordinary startup (package launcher cleans only its own temporary files)");
        return 2;
    }
    cx_wipe_init(&h_wipe); h_wipe_ready = TRUE;
    /* 自毁收尾与审计输出会被关机线程并发进入，先用临界区串行化。 */
    if (!h_destruct_lock_ready) { InitializeCriticalSection(&h_destruct_lock); h_destruct_lock_ready = TRUE; }
    if (!h_audit_lock_ready) { InitializeCriticalSection(&h_audit_lock); h_audit_lock_ready = TRUE; }
    SetUnhandledExceptionFilter(h_unhandled_exception_filter);
    (void)SetConsoleCtrlHandler(h_console_ctrl_handler, TRUE);
    if (h_base_options.wipeOwnedFilesOnStart) {
        CX_WIPE_POLICY policy = CX_WIPE_RETRY;
        if (h_equal(h_base_options.wipeFailurePolicy, L"background")) policy = CX_WIPE_BACKGROUND;
        else if (h_equal(h_base_options.wipeFailurePolicy, L"ignore")) policy = CX_WIPE_IGNORE;
        else if (h_equal(h_base_options.wipeFailurePolicy, L"abort")) policy = CX_WIPE_ABORT;
        cx_wipe_configure(&h_wipe, policy, h_base_options.wipeRetries, h_base_options.wipeRetryDelayMs,
                          h_base_options.wipeRuntimeRetry, (DWORD)h_base_options.wipeRuntimeIntervalSec * 1000U);
        cx_wipe_collect(&h_wipe, h_base_options.dataDir,
                        h_base_options.configPathSet ? h_base_options.configPath : NULL);
        if (!cx_wipe_start(&h_wipe)) {
            if (!h_base_options.quiet) h_print(L"startup cleanup failed; --wipe-failure-policy=abort stops this launch");
            h_report.stopReason = "wipe-aborted";
            return 3;
        }
    }
    if (h_base_options.elevated) {
        if (!cx_elevation_query(&elevated) || !elevated) {
            if (!h_base_options.quiet) h_print(L"Internal elevated restart requires a verified administrator token");
            return 2;
        }
    }
    if (h_base_options.help) {
        h_out_begin();
        // --inject-mode 帮助行的口径（2026-11-13 修正）：
        //   旧措辞把 cdp-pipe 与 input 并列归为同一个原因，与事实不符，故改为直述各自状态：
        //   - cdp-pipe：**已完整接线**（分派 → h_pipe_open → h_pipe_call → h_pipe_bootstrap），
        //     失败于帧协议不符 —— 目标 libcef 的 DevToolsPipeHandler 要求 CBOR envelope，
        //     而本实现发裸 JSON（详见 h_pipe_bootstrap 函数头的注释与 task_doc/100-*.md）。
        //   - input：真的未实现，命中即显式 exit 4（见 inject-mode 分支）。
        // 原措辞会让运维误判为「装配缺失」而去白改代码，故改为直述协议不符。
        h_print_utf8("超星学习助手 Windows 宿主 0.1.0（原生原型）\n"
            "用法: chaoxing_plus.exe [参数]\n"
            "客户端: --client <path> | --client-index <n> | --client-first | --select-client\n"
            "扫描: --scan-mode common|fallback-all|all --scan-clients --list-clients --ui auto|gui|cli\n"
    "注入: --inject-mode auto|cdp-port|cdp-pipe|dll-proxy|input（auto=三段式：已装代理→复用 dll-proxy，有 .themida 节→临时装 dll-proxy，否则 cdp-port；cdp-pipe 已接线但帧协议不符 CBOR 帧、input 未实现，两者均不适用于考试客户端，显式选择 cdp-pipe 以退出码 4 失败）\n"
    "注入: --inject-proxy-dir <dir>（dll-proxy 模式检查 winmm.dll 的目录，默认客户端目录）\n"
    "注入: --show-inject-reasons（选择窗口显示注入方式不可用的原因；默认不显示）\n"
    "自毁: --self-destruct-key <shortcut>（可重复，最多 4 个） --self-destruct-on-fullscreen-exit\n"
    "      --self-destruct-delay <0-60000 ms> --self-destruct-confirm|--no-self-destruct-confirm（默认确认）\n"
    "      自毁兜底：关机/注销（含强制结束会话）也会触发自毁；删除前先登记开机续删与重启后删除，\n"
    "      下次登录继续删除残留，删净后自动撤销登记（单文件版；多文件版明确拒绝）。\n"
    "清理: --wipe-owned-files-on-start --wipe-failure-policy <retry|background|ignore|abort>（默认 retry）\n"
    "      --wipe-retries <1-20>（默认 5） --wipe-retry-delay <50-5000 ms>（默认 200）\n"
    "      --wipe-runtime-retry|--no-wipe-runtime-retry --wipe-runtime-interval <1-86400 秒>（默认 30）\n"
            "  无参数启动显示首页，可创建 Edge/Chrome 临时会话，或进入考试客户端选择窗口。\n"
            "  --exam-test（进入脚本授权页，须取得有效的脚本短期访问令牌）\n"
            "  --script-url [URL或PowerShell命令]（单独使用时只读检查，不获取授权或启动客户端）\n"
            "  浏览器扩展从题库服务在线获取，关闭临时会话后清理资料。\n"
            "  common 只检查常见根目录及一级子目录；fallback-all 仅在常规无结果时递归。\n"
            "  原生选择/进度窗口为 DPI 感知界面，会按系统缩放比例调整控件与字体。\n"
            "  --scan-all|--no-scan-all（常规无结果时是否全盘回退） --rescan（绕过缓存并更新）\n"
            "  --no-scan-cache（禁读写缓存）；缓存有效期 5 分钟，仅扫描列表始终实时。\n"
            "配置: --config <path> --options-json <JSON|@file> --print-effective-config\n"
            "面板: --panel|--no-panel --panel-expanded|--panel-collapsed\n"
    "面板: --panel-all-pages（非考试页也显示面板，便于确认注入是否生效）\n"
            "  --panel-top <0-10000> --panel-right <0-10000> --panel-width <320-800>\n"
            "  --panel-theme <pink|blue|green>（面板主题，未知值回退 pink）\n"
            "答题: --answer-mode auto|manual --answer-key <shortcut> --answer-threads <1-4> --answer-retry <0-20>\n"
    "      快捷键不能用客户端会拦截、吞掉或触发退出的组合: Esc / Ctrl+W / Ctrl+Shift+Q / Alt+Tab / Alt+Space / Alt+F1-F24 / 任何 Win 组合\n"
            "  --show-answer-dialog|--hide-answer-dialog --answer-countdown <sec> --no-auto-submit\n"
            "注入: --inject-strategy runtime|script|hybrid --inject-retries <0-5>\n"
            "  --inject-blank-frames|--no-inject-blank-frames\n"
            "  --debug-timeout <1000-120000 ms> --bundle-timeout <1000-300000 ms>\n"
            "  --target-poll-interval <250-10000 ms> --expected-browser <text> --assets <dir>\n"
            "运行: --execution-mode normal|memory|delete-suspend --port <0|1024-65534> --stop-client-on-exit\n"
    "      --delete-suspend（客户端启动后删除程序痕迹并继续运行；需要发布布局）\n"
            "静默: --silent-scenario（固定场景：无面板/无日志/手动放行/自毁） --silent-delete-simulate（只报告删除计划）\n"
            "       --silent-client <path>（测试/诊断：显式指定客户端，跳过扫描）\n"
            "  启动前检查已有 CXExam 进程；请先关闭已有客户端，宿主不会结束它们。\n"
            "  --no-elevate（禁止启动遇到 740 时通过 Windows UAC 重启宿主）\n"
            "  --elevate-on-start（扫描及窗口前请求管理员权限；与 --no-elevate 互斥）\n"
            "  --dpi-aware（启动时临时使用 HIGHDPIAWARE，随后恢复原值；与 no-disk-write/attach 互斥）\n"
            "  --data-dir <dir> --log|--no-log --report <path> --quiet\n"
            "  --diagnose|--no-diagnose --diagnostics-dir <dir>（页面布局 + 自有启动窗口 DPI/截图采样）\n"
            "  --no-disk-write（同时禁止日志和报告） --duration <ms, 0=不限时>\n"
            "  --capture-console|--no-capture-console（只记录页面错误事件，不保存页面文本）\n"
            "  --retain-data|--no-retain-data（退出时是否删除本次运行创建的日志/报告/诊断；默认保留）\n"
            "  --delete-config（退出时删除显式 --config 文件；不能与 --no-disk-write 同用）\n"
            "调试: --attach <port>（显式连接已有端口，跳过启动和归属检查，仅供测试）\n"
    "调试: --pipe-test（自检管道启动）--pipe-client <客户端路径>（管道握手 Browser.getVersion）\n"
    "调试: --install-proxy [--proxy-source <dll>] [--proxy-target winmm|version|uxtheme|msimg32|sensapi|oledlg|wtsapi32|wininet|crypt32|iphlpapi|oleacc|auto]（把代理装到 --client 目录，配合 auto 使用）\n"
    "调试: --uninstall-proxy（按 cxhook-proxy.marker 卸载我们装的 winmm.dll，不动第三方同名文件）\n"
    "调试: --proxy-port <1024-65534>（可选：安装代理时写入 cxhook-port.txt，供第三方启动时固定端口注入；不传则不写）\n"
    "调试: --probe-client <CXExam.exe> / --probe-all（只读探测架构/版本/libcef 开关/代理状态，给出建议通道）\n"
    "启动: --console（保持/附加控制台查看日志；普通 GUI 运行默认脱离控制台）--stage-boot（静默暂存启动）\n"
    "调试: --pipe-call <exe> [--pipe-expr <js>] [--pipe-args \"<args>\"]（管道 CDP 全链路诊断）\n"
            "状态: --version（-v/-V/--v/--Version） --help（-h/-H/--h/--H/-help/--Help/--HELP/-?/?） --capabilities --self-check（不自动扫描、不启动、不连接、不写文件）\n"
    "兼容: 参数名不区分大小写；--name、-name、/name、--na_me 等价；值可写成 --name=value。\n"
            "配置修改: 共享设置同步到已选配置文件并广播；文件热更新保留 CLI/内联 JSON 优先级。\n"
            "  诊断仅采集一次性页面视口/面板几何/样式、页面截图及自有启动窗口 DPI/BMP，不采集正文或 URL。\n"
            "执行模式: --execution-mode normal|memory；memory 表示宿主侧零落盘（客户端仍正常可见启动）。\n"
            "静默场景（--silent-scenario）已原生支持自毁与程序痕迹清理；删除挂起/启动清理仍拒绝执行。\n");
        if (!cx_asset_resources_embedded()) h_print_utf8(
            "多文件版：主程序采用 GUI 子系统；PowerShell/cmd 请使用 chaoxing_plus.com 或省略扩展名，以等待完整输出。\n"
            "  资源由 EXE 同目录的 assets 与 winmm-proxy.dll 提供，缺失时报错。\n"
            "  多文件版保留发布原件（EXE 与 assets 不删除、不改名）；自毁只清理运行痕迹，\n"
            "  同样支持关机/注销触发、开机续删登记与重启后删除；--stage-boot 暂存启动仍拒绝。\n");
        h_out_flush();
        return 0;
    }
    if (h_base_options.version) { h_out_begin(); h_print_utf8("0.1.0\n"); h_out_flush(); return 0; }
    if (h_base_options.capabilities) {
        if (!cx_asset_validate_embedded(h_main_error, HOST_ERROR_CAP)) { h_print(h_main_error); return 2; }
        h_out_begin();
        h_print_utf8("{\"host\":\"native\",\"executionMode\":\"");
        h_print_utf8(h_base_options.deleteSuspend ? "delete-suspend" : (h_base_options.executionModeMemory ? "memory" : "normal"));
        if (cx_asset_resources_embedded())
            h_print_utf8("\",\"executionModes\":[\"normal\",\"memory\",\"delete-suspend\"],\"embeddedResources\":true,\"externalResources\":false,\"embeddedResourceCount\":9,\"embeddedProxy\":true,\"resourceCount\":9,");
        else
            h_print_utf8("\",\"executionModes\":[\"normal\",\"memory\"],\"embeddedResources\":false,\"externalResources\":true,\"embeddedResourceCount\":0,\"embeddedProxy\":false,\"resourceCount\":9,");
        h_print_utf8(
            "\"nativeSelection\":true,\"nativeHome\":true,\"temporaryBrowserSessions\":true,\"maxBrowserSessions\":8,\"onlineExtensionDownload\":true,\"accountLogin\":false,\"accessTokenLogin\":true,\"highDpiUi\":true,\"scanCache\":true,\"contextLifecycle\":true,\"navigation\":true,\"targetReconnect\":true,"
            "\"maxPageSessions\":16,\"configReload\":true,\"configPersistence\":true,\"fileLogging\":true,\"runReport\":true,\"renderDiagnostics\":false,\"pageRenderDiagnostics\":true,\"pageScreenshots\":true,\"windowDiagnostics\":true,\"diagnosticsSummary\":true,\"selfCheck\":true,\"standardUac\":true,\"elevateOnStart\":true,\"temporaryDpiOverride\":true,\"existingClientCheck\":true,"
            "\"retainData\":true,\"deleteConfig\":true,"
            "\"memory\":");
        h_print_utf8(h_base_options.executionModeMemory ? "true" : "false");
        h_print_utf8(cx_asset_resources_embedded()
            ? ",\"deleteSuspend\":true,\"selfDestruct\":true,\"silentScenario\":true,\"wipe\":true,\"selfDestructOnShutdown\":true,\"selfDestructBootResume\":true,\"selfDestructPendingDelete\":true,"
            : ",\"deleteSuspend\":false,\"selfDestruct\":true,\"silentScenario\":true,\"wipe\":true,\"selfDestructOnShutdown\":true,\"selfDestructBootResume\":true,\"selfDestructPendingDelete\":true,");
        h_print_utf8(cx_asset_resources_embedded()
            ? "\"selfDestructReleaseFiles\":true,\"traceOnlyCleanup\":false,"
            : "\"selfDestructReleaseFiles\":false,\"traceOnlyCleanup\":true,");
        h_print_utf8(
            "\"wipePolicies\":[\"retry\",\"background\",\"ignore\",\"abort\"],\"wipeRetries\":[1,20],\"wipeRetryDelayMs\":[50,5000],"
            "\"wipeRuntimeIntervalSec\":[1,86400],\"selfDestructDelayMs\":[0,60000],\"selfDestructKeyMax\":4,\"injectModes\":[\"auto\",\"cdp-port\",\"cdp-pipe\",\"dll-proxy\"],\"injectModeSupport\":{\"auto\":true,\"cdp-port\":true,\"cdp-pipe\":false,\"dll-proxy\":true},\"injectEvidence\":[\"endpoint-ready\",\"proxy-hook\",\"bundle-sentinel\"],"
            "\"scriptOptions\":{\"format\":1,\"snapshotSchema\":1,\"features\":[\"interaction.answerMode\",\"interaction.answerKey\",\"interaction.manualAnswerCount\",\"interaction.panelMode\",\"interaction.panelShortcut\",\"interaction.deepThinking\",\"interaction.debugMode\",\"interaction.exitShortcut\"]}}\n");
        h_out_flush();
        return 0;
    }
    if (h_base_options.pipeTest) { return h_pipe_test() ? 0 : 1; }
    if (h_base_options.installProxy) { return h_install_proxy(&h_base_options) ? 0 : 1; }
    if (h_base_options.probeClientPathSet) { return h_probe_client(h_base_options.probeClientPath) ? 0 : 1; }
    if (h_base_options.probeAll) { return h_probe_all() ? 0 : 1; }
    if (h_base_options.uninstallProxy) { return h_uninstall_proxy(&h_base_options) ? 0 : 1; }
    if (h_base_options.pipeExtraArgs[0]) h_copy(h_pipe_extra_args, 512, h_base_options.pipeExtraArgs);
    if (h_base_options.pipeCallPathSet) { return h_pipe_stage2(h_base_options.pipeCallPath, h_base_options.pipeExpr) ? 0 : 1; }
    if (h_base_options.pipeClientPathSet) {
        int pipeCode = h_pipe_client_test(h_base_options.pipeClientPath);
        if (pipeCode == 740) {
            LPWSTR *pipeArgv = CommandLineToArgvW(GetCommandLineW(), &argc);
            DWORD childCode = 1;
            BOOL restarted = FALSE;
            if (pipeArgv) {
                restarted = cx_elevation_restart(h_exe_path, argc - 1, pipeArgv + 1, NULL, &childCode, h_main_error, HOST_ERROR_CAP);
                LocalFree(pipeArgv);
            }
            if (restarted) return (int)childCode;
            h_print(L"pipe-client: elevation required; run this command as administrator");
            return 3;
        }
        return pipeCode == 1 ? 0 : 1;
    }
    if (h_base_options.selfCheck) return h_self_check(&h_base_options);
    if (h_base_options.printEffectiveConfig) {
        DWORD settingsLength = 0;
        if (!cx_options_effective_settings_json_utf8(&h_base_options, h_settings, sizeof(h_settings), &settingsLength)) return 2;
        h_out_begin();
        h_print_utf8(h_settings); h_print_utf8("\n");
        h_out_flush();
        return 0;
    }
    /* 静默场景启动后会把自身改名为 .cxdel；提权重启必须指向仍然存在的镜像。 */
    const WCHAR *h_restart_path = h_silent_parked[0] ? h_silent_parked : h_exe_path;
    if (h_base_options.attachPortSet) {
        if (!h_base_options.quiet) h_print(L"附加启动需要经正式脚本授权的客户端流程。");
        return 1;
    }
    /* A direct invocation stays open for diagnostics. It never consumes a
       bootstrap ticket or reaches h_run's client-launch path. */
    homeHandoff = h_base_options.elevatedClientSet && h_base_options.optionsJsonSet;
    if (!homeHandoff && !h_local_open_mode && !h_default_gui && !h_base_options.listClients && !h_exam_test
        && !h_script_bootstrap_present && !h_base_options.silentScenario) {
        /* The waiting home window owns this result. Closing a fresh diagnostics
           window would report success even though no client was started. */
        if (h_base_options.elevatedClientSet) return HOST_EXIT_INCOMPLETE_RESTART;
        return h_script_address_diagnostics(NULL);
    }
    if (h_base_options.silentScenario && !h_base_options.listClients && !h_script_bootstrap_present && !h_script_test_input[0]) {
        if (!h_base_options.quiet) h_print(L"考试模式需要已签收协议的脚本授权。");
        return 1;
    }
    if (h_base_options.elevateOnStart && !h_base_options.listClients && !h_base_options.attachPortSet) {
        DWORD childCode = 1;
        if (!h_base_options.elevated && !cx_elevation_query(&elevated)) {
            if (!h_base_options.quiet) h_print(L"Cannot determine administrator token for elevate-on-start");
            return 1;
        }
        if (!elevated) {
            /* 脚本会话在这里还**没有**激活（票据未消费），可安全经命名管道交接后重启。 */
            argv = CommandLineToArgvW(GetCommandLineW(), &argc);
            if (!argv) { if (!h_base_options.quiet) h_print(L"Cannot preserve administrator restart arguments"); return 1; }
            ok = h_restart_elevated(h_restart_path, argc - 1, argv + 1, NULL,
                                    &childCode, h_main_error, HOST_ERROR_CAP);
            LocalFree(argv);
            if (!ok && !h_base_options.quiet) h_print(h_main_error);
            return (int)childCode;
        }
    }
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return 2;
    if (h_base_options.listClients && !h_base_options.attachPortSet) {
        /* Listing is read-only: never exchange a bootstrap ticket or start a lease. */
        ok = h_run(&h_base_options, h_main_error, HOST_ERROR_CAP);
    } else {
        CX_HOME_CONFIG *homeConfig = (CX_HOME_CONFIG *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*homeConfig));
        if (!homeConfig) { WSACleanup(); return 1; }
        cx_home_config_init(homeConfig);
        if (!h_base_options.silentScenario && (h_exam_test || h_script_bootstrap_present)) {
            homeConfig->examTestPage = TRUE; homeConfig->autoStartExam = TRUE;
            h_copy(homeConfig->diagnosticScriptInput, CX_HOME_ADAPTER_URL_CAP, h_script_test_input);
        }
        ok = TRUE;
        if (h_base_options.silentScenario && h_script_test_input[0])
            ok = cx_home_config_resolve_script(homeConfig, h_script_test_input, h_main_error, HOST_ERROR_CAP);
        SecureZeroMemory(h_script_test_input, sizeof(h_script_test_input));
        if (ok) {
            /* 静默场景（托管脚本）把激活推到客户端启动成功之后：740 提权重启与
               任何一种启动失败都不该消费一次性资格，也不该让票据变成不可转交。 */
            if (h_base_options.silentScenario) {
                h_script_session_pending = TRUE;
                h_script_session_config = homeConfig;
                h_script_session_options = &h_base_options;
            } else {
                ok = cx_home_config_apply_options(homeConfig, &h_base_options, h_main_error, HOST_ERROR_CAP);
                if (ok && h_script_bootstrap_present && !h_default_gui && !h_exam_test &&
                    (!cx_script_lease_current_grant(&homeConfig->verifiedExam) ||
                    !cx_grant_matches(&homeConfig->verifiedExam, homeConfig->adapterBaseUrl, homeConfig->apiKey, homeConfig->scriptIdentity))) {
                    h_error(h_main_error, HOST_ERROR_CAP, L"脚本未签发有效的短期访问令牌。");
                    ok = FALSE;
                }
                if (ok) ok = cx_home_config_apply_session(homeConfig, &h_base_options, h_main_error, HOST_ERROR_CAP);
            }
        }
        if (ok) {
            /* Home-driven runs (for example a non-silent script or an exam
               test) already hold a verified lease in homeConfig. Expose that
               same live grant to h_run only so its final audit upload can
               use it; pending sessions keep their existing activation flow. */
            if (!h_base_options.silentScenario) h_script_session_config = homeConfig;
            if (!homeHandoff && !h_base_options.silentScenario && (h_default_gui || h_exam_test)
                && !h_base_options.attachPortSet && !h_base_options.listClients)
                ok = cx_home_run(&h_base_options, homeConfig, h_home_exam, h_main_error, HOST_ERROR_CAP);
            else {
                ok = h_run(&h_base_options, h_main_error, HOST_ERROR_CAP);
                if (h_local_open_mode && h_report.stopReason && !lstrcmpA(h_report.stopReason, "no-client")) {
                    h_exit_code = 1;
                    ok = FALSE;
                    if (h_local_open_debug && !h_main_error[0]) h_print(L"未找到匹配的 CXExam.exe，客户端未启动。\r\n");
                }
                if (h_local_open_mode && !ok && !h_needs_elevation && !h_exit_code) h_exit_code = 4;
                if (homeHandoff && !h_exit_code && !ok && h_report.stopReason
                    && (!lstrcmpA(h_report.stopReason, "client-exit")
                        || !lstrcmpA(h_report.stopReason, "client-exit-before-endpoint"))) {
                    /* 本地测试是交互会话：客户端已启动后由用户主动关闭，
                       即使页面尚未完成 bundle ACK 或端点尚未就绪，也属于正常结束而不是管理员进程错误。 */
                    ok = TRUE;
                    h_main_error[0] = 0;
                }
                if (h_local_open_mode && h_local_open_debug && h_report.stopReason && !lstrcmpA(h_report.stopReason, "client-exit"))
                    h_print(L"客户端已退出。\r\n");
                if (ok && h_report.success && h_report.stopReason && !lstrcmpA(h_report.stopReason, "client-exit"))
                    (void)cx_script_lease_end(&homeConfig->verifiedExam);
            }
        } else if (!h_base_options.quiet) h_print(h_main_error);
        if (cx_script_lease_active() && h_needs_elevation) {
            h_needs_elevation = FALSE; ok = FALSE;
            h_error(h_main_error, HOST_ERROR_CAP, L"请以管理员权限重新运行脚本命令。");
        }
        if (cx_script_lease_active())
            (void)cx_script_lease_end(&homeConfig->verifiedExam);
        if (!ok && h_base_options.debugMode && !homeConfig->debugNoticeShown) {
            MessageBoxW(NULL,
                h_main_error[0] ? h_main_error : L"客户端启动未完成，原生宿主未返回具体错误原因。",
                L"超星学习助手 - 启动调试", MB_OK | MB_ICONERROR);
            homeConfig->debugNoticeShown = TRUE;
        }
        h_script_session_pending = FALSE;
        h_script_session_config = NULL;
        h_script_session_options = NULL;
        cx_script_lease_stop();
        cx_home_config_clear(homeConfig); HeapFree(GetProcessHeap(), 0, homeConfig);
    }
    WSACleanup();
    if (h_needs_elevation) {
        DWORD childCode = 1;
        argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (!argv) { if (!h_base_options.quiet) h_print(L"Cannot preserve administrator restart arguments"); return 1; }
        /* 票据还没被消费：经一次性命名管道把同一份启动配置交给提权子进程。 */
        if (h_local_open_mode && ((h_base_options.injectModeSet && h_base_options.injectMode[0])
            || (h_base_options.proxyTargetSet && h_base_options.proxyTarget[0]))) {
            int extra = 0, count = 0, j;
            WCHAR **extended;
            if (h_base_options.injectModeSet && h_base_options.injectMode[0]) extra += 2;
            if (h_base_options.proxyTargetSet && h_base_options.proxyTarget[0]) extra += 2;
            extended = (WCHAR **)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                (SIZE_T)(argc + extra) * sizeof(WCHAR *));
            if (!extended) { LocalFree(argv); if (!h_base_options.quiet) h_print(L"Cannot preserve administrator restart arguments"); return 1; }
            for (j = 1; j < argc; ++j) extended[count++] = argv[j];
            if (h_base_options.injectModeSet && h_base_options.injectMode[0]) {
                extended[count++] = (WCHAR *)L"--inject-mode"; extended[count++] = h_base_options.injectMode;
            }
            if (h_base_options.proxyTargetSet && h_base_options.proxyTarget[0]) {
                extended[count++] = (WCHAR *)L"--proxy-target"; extended[count++] = h_base_options.proxyTarget;
            }
            ok = h_restart_elevated(h_restart_path, count, extended, h_selected_path,
                                    &childCode, h_main_error, HOST_ERROR_CAP);
            HeapFree(GetProcessHeap(), 0, extended);
        } else {
            ok = h_restart_elevated(h_restart_path, argc - 1, argv + 1, h_selected_path,
                                    &childCode, h_main_error, HOST_ERROR_CAP);
        }
        LocalFree(argv);
        if (!ok && !h_base_options.quiet) h_print(h_main_error);
        return (int)childCode;
    }
    /* 任何退出路径（正常停止/错误停止）都要把改名后的自身交给看门狗删除；
       提权交接在上面已 return，由子实例继续负责。 */
    /* 暂存副本：退出时才改名并删除自身。启动期改名会让 UAC 提权重启找不到可执行的 .exe。 */
    if (!h_silent_parked[0] && h_base_options.stagedBoot && h_exe_path[0])
        cx_cleanup_detach_self(h_exe_path, h_silent_parked, CX_CLEANUP_PATH_CAP);
    /* 提权交接会产生两个实例，可能各自改名一次（s.exe.cxdel / s.exe.cxdel.cxdel）。
       收尾时把两种名字都交给看门狗，避免留下第二个改名文件。 */
    if (h_silent_parked[0]) {
        WCHAR parked2[CX_CLEANUP_PATH_CAP];
        if (h_copy(parked2, CX_CLEANUP_PATH_CAP, h_silent_parked) &&
            h_cat(parked2, CX_CLEANUP_PATH_CAP, L".cxdel") &&
            GetFileAttributesW(parked2) != INVALID_FILE_ATTRIBUTES) {
            cx_cleanup_release_self(parked2);
        }
    }
    if (h_silent_parked[0]) {
        cx_cleanup_release_self(h_silent_parked);
        h_silent_parked[0] = 0;
    }
    if (h_wipe_ready) {
        cx_wipe_stop(&h_wipe);
        if (h_wipe.lockReady) { DeleteCriticalSection(&h_wipe.lock); h_wipe.lockReady = FALSE; }
        h_wipe_ready = FALSE;
    }
    return h_exit_code ? h_exit_code : (ok ? 0 : 1);
}

void __stdcall WinMainCRTStartup(void) {
    ExitProcess((UINT)WinMain(GetModuleHandleW(NULL), NULL, NULL, SW_HIDE));
}


































































































































