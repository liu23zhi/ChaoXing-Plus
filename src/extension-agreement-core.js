import './ordinary-provider.js';

const providerTransport = globalThis.__CXPLUS_PROVIDER_TRANSPORT__;
const extensionMode = { 'X-Client-Mode': 'extension' };
export const needsLANConfirmation = value => providerTransport(value) === 'lan';
const lanApproved = (cfg, choice) => !needsLANConfirmation(cfg.base)
  || (choice?.allowLAN === true && choice.base === cfg.base && choice.rawBase === cfg.rawBase && choice.key === cfg.key);

export const AGREEMENT_KIND = 'chaoxing-plus:agreement';
export const AGREEMENT_VIEW_KEY = 'agreement.view.v1';
export const AGREEMENT_INSTALL_KEY = 'agreement.install.v1';
export const AGREEMENT_STATUS_ACCEPT = 'application/vnd.tikuhelper.agreement-status+json';
export const AGREEMENT_PENDING_CONSENT_KEY = 'agreement.pending-consent.v1';
// Keep the old preference for earlier notices. Only a confirmed decision
// for the new notice supersedes it, without rewriting the previous setting.
export const DIAGNOSTICS_OPT_OUT = 'extension.diagnostics.enabled.v2';
// 2027-01-01 修订：当前 v1.0 扩展协议补充撤回后仍可使用本地题库设置管理服务地址与本地访问令牌的说明。
export const EXTENSION_STACK_HASH = 'a6036a4ee6e194bc2a085447417596a6f1f4cb585cb6fe4be3d257567aed2a54';
// 2026-12-31 修订：保留已发布 v1.0 题图与脱敏自身脚本调用帧告知摘要，不覆盖已有发布或历史签收。
export const EXTENSION_STACK_V1_HASH = '6870b60240f47a3db880ba7cde2cfcfa5ee19cbfccc48a98ddbfea0a2bbce887';
export const EXTENSION_STACK_HASHES = new Set([EXTENSION_STACK_HASH, EXTENSION_STACK_V1_HASH]);
export const EXTENSION_IMAGE_HASH = EXTENSION_STACK_HASH;
export const EXTENSION_IMAGE_V1_HASH = '881bbf7472d15bbb8e1a4e3da809c4efe9bb2c46f9d22b6e5ec91c23874aaf1b';
export const EXTENSION_IMAGE_HASHES = new Set([EXTENSION_STACK_HASH, EXTENSION_STACK_V1_HASH, EXTENSION_IMAGE_V1_HASH]);
const EXTENSION_V1_HASH = '0762f23028b441737c54785ed58f3a6cbcca27aa92a2d692a03928f3fb42c016';
// These documents are signed in their own clients. They cannot replace
// the browser notice even if a provider returns the same version string.
const OTHER_CLIENT_NOTICES = new Set([
  'e0bb36c7b810eaf011e86c0b5fb42da833bcc7ae618eddc034990416990542c7',
  '9e404caaa8c9a65b0362d0d2dc86e701848d38bcd8c1c26fd28ccc991f5c8a13',
  '87971b0901e36873c4fff36cfa8df2fa04c3104554562a3752a4c2274385c2f1',
  '3a13741efc8aeef0c0192394b463a64576d7893552e8ae65289a0b0ab890f79c',
  '97460f1b71be4b5b45c69d735559416a7b8fc3b500331ab02f0f3fd9e8131746',
  'd92f689502726f75984f057de15bb130fcee4e1296543585dad853afca5bc799',
  'b09a5964931fc6b8086e8c3f67d5af778bdea668130782f4b74501e642b0bac0',
  '6a855f29b3c3fcbf05f517d721493baeff46d5251a840de76a1014ab382aa4d3'
]);
const AUTOMATIC_DIAGNOSTICS_NOTICES = new Map([
  ['v1.3-extension', new Set(['2fea41dd85cd09aa84eb89a163a13c48b37eade993ecff7bcedfb11379fcdf94'])],
  ['v1.0', new Set([
    EXTENSION_STACK_HASH, EXTENSION_STACK_V1_HASH, EXTENSION_IMAGE_V1_HASH, EXTENSION_V1_HASH,
    '93a4c6d73427092e5b2f0154549bf40b70dfcae81f65a41128e3abdc9739b1c2',
    '30c6544c1425ede959e7ce6f5611990a67e7f2c83665e0b6f328d8c567caa305',
    '3f4434fa3d06ba0dc285ed3ad9cafa27b4046440c4e11a788f57de9eac643ca0'
  ])]
]);
// The original v1.0 still uses the local preference. Later notices
// each require proof bound to their exact body, even across restarts.
const ORIGINAL_V1_HASH = 'bf373d707b4ed613a435174bcb5839029380e932aa19d367835bb66509124eed';
const isDigestBoundNotice = (version, hash) => version === 'v1.0'
  && AUTOMATIC_DIAGNOSTICS_NOTICES.get(version).has(hash);
const EXTENSION_V1_NOTICE_ORDER = new Map([
  [ORIGINAL_V1_HASH, 0],
  ['93a4c6d73427092e5b2f0154549bf40b70dfcae81f65a41128e3abdc9739b1c2', 0],
  ['30c6544c1425ede959e7ce6f5611990a67e7f2c83665e0b6f328d8c567caa305', 0],
  ['3f4434fa3d06ba0dc285ed3ad9cafa27b4046440c4e11a788f57de9eac643ca0', 0],
  [EXTENSION_V1_HASH, 1],
  [EXTENSION_IMAGE_V1_HASH, 2],
  [EXTENSION_STACK_V1_HASH, 3],
  [EXTENSION_STACK_HASH, 4]
]);
// v1.0 body history: shared → scoped extension → image disclosure → image + sanitized own-script stack disclosure → local tiku settings after withdrawal note.
// Permit the next reviewed body only while a new explicit decision is pending.
// An earlier receipt, another client's digest or a downgrade can never cross it.
function knownNoticeUpdate(previous, version, hash) {
  if (previous?.version !== 'v1.0' || version !== 'v1.0' || previous.hash === hash) return false;
  const previousRank = EXTENSION_V1_NOTICE_ORDER.get(previous.hash);
  const nextRank = EXTENSION_V1_NOTICE_ORDER.get(hash);
  return previousRank !== undefined && nextRank !== undefined && nextRank > previousRank && nextRank >= 1;
}
export function canReviewUpdatedNotice(previous, status) {
  return status?.needsAcceptance === true && knownNoticeUpdate(previous, status.version, status.content_hash);
}
export const AGREEMENT_WITHDRAWAL_HOLD_KEY = 'agreement.withdrawal-hold.v1';
// Explicit re-signing can resume receipt synchronization before the provider
// confirms it. Keep protected operations closed across that interval and restarts.
export const AGREEMENT_SETTINGS_LOCK_KEY = 'agreement.settings-locked.v1';
export const SETTINGS_LOCK_KEYS = [AGREEMENT_WITHDRAWAL_HOLD_KEY, AGREEMENT_SETTINGS_LOCK_KEY];
export const settingsLocked = values => !values || SETTINGS_LOCK_KEYS.some(key => values[key] !== undefined);
const isAuthorization = op => op === 'authorize' || op === 'authorize-images';
const SOURCE_EDITS = new Set(['configure-source', 'confirm-source', 'clear-source-key']);
export const DIAGNOSTICS_WITHDRAWAL_FENCE = 'agreement.diagnostics-withdrawal-fence.v1';
const BASE = 'common.settings.tiku-adapter.baseurl';
const KEY = 'common.settings.tiku-adapter.key';
const APPROVED_SOURCE = 'agreement.approved-provider.v1';
const LOCAL_DEVICE = 'common.settings.device-id';
const BOOTSTRAP_DEVICE = 'agreement.local-device.v1'; // Agreement-owned; never exported through the shared settings bridge.
export const CONFIRMED_ADMISSION = 'agreement.device-admission.v1';
const PENDING_ADMISSION = 'agreement.pending-device-admission.v1';
const REPLACED_DEVICE = 'agreement.last-device-replacement.v1'; // Atomic with the ordinary device recovery write.
const D04_DOCUMENT = { version: 'v1.1', hash: 'e9c967cd8432aa719b6f3055548dbd7ec16055b54180ce7198813ba98dfd35d9' };
const D04_SUMMARY = '用户协议与必要运行日志告知';
const D04_ADMISSION = '/api/extension-logs/status/admission?mode=extension';
const D04_ERRORS = new Set(['network.timeout', 'network.offline', 'runtime.error', 'sync.failed']);
const OFFLINE_RECHECK_MS = 5 * 60 * 1000;
const PENDING_CONSENT_MAX_AGE = 24 * 60 * 60 * 1000;
const onboardingRecoveryPhases = new Set(['offline', 'unavailable', 'contract', 'not-published', 'version-changed']);

export function needsAgreementRecheck(view) {
  return view?.phase === 'accepted-offline' || view?.phase === 'sync-pending'
    || (view?.installState === 'incomplete' && onboardingRecoveryPhases.has(view.phase));
}
const HOST_MODE_KEYS = ['common.settings.device-instance', 'common.settings.tiku-adapter.script-identity'];
// The toolbar switch controls learning actions, not the agreement subject
// or the validity of queued diagnostics.
export const LEARNING_ENABLED_KEY = 'common.settings.extension-enabled';
export const AGREEMENT_CONFIG_KEYS = [BASE, KEY, LOCAL_DEVICE, ...HOST_MODE_KEYS];

const CONFIG_SNAPSHOT = [...AGREEMENT_CONFIG_KEYS, LEARNING_ENABLED_KEY, BOOTSTRAP_DEVICE, REPLACED_DEVICE,
  PENDING_ADMISSION, CONFIRMED_ADMISSION, APPROVED_SOURCE];

const text = value => typeof value === 'string' ? value.trim() : '';
const bytes = value => new TextEncoder().encode(value);
const MAX_BODY = 256 * 1024;
const MAX_DOCUMENT_JSON = 2 * 1024 * 1024; // Escaped JSON can exceed the decoded body limit.
const versionOK = value => typeof value === 'string' && /^[a-z0-9][a-z0-9._-]{0,47}$/.test(value);
const hashOK = value => typeof value === 'string' && /^[a-f0-9]{64}$/.test(value);
const uuidOK = value => typeof value === 'string' && /^[a-f0-9]{8}(?:-[a-f0-9]{4}){3}-[a-f0-9]{12}$/.test(value);
const businessDeviceOK = value => typeof value === 'string' && /^[a-zA-Z0-9_.:-]{1,128}$/.test(value);
const samePending = (a, b) => Boolean(a && b && a.base === b.base && a.keyHash === b.keyHash
  && a.d04 === b.d04 && a.previous === b.previous && a.device === b.device && a.rotated === b.rotated && a.stopped === b.stopped);
const dateOK = value => typeof value === 'string' && Number.isFinite(Date.parse(value));
const receiptTimeOK = value => dateOK(value)
  && /^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}(?:\.\d+)?(?:Z|[+-]\d{2}:\d{2})$/.test(value);
export const digest = async value => Array.from(new Uint8Array(await crypto.subtle.digest('SHA-256', bytes(value))),
  b => b.toString(16).padStart(2, '0')).join('');

export function normalizeAgreementBase(raw) {
  try {
    const input = text(raw);
    const url = new URL(input);
    if (!providerTransport(input) || /[?#]/.test(input)) return '';
    return url.origin + url.pathname.replace(/\/+$/, '');
  } catch { return ''; }
}

export async function readAgreementJSON(response, max) {
  const len = Number(response.headers.get('Content-Length'));
  if (!response.body || (Number.isFinite(len) && len > max)) throw new Error('size');
  const reader = response.body.getReader();
  const decoder = new TextDecoder('utf-8', { fatal: true });
  let raw = '', size = 0;
  try {
    while (true) {
      const { done, value } = await reader.read();
      if (done) return JSON.parse(raw + decoder.decode());
      size += value.byteLength;
      if (size > max) throw new Error('size');
      raw += decoder.decode(value, { stream: true });
    }
  } finally {
    void reader.cancel().catch(() => {});
  }
}

function validDocument(doc) {
  return Boolean(doc && !OTHER_CLIENT_NOTICES.has(doc.hash) && versionOK(doc.version) && hashOK(doc.hash)
    && typeof doc.summary === 'string' && doc.summary.trim() && bytes(doc.summary).length <= 8192
    && typeof doc.body === 'string' && doc.body.trim() && bytes(doc.body).length <= MAX_BODY
    && dateOK(doc.publishedAt));
}

export function createAgreementController({
  read, write, remove, request = fetch, defaultBase, d04ProviderOrigin = '',
  now = Date.now, offline = () => globalThis.navigator?.onLine === false
}) {
  // Only the ordinary build can name this origin. A user-selected provider,
  // host permission, default URL or agreement-page message cannot grant D04.
  let statusOrigin = '';
  try {
    const u = new URL(d04ProviderOrigin);
    if (u.protocol === 'https:' && u.origin === d04ProviderOrigin) statusOrigin = u.origin;
  } catch { /* disabled by default */ }
  const readers = new Map();
  let queue = Promise.resolve();
  let lastView;
  let lastViewContext;
  let configRevision = 0;
  let loadedCache;
  let firstObservedDevice = '';
  const diagnosticInstance = crypto.randomUUID();
  const admissionInstance = crypto.randomUUID(); // A copied persistent profile must not copy its running instance.
  let enrollmentWait = 0; // The server also rate-limits registration across all configured deployments.
  let pendingConsentInvalidated = false;
  // Profile-wide: changing provider, identity or device cannot restart traffic.
  // The in-memory latch also blocks concurrent diagnostics before storage commits.
  let localWithdrawal;
  async function withdrawalState() {
    const state = await read(SETTINGS_LOCK_KEYS);
    const saved = localWithdrawal ?? state[AGREEMENT_WITHDRAWAL_HOLD_KEY];
    const hold = saved === undefined ? null : saved === 'withdrawn' ? saved : 'withdrawal-unconfirmed';
    return {hold, locked: !!hold || settingsLocked(state)};
  }

  function changed(changes) {
    if (changes && !AGREEMENT_CONFIG_KEYS.some(key => key in changes)) return;
    if (AGREEMENT_CONFIG_KEYS.some(key => changes && key in changes && (key !== LOCAL_DEVICE || text(changes[key]?.oldValue))
      && changes[key]?.oldValue !== changes[key]?.newValue)) pendingConsentInvalidated = true;
    // The first business ID can be replaced before a queued read sees it.
    // Use the trusted storage event's old value so a T07 replacement cannot inherit the fresh alias.
    if (HOST_MODE_KEYS.some(key => text(changes?.[key]?.oldValue) || text(changes?.[key]?.newValue))) {
      firstObservedDevice = '';
    } else if (!firstObservedDevice && changes?.[LOCAL_DEVICE]) {
      firstObservedDevice = text(changes[LOCAL_DEVICE].oldValue) || text(changes[LOCAL_DEVICE].newValue);
    }
    configRevision++;
    readers.clear();
    lastViewContext = undefined;
    lastView = undefined;
  }
  async function publish(view) {
    if (!lastView || view.document !== lastView.document || view.phase !== lastView.phase || view.scope !== lastView.scope
      || view.pendingVersion !== lastView.pendingVersion || view.acceptedVersion !== lastView.acceptedVersion
      || view.acceptedAt !== lastView.acceptedAt
      || view.installState !== lastView.installState || view.serviceBase !== lastView.serviceBase
      || view.canWithdraw !== lastView.canWithdraw || view.publicReadOnly !== lastView.publicReadOnly) {
      await write({ [AGREEMENT_VIEW_KEY]: view });
      lastView = view;
    }
    return view;
  }
  async function configuration(snapshot) {
    const config = snapshot ?? await read(CONFIG_SNAPSHOT);
    const rawBase = typeof config[BASE] === 'string' ? config[BASE] : '';
    const key = text(config[KEY]);
    const base = normalizeAgreementBase(text(rawBase) || defaultBase);
    const mode = HOST_MODE_KEYS.some(k => text(config[k])) ? 'host' : 'extension';
    const learningEnabled = config[LEARNING_ENABLED_KEY] !== false;
    const sharedDevice = text(config[LOCAL_DEVICE]);
    const stored = config[BOOTSTRAP_DEVICE];
    const profile = uuidOK(stored?.id) && (stored.firstDevice === null || stored.firstDevice === false
      || (text(stored.firstDevice) && text(stored.firstDevice) === stored.firstDevice)) ? stored : undefined;
    const replacement = config[REPLACED_DEVICE];
    // An atomic recovery can be visible before its onChanged event or after a worker restart.
    // Retire an unbound alias even for a malformed/stale marker; it cannot prove a first ID.
    const firstDevice = profile?.firstDevice ?? (replacement === undefined ? firstObservedDevice || sharedDevice : false);
    const unresolvedReplacement = profile?.firstDevice === null && replacement !== undefined
      && (!uuidOK(replacement) || replacement !== sharedDevice);
    // Before the first business ID, the private seed is the subject. After binding it
    // to that first ID, a real replacement uses its own scope; disappearance grants nothing.
    const saved = config[PENDING_ADMISSION];
    const pending = mode === 'extension' && key && saved?.base === base && saved.previous === sharedDevice
      && businessDeviceOK(saved.device) && typeof saved.rotated === 'boolean' && typeof saved.stopped === 'boolean'
      && saved.keyHash === await digest(key) ? saved : null;
    // If an already named subject really conflicted, the candidate has its own
    // agreement before it can register. The published ID remains unchanged.
    const replacementSubject = pending?.rotated && pending.previous && !pending.stopped && pending.device !== pending.previous;
    const scopeDevice = replacementSubject ? pending.device : unresolvedReplacement ? '' :
      profile ? (sharedDevice === firstDevice ? profile.id : sharedDevice) : stored === undefined ? sharedDevice : '';
    return { base, rawBase, key, mode, learningEnabled, sharedDevice, profile, firstDevice, scopeDevice,
      pending, confirmed: config[CONFIRMED_ADMISSION], approved: config[APPROVED_SOURCE],
      device: sharedDevice || scopeDevice, missingProfile: stored === undefined };
  }
  async function context() {
    const initial = await configuration();
    if (initial.mode !== 'extension') {
      firstObservedDevice = '';
      return initial;
    }
    if (!initial.base) return initial;
    if (initial.missingProfile && !initial.sharedDevice) {
      // A host may write the shared pair while this old snapshot is in flight.
      // Writing only the private seed cannot touch that pair; re-read before any operation.
      firstObservedDevice = '';
      await write({ [BOOTSTRAP_DEVICE]: { id: crypto.randomUUID(), firstDevice: null } });
      return context();
    }
    if (initial.profile?.firstDevice === null && (initial.firstDevice === false || initial.firstDevice)) {
      await write({ [BOOTSTRAP_DEVICE]: { id: initial.profile.id, firstDevice: initial.firstDevice } });
      return context();
    }
    if (!initial.scopeDevice) return initial;
    return { ...initial, keyHash: await digest(initial.key), scope: await digest(JSON.stringify([initial.base, initial.scopeDevice])),
      revision: configRevision };
  }
  async function ensureCurrent(cfg, snapshot) {
    const actual = await configuration(snapshot);
    if (cfg.revision !== configRevision || actual.mode !== 'extension'
      || actual.base !== cfg.base || actual.key !== cfg.key || actual.sharedDevice !== cfg.sharedDevice
      || actual.scopeDevice !== cfg.scopeDevice) throw new Error('configuration');
    return actual;
  }
  async function api(cfg, endpoint, { method = 'GET', headers = {}, body, max = 16384, signal: cancel } = {}) {
    // The installation proof stays in this worker. An accepted current
    // device can re-establish its business association after an upgrade.
    headers = { ...headers, ...extensionMode };
    if (headers.Authorization && (endpoint === 'decisions' || endpoint === 'status') && businessDeviceOK(cfg.device)) {
      headers['X-Device-Id'] = cfg.device;
    }
    const timeout = AbortSignal.timeout(8500);
    const signal = cancel ? AbortSignal.any([cancel, timeout]) : timeout;
    let response;
    try {
      response = await request(cfg.base + '/api/agreements/' + endpoint, {
        method, headers, body, signal, redirect: 'error', credentials: 'omit', cache: 'no-store', referrerPolicy: 'no-referrer'
      });
    } catch (cause) {
      // Fetch cannot distinguish a broken connection from a TLS rejection here.
      // This signal can retain local presentation only; it never trusts the connection.
      throw Object.assign(new Error('unavailable', { cause }), { temporary: !cancel?.aborted });
    }
    if (!response.ok) {
      void response.body?.cancel().catch(() => {});
      const retry = response.headers.get('Retry-After');
      const seconds = Number(retry);
      const wait = retry === null ? 0 : Number.isFinite(seconds) ? seconds * 1000 : Date.parse(retry) - now();
      const code = response.status === 404 ? 'not-published' : response.status === 409 ? 'version-changed'
        : response.status === 401 || response.status === 403 ? 'configuration' : 'unavailable';
      throw Object.assign(new Error(code), { status: response.status,
        temporary: response.status === 408 || response.status === 429 || response.status >= 500,
        wait: Math.min(Math.max(0, wait) || 0, 300000) });
    }
    try { return await readAgreementJSON(response, max); }
    catch (cause) { throw new Error('contract', { cause }); }
  }
  async function admissionSourceMatches(cfg, data) {
    return cfg.mode === 'extension' && cfg.learningEnabled && Boolean(cfg.base) && /^[!-~]{1,1024}$/.test(cfg.key)
      && !cfg.key.startsWith('sr_') && normalizeAgreementBase(data.base) === cfg.base
      && data.keyHash === (cfg.keyHash ?? await digest(cfg.key));
  }
  function recordedDevice(cfg, keyHash) {
    const value = cfg.confirmed;
    return !cfg.pending && lanApproved(cfg, cfg.approved) && cfg.approved?.base === cfg.base && cfg.approved.rawBase === cfg.rawBase
      && cfg.approved.key === cfg.key && value?.base === cfg.base && value.keyHash === keyHash
      && businessDeviceOK(value.deviceId) && value.deviceId === cfg.sharedDevice
      ? { deviceId: value.deviceId, clientInstance: admissionInstance } : null;
  }
  async function postAdmission(cfg, device, proof, d04 = false) {
    if (!(await ensureCurrent(cfg)).learningEnabled) throw new Error('learning-disabled');
    return request(cfg.base + (d04 ? D04_ADMISSION : '/api/user/device-admission'), {
      method: 'POST', headers: { Authorization: 'Bearer ' + cfg.key, 'Content-Type': 'application/json',
        ...(d04 ? {} : extensionMode), 'X-Agreement-Device': proof.deviceCredential },
      body: JSON.stringify({deviceId: device, clientInstance: admissionInstance}),
      signal: AbortSignal.timeout(8000), redirect: 'error', credentials: 'omit', cache: 'no-store', referrerPolicy: 'no-referrer'
    });
  }
  const matchedAdmission = (r, id) => r?.admitted === true && r.deviceId === id && Object.keys(r).length === 2;
  async function admitDevice(data) {
    let cfg = data.readOnly === true ? await configuration() : await context();
    if (!(await admissionSourceMatches(cfg, data))) return null;
    const recorded = recordedDevice(cfg, data.keyHash);
    if (data.readOnly === true) {
      if (recorded) return recorded;
      // A status-only request before the first registration uses the same
      // local UUID as the live status proof. It neither creates a slot nor
      // publishes a shared device. The caller must still authorize online.
      if (cfg.pending || !cfg.scopeDevice || !businessDeviceOK(cfg.device)
        || !lanApproved(cfg, cfg.approved) || cfg.approved?.base !== cfg.base
        || cfg.approved.rawBase !== cfg.rawBase || cfg.approved.key !== cfg.key) return null;
      const current = { ...cfg, keyHash: data.keyHash, revision: configRevision,
        scope: await digest(JSON.stringify([cfg.base, cfg.scopeDevice])) };
      if (!await retainsLocalPanel(current, await cache(current))) return null;
      await ensureCurrent(current);
      return { deviceId: cfg.device, clientInstance: admissionInstance };
    }
    // A status renewal is not business conflict recovery. Only the matching
    // rejected business ID enters the ordinary registration path below.
    if (recorded && !data.rejectedId && cfg.confirmed.d04RenewEpoch) {
      // Renew only this previously proven link, after a confirmed explicit
      // re-accept. A missing or ambiguous reply never touches ordinary quota.
      await renewD04(cfg).catch(() => {});
      const stored = await configuration();
      return await admissionSourceMatches(stored, data) ? recordedDevice(stored, data.keyHash) : null;
    }
    if (recorded && (!data.rejectedId || data.rejectedId !== recorded.deviceId)) return recorded;
    if (!cfg.scope || offline() || cfg.pending?.stopped ||
      (data.rejectedId && !recorded && !cfg.pending) || (cfg.sharedDevice && !businessDeviceOK(cfg.sharedDevice))) return null;
    let stage = cfg.pending;
    for (let attempt = 0; attempt < 2; attempt++) {
      // The live agreement path establishes the approved source and current
      // subject. A browser message or persisted presentation cannot grant it.
      const view = await refresh(cfg);
      if (view.phase !== 'accepted' || offline()) return null;
      await ensureCurrent(cfg);
      // Only a fresh ordinary registration may establish the D04 link. Do not
      // adopt an existing ID, create a second slot for it, or switch routes
      // after a denial/lost receipt (including across service-worker restarts).
      const useD04 = Boolean(statusOrigin && cfg.base === statusOrigin && view.document?.version === D04_DOCUMENT.version
        && view.document.hash === D04_DOCUMENT.hash && view.document.summary === D04_SUMMARY
        && (stage ? stage.d04 === true : !cfg.sharedDevice)
        && (await read([DIAGNOSTICS_OPT_OUT]))[DIAGNOSTICS_OPT_OUT] !== false);
      if (stage?.d04 && !useD04) return null;
      const proposed = stage ?? { base: cfg.base, keyHash: data.keyHash, previous: cfg.sharedDevice,
        device: cfg.sharedDevice || crypto.randomUUID(), rotated: false, stopped: false, ...(useD04 ? { d04: true } : {}) };
      // Only bind the extension's own confirmed installation at an existing
      // business admission. Checking the switch never creates a device slot.
      const noticeHash = view.document?.hash;
      const bindSwitch = AUTOMATIC_DIAGNOSTICS_NOTICES.get(view.document?.version)?.has(noticeHash);
      const saved = useD04 || bindSwitch ? await readDiagnosticScope(cfg) : null;
      if (bindSwitch && saved?.automaticHash !== noticeHash) return null;
      const grant = useD04 ? await liveD04Grant(cfg, saved, proposed.device) : null;
      if (useD04 && !grant) return null;
      if (!stage) {
        stage = proposed;
        await write({ [PENDING_ADMISSION]: stage });
      }
      const current = async () => {
        await ensureCurrent(cfg);
        if (!samePending((await configuration()).pending, stage)
          || (saved && (offline() || !sameDiagnosticProof(saved, await readDiagnosticScope(cfg))))) throw new Error('configuration');
      };
      await current();
      const proof = saved ?? await confirmedInstallation(cfg);
      if (!proof) return null;
      const reply = await postAdmission(cfg, stage.device, proof, useD04);
      if (reply.status === 403) {
        const error = await readAgreementJSON(reply, 4096).catch(() => null);
        if (error?.code === 'agreement_required' && error.clientKind === 'extension') await refresh(cfg, true);
        return null;
      }
      if (reply.status !== 200 && reply.status !== 409) {
        void reply.body?.cancel().catch(() => {});
        return null;
      }
      const receipt = await readAgreementJSON(reply, 4096);
      await current();
      if (reply.status === 409) {
        if (receipt?.code !== 'DEVICE_ID_CONFLICT') return null;
        if (stage.rotated) {
          await write({ [PENDING_ADMISSION]: { ...stage, stopped: true } });
          return null;
        }
        const next = crypto.randomUUID();
        if (next === stage.device) return null;
        stage = { ...stage, device: next, rotated: true };
        // Persist the consumed budget before any replacement request, including across a worker restart.
        await write({ [PENDING_ADMISSION]: stage });
        cfg = await context();
        if (stage.previous) {
          await refresh(cfg); // Publish only the new subject's reading state, not an ID.
          return null;
        }
        continue;
      }
      if (!matchedAdmission(receipt, stage.device)) return null;
      const update = {
        [LOCAL_DEVICE]: stage.device,
        [CONFIRMED_ADMISSION]: { base: cfg.base, keyHash: data.keyHash, deviceId: stage.device,
          ...(useD04 ? { d04Grant: grant } : {}) },
        [PENDING_ADMISSION]: null
      };
      if (stage.rotated && stage.previous) update[REPLACED_DEVICE] = stage.device;
      if (!stage.previous && cfg.profile?.firstDevice === null) {
        update[BOOTSTRAP_DEVICE] = { id: cfg.profile.id, firstDevice: stage.device };
      }
      await write(update);
      const stored = await configuration();
      return (await admissionSourceMatches(stored, data)) ? recordedDevice(stored, data.keyHash) : null;
    }
    return null;
  }
  const names = cfg => ({
    credentialsKey: 'agreement.device.' + cfg.scope,
    cacheKey: 'agreement.cache.' + cfg.scope,
    stageKey: 'agreement.stage.' + cfg.scope,
    retryKey: 'agreement.retry.' + cfg.scope
  });
  async function bindKey(cfg) {
    const localHTTP = cfg.base.startsWith('http://');
    if (!cfg.key && !localHTTP) return;
    const name = cfg.key && 'agreement.key-base.' + cfg.keyHash;
    const stored = await read(name ? [name, APPROVED_SOURCE] : [APPROVED_SOURCE]);
    const bound = name && stored[name];
    const choice = stored[APPROVED_SOURCE];
    if (bound && bound !== cfg.base) throw new Error('configuration');
    const confirmed = lanApproved(cfg, choice) && choice?.rawBase === cfg.rawBase && choice?.key === cfg.key && choice?.base === cfg.base;
    // Require an explicit local choice even with no key or a build default.
    if (!confirmed && (localHTTP || cfg.base !== normalizeAgreementBase(defaultBase))) throw new Error('source-unconfirmed');
    if (!cfg.key) return;
    if (!bound || !confirmed) {
      await ensureCurrent(cfg);
      const updates = { [name]: cfg.base, [APPROVED_SOURCE]: { base: cfg.base, rawBase: cfg.rawBase, key: cfg.key } };
      await write(updates);
    }
  }
  async function diagnose(cfg) {
    if (cfg.mode !== 'extension') return { state: 'mode-unavailable' };
    if (!cfg.base) return { state: 'invalid-config' };
    if (!cfg.scope) return { state: 'device-unavailable' };
    if (!cfg.key) return { state: 'missing-key' };
    if (offline()) return { state: 'server-error' };
    try {
      await ensureCurrent(cfg);
      await bindKey(cfg);
      const view = await refresh(cfg);
      if (view.phase === 'unavailable' || view.phase === 'accepted-offline') return { state: 'connection-failed' };
      if (view.phase !== 'accepted' || offline()) return { state: 'agreement-required' };
      await ensureCurrent(cfg);
      const started = now();
      const response = await request(cfg.base + '/api/search/health', {
        method: 'GET', headers: {
          ...extensionMode, Authorization: 'Bearer ' + cfg.key, 'X-Device-Id': cfg.device, 'X-Device-Instance': diagnosticInstance
        }, signal: AbortSignal.timeout(3000), redirect: 'error', credentials: 'omit', cache: 'no-store', referrerPolicy: 'no-referrer'
      }).catch(() => null);
      await ensureCurrent(cfg);
      if (!response) return { state: 'connection-failed' };
      if (response.status === 401) return { state: 'invalid-key' };
      if (response.status === 429) return { state: 'rate-limited' };
      if (response.status !== 403 && !response.ok) return { state: 'server-error' };
      const value = await readAgreementJSON(response, 16384);
      await ensureCurrent(cfg);
      const count = n => Number.isSafeInteger(n) && n >= 0;
      if (response.status === 403) {
        if (value?.code === 'agreement_required' && value.clientKind === 'extension') {
          await refresh(cfg, true);
          return {state:'agreement-required'};
        }
        if (value?.code !== 'DEVICE_LIMIT_EXCEEDED' || (value.reason !== 'limit-exceeded' && !(value.reason === undefined
          && count(value.limit) && value.limit > 0 && count(value.used) && value.used >= value.limit))) return { state: 'invalid-key' };
        return { state: 'device-limit-exceeded', deviceLimit: count(value.limit) ? value.limit : undefined,
          deviceUsed: count(value.used) ? value.used : undefined };
      }
      if (value?.success !== true || value.status !== 'succeeded' || !text(value.taskId) || !text(value.statusUrl)) {
        return { state: 'server-error' };
      }
      const access = value.deviceAccess;
      const counts = access?.allowed === true && access.reason === 'already-registered' && count(access.limit)
        && access.limit > 0 && count(access.used) && access.used > access.limit
        ? { deviceLimit: access.limit, deviceUsed: access.used } : {};
      return { state: 'ok', latencyMs: now() - started, ...counts };
    } catch (error) {
      return { state: error?.message === 'source-unconfirmed' ? 'source-unconfirmed' : 'server-error' };
    }
  }
  async function credentials(cfg) {
    const { credentialsKey } = names(cfg);
    let value = (await read([credentialsKey]))[credentialsKey];
    if (!value) {
      if (now() < enrollmentWait) throw new Error('unavailable');
      try { value = await api(cfg, 'devices', { method: 'POST' }); }
      catch (error) {
        enrollmentWait = now() + Math.max(error?.wait ?? 0, 5000);
        throw error;
      }
      if (!uuidOK(value?.deviceId) || !/^agd_[A-Za-z0-9_-]{43}$/.test(text(value?.deviceCredential))) {
        throw new Error('configuration');
      }
      await ensureCurrent(cfg);
      await write({ [credentialsKey]: { deviceId: value.deviceId, deviceCredential: value.deviceCredential } });
    }
    if (!uuidOK(value.deviceId) || !/^agd_[A-Za-z0-9_-]{43}$/.test(text(value.deviceCredential))) throw new Error('configuration');
    return { deviceId: value.deviceId, deviceCredential: value.deviceCredential, headers: {
      'X-Agreement-Device': value.deviceCredential,
      ...(cfg.key ? { Authorization: 'Bearer ' + cfg.key } : {})
    } };
  }
  // Legacy notices may have diagnostics disabled. A registration still
  // needs the exact signed proof, without granting any diagnostic capability.
  async function confirmedInstallation(cfg) {
    const { credentialsKey, cacheKey } = names(cfg);
    const snapshot = await read([...CONFIG_SNAPSHOT, ...SETTINGS_LOCK_KEYS, credentialsKey, cacheKey, DIAGNOSTICS_WITHDRAWAL_FENCE]);
    const current = await ensureCurrent(cfg, snapshot);
    const proof = snapshot[credentialsKey], state = snapshot[cacheKey];
    if (settingsLocked(snapshot) || !lanApproved(cfg, current.approved) || !current.learningEnabled
      || !proof || proof.deviceId !== state?.deviceId || !state?.document || state.acceptedVersion !== state.document.version
      || !/^agd_[A-Za-z0-9_-]{43}$/.test(proof.deviceCredential)
      || state.offlineProof !== await offlineProof(cfg, proof.deviceCredential, snapshot[DIAGNOSTICS_WITHDRAWAL_FENCE],
        state.acceptedVersion, state.document.hash)) return null;
    return proof;
  }
  async function readDiagnosticScope(cfg, requireAdmission = false) {
    const { credentialsKey, cacheKey } = names(cfg);
    const bound = 'agreement.key-base.' + cfg.keyHash;
    // Read mode, source, identity, private grant, opt-out and fence together:
    // a second storage read must not combine an old scope with a new proof.
    const values = await read([...CONFIG_SNAPSHOT, AGREEMENT_WITHDRAWAL_HOLD_KEY, credentialsKey, cacheKey, bound, DIAGNOSTICS_OPT_OUT, DIAGNOSTICS_WITHDRAWAL_FENCE]);
    try {
      const current = await ensureCurrent(cfg, values);
      if (requireAdmission && !recordedDevice(current, cfg.keyHash)) return null;
    } catch { return null; }
    if (localWithdrawal || values[AGREEMENT_WITHDRAWAL_HOLD_KEY] !== undefined) return null;
    const saved = values[credentialsKey], choice = values[APPROVED_SOURCE], fence = values[DIAGNOSTICS_WITHDRAWAL_FENCE];
    if (!lanApproved(cfg, choice) || values[bound] !== cfg.base
      || choice?.base !== cfg.base || choice?.rawBase !== cfg.rawBase || choice?.key !== cfg.key
      || !uuidOK(saved?.deviceId) || !/^agd_[A-Za-z0-9_-]{43}$/.test(text(saved?.deviceCredential))
      || (fence !== undefined && !uuidOK(fence))) return null;
    // Enrollment can precede consent. Suppress even diagnostic policy reads
    // until a confirmation matches this credential and withdrawal generation.
    // The server must still authorize every policy read and receipt write.
    const confirmation = values[cacheKey];
    if (confirmation?.deviceId !== saved.deviceId || OTHER_CLIENT_NOTICES.has(confirmation.document?.hash) || !versionOK(confirmation.acceptedVersion)
      || confirmation.document?.version !== confirmation.acceptedVersion
      || confirmation.offlineProof !== await offlineProof(cfg, saved.deviceCredential, fence,
        confirmation.acceptedVersion, confirmation.document.hash)) return null;
    const original = confirmation.acceptedVersion === 'v1.0' && confirmation.document.hash === ORIGINAL_V1_HASH;
    const notices = original ? undefined : AUTOMATIC_DIAGNOSTICS_NOTICES.get(confirmation.acceptedVersion);
    if (notices ? !notices.has(confirmation.document.hash) : values[DIAGNOSTICS_OPT_OUT] === false) return null;
    const automaticHash = notices ? confirmation.document.hash : undefined;
    const admission = values[CONFIRMED_ADMISSION];
    const d04Grant = !values[PENDING_ADMISSION] && admission?.base === cfg.base
      && admission.keyHash === cfg.keyHash && admission.deviceId === cfg.sharedDevice
      && hashOK(admission.d04Grant?.subject) && Number.isSafeInteger(admission.d04Grant.epoch) && admission.d04Grant.epoch > 0
      && (admission.d04Grant.fence === null || uuidOK(admission.d04Grant.fence)) ? admission.d04Grant : null;
    return { deviceId: saved.deviceId, deviceCredential: saved.deviceCredential, fence, d04Grant, automaticHash };
  }
  function sameDiagnosticProof(a, b) {
    return Boolean(a && b && a.deviceId === b.deviceId && a.deviceCredential === b.deviceCredential
      && a.fence === b.fence && a.automaticHash === b.automaticHash);
  }
  const d04Subject = (cfg, proof, device) => digest(JSON.stringify([cfg.base, cfg.scope, cfg.keyHash, device,
    proof.deviceId, proof.deviceCredential]));
  const sameGrant = (a, b) => Boolean(a && b && a.subject === b.subject && a.epoch === b.epoch && a.fence === b.fence);
  async function liveD04Grant(cfg, proof, device, signal) {
    if (localWithdrawal || !statusOrigin || cfg.base !== statusOrigin || !proof || offline() || signal?.aborted) return null;
    const decision = await api(cfg, 'decisions', { headers: {
      Authorization: 'Bearer ' + cfg.key, 'X-Agreement-Device': proof.deviceCredential
    }, signal });
    if (!decisionMatches(decision, D04_DOCUMENT, proof.deviceId) || !decision.accepted || decision.epoch < 1) return null;
    return { subject: await d04Subject(cfg, proof, device), epoch: decision.epoch, fence: proof.fence ?? null };
  }
  async function noteD04Reaccept(cfg, doc, prior) {
    if (cfg.base !== statusOrigin || prior.legacy || doc.version !== D04_DOCUMENT.version
      || doc.hash !== D04_DOCUMENT.hash || doc.summary !== D04_SUMMARY || !recordedDevice(cfg, cfg.keyHash)) return;
    const proof = await readDiagnosticScope(cfg), epoch = prior.epoch + 1;
    if (!proof?.d04Grant || proof.d04Grant.epoch >= epoch || prior.deviceId !== proof.deviceId
      || proof.d04Grant.subject !== await d04Subject(cfg, proof, cfg.sharedDevice)) return;
    await ensureCurrent(cfg);
    // Only a matched decision receipt can request renewal. This local hint
    // cannot authorize status or issue an admission on a read/policy wake.
    await write({[CONFIRMED_ADMISSION]: {...cfg.confirmed, d04RenewEpoch: epoch}});
  }
  async function renewD04(cfg) {
    const proof = await readDiagnosticScope(cfg);
    if (!proof?.d04Grant || cfg.base !== statusOrigin ||
      proof.d04Grant.subject !== await d04Subject(cfg, proof, cfg.sharedDevice)) return;
    const grant = await liveD04Grant(cfg, proof, cfg.sharedDevice);
    if (!grant || grant.epoch !== cfg.confirmed.d04RenewEpoch || grant.epoch <= proof.d04Grant.epoch
      || grant.subject !== proof.d04Grant.subject) return;
    const current = async () => {
      const latest = await readDiagnosticScope(cfg);
      return !offline() && sameDiagnosticProof(proof, latest) && sameGrant(proof.d04Grant, latest.d04Grant);
    };
    if (!await current()) return;
    const res = await postAdmission(cfg, cfg.sharedDevice, proof, true);
    if (res.status !== 200) { void res.body?.cancel().catch(() => {}); return; }
    if (!matchedAdmission(await readAgreementJSON(res, 4096), cfg.sharedDevice) || !await current()) return;
    await write({[CONFIRMED_ADMISSION]: {base: cfg.base, keyHash: cfg.keyHash, deviceId: cfg.sharedDevice, d04Grant: grant}});
  }
  // Internal service-worker capability only. Unlike the agreement UI flow, a
  // diagnostic check never enrolls a device or trusts a persisted display phase.
  async function diagnosticAuthority({ forSwitch = false, forRunLog = false } = {}) {
    if (forSwitch && offline()) return null;
    const {hold} = await withdrawalState();
    if (hold) return { state: hold };
    const cfg = await configuration();
    if (cfg.mode !== 'extension') return { state: 'host-unavailable' };
    if (!cfg.base || !lanApproved(cfg, cfg.approved) || !cfg.key || !/^[!-~]{1,1024}$/.test(cfg.key) || cfg.key.startsWith('sr_')) return { state: 'unconfigured' };
    if (!cfg.scopeDevice) return { state: 'waiting-agreement' };
    cfg.revision = configRevision;
    cfg.keyHash = await digest(cfg.key);
    cfg.scope = await digest(JSON.stringify([cfg.base, cfg.scopeDevice]));
    const readScope = () => readDiagnosticScope(cfg, forSwitch);
    const saved = await readScope();
    if (forSwitch && !saved?.automaticHash) return null;
    if (!saved) return { state: 'waiting-agreement' };
    if (!cfg.sharedDevice) return { state: 'waiting-device' };
    const bindingParts = [cfg.base, cfg.keyHash, cfg.scope, cfg.sharedDevice, saved.deviceId, saved.deviceCredential];
    // Preserve existing queued data for devices that have not withdrawn. A
    // fence only affects local binding, never the diagnostic wire format.
    if (saved.fence !== undefined) bindingParts.push(saved.fence);
    // Keep an existing queue only while its exact signed notice still applies.
    if (saved.automaticHash) bindingParts.push(saved.automaticHash);
    const binding = await digest(JSON.stringify(bindingParts));
    const activeStatusGrant = async signal => {
      if (!saved.d04Grant || saved.d04Grant.fence !== (saved.fence ?? null) || offline() || cfg.base !== statusOrigin) return false;
      try {
        const before = await readScope();
        if (!sameDiagnosticProof(before, saved) || !sameGrant(before.d04Grant, saved.d04Grant)) return false;
        if (!sameGrant(await liveD04Grant(cfg, before, cfg.sharedDevice, signal), saved.d04Grant)) return false;
        const after = await readScope();
        return sameDiagnosticProof(after, saved) && sameGrant(after.d04Grant, saved.d04Grant) && !offline() && !signal?.aborted;
      } catch { return false; }
    };
    let policyGeneration = 0, policyAt;
    const policyReady = () => policyAt !== undefined && now() >= policyAt && now() - policyAt < 30000;
    const statusCapability = !forSwitch && await activeStatusGrant() ? { async sendStatus(report, signal, canDispatch = () => true) {
      const keys = report && typeof report === 'object' ? Object.keys(report) : [];
      const count = report?.queued_batches, error = keys.includes('last_error') ? report.last_error : undefined;
      if (!keys.includes('queued_batches') || !Number.isSafeInteger(count) || count < 0 || count > 64 ||
        keys.some(k => k !== 'queued_batches' && k !== 'last_error') ||
        (keys.includes('last_error') && (!D04_ERRORS.has(error) || count === 0))) return { status: 400 };
      if (signal?.aborted || !canDispatch()) return { status: 410 };
      if (!policyReady() || !await activeStatusGrant(signal) || !policyReady()) return { status: 403 };
      if (localWithdrawal || signal?.aborted || !canDispatch()) return { status: 410 };
      policyAt = undefined; // one observation per successful policy check; never persisted or retried
      const timeout = AbortSignal.timeout(5000);
      const response = await request(statusOrigin + '/api/extension-logs/status?mode=extension&device_id=' + encodeURIComponent(cfg.sharedDevice), {
        method: 'POST', headers: { Authorization: 'Bearer ' + cfg.key, 'X-Agreement-Device': saved.deviceCredential,
          'Content-Type': 'application/json' }, body: JSON.stringify({ queued_batches: count, ...(error ? { last_error: error } : {}) }),
        credentials: 'omit', redirect: 'error', cache: 'no-store', referrerPolicy: 'no-referrer',
        signal: signal ? AbortSignal.any([signal, timeout]) : timeout
      });
      if (response.status === 200) {
        const value = await readAgreementJSON(response, 1024).catch(() => null);
        return {status: 200, body: typeof value?.accepted === 'boolean' && Object.keys(value).length === 1 ? {accepted: value.accepted} : null};
      }
      void response.body?.cancel().catch(() => {});
      return {status: response.status};
    }} : {};
    const switchCapability = forSwitch ? { async sendSwitch(enabled, changed, signal) {
      if (typeof enabled !== 'boolean' || typeof changed !== 'boolean' || !policyReady()) return false;
      const current = await readScope();
      if (!sameDiagnosticProof(current, saved) || localWithdrawal || signal.aborted || offline() || !policyReady()) return false;
      policyAt = undefined;
      const response = await request(cfg.base + '/api/extension-logs/switch-state', {
        method: 'POST', headers: {...extensionMode, Authorization: 'Bearer ' + cfg.key, 'X-Agreement-Device': saved.deviceCredential,
          'Content-Type': 'application/json'},
        body: JSON.stringify({device_id: cfg.sharedDevice, enabled, changed}),
        signal: AbortSignal.any([signal, AbortSignal.timeout(5000)]),
        credentials: 'omit', redirect: 'error', cache: 'no-store', referrerPolicy: 'no-referrer'
      });
      void response.body?.cancel().catch(() => {});
      return response.status === 204;
    }} : {};
    const runLogCapability = forRunLog ? {
      stackDiagnosticsAllowed: EXTENSION_STACK_HASHES.has(saved.automaticHash),
      async sendRunLog(packet, signal, canDispatch = () => true) {
      const current = await readScope();
      if (localWithdrawal || signal?.aborted || !sameDiagnosticProof(current, saved)) return {status: 403};
      if (!canDispatch()) return {status: 410};
      const timeout = AbortSignal.timeout(10000);
      const response = await request(cfg.base + '/api/extension-logs/extension-run-log', {
        method: 'POST',
        headers: {...extensionMode, Authorization: 'Bearer ' + cfg.key, 'X-Agreement-Device': saved.deviceCredential,
          'Content-Type': 'application/json'},
        body: JSON.stringify(packet), credentials: 'omit', redirect: 'error',
        cache: 'no-store', referrerPolicy: 'no-referrer',
        signal: signal ? AbortSignal.any([signal, timeout]) : timeout
      });
      if (response.status === 409) {
        const body = await readAgreementJSON(response, 1024).catch(() => null);
        return {status: 409, body};
      }
      void response.body?.cancel().catch(() => {});
      return {status: response.status};
    }} : {};
    return {binding, deviceId: cfg.sharedDevice, ...switchCapability, ...statusCapability, ...runLogCapability, async send(packet, signal, canDispatch = () => true) {
      const generation = packet === null ? ++policyGeneration : undefined;
      if (packet === null) policyAt = undefined;
      const current = await readScope();
      if (localWithdrawal || signal.aborted || !sameDiagnosticProof(current, saved)) return {status: 403};
      if (!canDispatch()) return {status: 410};
      const response = await request(cfg.base + '/api/extension-logs/' + (packet === null ? 'receipt-policy?mode=extension' : 'batches'), {
        method: packet === null ? 'GET' : 'POST',
        headers: {...extensionMode, Authorization: 'Bearer ' + cfg.key, 'X-Agreement-Device': saved.deviceCredential,
          ...(packet === null ? {} : {'Content-Type': 'application/json'})},
        ...(packet === null ? {} : {body: JSON.stringify(packet)}), credentials: 'omit', redirect: 'error',
        cache: 'no-store', referrerPolicy: 'no-referrer', signal: AbortSignal.any([signal, AbortSignal.timeout(5000)])
      });
      if (response.status === 200 || response.status === 201) {
        const body = await readAgreementJSON(response, 16384).catch(() => null);
        if (generation === policyGeneration && response.status === 200 && body?.enabled === true
          && body.transport === 'receipt-v1') policyAt = now();
        return {status: response.status, body};
      }
      void response.body?.cancel().catch(() => {});
      return {status: response.status};
    }};
  }
  async function cache(cfg) {
    if (loadedCache?.scope === cfg.scope) return loadedCache.data;
    const { cacheKey } = names(cfg);
    const data = (await read([cacheKey]))[cacheKey];
    const verified = data?.document?.offlineOnly !== true && validDocument(data?.document) && await digest(data.document.body) === data.document.hash
      && uuidOK(data.deviceId);
    const result = verified ? data : {};
    loadedCache = { scope: cfg.scope, data: result };
    return result;
  }
  async function replaceCache(cfg, data) {
    await ensureCurrent(cfg);
    await write({ [names(cfg).cacheKey]: data });
    loadedCache = { scope: cfg.scope, data };
  }
  async function invalidateOffline(cfg, data) {
    if (!data.document || data.offlineProof === null) return data;
    const invalidated = { ...data, offlineProof: null };
    await replaceCache(cfg, invalidated);
    return invalidated;
  }
  function offlineProof(cfg, secret, fence, version, hash) {
    const parts = [cfg.keyHash, secret, fence ?? null];
    if (isDigestBoundNotice(version, hash)) parts.push(hash);
    return digest(JSON.stringify(parts));
  }
  async function retainsLocalPanel(cfg, data) {
    if (!data.document || data.acceptedVersion !== data.document.version || data.offlineProof === null) return false;
    const { credentialsKey } = names(cfg);
    const values = await read([credentialsKey, AGREEMENT_INSTALL_KEY, DIAGNOSTICS_WITHDRAWAL_FENCE]);
    const saved = values[credentialsKey], fence = values[DIAGNOSTICS_WITHDRAWAL_FENCE];
    if (values[AGREEMENT_INSTALL_KEY] !== 'complete' || saved?.deviceId !== data.deviceId
      || !/^agd_[A-Za-z0-9_-]{43}$/.test(text(saved.deviceCredential))) return false;
    if (data.offlineProof === undefined) {
      // Old caches did not record the key proof. Only an already confirmed
      // ordinary admission can tie one to the current settings without the network.
      return !isDigestBoundNotice(data.document.version, data.document.hash)
        && fence === undefined && Boolean(recordedDevice(cfg, cfg.keyHash));
    }
    return data.offlineProof === await offlineProof(cfg, saved.deviceCredential, fence, data.document.version, data.document.hash);
  }
  async function display(cfg, data, phase, pendingVersion = null) {
    if (cfg?.scope) await ensureCurrent(cfg);
    const install = (await read([AGREEMENT_INSTALL_KEY]))[AGREEMENT_INSTALL_KEY] ?? 'incomplete';
    const showReceipt = (phase === 'accepted' || phase === 'accepted-offline') && receiptTimeOK(data?.acceptedAt)
      && data.document?.version === data.acceptedVersion;
    const view = await publish({
      phase, pendingVersion,
      installState: install,
      acceptedVersion: data?.acceptedVersion ?? null,
      ...(showReceipt ? { acceptedAt: data.acceptedAt } : {}),
      // A first install must fetch a verified provider document; the bundle has no agreement.
      document: data?.document ?? null,
      ...(data?.publicReadOnly ? { publicReadOnly: true } : {}),
      canSign: phase === 'pending' && pendingVersion !== null,
      canWithdraw: phase === 'accepted' && cfg?.mode === 'extension',
      // View state is never an authorization grant; callers require a live proof.
      scope: cfg?.scope ?? null,
      serviceBase: cfg?.rawBase?.trim() || cfg?.base || normalizeAgreementBase(defaultBase)
    });
    if (cfg?.scope) await ensureCurrent(cfg);
    lastViewContext = cfg;
    return view;
  }
  function resetObsoleteReaders(cfg, document) {
    for (const [id, reader] of readers) {
      if (reader.scope !== cfg.scope || reader.version !== document.version || reader.hash !== document.hash) readers.delete(id);
    }
  }
  async function readPublicDocument(cfg, previous) {
    const value = await api(cfg, 'current', { max: MAX_DOCUMENT_JSON });
    const doc = { version: value?.version, hash: value?.content_hash, summary: value?.summary,
      body: value?.body, publishedAt: value?.publishedAt };
    if (value?.type !== 'user_agreement' || !validDocument(doc) || await digest(doc.body) !== doc.hash
      || (previous?.version === doc.version && previous.hash !== doc.hash && !knownNoticeUpdate(previous, doc.version, doc.hash))) return null;
    return doc;
  }
  async function readPendingConsent(cfg) {
    const credentialsKey = cfg.scope && names(cfg).credentialsKey;
    const saved = await read([AGREEMENT_PENDING_CONSENT_KEY, DIAGNOSTICS_WITHDRAWAL_FENCE,
      ...(credentialsKey ? [credentialsKey] : [])]);
    const intent = saved[AGREEMENT_PENDING_CONSENT_KEY];
    if (intent === undefined) { pendingConsentInvalidated = false; return null; }
    const device = saved[credentialsKey];
    if (!pendingConsentInvalidated && cfg.mode === 'extension' && cfg.scope
      && intent?.scope === cfg.scope && intent.deviceId === device?.deviceId && uuidOK(intent.deviceId)
      && intent.action === 'accept' && uuidOK(intent.requestId) && versionOK(intent.version) && hashOK(intent.hash)
      && Number.isSafeInteger(intent.epoch) && intent.epoch >= 0 && intent.epoch < Number.MAX_SAFE_INTEGER
      && Number.isFinite(intent.recordedAt) && now() >= intent.recordedAt && now() - intent.recordedAt < PENDING_CONSENT_MAX_AGE
      && Number.isFinite(intent.retryAt) && /^agd_[A-Za-z0-9_-]{43}$/.test(text(device?.deviceCredential))
      && intent.binding === await offlineProof(cfg, device.deviceCredential, saved[DIAGNOSTICS_WITHDRAWAL_FENCE])) return intent;
    await remove([AGREEMENT_PENDING_CONSENT_KEY]);
    pendingConsentInvalidated = false;
    return null;
  }
  async function recordPendingConsent(cfg, doc, prior) {
    const { credentialsKey } = names(cfg);
    const saved = await read([credentialsKey, DIAGNOSTICS_WITHDRAWAL_FENCE]);
    const device = saved[credentialsKey];
    await ensureCurrent(cfg);
    if (device?.deviceId !== prior.deviceId || !/^agd_[A-Za-z0-9_-]{43}$/.test(text(device?.deviceCredential))) {
      throw new Error('decision-changed');
    }
    const binding = await offlineProof(cfg, device.deviceCredential, saved[DIAGNOSTICS_WITHDRAWAL_FENCE]);
    await ensureCurrent(cfg);
    pendingConsentInvalidated = false;
    // This is the explicitly clicked decision, not a local consent receipt.
    // Save only the exact version/epoch/ID and a binding, not the secret or text.
    await write({ [AGREEMENT_PENDING_CONSENT_KEY]: {
      scope: cfg.scope, version: doc.version, hash: doc.hash, deviceId: prior.deviceId,
      action: 'accept', epoch: prior.epoch, requestId: prior.requestId, binding, recordedAt: now(), retryAt: 0
    } });
  }
  async function readStatus(cfg, credential) {
    const status = await api(cfg, 'status', { headers: { ...credential.headers, Accept: AGREEMENT_STATUS_ACCEPT } });
    if (!versionOK(status?.version) || OTHER_CLIENT_NOTICES.has(status.content_hash) || !hashOK(status.content_hash) || status.deviceId !== credential.deviceId
      || typeof status.needsAcceptance !== 'boolean') throw new Error('contract');
    return status;
  }
  async function syncPendingConsent(cfg, credential, status, intent, online) {
    if (intent.version !== status.version || intent.hash !== status.content_hash || intent.deviceId !== status.deviceId) {
      await remove([AGREEMENT_PENDING_CONSENT_KEY]);
      return { status };
    }
    if (intent.retryAt > now() && (!online || intent.limited)) return { status, pending: intent };
    const doc = { version: intent.version, hash: intent.hash };
    // Mark the attempt before network I/O so restart does not defeat backoff.
    const attempt = { ...intent, retryAt: now() + OFFLINE_RECHECK_MS, limited: false };
    await ensureCurrent(cfg);
    await write({ [AGREEMENT_PENDING_CONSENT_KEY]: attempt });
    try {
      const decision = await api(cfg, 'decisions', { headers: credential.headers });
      const same = await readPendingConsent(cfg);
      if (same?.requestId !== intent.requestId || !decisionMatches(decision, doc, credential.deviceId)
        || (decision.accepted ? decision.epoch !== intent.epoch + 1 : decision.epoch !== intent.epoch)) {
        await remove([AGREEMENT_PENDING_CONSENT_KEY]);
        return { status: await readStatus(cfg, credential) };
      }
      await sendDecision(cfg, doc, intent, credential);
      const confirmed = await readStatus(cfg, credential);
      await ensureCurrent(cfg);
      await remove([AGREEMENT_PENDING_CONSENT_KEY]);
      return { status: confirmed, committed: !confirmed.needsAcceptance
        && confirmed.version === doc.version && confirmed.content_hash === doc.hash ? intent : null };
    } catch (error) {
      await ensureCurrent(cfg);
      // A definitive conflict or revoked scope requires user interaction. Never
      // substitute a different epoch or silently fall back to legacy consents.
      if (error?.message === 'decision-changed' || (error?.status >= 400 && error.status < 500 && !error.temporary)) {
        await remove([AGREEMENT_PENDING_CONSENT_KEY]);
        const latest = await readStatus(cfg, credential);
        return { status: latest };
      }
      const pending = { ...attempt, retryAt: Math.max(attempt.retryAt, now() + (error?.wait ?? 0)),
        limited: error?.status === 429 || Boolean(error?.wait) };
      await write({ [AGREEMENT_PENDING_CONSENT_KEY]: pending });
      // Even a lost receipt cannot manufacture a new accepted UI state.
      return { status, pending };
    }
  }
  async function currentDocument(cfg, credential, status) {
    const value = await api(cfg, 'current?version=' + encodeURIComponent(status.version), { headers: credential.headers, max: MAX_DOCUMENT_JSON });
    const document = { version: value?.version, hash: value?.content_hash, summary: value?.summary,
      body: value?.body, publishedAt: value?.publishedAt };
    if (value?.type !== 'user_agreement' || document.version !== status.version || document.hash !== status.content_hash
      || value.needsAcceptance !== status.needsAcceptance || !validDocument(document)) throw new Error('contract');
    return document;
  }
  async function withdrawnView(cfg, phase) {
    const cached = cfg?.scope && await cache(cfg);
    return display(cfg, { document: cached?.document ?? null }, phase);
  }
  // Only the dedicated reader's explicit action enters this path. Never
  // publish a signable view to other tabs while the profile is paused.
  async function reviewWithdrawn(cfg, reader, local) {
    readers.delete(reader);
    if (!cfg.scope || offline()) return { ...local, reviewFailed: true };
    try {
      await bindKey(cfg);
      const credential = await credentials(cfg);
      await ensureCurrent(cfg);
      const status = await readStatus(cfg, credential);
      let doc = local.document;
      if (doc?.version !== status.version || canReviewUpdatedNotice(doc, status)) {
        doc = await currentDocument(cfg, credential, status);
      }
      if (doc.hash !== status.content_hash || await digest(doc.body) !== doc.hash) throw new Error('contract');
      await ensureCurrent(cfg);
      const preview = { ...local, phase: 'pending', canSign: true, pendingVersion: doc.version, document: doc, reconsent: true };
      saveReader(reader, cfg, doc, 'review', { preview, stillAccepted: !status.needsAcceptance });
      return preview;
    } catch { return { ...local, reviewFailed: true }; }
  }
  async function refresh(cfg, online = false) {
    const {hold, locked} = await withdrawalState();
    if (hold) return withdrawnView(cfg, hold);
    let pending = await readPendingConsent(cfg);
    if (cfg.mode !== 'extension') return display(null, null, cfg.mode);
    if (!cfg.scope) return display(cfg, null, cfg.base ? 'device-unavailable' : 'configuration');
    let previous = await cache(cfg);
    const { retryKey } = names(cfg);
    const storedFailure = (await read([retryKey]))[retryKey];
    const lastFailure = storedFailure?.keyHash === undefined || storedFailure.keyHash === cfg.keyHash ? storedFailure : undefined;
    const local = () => retainsLocalPanel(cfg, previous);
    const mayRetain = !lastFailure || (lastFailure.phase === 'unavailable' && lastFailure.temporary !== false);
    if (offline()) {
      return display(cfg, previous, pending ? 'sync-pending' : mayRetain && await local() ? 'accepted-offline' : 'offline');
    }
    if (pending?.retryAt > now() && (!online || pending.limited)) return display(cfg, previous, 'sync-pending');
    if (lastFailure && now() < lastFailure.until && (!online || lastFailure.limited)) {
      if (lastFailure.phase === 'configuration' && lastView?.publicReadOnly
        && lastView.scope === cfg.scope && lastViewContext?.revision === cfg.revision
        && lastViewContext?.keyHash === cfg.keyHash && lastView.document) {
        return display(cfg, lastView, lastFailure.phase);
      }
      return display(cfg, previous, pending ? 'sync-pending' : mayRetain && await local() ? 'accepted-offline' : lastFailure.phase);
    }
    let sourceReady = false;
    try {
      await ensureCurrent(cfg);
      await bindKey(cfg);
      sourceReady = true;
      const credential = await credentials(cfg);
      await ensureCurrent(cfg);
      let status = await readStatus(cfg, credential);
      let committed;
      if (pending) ({ status, pending, committed } = await syncPendingConsent(cfg, credential, status, pending, online));
      if (previous.document?.version === status.version && previous.document.hash !== status.content_hash) {
        // No cached consent, reader or queued batch crosses a body change.
        if (!canReviewUpdatedNotice(previous.document, status)) throw new Error('contract');
        readers.clear();
        previous = await invalidateOffline(cfg, previous);
      }
      if (status.needsAcceptance || (previous.document && (previous.document.version !== status.version || previous.deviceId !== credential.deviceId))) {
        // Record the negative before reading a new body. A failed download or
        // a worker restart must not revive the previously accepted version.
        previous = await invalidateOffline(cfg, previous);
      }
      const fence = (await read([DIAGNOSTICS_WITHDRAWAL_FENCE]))[DIAGNOSTICS_WITHDRAWAL_FENCE];
      const panelProof = status.needsAcceptance ? null : await offlineProof(cfg, credential.deviceCredential, fence,
        status.version, status.content_hash);
      const acceptedAt = !status.needsAcceptance && receiptTimeOK(status.acceptedAt) ? status.acceptedAt : null;
      let current = previous;
      if (current.deviceId !== credential.deviceId || current.document?.version !== status.version || current.document?.hash !== status.content_hash) {
        const document = await currentDocument(cfg, credential, status);
        const { stageKey } = names(cfg);
        try {
          await ensureCurrent(cfg);
          await write({ [stageKey]: document });
          const staged = (await read([stageKey]))[stageKey];
          if (!validDocument(staged) || staged.version !== status.version || staged.hash !== status.content_hash
            || await digest(staged.body) !== staged.hash) throw new Error('contract');
          current = {
            document: staged, deviceId: credential.deviceId,
            acceptedVersion: status.needsAcceptance ? previous.acceptedVersion ?? null : status.version,
            offlineProof: panelProof, acceptedAt
          };
          await replaceCache(cfg, current);
        } finally {
          await remove([stageKey]).catch(() => {});
        }
      }
      const acceptedVersion = status.needsAcceptance ? (current.acceptedVersion === status.version ? null : current.acceptedVersion) : status.version;
      if (current.acceptedVersion !== acceptedVersion || current.offlineProof !== panelProof || current.acceptedAt !== acceptedAt) {
        current = { ...current, acceptedVersion, offlineProof: panelProof, acceptedAt };
        await replaceCache(cfg, current);
      }
      previous = current;
      await ensureCurrent(cfg);
      if (!pending && !status.needsAcceptance && (await read([AGREEMENT_INSTALL_KEY]))[AGREEMENT_INSTALL_KEY] !== 'complete') {
        await write({ [AGREEMENT_INSTALL_KEY]: 'complete' });
      }
      if (storedFailure) await remove([retryKey]).catch(() => {});
      resetObsoleteReaders(cfg, current.document);
      if (committed) await noteD04Reaccept(cfg, current.document, committed).catch(() => {});
      if (pending) return display(cfg, current, 'sync-pending');
      const view = await display(cfg, current, status.needsAcceptance ? 'pending' : 'accepted', status.needsAcceptance ? status.version : null);
      if (locked && view.phase === 'accepted') await remove([AGREEMENT_SETTINGS_LOCK_KEY]);
      return view;
    } catch (error) {
      await ensureCurrent(cfg);
      const phase = ['not-published', 'version-changed', 'configuration', 'contract', 'source-unconfirmed'].includes(error?.message)
        ? error.message : 'unavailable';
      const temporary = phase === 'unavailable' && error?.temporary === true;
      if (pending && ['not-published', 'version-changed', 'configuration', 'source-unconfirmed'].includes(phase)) {
        await remove([AGREEMENT_PENDING_CONSENT_KEY]);
        pending = null;
      }
      if (!temporary) previous = await invalidateOffline(cfg, previous);
      if (phase === 'source-unconfirmed') return display(cfg, previous, phase);
      const retained = temporary && await local();
      const installState = (await read([AGREEMENT_INSTALL_KEY]))[AGREEMENT_INSTALL_KEY];
      const quiet = Boolean(pending) || retained || needsAgreementRecheck({ phase, installState });
      const failures = (lastFailure?.failures ?? 0) + 1;
      await write({ [retryKey]: { failures, phase, temporary, keyHash: cfg.keyHash,
        limited: error?.status === 429 || Boolean(error?.wait),
        until: now() + Math.max(quiet ? OFFLINE_RECHECK_MS : 0, error?.wait ?? 0,
          Math.min(300000, 5000 * 2 ** Math.min(failures - 1, 6))) } }).catch(() => {});
      // Published text is public. A rejected device proof or token must not hide it,
      // but this view never updates the device-scoped cache or permits signing.
      if (sourceReady && phase === 'configuration') {
        await ensureCurrent(cfg);
        const document = await readPublicDocument(cfg, previous.document).catch(() => null);
        if (document) return display(cfg, { document, publicReadOnly: true }, phase);
      }
      return display(cfg, previous, pending ? 'sync-pending' : retained ? 'accepted-offline' : phase);
    }
  }
  function matches(current, view) {
    return lastViewContext?.keyHash === current.keyHash && lastViewContext?.revision === current.revision
      && view?.scope === current.scope && view.canSign === true && view.document;
  }
  async function observeDecision(cfg, doc, action, allowLegacy) {
    const credential = await credentials(cfg);
    await ensureCurrent(cfg);
    let state;
    try {
      state = await api(cfg, 'decisions', { headers: credential.headers });
    } catch (error) {
      if (allowLegacy && error?.status === 404 && !isDigestBoundNotice(doc.version, doc.hash)) {
        return { deviceId: credential.deviceId, legacy: true };
      }
      throw error;
    }
    await ensureCurrent(cfg);
    if (!decisionMatches(state, doc, credential.deviceId) || state.epoch === Number.MAX_SAFE_INTEGER
      || state.accepted !== (action === 'withdraw')) throw new Error('decision-changed');
    return { deviceId: credential.deviceId, epoch: state.epoch, requestId: crypto.randomUUID() };
  }
  function decisionMatches(value, doc, deviceId) {
    return value?.version === doc.version && value.content_hash === doc.hash && value.deviceId === deviceId
      && Number.isSafeInteger(value.epoch) && value.epoch >= 0 && typeof value.accepted === 'boolean';
  }
  function saveReader(reader, cfg, doc, action, snapshot) {
    if (readers.size >= 256 && !readers.has(reader)) readers.delete(readers.keys().next().value);
    readers.set(reader, { ...snapshot, action, scope: cfg.scope, keyHash: cfg.keyHash, revision: cfg.revision, version: doc.version, hash: doc.hash, reached: now() });
  }
  function readerMatches(prior, cfg, doc, action) {
    return prior?.action === action && prior.scope === cfg.scope && prior.keyHash === cfg.keyHash && prior.revision === cfg.revision
      && prior.version === doc.version && prior.hash === doc.hash;
  }
  async function sendDecision(cfg, doc, prior, boundCredential) {
    await ensureCurrent(cfg);
    const credential = boundCredential ?? await credentials(cfg);
    await ensureCurrent(cfg);
    if (credential.deviceId !== prior.deviceId) throw new Error('decision-changed');
    const headers = { ...credential.headers, 'Content-Type': 'application/json' };
    if (prior.legacy === true) {
      // Compatibility only when the provider did not expose GET decisions
      // *before* the ordinary reading began. Never downgrade a failed POST.
      const result = await api(cfg, 'consents', { method: 'POST', headers, body: JSON.stringify({ version: doc.version }) });
      if (result?.accepted !== true || result.version !== doc.version || result.deviceId !== prior.deviceId
        || !dateOK(result.acceptedAt)) throw new Error('contract');
      return;
    }
    const result = await api(cfg, 'decisions', { method: 'POST', headers, body: JSON.stringify({
      version: doc.version, content_hash: doc.hash, epoch: prior.epoch, request_id: prior.requestId, action: prior.action
    }) });
    if (!decisionMatches(result, doc, prior.deviceId) || result.epoch !== prior.epoch + 1
      || result.request_id !== prior.requestId || !dateOK(result.decidedAt)
      || result.accepted !== (prior.action === 'accept')) throw new Error('contract');
  }
  async function withdraw(cfg, view, operation, data, reader) {
    const doc = view?.document;
    if (view?.phase !== 'accepted' || !view.canWithdraw || !doc || doc.version !== data.version || doc.hash !== data.hash
      || (operation === 'prepare-withdraw' && offline())) {
      readers.delete(reader);
      return { ...view, withdrawResult: 'changed' };
    }
    if (operation === 'prepare-withdraw') {
      readers.delete(reader);
      try {
        const snapshot = await observeDecision(cfg, doc, 'withdraw', false);
        saveReader(reader, cfg, doc, 'withdraw', snapshot);
        return { ...view, withdrawReady: true };
      } catch (error) {
        if (error?.status === 404) return { ...view, withdrawResult: 'unsupported' };
        return { ...await refresh(cfg, true), withdrawResult: 'changed' };
      }
    }
    const prior = readers.get(reader);
    readers.delete(reader); // Only this exact pre-confirmation snapshot can dispatch.
    if (!readerMatches(prior, cfg, doc, 'withdraw') || now() - prior.reached > 300000) {
      return { ...view, withdrawResult: 'changed' };
    }
    readers.clear();
    localWithdrawal = 'withdrawal-unconfirmed';
    try {
      // Persist the stop before the only permitted request. A lost response
      // never schedules a retry or a follow-up status read.
      await write({ [AGREEMENT_WITHDRAWAL_HOLD_KEY]: localWithdrawal, [AGREEMENT_SETTINGS_LOCK_KEY]: true,
        [DIAGNOSTICS_WITHDRAWAL_FENCE]: crypto.randomUUID() });
      await remove([AGREEMENT_PENDING_CONSENT_KEY]);
      if (offline()) throw new Error('offline');
      await sendDecision(cfg, doc, prior);
      await write({ [AGREEMENT_WITHDRAWAL_HOLD_KEY]: 'withdrawn' });
      localWithdrawal = 'withdrawn';
    } catch { /* The local stop remains in effect even if the provider is unreachable. */ }
    return { ...await withdrawnView(cfg, localWithdrawal), withdrawResult: localWithdrawal === 'withdrawn' ? 'withdrawn' : 'unconfirmed' };
  }
  async function saveSource(cfg, updates, { hold, locked }) {
    // A pending re-sign belongs to the original service and identity. Stop
    // automatic retries in the same write that changes either of them.
    const changedIdentity = updates[KEY] !== cfg.key || (BASE in updates && updates[BASE] !== cfg.base);
    if (locked && !hold && changedIdentity) updates[AGREEMENT_WITHDRAWAL_HOLD_KEY] = 'withdrawal-unconfirmed';
    await write(updates);
    changed();
    if (locked && changedIdentity) await remove([AGREEMENT_PENDING_CONSENT_KEY]);
  }
  async function dispatch(operation, data, reader, received) {
    if (operation === 'abandon') { readers.delete(reader); return null; }
    const {hold, locked} = await withdrawalState();
    if (operation === 'diagnose' && (locked || received?.locked !== false)) return {state:'agreement-required'};
    if (SOURCE_EDITS.has(operation) && (received?.locked !== locked || received.hold !== hold)) {
      return operation === 'clear-source-key' ? {cleared:false} : {sourceError:'协议状态已变更，请核对设置后重试。'};
    }
    if (operation === 'admit-device' || isAuthorization(operation)) {
      if (locked || (await read([LEARNING_ENABLED_KEY]))[LEARNING_ENABLED_KEY] === false) {
        return isAuthorization(operation) ? { allowed: false } : null;
      }
      if (operation === 'admit-device') return admitDevice(data);
    }
    if (operation === 'install') {
      readers.clear();
      await write({ [AGREEMENT_INSTALL_KEY]: 'incomplete', [AGREEMENT_VIEW_KEY]: null });
      await remove([AGREEMENT_PENDING_CONSENT_KEY]);
      lastView = undefined;
      lastViewContext = undefined;
      return null;
    }
    if (operation === 'source-settings') {
      const cfg = await configuration();
      const editable = cfg.mode === 'extension';
      const provider = cfg.approved;
      const trusted = (cfg.base.startsWith('https://') && cfg.base === normalizeAgreementBase(defaultBase))
        || (lanApproved(cfg, provider) && provider?.base === cfg.base && provider.rawBase === cfg.rawBase && provider.key === cfg.key);
      // Expose neither the credential nor any API path in the navigation target.
      return { serviceBase: cfg.base || cfg.rawBase.trim(), editable, hasToken: editable && !!cfg.key,
        website: editable && !locked && cfg.base && trusted ? new URL(cfg.base).origin + '/' : '' };
    }
    const cfg = await context();
    if (hold && !SOURCE_EDITS.has(operation)) {
      const local = await withdrawnView(cfg, hold);
      if (operation === 'review-withdrawn') return reviewWithdrawn(cfg, reader, local);
      const prior = readers.get(reader);
      if (!prior?.preview || !['prepare', 'accept'].includes(operation)) return local;
      readers.delete(reader);
      const { preview, stillAccepted } = prior;
      const doc = preview.document;
      if (!readerMatches(prior, cfg, doc, operation === 'prepare' ? 'review' : 'accept')
        || data.version !== doc.version || data.hash !== doc.hash || offline() || now() - prior.reached > 300000
        || (operation === 'accept' && now() - prior.reached < 5000)) return local;
      try {
        // A lost withdrawal response may mean the original acceptance is
        // still current. Only a fresh, deliberate click can resume it.
        const snapshot = await observeDecision(cfg, doc, stillAccepted ? 'withdraw' : 'accept', false);
        if (operation === 'prepare') {
          saveReader(reader, cfg, doc, 'accept', { ...snapshot, preview, stillAccepted });
          return preview;
        }
        if (prior.epoch !== snapshot.epoch || prior.deviceId !== snapshot.deviceId) return local;
        if (!stillAccepted) await recordPendingConsent(cfg, doc, prior);
        await ensureCurrent(cfg);
        // Older versions wrote only the hold. Persist the settings lock
        // before releasing it, including when the previous POST was lost.
        await write({ [AGREEMENT_SETTINGS_LOCK_KEY]: true });
        await remove([AGREEMENT_WITHDRAWAL_HOLD_KEY]);
        localWithdrawal = undefined;
        readers.clear();
        return await refresh(cfg, true);
      } catch { return { ...local, reviewFailed: true }; }
    }
    if (operation === 'panel-view') {
      // A passive re-render can only reuse a view prepared for these exact
      // settings. Never combine a former provider/identity's receipt with them.
      if (!cfg.scope || lastView?.scope !== cfg.scope || lastViewContext?.keyHash !== cfg.keyHash
        || lastViewContext?.revision !== cfg.revision) return null;
      await ensureCurrent(cfg);
      return lastView;
    }
    if (operation === 'diagnose') return diagnose(cfg);
    if (operation === 'clear-source-key') {
      if (cfg.mode !== 'extension') return { cleared: false };
      const latest = await configuration();
      if (latest.rawBase !== cfg.rawBase || latest.mode !== cfg.mode || latest.key !== cfg.key || latest.sharedDevice !== cfg.sharedDevice || latest.scopeDevice !== cfg.scopeDevice) return { cleared: false };
      const approved = latest.approved;
      const confirmedBase = latest.base && lanApproved(latest, approved) && approved?.base === latest.base && approved?.rawBase === latest.rawBase;
      await saveSource(cfg, { [KEY]: '', [APPROVED_SOURCE]: confirmedBase ? { base: latest.base, rawBase: latest.rawBase, key: '', ...(approved.allowLAN && {allowLAN:true}) } : null }, {hold, locked});
      return { cleared: true }; // The worker storage listener refreshes without the removed key.
    }
    if (operation === 'configure-source' || operation === 'confirm-source') {
      if (cfg.mode !== 'extension') return display(null, null, 'configuration');
      const newBase = normalizeAgreementBase(data.base);
      if (!newBase || (operation === 'confirm-source' && newBase !== cfg.base)) {
        if (/^https?:\/\/\[[^\]]*%/i.test(text(data.base))) {
          return { ...lastView, sourceError: '浏览器不支持带接口区号的 IPv6 地址，请改用其他可达地址，或使用 HTTPS 域名。' };
        }
        return { ...lastView, sourceError: '请填写 HTTPS 服务地址。本机回环和局域网私有 IPv4、IPv6 地址可用 HTTP。' };
      }
      const lan = needsLANConfirmation(newBase);
      if (lan && data.allowLAN !== true) return { sourceError: '请先确认局域网 HTTP 明文传输风险。' };
      const newKey = text(data.key) || (newBase === cfg.base ? cfg.key : '');
      if (newKey && !/^[\x21-\x7e]{1,1024}$/.test(newKey)) return { ...lastView, sourceError: '访问令牌格式无效。' };
      const boundKey = newKey ? 'agreement.key-base.' + await digest(newKey) : '';
      const existing = boundKey ? (await read([boundKey]))[boundKey] : undefined;
      if (existing && existing !== newBase) return { ...lastView, sourceError: '请使用当前服务签发的访问令牌。' };
      const original = await configuration();
      if (original.rawBase !== cfg.rawBase || original.key !== cfg.key || original.mode !== cfg.mode
        || original.sharedDevice !== cfg.sharedDevice || original.scopeDevice !== cfg.scopeDevice) {
        return { ...lastView, sourceError: '题库配置已变更，请核对后重试。' };
      }
      await saveSource(cfg, { [BASE]: newBase, [KEY]: newKey, [APPROVED_SOURCE]: { base: newBase, rawBase: newBase, key: newKey, ...(lan && {allowLAN:true}) },
        ...(boundKey ? { [boundKey]: newBase } : {}) }, {hold, locked});
      if (locked) return { serviceBase: newBase, sourceSaved: true };
      const configured = await context();
      if (configured.scope) await remove([names(configured).retryKey]).catch(() => {});
      const view = await refresh(configured).catch(() => null);
      return { ...view, serviceBase: newBase, sourceSaved: true };
    }
    if (operation === 'agreement-required') {
      if (!cfg.scope || !cfg.learningEnabled || locked) return null;
      await invalidateOffline(cfg, await cache(cfg));
      readers.clear();
      return refresh(cfg, true);
    }
    if (isAuthorization(operation)) {
      if (!cfg.scope || !cfg.key || normalizeAgreementBase(data.base) !== cfg.base || data.keyHash !== cfg.keyHash) return { allowed: false };
      const view = await refresh(cfg);
      const current = await ensureCurrent(cfg);
      const matched = operation !== 'authorize-images' || (view.acceptedVersion === 'v1.0'
        && view.document?.version === 'v1.0' && EXTENSION_IMAGE_HASHES.has(view.document.hash));
      return { allowed: matched && current.learningEnabled && view.phase === 'accepted' && !offline() };
    }
    if (operation === 'refresh') return refresh(cfg, data.online === true);
    const view = lastView && lastViewContext?.keyHash === cfg.keyHash && lastViewContext?.revision === cfg.revision
      && lastView.scope === cfg.scope ? lastView : await refresh(cfg);
    if (operation === 'prepare-withdraw' || operation === 'withdraw') return withdraw(cfg, view, operation, data, reader);
    const doc = matches(cfg, view);
    if (!doc || doc.version !== data.version || doc.hash !== data.hash || (operation !== 'accept' && offline())) {
      return operation === 'accept' ? { ...view, resetReading: true } : view;
    }
    const prior = readers.get(reader);
    if (operation === 'prepare') {
      readers.delete(reader);
      try {
        const snapshot = await observeDecision(cfg, doc, 'accept', true);
        saveReader(reader, cfg, doc, 'accept', snapshot);
        return view;
      } catch {
        // Without a pre-click observed decision the reading timer must not
        // become a signing ticket, even if a locally cached view still looks pending.
        return { ...await refresh(cfg, true), canSign: false };
      }
    }
    if (operation !== 'accept' || !readerMatches(prior, cfg, doc, 'accept') || now() - prior.reached < 5000
      || now() - prior.reached > 300000 || (prior.legacy && offline())) {
      return operation === 'accept' ? { ...view, resetReading: true } : view;
    }
    readers.delete(reader);
    try {
      if (!prior.legacy) {
        await recordPendingConsent(cfg, doc, prior);
        const confirmed = await refresh(cfg, true);
        if (confirmed.phase === 'accepted' || confirmed.phase === 'sync-pending') readers.clear();
        return confirmed.phase === 'pending' ? { ...confirmed, resetReading: true } : confirmed;
      }
      await sendDecision(cfg, doc, prior);
      // Receipt alone is never authority; re-read status after the commit.
      const confirmed = await refresh(cfg, true);
      if (confirmed.phase === 'accepted') {
        readers.clear();
        await noteD04Reaccept(cfg, doc, prior).catch(() => {});
      }
      return confirmed.phase === 'pending' ? { ...confirmed, resetReading: true } : confirmed;
    } catch (error) {
      await ensureCurrent(cfg);
      const previous = await cache(cfg);
      if (error?.status === 409 || error?.message === 'decision-changed') return { ...await refresh(cfg, true), resetReading: true };
      if (error?.status === 401 || error?.status === 403) return display(cfg, previous, 'configuration');
      return display(cfg, previous, 'submit-failed');
    }
  }
  return { diagnosticAuthority,
    changed,
    abandonTab(tab) {
      for (const id of readers.keys()) if (id.startsWith(tab + ':')) readers.delete(id);
    },
    run(operation, data = {}, reader = '') {
      // Reject stale edits across withdrawal/re-signing while allowing a
      // newly opened settings form to make local changes in either state.
      const received = (SOURCE_EDITS.has(operation) || operation === 'diagnose') && withdrawalState().catch(() => null);
      const task = queue.then(async () => dispatch(operation, data, reader, await received)).catch(() =>
        isAuthorization(operation) ? { allowed: false } : operation === 'admit-device' ? null
          : { phase: 'configuration', canSign: false, document: null, pendingVersion: null });
      queue = task;
      return task;
    }
  };
}
