/* Private adapter: the session model schedules tasks; only this layer performs I/O. */
static DWORD h_io_budget(DWORD maximum) {
    if (h_duration) {
        DWORD elapsed = GetTickCount() - h_started;
        DWORD remaining = elapsed < h_duration ? h_duration - elapsed : 0;
        if (remaining < maximum) maximum = remaining;
    }
    return maximum;
}

static BOOL h_ui_panel_enabled(const CX_OPTIONS *options) {
    DWORD length;
    const char *json = h_config_json(&length);
    int key;
    if (!json) return options->panelEnabled;
    if (jparse(json, (int)length, h_ui_tokens, HOST_REPLY_TOKENS) < 1) return FALSE;
    key = jkey(json, h_ui_tokens, 0, "common.settings.windows-panel-enabled");
    return key < 0 ? options->panelEnabled : (h_ui_tokens[key].type != '"' && jeq(json, h_ui_tokens, key, "true"));
}

static BOOL h_ui_text(DWORD *at, const char *text) {
    return h_append_bytes(h_ui_expression, HOST_UI_EXPRESSION_CAP, at, text, (DWORD)h_len(text));
}

/* This runs only between session tasks. Event callbacks only change memory. */
static void h_ui_send(H_NATIVE_PAGE *page, const CX_OPTIONS *options) {
    WCHAR error[256];
    DWORD at = 0, i, sequence, epoch, timeout;
    char number[16];
    BOOL ok = FALSE;
    if (!h_ui_active || !page->uiReady || !page->state || !page->ws) return;
    if (!h_ui_panel_enabled(options)) { page->uiDelivered = 0; return; }
    if (!cx_session_can_sync_config(page->state, page->uiContext)) { h_ui_reset_document(page); return; }
    if (page->uiDelivered == h_ui_sequence || (page->uiRetryAt && (LONG)(GetTickCount() - page->uiRetryAt) < 0)) return;
    sequence = h_ui_sequence; epoch = page->uiEpoch;
    if (!h_ui_text(&at, "(function(){if(window.self!==window.top)return false;var h=window.__CX_WIN_HOST__;if(!h||h.instance!==")) goto done;
    if (!h_json_quote(h_ui_expression, HOST_UI_EXPRESSION_CAP, &at, h_instance, (DWORD)h_len(h_instance))) goto done;
    if (!h_ui_text(&at, "||typeof h.setDiagnostics!=='function')return false;return h.setDiagnostics({source:'chaoxing-plus-windows-host',instance:")) goto done;
    if (!h_json_quote(h_ui_expression, HOST_UI_EXPRESSION_CAP, &at, h_instance, (DWORD)h_len(h_instance))) goto done;
    if (!h_ui_text(&at, ",entries:[")) goto done;
    for (i = 0; i < h_ui_count; ++i) {
        const H_UI_ENTRY *entry = &h_ui_entries[(h_ui_head + i) % HOST_UI_HISTORY_CAP];
        if (i && !h_ui_text(&at, ",")) goto done;
        h_decimal(number, entry->sequence);
        if (!h_ui_text(&at, "{sequence:") || !h_ui_text(&at, number)) goto done;
        h_decimal(number, entry->elapsed);
        if (!h_ui_text(&at, ",elapsedMs:") || !h_ui_text(&at, number)
            || !h_ui_text(&at, ",level:'") || !h_ui_text(&at, entry->level)
            || !h_ui_text(&at, "',code:'") || !h_ui_text(&at, entry->code) || !h_ui_text(&at, "'}")) goto done;
    }
    if (!h_ui_text(&at, "]})===true;})()")) goto done;
    timeout = h_command_timeout;
    if (h_command_timeout > 1000) h_command_timeout = 1000;
    h_current_context = page->uiContext; h_ui_epoch = epoch; h_ui_sending = TRUE;
    ok = h_send_eval_checked(page->ws, page->nextId++, h_ui_expression, at, TRUE, error, 256);
    h_ui_sending = FALSE; h_current_context = 0; h_command_timeout = timeout;
    if (ok && page->uiReady && page->uiEpoch == epoch
        && cx_session_can_sync_config(page->state, page->uiContext)) page->uiDelivered = sequence;
done:
    page->uiRetryAt = GetTickCount() + (ok ? 250 : 2000);
}

static BOOL h_http_get(USHORT port, const char *path, DWORD maximum,
                       char **body, DWORD *length, WCHAR *error, DWORD errorCap) {
    DWORD budget = h_io_budget(maximum < 5000 ? maximum : 5000);
    BOOL ok;
    if (!budget || !h_operation_active()) {
        h_error(error, errorCap, L"HTTP operation cancelled at its deadline"); return FALSE;
    }
    ok = net_http_get_timeout(port, path, body, length, budget, error, errorCap);
    if (!h_operation_active()) {
        net_free(*body); *body = NULL; *length = 0;
        h_error(error, errorCap, L"HTTP operation cancelled at its deadline"); return FALSE;
    }
    return ok;
}

static BOOL h_send_command(H_NATIVE_PAGE *page, const char *method, const char *params,
                           char **reply, DWORD *replyLength, WCHAR *error, DWORD errorCap) {
    DWORD id = page->nextId++, at = 0, size = (DWORD)h_len(params ? params : "{}") + 256;
    char number[16], *command = (char *)HeapAlloc(GetProcessHeap(), 0, size);
    BOOL ok;
    if (!command) { h_error(error, errorCap, L"out of memory building CDP command"); return FALSE; }
    h_decimal(number, id);
    ok = h_append_bytes(command, size, &at, "{\"id\":", 6)
        && h_append_bytes(command, size, &at, number, (DWORD)h_len(number))
        && h_append_bytes(command, size, &at, ",\"method\":", 10)
        && h_json_quote(command, size, &at, method, (DWORD)h_len(method))
        && h_append_bytes(command, size, &at, ",\"params\":", 10)
        && h_append_bytes(command, size, &at, params ? params : "{}", (DWORD)h_len(params ? params : "{}"))
        && h_append_bytes(command, size, &at, "}", 1);
    if (ok) ok = net_ws_send_text(page->ws, command, at, error, errorCap);
    HeapFree(GetProcessHeap(), 0, command);
    return ok && h_wait_reply(page->ws, id, FALSE, reply, replyLength, error, errorCap);
}

static void h_page_close(H_NATIVE_PAGE *page) {
    h_ui_reset_document(page);
    h_sample_page(page);
    if (page->state) cx_session_free(page->state);
    if (page->ws) net_ws_close(page->ws);
    page->state = NULL; page->ws = NULL;
    h_zero(&page->reported, sizeof(page->reported));
    if (h_current_page == page) { h_current_page = NULL; h_task_pending = FALSE; h_current_context = 0; }
}

static BOOL h_endpoint_owned_reason(USHORT port, const CX_OPTIONS *options,
                                    CX_PORT_OWNER_REASON *reason, WCHAR *error, DWORD errorCap) {
    DWORD owner = 0;
    if (reason) *reason = CX_PORT_OWNER_QUERY_FAILED;
    if (options->attachPortSet) return TRUE;
    if (!h_client_pid) { h_error(error, errorCap, L"CDP endpoint has no owned client process"); return FALSE; }
    if (!proc_port_owner_ex(port, h_client_pid, &owner, reason, error, errorCap)) return FALSE;
    if (!owner) { h_error(error, errorCap, L"CDP listener ownership could not be verified"); return FALSE; }
    h_report.ownershipVerified = TRUE;
    return TRUE;
}

static BOOL h_endpoint_owned(USHORT port, const CX_OPTIONS *options, WCHAR *error, DWORD errorCap) {
    return h_endpoint_owned_reason(port, options, NULL, error, errorCap);
}

static BOOL h_page_open(H_NATIVE_PAGE *page, USHORT port, const CX_OPTIONS *options,
                        const char *trampoline, DWORD trampolineLength, WCHAR *error, DWORD errorCap) {
    char *reply = NULL, *params = NULL;
    DWORD length = 0, at = 0, size = trampolineLength * 6 + 64;
    BOOL ok = FALSE;
    if (!h_operation_active()) return FALSE;
    if (!h_endpoint_owned(port, options, error, errorCap)) { h_page_close(page); return FALSE; }
    page->ws = net_ws_open_timeout(port, page->websocket, h_io_budget(5000), error, errorCap);
    if (!page->ws) return FALSE;
    if (!h_operation_active()) { h_error(error, errorCap, L"WebSocket operation cancelled at its deadline"); goto done; }
    page->state = cx_session_create(page->url, options->injectBlankFrames, h_config_enabled(options));
    if (!page->state) { h_error(error, errorCap, L"out of memory creating page session"); goto done; }
    h_current_page = page; h_task_pending = FALSE; h_current_context = 0;
    page->nextId = 1;
    if (!h_send_command(page, "Page.enable", NULL, NULL, NULL, error, errorCap)) goto done;
    if (h_send_command(page, "Page.getFrameTree", NULL, &reply, &length, error, errorCap)) {
        cx_session_frame_tree(page->state, reply, length);
        h_sample_page(page);
        net_free(reply); reply = NULL;
    }
    if (!h_send_command(page, "Runtime.enable", NULL, NULL, NULL, error, errorCap)) goto done;
    {
        WCHAR inspectorError[128] = {0};
        /* 非阻断启用 Inspector，用于在渲染进程崩溃(targetCrashed)或调试分离(detached)时立即落盘诊断。 */
        (void)h_send_command(page, "Inspector.enable", NULL, NULL, NULL, inspectorError, 128);
    }
    if (options->debugMode) {
        WCHAR logDomainError[128] = {0};
        /* 调试模式下非阻断启用 Log 域，采集浏览器内核级网络/安全/控制台日志（Log.entryAdded）。 */
        (void)h_send_command(page, "Log.enable", NULL, NULL, NULL, logDomainError, 128);
    }
    params = (char *)HeapAlloc(GetProcessHeap(), 0, size);
    if (!params) { h_error(error, errorCap, L"out of memory registering new-document script"); goto done; }
    if (!h_append_bytes(params, size, &at, "{\"source\":", 10)
        || !h_json_quote(params, size, &at, trampoline, trampolineLength)
        || !h_append_bytes(params, size, &at, "}", 1)) goto done;
    if (!h_send_command(page, "Page.addScriptToEvaluateOnNewDocument", params, NULL, NULL, error, errorCap))
        h_audit_event("warn", "session", "无法注册新文档预注入脚本（Page.addScriptToEvaluateOnNewDocument 不可用），将保留上下文监听与顶层兜底注入");
    page->ensureAt = GetTickCount() + 2500; page->ensureStage = 0; page->ensurePending = TRUE;
    page->retryAt = 0;
    ok = h_operation_active();
    if (ok) {
        char msg[192];
        ++h_report.pageSessions;
        if (page->openedBefore) ++h_report.reconnects;
        wsprintfA(msg, "%s（历史页面会话=%lu，累计重连=%lu）",
                  page->openedBefore ? "CDP 页面重新连接成功" : "CDP 页面连接成功",
                  (unsigned long)h_report.pageSessions, (unsigned long)h_report.reconnects);
        h_audit_event_ui("info", "session",
                         page->openedBefore ? "session-reconnected" : "session-connected", msg);
        page->openedBefore = TRUE;
    }
done:
    if (reply) net_free(reply);
    if (params) HeapFree(GetProcessHeap(), 0, params);
    if (!ok) h_page_close(page);
    return ok;
}

static char *h_bundle_source(const char *bundle, DWORD length, DWORD *wrappedLength) {
    const char prefix[] = "if(!window.__CX_WIN_BUNDLE_LOADED__){\n";
    const char suffix[] = "\n;window.__CX_WIN_BUNDLE_LOADED__=true;}true;\n//# sourceURL=chaoxing-plus.windows.js";
    DWORD at = 0, size = length + sizeof(prefix) + sizeof(suffix);
    char *source = (char *)HeapAlloc(GetProcessHeap(), 0, size);
    if (!source) return NULL;
    if (!h_append_bytes(source, size, &at, prefix, sizeof(prefix) - 1)
        || !h_append_bytes(source, size, &at, bundle, length)
        || !h_append_bytes(source, size, &at, suffix, sizeof(suffix) - 1)) {
        HeapFree(GetProcessHeap(), 0, source); return NULL;
    }
    *wrappedLength = at; return source;
}

/* 页面主世界哨兵探针：CDP 收下命令不等于页面真的跑起来了。
   只有 __CX_WIN_HOST__ 桥存在且 bundle 包装器写下的 __CX_WIN_BUNDLE_LOADED__ 为真，
   才认定"bundle 真的注入到页面主世界"。
   三态：确认 / 明确否定 / 无法判定。只有"明确否定"才升级为失败——
   传输错误不能当成注入失败，否则会把一次抖动变成误报。

   t89 两条修正（2026-11-11 CI 6/6 全红后实测确认）：

   1) 晚一点再探，并且反复探。bundle 的 ACK 只代表源码已送达页面，不代表它执行完。
      旧实现只在 ACK 那一刻探一次，探不到就永远定论；实测探针在 13ms–1.77s 内就返回失败，
      而 h_command_timeout 是 120000ms —— 说明失败与超时无关，是"探早了"。
      改为：首次延迟 H_BUNDLE_PROBE_DELAY_MS，之后每 H_BUNDLE_PROBE_INTERVAL_MS 重探，
      最多 H_BUNDLE_PROBE_MAX 次。

   2) 只有 H_EVAL_REJECTED 才记"页面说没跑"。旧代码用一个 BOOL 把
      "页面明确回了 false" 与 "我根本没问到（超时/断连/非 boolean 应答）" 压成同一态，
      等于把"证据不足"写成"证据显示没跑" —— 这是 bundleSentinelRejected 长期恒为 false
      却仍判红的真正来源。 */
#define H_BUNDLE_PROBE_DELAY_MS 400UL    /* 首次探测前等待，给页面执行 bundle 的时间 */
#define H_BUNDLE_PROBE_INTERVAL_MS 500UL /* 前 6 次重探间隔 */
#define H_BUNDLE_PROBE_SLOW_INTERVAL_MS 1500UL /* 弱网/慢页面后续重探间隔 */
#define H_BUNDLE_PROBE_MAX 16UL          /* 最多探测次数（含首探），约覆盖 ~18s 弱网加载窗口 */

/* 排期首次探测。bundle ACK 时调用；已排期则不重排（保持首次的延迟语义）。 */
static void h_schedule_bundle_probe(H_NATIVE_PAGE *page) {
    if (!page || page->bundleProbeAt) return;
    page->bundleProbeAt = GetTickCount() + H_BUNDLE_PROBE_DELAY_MS;
    if (!page->bundleProbeAt) page->bundleProbeAt = 1; /* 0 是"未排期"的哨兵值 */
}

/* 到点就探一次；未确认则排下一次。
   返回 TRUE = 这个页面不再需要探测（已确认 / 已明确否定 / 次数用尽）；
   返回 FALSE = 还要再探。 */
static BOOL h_probe_bundle_sentinel(H_NATIVE_PAGE *page) {
    WCHAR error[256];
    BOOL ok;
    if (!page || !page->ws) return TRUE;
    if (h_report.injectEvidence.bundleInPage) return TRUE;           /* 已确认 */
    if (h_report.injectEvidence.bundleSentinelRejected) return TRUE; /* 已明确否定 */
    if (!page->bundleProbeAt) h_schedule_bundle_probe(page);
    if ((LONG)(GetTickCount() - page->bundleProbeAt) < 0) return FALSE; /* 还没到点 */
    if (page->bundleProbeCount >= H_BUNDLE_PROBE_MAX) return TRUE;      /* 次数用尽 */

    error[0] = 0;
    ++page->bundleProbeCount;
    /* t95：探针必须**定向到当初注入 bundle 的那个 frame**，而不是当前（可能为 0 的）上下文。
     *
     * 为什么：h_send_eval_result（host.c）只在 `h_current_context > 0` 时才往 CDP 命令里
     * 拼 "contextId"，否则落到「默认执行上下文」= 主 frame。而 bundle 不一定注入在主 frame：
     * 实测 v4.3.0.4-2 的 client-debug.log 显示 bundle 同时进入 about:blank 与
     * passport2.chaoxing.com/login 等多个 frame，`__CX_WIN_BUNDLE_LOADED__` 只在被注入的
     * 那个 frame 里为 true。于是主 frame 读它必然是 undefined ⇒ bundleInPage 误报 false
     * （而用户截图显示面板已出现，说明 bundle 确实执行了）。
     *
     * 为什么要保存/恢复：h_current_context 是全局，被 loop 2 与 h_ui_send 共用。
     * 探针是「插进来的一次额外 eval」，改完必须还原，否则会污染调用方后续的 eval 定向。
     *
     * bundleContextId == 0（未知）：保持原值不动，eval 落到默认上下文 —— 与 t95 之前一致。 */
    {
        int savedContext = h_current_context;
        if (page->bundleContextId > 0) h_current_context = page->bundleContextId;
        ok = h_send_eval_checked(page->ws, page->nextId++, h_bundle_sentinel,
                                 (DWORD)(sizeof(h_bundle_sentinel) - 1), TRUE, error, 256);
        h_current_context = savedContext;
    }
    if (ok) {
        char msg[192];
        h_report.injectEvidence.bundleInPage = TRUE;
        wsprintfA(msg, "页面主世界哨兵验证通过：业务脚本已确认运行（第%lu次探测，上下文=%d）",
                  (unsigned long)page->bundleProbeCount, page->bundleContextId);
        h_audit_event("info", "inject", msg);
        /* 首帧注入可能早于激活完成：bundle 起来后按当前快照补推一次设置，
           让页面拿到会话令牌，避免答题时提示“请先填写题库 key”。 */
        (void)h_config_send(page, error, 256);
        return TRUE;
    }
    /* 只有页面明确回了 false / 抛异常才升级为失败。其余（超时、断连、非 boolean 应答）
       都是"没问到"，继续重试，并且绝不写成"页面说没跑"。 */
    if (h_last_eval_state == H_EVAL_REJECTED) {
        char reasonUtf8[160], msg[320];
        h_report.injectEvidence.bundleSentinelRejected = TRUE;
        h_format_wide_log(error, reasonUtf8, sizeof(reasonUtf8));
        wsprintfA(msg, "页面主世界哨兵明确拒绝：页面返回 false 或脚本异常（第%lu次探测，上下文=%d，原因=%s）",
                  (unsigned long)page->bundleProbeCount, page->bundleContextId,
                  reasonUtf8[0] ? reasonUtf8 : "脚本返回否定");
        h_audit_event("warn", "inject", msg);
        h_run_log_urgent_tick();
        return TRUE;
    }
    if (page->bundleProbeCount >= H_BUNDLE_PROBE_MAX) {
        char reasonUtf8[160], msg[320];
        h_format_wide_log(error, reasonUtf8, sizeof(reasonUtf8));
        wsprintfA(msg, "页面主世界哨兵经%lu次探测仍未确认业务脚本运行（上下文=%d，最后状态=%s）",
                  (unsigned long)page->bundleProbeCount, page->bundleContextId,
                  reasonUtf8[0] ? reasonUtf8 : "未收到有效布尔应答");
        h_audit_event("warn", "inject", msg);
        h_run_log_urgent_tick();
        return TRUE;
    }
    page->bundleProbeAt = GetTickCount() + (page->bundleProbeCount < 6 ? H_BUNDLE_PROBE_INTERVAL_MS : H_BUNDLE_PROBE_SLOW_INTERVAL_MS);
    if (!page->bundleProbeAt) page->bundleProbeAt = 1;
    return FALSE;
}

static DWORD h_next_ensure_delay_ms(DWORD stage) {
    static const DWORD delays[] = { 3500UL, 6000UL, 8000UL, 15000UL };
    return stage < ARRAYSIZE(delays) ? delays[stage] : 0UL;
}

static BOOL h_page_pump(H_NATIVE_PAGE *page, const CX_OPTIONS *options, const char *bootstrap, DWORD bootstrapLength,
                        const char *bundle, DWORD bundleLength, const char *style, DWORD styleLength,
                        WCHAR *error, DWORD errorCap) {
    const char requestReady[] = "(function(){var h=window.__CX_WIN_HOST__;if(document.readyState!=='loading'&&h&&typeof h.requestBundle==='function'){h.requestBundle();}return true;})()";
    char *message = NULL;
    DWORD length, i;
    int result;
    BOOL success;
    CX_SESSION_TASK task;
    h_current_page = page; h_task_pending = FALSE; h_current_context = 0;
    for (i = 0; i < 64; ++i) {
        result = net_ws_read_timeout(page->ws, &message, &length, 0, error, errorCap);
        if (result < 0) return FALSE;
        if (!result) break;
        h_dispatch_event(message, length); net_free(message); message = NULL;
    }
    if (page->ensurePending && (LONG)(GetTickCount() - page->ensureAt) >= 0) {
        DWORD nextDelay;
        page->ensurePending = FALSE;
        if (!h_report.injectEvidence.bundleInPage) {
            cx_session_request_top_ensure(page->state);
            /* 弱网页面加载慢时按渐进退避补检（2.5s -> 6s -> 12s -> 20s -> 35s），
               一旦 bundleInPage 确认即停止。 */
            nextDelay = h_next_ensure_delay_ms(page->ensureStage);
            if (nextDelay > 0) {
                ++page->ensureStage;
                page->ensureAt = GetTickCount() + nextDelay;
                page->ensurePending = TRUE;
            }
        }
    }
    for (i = 0; i < 32 && h_operation_active() && cx_session_next(page->state, &task); ++i) {
        DWORD taskStart = GetTickCount();
        DWORD taskElapsed;
        if (error && errorCap) error[0] = 0;
        h_current_task = task; h_task_pending = TRUE; h_current_context = task.contextId;
        h_active_stage = task.type == CX_SESSION_TASK_CONFIG ? "推送页面配置"
            : (task.type == CX_SESSION_TASK_BUNDLE ? "注入业务脚本" : "注入引导脚本");
        if (task.type == CX_SESSION_TASK_BOOTSTRAP) {
            success = h_set_page_config(page->ws, &page->nextId, options, style, styleLength, FALSE, error, errorCap)
                && h_inject_asset(page->ws, &page->nextId, options->injectStrategy, (DWORD)options->injectRetries, bootstrap, bootstrapLength, error, errorCap);
            /* A reconnect must not depend on CDP retaining old console-ready events. */
            if (success) success = h_send_eval(page->ws, page->nextId++, requestReady, sizeof(requestReady) - 1, error, errorCap);
        } else if (task.type == CX_SESSION_TASK_CONFIG) {
            success = h_config_send(page, error, errorCap);
        } else {
            success = h_inject_asset(page->ws, &page->nextId, options->injectStrategy, (DWORD)options->injectRetries, bundle, bundleLength, error, errorCap);
        }
        taskElapsed = GetTickCount() - taskStart;
        /* A normal stop can cancel a valid in-flight task without failing it. */
        if ((success || h_operation_active()) && cx_session_complete(page->state, &task, success)) {
            char msg[384], reasonUtf8[180];
            if (success && task.top && task.type == CX_SESSION_TASK_BOOTSTRAP) {
                page->uiReady = TRUE; page->uiContext = task.contextId;
                ++page->uiEpoch; page->uiDelivered = 0; page->uiRetryAt = 0;
            }
            if (success && task.type == CX_SESSION_TASK_BUNDLE) {
                ++h_bundles_completed;
                if (task.top) {
                    /* t89：ACK 只代表源码送达，不代表执行完。这里只排期，
                       真正的探测在 h_page_pump 末尾按 bundleProbeAt 到点重试。 */
                    /* t95：记录 bundle 实际被注入的 contextId —— 探针必须定向到同一个 frame。
                       此刻 h_current_context 已被 L268 设为 task.contextId，而
                       h_inject_asset → h_send_eval → h_send_eval_result 正是读
                       h_current_context 来拼 "contextId" 的（host.c h_send_eval_result），
                       所以 task.contextId 就是「注入时用的那个 frame」，两者天然一致。 */
                    page->bundleContextId = task.contextId;
                    h_schedule_bundle_probe(page);
                    h_collect_page_diagnostics(page);
                }
            }
            if (success) {
                wsprintfA(msg, "%s（上下文=%d，顶层=%s，补检=%s，耗时=%lums）",
                          task.type == CX_SESSION_TASK_CONFIG ? "页面配置同步成功"
                              : (task.type == CX_SESSION_TASK_BUNDLE ? "业务脚本注入成功" : "引导脚本注入成功"),
                          task.contextId, task.top ? "是" : "否", task.ensure ? "是" : "否",
                          (unsigned long)taskElapsed);
            } else {
                h_format_wide_log(error, reasonUtf8, sizeof(reasonUtf8));
                wsprintfA(msg, "%s（上下文=%d，顶层=%s，补检=%s，耗时=%lums，原因=%s）",
                          task.type == CX_SESSION_TASK_CONFIG ? "页面配置同步失败"
                              : (task.type == CX_SESSION_TASK_BUNDLE ? "业务脚本注入失败" : "引导脚本注入失败"),
                          task.contextId, task.top ? "是" : "否", task.ensure ? "是" : "否",
                          (unsigned long)taskElapsed, reasonUtf8[0] ? reasonUtf8 : "未返回详细原因");
            }
            h_audit_event(success ? "info" : "warn",
                          task.type == CX_SESSION_TASK_CONFIG ? "config" : (task.type == CX_SESSION_TASK_BUNDLE ? "bundle" : "bootstrap"),
                          msg);
            if (!success) h_run_log_urgent_tick();
        }
        /* t89：到点就重探 bundle 哨兵，未确认则排下一次（最多 H_BUNDLE_PROBE_MAX 次）。 */
        h_sample_page(page);
        h_task_pending = FALSE;
        h_active_stage = "页面主循环轮询";
        if (!h_operation_active()) break;
    }
    /* ⚠️ 2026-11-11（t93）修正：探针**必须**放在 loop 2 外面。
     *
     * 原位置在 loop 2 内部末尾（与 h_sample_page 并列）。而 loop 2 的进入条件是
     * `cx_session_next(page->state, &task)` —— 只有「还有待办任务」时才进。
     * bundle ACK 之后页面不会再有新任务，于是 cx_session_next 恒返回 FALSE
     * ⇒ **loop 2 体一次也不进** ⇒ 探针永不执行。
     * 后果（6 份 report 实测，run 42958179520）：
     *   bundleInPage=False、sentinelRejected=False、reason=bundle-unverified，
     *   且 host.stdout.log 里**一条 sentinel 日志都没有**（confirmed/rejected 都没打印）
     *   —— 正好是「探针根本没跑到审计事件」的形态。
     * 时间窗反证（25512-1）：22.971 bundle ACK → 23.371 应在首探 → 25.155 第二次 ACK
     *   落在 24.871~25.871 的 6 次窗口内却仍未被探到。
     *
     * 移到外面为什么安全：
     *   · h_page_pump 被 h_run_session 的 `do { ... Sleep(20); } while (h_operation_active())`
     *     每 20ms 调用一次（host-session.inc:472-491），所以外移后探针的检查频率是 20ms，
     *     远高于探针自身 500ms 的间隔，延迟语义不变。
     *   · 探针只读 page->bundleProbeAt / page->bundleProbeCount 与全局 h_report，
     *     不依赖 loop 2 里的 h_current_task / h_current_context（已逐行核对）。
     *   · 外移后仍在 `h_current_context = 0` 之前、h_ui_send 之前，顺序与原来一致。
     *
     * 刻意**不**改成「loop 2 条件加 || h_bundle_probe_due(page)」：那会让探针到期时
     * 进入 loop 2 体、从而执行一次 body（里面会重新赋值 h_current_task 等），
     * 副作用面比外移大得多，且 task 未初始化就进 body 更危险。 */
    h_probe_bundle_sentinel(page);
    h_current_context = 0;
    if (h_operation_active()) h_ui_send(page, options);
    return TRUE;
}

static CX_ENDPOINT_REASON h_version_reason(const char *json, DWORD length, const WCHAR *expected) {
    JT tokens[64];
    WCHAR *browser;
    DWORD i, j;
    BOOL found = FALSE;
    if (jparse(json, (int)length, tokens, 64) < 1 || tokens[0].type != '{') return CX_ENDPOINT_INVALID_VERSION;
    browser = (WCHAR *)HeapAlloc(GetProcessHeap(), 0, 4096 * sizeof(WCHAR));
    if (!browser) return CX_ENDPOINT_INVALID_VERSION;
    if (!jwstr(json, tokens, jkey(json, tokens, 0, "Browser"), browser, 4096) || !browser[0]) {
        HeapFree(GetProcessHeap(), 0, browser); return CX_ENDPOINT_INVALID_VERSION;
    }
    if (!expected[0]) found = TRUE;
    for (i = 0; browser[i] && !found; ++i) {
        for (j = 0; expected[j] && browser[i + j] == expected[j]; ++j) { }
        if (!expected[j]) found = TRUE;
    }
    HeapFree(GetProcessHeap(), 0, browser);
    return found ? CX_ENDPOINT_READY : CX_ENDPOINT_BROWSER_MISMATCH;
}

static void h_probe_record(CX_ENDPOINT_REASON reason) {
    CX_ENDPOINT_PROBE *probe = &h_report.endpointProbe;
    if (reason <= CX_ENDPOINT_NOT_STARTED || reason >= CX_ENDPOINT_REASON_COUNT) return;
    probe->lastReason = reason;
    if (probe->attempts < MAXDWORD) ++probe->attempts;
    if (probe->reasonCounts[reason] < MAXDWORD) ++probe->reasonCounts[reason];
}

static CX_ENDPOINT_REASON h_owner_probe_reason(CX_PORT_OWNER_REASON reason) {
    switch (reason) {
        case CX_PORT_OWNER_NO_LISTENER: return CX_ENDPOINT_NO_LISTENER;
        case CX_PORT_OWNER_NOT_OWNED: return CX_ENDPOINT_LISTENER_NOT_OWNED;
        case CX_PORT_OWNER_BINDING_REJECTED: return CX_ENDPOINT_LISTENER_BINDING_REJECTED;
        default: return CX_ENDPOINT_LISTENER_QUERY_FAILED;
    }
}

static BOOL h_targets_refresh(H_NATIVE_PAGE *pages, USHORT port, const CX_OPTIONS *options,
                              const char *trampoline, DWORD trampolineLength, WCHAR *error, DWORD errorCap) {
    char *body = NULL;
    JT *tokens = NULL;
    DWORD length = 0, i, slot;
    int token, count, idToken, urlToken, wsToken;
    BOOL ok = FALSE;
    H_NATIVE_PAGE *entry = (H_NATIVE_PAGE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(H_NATIVE_PAGE));
    if (!h_operation_active()) goto done;
    if (!h_endpoint_owned(port, options, error, errorCap)) {
        for (i = 0; i < HOST_MAX_PAGES; ++i) h_page_close(&pages[i]);
        goto done;
    }
    if (!entry || !h_http_get(port, "/json/list", 5000, &body, &length, error, errorCap)) goto done;
    tokens = (JT *)HeapAlloc(GetProcessHeap(), 0, sizeof(JT) * HOST_REPLY_TOKENS);
    if (!tokens) goto done;
    count = jparse(body, (int)length, tokens, HOST_REPLY_TOKENS);
    if (count < 1 || tokens[0].type != '[') goto done;
    for (i = 0; i < HOST_MAX_PAGES; ++i) pages[i].seen = FALSE;
    for (token = 1; token < count; token = tokens[token].next) {
        if (!h_operation_active()) goto done;
        if (tokens[token].type != '{' || !jeq(body, tokens, jkey(body, tokens, token, "type"), "page")) continue;
        idToken = jkey(body, tokens, token, "id"); urlToken = jkey(body, tokens, token, "url"); wsToken = jkey(body, tokens, token, "webSocketDebuggerUrl");
        if (!jstr(body, tokens, idToken, entry->id, sizeof(entry->id))
            || !jstr(body, tokens, urlToken, entry->url, sizeof(entry->url))
            || !jstr(body, tokens, wsToken, entry->websocket, sizeof(entry->websocket))) continue;
        slot = HOST_MAX_PAGES;
        for (i = 0; i < HOST_MAX_PAGES; ++i) if (pages[i].id[0] && lstrcmpA(pages[i].id, entry->id) == 0) { slot = i; break; }
        if (slot == HOST_MAX_PAGES) for (i = 0; i < HOST_MAX_PAGES; ++i) if (!pages[i].id[0]) { slot = i; break; }
        if (slot == HOST_MAX_PAGES) continue;
        if (pages[slot].id[0] && lstrcmpA(pages[slot].websocket, entry->websocket) != 0) h_page_close(&pages[slot]);
        lstrcpynA(pages[slot].id, entry->id, sizeof(entry->id));
        lstrcpynA(pages[slot].url, entry->url, sizeof(entry->url));
        lstrcpynA(pages[slot].websocket, entry->websocket, sizeof(entry->websocket));
        pages[slot].seen = TRUE;
        if (!pages[slot].ws && (!pages[slot].retryAt || (LONG)(GetTickCount() - pages[slot].retryAt) >= 0)) {
            if (error && errorCap) error[0] = 0;
            h_active_stage = "CDP连接页面";
            if (!h_page_open(&pages[slot], port, options, trampoline, trampolineLength, error, errorCap)) {
                char reasonUtf8[180], msg[320];
                h_active_stage = "页面主循环轮询";
                if (!h_operation_active()) goto done;
                pages[slot].retryAt = GetTickCount() + 1000;
                ++h_report.errors;
                h_format_wide_log(error, reasonUtf8, sizeof(reasonUtf8));
                wsprintfA(msg, "CDP 页面连接失败，1秒后重试（槽位=%lu，原因=%s）",
                          (unsigned long)slot, reasonUtf8[0] ? reasonUtf8 : "握手或初始化失败");
                h_audit_event_ui("warn", "session", "session-retry", msg);
                h_run_log_urgent_tick();
            } else {
                h_active_stage = "页面主循环轮询";
            }
        }
    }
    for (i = 0; i < HOST_MAX_PAGES; ++i) if (pages[i].id[0] && !pages[i].seen) { h_page_close(&pages[i]); h_zero(&pages[i], sizeof(pages[i])); }
    ok = TRUE;
done:
    if (entry) HeapFree(GetProcessHeap(), 0, entry);
    if (tokens) HeapFree(GetProcessHeap(), 0, tokens);
    if (body) net_free(body);
    return ok;
}

static BOOL h_watch_targets(USHORT port, const CX_OPTIONS *options, const char *bootstrap, DWORD bootstrapLength,
                            const char *bundle, DWORD bundleLength, const char *style, DWORD styleLength,
                            const char *trampoline, DWORD trampolineLength, WCHAR *error, DWORD errorCap) {
    H_NATIVE_PAGE *pages;
    char *body = NULL, *wrapped;
    DWORD length, wrappedLength, i, lastPoll = 0, waitStart = GetTickCount();
    BOOL ready = FALSE, ok = FALSE, probeLogged = FALSE;
    h_zero(&h_report.endpointProbe, sizeof(h_report.endpointProbe));
    h_active_stage = "等待调试端点";
    pages = (H_NATIVE_PAGE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(H_NATIVE_PAGE) * HOST_MAX_PAGES);
    wrapped = h_bundle_source(bundle, bundleLength, &wrappedLength);
    if (!pages || !wrapped) { h_error(error, errorCap, L"out of memory allocating native sessions"); goto done; }
    h_report.stopReason = "endpoint-unavailable";
    h_ui_record("info", "endpoint-waiting");
    h_command_timeout = (DWORD)options->bundleTimeoutMs;
    while (h_operation_active() && GetTickCount() - waitStart < (DWORD)options->debugTimeoutMs) {
        DWORD elapsed, remaining;
        CX_PORT_OWNER_REASON ownerReason;
        h_run_log_stream_tick();
        if (h_endpoint_owned_reason(port, options, &ownerReason, error, errorCap)) {
            if (!options->attachPortSet) {
                h_report.endpointProbe.listenerSeen = TRUE;
                h_report.endpointProbe.ownershipVerified = TRUE;
            }
            elapsed = GetTickCount() - waitStart;
            if (elapsed >= (DWORD)options->debugTimeoutMs) { h_probe_record(CX_ENDPOINT_HTTP_FAILED); break; }
            remaining = (DWORD)options->debugTimeoutMs - elapsed;
            if (h_http_get(port, "/json/version", remaining, &body, &length, error, errorCap)) {
                if (GetTickCount() - waitStart >= (DWORD)options->debugTimeoutMs) {
                    net_free(body); body = NULL; h_probe_record(CX_ENDPOINT_HTTP_FAILED); break;
                }
                h_report.endpointProbe.listenerSeen = TRUE;
                h_report.endpointProbe.versionResponseReceived = TRUE;
                {
                    CX_ENDPOINT_REASON versionReason = h_version_reason(body, length, options->expectedBrowser);
                    ready = versionReason == CX_ENDPOINT_READY;
                    net_free(body); body = NULL;
                    if (!h_operation_active() || GetTickCount() - waitStart >= (DWORD)options->debugTimeoutMs) {
                        ready = FALSE; h_probe_record(CX_ENDPOINT_HTTP_FAILED); break;
                    }
                    h_probe_record(versionReason);
                    if (versionReason == CX_ENDPOINT_READY) {
                        h_ui_record("info", "endpoint-ready");
                        /* 判据 1：CDP 端点真的应答了 /json/version。 */
                        h_report.injectEvidence.endpointReady = TRUE;
                    }
                }
                if (!ready) { h_report.stopReason = "browser-mismatch"; h_error(error, errorCap, L"CDP Browser does not match --expected-browser"); goto done; }
                /* The CDP endpoint is ready and the owned client window now exists. */
                if (!options->attachPortSet) h_capture_window_diagnostics();
                break;
            } else h_probe_record(CX_ENDPOINT_HTTP_FAILED);
        } else {
            if (ownerReason == CX_PORT_OWNER_NOT_OWNED || ownerReason == CX_PORT_OWNER_BINDING_REJECTED)
                h_report.endpointProbe.listenerSeen = TRUE;
            h_probe_record(h_owner_probe_reason(ownerReason));
        }
        elapsed = GetTickCount() - waitStart;
        if (!h_operation_active() || elapsed >= (DWORD)options->debugTimeoutMs) break;
        remaining = h_io_budget((DWORD)options->debugTimeoutMs - elapsed);
        if (remaining && h_wait_destroy(remaining < 100 ? remaining : 100)) break;
    }
    h_report.endpointProbe.elapsedMs = GetTickCount() - waitStart;
    if (h_report.endpointProbe.attempts || ready) {
        const char *reasonName = cx_endpoint_reason_name(h_report.endpointProbe.lastReason);
        char probeText[384];
        wsprintfA(probeText,
                  "调试端点探测完成：结果=%s，尝试次数=%lu，耗时=%lums，发现监听=%s，归属已验证=%s，版本接口有响应=%s，最终原因=%s (%s)",
                  ready ? "就绪" : "失败",
                  (unsigned long)h_report.endpointProbe.attempts,
                  (unsigned long)h_report.endpointProbe.elapsedMs,
                  h_report.endpointProbe.listenerSeen ? "是" : "否",
                  h_report.endpointProbe.ownershipVerified ? "是" : "否",
                  h_report.endpointProbe.versionResponseReceived ? "是" : "否",
                  cx_log_endpoint_reason_zh(reasonName), reasonName);
        h_audit_event(ready ? "info" : "warn", "endpoint-probe", probeText);
        probeLogged = TRUE;
    }
    if (cx_script_lease_destroyed()) h_hide_injected_panels(pages);
    if (!ready) {
        /* 已按远程自毁指令终止：不得改判成端点不可用，也不得覆盖 remote-destruct 原因。 */
        if (h_remote_destruct_requested()) goto done;
        if (h_client_pid && !proc_alive(h_client_pid)) {
            h_report.stopReason = "client-exit-before-endpoint";
            h_error(error, errorCap, L"Owned client exited before the CDP endpoint became ready");
            h_diagnose_client_exit(h_client_handle, h_client_pid, h_started, TRUE);
        } else if (h_duration && GetTickCount() - h_started >= h_duration) {
            h_report.stopReason = "duration-before-endpoint";
            h_error(error, errorCap, L"Run duration elapsed before the CDP endpoint became ready");
        } else {
            h_report.stopReason = "endpoint-unavailable";
            h_error(error, errorCap, L"CXExam CDP endpoint did not become ready before its deadline");
        }
        goto done;
    }
    h_active_stage = "页面主循环轮询";
    do {
        DWORD now = GetTickCount();
        h_current_page = NULL; h_task_pending = FALSE;
        h_config_tick(pages);
        if (!lastPoll || now - lastPoll >= (DWORD)options->targetPollIntervalMs) {
            h_targets_refresh(pages, port, options, trampoline, trampolineLength, error, errorCap);
            lastPoll = GetTickCount();
        }
        for (i = 0; i < HOST_MAX_PAGES && h_operation_active(); ++i) if (pages[i].ws) {
            if (error && errorCap) error[0] = 0;
            if (!h_page_pump(&pages[i], options, bootstrap, bootstrapLength, wrapped, wrappedLength, style, styleLength, error, errorCap)) {
                char reasonUtf8[180], msg[320];
                if (!h_operation_active()) break;
                ++h_report.errors;
                h_format_wide_log(error, reasonUtf8, sizeof(reasonUtf8));
                wsprintfA(msg, "CDP 页面连接已断开，250ms后重试（槽位=%lu，原因=%s）",
                          (unsigned long)i, reasonUtf8[0] ? reasonUtf8 : "对端关闭连接或读取中断");
                h_audit_event_ui("warn", "session", "session-retry", msg);
                h_run_log_urgent_tick();
                h_page_close(&pages[i]); pages[i].retryAt = GetTickCount() + 250;
            }
        }
        h_current_page = NULL; h_task_pending = FALSE;
        h_silent_tick();
        h_monitor_client_health();
        h_run_log_stream_tick();
        if (h_wait_destroy(20)) break;
    } while (h_operation_active());
    {
        BOOL clientAliveNow = !h_client_pid || proc_alive(h_client_pid);
        h_client_alive_at_stop = clientAliveNow;
        if (h_client_pid && !clientAliveNow) {
            h_diagnose_client_exit(h_client_handle, h_client_pid, h_started, FALSE);
        }
        if (cx_script_lease_destroyed()) h_hide_injected_panels(pages);
        if (h_remote_destruct_requested()) {
            lstrcpynA(h_exit_attribution, "收到服务端远程自毁指令", sizeof(h_exit_attribution));
            ok = TRUE;
            goto done;
        }
        if (h_silent_done && InterlockedCompareExchange(&h_silent_destruct_requested, FALSE, FALSE)) {
            lstrcpynA(h_exit_attribution,
                      h_shutdown_pending ? "系统关机/注销触发静默自毁" : "触发本地静默自毁规则",
                      sizeof(h_exit_attribution));
            ok = TRUE;
            goto done;
        }
        if (h_duration && GetTickCount() - h_started >= h_duration) {
            lstrcpynA(h_exit_attribution, "达到指定运行时长", sizeof(h_exit_attribution));
            ok = !h_config_enabled(options) || h_bundles_completed > 0;
            h_report.stopReason = "duration";
            if (!ok) h_error(error, errorCap, L"native session ended without any completed business injection");
        } else if (!cx_script_lease_valid() && clientAliveNow) {
            DWORD leaseHttp = 0;
            CX_SCRIPT_LEASE_FAILURE leaseFail = cx_script_lease_last_failure(&leaseHttp);
            BOOL offlineDestruct = (leaseFail == CX_LEASE_FAIL_HEARTBEAT_NETWORK || leaseHttp >= 500);
            char leaseMsg[1024], critPart[144];
            h_hide_injected_panels(pages);
            h_format_last_critical(critPart, sizeof(critPart));
            lstrcpynA(h_exit_attribution,
                      offlineDestruct
                          ? "连续断网达到1分钟触发断网自毁并退出(非客户端先退)"
                          : "脚本租约或心跳失效导致宿主主动终止并关闭客户端(非客户端先退)",
                      sizeof(h_exit_attribution));
            wsprintfA(leaseMsg,
                      "%s：退出归因=%s，失效原因=%s，HTTP状态=%lu，客户端PID=%lu(当前仍存活)，最近关键错误=%s",
                      offlineDestruct ? "连续断网已达 1 分钟，心跳无法连通服务端，触发断网自毁清理并退出"
                                      : "脚本租约或心跳已失效，宿主主动停止运行并即将关闭托管客户端",
                      h_exit_attribution, cx_log_lease_failure_zh((DWORD)leaseFail),
                      (unsigned long)leaseHttp, (unsigned long)h_client_pid, critPart);
            h_audit_event("error", "script", leaseMsg);
            if (offlineDestruct && h_silent_active && !h_silent_done) {
                h_silent_begin_destruct(TRUE);
            }
            h_report.stopReason = "script-lease-lost";
            h_error(error, errorCap, L"script lease or heartbeat became invalid while the client was still running");
            ok = FALSE;
            goto done;
        } else {
            ok = !h_config_enabled(options) || h_bundles_completed > 0;
            h_report.stopReason = "client-exit";
            if (!ok) h_error(error, errorCap, L"native session ended without any completed business injection");
        }
    }
    /* 判据 2：dll-proxy 模式必须有代理日志证明 cef_initialize 被接管。
       日志缺失是否等于失败，取决于「客户端到底会不会加载载体 DLL」——
       h_proxy_hook_state 用 h_proxy_carrier_expected（静态导入表）区分出 ABSENT 态，这里只负责定级：
         CONFIRMED  证据齐全
         FAILED     日志自己承认没钩上        → 判失败（既有行为）
         ABSENT     客户端注明会加载载体却零日志 → DLL 根本没跑（可证明的失败）
         UNKNOWN    无从判断（代理未安装/日志被撑坏/日志里没有结论） → 只记 warn，绝不误判 */
    /* ⚠️ 整轮可达性（2026-11-11 实测）：本判据块在 ready 门之后（见上方 `if (!ready) goto done`），
       而「载体 DLL 未加载」的客户端通常也拿不到 CDP endpoint ⇒ ABSENT 在整轮运行里目前不可达，
       实际会先命中 client-exit-before-endpoint / endpoint-unavailable。
       三态的当前价值在函数级（h_proxy_hook_state 可被单独验证），以及将来
       「endpoint 通了但 DLL 零日志」这类场景。要让它整轮可达需把本块移到 ready 门之前，
       属结构性改动，需单独评估。 */
    if (h_report.injectEvidence.proxyHookRequired && h_client_pid) {
        H_PROXY_HOOK_STATE hook = h_proxy_hook_state(h_client_pid, h_proxy_carrier_expected);
        h_audit_proxy_log_detail(h_client_pid);
        if (hook == H_PROXY_HOOK_CONFIRMED) {
            h_report.injectEvidence.proxyHook = TRUE;
            h_audit_event("info", "inject", "代理日志确认已成功拦截 cef_initialize 并注入调试端口");
        } else if (hook == H_PROXY_HOOK_FAILED) {
            h_report.injectEvidence.proxyHook = FALSE;
            h_report.injectEvidence.reason = "proxy-hook-failed";
            if (ok) {
                h_report.stopReason = "inject-proxy-hook-failed";
                h_error(error, errorCap, L"dll-proxy ran but the proxy log shows no cef_initialize hook");
                ok = FALSE;
            }
            h_audit_event("error", "inject", "代理日志显示 cef_initialize 钩子未能生效");
        } else if (hook == H_PROXY_HOOK_ABSENT) {
            /* 客户端静态导入表里确实有载体 DLL，DLL 文件也在（proxyUsable），却一条日志都没有：
               说明 DLL 根本没被执行（被安全软件拦下、被改名、加载失败）。
               这与 UNKNOWN 的区别是"可证明"——不是"看不到"，是"确定没发生"。 */
            h_report.injectEvidence.proxyHook = FALSE;
            h_report.injectEvidence.reason = "proxy-carrier-absent";
            h_audit_event("warn", "inject", "代理载体 DLL 未被加载：客户端静态导入了该载体，但未生成任何代理日志（可能被安全软件拦截）");
            if (ok) {
                h_report.stopReason = "inject-proxy-carrier-absent";
                h_error(error, errorCap, L"the client imports the proxy carrier DLL but the proxy never ran: no proxy log was written");
                ok = FALSE;
            }
            h_audit_event("error", "inject", "代理载体 DLL 缺失执行证据：客户端从未加载代理 DLL");
        } else {
            h_audit_event("warn", "inject", "代理日志不可用或未包含定论，cef_initialize 拦截状态未证实");
        }
    }
    /* 判据 3：页面主世界哨兵。业务 bundle 已 ACK、哨兵却拿到明确否定（页面回答 false 或
       脚本抛异常），说明只是命令被接受，页面并没有真的跑起来——这不能算注入成功。
       哨兵"无法判定"（连接抖动等）不升级为失败，只如实记录未验证。 */
    if (ok && h_bundles_completed > 0 && !h_report.injectEvidence.bundleInPage
        && h_report.injectEvidence.bundleSentinelRejected) {
        h_report.stopReason = "inject-bundle-unconfirmed";
        h_report.injectEvidence.reason = "bundle-sentinel-rejected";
        h_error(error, errorCap, L"the page rejected the bundle: the main-world sentinel never became true");
        ok = FALSE;
    }
    if (ok) {
        h_report.injectEvidence.reason = h_report.injectEvidence.bundleInPage
            ? (h_report.injectEvidence.proxyHookRequired && !h_report.injectEvidence.proxyHook
                ? "bundle-confirmed-proxy-unverified"
                : "verified")
            : "bundle-unverified";
    } else if (!h_report.injectEvidence.reason) {
        h_report.injectEvidence.reason = "injection-failed";
    }
done:
    if (!ready && !probeLogged && h_report.endpointProbe.attempts) {
        const char *reasonName = cx_endpoint_reason_name(h_report.endpointProbe.lastReason);
        char probeText[384];
        h_report.endpointProbe.elapsedMs = GetTickCount() - waitStart;
        wsprintfA(probeText,
                  "调试端点探测完成：结果=失败，尝试次数=%lu，耗时=%lums，发现监听=%s，归属已验证=%s，版本接口有响应=%s，最终原因=%s (%s)",
                  (unsigned long)h_report.endpointProbe.attempts,
                  (unsigned long)h_report.endpointProbe.elapsedMs,
                  h_report.endpointProbe.listenerSeen ? "是" : "否",
                  h_report.endpointProbe.ownershipVerified ? "是" : "否",
                  h_report.endpointProbe.versionResponseReceived ? "是" : "否",
                  cx_log_endpoint_reason_zh(reasonName), reasonName);
        h_audit_event("warn", "endpoint-probe", probeText);
    }
    h_report.contexts = 0;
    if (pages) {
        /* Gauge at stop, before close frees live contexts; execution totals are cumulative. */
        for (i = 0; i < HOST_MAX_PAGES; ++i) if (pages[i].state) h_report.contexts += cx_session_stats(pages[i].state)->contexts;
        for (i = 0; i < HOST_MAX_PAGES; ++i) h_page_close(&pages[i]);
        HeapFree(GetProcessHeap(), 0, pages);
    }
    if (wrapped) HeapFree(GetProcessHeap(), 0, wrapped);
    if (body) net_free(body);
    h_current_page = NULL; h_task_pending = FALSE; h_current_context = 0;
    return ok;
}
