(() => {
  const KIND = 'chaoxing-plus:agreement';
  const VIEW = 'agreement.view.v1';
  const DEVICE = 'common.settings.device-id';
  const configKeys = ['common.settings.tiku-adapter.baseurl', 'common.settings.tiku-adapter.key', DEVICE,
    'common.settings.device-instance', 'common.settings.tiku-adapter.script-identity'];
  const learningKey = 'common.settings.extension-enabled';
  const internal = location.href === chrome.runtime.getURL('extension-agreement.html');
  const top = window === window.top;
  let active = false, learningEnabled;
  let view, current, poll, refreshSerial = 0;
  // Isolated, presentation-only signal. The guide waits behind this page's reader;
  // this is not authorization and never exposes a credential or agreement document.
  const presentation = new EventTarget();
  presentation.isAccepted = () => active && current?.phase === 'accepted' && navigator.onLine
    && !globalThis.__CXPLUS_PRIVATE_SETTINGS__?.locked?.();
  // An offline receipt keeps local controls available. A pending click or
  // a public copy of the notice is never a receipt, even for the same version.
  presentation.needsConsent = () => !active || !['accepted', 'accepted-offline'].includes(current?.phase)
    || current.publicReadOnly || current.consentPending || !current.acceptedVersion
    || current.document?.version !== current.acceptedVersion;
  if (top && !internal) globalThis.__CXPLUS_AGREEMENT_PRESENTATION__ = presentation;

  const send = (operation, data) => {
    try {
      return chrome.runtime.sendMessage({ kind: KIND, operation, ...data }).catch(() => null);
    } catch { return Promise.resolve(null); }
  };
  function render(next) {
    // A tab may observe the disconnect before the service worker. Keep its
    // last confirmed presentation, but never leave online-only controls enabled.
    if (!navigator.onLine && next?.phase === 'accepted' && next.document && next.document.offlineOnly !== true) {
      next = { ...next, phase: 'accepted-offline', canSign: false, canWithdraw: false };
    }
    current = next;
    view?.render(next);
    presentation.dispatchEvent(new Event('change'));
  }
  async function refresh(online = false) {
    // A private review is local to this reader until the next explicit
    // click. A passive refresh must not replace it or restart the clock.
    if ((!internal && learningEnabled === false) || (internal && view?.reviewingWithdrawal?.() && navigator.onLine)) return;
    const serial = ++refreshSerial;
    const settings = globalThis.__CXPLUS_PRIVATE_SETTINGS__;
    const revision = settings?.revision?.();
    const result = await send('refresh', { online });
    if (active && serial === refreshSerial) {
      if (!internal) learningEnabled = result?.phase !== 'disabled';
      if (!internal) settings?.nativeAuthorization?.(result?.phase === 'accepted' && navigator.onLine, revision);
      render(result);
    }
  }
  function changed(changes, area) {
    if (!active || area !== 'local') return;
    if (!internal && changes[learningKey]) {
      learningEnabled = changes[learningKey].newValue !== false;
      refreshSerial++;
      if (!learningEnabled) render({ phase: 'disabled', canSign: false, document: null });
      // extension-entry reloads this target. The dedicated reader stays intact.
    }
    if (!internal && !learningEnabled) return;
    if (configKeys.some(key => key in changes)) {
      refreshSerial++;
      render(null);
      // A saved source or late business ID may leave the worker's view unchanged.
      // Chrome emits no storage event for equal values; fetch the authoritative view.
      void refresh();
    } else if (changes[VIEW]) {
      refreshSerial++;
      render(changes[VIEW].newValue);
    }
  }
  function onOnline(event) { if (event.isTrusted) void refresh(true); }
  function onOffline(event) {
    if (!event.isTrusted || (!internal && learningEnabled === false)) return;
    if (!internal) globalThis.__CXPLUS_PRIVATE_SETTINGS__?.nativeAuthorization?.(false);
    if (['withdrawn', 'withdrawal-unconfirmed'].includes(current?.phase)) {
      render(current);
      void send('abandon');
      return;
    }
    refreshSerial++;
    const retained = current?.phase === 'accepted-offline' || (current?.phase === 'accepted' && current.document);
    const phase = current?.phase === 'sync-pending' ? 'sync-pending' : retained ? 'accepted-offline' : 'offline';
    render(current ? { ...current, phase, canSign: false, canWithdraw: false } : null);
    void send('abandon');
    void refresh();
  }
  function onVisible() { if (document.visibilityState === 'visible') void refresh(); }

  function mount() {
    if (active) return;
    active = true;
    current = undefined;
    learningEnabled = undefined;
    if (!top && !internal) return;
    view = mountCxAgreement({ internal, send });
    chrome.storage.onChanged.addListener(changed);
    window.addEventListener('online', onOnline);
    window.addEventListener('offline', onOffline);
    document.addEventListener('visibilitychange', onVisible);
    poll = setInterval(() => { if (document.visibilityState === 'visible') void refresh(); }, 5 * 60 * 1000);
    void refresh();
  }
  function unmount() {
    if (!active) return;
    active = false;
    refreshSerial++;
    if (!view) return;
    clearInterval(poll);
    chrome.storage.onChanged.removeListener(changed);
    window.removeEventListener('online', onOnline);
    window.removeEventListener('offline', onOffline);
    document.removeEventListener('visibilitychange', onVisible);
    view.destroy();
    view = undefined;
  }
  window.addEventListener('pagehide', unmount);
  window.addEventListener('pageshow', mount);
  if (document.body || (!top && !internal)) mount();
  else document.addEventListener('DOMContentLoaded', mount, { once: true });
})();
