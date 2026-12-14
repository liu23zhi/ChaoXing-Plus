/**
 * Native/script sessions keep their existing injected identity. An ordinary
 * browser uses only a receipt confirmed by the isolated extension worker.
 * Client instances are never persisted in a clonable profile.
 */
import { runtimeStore } from './store.js';
import { AgreementRequiredError, browserExtensionRuntime, hasTikuAgreement, usesBrowserAgreementGate } from './agreement-gate.js';

declare const __CXPLUS_ORDINARY_NATIVE__: boolean;
declare const __DEFAULT_TIKU_BASE_URL__: string;

/** 持久化 key。归属 `common.settings.` 前缀，才能被 shared-store 通道同步。 */
export const DEVICE_ID_STORAGE_KEY = 'common.settings.device-id';
const HOST_BROWSER_STORAGE_KEY = 'common.settings.device-instance';
const SCRIPT_STORAGE_KEY = 'common.settings.tiku-adapter.script-identity';
const PROVIDER_STORAGE_KEY = 'common.settings.tiku-adapter.baseurl';
const UUID_V4 = /^[a-f\d]{8}-[a-f\d]{4}-4[a-f\d]{3}-[89ab][a-f\d]{3}-[a-f\d]{12}$/i;

/** 141 §7 规定的两个请求头名（服务端按这两个名字读）。 */
export const DEVICE_ID_HEADER = 'X-Device-Id';
export const DEVICE_INSTANCE_HEADER = 'X-Device-Instance';

/** 141 §6.3 的冲突错误码。服务端在 `device_id` 已登记但 instance 不同时返回。 */
export const DEVICE_ID_CONFLICT_CODE = 'DEVICE_ID_CONFLICT';

/**
 * 本次运行的实例标识。
 *
 * 普通扩展的模块级实例不读写 storage。每次 bundle 执行（＝每个新开的页面上下文）
 * 都会重新求值一次；托管浏览器则使用宿主为本次临时会话注入的实例。
 * 见文件头那段 ⚠️：一旦把它写进 storage，镜像复制的两份就再也分不开了。
 */
const clientInstance = createRandomId();

/** 共享存储不可用时保留本次运行的 ID。 */
let cachedDeviceId: string | undefined;

/**
 * 生成一个 UUIDv4 字符串。
 *
 * 刻意不用 `crypto.randomUUID()`：目标端包含 Windows 客户端的 CEF/Chromium 75，
 * 那是 Chromium 92 才有的 API（且要求 secure context）。`crypto.getRandomValues`
 * 在 Chromium 75 就有；再退一层到 `Math.random` 只是为了让「某个环境连
 * crypto 都没有」时不至于整个扩展崩掉 —— 设备 ID 的随机性要求是「多台机器不撞」，
 * 不是密码学强度。
 */
function createRandomId(): string {
  const bytes = new Uint8Array(16);
  let filled = false;
  try {
    const cryptoApi = (globalThis as { crypto?: Crypto }).crypto;
    if (cryptoApi?.getRandomValues) {
      cryptoApi.getRandomValues(bytes);
      filled = true;
    }
  } catch {
    // 极少数环境会禁用 crypto（或在不安全上下文里抛），退回 Math.random。
  }
  if (!filled) {
    for (let index = 0; index < bytes.length; index++) {
      bytes[index] = Math.floor(Math.random() * 256);
    }
  }
  // RFC 4122：version 4，variant 10xx。
  bytes[6] = (bytes[6] & 0x0f) | 0x40;
  bytes[8] = (bytes[8] & 0x3f) | 0x80;
  const hex: string[] = [];
  for (let index = 0; index < bytes.length; index++) {
    hex.push((bytes[index] + 0x100).toString(16).slice(1));
  }
  return `${hex.slice(0, 4).join('')}-${hex.slice(4, 6).join('')}-${hex.slice(6, 8).join('')}-${hex.slice(8, 10).join('')}-${hex.slice(10, 16).join('')}`;
}

function normalizeId(value: unknown): string {
  return typeof value === 'string' ? value.trim() : '';
}

/**
 * 直写一次 `chrome.storage.local`（存在才写）。
 *
 * 与 shared-store 事件桥是两条独立路径：桥依赖 `extension-entry.js` 在场且监听正常，
 * 直写不依赖。任一条成功就够了，所以这里全程 best-effort、绝不抛。
 */
function writeChromeStorage(key: string, value: unknown) {
  try {
    const storage = (globalThis as { chrome?: { storage?: { local?: { set?: (items: Record<string, unknown>, cb?: () => void) => undefined } } } })
      .chrome?.storage?.local;
    if (typeof storage?.set !== 'function') {
      return;
    }
    storage.set({ [key]: value }, () => {
      // 必须读一次 lastError，否则 MV3 会在控制台报未处理的写入错误。
      try {
        void (globalThis as { chrome?: { runtime?: { lastError?: unknown } } }).chrome?.runtime?.lastError;
      } catch {
        // ignore
      }
    });
  } catch {
    // storage 不可用（不透明 origin / 非扩展环境）时静默：ID 仍在内存与 localStorage 里。
  }
}

function readPersistedDeviceId(): string {
  try {
    return normalizeId(runtimeStore.get<string>(DEVICE_ID_STORAGE_KEY, ''));
  } catch {
    return '';
  }
}

function persistDeviceId(deviceId: string) {
  try {
    runtimeStore.set(DEVICE_ID_STORAGE_KEY, deviceId);
  } catch {
    // 写入失败也要让本次运行可用；下次加载会重新生成。
  }
  writeChromeStorage(DEVICE_ID_STORAGE_KEY, deviceId);
}

/**
 * 取本次运行要用的 deviceId：有持久化值就复用（＝复用槽位，不新增设备），没有才生成。
 */
function ensureDeviceId(): string {
  // The extension bridge also hydrates updates from other tabs. A live page must not
  // keep using its stale cached ID after that shared value changes.
  const persisted = readPersistedDeviceId();
  if (persisted) {
    cachedDeviceId = persisted;
    return persisted;
  }
  if (cachedDeviceId) return cachedDeviceId;
  cachedDeviceId = createRandomId();
  persistDeviceId(cachedDeviceId);
  return cachedDeviceId;
}

function hostBrowserId(): string {
  return normalizeId(runtimeStore.get(HOST_BROWSER_STORAGE_KEY, ''));
}

export const DEVICE_ADMISSION_REQUIRED_MESSAGE = '设备登记未确认。请核对当前用户协议和设备名额后重试。';
type ReceiptIdentity = { deviceId: string; clientInstance: string };
type AdmissionOptions = { readOnly?: boolean; rejectedId?: string; mayDispatch?: () => boolean };
type AdmissionSource = { baseurl: string; key: string };
let lastReceipt: { identity: ReceiptIdentity; revision: number | undefined } | undefined;

export function usesOrdinaryDeviceAdmission(): boolean {
  return usesBrowserAgreementGate()
    && !(typeof __CXPLUS_ORDINARY_NATIVE__ !== 'undefined' && __CXPLUS_ORDINARY_NATIVE__)
    && !hostBrowserId() && !runtimeStore.get(SCRIPT_STORAGE_KEY, '')
    && !(globalThis as { __CX_WIN_HOST__?: unknown }).__CX_WIN_HOST__;
}

/** Generic /api paths are not evidence that the destination is the configured adapter. */
export function matchesOrdinaryDeviceProvider(baseurl: string): boolean {
  const configured = normalizeId(runtimeStore.get(PROVIDER_STORAGE_KEY, ''))
    || (typeof __DEFAULT_TIKU_BASE_URL__ === 'string' ? __DEFAULT_TIKU_BASE_URL__ : '');
  try {
    const url = new URL(configured);
    return baseurl === url.origin + url.pathname.replace(/\/+$/, '');
  } catch { return false; }
}

/** Passive calls never manufacture a browser profile identity. */
export function getDeviceIdentity(): ReceiptIdentity {
  if (usesOrdinaryDeviceAdmission()) {
    if (lastReceipt && lastReceipt.revision === runtimeStore.getProviderConfigRevision()
      && lastReceipt.identity.deviceId === readPersistedDeviceId()) return lastReceipt.identity;
    return { deviceId: '', clientInstance: '' };
  }
  const browser = hostBrowserId();
  return { deviceId: ensureDeviceId(), clientInstance: UUID_V4.test(browser) ? browser : clientInstance };
}

function asHeaders(identity: ReceiptIdentity): Record<string, string> {
  return identity.deviceId && identity.clientInstance
    ? { [DEVICE_ID_HEADER]: identity.deviceId, [DEVICE_INSTANCE_HEADER]: identity.clientInstance } : {};
}

/** Synchronous callers are never a registration path. */
export function tikuAdapterDeviceHeaders(): Record<string, string> {
  return usesOrdinaryDeviceAdmission() ? {} : asHeaders(getDeviceIdentity());
}

async function requestBrowserAdmission(source: AdmissionSource, options: AdmissionOptions): Promise<ReceiptIdentity | undefined> {
  const runtime = browserExtensionRuntime();
  if (!runtime || !source.baseurl || !source.key || globalThis.navigator?.onLine === false) return;
  const revision = runtimeStore.getProviderConfigRevision();
  const valid = () => revision === runtimeStore.getProviderConfigRevision() && (!options.mayDispatch || options.mayDispatch());
  try {
    const digest = await crypto.subtle.digest('SHA-256', new TextEncoder().encode(source.key));
    const keyHash = Array.from(new Uint8Array(digest), byte => byte.toString(16).padStart(2, '0')).join('');
    if (!valid()) return;
    return await new Promise(resolve => {
      let settled = false;
      const finish = (value?: ReceiptIdentity) => {
        if (settled) return;
        settled = true;
        clearTimeout(timer);
        globalThis.window?.removeEventListener('pagehide', onLeave);
        resolve(value);
      };
      const onLeave = () => finish();
      const timer = setTimeout(onLeave, 19000);
      globalThis.window?.addEventListener('pagehide', onLeave, { once: true });
      void Promise.resolve().then(() => {
        if (settled || !valid()) return;
        return runtime.sendMessage?.({ kind: 'chaoxing-plus:agreement', operation: 'admit-device',
          base: source.baseurl, keyHash, ...(options.readOnly ? { readOnly: true } : {}),
          ...(options.rejectedId ? { rejectedId: options.rejectedId } : {}) });
      }).then(reply => {
        if (settled || !reply || Object.keys(reply).length !== 2 || typeof reply.deviceId !== 'string'
          || !/^[a-zA-Z0-9_.:-]{1,128}$/.test(reply.deviceId) || typeof reply.clientInstance !== 'string'
          || !UUID_V4.test(reply.clientInstance) || !valid()) { finish(); return; }
        const identity = { deviceId: reply.deviceId, clientInstance: reply.clientInstance };
        lastReceipt = { identity, revision };
        finish(identity);
      }, onLeave);
    });
  } catch { return; }
}

export async function tikuAdapterAdmittedDeviceHeaders(source: AdmissionSource, options: AdmissionOptions = {}): Promise<Record<string, string>> {
  if (!usesOrdinaryDeviceAdmission()) return tikuAdapterDeviceHeaders();
  const identity = await requestBrowserAdmission(source, options);
  if (identity) return asHeaders(identity);
  if (options.readOnly) return {};
  throw new Error(DEVICE_ADMISSION_REQUIRED_MESSAGE);
}

// Read-only requests may have no previous device admission. In either case
// the stored device pair is never permission to contact the provider.
export async function authorizedReadHeaders(source: AdmissionSource, mayDispatch: () => boolean) {
  const headers = await tikuAdapterAdmittedDeviceHeaders(source, { readOnly: true, mayDispatch });
  if (!mayDispatch() || !await hasTikuAgreement(source.baseurl, source.key, mayDispatch)) {
    throw new AgreementRequiredError();
  }
  return headers;
}

/**
 * 服务端判 409 `DEVICE_ID_CONFLICT` 时调用：换一个新 device_id 并写回 storage。
 *
 * 仅普通扩展可换 device_id，**不动 clientInstance**：
 * instance 表示「这次运行」，换 ID 后这次运行仍然是同一次运行；服务端也只在
 * 「device_id 首次登记」时比对 instance（141 §4.3 末段），之后不再校验。
 * 顺手把 instance 也换掉会让「本次运行」这一语义自相矛盾，且没有任何收益。
 *
 * ⚠️ 调用方**只能重试一次**（141 §4.2）：第二次仍冲突说明不是镜像复制问题
 * （多半是服务端数据异常），继续换 ID 只会把设备槽位一个个耗尽。
 */
export function regenerateDeviceId(rejectedId?: string): string | undefined {
  // Only an ordinary profile owns the ID it can replace. A page cannot persist a
  // replacement in its native owner's config, so leave that explicit conflict intact.
  if (usesBrowserAgreementGate() || hostBrowserId() || (globalThis as { __CX_WIN_HOST__?: unknown }).__CX_WIN_HOST__) return;
  const current = ensureDeviceId();
  // The stale response may have arrived after another request already replaced this ID.
  if (rejectedId && current !== rejectedId) return current;
  const next = createRandomId();
  persistDeviceId(next);
  // If the shared mirror still reports the rejected ID (for example read-only
  // storage), do not replay the operation under the same or a transient ID.
  if (readPersistedDeviceId() !== next) return;
  cachedDeviceId = next;
  return next;
}

/** A protected caller may report a conflict; only the worker's own admission response may rotate the ID. */
export async function recoverDeviceIdAfterConflict(rejectedId?: string, source?: AdmissionSource, mayDispatch?: () => boolean): Promise<string | undefined> {
  if (!usesBrowserAgreementGate()) return regenerateDeviceId(rejectedId);
  if (!usesOrdinaryDeviceAdmission() || !source || !rejectedId) return;
  const receipt = await requestBrowserAdmission(source, { rejectedId, mayDispatch });
  return receipt && receipt.deviceId !== rejectedId ? receipt.deviceId : undefined;
}

/**
 * 判断一个响应体是不是 409 `DEVICE_ID_CONFLICT`。
 *
 * 状态码与错误码**都必须**匹配：只认状态码会把 409 的其它业务冲突（例如
 * 「同一题目正在被另一会话处理」）也当成设备冲突，于是换 device_id 白跑一次；
 * 只认 code 则可能被 200 响应体里的同名字段误触发。
 */
export function isDeviceIdConflict(status: number, body: unknown): boolean {
  if (status !== 409) {
    return false;
  }
  if (!body || typeof body !== 'object') {
    return false;
  }
  const record = body as { code?: unknown; error?: unknown };
  const direct = normalizeId(record.code);
  if (direct && direct.toUpperCase() === DEVICE_ID_CONFLICT_CODE) {
    return true;
  }
  const nested = record.error;
  if (nested && typeof nested === 'object') {
    return normalizeId((nested as { code?: unknown }).code).toUpperCase() === DEVICE_ID_CONFLICT_CODE;
  }
  return false;
}

/**
 * 只给**测试**用的重置入口：忘掉缓存的 deviceId，让下一次取值重新走 storage。
 *
 * 生产代码不调用它 —— `clientInstance` 刻意不可重置，它的「一次运行一个值」正是
 * 冲突检测的判据；能重置就等于给了「在运行中伪造同一个 instance」的口子。
 */
export function __resetDeviceIdentityCacheForTests(): void {
  cachedDeviceId = undefined;
  lastReceipt = undefined;
}
