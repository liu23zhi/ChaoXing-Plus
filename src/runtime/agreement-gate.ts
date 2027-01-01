import '../ordinary-provider.js';

const transport = (globalThis as typeof globalThis & {
  __CXPLUS_PROVIDER_TRANSPORT__: (url: string) => '' | 'https' | 'loopback' | 'lan';
}).__CXPLUS_PROVIDER_TRANSPORT__;

export function allowedProviderURL(url: string): boolean {
  return Boolean(transport(url));
}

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
// All modes bind credentials to the selected provider. Decline redirects
// before a server can send a POST body or a token to a different origin.
export async function fetchProvider(url: string, init: RequestInit): Promise<Response> {
  if (!allowedProviderURL(url)) throw new Error('题库服务需要 HTTPS。本机回环和局域网私有 IPv4、IPv6 地址可用 HTTP。');
  const browser = usesBrowserAgreementGate();
  const native = usesOrdinaryNativeGate();
  const mode = native ? 'native_browser' : 'extension';
  const headers = { ...(init.headers as Record<string, string> | undefined) };
  for (const field of Object.keys(headers)) {
    if (field.toLowerCase() === 'x-agreement-device') throw new AgreementRequiredError();
    if (field.toLowerCase() === 'x-client-mode') delete headers[field];
  }
  if (browser) headers['X-Client-Mode'] = mode;
  const revision = privateState()?.revision?.();
  const response = await fetch(url, { ...init, headers, redirect: 'error', credentials: 'omit', referrerPolicy: 'no-referrer' });
  if (browser && response.status === 403 && typeof response.clone === 'function') {
    const hint = await response.clone().json().catch(() => null);
    if (hint?.code === 'agreement_required' && hint.clientKind === mode) {
      if (privateState()?.revision?.() === revision && !browserSettingsLocked()) {
        if (native) privateState()?.nativeAuthorization?.(false, revision);
        else {
          try {
            await browserExtensionRuntime()?.sendMessage?.({ kind: 'chaoxing-plus:agreement', operation: 'agreement-required' });
          } catch { /* The request stays rejected when the worker is unavailable. */ }
        }
      }
      throw new AgreementRequiredError();
    }
  }
  return response;
}
export function browserExtensionRuntime(): ExtensionRuntime | undefined {
  const runtime = (globalThis as { chrome?: { runtime?: ExtensionRuntime } }).chrome?.runtime;
  return usesBrowserAgreementGate() && runtime?.id && typeof runtime.sendMessage === 'function' ? runtime : undefined;
}

type PrivateAgreementState = {
  get?: (key: string) => unknown;
  locked?: () => boolean;
  panelLocked?: () => boolean;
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

// This extra restriction is only for the panel. Keep the live authorization
// path able to refresh a pending or out-of-date agreement with the worker.
export function browserPanelSettingsLocked(): boolean {
  return usesBrowserAgreementGate() && (privateState()?.panelLocked?.() ?? browserSettingsLocked());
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

// 2027-01-02 修订：当前考试模式 v1.0 摘要（含题图、自身脚本调用帧与 CH552 辅助设备 SN 告知）。
export const EXAM_IMAGE_HASH = '9e404caaa8c9a65b0362d0d2dc86e701848d38bcd8c1c26fd28ccc991f5c8a13';
// 2026-12-31 修订：保留已发布考试模式 v1.0 题图与调用帧摘要，不覆盖历史签收。
export const EXAM_STACK_V1_HASH = '87971b0901e36873c4fff36cfa8df2fa04c3104554562a3752a4c2274385c2f1';
export const EXAM_IMAGE_V1_HASH = '97460f1b71be4b5b45c69d735559416a7b8fc3b500331ab02f0f3fd9e8131746';
export const EXAM_IMAGE_HASHES = new Set([EXAM_IMAGE_HASH, EXAM_STACK_V1_HASH, EXAM_IMAGE_V1_HASH]);

export async function hasImageAgreement(base: string, key: string, scriptIdentity = '', mayDispatch?: () => boolean): Promise<boolean> {
  if (!allowedProviderURL(base) || !key) return false;
  // Exam consent is bound to the leased script, not a browser installation.
  // The authenticated health probe must also confirm the exact exam digest.
  if (!usesBrowserAgreementGate()) {
    return /^sr_[A-Za-z0-9_-]{43}$/.test(key) && /^[0-9a-f]{64}$/.test(scriptIdentity)
      && (!mayDispatch || mayDispatch());
  }
  if (scriptIdentity) return false;
  return authorizeBrowser(base, key, 'authorize-images', mayDispatch);
}

export async function hasTikuAgreement(base: string, key: string, mayDispatch?: () => boolean): Promise<boolean> {
  if (!allowedProviderURL(base)) return false;
  if (!usesBrowserAgreementGate()) return true;
  return authorizeBrowser(base, key, 'authorize', mayDispatch);
}

async function authorizeBrowser(base: string, key: string, operation: 'authorize' | 'authorize-images', mayDispatch?: () => boolean): Promise<boolean> {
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
        if (ordinaryNative && operation === 'authorize' && current()) settings?.nativeAuthorization?.(allowed, revision);
        resolve(allowed && current() && !browserSettingsLocked());
      };
      const onLeave = () => finish(false);
      const timer = setTimeout(onLeave, 20000);
      window.addEventListener('pagehide', onLeave, { once: true });
      void Promise.resolve()
        .then(() => {
          // Conflict recovery may end while the digest is in flight. Check at dispatch, not before hashing.
          if (settled || !current()) return;
          return runtime.sendMessage?.({ kind: 'chaoxing-plus:agreement', operation, ...ordinaryScope });
        })
        .then(answer => finish(answer?.allowed === true && navigator.onLine), onLeave);
    });
  } catch {
    return false;
  }
}
