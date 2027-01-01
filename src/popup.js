import {
  AGREEMENT_VIEW_KEY, AGREEMENT_WITHDRAWAL_HOLD_KEY, DIAGNOSTICS_WITHDRAWAL_FENCE,
  SETTINGS_LOCK_KEYS, settingsLocked
} from './extension-agreement-core.js';
import { DEEP_THINKING_KEYS, readDeepThinkingState } from './extension-deep-thinking.js';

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
  unconfigured: '请在题库设置里核对地址和访问令牌。',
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
const agreement = document.getElementById('agreement-state');
const status = document.getElementById('diagnostics-state');
const thinking = document.getElementById('thinking-state');
const guide = document.getElementById('thinking-help');
const thinkingHelp = guide.textContent;
const overviewKeys = [...SETTINGS_LOCK_KEYS, AGREEMENT_VIEW_KEY, ...DEEP_THINKING_KEYS];
const agreementStatus = {
  pending: '请打开协议页阅读并签署',
  accepted: '本机已有签收记录',
  'accepted-offline': '已有签收记录，待联网复核',
  'sync-pending': '已在本机记录，待服务器确认',
  withdrawn: '已撤回同意',
  'withdrawal-unconfirmed': '已暂停联网，请核对撤回结果',
  offline: '离线，暂时无法核对协议',
  'not-published': '服务端尚未发布协议',
  'version-changed': '协议已更新，请重新查看',
  'source-unconfirmed': '请先在题库设置里确认地址',
  configuration: '请先检查题库设置',
  contract: '协议校验失败，请重新查看',
  unavailable: '暂时无法确认，请查看用户协议'
};
// This is presentation only. A saved view never proves live access to the service.
function agreementPhase(values, locked) {
  const hold = values?.[AGREEMENT_WITHDRAWAL_HOLD_KEY];
  if (hold !== undefined) return hold === 'withdrawn' ? hold : 'withdrawal-unconfirmed';
  const view = values?.[AGREEMENT_VIEW_KEY];
  const phase = view?.consentPending === true ? 'sync-pending' : view?.phase;
  if (locked) return phase === 'sync-pending' ? phase : 'unavailable';
  if (phase === 'accepted' || phase === 'accepted-offline') {
    if (view.publicReadOnly || typeof view.acceptedVersion !== 'string' || !view.acceptedVersion
      || view.document?.version !== view.acceptedVersion || typeof view.document.body !== 'string') return 'unavailable';
    if (!navigator.onLine) return 'accepted-offline';
  }
  return typeof phase === 'string' && has(agreementStatus, phase) ? phase : 'unavailable';
}
function renderDiagnostics() {
  const phase = status.dataset.phase;
  const consent = agreement.dataset.phase;
  // Older notices may have a valid local receipt without diagnostic permission.
  if (phase === 'waiting-agreement' && (consent === 'accepted' || consent === 'accepted-offline')) {
    status.textContent = '尚未确认诊断回传授权';
  } else if (phase === 'waiting-agreement' && consent === 'sync-pending') {
    status.textContent = '等待签收记录同步';
  } else status.textContent = diagnosticsStatus[phase];
}
let overviewRevision = 0;
function renderOverview(values) {
  const locked = settingsLocked(values);
  const phase = agreementPhase(values, locked);
  agreement.dataset.phase = phase;
  agreement.textContent = agreementStatus[phase];
  renderDiagnostics();
  const choice = readDeepThinkingState(values);
  thinking.textContent = !values ? '暂不可用' : choice.prompted
    ? (choice.enabled ? '已开启' : '已关闭') : (choice.enabled ? '已开启（旧设置）' : '未选择');
  const signed = phase === 'accepted' || phase === 'accepted-offline';
  guide.textContent = signed ? thinkingHelp : '答题设置暂不可用。请先查看用户协议，确认签收状态。';
  lockHint.hidden = signed;
  if (!signed) {
    lockHint.textContent = !values ? '暂时无法读取本机记录，请重新打开扩展面板。'
      : phase === 'sync-pending' ? '本机题库设置可用。服务器确认签收后，才可联网使用题库。'
      : '本机题库设置可用。联网使用题库前，请打开“查看用户协议”确认当前协议。';
  }
}
async function refreshOverview() {
  const revision = ++overviewRevision;
  let values;
  try {
    const stored = await chrome.storage.local.get(overviewKeys);
    if (stored && typeof stored === 'object' && !Array.isArray(stored)) values = stored;
  } catch { /* Unavailable presentation data does not authorize learning actions. */ }
  if (revision === overviewRevision) renderOverview(values);
}
if (ordinaryNative) {
  agreement.textContent = '由 Windows 客户端管理';
  thinking.textContent = '由 Windows 客户端管理';
  guide.textContent = '请在 Windows 客户端中选择深度思考，再新建浏览器会话。';
} else {
  settings.href = './extension-tiku-settings.html';
  void refreshOverview();
  document.getElementById('extension-enabled-retry').addEventListener('click', refreshOverview);
  window.addEventListener('offline', refreshOverview);
  window.addEventListener('online', refreshOverview);
}
website.addEventListener('click', event => {
  if (event.isTrusted) chrome.tabs.create({ url: homepage });
});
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
  renderDiagnostics();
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
  if (!ordinaryNative && overviewKeys.some(key => has(changes, key))) void refreshOverview();
  if (!ordinaryNative && [AGREEMENT_VIEW_KEY, DIAGNOSTICS_WITHDRAWAL_FENCE, AGREEMENT_WITHDRAWAL_HOLD_KEY,
    'common.settings.tiku-adapter.baseurl', 'common.settings.tiku-adapter.key', 'common.settings.device-id']
    .some(key => has(changes, key))) void refreshDiagnostics();
});

// This optional grant does not itself authorize collection or a particular tab.
if (chrome.permissions?.contains) {
  const grant = { permissions: ['activeTab'] };
  const button = document.getElementById('capture-permission');
  const hint = document.getElementById('capture-state');
  let enabled = false;
  const refreshCapture = async () => {
    enabled = await chrome.permissions.contains(grant);
    button.textContent = enabled ? '关闭前台截图补救' : '允许前台截图补救';
    hint.textContent = enabled ? '已允许' : '未允许';
    document.getElementById('capture-guide').hidden = false;
  };
  button.addEventListener('click', async event => {
    if (!event.isTrusted || button.disabled) return;
    button.disabled = true;
    try {
      if (enabled) await chrome.permissions.remove(grant);
      else await chrome.permissions.request(grant);
      await refreshCapture();
    } catch { hint.textContent = '设置失败，请重试'; }
    finally { button.disabled = false; }
  });
  void refreshCapture().catch(() => {});
}
