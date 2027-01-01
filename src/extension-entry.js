(() => {
  // In the shipped manifest the extension app itself is an isolated content script.
  // The standalone bootstrap remains usable by older non-agreement fixtures.
  const isolated = typeof mountCxAgreement === 'function';
  let finishBoot;
  if (isolated) globalThis.__CXPLUS_EXTENSION_BOOT__ = new Promise(resolve => { finishBoot = resolve; });
  if (document.documentElement) run();
  else document.addEventListener('DOMContentLoaded', run, { once: true });

  function run() {
  const root = document.documentElement;
  if (!root) { finishBoot?.(false); return; }

  // Extension-owned events only: no URL, page payload, console arguments or credentials.
  const diagnostic = (event, duration_ms, done) => {
    if (!chrome.runtime?.id || !chrome.runtime.sendMessage || window !== window.top) { done?.(false); return; }
    try {
      chrome.runtime.sendMessage({ kind: 'chaoxing-plus:extension-diagnostics', op: 'record', event, duration_ms,
        event_at: Date.now() },
        response => { const failed = chrome.runtime.lastError; done?.(!failed && response?.recorded === true); });
    } catch { done?.(false); /* A suspended/reloaded extension must not interrupt normal use. */ }
  };
  let ready = false, recorded = false, readyInFlight = false, needsReadyCheck = false, readyScope = 0;
  const reportReadiness = () => {
    if (!ready || recorded || window !== window.top) return;
    if (readyInFlight) { needsReadyCheck = true; return; }
    const scope = readyScope;
    readyInFlight = true;
    diagnostic('extension.ready', undefined, queued => {
      readyInFlight = false;
      if (scope === readyScope && queued) recorded = true;
      if (needsReadyCheck) { needsReadyCheck = false; reportReadiness(); }
    });
  };
  window.addEventListener('offline', () => diagnostic('network.offline'));
  window.addEventListener('online', () => {
    if (window !== window.top) return;
    try { chrome.runtime.sendMessage({ kind:'chaoxing-plus:extension-diagnostics', op:'online' }, () => { void chrome.runtime.lastError; }); } catch { /* extension unloaded */ }
  });
  const extensionScript = chrome.runtime?.getURL?.('chaoxing-plus.js');
  window.addEventListener('error', e => {
    if (extensionScript && e.filename === extensionScript) diagnostic('runtime.error');
  });

  const panelSelectors = [
    '[id="panel-cx-new-study"]',
    '[id="panel-cx-new-study-dispatcher"]',
    '[id="panel-cx-guide"]',
    '[id="panel-common-settings"]',
    '[id="panel-common-apps"]',
    '[id="panel-common-render"]'
  ].join(', ');

  const sharedStorePrefixes = [
    'common.settings.',
    'cx.new.study.',
    'cx.new.work.',
    'cx.new.auto-read.',
    'cx.new.study-dispatcher.'
  ];
  // Only extension settings may write the main switch, never a page's
  // shared-store event. The local storage listener still reloads open pages.
  const extensionEnabledKey = 'common.settings.extension-enabled';
  const legacyDeepThinkingKey = 'cx.new.study.deepThinking';
  const sharedStoreExcludedKeys = new Set([
    'common.work-results.results', extensionEnabledKey,
    ...(isolated ? [legacyDeepThinkingKey] : [])
  ]);
  const sharedStoreExactKeys = new Set([
    'common.apps.question-caches'
  ]);
  const sharedStoreSyncEvent = 'chaoxing-plus:shared-store-sync';
  const sharedStoreHydrateEvent = 'chaoxing-plus:shared-store-hydrate';
  const swalAliasKey = '__chaoxing_plus_swal__';
  const tabPauseKind = 'chaoxing-plus:tab-answer-pause';
  const pendingPauseRequests = new Set();
  const applyTabPause = (message) => {
    if (message?.kind !== tabPauseKind || typeof message.paused !== 'boolean') return;
    if (typeof message.tabIdentity === 'string' && /^\d+$/.test(message.tabIdentity)) {
      root.setAttribute('data-chaoxing-plus-tab-identity', message.tabIdentity);
    }
    root.setAttribute('data-chaoxing-plus-tab-paused', String(message.paused));
    root.setAttribute('data-chaoxing-plus-tab-pause-ready', message.durable === true ? 'extension' : 'memory');
    document.dispatchEvent(new Event('chaoxing-plus:tab-pause-change'));
  };
  const markTabPauseUnavailable = () => {
    root.setAttribute('data-chaoxing-plus-tab-pause-ready', 'unavailable');
    document.dispatchEvent(new Event('chaoxing-plus:tab-pause-change'));
  };
  if (chrome.runtime.onMessage?.addListener) {
    chrome.runtime.onMessage.addListener((message, sender) => {
      if (sender.id === chrome.runtime.id && pendingPauseRequests.size === 0) applyTabPause(message);
    });
  }
  document.addEventListener('chaoxing-plus:tab-pause-request', (event) => {
    const detail = event.detail;
    if (!detail || typeof detail.paused !== 'boolean' || typeof detail.requestId !== 'string'
      || detail.requestId.length > 160 || !chrome.runtime.sendMessage) return;
    pendingPauseRequests.add(detail.requestId);
    root.setAttribute('data-chaoxing-plus-tab-pause-pending', 'true');
    try {
      chrome.runtime.sendMessage({ kind: tabPauseKind, operation: 'write', paused: detail.paused, requestId: detail.requestId }, (response) => {
        void chrome.runtime.lastError;
        pendingPauseRequests.delete(detail.requestId);
        if (pendingPauseRequests.size === 0) {
          root.removeAttribute('data-chaoxing-plus-tab-pause-pending');
          if (response?.requestId === detail.requestId) applyTabPause(response);
          else root.setAttribute('data-chaoxing-plus-tab-pause-ready', 'unavailable');
        }
      });
    } catch {
      pendingPauseRequests.delete(detail.requestId);
      if (pendingPauseRequests.size === 0) root.removeAttribute('data-chaoxing-plus-tab-pause-pending');
      root.setAttribute('data-chaoxing-plus-tab-pause-ready', 'unavailable');
    }
  });
  const hydrateTabPause = () => new Promise((resolve) => {
    if (!chrome.runtime.sendMessage) { resolve(); return; }
    const requestId = `init:${Date.now()}:${Math.random()}`;
    const timer = setTimeout(() => {
      markTabPauseUnavailable();
      resolve();
    }, 2000);
    try {
      chrome.runtime.sendMessage({ kind: tabPauseKind, operation: 'read', requestId }, (response) => {
        void chrome.runtime.lastError;
        clearTimeout(timer);
        if (response?.requestId === requestId) applyTabPause(response);
        else markTabPauseUnavailable();
        resolve();
      });
    } catch {
      clearTimeout(timer);
      markTabPauseUnavailable();
      resolve();
    }
  });
  window.addEventListener('pageshow', (event) => {
    if (event.persisted) {
      root.setAttribute('data-chaoxing-plus-tab-paused', 'true');
      document.dispatchEvent(new Event('chaoxing-plus:tab-pause-change'));
      void hydrateTabPause();
    }
  });

  const shouldShareStoreKey = (key) => (
    typeof key === 'string'
    && sharedStoreExcludedKeys.has(key) === false
    && (sharedStoreExactKeys.has(key) || sharedStorePrefixes.some((prefix) => key.startsWith(prefix)))
  );

  const getSharedAttributeName = (key) => `data-chaoxing-plus-shared-${key.replace(/[^a-z0-9_-]/gi, '-')}`;

  if (isolated) {
    // The paid-mode preference is now read from trusted Chrome storage, never a page mirror.
    root.removeAttribute(getSharedAttributeName(legacyDeepThinkingKey));
    try { localStorage.removeItem(legacyDeepThinkingKey); } catch { /* including opaque frames */ }
  }

  const serializeSharedValue = (value) => {
    try {
      return JSON.stringify(value);
    } catch {
      return undefined;
    }
  };

  const baseKey = 'common.settings.tiku-adapter.baseurl';
  const keyKey = 'common.settings.tiku-adapter.key';
  const deviceKey = 'common.settings.device-id';
  const instanceKey = 'common.settings.device-instance';
  const bindingKey = 'agreement.approved-provider.v1';
  const debugLogPanelKey = 'cx.new.study.enableDebugLogPanel';
  const scriptKeys = ['common.settings.tiku-adapter.script-identity', 'common.settings.tiku-adapter.script-session-token'];
  const manifest = isolated ? chrome.runtime.getManifest?.() : undefined;
  const native = manifest?.version_name === '普通 Windows 原生通道 v1' && Array.isArray(manifest.permissions)
    && manifest.permissions.includes('nativeMessaging');
  // The runtime flag lives only in the extension's isolated world. It
  // selects the host adapter and never grants permission by itself.
  if (isolated) globalThis.__CXPLUS_ORDINARY_HOST__ = native;
  const privateKeys = new Set([baseKey, keyKey, deviceKey, bindingKey, debugLogPanelKey, instanceKey, ...scriptKeys]);
  const cacheKey = 'common.apps.question-caches';
  const cacheEnabled = 'cx.new.study.enableLocalQuestionCache';
  if (native) {
    privateKeys.add(legacyDeepThinkingKey);
    privateKeys.add(cacheKey);
    globalThis.__CXPLUS_CACHE_PREFERENCE__ = new EventTarget();
    privateKeys.add(cacheEnabled);
    privateKeys.add('common.settings.windows-no-disk-write');
  }
  const privateValues = {};
  let providerRevision = 0;
  const lockKeys = ['agreement.withdrawal-hold.v1', 'agreement.settings-locked.v1'];
  const answerKeys = new Set(['enableAnswer', 'enableChapterTest', 'enableAIFallbackAnswer', 'useAsyncTikuSearch', 'deepThinking',
    'aiFallbackFailureAction', 'upload', 'enableExamAutoSubmit', 'enableLocalQuestionCache', 'enableRandomFallbackAnswer']
    .map(key => 'cx.new.study.' + key));
  const lockObservers = new Set();
  // The shared-store listener is live before the first storage callback.
  // Wait for that snapshot (or the host's authorization) before accepting edits.
  let settingsLocked = isolated, lockRead = 0;
  let nativeConfigured = false;
  const presentation = !native && globalThis.__CXPLUS_AGREEMENT_PRESENTATION__;
  const panelLocked = () => settingsLocked || Boolean(presentation && presentation.needsConsent?.());
  let lastPanelLock = panelLocked();
  function notifyPanelLock() {
    const next = panelLocked();
    if (lastPanelLock === next) return;
    lastPanelLock = next;
    for (const listener of lockObservers) listener();
  }
  if (presentation) presentation.addEventListener('change', notifyPanelLock);
  function lockSettings(locked) {
    if (settingsLocked === locked) return;
    settingsLocked = locked;
    // Invalidate cached status, queued reads and any previously rendered controls.
    providerRevision++;
    notifyPanelLock();
    globalThis.__CXPLUS_AGREEMENT_PRESENTATION__?.dispatchEvent(new Event('change'));
  }
  function readLock() {
    const serial = ++lockRead;
    chrome.storage.local.get(lockKeys, values => {
      if (serial !== lockRead || chrome.runtime.lastError || !values) return;
      lockSettings(lockKeys.some(key => values[key] !== undefined));
    });
  }
  function initialHostBase(values) {
    // The ordinary host populates extension-local storage in a fresh profile
    // before navigation. The page's shared settings are never an input here.
    const base = globalThis.__CXPLUS_ORDINARY_BASE__?.(values?.[baseKey]);
    const credential = values?.[keyKey];
    return base
      && typeof credential === 'string' && (credential === '' || /^tk_[!-~]{1,4092}$/.test(credential))
      && typeof values[deviceKey] === 'string' && /^[a-zA-Z0-9_.:-]{1,128}$/.test(values[deviceKey])
      && typeof values[instanceKey] === 'string' && /^[a-f0-9]{8}-[a-f0-9]{4}-4[a-f0-9]{3}-[89ab][a-f0-9]{3}-[a-f0-9]{12}$/.test(values[instanceKey])
      && !scriptKeys.some(key => values[key]) ? base : '';
  }
  let hostCheckInFlight = false;
  let hostRetryAttempt = 0;
  let hostRetryTimer;
  const hostRetryDelays = [2000, 5000, 10000, 15000];
  function clearHostRetry() {
    if (hostRetryTimer !== undefined && typeof clearTimeout === 'function') {
      clearTimeout(hostRetryTimer);
    }
    hostRetryTimer = undefined;
  }
  function scheduleHostRetry() {
    if (!native || !nativeConfigured || !settingsLocked || hostRetryTimer !== undefined) return;
    if (typeof setTimeout !== 'function' || hostRetryAttempt >= 8) return;
    const delay = hostRetryDelays[Math.min(hostRetryAttempt, hostRetryDelays.length - 1)];
    hostRetryAttempt += 1;
    hostRetryTimer = setTimeout(() => {
      hostRetryTimer = undefined;
      if (settingsLocked && navigator.onLine !== false) void checkHost();
    }, delay);
  }
  async function checkHost() {
    if (!nativeConfigured || hostCheckInFlight) return;
    if (navigator.onLine === false) {
      scheduleHostRetry();
      return;
    }
    hostCheckInFlight = true;
    clearHostRetry();
    const revision = providerRevision;
    let allowed = false;
    try {
      const reply = await chrome.runtime.sendMessage({ kind: 'chaoxing-plus:agreement', operation: 'authorize' });
      allowed = reply?.allowed === true && navigator.onLine !== false;
    } catch { /* The host may be unavailable. No browser consent fallback. */ }
    finally { hostCheckInFlight = false; }
    globalThis.__CXPLUS_PRIVATE_SETTINGS__.nativeAuthorization(allowed, revision);
    if (allowed) {
      hostRetryAttempt = 0;
      clearHostRetry();
    } else if (settingsLocked) {
      scheduleHostRetry();
    }
  }
  if (isolated) {
    globalThis.__CXPLUS_PRIVATE_SETTINGS__ = {
      has: key => privateKeys.has(key),
      revision: () => providerRevision,
      locked: () => settingsLocked,
      panelLocked,
      isAnswerSetting: key => answerKeys.has(key),
      onLockChange: listener => lockObservers.add(listener),
      nativeAuthorization(allowed, revision) {
        if (native && (revision === undefined || revision === providerRevision)) {
          lockSettings(!nativeConfigured || allowed !== true);
        }
      },
      get(key) {
        // The isolated extension must never inherit opt-in from a page's storage or DOM.
        if (key === debugLogPanelKey) return privateValues[key] === true;
        if (key !== keyKey) return privateValues[key];
        if (settingsLocked) return undefined;
        if (native) return nativeConfigured ? privateValues[key] : undefined;
        const binding = privateValues[bindingKey];
        if (globalThis.__CXPLUS_PROVIDER_TRANSPORT__?.(binding?.base) === 'lan' && binding.allowLAN !== true) return undefined;
        return binding && binding.rawBase === (privateValues[baseKey] ?? '') && binding.key === privateValues[keyKey] ? binding.key : undefined;
      },
      set(key, value) {
        if (native && key === cacheEnabled && !settingsLocked && typeof value === 'boolean') {
          privateValues[key] = value;
        } else if (key === debugLogPanelKey && typeof value === 'boolean') {
          applySharedStoreValues({ [key]: value });
        } else if (key === deviceKey && !native) {
          privateValues[key] = value;
        } else {
          return;
        }
        chrome.storage.local.set({ [key]: value }, () => { void chrome.runtime.lastError; });
      }
    };
    // Remove stale copies left by the old MAIN-world configuration bridge.
    for (const key of privateKeys) {
      root.removeAttribute(getSharedAttributeName(key));
      try { localStorage.removeItem(key); } catch { /* including opaque frames */ }
    }
  }
  const applySharedStoreValues = (values) => {
    const shared = {};
    Object.entries(values ?? {}).forEach(([key, value]) => {
      if (isolated && privateKeys.has(key)) {
        if (native && key === cacheKey) return;
        if (key === baseKey || key === keyKey || key === bindingKey) providerRevision++;
        privateValues[key] = value;
        // Notify mounted controls/window to re-read the isolated preference.
        if (key === debugLogPanelKey) shared[key] = value === true;
        return;
      }
      if (!shouldShareStoreKey(key)) {
        return;
      }

      const serialized = serializeSharedValue(value);
      if (typeof serialized !== 'string') {
        return;
      }

      root.setAttribute(getSharedAttributeName(key), serialized);
      localStorage.setItem(key, serialized);
      shared[key] = value;
    });

    document.dispatchEvent(new CustomEvent(sharedStoreHydrateEvent, { detail: shared }));
  };

  const syncSharedStoreToExtension = (detail) => {
    if (!chrome?.storage?.local?.set || !detail || typeof detail !== 'object') {
      return;
    }

    const nextValues = {};
    Object.entries(detail).forEach(([key, value]) => {
      // Native-owned browser sessions write this UUID in the extension's own storage before opening the site.
      // Page settings must not manufacture/change the host's browser identity or script authorization.
      if ((isolated && (privateKeys.has(key) || key === 'common.settings.work-options' ||
          (panelLocked() && answerKeys.has(key))))
        || ['common.settings.device-instance','common.settings.tiku-adapter.script-identity',
        'common.settings.tiku-adapter.script-session-token'].includes(key) || !shouldShareStoreKey(key)) {
        return;
      }

      const serialized = serializeSharedValue(value);
      if (typeof serialized !== 'string') {
        return;
      }

      nextValues[key] = value;
      root.setAttribute(getSharedAttributeName(key), serialized);
    });

    if (Object.keys(nextValues).length > 0) {
      const started = Date.now();
      const hasSettingsUpdate = Object.keys(nextValues).some((key) => key.startsWith('common.settings.'));
      try {
        chrome.storage.local.set(nextValues, () => {
          const failed = Boolean(chrome.runtime.lastError);
          const durationMs = Date.now() - started;
          diagnostic(failed ? 'sync.failed' : 'sync.success', durationMs);
          if (!failed && hasSettingsUpdate) {
            reportRunLog('settings.saved', undefined, durationMs);
          }
        });
      } catch { diagnostic('sync.failed'); }
    }
  };

  document.addEventListener(sharedStoreSyncEvent, (event) => {
    syncSharedStoreToExtension(event?.detail);
  });

  let hydrateReady = Promise.resolve();
  if (chrome?.storage?.local?.get) {
    hydrateReady = new Promise(resolve => {
      chrome.storage.local.get(null, (result) => {
        if (isolated && !native && !lockRead) {
          lockSettings(!!chrome.runtime.lastError || !result || lockKeys.some(key => result[key] !== undefined));
        }
        if (native && !lockRead && !chrome.runtime.lastError) {
          const base = initialHostBase(result);
          nativeConfigured = !!base;
          if (base) result = { ...result, [baseKey]: base };
        }
        applySharedStoreValues(result ?? {});
        resolve();
      });
    });
  }

  if (chrome?.storage?.onChanged?.addListener) {
    chrome.storage.onChanged.addListener((changes, areaName) => {
      if (areaName !== 'local') {
        return;
      }
      if (isolated && !native && lockKeys.some(key => key in changes)) {
        lockRead++;
        lockSettings(true);
        // The hold can disappear before re-signing is confirmed. Only a
        // single, current snapshot with neither marker may release the UI.
        if (!lockKeys.some(key => changes[key]?.newValue !== undefined)) readLock();
      }
      if (native && [baseKey, keyKey, deviceKey, instanceKey, ...scriptKeys].some(key => key in changes)) {
        lockRead++;
        nativeConfigured = false;
        lockSettings(true);
      }

      const nextValues = {};
      Object.entries(changes ?? {}).forEach(([key, change]) => {
        if (!shouldShareStoreKey(key) && !(isolated && privateKeys.has(key))) {
          return;
        }

        nextValues[key] = change?.newValue;
      });

      applySharedStoreValues(nextValues);
      if (native && Object.hasOwn(changes, cacheEnabled))
        globalThis.__CXPLUS_CACHE_PREFERENCE__?.dispatchEvent(new Event('change'));
      reloadForExtensionSwitch(changes?.[extensionEnabledKey]);
      // The first event can correctly be refused while this page is waiting
      // for consent or a device. Emit a fresh event after a trusted transition;
      // the worker still verifies current policy and credentials before keeping it.
      const view = changes?.['agreement.view.v1']?.newValue;
      const fence = changes?.['agreement.diagnostics-withdrawal-fence.v1'];
      const scopeChanged = fence
        || [...privateKeys].some(key => key !== debugLogPanelKey && Object.hasOwn(changes ?? {}, key));
      if (scopeChanged) { readyScope++; recorded = false; needsReadyCheck = false; }
      if (!fence && (scopeChanged || view?.phase === 'accepted')) reportReadiness();
    });
  }

  if (isolated && !native) window.addEventListener('pageshow', event => {
    if (event.isTrusted && event.persisted) {
      lockSettings(true);
      readLock();
    }
  });

  document.querySelectorAll(panelSelectors).forEach((node) => {
    node.remove();
  });

  const currentUrl = location.href;
  const frameMarker = btoa(unescape(encodeURIComponent(currentUrl))).replace(/=+$/g, '');
  const injectedMarkerKey = 'cxPlusInjected';
  const injectedWindowKey = '__chaoxing_plus_injected__';
  const swalHostId = 'chaoxing-plus-swal-host';
  const swalTargetId = 'chaoxing-plus-swal-target';

  const isEnabledValue = (value) => value !== false;

  const readExtensionEnabled = () => new Promise((resolve) => {
    try {
      if (!chrome?.storage?.local?.get) {
        resolve(true);
        return;
      }

      chrome.storage.local.get(extensionEnabledKey, (result) => {
        resolve(isEnabledValue(result?.[extensionEnabledKey]));
      });
    } catch {
      resolve(true);
    }
  });

  const reloadForExtensionSwitch = (change) => {
    if (!change || isEnabledValue(change.oldValue) === isEnabledValue(change.newValue)) {
      return;
    }

    try {
      // 顶层刷新会带着所有子框架一起重载；子框架不单独刷新，避免重复加载。
      if (window.self === window.top) {
        window.location.reload();
      }
    } catch {
      // ignore cross-frame access errors
    }
  };

  function getSwalScriptDocument() {
    try {
      const topDocument = window.top?.document;
      if (topDocument?.documentElement) {
        return topDocument;
      }
    } catch {
      // ignore cross-frame access errors and fall back to the current document
    }

    return document;
  }

  async function ensureSwalRuntime() {
    const targetDocument = getSwalScriptDocument();
    const targetWindow = targetDocument.defaultView;
    if (!targetWindow) {
      return;
    }

    if (targetWindow[swalAliasKey] && typeof targetWindow[swalAliasKey].fire === 'function') {
      return;
    }

    const existingScript = targetDocument.querySelector('script[data-source="chaoxing-plus-extension-swal-runtime"]');
    if (existingScript) {
      await new Promise((resolve) => {
        if (targetWindow[swalAliasKey] && typeof targetWindow[swalAliasKey].fire === 'function') {
          resolve(undefined);
          return;
        }
        existingScript.addEventListener('load', () => resolve(undefined), { once: true });
        existingScript.addEventListener('error', () => resolve(undefined), { once: true });
      });
      return;
    }

    await new Promise((resolve) => {
      const script = targetDocument.createElement('script');
      script.src = chrome.runtime.getURL('vendor/sweetalert2.all.min.js');
      script.dataset.source = 'chaoxing-plus-extension-swal-runtime';
      script.onload = () => {
        targetWindow[swalAliasKey] = targetWindow.Swal;
        resolve(undefined);
      };
      script.onerror = () => resolve(undefined);
      (targetDocument.head || targetDocument.documentElement).appendChild(script);
    });
  }

  function getSwalStyleDocument() {
    return getSwalScriptDocument();
  }

  const injectStyle = () => {
    const targetDocument = getSwalStyleDocument();
    const targetRoot = targetDocument.documentElement;
    if (!targetRoot) {
      return;
    }

    let host = targetDocument.getElementById(swalHostId);
    if (!host) {
      host = targetDocument.createElement('div');
      host.id = swalHostId;
      host.dataset.source = 'chaoxing-plus-extension';
      (targetDocument.body || targetDocument.documentElement).appendChild(host);
    }

    let link = targetDocument.querySelector('link[data-source="chaoxing-plus-extension-swal-style"]');
    if (!link) {
      link = targetDocument.createElement('link');
      link.rel = 'stylesheet';
      link.href = chrome.runtime.getURL('vendor/sweetalert2.min.css');
      link.dataset.source = 'chaoxing-plus-extension-swal-style';
      (targetDocument.head || targetRoot).appendChild(link);
    }

    let mount = targetDocument.getElementById(swalTargetId);
    if (!mount) {
      mount = targetDocument.createElement('div');
      mount.id = swalTargetId;
      host.appendChild(mount);
    }
  };

  const reportRunLog = (event, detail, durationMs, extraFields) => {
    if (!isolated || native || !chrome?.runtime?.id || typeof chrome.runtime.sendMessage !== 'function') return;
    try {
      const extra = {};
      if (detail) extra.detail = detail;
      if (typeof durationMs === 'number' && Number.isFinite(durationMs) && durationMs >= 0) {
        extra.duration_ms = Math.round(durationMs);
      }
      if (extraFields && typeof extraFields === 'object') {
        if (typeof extraFields.error_type === 'string' && extraFields.error_type) extra.error_type = extraFields.error_type;
        if (typeof extraFields.stack === 'string' && extraFields.stack) extra.stack = extraFields.stack;
      }
      void Promise.resolve(chrome.runtime.sendMessage({
        kind: 'chaoxing-plus:extension-run-log',
        event,
        extra: Object.keys(extra).length ? extra : undefined
      })).catch(() => {});
    } catch { /* ignore */ }
  };

  const extensionOriginPrefix = chrome.runtime?.getURL?.('') || '';
  const allowedExtErrorTypes = new Set([
    'Error', 'TypeError', 'ReferenceError', 'SyntaxError', 'RangeError',
    'URIError', 'EvalError', 'AggregateError', 'DOMException', 'AbortError',
    'NetworkError', 'SecurityError', 'QuotaExceededError', 'DataCloneError',
    'TimeoutError', 'NotAllowedError', 'InvalidStateError', 'UnknownError'
  ]);
  const allowedExtScripts = new Set([
    'chaoxing-plus.js', 'extension-entry.js', 'extension-worker.js', 'extension-agreement-content.js'
  ]);
  const sanitizeExtError = (err, fallbackFile, fallbackLine, fallbackCol) => {
    const out = {};
    const rawName = (err && typeof err === 'object' && typeof err.name === 'string') ? err.name.trim() : '';
    if (rawName) out.error_type = allowedExtErrorTypes.has(rawName) ? rawName : 'UnknownError';
    const matchScript = (src) => {
      if (!extensionOriginPrefix || typeof src !== 'string' || !src.startsWith(extensionOriginPrefix)) return '';
      const rel = src.slice(extensionOriginPrefix.length);
      if (rel.includes('?') || rel.includes('#') || rel.includes('/') || rel.includes('\\')) return '';
      return allowedExtScripts.has(rel) ? rel : '';
    };
    const frames = [];
    let totalLen = 0;
    const rawStack = (err && typeof err === 'object' && typeof err.stack === 'string') ? err.stack : '';
    if (rawStack) {
      for (const rawLine of rawStack.split(/\r?\n/)) {
        if (frames.length >= 6) break;
        const line = rawLine.trim();
        if (!line.startsWith('at ')) continue;
        const body = line.slice(3).trim();
        let fn = '';
        let loc = body;
        const openIdx = body.lastIndexOf(' (');
        if (openIdx >= 0 && body.endsWith(')')) {
          const cand = body.slice(0, openIdx).replace(/^async\s+/, '').trim();
          if (/^[A-Za-z0-9_.$]{1,40}$/.test(cand)) fn = cand;
          loc = body.slice(openIdx + 2, -1);
        }
        const m = /^(.*):(\d{1,6}):(\d{1,6})$/.exec(loc.trim());
        if (!m) continue;
        const script = matchScript(m[1]);
        if (!script) continue;
        const formatted = fn ? `${fn}@${script}:${m[2]}:${m[3]}` : `${script}:${m[2]}:${m[3]}`;
        const add = (frames.length ? 4 : 0) + formatted.length;
        if (totalLen + add > 280) break;
        frames.push(formatted);
        totalLen += add;
      }
    }
    if (!frames.length && fallbackFile) {
      const script = matchScript(fallbackFile);
      if (script && Number.isSafeInteger(fallbackLine) && fallbackLine >= 0 && fallbackLine <= 999999
        && Number.isSafeInteger(fallbackCol) && fallbackCol >= 0 && fallbackCol <= 999999) {
        frames.push(`${script}:${fallbackLine}:${fallbackCol}`);
      }
    }
    if (frames.length) out.stack = frames.join(' <- ');
    return out;
  };

  let pageErrorReports = 0;
  if (isolated && !native) {
    window.addEventListener('error', (event) => {
      if (pageErrorReports >= 8) return;
      if (extensionScript && event?.filename && event.filename !== extensionScript) return;
      pageErrorReports += 1;
      const errInfo = sanitizeExtError(event?.error, event?.filename, event?.lineno, event?.colno);
      reportRunLog('page.error', window === window.top ? 'top' : 'iframe', undefined, errInfo);
    });
    window.addEventListener('unhandledrejection', (event) => {
      if (pageErrorReports >= 8) return;
      pageErrorReports += 1;
      const errInfo = sanitizeExtError(event?.reason, '', -1, -1);
      reportRunLog('page.unhandled-rejection', window === window.top ? 'top' : 'iframe', undefined, errInfo);
    });
  }

  let injectStarted = false;
  const inject = async (reason = 'normal') => {
    if (root.dataset[injectedMarkerKey] === frameMarker || window[injectedWindowKey] === frameMarker) {
      return;
    }
    if (injectStarted) {
      return;
    }
    injectStarted = true;

    if (!(await readExtensionEnabled())) {
      // 总开关关闭：不启动主脚本，也不创建面板。
      finishBoot?.(false);
      return;
    }

    await Promise.all([hydrateTabPause(), hydrateReady]);
    if (native) {
      // 弱网优化：先保持 settingsLocked=true 安全态并立刻挂载面板，后台异步校验
      // 原生宿主授权并在弱网超时后自动退避重试，避免页面长时间空白或加载面板失败。
      void checkHost();
      window.addEventListener('focus', event => {
        if (event.isTrusted && settingsLocked) {
          hostRetryAttempt = 0;
          void checkHost();
        }
      });
      window.addEventListener('online', () => {
        if (settingsLocked) {
          hostRetryAttempt = 0;
          void checkHost();
        }
      });
      document.addEventListener('visibilitychange', () => {
        if (document.visibilityState === 'visible' && settingsLocked) {
          hostRetryAttempt = 0;
          void checkHost();
        }
      });
    }

    root.dataset[injectedMarkerKey] = frameMarker;
    window[injectedWindowKey] = frameMarker;

    injectStyle();
    ready = true;
    reportReadiness();
    if (reason === 'dom-fallback') reportRunLog('panel.deferred', 'dom-fallback');
    reportRunLog('panel.mounted', window === window.top ? 'top' : 'iframe');
    if (isolated) { finishBoot(true); return; }
    void ensureSwalRuntime();

    const script = document.createElement('script');
    script.src = chrome.runtime.getURL('chaoxing-plus.js');
    script.dataset.source = 'chaoxing-plus-extension';
    script.dataset.frameUrl = currentUrl;
    script.onload = () => {
      script.remove();
      document.querySelectorAll(panelSelectors).forEach((node) => {
        node.remove();
      });
    };
    script.onerror = () => {
      reportRunLog('panel.failed', 'script-load-error');
    };
    (document.head || root).appendChild(script);
  };

  if (document.readyState === 'loading') {
    let fallbackTimer;
    let bodyPollTimer;
    const clearLoadTimers = () => {
      if (fallbackTimer !== undefined && typeof clearTimeout === 'function') clearTimeout(fallbackTimer);
      if (bodyPollTimer !== undefined && typeof clearTimeout === 'function') clearTimeout(bodyPollTimer);
      fallbackTimer = undefined;
      bodyPollTimer = undefined;
    };
    const triggerInject = (reason) => {
      clearLoadTimers();
      void inject(reason);
    };
    document.addEventListener('DOMContentLoaded', () => triggerInject('normal'), { once: true });
    // 弱网下外部阻塞脚本可能将 DOMContentLoaded 拖延数十秒；body 就绪后兜底启动，
    // 避免扩展面板在慢页面上长期空白。
    if (typeof setTimeout === 'function') {
      const armFallbackWhenBodyReady = (remainingPolls) => {
        if (injectStarted || document.readyState !== 'loading') return;
        if (document.body) {
          fallbackTimer = setTimeout(() => triggerInject('dom-fallback'), 2500);
          return;
        }
        if (remainingPolls > 0) {
          bodyPollTimer = setTimeout(() => armFallbackWhenBodyReady(remainingPolls - 1), 200);
        }
      };
      if (document.body) {
        fallbackTimer = setTimeout(() => triggerInject('dom-fallback'), 2500);
      } else {
        bodyPollTimer = setTimeout(() => armFallbackWhenBodyReady(20), 200);
      }
    }
  } else {
    void inject('normal');
  }
  }
})();


