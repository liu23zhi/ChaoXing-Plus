import { createDiagnostics, serviceURL, BASE, KEY, DEVICE } from '../../src/extension-log-core.mjs';

// Compatibility fixture for the pinned pre-receipt provider only.
// Use the test's loopback transport. Never send through a real network fallback.
export async function sendLegacyExamFixture(settings, activation, { version, send }) {
  try {
    if (!version || typeof send !== 'function') return false;
    const original = settings || {}, key = original['common.settings.tiku-adapter.script-session-token'];
    const bound = original['common.settings.tiku-adapter.script-identity'];
    const service = serviceURL(original[BASE]), device = original[DEVICE];
    if (!service || !device || !key || key !== original[KEY] || !bound || bound !== activation?.identity) return false;
    const expires = Date.parse(activation.expiresAt);
    if (!Number.isFinite(expires) || expires <= Date.now()) return false;
    const storage = { get: async keys => Object.fromEntries(keys.map(k => [k, original[k]])) };
    const values = {};
    const session = {
      get: async k => ({ [k]: values[k] }),
      set: async v => Object.assign(values, v),
      remove: async k => { delete values[k]; },
    };
    const engine = createDiagnostics({
      storage, session, version, send, nativeExam: () => ({ key, identity: bound, expires }),
    });
    await engine.record('extension.ready');
    return (await engine.status()).state === 'enabled';
  } catch { return false; }
}
