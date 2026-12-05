import { AGREEMENT_VIEW_KEY } from './extension-agreement-core.js';
import { DEEP_THINKING_KEYS, DEEP_THINKING_KIND, DEEP_THINKING_SETTINGS_PAGE } from './extension-deep-thinking.js';

const section = document.getElementById('deep-thinking-settings');
if (section && window === window.top && location.href === chrome.runtime.getURL(DEEP_THINKING_SETTINGS_PAGE)) {
  const Swal = window.Swal;
  const description = document.getElementById('deep-thinking-description');
  const status = document.getElementById('deep-thinking-status');
  const notice = document.getElementById('deep-thinking-notice');
  let state, generation = 0, pending = false, active = false, opened = false;
  let trustedChoice;

  function render() {
    status.textContent = !state ? '正在读取设置，或暂时无法读取。'
      : !state.allowed ? '当前无法更改。请先在扩展中确认用户协议，并确保扩展已启用。'
      : !state.prompted ? '尚未记录明确选择。'
      : state.enabled ? '深度思考已开启。' : '深度思考已关闭。';
  }
  async function refresh() {
    if (!active) return;
    const request = ++generation;
    state = undefined;
    render();
    let savedState;
    try {
      savedState = await chrome.runtime.sendMessage({ kind: DEEP_THINKING_KIND, operation: 'inspect' });
    } catch { /* No choice is available without a successful read. */ }
    if (!active || request !== generation) return;
    state = savedState;
    render();
    if (state?.allowed === true && !opened) void showChoice();
  }
  async function choose(enabled) {
    const trusted = trustedChoice === enabled;
    trustedChoice = undefined;
    if (!trusted || !active || pending) return false;
    Swal.resetValidationMessage();
    if (state?.allowed !== true) {
      Swal.showValidationMessage('当前无法更改，请稍后重试。');
      return false;
    }
    const record = state;
    if (record.prompted && record.enabled === enabled) {
      notice.textContent = '当前已是此设置，可以关闭此页。';
      return true;
    }
    pending = true;
    const closeButton = Swal.getCloseButton();
    closeButton.disabled = true;
    notice.textContent = '';
    let saved = false;
    try {
      const response = await chrome.runtime.sendMessage({ kind: DEEP_THINKING_KIND,
        operation: record.prompted ? 'change' : 'choose', expected: record.enabled, enabled });
      saved = response?.saved === true;
    } catch { /* Report failure and wait for another explicit choice. */ }
    pending = false;
    closeButton.disabled = false;
    await refresh();
    notice.textContent = saved ? '已同步共享设置，可以关闭此页。' : '未能保存选择，请重试。';
    if (!saved && active) Swal.showValidationMessage(notice.textContent);
    return saved;
  }

  function guardChoice(button, id, enabled) {
    button.id = id;
    // SweetAlert2's preConfirm/preDeny receive a value, not the click event.
    // Guard the original event here; keyboard activation of a button is trusted too.
    button.addEventListener('click', event => {
      if (event.isTrusted) trustedChoice = enabled;
      else {
        event.preventDefault();
        event.stopImmediatePropagation();
      }
    }, { capture: true });
  }

  async function showChoice() {
    opened = true;
    try {
      const result = await Swal.fire({
        titleText: '深度思考设置',
        text: description.textContent,
        width: 'min(464px, calc(100vw - 32px))',
        heightAuto: false,
        confirmButtonText: '立即开启',
        confirmButtonColor: '#452bb3',
        showDenyButton: true,
        denyButtonText: state.prompted ? '关闭深度思考' : '暂不开启',
        showCloseButton: true,
        closeButtonAriaLabel: '关闭深度思考设置',
        allowOutsideClick: false,
        allowEscapeKey: () => !pending,
        focusConfirm: false,
        showLoaderOnConfirm: true,
        showLoaderOnDeny: true,
        willOpen() {
          guardChoice(Swal.getConfirmButton(), 'deep-thinking-enable', true);
          guardChoice(Swal.getDenyButton(), 'deep-thinking-disable', false);
        },
        preConfirm: () => choose(true),
        preDeny: () => choose(false),
      });
      if (result.isDismissed && !pending) notice.textContent = '没有更改设置，可以关闭此页。';
      if (!pending && (result.isConfirmed || result.isDenied || result.isDismissed)) window.close();
    } catch {
      notice.textContent = '未能显示设置弹窗，请关闭此页后重试。';
    }
  }
  const watched = [...DEEP_THINKING_KEYS, AGREEMENT_VIEW_KEY, 'common.settings.extension-enabled',
    'common.settings.device-instance', 'common.settings.tiku-adapter.script-identity'];
  const changed = (changes, area) => {
    if (area === 'local' && watched.some(key => key in changes)) void refresh();
  };
  function mount() {
    active = true;
    chrome.storage.onChanged.addListener(changed);
    void refresh();
  }
  window.addEventListener('focus', refresh);
  window.addEventListener('pagehide', () => {
    active = false;
    ++generation;
    chrome.storage.onChanged.removeListener(changed);
  });
  window.addEventListener('pageshow', event => { if (event.persisted) mount(); });
  mount();
}
