import { DIAGNOSTICS_OPT_OUT } from './extension-agreement-core.js';

const homepage = 'https://www.chaoxing.com/';
// Content scripts already consume this key. Only a stored false is off.
const extensionEnabledKey = 'common.settings.extension-enabled';
const diagnosticsStatus = {
  checking: '正在检查协议及服务策略…',
  enabled: '已启用，暂无待回传日志',
  received: '已接收日志',
  pending: '日志待回传',
  unconfirmed: '尚未确认接收，将重试',
  'opted-out': '已关闭诊断回传',
  'policy-disabled': '管理员已关闭或当前协议尚未授权回传',
  'waiting-agreement': '请先确认当前用户协议，再启用诊断回传。',
  'host-unavailable': '当前宿主未提供可信诊断授权',
  unconfigured: '尚未配置题库服务或扩展已关闭',
  unavailable: '暂时无法确认服务状态。可重新打开扩展面板检查。'
};
const has = (object, key) => Object.prototype.hasOwnProperty.call(object, key);

function bindPreference(id, key, description, inspect) {
  const input = document.getElementById(id);
  const statePrefix = inspect ? 'diagnostics' : id;
  const status = document.getElementById(statePrefix + '-state');
  const retry = document.getElementById(statePrefix + '-retry');
  let saved;
  let writing = false;
  let refreshQueued = false;
  let revision = 0;
  function show(phase, text, canRetry = false) {
    status.dataset.phase = phase;
    status.textContent = text;
    retry.hidden = !canRetry;
  }
  function renderExtensionEnabled(enabled) {
    input.checked = enabled;
    document.body.dataset.extensionEnabled = enabled ? 'true' : 'false';
    show('ready', enabled ? '已启用' : '已关闭');
  }
  async function renderSaved(current, allowInspect = true) {
    input.checked = saved;
    input.disabled = false;
    if (!inspect) {
      renderExtensionEnabled(saved);
      return;
    }
    if (!saved) {
      show('opted-out', diagnosticsStatus['opted-out']);
      return;
    }
    if (!allowInspect) {
      show('local-ready', '已读取诊断设置。重新打开面板可检查服务状态。');
      return;
    }
    show('checking', diagnosticsStatus.checking);
    let phase = 'unavailable';
    try {
      const result = await inspect();
      if (typeof result?.state === 'string' && has(diagnosticsStatus, result.state)) phase = result.state;
    } catch {
      // A service failure is not evidence that the saved preference is off.
    }
    if (current === revision) show(phase, diagnosticsStatus[phase]);
  }
  async function refresh(allowInspect = true) {
    if (writing) {
      refreshQueued = true;
      return;
    }
    const current = ++revision;
    input.disabled = true;
    show('loading', '正在加载' + description + '设置…');
    try {
      const stored = await chrome.storage.local.get(key);
      if (current !== revision) return;
      if (!stored || typeof stored !== 'object') throw new Error('missing stored preferences');
      saved = stored?.[key] !== false;
      await renderSaved(current, allowInspect);
    } catch {
      if (current !== revision) return;
      // Retain the last display value, but require a fresh read before editing.
      input.checked = saved === true;
      show('unavailable', '暂时无法加载' + description + '设置，请重试。', true);
    }
  }
  input.addEventListener('change', async () => {
    if (input.disabled || writing || typeof saved !== 'boolean') return;
    const desired = input.checked;
    const current = ++revision;
    input.checked = saved;
    input.disabled = true;
    writing = true;
    refreshQueued = false;
    show('saving', '正在保存…');
    try {
      await chrome.storage.local.set({ [key]: desired });
    } catch {
      const changed = refreshQueued;
      writing = refreshQueued = false;
      input.disabled = changed;
      show('error', changed
        ? '保存失败。设置已在其他窗口更改，请重新读取。'
        : '保存失败，保留上次设置。请重试。', true);
      return;
    }
    saved = desired;
    const changed = refreshQueued;
    writing = refreshQueued = false;
    if (changed) void refresh();
    else await renderSaved(current);
  });
  // A diagnostics inspect can wake its existing transport. A new retry
  // only rereads local settings; it must not dispatch a worker message.
  retry.addEventListener('click', () => void refresh(false));
  void refresh();
  return refresh;
}

document.getElementById('open-chaoxing')?.addEventListener('click', () => {
  chrome.tabs.create({ url: homepage });
});

const refreshExtension = bindPreference('extension-enabled', extensionEnabledKey, '扩展');
const ordinaryNative = chrome.runtime.getManifest?.()?.version_name === '普通 Windows 原生通道 v1';
const agreementLink = document.getElementById('open-agreement');
if (agreementLink) agreementLink.hidden = ordinaryNative;
let refreshDiagnostics;
if (ordinaryNative) {
  document.getElementById('diagnostics-control').hidden = true;
  document.getElementById('diagnostics-hint').hidden = true;
  const status = document.getElementById('diagnostics-state');
  status.dataset.phase = 'host-managed';
  status.textContent = '普通 Windows 诊断回传请在宿主窗口管理；浏览器不发送诊断。';
} else {
  refreshDiagnostics = bindPreference('diagnostics-enabled', DIAGNOSTICS_OPT_OUT, '诊断',
    () => chrome.runtime.sendMessage({ kind: 'chaoxing-plus:extension-diagnostics', op: 'inspect' }));
}
chrome.storage.onChanged?.addListener((changes, area) => {
  if (area !== 'local') return;
  if (has(changes, extensionEnabledKey)) void refreshExtension();
  if (refreshDiagnostics && [DIAGNOSTICS_OPT_OUT, 'agreement.view.v1',
    'common.settings.tiku-adapter.baseurl', 'common.settings.tiku-adapter.key', 'common.settings.device-id']
    .some(key => has(changes, key))) void refreshDiagnostics();
});
