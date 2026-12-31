// Worker-only operations. No web-accessible or page-message bridge.
import { isDeepThinkingTarget as isChaoxing } from './extension-deep-thinking.js';
import { isNativeContent, readNativeSession } from './ordinary-native-authority.js';
import { EXTENSION_IMAGE_HASHES, AGREEMENT_VIEW_KEY, LEARNING_ENABLED_KEY, SETTINGS_LOCK_KEYS, settingsLocked } from './extension-agreement-core.js';

const maxBytes = 8 << 20;
const capturePermission = { permissions: ['activeTab'] };

async function readImage(url, signal) {
  const target = new URL(url);
  if (!isChaoxing(url) || target.username || target.password || target.port || url.length > 8192) return;
  const response = await fetch(target, { credentials: 'include', redirect: 'error', signal, referrerPolicy: 'no-referrer' });
  const type = response.headers.get('content-type')?.split(';')[0].toLowerCase();
  if (!response.ok || !/^image\/(png|jpeg|gif|webp|bmp|avif|svg\+xml)$/.test(type)
    || !response.body || Number(response.headers.get('content-length')) > maxBytes) return;
  const reader = response.body.getReader(), chunks = [];
  let n = 0;
  for (;;) {
    const { value, done } = await reader.read();
    if (done) break;
    if ((n += value.byteLength) > maxBytes) {
      await reader.cancel();
      return;
    }
    chunks.push(value);
  }
  return n ? asDataURL(new Blob(chunks, { type })) : undefined;
}

function asDataURL(blob) {
  if (!blob || blob.size > maxBytes) return;
  return new Promise(resolve => {
    const reader = new FileReader();
    reader.onloadend = () => resolve(reader.result);
    reader.readAsDataURL(blob);
  });
}

// Only draw the approved fragments onto a clean canvas. The full tab pixels
// never leave the worker, including the gaps between title and option rows.
export function cropQuestion(bitmap, { width, height, rects }) {
  if (![width, height].every(n => Number.isFinite(n) && n > 0)
    || !Array.isArray(rects) || !rects.length || rects.length > 128) return;
  const sx = bitmap.width / width, sy = bitmap.height / height;
  if (Math.abs(sx / sy - 1) > 0.005) return;
  const boxes = [];
  for (const { left, top, right, bottom } of rects) {
    if (![left, top, right, bottom].every(Number.isFinite)
      || left < 0 || top < 0 || right > width || bottom > height) return;
    const x = Math.ceil(sx * left), y = Math.ceil(sy * top);
    const w = Math.floor(sx * right) - x, h = Math.floor(sy * bottom) - y;
    if (w <= 0 || h <= 0) return;
    boxes.push({ x, y, w, h });
  }
  const x0 = Math.min(...boxes.map(b => b.x)), y0 = Math.min(...boxes.map(b => b.y));
  const w = Math.max(...boxes.map(b => b.x + b.w)) - x0;
  const h = Math.max(...boxes.map(b => b.y + b.h)) - y0;
  if (w * h > 16_000_000 || Math.max(w, h) > 16384) return;
  const canvas = new OffscreenCanvas(w, h);
  const ctx = canvas.getContext('2d');
  ctx.fillStyle = '#fff';
  ctx.fillRect(0, 0, w, h);
  for (const b of boxes) ctx.drawImage(bitmap, b.x, b.y, b.w, b.h, b.x - x0, b.y - y0, b.w, b.h);
  return canvas;
}

export function registerQuestionImages(api, native = false) {
  let queue = Promise.resolve(), lastCapture = -Infinity;
  const pending = new Map();
  async function permitted() {
    const prefs = await api.storage.local.get([LEARNING_ENABLED_KEY, AGREEMENT_VIEW_KEY, ...SETTINGS_LOCK_KEYS]);
    const view = prefs[AGREEMENT_VIEW_KEY];
    if (prefs[LEARNING_ENABLED_KEY] === false || settingsLocked(prefs)) return false;
    if (native) return (await readNativeSession(api))?.imageAgreement === true;
    return view?.phase === 'accepted' && !view.publicReadOnly && !view.consentPending
        && view.acceptedVersion === 'v1.0' && view.document?.version === 'v1.0' && EXTENSION_IMAGE_HASHES.has(view.document.hash);
  }
  async function capture(tab, area, signal) {
    if (!tab.active || signal.aborted || !await api.permissions.contains(capturePermission)) return;
    const wait = lastCapture + 520 - Date.now();
    if (wait > 0) await new Promise(resolve => setTimeout(resolve, wait));
    let changed = false;
    const markChanged = () => { changed = true; };
    const sameTab = async () => {
      const live = await api.tabs.get(tab.id);
      return live.active && live.windowId === tab.windowId && live.url === tab.url && !live.pendingUrl
        && !changed && !signal.aborted;
    };
    const onUpdate = (id, change) => { if (id === tab.id && (change.url || change.status === 'loading')) markChanged(); };
    api.tabs.onActivated.addListener(markChanged);
    api.tabs.onUpdated.addListener(onUpdate);
    try {
      if (!await permitted() || !await sameTab()) return;
      lastCapture = Date.now();
      const frame = await api.tabs.captureVisibleTab(tab.windowId, { format: 'png' });
      if (!await sameTab()) return;
      const image = await createImageBitmap(await (await fetch(frame)).blob());
      let clipped;
      try { clipped = cropQuestion(image, area); }
      finally { image.close(); }
      if (clipped && await sameTab() && await api.permissions.contains(capturePermission)) {
        return asDataURL(await clipped.convertToBlob({ type: 'image/png' }));
      }
    } finally {
      api.tabs.onActivated.removeListener(markChanged);
      api.tabs.onUpdated.removeListener(onUpdate);
    }
  }
  api.storage.onChanged?.addListener((changes, area) => {
    if (area === 'local' && (changes[LEARNING_ENABLED_KEY]?.newValue === false ||
      SETTINGS_LOCK_KEYS.some(key => changes[key]?.newValue !== undefined) ||
      changes[AGREEMENT_VIEW_KEY] && changes[AGREEMENT_VIEW_KEY].newValue?.phase !== 'accepted')) {
      for (const task of pending.values()) task.abort();
    }
  });
  api.runtime.onMessage.addListener((msg, sender, respond) => {
    if (msg?.kind !== 'chaoxing-plus:question-image' || sender.id !== api.runtime.id ||
      !isNativeContent(sender) || !isChaoxing(sender.tab.url) || !/^[0-9a-f]{32}$/.test(msg.id)) return false;
    const key = sender.documentId + ':' + msg.id;
    if (msg.op === 'abort') { pending.get(key)?.abort(); return false; }
    if (pending.has(key) || pending.size >= 4 || !['read', 'crop'].includes(msg.op)) return false;
    const task = new AbortController();
    pending.set(key, task);
    const timeout = setTimeout(() => task.abort(), 8000);
    void (async () => {
      if (!await permitted() || task.signal.aborted) return;
      let data;
      if (msg.op === 'read') data = await readImage(msg.url, task.signal);
      else {
        const crop = queue.then(() => capture(sender.tab, msg.area, task.signal));
        queue = crop.then(() => {}, () => {});
        data = await crop;
      }
      if (data && !task.signal.aborted && await permitted()) return data;
    })().catch(() => undefined).then(data => respond(data ?? null)).finally(() => {
      clearTimeout(timeout);
      task.abort();
      pending.delete(key);
    });
    return true;
  });
}
