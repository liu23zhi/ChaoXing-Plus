import {
  AGREEMENT_CONFIG_KEYS, AGREEMENT_KIND, AGREEMENT_PENDING_CONSENT_KEY, AGREEMENT_VIEW_KEY, AGREEMENT_WITHDRAWAL_HOLD_KEY,
  LEARNING_ENABLED_KEY, createAgreementController, needsAgreementRecheck
} from './extension-agreement-core.js';
import { isNativeContent, readNativeAuthorization, readNativeSession, retireNativeSession } from './ordinary-native-authority.js';

const RECOVERY_ALARM = 'agreement.offline-recheck';

function isOrdinaryDeviceContent(sender) {
  if (isNativeContent(sender)) return true;
  // Chrome reports the inherited origin independently of the document URL.
  // Only a non-opaque child within the existing origin scope may use this route.
  return sender.frameId > 0 && (sender.url === 'about:blank' || sender.url === 'about:srcdoc')
    && typeof sender.origin === 'string' && isNativeContent({ ...sender, url: sender.origin + '/' });
}

export function registerAgreement(chrome, defaultBase, { ordinaryNative = false, timeoutMs, d04ProviderOrigin = '', request } = {}) {
  const writes = chrome.storage.local;
  const controller = createAgreementController({
    read: keys => writes.get(keys), write: data => writes.set(data), remove: keys => writes.remove(keys), defaultBase, request,
    d04ProviderOrigin: ordinaryNative ? '' : d04ProviderOrigin
  });
  const internalPage = chrome.runtime.getURL('extension-agreement.html');
  const internalOrigin = internalPage.slice(0, internalPage.lastIndexOf('/'));
  const settingsPage = chrome.runtime.getURL('extension-tiku-settings.html');
  const panelPage = chrome.runtime.getURL('extension-agreement-panel.html');
  const isChaoxingPage = url => /^https?:\/\/(?:[^/]+\.)?chaoxing\.com(?::\d+)?(?:\/|$)/i.test(url ?? '');
  const id = sender => [sender.tab?.id ?? -1, sender.frameId ?? 0, sender.documentId ?? sender.url].join(':');
  let refreshInProgress, forcedRefreshInProgress;
  function refresh(online) {
    // A restored link requests a new observation, not an older in-flight ordinary refresh.
    if (online) {
      forcedRefreshInProgress ??= controller.run('refresh', { online: true }).finally(() => { forcedRefreshInProgress = undefined; });
      return forcedRefreshInProgress;
    }
    if (forcedRefreshInProgress) return forcedRefreshInProgress;
    refreshInProgress ??= controller.run('refresh').finally(() => { refreshInProgress = undefined; });
    return refreshInProgress;
  }
  // Switching the learning tools reloads existing top-level tabs. Reuse
  // their current presentation once, never as a business authorization.
  const targets = new Map();
  const disabledTarget = { phase: 'disabled', canSign: false, document: null, pendingVersion: null };
  const learningEnabled = async () => (await writes.get([LEARNING_ENABLED_KEY]))[LEARNING_ENABLED_KEY] !== false;
  async function targetRefresh(tab, online) {
    const switching = targets.get(tab);
    targets.set(tab, false);
    if (!await learningEnabled()) return disabledTarget;
    const local = switching && !online ? await controller.run('panel-view') : null;
    return local ?? refresh(online);
  }
  const authorizations = new Map();
  chrome.runtime.onMessage.addListener((message, sender, sendResponse) => {
    if (message?.kind !== AGREEMENT_KIND || sender.id !== chrome.runtime.id) return false;
    const op = message.operation;
    const internal = sender.url === internalPage;
    const topContent = !internal && Number.isInteger(sender.tab?.id) && sender.frameId === 0
      && isChaoxingPage(sender.url);
    const settings = sender.url === settingsPage && sender.origin === internalOrigin
      && Number.isInteger(sender.tab?.id) && typeof sender.documentId === 'string' && sender.documentId
      && (sender.frameId === 0 || (sender.frameId > 0 && isChaoxingPage(sender.tab.url)));
    const panel = sender.url === panelPage && sender.origin === internalOrigin && sender.frameId > 0
      && Number.isInteger(sender.tab?.id) && isChaoxingPage(sender.tab.url)
      && typeof sender.documentId === 'string' && sender.documentId;
    let result;
    if (ordinaryNative) {
      // On a native build never fall back to an extension-side consent, identity or log sender.
      if (op === 'authorize-images' && !internal) {
        // The host only marks sessions launched under the exact image notice.
        // The marker by itself never grants access: verify the live host as well.
        result = isNativeContent(sender) && Object.keys(message).length === 2
          ? readNativeSession(chrome).then(session => session?.imageAgreement === true
              ? readNativeAuthorization(chrome, timeoutMs) : { allowed: false })
          : Promise.resolve({ allowed: false });
      } else if (op === 'authorize' && !internal) {
        result = isNativeContent(sender) && Object.keys(message).length === 2
          ? readNativeAuthorization(chrome, timeoutMs) : Promise.resolve({ allowed: false });
      } else if (op === 'refresh' && (internal || (topContent && isNativeContent(sender)))) {
        result = readNativeAuthorization(chrome, timeoutMs).then(({ allowed }) => ({
          phase: allowed ? 'accepted' : 'host-pending', canSign: false, document: null, pendingVersion: null
        }));
      } else if (op === 'abandon') {
        result = Promise.resolve(null);
      }
    } else if (panel) {
      // The in-page reader cannot prepare, sign or withdraw; those paths stay
      // separate from a read-only document surfaced inside a website.
      if (op === 'refresh' && Object.keys(message).every(key => ['kind', 'operation', 'online'].includes(key))) {
        result = refresh(message.online === true);
      } else if (op === 'panel-view' && Object.keys(message).length === 2) {
        result = controller.run(op);
      }
    } else if (op === 'agreement-required') {
      if (!isOrdinaryDeviceContent(sender) || Object.keys(message).length !== 2) return false;
      result = controller.run(op).then(() => ({ allowed: false }));
    } else if (op === 'admit-device') {
      if (!(internal || isOrdinaryDeviceContent(sender)) || typeof message.base !== 'string' || message.base.length > 2048
        || typeof message.keyHash !== 'string' || !/^[a-f0-9]{64}$/.test(message.keyHash)
        || (message.readOnly !== undefined && typeof message.readOnly !== 'boolean')
        || (message.rejectedId !== undefined && (message.readOnly || typeof message.rejectedId !== 'string'
          || !/^[a-zA-Z0-9_.:-]{1,128}$/.test(message.rejectedId)))
        || Object.keys(message).some(key => !['kind', 'operation', 'base', 'keyHash', 'readOnly', 'rejectedId'].includes(key))) return false;
      const check = JSON.stringify([op, message.base, message.keyHash, message.readOnly === true, message.rejectedId]);
      result = authorizations.get(check);
      if (!result) {
        result = controller.run(op, message).finally(() => authorizations.delete(check));
        authorizations.set(check, result);
      }
    } else if ((op === 'authorize' || (op === 'authorize-images' && isOrdinaryDeviceContent(sender)))
      && !internal && Number.isInteger(sender.tab?.id)
      && typeof message.base === 'string' && message.base.length <= 2048
      && typeof message.keyHash === 'string' && /^[a-f0-9]{64}$/.test(message.keyHash)) {
      const check = op + '\n' + message.base + '\n' + message.keyHash;
      result = authorizations.get(check);
      if (!result) {
        result = controller.run(op, message).finally(() => authorizations.delete(check));
        authorizations.set(check, result);
      }
    } else if (settings && (op === 'source-settings' || op === 'diagnose' || op === 'clear-source-key')) {
      if (Object.keys(message).length !== 2) return false;
      result = controller.run(op);
    } else if (settings && op === 'configure-source') {
      if ((message.allowLAN !== undefined && message.allowLAN !== true)
        || Object.keys(message).some(key => !['kind', 'operation', 'base', 'key', 'allowLAN'].includes(key))
        || typeof message.base !== 'string' || message.base.length > 2048
        || typeof message.key !== 'string' || message.key.length > 1024) return false;
      result = controller.run(op, { base: message.base, key: message.key, allowLAN: message.allowLAN }).then(value =>
        value?.sourceSaved ? { serviceBase: value.serviceBase, sourceSaved: true }
          : { sourceError: value?.sourceError, ...(value?.locked && {locked:true}) });
    } else if (internal || topContent) {
      const reader = id(sender);
      const privateReader = internal && sender.frameId === 0 && sender.origin === internalOrigin
        && Number.isInteger(sender.tab?.id) && typeof sender.documentId === 'string' && sender.documentId;
      if (op === 'review-withdrawn') {
        if (!privateReader || Object.keys(message).length !== 2) return false;
        result = controller.run(op, {}, reader);
      } else if (op === 'refresh') {
        result = internal ? refresh(message.online === true) : targetRefresh(sender.tab.id, message.online === true);
      } else if (op === 'prepare' || op === 'accept' || op === 'prepare-withdraw' || op === 'withdraw') {
        const isWithdrawal = op === 'prepare-withdraw' || op === 'withdraw';
        if (isWithdrawal && (!privateReader || Object.keys(message).length !== 4)) return false;
        if (typeof message.version !== 'string' || message.version.length > 48
          || typeof message.hash !== 'string' || !/^[a-f0-9]{64}$/.test(message.hash)) return false;
        result = internal ? controller.run(op, message, reader)
          : learningEnabled().then(enabled => enabled ? controller.run(op, message, reader) : disabledTarget);
      } else if (op === 'abandon') {
        result = controller.run(op, {}, reader);
      }
    }
    if (!result) return false;
    void result.then(sendResponse, () => sendResponse(null));
    return true;
  });

  if (ordinaryNative) {
    const hostKeys = [...AGREEMENT_CONFIG_KEYS, 'common.settings.tiku-adapter.script-session-token'];
    chrome.storage.onChanged.addListener((changes, area) => {
      // Initial host injection has no previous values. Ignore preference
      // changes, but never carry the grant over to a replaced source.
      if (area === 'local' && hostKeys.some(key => changes[key]?.oldValue !== undefined &&
          changes[key].oldValue !== changes[key].newValue)) retireNativeSession(chrome);
    });
    return async () => null;
  }
  const alarms = chrome.alarms;
  let alarmQueue = Promise.resolve();
  function updateRecoveryAlarm() {
    if (!alarms?.onAlarm) return;
    alarmQueue = alarmQueue.then(async () => {
      const values = await writes.get([AGREEMENT_VIEW_KEY, AGREEMENT_PENDING_CONSENT_KEY, AGREEMENT_WITHDRAWAL_HOLD_KEY]);
      // Schedule from the private write too: the worker may have stopped
      // between persisting the explicit click and publishing the sync view.
      if (values[AGREEMENT_WITHDRAWAL_HOLD_KEY] === undefined
        && (needsAgreementRecheck(values[AGREEMENT_VIEW_KEY]) || values[AGREEMENT_PENDING_CONSENT_KEY])) {
        if (!await alarms.get(RECOVERY_ALARM)) await alarms.create(RECOVERY_ALARM, { periodInMinutes: 5 });
      } else {
        await alarms.clear(RECOVERY_ALARM);
      }
    }).catch(() => {});
  }
  if (alarms?.onAlarm) {
    alarms.onAlarm.addListener(alarm => {
      if (alarm.name === RECOVERY_ALARM) void refresh(false);
    });
    // A sleeping worker (or restart with alarms cleared) can recover the schedule.
    updateRecoveryAlarm();
    chrome.runtime.onStartup?.addListener(updateRecoveryAlarm);
  }
  chrome.tabs.onRemoved.addListener(tab => {
    targets.delete(tab);
    controller.abandonTab(tab);
  });
  chrome.storage.onChanged.addListener((changes, area) => {
    if (area !== 'local') return;
    if (changes[AGREEMENT_VIEW_KEY] || changes[AGREEMENT_PENDING_CONSENT_KEY] || changes[AGREEMENT_WITHDRAWAL_HOLD_KEY]) updateRecoveryAlarm();
    if (changes[LEARNING_ENABLED_KEY]) {
      for (const tab of targets.keys()) targets.set(tab, true);
    }
    if (!AGREEMENT_CONFIG_KEYS.some(key => key in changes)) return;
    controller.changed(changes);
    // Queue behind (not share) any in-flight refresh that used the previous configuration.
    void controller.run('refresh');
  });
  chrome.runtime.onInstalled.addListener(({ reason }) => {
    // Onboarding belongs to the first install, not a version update. Keep the
    // current view and device state; normal use still checks live consent.
    if (reason !== 'install') return;
    void (async () => {
      const settings = await writes.get([...AGREEMENT_CONFIG_KEYS, LEARNING_ENABLED_KEY]);
      if (settings['common.settings.device-instance'] || settings['common.settings.tiku-adapter.script-identity']) return;
      await controller.run('install');
      if (settings[LEARNING_ENABLED_KEY] === false) return;
      // An outage or unverified response is not a signing prompt. Reuse the
      // normal retry/validation path; the toolbar can always open the reader.
      const view = await refresh(false);
      if (view?.phase !== 'pending' || !view.canSign || !view.document
        || view.pendingVersion !== view.document.version || globalThis.navigator?.onLine === false) return;
      const latest = await writes.get([...AGREEMENT_CONFIG_KEYS, AGREEMENT_VIEW_KEY, LEARNING_ENABLED_KEY]);
      const current = latest[AGREEMENT_VIEW_KEY];
      if (latest[LEARNING_ENABLED_KEY] === false || AGREEMENT_CONFIG_KEYS.some(key => latest[key] !== settings[key])
        || current?.phase !== 'pending' || !current.canSign || current.scope !== view.scope
        || current.pendingVersion !== view.pendingVersion || current.document?.hash !== view.document.hash) return;
      await chrome.tabs.create({ url: internalPage }).catch(() => {});
    })().catch(() => {});
  });
  return controller.diagnosticAuthority;
}
