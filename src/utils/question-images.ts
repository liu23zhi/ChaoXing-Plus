import { sha256 as portableSha256 } from '@noble/hashes/sha2';
import type { QuestionEvidence, QuestionImageEvidence } from '../core/index.js';
import { renderQuestion, visibleQuestionArea, skipQuestionNode, excluded } from './question-render.js';
import { browserExtensionRuntime } from '../runtime/agreement-gate.js';

const maxImage = 8 << 20;
const maxQuestion = 16 << 20;
const maxPixels = 16_000_000;
const graphic = 'img,canvas,svg,math,.katex,mjx-container,.MathJax,.MathJax_Display';
const label = '.num_option,.num_option_dx,.option-label,.optionLabel,.answer_num,.before';
interface Source {
  element: Element;
  source: string;
  url: string;
  alt: string;
  index: number;
  optionIndex?: number;
}
interface Parts {
  fragments: Element[];
  sources: Source[];
}

function sourceFor(element: Element): Omit<Source, 'index' | 'optionIndex'> | undefined {
  let source = '', url = '';
  const isGraphic = element.matches(graphic);
  const img = element.localName === 'img' ? element as HTMLImageElement : null;
  const background = !isGraphic && element.ownerDocument.defaultView?.getComputedStyle(element).backgroundImage;
  const bg = background && /^url\(["']?(.+?)["']?\)$/.exec(background)?.[1];
  if (!isGraphic && !bg) return;
  const candidates = img ? [img.getAttribute('data-original'), img.getAttribute('data-src'), img.getAttribute('data-url'),
    img.currentSrc, img.getAttribute('src')] : [bg];
  for (const value of candidates) {
    if (!value || !value.trim()) continue;
    if (/^data:image\//i.test(value)) {
      if (!source && value.length <= 12 << 20) source = value;
      continue;
    }
    try {
      const target = new URL(value.trim(), element.ownerDocument.baseURI);
      if (target.username || target.password) continue;
      if (/^https?:$/.test(target.protocol)) {
        if (target.href.length <= 8192) url ||= target.href;
      } else if (target.protocol !== 'blob:') continue;
      source ||= target.href;
    } catch { /* Another lazy source or the original element may still work. */ }
  }
  const alt = element.getAttribute('alt') || element.getAttribute('aria-label') ||
    element.querySelector('annotation[encoding="application/x-tex"]')?.textContent ||
    (element.matches('math,.katex,mjx-container,.MathJax,.MathJax_Display') ? element.textContent : '');
  return { element, source, url, alt: alt?.trim().slice(0, 2048) ?? '' };
}

function inspect(root: HTMLElement, titles: HTMLElement[], options: HTMLElement[]): Parts {
  const fragments: Element[] = [], sources: Source[] = [];
  const seen = new Set<Element>();
  let stem = 0, option = 0;
  function visit(el: Element, optionIndex?: number, depth = 0) {
    if (depth > 64 || seen.has(el) || sources.length >= 100 || seen.size >= 5000 || skipQuestionNode(el)) return;
    seen.add(el);
    const item = sourceFor(el);
    if (item) {
      sources.push({ ...item, index: optionIndex === undefined ? stem++ : option++, optionIndex });
      if (el.matches(graphic)) return;
    }
    for (const child of el.children) visit(child, optionIndex, depth + 1);
  }
  function add(node: Element, optionIndex?: number) {
    if (!node || !root.contains(node) || node.closest(excluded) || skipQuestionNode(node) || seen.has(node)) return;
    fragments.push(node);
    visit(node, optionIndex);
  }
  // Some layouts put a formula directly next to the selected .answer_p or .clearfix.
  function read(node: HTMLElement, optionIndex?: number) {
    if (!node || !root.contains(node) || node.closest(excluded)) return;
    const row = node.closest(optionIndex === undefined ? '.Zy_TItle,.mark_name' : '.answerBg,li');
    if (row && root.contains(row) && row !== node && node.parentElement === row) {
      for (const child of row.children) {
        if (child === node || child.matches(graphic) || (optionIndex !== undefined && child.matches(label))) {
          add(child, optionIndex);
        }
      }
    } else add(node, optionIndex);
  }
  for (const title of titles) read(title);
  options.forEach(read);
  return { fragments, sources };
}

// Lightweight synchronous invalidation for dynamic sources. Actual payload
// identity is always the SHA-256 of the collected bytes, not this revision.
export function questionImageRevision(root: HTMLElement, titles: HTMLElement[], options: HTMLElement[]): string {
  let hash = 2166136261;
  function mix(value: string) {
    for (let i = 0; i < value.length; i++) hash = Math.imul(hash ^ value.charCodeAt(i), 16777619);
    hash = Math.imul(hash ^ 255, 16777619);
  }
  for (const { element, source, alt, optionIndex } of inspect(root, titles, options).sources) {
    mix(String(optionIndex)); mix(source); mix(alt);
    if (element.localName === 'canvas') {
      try {
        const sample = document.createElement('canvas');
        sample.width = 64; sample.height = 32;
        sample.getContext('2d')!.drawImage(element as HTMLCanvasElement, 0, 0, 64, 32);
        mix(sample.toDataURL());
      } catch { mix('unreadable'); }
    } else if (!source) mix(element.outerHTML);
  }
  return hash.toString(16);
}

function hex(data: ArrayBuffer | Uint8Array): string {
  return Array.from(new Uint8Array(data), n => n.toString(16).padStart(2, '0')).join('');
}

async function workerCall(payload: object, signal: AbortSignal): Promise<string | undefined> {
  const runtime = browserExtensionRuntime();
  if (!runtime?.sendMessage || signal.aborted) return;
  const msg = { kind: 'chaoxing-plus:question-image', id: hex(crypto.getRandomValues(new Uint8Array(16)).buffer) };
  const cancel = () => { void runtime.sendMessage?.({ ...msg, op: 'abort' })?.catch(() => {}); };
  signal.addEventListener('abort', cancel, { once: true });
  try {
    const result: unknown = await runtime.sendMessage({ ...msg, ...payload });
    if (!signal.aborted && typeof result === 'string' && result.startsWith('data:image/')) return result;
  } finally { signal.removeEventListener('abort', cancel); }
  return;
}

async function readBlob(url: string, signal: AbortSignal): Promise<Blob | undefined> {
  // Decode inline bytes locally even when the page restricts connect-src.
  const inline = /^data:(image\/[\w.+-]+);base64,/i.exec(url);
  if (inline) {
    if (url.length > 12 << 20 || signal.aborted) return;
    const raw = atob(url.slice(inline[0].length));
    if (raw.length > maxImage) return;
    const bytes = new Uint8Array(raw.length);
    for (let i = 0; i < bytes.length; i++) bytes[i] = raw.charCodeAt(i);
    return new Blob([bytes], { type: inline[1] });
  }
  const result = await fetch(url, { signal, credentials: 'include', redirect: 'error' });
  if (!result.ok || !result.body || Number(result.headers.get('content-length')) > maxImage) return;
  const chunks: Uint8Array<ArrayBuffer>[] = [];
  let length = 0;
  const reader = result.body.getReader();
  for (;;) {
    const { value, done } = await reader.read();
    if (done) break;
    if ((length += value.byteLength) > maxImage) {
      await reader.cancel();
      return;
    }
    chunks.push(value);
  }
  return length ? new Blob(chunks, { type: result.headers.get('content-type')?.split(';')[0] }) : undefined;
}

function dimensions(w: number, h: number): boolean {
  return w > 0 && h > 0 && w * h <= maxPixels && Math.max(w, h) <= 16384;
}

function raster(image: HTMLImageElement | HTMLCanvasElement): HTMLCanvasElement | undefined {
  const w = 'naturalWidth' in image ? image.naturalWidth : image.width;
  const h = 'naturalHeight' in image ? image.naturalHeight : image.height;
  if (!dimensions(w, h)) return;
  const canvas = document.createElement('canvas');
  canvas.width = w; canvas.height = h;
  canvas.getContext('2d')!.drawImage(image, 0, 0, w, h);
  return canvas;
}

async function encodeCanvas(canvas: HTMLCanvasElement, limit: number): Promise<Blob | undefined> {
  if (!dimensions(canvas.width, canvas.height)) return;
  for (let n = 0; n < 5; n++) {
    const png = await new Promise<Blob | null>(resolve => canvas.toBlob(resolve, 'image/png'));
    if (png && png.size <= limit) return png;
    if (Math.min(canvas.width, canvas.height) < 16) return;
    const scaled = document.createElement('canvas');
    scaled.width = Math.round(canvas.width * .7);
    scaled.height = Math.round(canvas.height * .7);
    scaled.getContext('2d')!.drawImage(canvas, 0, 0, scaled.width, scaled.height);
    canvas = scaled;
  }
  return;
}

async function normalize(blob: Blob | undefined, limit: number) {
  if (!blob || !blob.size || blob.size > maxImage || !/^image\/(png|jpeg|gif|webp|bmp|avif|svg\+xml)$/i.test(blob.type)) return;
  const image = new Image();
  const url = URL.createObjectURL(blob);
  try {
    image.src = url;
    await image.decode();
    if (!dimensions(image.naturalWidth, image.naturalHeight)) return;
    if (blob.size <= limit && /^(image\/png|image\/jpeg|image\/webp)$/.test(blob.type)) return blob;
    const rendered = raster(image);
    if (rendered) return encodeCanvas(rendered, limit);
  } finally { URL.revokeObjectURL(url); }
  return;
}

async function imageBytes(item: Source, signal: AbortSignal, limit: number): Promise<Blob | undefined> {
  const { element, source } = item;
  if (element.localName === 'canvas') {
    const canvas = raster(element as HTMLCanvasElement);
    return canvas && encodeCanvas(canvas, limit);
  }
  if (!source && element.matches(graphic) && element.localName !== 'img') {
    const formula = await renderQuestion([element], new Map(), signal, true);
    return formula && encodeCanvas(formula, limit);
  }
  const img = element.localName === 'img' ? element as HTMLImageElement : null;
  // Read a decoded image even if CSP blocks fetch. Never substitute a lazy placeholder.
  if (img?.complete && img.naturalWidth && img.currentSrc === source && !source.startsWith('data:')) {
    try {
      const canvas = raster(img);
      if (canvas) return await encodeCanvas(canvas, limit);
    } catch { /* A tainted canvas is expected for cross-origin images. */ }
  }
  if (!source || signal.aborted) return;
  const remote = /^https?:/.test(source);
  const url = new URL(source);
  const trusted = !remote || url.origin === element.ownerDocument.location?.origin ||
    (/(^|\.)chaoxing\.com$/i.test(url.hostname) && !url.port);
  if (!trusted) return;
  try {
    const blob = await normalize(await readBlob(source, signal), limit);
    if (blob) return blob;
  } catch { /* The worker can read authorized cross-origin Chaoxing images. */ }
  if (remote && !signal.aborted) {
    const data = await workerCall({ op: 'read', url: source }, signal);
    if (data) return normalize(await readBlob(data, signal), limit);
  }
  return;
}

async function encode(blob: Blob): Promise<Pick<QuestionImageEvidence, 'mimeType' | 'base64' | 'sha256'>> {
  // Chromium 75 lacks Blob.arrayBuffer, and HTTP frames may lack SubtleCrypto.
  const bytes = new Uint8Array(typeof blob.arrayBuffer === 'function' ? await blob.arrayBuffer()
    : await new Response(blob).arrayBuffer());
  const sha256 = globalThis.crypto?.subtle ? hex(await crypto.subtle.digest('SHA-256', bytes)) : hex(portableSha256(bytes));
  let raw = '';
  for (let i = 0; i < bytes.length; i += 8192) raw += String.fromCharCode(...bytes.subarray(i, i + 8192));
  return { mimeType: blob.type, base64: btoa(raw), sha256 };
}

async function bounded<T>(parent: AbortSignal | undefined, fn: (signal: AbortSignal) => Promise<T>): Promise<T | undefined> {
  if (parent?.aborted) return;
  const controller = new AbortController();
  const cancel = () => controller.abort();
  const timeout = setTimeout(cancel, 8000);
  parent?.addEventListener('abort', cancel, { once: true });
  try {
    return await Promise.race([fn(controller.signal), new Promise<undefined>(resolve => {
      controller.signal.addEventListener('abort', () => resolve(undefined), { once: true });
    })]);
  } catch { return; }
  finally {
    clearTimeout(timeout);
    parent?.removeEventListener('abort', cancel);
    cancel();
  }
}

// Four fetches at a time across concurrent questions in this content script.
let active = 0;
const waiting: Array<() => void> = [];
async function collectOne(source: Source, limit: number, signal?: AbortSignal) {
  if (active >= 4) await new Promise<void>(resolve => waiting.push(resolve));
  else active++;
  try {
    return await bounded(signal, async stop => {
      const blob = await imageBytes(source, stop, limit);
      return !stop.aborted && blob ? encode(blob) : undefined;
    });
  } finally {
    if (waiting.length) waiting.shift()!();
    else active--;
  }
}

export async function collectQuestionImages(root: HTMLElement, titles: HTMLElement[], options: HTMLElement[], signal?: AbortSignal): Promise<QuestionEvidence> {
  const evidence: QuestionEvidence = { version: 2, stemImages: [], optionImages: [] };
  if (signal?.aborted) return evidence;
  const sources = inspect(root, titles, options).sources;
  let remaining = maxQuestion;
  const cache = new Map<string, ReturnType<typeof collectOne>>();
  for (let start = 0; start < sources.length && !signal?.aborted; start += 4) {
    const items = sources.slice(start, start + 4);
    const results = await Promise.all(items.map(item => {
      if (remaining <= 0) return;
      const prior = item.source && cache.get(item.source);
      if (prior) return prior;
      const result = collectOne(item, Math.min(maxImage, remaining), signal);
      if (item.source) cache.set(item.source, result);
      return result;
    }));
    if (signal?.aborted) return { version: 2, stemImages: [], optionImages: [] };
    for (const [n, item] of items.entries()) {
      const { index, url, alt, optionIndex } = item;
      const image: QuestionImageEvidence = { index, url, alt, optionIndex };
      const data = results[n]?.base64;
      const size = data ? data.length * .75 - (data.endsWith('==') ? 2 : data.endsWith('=') ? 1 : 0) : 0;
      if (size > remaining && item.source) cache.delete(item.source);
      if (size <= remaining) { Object.assign(image, results[n]); remaining -= size; }
      (optionIndex === undefined ? evidence.stemImages : evidence.optionImages).push(image);
    }
  }
  return evidence;
}

export async function captureQuestionScreenshot(root: HTMLElement, titles: HTMLElement[], options: HTMLElement[],
  signal?: AbortSignal, evidence?: QuestionEvidence): Promise<QuestionImageEvidence | undefined> {
  if (signal?.aborted || !root.isConnected) return;
  const collected = evidence || await collectQuestionImages(root, titles, options, signal);
  if (signal?.aborted) return;
  const { fragments, sources } = inspect(root, titles, options);
  if (!fragments.length) return;
  const images = new Map<Element, string>();
  let complete = !options.some(node => !node.textContent?.trim() && !node.querySelector(graphic) &&
    !sources.some(item => item.element === node || node.contains(item.element)));
  for (const item of sources) {
    const img = (item.optionIndex === undefined ? collected.stemImages : collected.optionImages)[item.index];
    if (img?.base64 && img.mimeType) images.set(item.element, 'data:' + img.mimeType + ';base64,' + img.base64);
    else complete = false;
  }
  return bounded(signal, async stop => {
    const local = await renderQuestion(fragments, images, stop).catch(() => undefined);
    const area = !local || !complete ? visibleQuestionArea(root, fragments) : undefined;
    let blob: Blob | undefined;
    if (area && !stop.aborted) {
      // Cancel, rather than just re-check the final coordinates, if the
      // document shifts while a crop is queued or the question is changed.
      const request = new AbortController();
      const cancel = () => request.abort();
      const observer = new MutationObserver(cancel);
      const documents: Document[] = [];
      stop.addEventListener('abort', cancel, { once: true });
      try {
        for (const el of fragments) observer.observe(el, { subtree: true, childList: true, attributes: true, characterData: true });
        for (let doc: Document | undefined = root.ownerDocument; doc; doc = doc.defaultView?.frameElement?.ownerDocument) {
          documents.push(doc);
          doc.addEventListener('scroll', cancel, true);
          doc.addEventListener('visibilitychange', cancel);
          doc.defaultView?.addEventListener('resize', cancel);
        }
        const crop = await workerCall({ op: 'crop', area }, request.signal);
        if (crop && !stop.aborted && root.isConnected && JSON.stringify(visibleQuestionArea(root, fragments)) === JSON.stringify(area)) {
          blob = await normalize(await readBlob(crop, stop), maxImage);
        }
      } catch { /* No optional permission, view changed, or native capture unavailable. */ }
      finally {
        stop.removeEventListener('abort', cancel);
        observer.disconnect();
        for (const doc of documents) {
          doc.removeEventListener('scroll', cancel, true);
          doc.removeEventListener('visibilitychange', cancel);
          doc.defaultView?.removeEventListener('resize', cancel);
        }
      }
    }
    if (!blob && local && !stop.aborted) blob = await encodeCanvas(local, maxImage);
    if (blob && !stop.aborted) return { index: 0, url: '', alt: '', ...await encode(blob) };
    return;
  });
}
