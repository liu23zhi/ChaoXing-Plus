import { AGREEMENT_CONFIG_KEYS, AGREEMENT_KIND, AGREEMENT_VIEW_KEY } from './extension-agreement-core.js';

const main = document.querySelector('main');
if (window.parent !== window && window.parent === window.top
  && location.href === chrome.runtime.getURL('extension-agreement-panel.html')) {
  const style = new CSSStyleSheet();
  style.replaceSync(`

    :root {
      color-scheme: light; background: #fff; color: #1c1c1c;
      font: 14px/1.6 system-ui, "PingFang SC", "Microsoft YaHei UI", "Noto Sans CJK SC", sans-serif;
    }
    body { margin: 0; }
    main { display: grid; grid-template-columns: minmax(0, 1fr); gap: 8px; padding: 12px; overflow-wrap: anywhere; }
    [hidden] { display: none !important; }
    h2 { margin: 0; font-size: 16px; }
    p { margin: 0; }
    .body {
      white-space: pre-wrap; max-height: min(45vh, 240px); overflow: auto; overscroll-behavior: contain;
      box-sizing: border-box; background: #fafafa; border: 1px solid #e3e3e3; border-radius: 9px;
      line-height: 1.8; padding: 12px; scrollbar-width: thin; scrollbar-color: #bdbdbd transparent;
    }
    .hint, .summary, .acceptance-time { color: #646464; font-size: 13px; }
    .actions { display: flex; flex-wrap: wrap; align-items: center; gap: 8px; }
    button, a {
      box-sizing: border-box; min-height: 36px; padding: 6px 12px; border: 1px solid #d8d8d8;
      border-radius: 8px; background: #fff; color: #1c1c1c; font: inherit; font-weight: 550;
    }
    a { display: inline-flex; align-items: center; background: #1c1c1c; color: #fff; border-color: #1c1c1c; text-decoration: none; }
    a:hover { background: #383838; }
    button:enabled { cursor: pointer; }
    button:enabled:hover { background: #f6f6f6; }
    button:disabled { color: #707070; background: #f6f6f6; }
    button:focus-visible, a:focus-visible, .body:focus-visible { outline: 2px solid #1c1c1c; outline-offset: 2px; }
  `);
  document.adoptedStyleSheets = [style];

  const status = main.querySelector('.status');
  const summary = main.querySelector('.summary');
  const body = main.querySelector('.body');
  const receipt = main.querySelector('.acceptance-time');
  const retry = main.querySelector('.retry');
  const messages = {
    accepted: '服务端已确认同意当前版本。',
    'accepted-offline': '暂时无法复核协议。以下正文与同意时间为上次服务端确认记录；联网功能仍需复核。',
    withdrawn: '已撤回同意，扩展已停止连接题库服务。请打开协议页重新签署。',
    'withdrawal-unconfirmed': '未能确认服务端撤回结果，扩展已停止连接题库服务。请打开协议页核对。',
    pending: '可阅读当前协议。请打开协议页完成签署，签署前受限功能不可用。',
    'sync-pending': '已在本机记录，等待同步；服务端确认前联网功能仍不可用。',
    unavailable: '暂时无法获取当前协议，请检查网络或题库连接后重试。',
    offline: '当前离线，无法核实当前协议。已有正文仅供阅读。',
    contract: '正文或摘要未通过校验。此前校验的正文仅供阅读。',
    configuration: '暂时无法确认题库配置或设备状态。请在题库配置中核对设置。',
    'source-unconfirmed': '请先在题库配置中确认题库地址。',
    'device-unavailable': '暂时无法读取本地协议设备状态，请重试。',
    'not-published': '题库尚未发布用户协议。',
    'version-changed': '服务端协议已变更，原正文仅供阅读，请重新获取。',
    'submit-failed': '服务端尚未确认签署。请打开协议页核对或重试。',
    disabled: '当前扩展已停用。',
    host: '当前模式的用户协议由宿主管理。',
  };
  const format = new Intl.DateTimeFormat('zh-CN', {
    dateStyle: 'medium', timeStyle: 'medium'
  });
  let active = false, generation = 0, manual = false, current;

  function paint(view, loading = false) {
    const doc = view?.document?.offlineOnly !== true && typeof view?.document?.body === 'string'
      ? view.document : null;
    let phase = view?.phase;
    if (view?.consentPending === true) phase = 'sync-pending';
    if (!navigator.onLine && phase !== 'sync-pending' && phase !== 'withdrawn' && phase !== 'withdrawal-unconfirmed') {
      phase = doc && (phase === 'accepted' || phase === 'accepted-offline') ? 'accepted-offline' : 'offline';
    }
    status.textContent = Object.hasOwn(messages, phase) ? messages[phase]
      : loading ? '正在获取当前协议…' : '暂时无法核实当前协议，请重新获取。';

    retry.hidden = phase === 'withdrawn' || phase === 'withdrawal-unconfirmed';
    summary.textContent = doc ? '版本 ' + doc.version + ' · ' + doc.summary : '';
    summary.hidden = !doc;
    const text = doc?.body ?? '';
    if (body.textContent !== text) {
      body.textContent = text;
      body.scrollTop = 0;
    }
    body.hidden = !doc;

    const received = typeof view?.acceptedAt === 'string' ? Date.parse(view.acceptedAt) : NaN;
    const confirmed = (phase === 'accepted' || phase === 'accepted-offline') && doc
      && doc.version === view.acceptedVersion && Number.isFinite(received);
    receipt.hidden = !confirmed && phase !== 'accepted' && phase !== 'accepted-offline';
    if (confirmed) {
      const time = document.createElement('time');
      time.dateTime = view.acceptedAt;
      time.textContent = format.format(received);
      receipt.replaceChildren(phase === 'accepted-offline' ? '上次确认同意时间：' : '同意时间：', time);
    } else {
      receipt.textContent = '同意时间：服务端未提供';
    }
  }

  async function read(operation, online = false) {
    const serial = ++generation;
    let result;
    try {
      result = await chrome.runtime.sendMessage({ kind: AGREEMENT_KIND, operation, ...(online ? { online: true } : {}) });
    } catch { /* A previously closed context is not a valid source. */ }
    if (active && serial === generation) {
      current = result;
      paint(current);
    }
  }

  const changed = (changes, area) => {
    if (!active || area !== 'local') return;
    if (AGREEMENT_CONFIG_KEYS.some(key => Object.hasOwn(changes, key))) {
      // Recheck against the worker's scope, not the values in change events.
      current = undefined;
      paint(undefined, true);
      void read('panel-view');
    } else if (Object.hasOwn(changes, AGREEMENT_VIEW_KEY)) {
      void read('panel-view');
    }
  };
  retry.addEventListener('click', async event => {
    if (!event.isTrusted || !active || manual) return;
    manual = true;
    retry.disabled = true;
    try { await read('refresh', true); }
    finally {
      manual = false;
      retry.disabled = false;
    }
  });
  function mount() {
    if (active) return;
    active = true;
    main.hidden = false;
    chrome.storage.onChanged.addListener(changed);
    paint(undefined, true);
    void read('refresh');
  }
  window.addEventListener('pagehide', () => {
    if (!active) return;
    active = false;
    ++generation;
    current = undefined;
    chrome.storage.onChanged.removeListener(changed);
  });
  window.addEventListener('pageshow', event => { if (event.persisted) mount(); });
  window.addEventListener('offline', event => { if (active && event.isTrusted) paint(current); });
  window.addEventListener('online', event => { if (active && event.isTrusted) void read('refresh'); });
  mount();
}
