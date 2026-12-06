import { randomBytes } from 'node:crypto';
import { parseActivationDeadline } from './self-destruct-control.mjs';

const settingsPrefix = 'common.settings.tiku-adapter.';
const heartbeatIntervalMs = 60000;
const requestTimeoutMs = 10000;

function dependencies(options) {
  return {
    fetchImpl: options.fetchImpl ?? fetch,
    now: options.now ?? Date.now,
    setTimeoutImpl: options.setTimeoutImpl ?? setTimeout,
    clearTimeoutImpl: options.clearTimeoutImpl ?? clearTimeout
  };
}

function httpUrl(address, base) {
  const value = new URL(address, base);
  if (!['http:', 'https:'].includes(value.protocol) || value.username || value.password || value.hash) {
    throw new Error('invalid lease URL');
  }
  return value;
}

async function requestJSON(address, init, env, controller = new AbortController(), decode = JSON.parse) {
  const timeout = env.setTimeoutImpl(() => controller.abort(), requestTimeoutMs);
  timeout?.unref?.();
  try {
    const response = await env.fetchImpl(address, { ...init, redirect: 'error', signal: controller.signal });
    if (!response.ok) {
      await response.body?.cancel().catch(() => {});
      throw new Error('lease request rejected');
    }
    return decode(await response.text());
  } finally {
    env.clearTimeoutImpl(timeout);
  }
}

export async function activateScriptSessionFromSettings(settings, options = {}) {
  const activationToken = String(settings?.[settingsPrefix + 'script-activation-token'] || '').trim();
  const sessionURL = String(settings?.[settingsPrefix + 'script-session-url'] || '').trim();
  if (!activationToken && !sessionURL) return null;
  const env = dependencies(options);
  try {
    if (!activationToken || !sessionURL) throw new Error('incomplete activation');
    const activation = httpUrl(sessionURL);
    const baseurl = settings[settingsPrefix + 'baseurl'];
    if (baseurl && httpUrl(baseurl).origin !== activation.origin) throw new Error('activation origin mismatch');
    const identity = randomBytes(32).toString('hex');
    const body = await requestJSON(activation.href, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json', 'Cache-Control': 'no-store' },
      body: JSON.stringify({ activationToken, identity })
    }, env);
    if (!body || typeof body.token !== 'string' || !body.token.trim()
      || typeof body.heartbeatUrl !== 'string' || !body.heartbeatUrl.trim()
      || !(parseActivationDeadline(body.expiresAt) > env.now())) throw new Error('invalid activation response');
    const heartbeat = httpUrl(body.heartbeatUrl, activation);
    if (heartbeat.origin !== activation.origin) throw new Error('heartbeat origin mismatch');
    const token = body.token.trim();
    settings[settingsPrefix + 'key'] = token;
    settings[settingsPrefix + 'script-session-token'] = token;
    settings[settingsPrefix + 'script-identity'] = identity;
    settings[settingsPrefix + 'script-session-expires-at'] = String(body.expiresAt);
    delete settings[settingsPrefix + 'script-activation-token'];
    delete settings[settingsPrefix + 'script-session-url'];
    return Object.freeze({ token, identity, expiresAt: body.expiresAt, heartbeatUrl: heartbeat.href });
  } catch {
    // Upstream error text can contain credentials. Only this fixed message is
    // allowed to reach the host logger or startup error output.
    throw new Error('脚本运行会话激活失败，未继续启动。');
  }
}

const heartbeatFields = new Set(['expiresAt', 'destroy', 'destroyReason', 'message']);

function validHeartbeatBody(body) {
  return body !== null && typeof body === 'object' && !Array.isArray(body)
    && Object.hasOwn(body, 'expiresAt') && Number.isFinite(parseActivationDeadline(body.expiresAt))
    && Object.keys(body).every((key) => heartbeatFields.has(key))
    && (!Object.hasOwn(body, 'destroy') || typeof body.destroy === 'boolean')
    && (!Object.hasOwn(body, 'destroyReason') || typeof body.destroyReason === 'string')
    && (!Object.hasOwn(body, 'message') || typeof body.message === 'string');
}

function decodeHeartbeat(raw) {
  const body = JSON.parse(raw);
  if (!validHeartbeatBody(body)) throw new Error('invalid heartbeat');
  // JSON.parse keeps the last duplicate member. This wire format is a flat
  // object: scan complete JSON string tokens for member names, decoding their
  // escapes, to reject ambiguity without reading punctuation inside strings.
  const names = new Set();
  for (const [, member, colon] of raw.matchAll(/("(?:[^"\\]|\\.)*")(\s*:)?/gu)) {
    if (!colon) continue;
    const name = JSON.parse(member);
    if (names.has(name) || !Object.hasOwn(body, name)) throw new Error('invalid heartbeat fields');
    names.add(name);
  }
  return body;
}

export function scriptDestroyRequested(body) {
  return validHeartbeatBody(body) && Object.hasOwn(body, 'destroy') && body.destroy === true
    && typeof body.expiresAt === 'string'
    && /^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}(?:\.\d+)?(?:Z|[+-]\d{2}:\d{2})$/u.test(body.expiresAt);
}
export const REMOTE_DESTRUCT_REASON = 'remote-destruct';
// 销毁指令只在加密通道上执行。明文 HTTP 心跳可被中间人原样注入 destroy:true，
// 但「停止客户端」在本产品里本身会走完整清理链（finalPass），所以明文指令既
// 不能执行、也不能当作失效处理 —— 只能整条忽略并继续正常心跳，同时上报一个
// 可见的拒绝原因。远程自毁因此要求 HTTPS 通道。
export const DESTROY_REJECTED_INSECURE = 'destroy-rejected-insecure-transport';

export function startScriptSessionLease(activation, options = {}) {
  const env = dependencies(options);
  const deadline = parseActivationDeadline(activation.expiresAt);
  const onInvalid = options.onInvalid ?? (() => {});
  const onDestroy = options.onDestroy ?? null;
  // 明文通道收到销毁指令时的可见上报（不改变任何本地状态）。
  const onDestroyRejected = options.onDestroyRejected ?? (() => {});
  // 只读一次：heartbeatUrl 在激活时已由 httpUrl() 限定为 http/https。
  const secureTransport = new URL(activation.heartbeatUrl).protocol === 'https:';
  let closed = false;
  let destroying = false;
  let reportedInsecureDestroy = false;
  let heartbeatTimer;
  let deadlineTimer;
  let inFlight;
  const close = () => {
    if (closed) return;
    closed = true;
    env.clearTimeoutImpl(heartbeatTimer);
    env.clearTimeoutImpl(deadlineTimer);
    inFlight?.abort();
  };
  const invalidate = (reason) => {
    if (closed) return;
    close();
    try { Promise.resolve(onInvalid(reason)).catch(() => {}); } catch { /* cleanup stays closed */ }
  };
  const destroy = () => {
    if (destroying) return;
    destroying = true;
    // 先停心跳与到寿定时器：销毁回调里的 stop() 会再次 close，这里幂等。
    close();
    try { Promise.resolve(onDestroy ? onDestroy(REMOTE_DESTRUCT_REASON) : onInvalid('remote-destruct')).catch(() => {}); } catch { /* cleanup stays closed */ }
  };
  const heartbeat = async () => {
    if (closed) return;
    if (env.now() >= deadline) { invalidate('expired'); return; }
    const request = new AbortController();
    inFlight = request;
    try {
      const body = await requestJSON(activation.heartbeatUrl, {
        method: 'POST',
        headers: {
          Authorization: 'Bearer ' + activation.token,
          'X-Script-Identity': activation.identity,
          'Cache-Control': 'no-store'
        }
      }, env, request, decodeHeartbeat);
      if (closed) return;
      if (request.signal.aborted) throw new Error('heartbeat aborted');
      const observedAt = env.now();
      if (observedAt >= deadline) { invalidate('expired'); return; }
      if (!(parseActivationDeadline(body.expiresAt) > observedAt)) throw new Error('invalid heartbeat deadline');
      if (body.destroy === true) {
        if (!scriptDestroyRequested(body)) throw new Error('invalid heartbeat control');
        if (!secureTransport) {
          // 明文通道：整条忽略销毁指令，不停止、不清理，继续正常心跳。
          // 只上报一次，避免每轮心跳刷屏。
          if (!reportedInsecureDestroy) {
            reportedInsecureDestroy = true;
            try { Promise.resolve(onDestroyRejected(DESTROY_REJECTED_INSECURE)).catch(() => {}); } catch { /* reporting cannot break the lease */ }
          }
        } else {
          destroy();
          return;
        }
      }
      // The activation deadline is immutable. A heartbeat can keep the lease
      // online, but cannot grant additional runtime.
      if (!closed) {
        heartbeatTimer = env.setTimeoutImpl(() => { void heartbeat(); }, heartbeatIntervalMs);
        heartbeatTimer?.unref?.();
      }
    } catch {
      if (!closed) invalidate('heartbeat-failed');
    } finally { inFlight = null; }
  };
  if (!Number.isFinite(deadline) || deadline <= env.now()) invalidate('expired');
  else {
    deadlineTimer = env.setTimeoutImpl(() => invalidate('expired'), deadline - env.now());
    deadlineTimer?.unref?.();
    heartbeatTimer = env.setTimeoutImpl(() => { void heartbeat(); }, heartbeatIntervalMs);
    heartbeatTimer?.unref?.();
  }
  return { close };
}
