#ifndef CX_NATIVE_SCRIPT_LEASE_H
#define CX_NATIVE_SCRIPT_LEASE_H
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include "owned-script-authority.h"

/* Every credential is process memory only. Stop joins the bounded HTTP worker
   before clearing memory; the activation deadline is never renewed. */
BOOL cx_script_identity(WCHAR *out, DWORD cap);
BOOL cx_script_lease_start(const WCHAR *origin, const WCHAR *heartbeatUrl,
    const WCHAR *token, const WCHAR *identity, const WCHAR *expiresAt,
    WCHAR *error, DWORD errorCap);
BOOL cx_script_lease_valid(void);
BOOL cx_script_lease_active(void);
typedef enum CX_SCRIPT_LEASE_FAILURE {
    CX_LEASE_FAIL_NONE = 0,
    CX_LEASE_FAIL_DEADLINE_EXPIRED = 1,
    CX_LEASE_FAIL_HEARTBEAT_NETWORK = 2,
    CX_LEASE_FAIL_HEARTBEAT_HTTP = 3,
    CX_LEASE_FAIL_HEARTBEAT_INVALID = 4,
    CX_LEASE_FAIL_CANCELLED = 5
} CX_SCRIPT_LEASE_FAILURE;
/* 诊断用：返回最近一次脚本租约失效的原因枚举与 HTTP 状态码（无 URL/令牌）。 */
CX_SCRIPT_LEASE_FAILURE cx_script_lease_last_failure(DWORD *httpStatusOut);
/* 远程自毁指令（TiKuHelper 2026-12-06）：心跳应答带回字面 destroy:true
   时置位。指令严格属于发起请求的本次租约及其激活时固定的源：
   HTTPS 激活只认该 HTTPS 源；局域网明文仅作测试，且只认那次激活的
   精确协议、主机和端口。公网明文或无资格源的指令被整条忽略。
   宿主先隐藏助手自有面板，再执行完整自毁链，不再询问。 */
BOOL cx_script_lease_destroyed(void);
/* 无销毁资格的明文源上收到、因而不执行的销毁指令。仅供诊断上报 ——
   它不参与任何本地动作，也不改变客户端运行状态。 */
BOOL cx_script_lease_destroy_ignored(void);
/* 销毁指令的独立唤醒事件（手工重置）。宿主在**任何**等待点（CDP 就绪之前、
   端点等待、窗口消息轮询）等它，从而不依赖 CDP 注入通道是否可用；为空时
   调用方应退化为普通 Sleep。 */
HANDLE cx_script_lease_destroy_event(void);
BOOL cx_script_lease_current_grant(const CX_OWNED_RUN_GRANT *grant);
/* 可选：配置服务端在激活响应中通告的 UDP 快速释放端口（仅发零明文凭据的 CXEND1 证明）。 */
void cx_script_lease_set_udp_end_port(USHORT port);
void cx_script_lease_cancel(void);
/* Normal exit only. A matching grant is stopped locally even if its one
   best-effort end request fails. A different active grant is never touched. */
BOOL cx_script_lease_end(const CX_OWNED_RUN_GRANT *grant);
/* 崩溃/外部终止信号兜底：无锁优先发送预解析的 UDP CXEND1 快速销毁包，再尽力发短超时 HTTPS /end。 */
void cx_script_lease_end_emergency(void);
void cx_script_lease_stop(void);
#endif
