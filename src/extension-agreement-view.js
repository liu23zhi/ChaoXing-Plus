// This renderer runs in extension-owned contexts: the isolated content world or the internal page.
const mountCxAgreement = ({ internal, send }) => {
  const host = document.createElement('div');
  host.id = 'cx-plus-agreement';
  host.hidden = !internal;
  const shadow = host.attachShadow({ mode: 'open' });
  const styles = new CSSStyleSheet();
  styles.replaceSync(`

    :host {
      all: initial; position: fixed; inset: auto max(12px, 4vw) 16px auto; z-index: 2147483647;
      display: block; color-scheme: light; color: #1c1c1c;
      font: 14px/1.65 system-ui, "PingFang SC", "Microsoft YaHei UI", "Noto Sans CJK SC", sans-serif;
      overflow-wrap: anywhere;
    }
    :host([hidden]), [hidden] { display: none !important; }
    :host([data-internal]) { position: relative; inset: auto; margin: 5vh auto; width: min(840px, 94vw); }
    .card {
      box-sizing: border-box; width: min(500px, 92vw); padding: 20px;
      background: #fff; border: 1px solid #e3e3e3; border-radius: 16px;
      box-shadow: 0 8px 28px #00000014, 0 2px 6px #00000008;
    }
    :host(:not([data-internal])) .card {
      max-height: calc(100vh - 32px); max-height: calc(100dvh - 32px);
      overflow: auto; overscroll-behavior: contain;
    }
    :host([data-internal]) .card { width: 100%; padding: clamp(16px, 4vw, 32px); }
    h2, p { margin: 0 0 10px; }
    h2 { font-size: 21px; line-height: 1.4; }
    .summary, .timing { color: #646464; font-size: 13px; }
    .body {
      box-sizing: border-box; white-space: pre-wrap; overflow: auto; overscroll-behavior: contain;
      background: #fafafa; border: 1px solid #e3e3e3; border-radius: 10px;
      padding: clamp(12px, 3vw, 20px); max-height: min(45vh, 480px);
      line-height: 1.85; scrollbar-width: thin; scrollbar-color: #bdbdbd transparent;
    }
    .timing:not(:empty), .withdraw-status:not(:empty) { margin-top: 12px; }
    footer, .withdraw-controls { display: flex; gap: 8px; flex-wrap: wrap; margin-top: 16px; }
    footer:empty, p:empty { margin: 0; }
    .withdraw-controls { padding-top: 16px; border-top: 1px solid #e3e3e3; }
    .withdraw-prompt { width: 100%; margin: 0; }
    button {
      cursor: pointer; min-height: 38px; border: 1px solid #d8d8d8; border-radius: 9px; padding: 6px 13px;
      color: #1c1c1c; background: #fff; font: inherit; font-weight: 550;
    }
    button:focus-visible, .body:focus-visible { outline: 2px solid #1c1c1c; outline-offset: 2px; }
    button:enabled:hover { background: #f6f6f6; border-color: #bdbdbd; }
    button:disabled { cursor: default; background: #f6f6f6; color: #707070; border-color: #e3e3e3; }
    .accept:enabled { color: #fff; background: #1c1c1c; border-color: #1c1c1c; }
    .accept:enabled:hover { background: #383838; }
    .withdraw-start, .withdraw-confirm:enabled { color: #9c2943; }
    .withdraw-confirm:enabled { background: #fff2f4; border-color: #d8a5af; }
    .reopen { box-shadow: 0 2px 8px #00000014; }
    @media (max-width: 420px), (max-height: 480px) {
      .card { padding: 14px; }
      h2 { font-size: 18px; }
      button { padding-inline: 10px; font-size: 13px; }
    }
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
  const retry = create('button', 'retry', '重新获取', controls);
  const dismiss = create('button', 'dismiss', '暂不同意', controls);
  for (const node of [accept, retry, dismiss, reopen]) node.type = 'button';
  dismiss.hidden = internal;
  // Optional controls exist only on the private extension reader; a website
  // or the content overlay must never be able to confirm a withdrawal.
  const withdrawPanel = internal ? create('section', 'withdraw-controls', '', card) : undefined;
  const withdrawStart = withdrawPanel ? create('button', 'withdraw-start', '撤回本设备协议同意', withdrawPanel) : undefined;
  const withdrawPrompt = withdrawPanel ? create('p', 'withdraw-prompt',
    '撤回后，扩展将停止自动连接题库服务和回传诊断。本机题库设置仍可编辑。重新签署并经服务器确认后，题库状态和答题设置恢复可用。其他设备和历史记录不受影响。', withdrawPanel) : undefined;
  const withdrawConfirm = withdrawPanel ? create('button', 'withdraw-confirm', '确认撤回本设备', withdrawPanel) : undefined;
  const withdrawCancel = withdrawPanel ? create('button', 'withdraw-cancel', '取消', withdrawPanel) : undefined;
  for (const button of [withdrawStart, withdrawConfirm, withdrawCancel]) if (button) button.type = 'button';
  const withdrawalStatus = internal ? create('p', 'withdraw-status', '', card) : undefined;
  withdrawalStatus?.setAttribute('role', 'status');
  const connectionHint = '请检查网络、题库服务及 HTTPS 证书。';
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
      unconfirmed: '未能确认服务端撤回结果，本机已停止联网。'
    })[result?.withdrawResult] ?? '未能确认服务端撤回结果，本机已停止联网。';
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
      if (state.reconsent && ready && !ready.canSign) { render(ready); return; }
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
    const signedOffline = phase === 'accepted-offline' && Boolean(nextDoc);
    // Keep network/loading/diagnostic states in the manually opened reader.
    // Neither missing proof nor cached read-only text is a reason to cover a page.
    const mayInvite = navigator.onLine && phase === 'pending' && next?.canSign === true
      && nextDoc && next.pendingVersion === nextDoc.version;
    host.hidden = !internal && !(mayInvite || (navigator.onLine && phase === 'host-pending'));
    reopen.hidden = !collapsed;
    card.hidden = collapsed;
    body.hidden = !nextDoc;
    accept.hidden = signed || !next?.canSign;
    const stopped = phase === 'withdrawn' || phase === 'withdrawal-unconfirmed';
    retry.hidden = signed;
    retry.textContent = stopped ? '重新获取并签署协议' : '重新获取';
    dismiss.hidden = internal || signed;
    const onlineRequired = '首次必须联网获取并签署当前协议，确认前无法使用受限功能。';
    const offlineStatus = nextDoc ? '当前离线，已缓存的协议仅供阅读；无法签署或使用受限功能。' : onlineRequired;
    status.textContent = stopped
      ? (phase === 'withdrawn' ? '已撤回本设备同意。' : '未能确认服务端撤回结果。')
        + '扩展已停止连接题库服务。' + (nextDoc ? '以下为本机缓存的协议正文。' : '')
        + (state.reviewFailed ? '重新获取失败，请稍后重试。' : '点击“重新获取并签署协议”将联网核对当前协议。')
      : phase === 'sync-pending' ? '已在本机记录同意，等待同步。服务端确认前，搜题等联网功能仍不可用。'
      : signedOffline ? '暂时无法复核协议，已保留此前签署状态。本地面板可用；联网功能仍需服务端确认。'
      : !navigator.onLine ? offlineStatus : ({
      accepted: '服务端已确认同意当前版本。',
      pending: (next?.acceptedVersion ? '协议已更新，请重新阅读并签署后再使用题库。' : '请完整阅读并同意后再使用题库。')
        + '签署前可在扩展工具栏的「题库设置」中保存服务地址和令牌。',
      'not-published': '服务端尚未发布协议。请稍后重试；暂不能签署或使用受限功能。',
      'version-changed': '服务端版本已变更。保留原正文只读，请重新获取。',
      'submit-failed': '未能确认签署。请重新获取，并在确认后主动重试。',
      contract: '正文或摘要未通过校验。保留原正文只读，请稍后重试。',
      unavailable: '暂时无法确认服务端状态。' + (nextDoc ? '保留原正文只读。' : '') + connectionHint,
      offline: offlineStatus,
      configuration: next?.publicReadOnly ? '已获取当前协议正文。暂不能确认签署状态；请核对悬浮窗中的题库配置后重试。'
        : nextDoc ? '可阅读此前已校验的协议正文，但暂不能确认当前版本或签署状态。'
          : '无法验证当前题库配置或设备。请核对配置并重试。',
      'device-unavailable': '无法读取本地协议设备状态。请重新加载扩展后重试。',
      'source-unconfirmed': '自定义题库地址尚未确认。请在超星页面悬浮窗的「题库配置」中核对并确认地址；尚未发送令牌。',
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
      const resume = internal && (state?.reconsent || ['withdrawn', 'withdrawal-unconfirmed'].includes(state?.phase));
      if (resume && withdrawalStatus) withdrawalStatus.textContent = '';
      const updated = resume ? await send('review-withdrawn') : await send('refresh', { online: true });
      if (!destroyed && active === serial) render(updated);
    } finally {
      if (!destroyed) retry.disabled = false;
    }
  }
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
    reviewingWithdrawal: () => state?.reconsent === true,
    destroy() {
      destroyed = true;
      clearReading(true);
      body.removeEventListener('scroll', noteBottom);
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
