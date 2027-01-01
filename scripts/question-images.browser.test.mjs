import test, { after, before } from 'node:test';
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { build } from 'vite';
import puppeteer from 'puppeteer';
import { AGREEMENT_VIEW_KEY, EXTENSION_IMAGE_HASH } from '../src/extension-agreement-core.js';
import { registerQuestionImages, cropQuestion } from '../src/extension-question-images.js';

let browser;
const code = {};
before(async () => {
  browser = await puppeteer.launch({ headless: true, executablePath: process.env.CX_BROWSER_EXECUTABLE,
    args: ['--disable-background-networking'] });
  for (const name of ['Images', 'Render']) {
    const bundle = await build({ configFile: false, logLevel: 'silent',
      define: { __CXPLUS_BROWSER_AGREEMENT_GATE__: 'true' },
      build: { write: false, target: 'chrome75', minify: false,
        lib: { entry: 'src/utils/question-' + name.toLowerCase() + '.ts', name, formats: ['iife'] } } });
    code[name] = (Array.isArray(bundle) ? bundle[0] : bundle).output.find(item => item.isEntry).code;
  }
});
after(async () => { await browser?.close(); });

async function fixture(t, html) {
  const page = await browser.newPage();
  t.after(() => page.close());
  await page.setRequestInterception(true);
  page.on('request', req => {
    if (req.isNavigationRequest()) return req.respond({ status: 200, contentType: 'text/html; charset=utf-8', body: html });
    if (/^(data:|blob:)/.test(req.url())) return req.continue();
    return req.abort();
  });
  await page.goto('https://mooc1-api.chaoxing.com/owned');
  for (const content of Object.values(code)) await page.addScriptTag({ content });
  return page;
}

test('capture a five-image formula exercise, then render a sixth independent image offline without chrome.runtime', async t => {
  const page = await fixture(t, '<section id="q"><h3>F(x) = <img>, F′(x) = ?</h3>' +
    [...'ABCD'].map(letter => '<li><span class="num_option">' + letter + '</span><div class="answer_p"><img></div></li>').join('') +
    '</section>');
  const { evidence, shot, colors } = await page.evaluate(async () => {
    const canvas = document.createElement('canvas');
    canvas.width = 48; canvas.height = 32;
    const ctx = canvas.getContext('2d');
    for (const [n, img] of document.querySelectorAll('img').entries()) {
      ctx.fillStyle = ['red', 'blue', 'lime', 'magenta', 'cyan'][n];
      ctx.fillRect(0, 0, 48, 32);
      ctx.fillStyle = 'black';
      ctx.fillText('x²+' + n, 4, 20);
      img.src = canvas.toDataURL();
      await img.decode();
    }
    const args = [q, [q.querySelector('h3')], [...q.querySelectorAll('.answer_p')]];
    const evidence = await Images.collectQuestionImages(...args);
    const shot = await Images.captureQuestionScreenshot(...args, undefined, evidence);
    let colors = [];
    if (shot) {
      const im = new Image();
      im.src = 'data:image/png;base64,' + shot.base64;
      await im.decode();
      canvas.width = im.width; canvas.height = im.height;
      ctx.drawImage(im, 0, 0);
      const pixels = new Uint32Array(ctx.getImageData(0, 0, im.width, im.height).data.buffer);
      colors = [0xff0000ff, 0xffff0000, 0xff00ff00, 0xffff00ff, 0xffffff00].map(color => pixels.includes(color));
    }
    return { evidence, shot, colors };
  });
  assert.equal(evidence.version, 2);
  assert.equal(evidence.stemImages.length, 1);
  assert.deepEqual(evidence.optionImages.map(i => i.optionIndex), [0, 1, 2, 3]);
  assert.equal(evidence.questionScreenshot, undefined);
  assert.ok(shot);
  for (const image of [...evidence.stemImages, ...evidence.optionImages, shot]) {
    assert.equal(image.url, '');
    assert.equal(image.mimeType, 'image/png');
    assert.equal(createHash('sha256').update(Buffer.from(image.base64, 'base64')).digest('hex'), image.sha256);
  }
  assert.deepEqual(colors, new Array(5).fill(true));
});

test('local rendering works in a scrolled-out same-origin frame with canvas, SVG, MathML, Blob and CSS backgrounds', async t => {
  const page = await fixture(t, '<iframe style="margin-top:2000px" width="500" height="300"></iframe>');
  const result = await page.evaluate(async () => {
    const doc = document.querySelector('iframe').contentDocument;
    doc.body.innerHTML = '<main><div id="title">Formula <canvas width="40" height="32"></canvas>' +
      '<svg width="50" height="40"><rect width="25" height="20" fill="blue"/></svg>' +
      '<math><msup><mi>x</mi><mn>2</mn></msup></math></div>' +
      '<li><span class="before">A.</span><img><div class="after">choice</div></li>' +
      '<li><span class="before">B.</span><div class="after" style="height:40px;width:40px"></div></li></main>';
    const args = [doc.querySelector('main'), [doc.getElementById('title')], [...doc.querySelectorAll('.after')]];
    const c = doc.querySelector('canvas'), ctx = c.getContext('2d');
    ctx.fillStyle = 'blue'; ctx.fillRect(0, 0, 40, 32);
    doc.querySelector('img').src = URL.createObjectURL(await new Promise(resolve => c.toBlob(resolve)));
    args[2][1].style.backgroundImage = 'url("' + c.toDataURL() + '")';
    const revision = Images.questionImageRevision(...args);
    ctx.fillStyle = 'green'; ctx.fillRect(0, 0, 20, 6);
    const changed = revision !== Images.questionImageRevision(...args);
    const evidence = await Images.collectQuestionImages(...args);
    const shot = await Images.captureQuestionScreenshot(...args, undefined, evidence);
    return { changed, stem: evidence.stemImages.map(i => [i.mimeType, i.alt]),
      options: evidence.optionImages.map(i => [i.mimeType, i.optionIndex]), screenshot: shot?.mimeType };
  });
  assert.deepEqual(result, { changed: true, stem: [['image/png', ''], ['image/png', ''], ['image/png', 'x2']],
    options: [['image/png', 0], ['image/png', 1]], screenshot: 'image/png' });
});

test('read lazy URLs with credentials, use worker fallback on cross-origin refusal and preserve failed URLs', async t => {
  const page = await fixture(t, '<div id="q"><div id="title">Formula<img data-original="/formula.png?part=1" src="/blank.png">' +
    '<img data-src="/formula.png?part=1"><img data-url="https://p.ananas.chaoxing.com/formula.png">' +
    '<img data-src="https://untrusted.invalid/not-downloaded.png"></div></div>');
  const result = await page.evaluate(async () => {
    const c = document.createElement('canvas'); c.width = 24; c.height = 24;
    const data = c.toDataURL(), response = await fetch(data), calls = [], messages = [];
    const original = window.fetch;
    window.fetch = async (url, opts) => {
      if (url.startsWith('data:')) return original(url, opts);
      calls.push([url, opts.credentials]);
      if (url.includes('ananas')) throw new Error('CORS');
      return response.clone();
    };
    window.chrome.runtime = { id: 'own', async sendMessage(m) {
      messages.push([m.op, m.url]); return data;
    } };
    const e = await Images.collectQuestionImages(q, [title], []);
    return { urls: e.stemImages.map(i => i.url), uploaded: e.stemImages.map(i => !!i.base64), calls, messages };
  });
  const remote = 'https://p.ananas.chaoxing.com/formula.png';
  const local = 'https://mooc1-api.chaoxing.com/formula.png?part=1';
  assert.deepEqual(result, { urls: [local, local, remote, 'https://untrusted.invalid/not-downloaded.png'],
    uploaded: [true, true, true, false], calls: [[local, 'include'], [remote, 'include']], messages: [['read', remote]] });
});

test('cancel in-flight downloads on revocation and limit concurrent downloads to four', async t => {
  const page = await fixture(t, '<div id="q"><div id="title">X' +
    Array.from({ length: 15 }, (_, i) => '<img data-src="/' + i + '.png">').join('') + '</div></div>');
  const result = await page.evaluate(async () => {
    let started = 0, aborted = 0;
    const ctl = new AbortController();
    window.fetch = (url, { signal }) => new Promise((resolve, reject) => {
      signal.addEventListener('abort', () => { aborted++; reject(new DOMException('abort', 'AbortError')); });
      if (++started === 4) queueMicrotask(() => ctl.abort());
    });
    const evidence = await Images.collectQuestionImages(q, [title], [], ctl.signal);
    return { started, aborted, count: evidence.stemImages.length };
  });
  assert.deepEqual(result, { started: 4, aborted: 4, count: 0 });
});

test('local render excludes form content and unrelated UI, visible capture fails closed with an overlay or sensitive field', async t => {
  const page = await fixture(t, '<div id="q"><div id="title">Formula <textarea>secret</textarea><span class="avatar">name</span><span class="textDIV">private</span>' +
    '<span class="rightAnswerContent">feedback</span></div></div><div id="outside">other</div>');
  const result = await page.evaluate(async () => {
    const snippets = [];
    const serialize = XMLSerializer.prototype.serializeToString;
    XMLSerializer.prototype.serializeToString = function (node) {
      const output = serialize.call(this, node); snippets.push(output); return output;
    };
    const shot = await Images.captureQuestionScreenshot(q, [title], []);
    const form = Render.visibleQuestionArea(q, [title]);
    title.textContent = 'Formula';
    const clear = Render.visibleQuestionArea(q, [title]);
    outside.style.cssText = 'position:fixed;left:0;top:0;width:80px;height:80px;pointer-events:none';
    const covered = Render.visibleQuestionArea(q, [title]);
    return { shot: !!shot, form: !!form, clear: !!clear, covered: !!covered,
      hasTitle: snippets.some(s => s.includes('Formula')), leaked: snippets.some(s => /secret|name<|other|feedback|private/.test(s)) };
  });
  assert.deepEqual(result, { shot: true, form: false, clear: true, covered: false, hasTitle: true, leaked: false });
});

test('worker declines unrelated sender, arbitrary host, inactive tab and missing permission', async () => {
  let listener;
  let calls = 0, granted = false;
  const target = 'https://mooc1.chaoxing.com/owned';
  const sender = { id: 'id', tab: { id: 2, active: true, url: target }, url: target, origin: new URL(target).origin,
    documentId: 'doc', frameId: 0, documentLifecycle: 'active' };
  const accepted = { [AGREEMENT_VIEW_KEY]: { phase: 'accepted', acceptedVersion: 'v1.0',
    document: { version: 'v1.0', hash: EXTENSION_IMAGE_HASH } } };
  registerQuestionImages({ runtime: { id: 'id', onMessage: { addListener(fn) { listener = fn; } } },
    permissions: { async contains() { return false; } },
    tabs: { captureVisibleTab() { calls++; } }, storage: { local: { async get() { return granted ? accepted : {}; } } } });
  const req = { kind: 'chaoxing-plus:question-image', op: 'crop', id: 'a'.repeat(32) };
  const message = (extras, who = sender) => new Promise(resolve => {
    if (!listener({ ...req, ...extras }, who, resolve)) resolve(false);
  });
  assert.equal(await message({}, { ...sender, id: 'other' }), false);
  assert.equal(await message({}, { ...sender, origin: 'https://untrusted.test' }), false);
  assert.equal(await message({ id: 'd'.repeat(32) }), null);
  granted = true;
  assert.equal(await message({ op: 'read', url: 'https://chaoxing.com.invalid/x' }), null);
  assert.equal(await message({ id: 'b'.repeat(32) }), null);
  assert.equal(await message({ id: 'c'.repeat(32) }, { ...sender, tab: { ...sender.tab, active: false } }), null);
  assert.equal(calls, 0);
});

test('worker applies device scale and only draws allowed rectangles; invalid bounds fail closed', async t => {
  const page = await fixture(t, '');
  await page.addScriptTag({ content: cropQuestion.toString() });
  const result = await page.evaluate(() => {
    const pixels = new OffscreenCanvas(200, 200);
    const ctx = pixels.getContext('2d');
    ctx.fillStyle = 'red'; ctx.fillRect(0, 0, 200, 200);
    const area = { width: 100, height: 100, rects: [
      { left: 10, top: 10, right: 50, bottom: 20 }, { left: 10, top: 30, right: 50, bottom: 40 }
    ] };
    const crop = cropQuestion(pixels, area);
    const out = crop.getContext('2d');
    area.rects[0].left = -1;
    return { w: crop.width, h: crop.height, red: out.getImageData(0, 0, 1, 1).data[1],
      gap: out.getImageData(5, 30, 1, 1).data[1], rejected: !cropQuestion(pixels, area) };
  });
  assert.deepEqual(result, { w: 80, h: 60, red: 0, gap: 255, rejected: true });
});

test('older HTTP frames without SubtleCrypto or Blob.arrayBuffer still supply the SHA-256 of the sent bytes', async t => {
  const page = await fixture(t, '<main id="q"><div id="title">x<canvas width="50" height="22"></canvas></div></main>');
  const image = await page.evaluate(async () => {
    Object.defineProperty(crypto, 'subtle', { value: undefined });
    Blob.prototype.arrayBuffer = undefined;
    const ctx = q.querySelector('canvas').getContext('2d');
    ctx.fillText('x+y', 4, 15);
    return (await Images.collectQuestionImages(q, [title], [])).stemImages[0];
  });
  assert.equal(image.sha256, createHash('sha256').update(Buffer.from(image.base64, 'base64')).digest('hex'));
});

test('an incomplete local render can use a visible crop, but must reject a response after the page scrolls', async t => {
  const page = await fixture(t, '<div id="q"><div id="title">Formula<img data-src="https://untrusted.invalid/missing" width="40" height="25"></div></div>');
  const result = await page.evaluate(async () => {
    const c = document.createElement('canvas');
    c.width = 60; c.height = 30;
    c.getContext('2d').fillRect(1, 1, 50, 20);
    const pixels = c.toDataURL(), ops = [];
    let moved = false;
    window.chrome.runtime = { id: 'own', async sendMessage(m) {
      ops.push(m.op);
      if (m.op === 'crop' && moved) document.dispatchEvent(new Event('scroll'));
      return pixels;
    } };
    const e = await Images.collectQuestionImages(q, [title], []);
    const a = await Images.captureQuestionScreenshot(q, [title], [], undefined, e);
    moved = true;
    const b = await Images.captureQuestionScreenshot(q, [title], [], undefined, e);
    return { ops, first: a?.base64 === pixels.split(',')[1], second: b?.base64 === pixels.split(',')[1] };
  });
  assert.deepEqual(result, { ops: ['crop', 'crop', 'abort'], first: true, second: false });
});

test('extension and native crop requests stay isolated by their own v1.0 authorization', async () => {
  const instance = '71901f30-4c43-47af-8eae-ef732b7599a9';
  const state = { instance, hostName: 'org.cxplus.ordinary_' + instance.replaceAll('-', '') };
  const target = 'https://mooc1.chaoxing.com/owned';
  const sender = { id: 'id', tab: { id: 2, active: true, url: target }, url: target, origin: new URL(target).origin,
    documentId: 'doc', frameId: 0, documentLifecycle: 'active' };
  const probe = async (native, version, authorized, hash = EXTENSION_IMAGE_HASH) => {
    const prefs = { [AGREEMENT_VIEW_KEY]: { phase: 'accepted', acceptedVersion: version,
      document: { version, hash } } };
    let listener, permissionChecks = 0;
    const session = authorized ? { ...state, imageAgreement: true } : state;
    const api = { runtime: { id: 'id', onMessage: { addListener(fn) { listener = fn; } } },
      permissions: { async contains() { permissionChecks++; return false; } },
      storage: { local: { async get() { return prefs; } }, session: { async get(k) { return { [k]: session }; } } } };
    registerQuestionImages(api, native);
    await new Promise(resolve => listener({ kind: 'chaoxing-plus:question-image', op: 'crop', id: 'f'.repeat(32) }, sender, resolve));
    return permissionChecks;
  };
  assert.equal(await probe(false, 'v1.0', true, '0762f23028b441737c54785ed58f3a6cbcca27aa92a2d692a03928f3fb42c016'), 0);
  assert.equal(await probe(false, 'custom', true), 0);
  assert.equal(await probe(false, 'v1.0', false), 1);
  assert.equal(await probe(true, 'v1.0', false), 0);
  assert.equal(await probe(true, 'v1.0', true), 1);
});
