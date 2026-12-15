import { SETTINGS_LOCK_KEYS, settingsLocked } from './extension-agreement-core.js';

const homepage = 'https://www.chaoxing.com/';
// Content scripts already consume this key. Only a stored false is off.
const extensionEnabledKey = 'common.settings.extension-enabled';
const diagnosticsStatus = {
  checking: '正在检查协议及服务策略…',
  enabled: '已启用，暂无待回传日志',
  received: '已接收日志',
  pending: '日志待回传',
  unconfirmed: '尚未确认接收，将重试',
  withdrawn: '已撤回协议同意，已停止联网。',
  'withdrawal-unconfirmed': '已暂停联网，请在协议页核对撤回结果。',
  'policy-disabled': '管理员已关闭或当前协议尚未授权回传',
  'waiting-device': '协议已签收，等待扩展设备就绪。',
  'waiting-agreement': '请先确认当前用户协议。',
  'host-unavailable': '当前宿主未提供可信诊断授权',
  unconfigured: '需要配置 HTTPS 题库地址和有效的访问令牌。',
  unavailable: '暂时无法确认服务状态。可重新打开扩展面板检查。'
};
const has = (object, key) => Object.prototype.hasOwnProperty.call(object, key);

function bindPreference(id, key, description) {
  const input = document.getElementById(id);
  const status = document.getElementById(id + '-state');
  const retry = document.getElementById(id + '-retry');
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
    input.disabled = false;
    document.body.dataset.extensionEnabled = enabled ? 'true' : 'false';
    show('ready', enabled ? '已启用' : '已关闭');
  }
  async function refresh() {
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
      renderExtensionEnabled(saved);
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
    revision++;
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
    else renderExtensionEnabled(saved);
  });
  retry.addEventListener('click', () => void refresh());
  void refresh();
  return refresh;
}

const refreshExtension = bindPreference('extension-enabled', extensionEnabledKey, '扩展');
const ordinaryNative = chrome.runtime.getManifest?.()?.version_name === '普通 Windows 原生通道 v1';
document.querySelector('.local-links').hidden = ordinaryNative;
const website = document.getElementById('open-chaoxing');
const settings = document.getElementById('open-settings');
const lockHint = document.getElementById('settings-lock-hint');
let linksRevision = 0;
function renderLinks(locked) {
  lockHint.hidden = !locked;
  if (locked) {
    settings.removeAttribute('href');
    settings.setAttribute('aria-disabled', 'true');
  } else {
    settings.href = './extension-tiku-settings.html';
    settings.removeAttribute('aria-disabled');
  }
}
async function refreshLinks() {
  const revision = ++linksRevision;
  let locked = true;
  try { locked = settingsLocked(await chrome.storage.local.get(SETTINGS_LOCK_KEYS)); }
  catch { /* Keep navigation disabled if the local state is unavailable. */ }
  if (revision === linksRevision) renderLinks(locked);
}
if (!ordinaryNative) void refreshLinks();
website.addEventListener('click', event => {
  if (event.isTrusted) chrome.tabs.create({ url: homepage });
});
const status = document.getElementById('diagnostics-state');
let inspection = 0;
async function refreshDiagnostics() {
  const current = ++inspection;
  let phase = 'unavailable';
  try {
    const result = await chrome.runtime.sendMessage({ kind: 'chaoxing-plus:extension-diagnostics', op: 'inspect' });
    if (typeof result?.state === 'string' && has(diagnosticsStatus, result.state)) phase = result.state;
  } catch { /* A worker failure cannot confirm a diagnostic state. */ }
  if (current !== inspection) return;
  status.dataset.phase = phase;
  status.textContent = diagnosticsStatus[phase];
}
if (ordinaryNative) {
  document.getElementById('diagnostics-hint').hidden = true;
  status.dataset.phase = 'host-managed';
  status.textContent = '必要诊断由 Windows 客户端按协议回传，撤回同意后停止。';
} else {
  void refreshDiagnostics();
}
chrome.storage.onChanged?.addListener((changes, area) => {
  if (area !== 'local') return;
  if (has(changes, extensionEnabledKey)) void refreshExtension();
  if (!ordinaryNative && SETTINGS_LOCK_KEYS.some(key => has(changes, key))) {
    if (SETTINGS_LOCK_KEYS.some(key => changes[key]?.newValue !== undefined)) {
      ++linksRevision;
      renderLinks(true);
    } else void refreshLinks();
  }
  if (!ordinaryNative && ['agreement.view.v1', 'agreement.diagnostics-withdrawal-fence.v1', 'agreement.withdrawal-hold.v1',
    'common.settings.tiku-adapter.baseurl', 'common.settings.tiku-adapter.key', 'common.settings.device-id']
    .some(key => has(changes, key))) void refreshDiagnostics();
});
