import {
  DEEP_THINKING_KIND, DEEP_THINKING_KEYS, DEEP_THINKING_SETTINGS_PAGE, isDeepThinkingTarget, readDeepThinkingState, type DeepThinkingState
} from '../extension-deep-thinking.js';
import { browserExtensionRuntime } from './agreement-gate.js';

type StorageChanged = (changes: Record<string, unknown>, areaName: string) => void;
type LocalStorage = {
  local: { get(keys: string[]): Promise<Record<string, unknown>> };
  onChanged: { addListener(listener: StorageChanged): void; removeListener(listener: StorageChanged): void };
};
type AgreementPresentation = Pick<EventTarget, 'addEventListener' | 'removeEventListener'> & { isAccepted(): boolean };
type GuideGlobals = {
  chrome?: { storage?: LocalStorage; runtime?: {
    sendMessage(message: Record<string, unknown>): Promise<{ opened?: boolean; token?: string } | undefined>;
  } };
  __CXPLUS_AGREEMENT_PRESENTATION__?: AgreementPresentation;
  __CXPLUS_PRIVATE_SETTINGS__?: { get(key: string): unknown };
};

declare const __CXPLUS_ORDINARY_NATIVE__: boolean;
const nativeManaged = typeof __CXPLUS_ORDINARY_NATIVE__ !== 'undefined' && __CXPLUS_ORDINARY_NATIVE__;
const globals = globalThis as GuideGlobals;
// Undefined is not a fresh/no-choice record: do not offer the guide or consume historical true until read succeeds.
let state: DeepThinkingState | undefined;
const observers = new Set<() => void>();
let closeDialog: (() => void) | undefined;
let opening: Promise<boolean> | undefined;
let dialogGeneration = 0;

export const browserDeepThinkingEnabled = () => nativeManaged
  ? globals.__CXPLUS_PRIVATE_SETTINGS__?.get('cx.new.study.deepThinking') === true
  : state?.enabled === true;
export const onBrowserDeepThinkingChanged = (callback: () => void) => { observers.add(callback); };

export async function openBrowserDeepThinkingSettings() {
  if (nativeManaged) return false;
  return requestChoice('open');
}

async function requestChoice(operation: 'open' | 'prompt') {
  const extension = browserExtensionRuntime();
  if (!extension || !globals.__CXPLUS_AGREEMENT_PRESENTATION__?.isAccepted()) return false;
  if (closeDialog) return true;
  if (opening) return opening;
  const url = extension.getURL?.(DEEP_THINKING_SETTINGS_PAGE);
  if (!url || !document.body) return false;
  const generation = dialogGeneration;
  opening = (async () => {
    try {
      const answer = await globals.chrome?.runtime?.sendMessage({ kind: DEEP_THINKING_KIND, operation });
      if (!answer?.opened || !answer.token) return false;
      if (generation !== dialogGeneration || !globals.__CXPLUS_AGREEMENT_PRESENTATION__?.isAccepted()) {
        release(answer.token);
        return false;
      }
      return mountDialog(url, answer.token);
    } catch {
      return false;
    }
  })().finally(() => { opening = undefined; });
  return opening;
}

function release(token: string) {
  try {
    void globals.chrome?.runtime?.sendMessage({ kind: DEEP_THINKING_KIND, operation: 'release', token }).catch(() => {});
  } catch { /* Extension context invalidated. */ }
}

function mountDialog(url: string, token: string) {
  const extensionOrigin = url.slice(0, url.lastIndexOf('/'));
  const host = document.createElement('div');
  host.id = 'cx-plus-deep-thinking-dialog';
  const root = host.attachShadow({ mode: 'closed' });
  const modal = document.createElement('dialog');
  modal.setAttribute('aria-label', '深度思考设置');
  const style = document.createElement('style');
  style.textContent = `
    dialog { position: fixed; inset: 0; width: 100%; height: 100%; max-width: none; max-height: none;
      margin: 0; padding: 0; border: 0; overflow: hidden; background: transparent; }
    dialog::backdrop { background: transparent; }
    iframe { width: 100%; height: 100%; display: block; border: 0; }`;
  const frame = document.createElement('iframe');
  frame.title = '深度思考设置';
  frame.src = url;
  modal.append(frame);
  root.append(style, modal);
  const timeout = setTimeout(close, 10000);
  const removed = new MutationObserver(() => { if (!host.isConnected) close(); });
  const parentMessage = (event: MessageEvent) => {
    if (event.source !== frame.contentWindow || event.origin !== extensionOrigin || event.data?.kind !== DEEP_THINKING_KIND) return;
    if (event.data.action === 'ready') clearTimeout(timeout);
    if (event.data.action === 'close') close();
  };
  function close() {
    if (closeDialog !== close) return;
    closeDialog = undefined;
    clearTimeout(timeout);
    removed.disconnect();
    window.removeEventListener('message', parentMessage);
    modal.close();
    host.remove();
    release(token);
  }
  closeDialog = close;
  window.addEventListener('message', parentMessage);
  // Send the capability to the exact extension origin, never set it in a
  // page-readable DOM attribute or receive a choice from the host page.
  frame.addEventListener('load', () => frame.contentWindow?.postMessage({
    kind: DEEP_THINKING_KIND, action: 'mount', token
  }, extensionOrigin), { once: true });
  modal.addEventListener('cancel', event => { event.preventDefault(); close(); });
  try {
    document.body.append(host);
    removed.observe(document.documentElement, { childList: true, subtree: true });
    modal.showModal();
    return true;
  } catch {
    close();
    return false;
  }
}

export async function startBrowserDeepThinking() {
  if (nativeManaged) return;
  const storage = globals.chrome?.storage;
  if (!browserExtensionRuntime() || !storage) return;
  const presentation = window === window.top && isDeepThinkingTarget(location.href)
    ? globals.__CXPLUS_AGREEMENT_PRESENTATION__ : undefined;
  let active = false;
  let generation = 0;
  let retry: ReturnType<typeof setTimeout> | undefined;
  let offered = false;
  let requesting = false;

  function render() {
    if (!presentation?.isAccepted()) closeDialog?.();
    if (!active || !state || state.prompted || offered || requesting || !presentation?.isAccepted()
      || document.visibilityState !== 'visible') return;
    requesting = true;
    void requestChoice('prompt').then(opened => {
      offered = opened;
      requesting = false;
    });
  }
  function publish(next: DeepThinkingState | undefined) {
    const previousEnabled = browserDeepThinkingEnabled();
    state = next;
    render();
    if (previousEnabled !== browserDeepThinkingEnabled()) for (const listener of observers) listener();
  }
  function clearRetry() {
    if (retry !== undefined) clearTimeout(retry);
    retry = undefined;
  }
  async function refresh(retryOnce = true) {
    clearRetry();
    const request = ++generation;
    publish(undefined);
    try {
      const values = await storage?.local.get(DEEP_THINKING_KEYS);
      if (!active || request !== generation) return;
      publish(readDeepThinkingState(values));
    } catch {
      if (active && request === generation && retryOnce) retry = setTimeout(() => { void refresh(false); }, 350);
    }
  }
  const changed: StorageChanged = (changes, areaName) => {
    if (active && areaName === 'local' && DEEP_THINKING_KEYS.some(key => key in changes)) void refresh();
  };
  function onFocus() {
    if (active && !state) void refresh();
    else render();
  }
  async function mount() {
    if (active) return;
    active = true;
    try { storage?.onChanged.addListener(changed); } catch { /* Extension context invalidated. */ }
    presentation?.addEventListener('change', render);
    if (presentation) document.addEventListener('visibilitychange', render);
    window.addEventListener('focus', onFocus);
    await refresh();
  }
  function unmount() {
    active = false;
    ++generation;
    ++dialogGeneration;
    closeDialog?.();
    clearRetry();
    try { storage?.onChanged.removeListener(changed); } catch { /* Extension context invalidated. */ }
    presentation?.removeEventListener('change', render);
    if (presentation) document.removeEventListener('visibilitychange', render);
    window.removeEventListener('focus', onFocus);
    publish(undefined);
  }
  window.addEventListener('pagehide', unmount);
  window.addEventListener('pageshow', mount);
  await mount();
}
