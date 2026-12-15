import {
  AGREEMENT_CONFIG_KEYS, AGREEMENT_VIEW_KEY, LEARNING_ENABLED_KEY, SETTINGS_LOCK_KEYS
} from './extension-agreement-core.js';
import {
  DEEP_THINKING_KEYS, DEEP_THINKING_KIND, DEEP_THINKING_SETTINGS_PAGE, isDeepThinkingTarget
} from './extension-deep-thinking.js';

if (window.parent !== window && window.parent === window.top
  && location.href === chrome.runtime.getURL(DEEP_THINKING_SETTINGS_PAGE)) {
  const Swal = window.Swal;
  const description = document.getElementById('deep-thinking-description');
  const watched = [
    ...DEEP_THINKING_KEYS, ...AGREEMENT_CONFIG_KEYS, AGREEMENT_VIEW_KEY, LEARNING_ENABLED_KEY
  ];
  let token, parentOrigin, state, observer, observedPopup, visibleSince;
  let active = false, opened = false, pending = false;
  let trustedChoice, readyTimer, generation = 0;

  function notify(action) {
    window.parent.postMessage({ kind: DEEP_THINKING_KIND, action }, parentOrigin);
  }
  function refreshButtons() {
    if (pending) return;
    const ready = visibleSince !== undefined && performance.now() - visibleSince >= 500;
    for (const button of [Swal.getConfirmButton(), Swal.getDenyButton()]) {
      if (button) button.disabled = !ready;
    }
  }
  function stopVisibility() {
    clearTimeout(readyTimer);
    visibleSince = undefined;
    observer?.disconnect();
  }
  function finish() {
    if (!active) return;
    active = false;
    ++generation;
    stopVisibility();
    chrome.storage.onChanged.removeListener(changed);
    Swal.close();
    notify('close');
  }
  async function refresh() {
    if (!active) return;
    const request = ++generation;
    let savedState;
    try {
      savedState = await chrome.runtime.sendMessage({ kind: DEEP_THINKING_KIND, operation: 'inspect', token });
    } catch { /* No choice is available without a successful read. */ }
    if (!active || request !== generation) return;
    state = savedState;
    if (state?.allowed !== true) finish();
    else if (!opened) void showChoice();
  }

  function updateVisibility(entries) {
    for (const entry of entries) {
      if (entry.target !== observedPopup) continue;
      if (entry.isVisible !== true || entry.intersectionRatio < 0.99) {
        visibleSince = undefined;
        clearTimeout(readyTimer);
      } else if (visibleSince === undefined) {
        visibleSince = performance.now();
        readyTimer = setTimeout(refreshButtons, 510);
      }
    }
    refreshButtons();
  }
  function watchVisibility(popup) {
    stopVisibility();
    observedPopup = popup;
    refreshButtons();
    // The host controls the embedding page. Require the browser's visibility
    // signal for the actual notice and buttons, not geometry alone.
    if (typeof IntersectionObserverEntry === 'undefined' || !('isVisible' in IntersectionObserverEntry.prototype)) {
      Swal.showValidationMessage('浏览器无法验证弹窗是否完整可见，暂不能更改。');
      return;
    }
    observer = new IntersectionObserver(updateVisibility, { trackVisibility: true, delay: 100, threshold: [0.99] });
    observer.observe(popup);
  }
  function canChoose() {
    if (observer) updateVisibility(observer.takeRecords());
    return active && !pending && state?.allowed === true && navigator.onLine
      && document.visibilityState === 'visible' && document.hasFocus()
      && visibleSince !== undefined && performance.now() - visibleSince >= 500;
  }
  async function choose(enabled) {
    const trusted = trustedChoice === enabled;
    trustedChoice = undefined;
    if (!trusted || !canChoose()) return false;
    Swal.resetValidationMessage();
    const record = state;
    if (record.prompted && record.enabled === enabled) return true;
    pending = true;
    const closeButton = Swal.getCloseButton();
    closeButton.disabled = true;
    let saved = false;
    try {
      const response = await chrome.runtime.sendMessage({ kind: DEEP_THINKING_KIND, token, enabled,
        ...(record.prompted ? { operation: 'change', expected: record.enabled } : { operation: 'choose' }) });
      saved = response?.saved === true;
    } catch { /* Report failure and wait for another explicit choice. */ }
    pending = false;
    closeButton.disabled = false;
    if (!saved && active) {
      await refresh();
      if (active) Swal.showValidationMessage('未能保存选择，请重试。');
    }
    return saved;
  }

  function guardChoice(button, id, enabled) {
    button.id = id;
    // Guard the original click (trusted keyboard activation is a click too),
    // before SweetAlert2's preConfirm/preDeny invoke the worker.
    button.addEventListener('click', event => {
      if (event.isTrusted && canChoose()) trustedChoice = enabled;
      else {
        event.preventDefault();
        event.stopImmediatePropagation();
      }
    }, { capture: true });
  }

  async function showChoice() {
    opened = true;
    try {
      await Swal.fire({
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
        didOpen(popup) {
          watchVisibility(popup);
          notify('ready');
        },
        preConfirm: () => choose(true),
        preDeny: () => choose(false),
      });
    } finally {
      finish();
    }
  }

  const changed = (changes, area) => {
    if (area !== 'local') return;
    if (SETTINGS_LOCK_KEYS.some(key => changes[key]?.newValue !== undefined)) finish();
    else if (watched.some(key => key in changes)) void refresh();
  };
  window.addEventListener('message', event => {
    if (token || event.source !== window.parent || !isDeepThinkingTarget(event.origin)
      || event.data?.kind !== DEEP_THINKING_KIND || event.data.action !== 'mount'
      || typeof event.data.token !== 'string' || !/^[a-f0-9-]{36}$/.test(event.data.token)) return;
    token = event.data.token;
    parentOrigin = event.origin;
    active = true;
    chrome.storage.onChanged.addListener(changed);
    void refresh();
  });
  window.addEventListener('resize', () => {
    if (active && observedPopup) watchVisibility(observedPopup);
  });
  window.addEventListener('pagehide', finish);
}
