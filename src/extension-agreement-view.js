// This renderer runs in extension-owned contexts: the isolated content world or the internal page.
const mountCxAgreement = ({ internal, send }) => {
  const host = document.createElement('div');
  host.id = 'cx-plus-agreement';
  const shadow = host.attachShadow({ mode: 'open' });
  const styles = new CSSStyleSheet();
  styles.replaceSync(`
    :host{all:initial;position:fixed;inset:auto max(12px,4vw) 20px auto;display:block;z-index:2147483647;
      color:#1f2937;font:14px/1.55 system-ui,sans-serif}
    :host([hidden]),[hidden]{display:none!important}
    :host([data-internal]){position:relative;inset:auto;margin:5vh auto;width:min(840px,94vw)}
    section{box-sizing:border-box;width:min(500px,92vw);padding:16px;background:#fff;
      border:1px solid #94a3b8;border-radius:14px;box-shadow:0 8px 30px #33415533}
    :host([data-internal]) section{width:100%;padding:24px}
    h2,p{margin:0 0 10px}
    .body{box-sizing:border-box;white-space:pre-wrap;overflow-wrap:anywhere;overflow:auto;overscroll-behavior:contain;
      background:#f8fafc;border:1px solid #94a3b8;border-radius:8px;padding:12px;max-height:min(45vh,480px)}
    footer{display:flex;gap:8px;flex-wrap:wrap;margin-top:12px}
    button{cursor:pointer;min-height:36px;border:1px solid #64748b;border-radius:8px;padding:5px 11px;
      color:#1f2937;background:#fff;font:inherit}
    button:focus-visible,a:focus-visible,.body:focus-visible{outline:2px solid #1d4ed8;outline-offset:2px}
    button:disabled{cursor:default;background:#e2e8f0;color:#475569}
    .accept:not(:disabled){color:#fff;background:#1e40af;border-color:#1e40af}
    `);
  shadow.adoptedStyleSheets = [styles];
  if (internal) host.dataset.internal = 'true';
  const create = (tag, cls, text, parent) => {
    const node = document.createElement(tag);
    if (cls) node.className = cls;
    if (text) node.textContent = text;
    parent.append(node);
    return node;
  };
  const reopen = create('button', 'reopen', '阅读并同意用户协议', shadow);
  const card = create('section', 'card', '', shadow);
  card.setAttribute('aria-label', '用户协议');
  create('h2', '', '用户协议', card);
  const status = create('p', 'status', '', card);
  status.setAttribute('role', 'status');
  const summary = create('p', 'summary', '', card);
  const body = create('div', 'body', '', card);
  body.tabIndex = 0;
  body.setAttribute('aria-label', '协议正文，滚动到底部后开始五秒确认');
  const timing = create('p', 'timing', '', card);
  const controls = create('footer', '', '', card);
  const accept = create('button', 'accept', '读完并同意', controls);
  const settings = create('button', 'settings', '打开扩展题库设置', controls);
  const retry = create('button', 'retry', '重新获取', controls);
  const dismiss = create('button', 'dismiss', '暂不同意', controls);
  for (const node of [accept, settings, retry, dismiss, reopen]) node.type = 'button';
  settings.hidden = internal;
  dismiss.hidden = internal;
  // Optional controls exist only on the private extension reader; a website
  // or the content overlay must never be able to confirm a withdrawal.
  const withdrawPanel = internal ? create('section', 'withdraw-controls', '', card) : undefined;
  const withdrawStart = withdrawPanel ? create('button', 'withdraw-start', '撤回本设备协议同意', withdrawPanel) : undefined;
  const withdrawPrompt = withdrawPanel ? create('p', 'withdraw-prompt',
    '撤回后，本设备将停止诊断回传，受限功能需重新同意后才能使用。其他设备和历史同意记录不受影响。', withdrawPanel) : undefined;
  const withdrawConfirm = withdrawPanel ? create('button', 'withdraw-confirm', '确认撤回本设备', withdrawPanel) : undefined;
  const withdrawCancel = withdrawPanel ? create('button', 'withdraw-cancel', '取消', withdrawPanel) : undefined;
  for (const button of [withdrawStart, withdrawConfirm, withdrawCancel]) if (button) button.type = 'button';
  const withdrawalStatus = internal ? create('p', 'withdraw-status', '', card) : undefined;
  withdrawalStatus?.setAttribute('role', 'status');
  const source = internal ? create('form', 'source-settings', '', card) : undefined;
  const sourceMessage = source ? create('p', 'source-status', '', source) : undefined;
  sourceMessage?.setAttribute('role', 'status');
  const sourceBase = source ? create('input', 'source-base', '', create('label', '', '题库地址（远程使用 HTTPS，本机 127.0.0.1 可用 HTTP） ', source)) : undefined;
  const sourceKey = source ? create('input', 'source-key', '', create('label', '', '访问令牌（留空保留同地址令牌） ', source)) : undefined;
  const sourceSave = source ? create('button', 'source-save', '确认并保存题库地址', source) : undefined;
  const sourceProbe = source ? create('button', 'source-probe', '测试连接', source) : undefined;
  const sourceClear = source ? create('button', 'source-clear', '移除本地令牌', source) : undefined;
  const deviceUnavailable = '无法读取本地协议设备状态。请重新加载扩展后重试。';
  const connectionHint = '请检查网络、题库服务及 HTTPS 证书。';
  if (sourceProbe && sourceClear) sourceProbe.type = sourceClear.type = 'button';
  if (sourceBase && sourceKey) {
    sourceBase.type = 'url'; sourceBase.required = true;
    sourceKey.type = 'password'; sourceKey.autocomplete = 'off';
  }
  let state, identity, readAt, timer, preparing = false, destroyed = false, collapsed = false, sending = false, serial = 0;

  let withdrawStep = 'idle', withdrawRevision = 0;
  const withdrawalContext = value => Boolean(value?.canWithdraw && value.phase === 'accepted' && value.document && navigator.onLine);
  const currentWithdrawal = () => ({ version: state.document.version, hash: state.document.hash });
  function paintWithdrawal() {
    if (!withdrawPanel) return;
    withdrawPanel.hidden = !withdrawalContext(state);
    withdrawStart.hidden = withdrawStep !== 'idle';
    withdrawPrompt.hidden = withdrawStep !== 'confirm' && withdrawStep !== 'sending';
    withdrawConfirm.hidden = withdrawPrompt.hidden;
    withdrawConfirm.disabled = withdrawStep !== 'confirm';
    withdrawCancel.hidden = withdrawStep !== 'confirm';
  }
  function resetWithdrawal(notify, clearStatus = true) {
    withdrawRevision++;
    withdrawStep = 'idle';
    if (clearStatus && withdrawalStatus) withdrawalStatus.textContent = '';
    if (notify) void send('abandon');
    paintWithdrawal();
  }
  function withdrawalMessage(result) {
    return ({
      withdrawn: '已撤回本设备对当前协议的同意。受限功能已停用，可重新阅读并主动同意。',
      unsupported: '当前题库尚不支持撤回协议同意。',
      changed: '当前协议或设备状态已更改。请重新获取后再次确认。',
      unconfirmed: '未能确认撤回结果。请联网重新获取当前协议状态。'
    })[result?.withdrawResult] ?? '未能确认撤回结果。请联网重新获取当前协议状态。';
  }
  async function startWithdrawal(event) {
    if (!event.isTrusted || destroyed || withdrawStep !== 'idle' || !withdrawalContext(state)) return;
    const started = ++withdrawRevision;
    withdrawStep = 'prepare';
    withdrawalStatus.textContent = '正在向服务端核对本设备当前的同意状态…';
    paintWithdrawal();
    const result = await send('prepare-withdraw', currentWithdrawal());
    if (destroyed || started !== withdrawRevision) return;
    if (result?.withdrawReady === true && withdrawalContext(state)) {
      withdrawStep = 'confirm';
      withdrawalStatus.textContent = '';
      paintWithdrawal();
      withdrawConfirm.focus();
      return;
    }
    withdrawStep = 'idle';
    render(result ?? state);
    withdrawalStatus.textContent = withdrawalMessage(result);
  }
  async function confirmWithdrawal(event) {
    if (!event.isTrusted || destroyed || withdrawStep !== 'confirm' || !withdrawalContext(state)) return;
    const submitted = ++withdrawRevision;
    withdrawStep = 'sending';
    withdrawalStatus.textContent = '正在等待服务端确认撤回…';
    paintWithdrawal();
    const result = await send('withdraw', currentWithdrawal());
    if (destroyed || submitted !== withdrawRevision) return;
    withdrawStep = 'idle';
    render(result ?? state);
    withdrawalStatus.textContent = withdrawalMessage(result);
  }
  function cancelWithdrawal(event) {
    if (event.isTrusted && withdrawStep === 'confirm') { resetWithdrawal(true); withdrawStart.focus(); }
  }

  function clearReading(notify) {
    serial++;
    readAt = undefined;
    preparing = false;
    sending = false;
    if (timer) clearInterval(timer);
    timer = undefined;
    accept.disabled = true;
    if (notify) void send('abandon');
  }

  function tick() {
    const remaining = readAt === undefined ? 5000 : Math.max(0, 5000 - (performance.now() - readAt));
    accept.disabled = sending || !state?.canSign || remaining > 0 || !navigator.onLine || collapsed;
    timing.textContent = !state?.canSign || !navigator.onLine || collapsed ? ''
      : sending ? '正在等待服务端确认…'
        : preparing ? '正在确认阅读进度…'
          : readAt === undefined ? '请先滚动到底部。'
          : remaining > 0 ? '请等待 ' + Math.ceil(remaining / 1000) + ' 秒。' : '请主动点击“读完并同意”。';
    if (remaining === 0 && timer) { clearInterval(timer); timer = undefined; }
  }

  async function noteBottom() {
    if (destroyed || collapsed || preparing || readAt !== undefined || !state?.canSign || !navigator.onLine
      || body.scrollTop + body.clientHeight < body.scrollHeight - 2 || !body.clientHeight) return;
    const reading = ++serial;
    preparing = true;
    tick();
    const doc = state.document;
    const ready = await send('prepare', { version: doc.version, hash: doc.hash });
    if (destroyed || reading !== serial) return;
    preparing = false;
    if (!ready?.canSign || ready.scope !== state.scope || ready.document?.hash !== doc.hash) {
      readAt = undefined;
      tick();
      return;
    }
    readAt = performance.now();
    timer = setInterval(tick, 150);
    tick();
  }

  function render(next) {
    if (destroyed) return;
    // An upgraded profile can still emit a view carrying the old bundled placeholder.
    if (next?.document?.offlineOnly === true) next = {
      ...next, document: null, phase: 'unavailable', acceptedVersion: null, canSign: false
    };
    const previousIdentity = identity;
    const nextDoc = next?.document;
    identity = nextDoc ? [next?.scope, nextDoc.version, nextDoc.hash].join(':') : '';
    if (identity !== previousIdentity || !next?.canSign) clearReading(false);
    if (identity !== previousIdentity) {
      summary.textContent = nextDoc ? '版本 ' + nextDoc.version + ' · ' + nextDoc.summary : '';
      body.textContent = nextDoc?.body ?? '';
      body.scrollTop = 0;
      collapsed = false;
    }
    state = next;
    if (identity !== previousIdentity) resetWithdrawal(false);
    else if (!withdrawalContext(state) && (withdrawStep === 'prepare' || withdrawStep === 'confirm')) resetWithdrawal(true);
    paintWithdrawal();
    const phase = state?.phase;
    const signed = phase === 'accepted' && navigator.onLine;
    host.hidden = !internal && (signed || phase === 'host' || phase === 'disabled');
    reopen.hidden = !collapsed;
    card.hidden = collapsed;
    body.hidden = !nextDoc;
    accept.hidden = signed || !next?.canSign;
    retry.hidden = signed;
    dismiss.hidden = internal || signed;
    if (sourceBase && next?.serviceBase && sourceBase !== shadow.activeElement && sourceBase.dataset.configured !== next.serviceBase) {
      sourceBase.value = next.serviceBase;
      sourceBase.dataset.configured = next.serviceBase;
    }
    const onlineRequired = '首次必须联网获取并签署当前协议，确认前无法使用受限功能。';
    const offlineStatus = nextDoc ? '当前离线，已缓存的协议仅供阅读；无法签署或使用受限功能。' : onlineRequired;
    status.textContent = !navigator.onLine ? offlineStatus : ({
      accepted: '服务端已确认同意当前版本。',
      pending: next?.acceptedVersion ? '协议已更新，请重新阅读并签署后再使用题库。' : '请完整阅读并同意后再使用题库。',
      'not-published': '服务端尚未发布协议。请稍后重试；暂不能签署或使用受限功能。',
      'version-changed': '服务端版本已变更。保留原正文只读，请重新获取。',
      'submit-failed': '未能确认签署。请重新获取，并在确认后主动重试。',
      contract: '正文或摘要未通过校验。保留原正文只读，请稍后重试。',
      unavailable: '暂时无法确认服务端状态。' + (nextDoc ? '保留原正文只读。' : '') + connectionHint,
      offline: offlineStatus,
      configuration: '无法验证当前题库配置或设备。请核对配置并重试。',
      'device-unavailable': deviceUnavailable,
      'source-unconfirmed': '自定义题库地址尚未确认。请在扩展内部设置页核对并确认地址；尚未发送令牌。',
      disabled: '扩展已停用。',
      host: '此运行模式不使用普通扩展协议页。',
      'host-pending': 'Windows 宿主尚未确认当前授权。请返回 Windows 窗口检查。'
    })[phase] ?? '正在获取当前协议…';
    tick();
    if (next?.canSign && (identity !== previousIdentity || readAt === undefined)) requestAnimationFrame(noteBottom);
  }

  async function onAccept(ev) {
    if (!ev.isTrusted || accept.disabled || !state?.canSign || sending) return;
    sending = true;
    const active = serial;
    const current = state.document;
    tick();
    const result = await send('accept', { version: current.version, hash: current.hash });
    if (destroyed || active !== serial) return;
    sending = false;
    if (result?.resetReading) {
      clearReading(false);
      body.scrollTop = 0;
      render(result);
      if (state?.canSign) timing.textContent = '阅读计时已失效，请重新阅读后再次主动确认。';
      return;
    }
    render(result ?? { ...state, phase: 'submit-failed', canSign: false });
  }
  function onDismiss(ev) {
    if (!ev.isTrusted) return;
    clearReading(true);
    collapsed = true;
    render(state);
    reopen.focus();
  }
  function onReopen(ev) {
    if (!ev.isTrusted) return;
    collapsed = false;
    render(state);
    void send('refresh');
  }
  async function onRetry(ev) {
    if (!ev.isTrusted || destroyed || retry.disabled) return;
    retry.disabled = true;
    try {
      clearReading(true);
      body.scrollTop = 0;
      const active = serial;
      // Recheck live state without waiting for automatic backoff; the worker still enforces rate limits.
      const updated = await send('refresh', { online: true });
      if (!destroyed && active === serial) render(updated);
    } finally {
      if (!destroyed) retry.disabled = false;
    }
  }
  const openSettings = event => { if (event.isTrusted) void send('open-settings'); };
  async function saveSource(event) {
    event.preventDefault();
    if (!event.isTrusted || sourceSave.disabled || destroyed) return;
    sourceSave.disabled = true;
    sourceMessage.textContent = '';
    const request = send('configure-source', { base: sourceBase.value.trim(), key: sourceKey.value.trim() });
    sourceKey.value = '';
    try {
      const updated = await request;
      if (!destroyed) {
        if (updated?.sourceError || !updated) sourceMessage.textContent = updated?.sourceError ?? '无法保存配置，请重试。';
        else if (updated.serviceBase === sourceBase.value.trim().replace(/\/+$/, '')) sourceMessage.textContent = '题库地址已确认。';
      }
    } finally { if (!destroyed) sourceSave.disabled = false; }
  }
  async function sourceAction(event) {
    if (!event.isTrusted || destroyed || sourceSave.disabled) return;
    const clear = event.currentTarget === sourceClear;
    if (!clear && (sourceBase.value.trim() !== (sourceBase.dataset.configured ?? '') || sourceKey.value.trim())) {
      sourceMessage.textContent = '请先确认并保存当前输入，再测试连接。';
      return;
    }
    sourceSave.disabled = sourceProbe.disabled = sourceClear.disabled = true;
    sourceMessage.textContent = '';
    try {
      const result = await send(clear ? 'clear-source-key' : 'diagnose');
      if (destroyed) return;
      if (clear) {
        if (result?.cleared) sourceKey.value = '';
        sourceMessage.textContent = result?.cleared ? '已移除本地令牌，未替你在服务器撤销该令牌。' : '无法移除当前令牌。';
        return;
      }
      const used = Number.isSafeInteger(result?.deviceUsed) && Number.isSafeInteger(result?.deviceLimit)
        ? `（已用 ${result.deviceUsed}/${result.deviceLimit} 台）` : '';
      const messages = { ok: '连接正常，访问令牌有效' + used + '。', 'missing-key': '请先配置访问令牌。',
        'invalid-config': '已保存的题库地址无效：远程使用 HTTPS，本机 127.0.0.1 可用 HTTP。',
        'device-unavailable': deviceUnavailable, 'mode-unavailable': '当前模式不能在此测试题库连接。',
        'source-unconfirmed': '请先确认当前题库地址。',
        'connection-failed': '无法连接题库。' + connectionHint,
        'invalid-key': '访问令牌未获服务器许可。', 'rate-limited': '校验过于频繁，请稍后再试。',
        'device-limit-exceeded': '超出设备数量上限' + used + '。', 'server-error': '无法验证题库服务响应。' };
      sourceMessage.textContent = messages[result?.state] ?? '无法完成连接测试。';
    } finally {
      if (!destroyed) sourceSave.disabled = sourceProbe.disabled = sourceClear.disabled = false;
    }
  }
  sourceProbe?.addEventListener('click', sourceAction);
  sourceClear?.addEventListener('click', sourceAction);
  settings.addEventListener('click', openSettings);
  source?.addEventListener('submit', saveSource);
  body.addEventListener('scroll', noteBottom);
  accept.addEventListener('click', onAccept);
  dismiss.addEventListener('click', onDismiss);
  reopen.addEventListener('click', onReopen);
  retry.addEventListener('click', onRetry);
  withdrawStart?.addEventListener('click', startWithdrawal);
  withdrawConfirm?.addEventListener('click', confirmWithdrawal);
  withdrawCancel?.addEventListener('click', cancelWithdrawal);
  document.body.append(host);
  render(null);
  return {
    render,
    destroy() {
      destroyed = true;
      clearReading(true);
      body.removeEventListener('scroll', noteBottom);
      settings.removeEventListener('click', openSettings);
      source?.removeEventListener('submit', saveSource);
      sourceProbe?.removeEventListener('click', sourceAction);
      sourceClear?.removeEventListener('click', sourceAction);
      accept.removeEventListener('click', onAccept);
      dismiss.removeEventListener('click', onDismiss);
      reopen.removeEventListener('click', onReopen);
      retry.removeEventListener('click', onRetry);
      withdrawStart?.removeEventListener('click', startWithdrawal);
      withdrawConfirm?.removeEventListener('click', confirmWithdrawal);
      withdrawCancel?.removeEventListener('click', cancelWithdrawal);
      host.remove();
    }
  };
};
