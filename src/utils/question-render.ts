// A question is a small allowlist of fragments. Never serialize a form or page.
export const excluded = [
  'input,textarea,select,button,iframe,object,embed,video,script,style,template,noscript',
  '[contenteditable]:not([contenteditable="false"]),[data-cx-image-reference],[hidden]',
  '.answerAnalysis,.analysis,.rightAnswerContent,.rightAnswer,.myAnswer,.mark_answer,.score,.mark_score',
  '.avatar,.userInfo,.username,.user-name,.student-info,.studentName,.studentId,.student-id,.headImg',
  '.swal2-container,[role="dialog"],[data-cx-panel],.edui-editor,.edui-default,.textDIV,.eidtDiv,.edui-editor-iframeholder',
  '.stuAnswer,.studentAnswer,.answerResult,.correctAnswer,.errorAnswer,.answer_score,.mark_answer_show'
].join(',');

export function skipQuestionNode(node: Element): boolean {
  if (node.matches(excluded) || node.matches('.questionLi,.singleQuesId,.TiMu')) return true;
  const style = node.ownerDocument.defaultView?.getComputedStyle(node);
  return !!style && (style.display === 'none' || style.visibility !== 'visible'
    || style.opacity === '0' || style.position === 'fixed' || style.position === 'sticky');
}

const svgNS = 'http://www.w3.org/2000/svg';
const mathNS = 'http://www.w3.org/1998/Math/MathML';
const styleKeys = [
  'display', 'box-sizing', 'position', 'left', 'top', 'right', 'bottom', 'float', 'clear',
  'font-size', 'font-family', 'font-style', 'font-weight', 'line-height', 'letter-spacing', 'word-spacing',
  'text-indent', 'text-align', 'text-decoration', 'white-space', 'overflow-wrap', 'vertical-align', 'direction',
  'flex-direction', 'flex-wrap', 'gap', 'align-items', 'justify-content', 'grid-template-columns', 'grid-template-rows',
  'margin', 'padding', 'width', 'height', 'min-width', 'max-width', 'min-height', 'max-height',
  'transform', 'transform-origin', 'border-top', 'border-right', 'border-left', 'border-bottom', 'border-radius',
  'border-collapse', 'color', 'background-color', 'fill', 'stroke', 'stroke-width'
];

function dimensions(el: Element) {
  const box = el.getBoundingClientRect();
  // A lazy image with no intrinsic size still needs a slot in the layout.
  return { width: box.width || el.scrollWidth, height: box.height || el.scrollHeight };
}

// Build a detached tree from scratch. Do not clone the complete page or copy
// event handlers, URLs, stylesheets, form values, shadow roots or custom elements.
function sanitized(el: Element, photos: Map<Element, string>, budget: { left: number }, depth = 0): Element | undefined {
  if (depth > 64 || --budget.left < 0) throw Error('question render limit');
  if (skipQuestionNode(el)) return;
  const tag = el.localName;
  const svg = el.namespaceURI === svgNS, math = el.namespaceURI === mathNS;
  const photo = photos.get(el);
  const replace = !!photo && el.matches('img,canvas,svg,math,.katex,mjx-container,.MathJax,.MathJax_Display');
  if (svg && !replace && !/^(svg|g|path|rect|line|circle|ellipse|polygon|polyline|text|tspan|use|defs|clipPath|title)$/.test(tag)) return;
  if (math && !replace && !/^m[a-z]+$|^semantics$/.test(tag)) return;
  const out = replace ? document.createElement('img')
    : svg || math ? document.createElementNS(el.namespaceURI, tag) as HTMLElement | SVGElement
    : document.createElement(/^(div|p|span|sub|sup|br|b|i|table|tbody|thead|tr|td|th|ol|li|ul|strong|em|h[1-6])$/.test(tag) ? tag : 'span');
  const computed = el.ownerDocument.defaultView!.getComputedStyle(el);
  for (const key of styleKeys) {
    const value = computed.getPropertyValue(key);
    if (value && !/url\s*\(|image-set\s*\(/i.test(value)) out.style.setProperty(key, value);
  }
  // Strip page/extension answer highlighting. Only the label text is relevant.
  if (el.closest('.selected,.checked,.check_answer,.check_answer_dx,[aria-checked="true"]')) {
    out.style.color = '#111';
    out.style.backgroundColor = 'transparent';
    out.style.borderColor = 'transparent';
  }
  if (depth === 0) {
    out.style.position = 'static';
    out.style.transform = 'none';
    out.style.margin = '0';
    out.style.cssFloat = 'none';
  }
  if (replace) {
    (out as HTMLImageElement).src = photo;
    const { width, height } = dimensions(el);
    if (width && height) { out.style.width = width + 'px'; out.style.height = height + 'px'; }
    else { out.style.width = 'auto'; out.style.height = 'auto'; }
    return out;
  }
  if (photo) {
    out.style.backgroundImage = 'url("' + photo + '")';
    out.style.backgroundRepeat = 'no-repeat';
    out.style.backgroundSize = 'contain';
  }
  if (svg || math) {
    for (const attr of el.attributes) {
      if (/^(viewBox|d|points|x|y|x1|x2|y1|y2|cx|cy|r|rx|ry|width|height|transform|fill-rule|mathvariant|stretchy|display|rowspan|columnspan)$/.test(attr.name)) {
        out.setAttribute(attr.name, attr.value);
      }
    }
    if (tag === 'use') {
      // MathJax glyphs may refer to a page-local symbol library. Copy only SVG paths.
      const href = el.getAttribute('href') ?? el.getAttribute('xlink:href');
      const glyph = href?.startsWith('#') && el.ownerDocument.getElementById(href.slice(1));
      if (glyph && glyph.localName === 'path') {
        const group = document.createElementNS(svgNS, 'g');
        const path = document.createElementNS(svgNS, 'path');
        path.setAttribute('d', glyph.getAttribute('d') ?? '');
        group.style.cssText = out.style.cssText;
        group.setAttribute('transform', el.getAttribute('transform') || '');
        group.appendChild(path);
        return group;
      }
      return;
    }
  }
  if (tag.startsWith('mjx-')) {
    const marker = el.ownerDocument.defaultView!.getComputedStyle(el, '::before').content;
    if (/^"[^"]+"$/.test(marker)) out.textContent = marker.slice(1, -1);
  }
  for (const child of el.childNodes) {
    if (child.nodeType === Node.TEXT_NODE) out.appendChild(document.createTextNode(child.textContent ?? ''));
    else if (child.nodeType === Node.ELEMENT_NODE) {
      const item = sanitized(child as Element, photos, budget, depth + 1);
      if (item) out.appendChild(item);
    }
  }
  return out;
}

// Rasterize just the allowed question fragments. Local SVG images have no
// script/network access. This works offscreen, inside an iframe and without MV3.
export async function renderQuestion(fragments: Element[], photos: Map<Element, string>, signal: AbortSignal, formula = false) {
  if (signal.aborted) return;
  if (!fragments.length || fragments.length > 256) return;
  const boxes = fragments.map(f => f.getBoundingClientRect());
  const x = Math.min(...boxes.map(r => r.left)), y = Math.min(...boxes.map(r => r.top));
  const width = Math.ceil(Math.max(...boxes.map(r => r.right)) - x) + 4;
  const height = Math.ceil(Math.max(...boxes.map(r => r.bottom)) - y) + 4;
  if (width <= 4 || height <= 4 || Math.max(width, height) > 16384 || width * height > 16_000_000) return;
  const scale = Math.min(2, 16384 / Math.max(width, height), Math.sqrt(16_000_000 / (width * height)));
  const canvas = document.createElement('canvas');
  canvas.width = Math.floor(width * scale); canvas.height = Math.floor(height * scale);
  const svg = document.createElementNS(svgNS, 'svg');
  svg.setAttribute('width', String(canvas.width)); svg.setAttribute('height', String(canvas.height));
  svg.setAttribute('viewBox', '0 0 ' + width + ' ' + height);
  const foreign = document.createElementNS(svgNS, 'foreignObject');
  foreign.setAttribute('width', '100%'); foreign.setAttribute('height', '100%');
  const paper = document.createElement('div');
  paper.style.cssText = 'position:relative;width:100%;height:100%;background:white;overflow:hidden';
  foreign.appendChild(paper);
  svg.appendChild(foreign);
  const budget = { left: 5000 };
  for (const [i, el] of fragments.entries()) {
    const box = boxes[i];
    const node = sanitized(el, photos, budget);
    if (!node) continue;
    const slot = document.createElement('div');
    slot.style.cssText = 'position:absolute;left:' + (box.left - x + 2) + 'px;top:' + (box.top - y + 2)
      + 'px;width:' + (box.width + 1) + 'px;height:' + box.height + 'px';
    slot.appendChild(node);
    paper.appendChild(slot);
  }
  if (!paper.childElementCount) return;
  const markup = new XMLSerializer().serializeToString(svg);
  if (markup.length > 26 << 20) return;
  const image = new Image();
  image.src = 'data:image/svg+xml;charset=utf-8,' + encodeURIComponent(markup);
  await image.decode();
  if (signal.aborted) return;
  const ctx = canvas.getContext('2d', { willReadFrequently: true })!;
  ctx.drawImage(image, 0, 0);
  // A blocked or empty foreignObject must never count as a usable screenshot.
  for (let row = 0; row < canvas.height; row += 64) {
    const pixels = ctx.getImageData(0, row, canvas.width, Math.min(64, canvas.height - row)).data;
    for (let i = 0; i < pixels.length; i += 4) {
      if (pixels[i + 3] && Math.min(pixels[i], pixels[i + 1], pixels[i + 2]) < (formula ? 246 : 235)) return canvas;
    }
  }
  return;
}

type Rect = Pick<DOMRect, 'left' | 'right' | 'top' | 'bottom'>;

function clearFrame(doc: Document, allowed: Element[], rects: Rect[]) {
  const win = doc.defaultView;
  if (!win || doc.visibilityState !== 'visible' || win.visualViewport && win.visualViewport.scale !== 1) return false;
  for (const r of rects) {
    if (r.left < 0 || r.top < 0 || r.right > win.innerWidth || r.bottom > win.innerHeight) return false;
  }
  // A transparent overlay can have pointer-events:none; hit-testing alone
  // would miss it. Exclude every intersecting element outside the allowlist.
  const all = doc.querySelectorAll('*');
  if (all.length > 12000) return false;
  for (const el of all) {
    if (allowed.some(part => part.contains(el) || el.contains(part))) continue;
    const b = el.getBoundingClientRect();
    if (b.width && b.height && rects.some(r => b.left < r.right && b.right > r.left && b.top < r.bottom && b.bottom > r.top)) return false;
  }
  return true;
}

// Convert same-origin frame coordinates to the top viewport. If a cross-origin
// ancestor, transform, edit field or obstruction prevents proof, use local only.
export function visibleQuestionArea(root: HTMLElement, fragments: Element[]) {
  try {
    if (!root.isConnected || !fragments.length || fragments.length > 128) return;
    for (const f of fragments) {
      if (!root.contains(f) || f.closest(excluded) || f.querySelector(excluded) ||
        f.querySelector('.check_answer,.check_answer_dx') || f.closest('.check_answer,.check_answer_dx') ||
        f.closest('.selected,.checked,.active,[aria-checked="true"]') || f.querySelector('.selected,.checked,[aria-checked="true"]')) return;
      for (const el of [f, ...f.querySelectorAll('*')]) {
        if (el.shadowRoot || skipQuestionNode(el)) return;
      }
    }
    let doc = root.ownerDocument;
    let allowed = fragments;
    let rects: Rect[] = fragments.map(el => {
      const { left, right, top, bottom } = el.getBoundingClientRect();
      return { left, right, top, bottom };
    });
    for (;;) {
      const win = doc.defaultView;
      if (!win || !clearFrame(doc, allowed, rects)) return;
      if (win === win.top) return { width: win.innerWidth, height: win.innerHeight, rects };
      const frame = win.frameElement as HTMLElement | null;
      if (!frame || !frame.isConnected) return;
      const r = frame.getBoundingClientRect();
      if (!r.width || !r.height || !frame.offsetWidth || !frame.offsetHeight) return;
      const frameStyle = frame.ownerDocument.defaultView!.getComputedStyle(frame);
      if (parseFloat(frameStyle.paddingLeft) || parseFloat(frameStyle.paddingTop)) return;
      for (let p: HTMLElement | null = frame; p; p = p.parentElement) {
        if (p.ownerDocument.defaultView!.getComputedStyle(p).transform !== 'none') return;
      }
      const sx = r.width / frame.offsetWidth, sy = r.height / frame.offsetHeight;
      const dx = r.left + frame.clientLeft * sx, dy = r.top + frame.clientTop * sy;
      rects = rects.map(b => ({
        left: dx + b.left * sx, top: dy + b.top * sy, right: dx + b.right * sx, bottom: dy + b.bottom * sy
      }));
      allowed = [frame];
      doc = frame.ownerDocument;
    }
  } catch { return; }
}
