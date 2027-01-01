import {
  AGREEMENT_CONFIG_KEYS, AGREEMENT_VIEW_KEY, DIAGNOSTICS_WITHDRAWAL_FENCE, LEARNING_ENABLED_KEY,
  SETTINGS_LOCK_KEYS, digest, settingsLocked
} from './extension-agreement-core.js';
import {
  DEEP_THINKING_KIND, DEEP_THINKING_KEYS, DEEP_THINKING_SETTINGS_PAGE,
  deepThinkingChoice, isDeepThinkingTarget, readDeepThinkingState
} from './extension-deep-thinking.js';

const [baseKey, keyKey, deviceKey, instanceKey, scriptKey] = AGREEMENT_CONFIG_KEYS;
const sessionKey = 'deep-thinking.inline-dialogs';
const tokenPattern = /^[a-f0-9-]{36}$/;
const mountLeaseMs = 10000;
const choiceLeaseMs = 10 * 60 * 1000;
const sameDocument = (sender, grant) => sender.documentId === grant;

export function registerDeepThinking(chrome) {
  const extensionOrigin = chrome.runtime.getURL('').replace(/\/$/, '');
  const settingsUrl = chrome.runtime.getURL(DEEP_THINKING_SETTINGS_PAGE);
  const session = chrome.storage.session;
  let inMemory = {};
  let pending = Promise.resolve();
  async function inspect() {
    const values = await chrome.storage.local.get([
      ...DEEP_THINKING_KEYS, ...AGREEMENT_CONFIG_KEYS, AGREEMENT_VIEW_KEY, LEARNING_ENABLED_KEY,
      ...SETTINGS_LOCK_KEYS, DIAGNOSTICS_WITHDRAWAL_FENCE
    ]);
    const view = values[AGREEMENT_VIEW_KEY];
    const allowed = values[LEARNING_ENABLED_KEY] !== false && !settingsLocked(values)
      && !values[instanceKey] && !values[scriptKey] && view?.phase === 'accepted';
    const scope = allowed ? await digest(JSON.stringify([
      values[baseKey], values[keyKey], values[deviceKey], view.scope, view.document?.hash,
      values[DIAGNOSTICS_WITHDRAWAL_FENCE]
    ])) : null;
    return { state: { ...readDeepThinkingState(values), allowed }, scope };
  }

  async function grants() {
    const saved = session ? (await session.get(sessionKey))[sessionKey] : inMemory;
    return Object.fromEntries(Object.entries(saved ?? {}).filter(([, grant]) => grant?.expires > Date.now()));
  }
  async function store(value) {
    if (session) await session.set({ [sessionKey]: value });
    else inMemory = value;
  }
  function enqueue(work) {
    const task = pending.then(work).catch(() => null);
    pending = task;
    return task;
  }
  chrome.storage.onChanged?.addListener((changes, area) => {
    if (area === 'local' && SETTINGS_LOCK_KEYS.some(key => changes[key]?.newValue !== undefined)) {
      void enqueue(() => store({}));
    }
  });

  chrome.runtime.onMessage.addListener((message, sender, respond) => {
    const op = message?.operation;
    if (message?.kind !== DEEP_THINKING_KIND || sender.id !== chrome.runtime.id
      || !Number.isInteger(sender.tab?.id) || typeof sender.documentId !== 'string' || !sender.documentId
      || (op !== 'release' && sender.documentLifecycle && sender.documentLifecycle !== 'active')) return false;
    const tab = sender.tab.id;
    const top = sender.frameId === 0 && isDeepThinkingTarget(sender.url)
      && sender.origin === new URL(sender.url).origin;
    const embedded = sender.frameId > 0 && sender.origin === extensionOrigin && sender.url === settingsUrl
      && isDeepThinkingTarget(sender.tab.url);
    const token = message.token;
    if ((op === 'open' || op === 'prompt') && top && Object.keys(message).length === 2) {
      void enqueue(async () => {
        const { state, scope } = await inspect();
        const active = await grants();
        const replaced = active[tab] && !sameDocument(sender, active[tab].topDocument);
        if (replaced) delete active[tab]; // The previous document may disappear before sending release.
        if (!state.allowed || (op === 'prompt' && (state.prompted || Object.keys(active).length > 0))) {
          if (replaced) await store(active);
          return { opened: false };
        }
        const token = crypto.randomUUID();
        active[tab] = { token, topDocument: sender.documentId, origin: sender.origin, scope, expires: Date.now() + mountLeaseMs };
        await store(active);
        return { opened: true, token };
      }).then(value => respond(value ?? { opened: false }));
      return true;
    }
    if (typeof token !== 'string' || !tokenPattern.test(token)) return false;
    if (op === 'release' && top && Object.keys(message).length === 3) {
      void enqueue(async () => {
        const active = await grants(), grant = active[tab];
        if (grant?.token === token && sameDocument(sender, grant.topDocument)) {
          delete active[tab];
          await store(active);
        }
        return null;
      }).then(respond);
      return true;
    }
    if (!embedded || (op === 'inspect' ? Object.keys(message).length !== 3
      : typeof message.enabled !== 'boolean' || (op === 'choose' ? Object.keys(message).length !== 4
        : op !== 'change' || typeof message.expected !== 'boolean' || Object.keys(message).length !== 5))) return false;

    void enqueue(async () => {
      const active = await grants(), grant = active[tab];
      if (grant?.token !== token || new URL(sender.tab.url).origin !== grant.origin
        || (grant.frameDocument ? !sameDocument(sender, grant.frameDocument) : op !== 'inspect')) return null;
      const { state, scope } = await inspect();
      const allowed = state.allowed && scope === grant.scope;
      if (op === 'inspect') {
        if (!allowed) return { ...state, allowed: false };
        if (!grant.frameDocument) {
          grant.frameDocument = sender.documentId;
          grant.expires = Date.now() + choiceLeaseMs;
          await store(active);
        }
        return state;
      }
      if (!allowed) return { saved: false };
      // First explicit choice wins. Later changes have to match the value read by this dialog.
      if (op === 'choose' && state.prompted) return { saved: true };
      if (op === 'change' && (!state.prompted || message.expected !== state.enabled)) return { saved: false };
      await chrome.storage.local.set(deepThinkingChoice(message.enabled));
      return { saved: true };
    }).then(value => respond(value ?? (op === 'inspect' ? null : { saved: false })));
    return true;
  });

  chrome.tabs?.onRemoved?.addListener(tab => {
    void enqueue(async () => {
      const active = await grants();
      if (!Object.hasOwn(active, tab)) return;
      delete active[tab];
      await store(active);
    });
  });
}
