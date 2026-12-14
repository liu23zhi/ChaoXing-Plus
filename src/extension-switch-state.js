import {
  AGREEMENT_CONFIG_KEYS, AGREEMENT_VIEW_KEY, AGREEMENT_WITHDRAWAL_HOLD_KEY,
  CONFIRMED_ADMISSION, DIAGNOSTICS_WITHDRAWAL_FENCE, LEARNING_ENABLED_KEY
} from './extension-agreement-core.js';

const ACK = 'extension.switch.last-confirmed.v1';

// Only observe the extension's own stored preference. A popup, content script
// or page cannot select a device, destination, time or account through messages.
export function registerExtensionSwitchState(api, authority) {
  const { local, session, onChanged } = api.storage;
  let active;
  const pending = [];

  async function report(change, signal) {
    const grant = await authority({ forSwitch: true });
    if (!grant?.sendSwitch || signal.aborted) return;
    const changed = change !== undefined;
    const enabled = changed ? change : (await local.get(LEARNING_ENABLED_KEY))[LEARNING_ENABLED_KEY] !== false;
    // A cold worker can observe the same accepted document again. A snapshot
    // never counts as a user action and cannot displace a queued real change.
    if (!changed) {
      const previous = (await session.get(ACK))[ACK];
      if (pending.length || (previous?.binding === grant.binding && previous.enabled === enabled)) return;
    }
    if (signal.aborted) return;
    const policy = await grant.send(null, signal);
    if (signal.aborted || policy?.status !== 200 || policy.body?.transport !== 'receipt-v1' || policy.body.enabled !== true) return;
    if (await grant.sendSwitch(enabled, changed, signal) && !signal.aborted) {
      await session.set({[ACK]: {binding: grant.binding, enabled}});
    }
  }

  async function flush() {
    if (active) return;
    while (pending.length) {
      const change = pending.shift();
      active = new AbortController();
      try { await report(change, active.signal); }
      catch { /* A failed observation cannot block local switching or create a false acknowledgement. */ }
      finally { active = undefined; }
    }
  }

  function observe(change) {
    // Bound rapid clicks to the most recent on/off pair. Keep the last
    // transition in order even when a previous request is still in flight.
    if (change === undefined && pending.length) return;
    if (pending.length === 2) pending.shift();
    pending.push(change);
    void flush();
  }
  // Recover an offline switch as a present-time snapshot only. Do not
  // attribute an old action to the hour when the browser reconnects.
  api.runtime.onStartup.addListener(() => observe());
  globalThis.addEventListener?.('online', () => observe());
  onChanged.addListener((changes, area) => {
    if (area !== 'local') return;
    if (changes[DIAGNOSTICS_WITHDRAWAL_FENCE] || changes[AGREEMENT_WITHDRAWAL_HOLD_KEY]
      || changes[CONFIRMED_ADMISSION] || AGREEMENT_CONFIG_KEYS.some(k => Object.hasOwn(changes, k))) {
      pending.length = 0;
      active?.abort();
      void session.remove(ACK).catch(() => {});
    }
    if (changes[AGREEMENT_WITHDRAWAL_HOLD_KEY]?.newValue !== undefined || changes[DIAGNOSTICS_WITHDRAWAL_FENCE]) return;
    const toggle = changes[LEARNING_ENABLED_KEY];
    if (typeof toggle?.newValue === 'boolean' && (toggle.oldValue !== false) !== toggle.newValue) {
      observe(toggle.newValue);
    } else if (changes[CONFIRMED_ADMISSION]?.newValue || changes[AGREEMENT_VIEW_KEY]?.newValue?.phase === 'accepted') {
      observe();
    }
  });
}
