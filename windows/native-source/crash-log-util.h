#ifndef CX_CRASH_LOG_UTIL_H
#define CX_CRASH_LOG_UTIL_H

/* 共享中文诊断日志与崩溃退出码解析辅助（纯 Win32 / 零 CRT 依赖，兼容 /NODEFAULTLIB）。
   所有输出均严格脱敏：仅包含固定中文标签、数值退出码/异常码、模块基名与 RVA，
   绝不包含用户本地目录路径、URL 查询串、令牌、密钥或页面正文。 */

#include <windows.h>

typedef LONG (WINAPI *CX_RTL_GET_VERSION_FN)(OSVERSIONINFOW *);

static const char *cx_log_level_zh(const char *level) {
    if (!level || !level[0]) return "信息";
    if (!lstrcmpA(level, "info") || !lstrcmpA(level, "信息")) return "信息";
    if (!lstrcmpA(level, "warn") || !lstrcmpA(level, "警告")) return "警告";
    if (!lstrcmpA(level, "error") || !lstrcmpA(level, "错误")) return "错误";
    return level;
}

static const char *cx_log_event_zh(const char *event) {
    if (!event || !event[0]) return "运行";
    if (!lstrcmpA(event, "start")) return "启动";
    if (!lstrcmpA(event, "config")) return "配置";
    if (!lstrcmpA(event, "launch")) return "拉起客户端";
    if (!lstrcmpA(event, "endpoint") || !lstrcmpA(event, "endpoint-probe")) return "调试端点";
    if (!lstrcmpA(event, "session")) return "页面会话";
    if (!lstrcmpA(event, "bootstrap")) return "引导注入";
    if (!lstrcmpA(event, "bundle")) return "功能注入";
    if (!lstrcmpA(event, "inject")) return "注入校验";
    if (!lstrcmpA(event, "hotkey")) return "快捷键";
    if (!lstrcmpA(event, "panel")) return "悬浮面板";
    if (!lstrcmpA(event, "nav")) return "页面跳转";
    if (!lstrcmpA(event, "page")) return "页面运行";
    if (!lstrcmpA(event, "runtime")) return "运行环境";
    if (!lstrcmpA(event, "search")) return "搜题答题";
    if (!lstrcmpA(event, "crash")) return "进程崩溃";
    if (!lstrcmpA(event, "client-exit")) return "客户端退出";
    if (!lstrcmpA(event, "proxy")) return "代理钩子";
    if (!lstrcmpA(event, "script")) return "脚本会话";
    if (!lstrcmpA(event, "silent")) return "静默监控";
    if (!lstrcmpA(event, "self-destruct")) return "自毁清理";
    if (!lstrcmpA(event, "cleanup")) return "痕迹清理";
    if (!lstrcmpA(event, "delete-suspend")) return "启动清理";
    if (!lstrcmpA(event, "run-history")) return "运行历史";
    if (!lstrcmpA(event, "elevation")) return "管理员提权";
    if (!lstrcmpA(event, "dpi")) return "缩放兼容";
    if (!lstrcmpA(event, "scan") || !lstrcmpA(event, "scan-cache")) return "客户端扫描";
    if (!lstrcmpA(event, "diagnostics")) return "渲染诊断";
    if (!lstrcmpA(event, "report")) return "日志上报";
    if (!lstrcmpA(event, "summary")) return "运行汇总";
    if (!lstrcmpA(event, "stop")) return "结束";
    if (!lstrcmpA(event, "audit")) return "日志文件";
    if (!lstrcmpA(event, "browser")) return "浏览器会话";
    if (!lstrcmpA(event, "channel")) return "授权通道";
    if (!lstrcmpA(event, "console")) return "控制台";
    if (!lstrcmpA(event, "browser-log")) return "内核日志";
    if (!lstrcmpA(event, "debug")) return "调试";
    return event;
}

static const char *cx_log_exit_code_zh(DWORD code) {
    switch (code) {
        case 0x00000000UL: return "正常退出";
        case 0x00000001UL: return "异常退出(退出码1)";
        case 0x00000002UL: return "异常终止(退出码2)";
        case 0x00000003UL: return "操作已取消或被终止(退出码3)";
        case 0x00000103UL: return "仍在运行(STILL_ACTIVE)";
        case 0x000004C7UL: return "用户取消或宿主主动终止(ERROR_CANCELLED)";
        case 0x40000015UL: return "进程致命中止(STATUS_FATAL_APP_EXIT)";
        case 0x40010004UL: return "被调试器终止";
        case 0x80000003UL: return "触发断点异常(STATUS_BREAKPOINT，常见于CEF/Chromium断言失败或CHECK崩溃)";
        case 0x80000004UL: return "单步异常(STATUS_SINGLE_STEP)";
        case 0xC0000005UL: return "访问违例崩溃(STATUS_ACCESS_VIOLATION/非法内存读写)";
        case 0xC0000006UL: return "页错误崩溃(STATUS_IN_PAGE_ERROR)";
        case 0xC0000008UL: return "无效句柄异常(STATUS_INVALID_HANDLE)";
        case 0xC000001DUL: return "非法指令崩溃(STATUS_ILLEGAL_INSTRUCTION)";
        case 0xC0000025UL: return "不可继续异常(STATUS_NONCONTINUABLE_EXCEPTION)";
        case 0xC000008CUL: return "数组越界崩溃(STATUS_ARRAY_BOUNDS_EXCEEDED)";
        case 0xC0000094UL: return "整数除零崩溃(STATUS_INTEGER_DIVIDE_BY_ZERO)";
        case 0xC0000096UL: return "特权指令异常(STATUS_PRIVILEGED_INSTRUCTION)";
        case 0xC00000FDUL: return "栈溢出崩溃(STATUS_STACK_OVERFLOW)";
        case 0xC0000135UL: return "缺少依赖DLL(STATUS_DLL_NOT_FOUND)";
        case 0xC0000139UL: return "缺少DLL导出函数(STATUS_ENTRYPOINT_NOT_FOUND)";
        case 0xC000013AUL: return "被控制台关闭或Ctrl+C终止(STATUS_CONTROL_C_EXIT)";
        case 0xC0000142UL: return "DLL初始化失败(STATUS_DLL_INIT_FAILED，常见于代理DLL或安全软件拦截)";
        case 0xC0000374UL: return "堆内存损坏崩溃(STATUS_HEAP_CORRUPTION)";
        case 0xC0000409UL: return "栈缓冲溢出或快速失败崩溃(STATUS_STACK_BUFFER_OVERRUN/FAST_FAIL)";
        case 0xC0000417UL: return "无效CRT参数崩溃(STATUS_INVALID_CRUNTIME_PARAMETER)";
        case 0xC0000602UL: return "未处理快速失败崩溃(STATUS_FAIL_FAST_EXCEPTION)";
        case 0xE0000008UL: return "Chromium内存不足崩溃(OOM)";
        case 0xE0434352UL: return ".NET未捕获异常崩溃";
        case 0xE06D7363UL: return "C++未捕获异常崩溃";
        default:
            if (code >= 0xC0000000UL) return "Windows严重异常崩溃(NTSTATUS错误)";
            if (code >= 0x80000000UL) return "系统警告或异常终止";
            return "非零异常退出码";
    }
}

static BOOL cx_log_exit_code_is_crash(DWORD code) {
    return code != 0 && code != STILL_ACTIVE && code != ERROR_CANCELLED;
}

static const char *cx_log_stop_reason_zh(const char *reason) {
    if (!reason || !reason[0]) return "未知原因";
    if (!lstrcmpA(reason, "client-exit")) return "托管考试客户端已退出";
    if (!lstrcmpA(reason, "client-exit-before-endpoint")) return "客户端在调试端点就绪前即退出(疑似启动闪退)";
    if (!lstrcmpA(reason, "endpoint-unavailable")) return "调试端点超时未就绪";
    if (!lstrcmpA(reason, "duration")) return "达到指定运行时长";
    if (!lstrcmpA(reason, "duration-before-endpoint")) return "未等到调试端点就绪即到达运行时长";
    if (!lstrcmpA(reason, "browser-mismatch")) return "调试端点浏览器版本不匹配";
    if (!lstrcmpA(reason, "remote-destruct")) return "收到服务端远程自毁指令";
    if (!lstrcmpA(reason, "self-destruct")) return "已触发本地自毁清理";
    if (!lstrcmpA(reason, "self-destruct-shutdown")) return "系统关机/注销触发自毁清理";
    if (!lstrcmpA(reason, "elevation-requested")) return "等待管理员权限(UAC)重启交接";
    if (!lstrcmpA(reason, "inject-proxy-hook-failed")) return "DLL代理未能成功拦截cef_initialize";
    if (!lstrcmpA(reason, "inject-proxy-carrier-absent")) return "代理载体DLL未被客户端加载";
    if (!lstrcmpA(reason, "inject-proxy-install-failed")) return "代理DLL临时安装失败";
    if (!lstrcmpA(reason, "inject-bundle-unconfirmed")) return "页面哨兵明确否认业务脚本运行";
    if (!lstrcmpA(reason, "client-already-running")) return "检测到客户端已在运行";
    if (!lstrcmpA(reason, "launch-failed")) return "拉起客户端进程失败";
    if (!lstrcmpA(reason, "discovery-failed")) return "查找本机客户端失败";
    if (!lstrcmpA(reason, "selection-failed")) return "选择本机客户端失败";
    if (!lstrcmpA(reason, "assets-failed")) return "加载内置注入资源失败";
    if (!lstrcmpA(reason, "script-preflight-failed")) return "脚本会话预检未通过";
    if (!lstrcmpA(reason, "script-activation-failed")) return "脚本会话激活失败";
    if (!lstrcmpA(reason, "script-lease-lost")) return "脚本租约或心跳失效导致宿主主动终止";
    if (!lstrcmpA(reason, "cancelled")) return "用户取消操作";
    if (!lstrcmpA(reason, "no-client")) return "未找到可用的考试客户端";
    if (!lstrcmpA(reason, "list-clients")) return "仅列出客户端候选列表";
    if (!lstrcmpA(reason, "staged-handoff")) return "暂存副本交接完成";
    return reason;
}

static const char *cx_log_endpoint_reason_zh(const char *name) {
    if (!name || !name[0]) return "未开始";
    if (!lstrcmpA(name, "ready")) return "已就绪";
    if (!lstrcmpA(name, "no-listener")) return "调试端口暂无监听（客户端尚未开放或已关闭）";
    if (!lstrcmpA(name, "listener-not-owned")) return "端口监听进程不属于本次启动的客户端";
    if (!lstrcmpA(name, "listener-query-failed")) return "查询本机端口监听表失败";
    if (!lstrcmpA(name, "listener-binding-rejected")) return "调试端口未独占绑定在127.0.0.1";
    if (!lstrcmpA(name, "http-failed")) return "请求/json/version接口失败或超时";
    if (!lstrcmpA(name, "invalid-version")) return "版本接口响应无效";
    if (!lstrcmpA(name, "browser-mismatch")) return "浏览器标识与预期不符";
    return name;
}

static const char *cx_log_lease_failure_zh(DWORD reason) {
    switch (reason) {
        case 1: return "脚本租约有效期已届满";
        case 2: return "心跳网络请求失败或超时";
        case 3: return "心跳接口返回异常HTTP状态(令牌失效/被撤销/服务端异常)";
        case 4: return "心跳响应格式无效或已过期";
        case 5: return "脚本租约被本地主动取消";
        default: return "租约校验未通过";
    }
}

typedef struct CX_PROCESS_MEM_COUNTERS {
    DWORD cb;
    DWORD PageFaultCount;
    SIZE_T PeakWorkingSetSize;
    SIZE_T WorkingSetSize;
    SIZE_T QuotaPeakPagedPoolUsage;
    SIZE_T QuotaPagedPoolUsage;
    SIZE_T QuotaPeakNonPagedPoolUsage;
    SIZE_T QuotaNonPagedPoolUsage;
    SIZE_T PagefileUsage;
    SIZE_T PeakPagefileUsage;
} CX_PROCESS_MEM_COUNTERS;
typedef BOOL (WINAPI *CX_K32_GET_MEM_INFO_FN)(HANDLE, CX_PROCESS_MEM_COUNTERS *, DWORD);

/* 采样目标进程句柄数与工作集内存(MB)，零额外导入库依赖。 */
static void cx_log_process_metrics(HANDLE process, DWORD *handlesOut, DWORD *wsMbOut) {
    DWORD handles = 0;
    HMODULE k32;
    CX_K32_GET_MEM_INFO_FN fn;
    CX_PROCESS_MEM_COUNTERS pmc;
    if (handlesOut) *handlesOut = 0;
    if (wsMbOut) *wsMbOut = 0;
    if (!process) return;
    if (handlesOut && GetProcessHandleCount(process, &handles)) *handlesOut = handles;
    if (wsMbOut) {
        k32 = GetModuleHandleW(L"kernel32.dll");
        fn = k32 ? (CX_K32_GET_MEM_INFO_FN)(void *)GetProcAddress(k32, "K32GetProcessMemoryInfo") : NULL;
        if (fn) {
            ZeroMemory(&pmc, sizeof(pmc));
            pmc.cb = sizeof(pmc);
            if (fn(process, &pmc, sizeof(pmc))) {
                *wsMbOut = (DWORD)(pmc.WorkingSetSize / (1024UL * 1024UL));
            }
        }
    }
}

static void cx_log_os_version_utf8(char *out, DWORD cap) {
    HMODULE ntdll;
    CX_RTL_GET_VERSION_FN fn;
    OSVERSIONINFOW info;
    if (!out || !cap) return;
    lstrcpynA(out, "Windows", (int)cap);
    ntdll = GetModuleHandleW(L"ntdll.dll");
    fn = ntdll ? (CX_RTL_GET_VERSION_FN)GetProcAddress(ntdll, "RtlGetVersion") : NULL;
    if (!fn) return;
    ZeroMemory(&info, sizeof(info));
    info.dwOSVersionInfoSize = sizeof(info);
    if (fn(&info) == 0 && cap >= 48) {
        wsprintfA(out, "Windows %lu.%lu.%lu",
                  (unsigned long)info.dwMajorVersion,
                  (unsigned long)info.dwMinorVersion,
                  (unsigned long)info.dwBuildNumber);
    }
}

/* 仅用于启动诊断日志查询当前进程是否具备管理员权限，不经由提权决策入口 cx_elevation_query。 */
static BOOL cx_log_process_is_elevated(void) {
    HANDLE token = NULL;
    TOKEN_ELEVATION info;
    DWORD size = 0;
    BOOL elevated = FALSE;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return FALSE;
    ZeroMemory(&info, sizeof(info));
    if (GetTokenInformation(token, TokenElevation, &info, sizeof(info), &size)) {
        elevated = info.TokenIsElevated != 0;
    }
    CloseHandle(token);
    return elevated;
}

/* 提取异常地址所属模块的纯文件名（绝不输出含用户名的本地路径）和 RVA 偏移。 */
static void cx_log_module_from_addr(PVOID addr, char *nameOut, DWORD nameCap, DWORD *rvaOut) {
    HMODULE mod = NULL;
    WCHAR path[MAX_PATH];
    DWORD len, baseStart = 0, i;
    int converted;
    if (nameOut && nameCap) lstrcpynA(nameOut, "未知模块", (int)nameCap);
    if (rvaOut) *rvaOut = 0;
    if (!addr || !nameOut || nameCap < 16) return;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCWSTR)addr, &mod) || !mod) return;
    if (rvaOut) *rvaOut = (DWORD)((ULONG_PTR)addr - (ULONG_PTR)mod);
    len = GetModuleFileNameW(mod, path, MAX_PATH);
    if (!len || len >= MAX_PATH) return;
    for (i = 0; i < len; ++i) {
        if (path[i] == L'\\' || path[i] == L'/') baseStart = i + 1;
    }
    converted = WideCharToMultiByte(CP_UTF8, 0, path + baseStart, -1, nameOut, (int)nameCap, NULL, NULL);
    if (converted <= 0) lstrcpynA(nameOut, "未知模块", (int)nameCap);
}

/* 按字节上限安全截断 UTF-8 字符串，避免截断多字节汉字产生非法 UTF-8 序列。 */
static void cx_log_copy_utf8_trunc(char *dst, DWORD cap, const char *src) {
    DWORD n = 0;
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = 0; return; }
    while (src[n] && n + 1 < cap) ++n;
    if (src[n]) {
        while (n > 0 && ((unsigned char)src[n] & 0xC0u) == 0x80u) --n;
    }
    if (n > 0) CopyMemory(dst, src, n);
    dst[n] = 0;
}

/* 将有界宽字符技术错误转换为单行脱敏 UTF-8（屏蔽潜在查询串与控制字符）。 */
static void cx_log_sanitize_wide(const WCHAR *src, char *dst, DWORD cap) {
    int n;
    DWORD i;
    if (!dst || !cap) return;
    dst[0] = 0;
    if (!src || !src[0]) return;
    n = WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, (int)cap, NULL, NULL);
    if (n <= 0) {
        dst[0] = 0;
        return;
    }
    dst[cap - 1] = 0;
    for (i = 0; dst[i]; ++i) {
        BYTE c = (BYTE)dst[i];
        if (c == '?' || c == '#') {
            dst[i] = 0;
            break;
        }
        if (c < 32 || c == 127) dst[i] = ' ';
    }
}

/* 调试模式专用：将宽字符完整转为单行 UTF-8，不截断查询串与锚点，仅规范控制字符。 */
static void cx_log_wide_to_utf8_raw(const WCHAR *src, char *dst, DWORD cap) {
    int n;
    DWORD i;
    if (!dst || !cap) return;
    dst[0] = 0;
    if (!src || !src[0]) return;
    n = WideCharToMultiByte(CP_UTF8, 0, src, -1, dst, (int)cap, NULL, NULL);
    if (n <= 0) {
        dst[0] = 0;
        return;
    }
    dst[cap - 1] = 0;
    for (i = 0; dst[i]; ++i) {
        BYTE c = (BYTE)dst[i];
        if (c < 32 || c == 127) dst[i] = ' ';
    }
}

/* 白名单 JS 错误类型校验（仅返回固定枚举名，绝不透传原始错误消息）。 */
static const char *cx_log_error_type_safe(const char *raw) {
    static const char * const allowed[] = {
        "Error", "TypeError", "ReferenceError", "SyntaxError", "RangeError",
        "URIError", "EvalError", "AggregateError", "DOMException", "AbortError",
        "NetworkError", "SecurityError", "QuotaExceededError", "DataCloneError",
        "TimeoutError", "NotAllowedError", "InvalidStateError", "UnknownError"
    };
    DWORD i;
    if (!raw || !raw[0]) return NULL;
    for (i = 0; i < (DWORD)(sizeof(allowed) / sizeof(allowed[0])); ++i) {
        if (!lstrcmpA(raw, allowed[i])) return allowed[i];
    }
    return NULL;
}

/* 仅允许本客户端自身注入脚本的精确基名（拒绝任何域名、路径、查询串、锚点或网页第三方脚本）。 */
static const char *cx_log_own_script_name(const char *url) {
    if (!url || !url[0]) return NULL;
    if (!lstrcmpA(url, "chaoxing-plus.windows.js")) return "chaoxing-plus.windows.js";
    if (!lstrcmpA(url, "windows-bootstrap.js")) return "windows-bootstrap.js";
    if (!lstrcmpA(url, "trampoline.js")) return "trampoline.js";
    return NULL;
}

static BOOL cx_log_is_fn_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
        || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '$';
}

/* 清洗单个函数名（仅保留 [A-Za-z0-9_.$]{1,40}，过滤匿名或任意含空格/特殊字符的文本）。 */
static BOOL cx_log_sanitize_fn_name(const char *raw, char *out, DWORD cap) {
    DWORD i = 0;
    if (!out || cap < 2) return FALSE;
    out[0] = 0;
    if (!raw || !raw[0]) return FALSE;
    while (raw[i]) {
        if (i >= 40 || i + 1 >= cap || !cx_log_is_fn_char(raw[i])) {
            out[0] = 0;
            return FALSE;
        }
        out[i] = raw[i];
        ++i;
    }
    out[i] = 0;
    return i > 0;
}

/* 严格复核来自页面的脱敏自身脚本调用帧字符串：
   格式必须为最多 6 帧，用 " <- " 连接，每帧为 [fn@]ownScript:line:col，
   其中 ownScript 必须精确命中 cx_log_own_script_name，行列号均为 1~6 位十进制数字。 */
static BOOL cx_log_sanitize_stack_frames(const char *raw, char *out, DWORD cap) {
    const char *p = raw;
    DWORD outAt = 0, frames = 0;
    if (!out || cap < 16) return FALSE;
    out[0] = 0;
    if (!raw || !raw[0]) return FALSE;
    while (*p && frames < 6) {
        const char *segStart = p, *segEnd = p, *atPos = NULL, *colon1 = NULL, *colon2 = NULL, *q;
        char fnBuf[44], scriptBuf[40], lineBuf[8], colBuf[8], frameBuf[112];
        const char *ownScript;
        DWORD len, lineLen, colLen, fLen;
        while (*segEnd && !(segEnd[0] == ' ' && segEnd[1] == '<' && segEnd[2] == '-' && segEnd[3] == ' ')) ++segEnd;
        for (q = segStart; q < segEnd; ++q) {
            if (*q == '@' && !atPos) atPos = q;
            else if (*q == ':') {
                if (!colon1) colon1 = q;
                else if (!colon2) colon2 = q;
                else return (out[0] = 0), FALSE;
            }
        }
        if (!colon1 || !colon2 || colon1 >= colon2) return (out[0] = 0), FALSE;
        fnBuf[0] = 0;
        if (atPos) {
            DWORD fnLen;
            if (atPos >= colon1 || atPos == segStart) return (out[0] = 0), FALSE;
            fnLen = (DWORD)(atPos - segStart);
            if (fnLen >= sizeof(fnBuf)) return (out[0] = 0), FALSE;
            CopyMemory(fnBuf, segStart, fnLen);
            fnBuf[fnLen] = 0;
            if (!cx_log_sanitize_fn_name(fnBuf, fnBuf, sizeof(fnBuf))) return (out[0] = 0), FALSE;
        }
        {
            const char *sStart = atPos ? (atPos + 1) : segStart;
            len = (DWORD)(colon1 - sStart);
            if (len == 0 || len >= sizeof(scriptBuf)) return (out[0] = 0), FALSE;
            CopyMemory(scriptBuf, sStart, len);
            scriptBuf[len] = 0;
            ownScript = cx_log_own_script_name(scriptBuf);
            if (!ownScript) return (out[0] = 0), FALSE;
        }
        lineLen = (DWORD)(colon2 - (colon1 + 1));
        colLen = (DWORD)(segEnd - (colon2 + 1));
        if (lineLen == 0 || lineLen > 6 || colLen == 0 || colLen > 6) return (out[0] = 0), FALSE;
        for (q = colon1 + 1; q < colon2; ++q) if (*q < '0' || *q > '9') return (out[0] = 0), FALSE;
        for (q = colon2 + 1; q < segEnd; ++q) if (*q < '0' || *q > '9') return (out[0] = 0), FALSE;
        CopyMemory(lineBuf, colon1 + 1, lineLen); lineBuf[lineLen] = 0;
        CopyMemory(colBuf, colon2 + 1, colLen); colBuf[colLen] = 0;
        if (fnBuf[0]) wsprintfA(frameBuf, "%s@%s:%s:%s", fnBuf, ownScript, lineBuf, colBuf);
        else wsprintfA(frameBuf, "%s:%s:%s", ownScript, lineBuf, colBuf);
        fLen = (DWORD)lstrlenA(frameBuf);
        if (frames > 0) {
            if (outAt + 4 + fLen + 1 > cap) break;
            CopyMemory(out + outAt, " <- ", 4);
            outAt += 4;
        } else {
            if (outAt + fLen + 1 > cap) return (out[0] = 0), FALSE;
        }
        CopyMemory(out + outAt, frameBuf, fLen);
        outAt += fLen;
        out[outAt] = 0;
        ++frames;
        if (segEnd[0] == ' ' && segEnd[1] == '<' && segEnd[2] == '-' && segEnd[3] == ' ') p = segEnd + 4;
        else p = segEnd;
    }
    return frames > 0;
}

#endif
