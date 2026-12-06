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
/* 远程自毁指令（TiKuHelper 2026-12-06）：心跳应答带回字面 destroy:true
   时置位。宿主在轮询里读到 TRUE 即执行完整自毁链（先杀客户端、删痕迹、
   登记续删），不再询问 —— 确认动作发生在服务端。
   只在 HTTPS 心跳上生效：明文通道的销毁指令被整条忽略（见下）。 */
BOOL cx_script_lease_destroyed(void);
/* 明文（HTTP）心跳上收到、因而不执行的销毁指令。仅供诊断上报 ——
   它不参与任何本地动作，也不改变客户端运行状态。远程自毁要求 HTTPS。 */
BOOL cx_script_lease_destroy_ignored(void);
/* 销毁指令的独立唤醒事件（手工重置）。宿主在**任何**等待点（CDP 就绪之前、
   端点等待、窗口消息轮询）等它，从而不依赖 CDP 注入通道是否可用；为空时
   调用方应退化为普通 Sleep。 */
HANDLE cx_script_lease_destroy_event(void);
BOOL cx_script_lease_current_grant(const CX_OWNED_RUN_GRANT *grant);
void cx_script_lease_cancel(void);
/* Normal exit only. A matching grant is stopped locally even if its one
   best-effort end request fails. A different active grant is never touched. */
BOOL cx_script_lease_end(const CX_OWNED_RUN_GRANT *grant);
void cx_script_lease_stop(void);
#endif
