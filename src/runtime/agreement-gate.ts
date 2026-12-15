/** The ordinary browser bundle runs only as an isolated MV3 content script. */
declare const __CXPLUS_BROWSER_AGREEMENT_GATE__: boolean;
declare const __CXPLUS_ORDINARY_NATIVE__: boolean;
export const AGREEMENT_REQUIRED_MESSAGE = '请先阅读并同意当前用户协议，再试一次。';

export class AgreementRequiredError extends Error {
  constructor() {
    super(AGREEMENT_REQUIRED_MESSAGE);
    this.name = 'AgreementRequiredError';
  }
}

type ExtensionRuntime = {
  id?: string;
  getURL?: (path: string) => string;
  getManifest?: () => { version_name?: string };
  sendMessage?: (message: Record<string, unknown>) => Promise<{ allowed?: boolean; deviceId?: string; clientInstance?: string } | undefined>;
};
export function usesBrowserAgreementGate(): boolean {
  return typeof __CXPLUS_BROWSER_AGREEMENT_GATE__ !== 'undefined' && __CXPLUS_BROWSER_AGREEMENT_GATE__;
}
function usesOrdinaryNativeGate(): boolean {
  return typeof __CXPLUS_ORDINARY_NATIVE__ !== 'undefined' && __CXPLUS_ORDINARY_NATIVE__;
}
// Native consent authorizes only the configured endpoint. A 307 could
// otherwise forward a request body and device headers to another service.
export function nativeProviderRequestOptions(): Pick<RequestInit, 'redirect'> {
  return usesOrdinaryNativeGate() ? { redirect: 'error' } : {};
}
export function browserExtensionRuntime(): ExtensionRuntime | undefined {
  const runtime = (globalThis as { chrome?: { runtime?: ExtensionRuntime } }).chrome?.runtime;
  return usesBrowserAgreementGate() && runtime?.id && typeof runtime.sendMessage === 'function' ? runtime : undefined;
}

type PrivateAgreementState = {
  get?: (key: string) => unknown;
  locked?: () => boolean;
  isAnswerSetting?: (key: string) => boolean;
  revision?: () => number;
  onLockChange?: (listener: () => void) => void;
  nativeAuthorization?: (allowed: boolean, revision?: number) => void;
};

function privateState() {
  return (globalThis as { __CXPLUS_PRIVATE_SETTINGS__?: PrivateAgreementState }).__CXPLUS_PRIVATE_SETTINGS__;
}

export function browserSettingsLocked(): boolean {
  return usesBrowserAgreementGate() && privateState()?.locked?.() === true;
}

export function isBrowserAnswerSetting(key: string): boolean {
  return usesBrowserAgreementGate() && privateState()?.isAnswerSetting?.('cx.new.study.' + key) === true;
}

export function onBrowserSettingsLockChanged(listener: () => void) {
  if (!usesBrowserAgreementGate()) return;
  const bridge = privateState();
  if (bridge) bridge.onLockChange?.(listener);
  else {
    // On a very early injection there is no documentElement yet; the
    // isolated bootstrap installs the bridge at DOMContentLoaded.
    const boot = (globalThis as { __CXPLUS_EXTENSION_BOOT__?: Promise<boolean> }).__CXPLUS_EXTENSION_BOOT__;
    void boot?.then(active => { if (active) privateState()?.onLockChange?.(listener); });
  }
}

export async function hasTikuAgreement(base: string, key: string, mayDispatch?: () => boolean): Promise<boolean> {
  if (!usesBrowserAgreementGate()) return true;
  const runtime = browserExtensionRuntime();
  if (!runtime || !navigator.onLine) return false;
  const ordinaryNative = usesOrdinaryNativeGate();
  if (!ordinaryNative && (!base || !key || browserSettingsLocked())) return false;
  const settings = privateState();
  if (ordinaryNative) {
    // The native wire deliberately carries only a boolean. Bind that answer
    // locally to the host's private source, never to a caller-supplied URL.
    const configured = settings?.get?.('common.settings.tiku-adapter.baseurl');
    if (typeof configured !== 'string' || !base || !key || base.replace(/\/+$/, '') !== configured.replace(/\/+$/, '') ||
        key !== settings?.get?.('common.settings.tiku-adapter.key')) return false;
  }
  const revision = settings?.revision?.();
  const current = () => revision === settings?.revision?.() && (!mayDispatch || mayDispatch());
  try {
    let ordinaryScope = {};
    if (!ordinaryNative) {
      const hash = await crypto.subtle.digest('SHA-256', new TextEncoder().encode(key));
      const keyHash = Array.from(new Uint8Array(hash), value => value.toString(16).padStart(2, '0')).join('');
      ordinaryScope = { base, keyHash };
    }
    return await new Promise<boolean>(resolve => {
      let settled = false;
      const finish = (allowed: boolean) => {
        if (settled) return;
        settled = true;
        clearTimeout(timer);
        window.removeEventListener('pagehide', onLeave);
        if (ordinaryNative && current()) settings?.nativeAuthorization?.(allowed, revision);
        resolve(allowed && current() && !browserSettingsLocked());
      };
      const onLeave = () => finish(false);
      const timer = setTimeout(onLeave, 20000);
      window.addEventListener('pagehide', onLeave, { once: true });
      void Promise.resolve()
        .then(() => {
          // Conflict recovery may end while the digest is in flight. Check at dispatch, not before hashing.
          if (settled || !current()) return;
          return runtime.sendMessage?.({ kind: 'chaoxing-plus:agreement', operation: 'authorize', ...ordinaryScope });
        })
        .then(answer => finish(answer?.allowed === true && navigator.onLine), onLeave);
    });
  } catch {
    return false;
  }
}
