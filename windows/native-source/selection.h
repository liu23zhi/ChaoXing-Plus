#ifndef CX_NATIVE_SELECTION_H
#define CX_NATIVE_SELECTION_H

#include "discovery.h"

typedef enum CX_SELECTION_STATUS {
    CX_SELECTION_ERROR = -1,
    CX_SELECTION_CANCELLED = 0,
    CX_SELECTION_SELECTED = 1,
    CX_SELECTION_SCAN_ALL = 2
} CX_SELECTION_STATUS;

/* 注入方式不可用的原因位：选择窗口用它显示灰化理由，测试也据此断言。 */
#define CX_SELECTION_REASON_PORT_PACKED 0x1u
#define CX_SELECTION_REASON_PROXY_ARCH 0x2u
#define CX_SELECTION_REASON_PROXY_WRITABLE 0x4u
#define CX_SELECTION_REASON_PROXY_NO_IMPORT 0x8u
#define CX_SELECTION_REASON_PROXY_NO_DLL 0x10u

typedef struct CX_SELECTION_PROBE {
    DWORD itemCount;
    LONG selectedIndex;
    BOOL browseAvailable;
    BOOL scanAllAvailable;
    BOOL unicodeWindow;
    BOOL titleMatches;
    BOOL classIconsMatch;
    BOOL windowIconsMatch;
    BOOL noticeShown;
    BOOL statusControlPresent;
    DWORD statusReasons;
    DWORD layoutScale;
    BOOL titlePresent;
    BOOL titleBold;
    BOOL buttonsThemed;
    BOOL staticUsesWindowBrush;
    DWORD injectOptionCount;
    LONG injectSelectedIndex;
    LONG injectComboWidth;
    LONG injectComboHeight;
    DWORD carrierOptionCount;
    LONG carrierSelectedIndex;
    BOOL carrierAutoPresent;
    /** 自动注入方式下"代理载体"只剩自动项。 */
    BOOL carrierAutoOnly;
    /** 切到显式 dll-proxy 时载体下拉的项数（应大于 carrierOptionCount）。 */
    DWORD carrierOptionCountForProxy;
    /** 切到端口命令行（cdp-port）时载体下拉的项数（应等于 carrierOptionCount，只有自动项）。 */
    DWORD carrierOptionCountForCdpPort;
    /** 端口命令行下代理载体下拉是否可用（应为 FALSE）。 */
    BOOL carrierEnabledForCdpPort;
    /** 端口命令行下回传的载体是否为 auto（应为 TRUE）。 */
    BOOL carrierForCdpPort;
    /** 原因提示行当前是否可见（默认关闭，需要 --show-inject-reasons）。 */
    BOOL statusShown;
} CX_SELECTION_PROBE;

/* `notice` is an optional first-line message (for example "全盘扫描已取消");
   NULL shows the default heading. */
CX_SELECTION_STATUS cx_select_client(const CX_DISCOVERY_RESULT *candidates,
                                     BOOL hostIs32Bit,
                                     const WCHAR *notice,
                                     BOOL explainReasons,
                                     WCHAR *out, DWORD outCap,
                                     WCHAR *error, DWORD errorCap);

/* Plain Windows file selection. Only returns a verified path or a UI action. */
BOOL cx_selection_local_drive(const WCHAR *path);
CX_SELECTION_STATUS cx_select_local_client(const CX_DISCOVERY_RESULT *candidates,
                                           BOOL hostIs32Bit, const WCHAR *notice,
                                           WCHAR *out, DWORD outCap,
                                           WCHAR *error, DWORD errorCap);

/* 选择窗口里用户挑的注入方式：auto / cdp-port / dll-proxy。 */
const WCHAR *cx_selection_inject_mode(void);
const WCHAR *cx_selection_proxy_carrier(void);

/* 宿主可用的代理载体目录（不含自动项与 .dll 后缀），供其它客户端选择界面复用。
   返回的字符串由选择模块持有，调用方不得修改或释放。 */
DWORD cx_selection_carrier_count(void);
const WCHAR *cx_selection_carrier_name(DWORD index);

/* 按客户端 PE 判定注入方式可用性：injectDisabledMask 位 1=cdp-port、位 2=dll-proxy，
   carrierDisabledMask 位 0 保留给"自动"，位 i+1 对应第 i 个代理载体。
   reasons 返回 CX_SELECTION_REASON_* 组合。默认由选择窗口调用，测试也直接调用。 */
BOOL cx_selection_client_caps(const WCHAR *clientPath, DWORD *injectDisabledMask,
                              DWORD *carrierDisabledMask, DWORD *reasons);
/* 把不可用原因位翻成界面文案；多项用全角分号连接，全部可用时返回空串。 */
void cx_selection_reason_text(DWORD reasons, WCHAR *out, DWORD cap);
/* 0=asInvoker/no manifest, 1=highestAvailable, 2=requireAdministrator. */
int cx_selection_client_execution_level(const WCHAR *clientPath);
/* TRUE only when this process is not elevated and the client manifest will
   cause a UAC restart that is allowed by the host (--no-elevate disables it). */
BOOL cx_selection_client_will_elevate(const WCHAR *clientPath);
void cx_selection_allow_elevation(BOOL allowed);

/* Creates the same controls without showing a window or opening a file dialog. */
BOOL cx_selection_probe(const CX_DISCOVERY_RESULT *candidates,
                         BOOL hostIs32Bit,
                         const WCHAR *notice,
                         BOOL explainReasons,
                         CX_SELECTION_PROBE *probe,
                         WCHAR *error, DWORD errorCap);

/* Full-scan progress window. It runs on its own thread so the host can keep
   recursing on the scan thread while the window shows directory/candidate
   counters and reports a user cancellation through the discovery hooks.
   The window class name is stable for automation probes. */
#define CX_SCAN_PROGRESS_CLASS L"CXPlusNativeScanProgress"
#define CX_SCAN_PROGRESS_CANCEL_ID 1201
typedef struct CX_SCAN_PROGRESS CX_SCAN_PROGRESS;

BOOL cx_scan_progress_begin(CX_SCAN_PROGRESS **progress, WCHAR *error, DWORD errorCap);
void cx_scan_progress_bind(CX_DISCOVERY_OPTIONS *scan, CX_SCAN_PROGRESS *progress);
/* Closes the progress window and joins its thread. TRUE means the user
   cancelled the scan (button, window close or test auto-cancel timer). */
BOOL cx_scan_progress_end(CX_SCAN_PROGRESS *progress, WCHAR *error, DWORD errorCap);

#endif


