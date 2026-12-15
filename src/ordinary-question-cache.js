/* Only the Windows multi-browser worker registers this listener. The native
 * host chooses the file from its admitted identity. It only sees ciphertext. */
import { isNativeContent } from './ordinary-native-authority.js';

const KIND = 'chaoxing-plus:ordinary-question-cache';
const SLOT = 'cxplus.ordinary.native.v1';
const BASE = 'common.settings.tiku-adapter.baseurl';
const KEY = 'common.settings.tiku-adapter.key';
const INSTANCE = 'common.settings.device-instance';
const ENABLED = 'cx.new.study.enableLocalQuestionCache';
const NO_DISK = 'common.settings.windows-no-disk-write';
const IDENTITY = [BASE, KEY, INSTANCE, ENABLED, NO_DISK, 'common.settings.extension-enabled'];
const MAX_ROWS = 200, MAX_PLAIN = 560 * 1024, MAX_WIRE = 768 * 1024;
const EMPTY = '0'.repeat(64);
const uuid = /^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/;
const utf8 = new TextEncoder();
const format = utf8.encode('ordinary-question-cache/v1');
const unavailable = { ok: false };

function validItem(item) {
  if (!item || typeof item !== 'object' || typeof item.title !== 'string' || !item.title.trim()
    || typeof item.answer !== 'string' || !item.answer.trim()
    || (item.mode != null && item.mode !== 'normal' && item.mode !== 'deep')) return false;
  if (item.identity !== undefined) {
    const id = item.identity;
    if (!id || typeof id.title !== 'string' || typeof id.type !== 'string' ||
        !Array.isArray(id.options) || id.options.some(value => typeof value !== 'string')) return false;
    if (id.questionEvidence !== undefined) {
      for (const images of [id.questionEvidence?.stemImages, id.questionEvidence?.optionImages]) {
        if (!Array.isArray(images) || images.some(img => !img || typeof img.url !== 'string'
          || typeof img.alt !== 'string' || !Number.isInteger(img.index) || img.index < 0)) return false;
      }
    }
  }
  return true;
}

function sanitize(item) {
  const output = { title: item.title, answer: item.answer };
  if (typeof item.from === 'string') output.from = item.from;
  if (item.ai === true) output.ai = true;
  if (item.mode === 'deep') output.mode = 'deep';
  if (item.identity) {
    const { title, type, options, questionEvidence } = item.identity;
    output.identity = { title, type, options };
    if (questionEvidence) {
      const clean = entries => entries.map(({ url, alt, index }) => ({ url, alt, index }));
      output.identity.questionEvidence = {
        stemImages: clean(questionEvidence.stemImages), optionImages: clean(questionEvidence.optionImages)
      };
    }
  }
  return output;
}

function merge(prior, additions) {
  const rows = [], keys = new Set();
  let bytes = 128;
  // Match the existing title, option/evidence, answer and mode identity.
  for (const item of [...additions].reverse().concat(prior)) {
    const key = JSON.stringify([item.mode || 'normal', item.title, item.answer, item.identity]);
    if (keys.has(key)) continue;
    const length = utf8.encode(JSON.stringify(item)).length + 1;
    if (length + 128 > MAX_PLAIN) continue;
    if (bytes + length > MAX_PLAIN || rows.length >= MAX_ROWS) break;
    keys.add(key);
    bytes += length;
    rows.push(item);
  }
  return rows;
}

async function seal(key, snapshot) {
  const iv = crypto.getRandomValues(new Uint8Array(12));
  const data = utf8.encode(JSON.stringify(snapshot));
  if (data.length > MAX_PLAIN) throw Error('oversized');
  const body = new Uint8Array(await crypto.subtle.encrypt({ name: 'AES-GCM', iv, additionalData: format }, key, data));
  let binary = String.fromCharCode(...iv);
  for (let i = 0; i < body.length; i += 8192) binary += String.fromCharCode(...body.subarray(i, i + 8192));
  return btoa(binary).replaceAll('+', '-').replaceAll('/', '_').replace(/=+$/, '');
}

async function unseal(key, payload) {
  const blob = Uint8Array.from(atob(payload.replaceAll('-', '+').replaceAll('_', '/')), c => c.charCodeAt(0));
  const raw = await crypto.subtle.decrypt({
    name: 'AES-GCM', iv: blob.subarray(0, 12), additionalData: format
  }, key, blob.subarray(12));
  if (raw.byteLength > MAX_PLAIN) throw Error('oversized');
  const snapshot = JSON.parse(new TextDecoder('utf-8', { fatal: true }).decode(raw));
  if (!(snapshot?.generation === 'initial' || uuid.test(snapshot?.generation)) || !Array.isArray(snapshot.rows)
      || snapshot.rows.length > MAX_ROWS || !snapshot.rows.every(validItem)) throw Error('invalid');
  return snapshot;
}

function exchange(chrome, context, revision, data = '') {
  return new Promise((resolve, reject) => {
    const timeout = setTimeout(() => reject(Error('timeout')), 5000);
    try {
      chrome.runtime.sendNativeMessage(context.hostName,
        { questionCacheV1: context.instance + ':' + revision + ':' + data }, reply => {
          clearTimeout(timeout);
          const packet = reply?.questionCacheV1;
          if (chrome.runtime.lastError || typeof packet !== 'string' || Object.keys(reply).length !== 1
            || packet.length > MAX_WIRE + 65 || !/^[a-f0-9]{64}:[A-Za-z0-9_-]*$/.test(packet)) {
            reject(Error('unavailable'));
          } else resolve({ revision: packet.slice(0, 64), payload: packet.slice(65) });
        });
    } catch { clearTimeout(timeout); reject(Error('unavailable')); }
  });
}

export function registerOrdinaryQuestionCache(chrome) {
  let context, serial = 0, queue = Promise.resolve();
  chrome.storage.onChanged.addListener((changes, area) => {
    if ((area === 'session' && changes[SLOT]) || (area === 'local' && IDENTITY.some(key => changes[key]))) {
      context = undefined;
      ++serial;
    }
  });
  async function resolveContext(current) {
    if (context) return context;
    const [session, local] = await Promise.all([
      chrome.storage.session.get(SLOT), chrome.storage.local.get(IDENTITY)
    ]);
    const slot = session[SLOT];
    if (!uuid.test(slot?.instance) || slot.instance !== local[INSTANCE]
        || slot.hostName !== 'org.cxplus.ordinary_' + slot.instance.replaceAll('-', '')
        || local[NO_DISK] === true || local[ENABLED] === false || local['common.settings.extension-enabled'] === false
        || typeof local[BASE] !== 'string' || !local[BASE].startsWith('https://')
        || typeof local[KEY] !== 'string' || !/^tk_[!-~]{1,4092}$/.test(local[KEY])) return;
    // Match cx_adapter_agreement_base, including historical API suffixes.
    const address = new URL(local[BASE]);
    if (address.protocol !== 'https:' || address.username || address.password || address.search || address.hash) return;
    const base = address.origin + address.pathname.replace(/\/+$/, '').replace(/\/(?:api|adapter-service)$/, '');
    const material = utf8.encode(JSON.stringify(['question-cache-key/v1', base, local[KEY]]));
    const digest = await crypto.subtle.digest('SHA-256', material);
    material.fill(0);
    const key = await crypto.subtle.importKey('raw', digest, 'AES-GCM', false, ['encrypt', 'decrypt']);
    if (serial !== current) return;
    return context = { key, instance: slot.instance, hostName: slot.hostName, revision: EMPTY,
      snapshot: { generation: 'initial', rows: [] } };
  }

  async function apply(message, current) {
    if (current !== serial) return unavailable;
    const ctx = await resolveContext(current);
    if (!ctx || current !== serial) return unavailable;
    const result = () => current === serial
      ? { ok: true, revision: ctx.revision, generation: ctx.snapshot.generation, rows: ctx.snapshot.rows }
      : unavailable;
    const change = message.op !== 'read';
    const additions = message.op === 'append' ? message.items.map(sanitize) : [];
    // A stale page can add only its new rows, never re-publish a whole old
    // profile. A clear advances the generation even when the list was empty.
    for (let attempt = 0; attempt < 8; ++attempt) {
      if (serial !== current) return unavailable;
      const revision = ctx.revision;
      const canWrite = change && message.generation === ctx.snapshot.generation;
      const next = !canWrite ? null : message.op === 'clear'
        ? { generation: crypto.randomUUID(), rows: [] }
        : { generation: ctx.snapshot.generation, rows: merge(ctx.snapshot.rows, additions) };
      const payload = next ? await seal(ctx.key, next) : '';
      if (serial !== current) return unavailable;
      const response = await exchange(chrome, ctx, revision, payload);
      if (serial !== current) return unavailable;
      if (response.payload) ctx.snapshot = await unseal(ctx.key, response.payload);
      else if (response.revision === EMPTY) ctx.snapshot = { generation: 'initial', rows: [] };
      else if (next && response.revision !== revision) ctx.snapshot = next;
      else if (response.revision !== revision || next) return unavailable;
      ctx.revision = response.revision;
      if (!change || message.generation !== ctx.snapshot.generation ||
          (next && !response.payload && response.revision !== EMPTY)) return result();
    }
    return unavailable;
  }

  chrome.runtime.onMessage.addListener((message, sender, respond) => {
    if (message?.kind !== KIND || sender.id !== chrome.runtime.id || !isNativeContent(sender)) return false;
    const size = Object.keys(message).length;
    if (message.op === 'read' ? size !== 2 :
      !(message.generation === 'initial' || uuid.test(message.generation)) ||
      (message.op === 'clear' ? size !== 3 : message.op !== 'append' || size !== 4
        || !Array.isArray(message.items) || message.items.length === 0 || message.items.length > MAX_ROWS
        || !message.items.every(validItem))) return false;
    const current = serial;
    queue = queue.then(() => apply(message, current)).catch(() => {
      context = undefined;
      return unavailable;
    });
    queue.then(respond, () => respond(unavailable));
    return true;
  });
}
