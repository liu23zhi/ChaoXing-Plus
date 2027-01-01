import test from 'node:test';
import assert from 'node:assert/strict';
import { createHash, randomUUID } from 'node:crypto';
import { once } from 'node:events';
import { cp, readFile, writeFile } from 'node:fs/promises';
import { createServer } from 'node:http';
import { join, resolve } from 'node:path';
import { setTimeout as sleep } from 'node:timers/promises';
import puppeteer from 'puppeteer';
import { diagnosticBrowserArgs } from './test-helpers/local-diagnostic-page.mjs';
import { createTestDirectory } from './test-helpers/temp-directory.mjs';

const origin = 'https://fixture.chaoxing.com';
const answering = '/exam-ans/exam/test/reVersionTestStartNew';
const preview = '/mooc2/exam/preview';
const prefixedPreview = '/exam-ans/mooc2/exam/preview';
const examList = '/exam-ans/exam/list';
const ordinary = '/owned-extension-fixture';
const privateMarker = 'synthetic-private-exam-marker';
const prefix = '[chaoxing-plus][exam] ';
const examPage = `<!doctype html><meta charset="utf-8"><title>Local exam fixture</title>
  <div class="singleQuesId"><h3>${privateMarker}</h3></div>
  <input type="hidden" name="token" value="${privateMarker}">
  <button onclick="topreview()">整卷预览</button>
  <script>window.previewCalls = 0; window.topreview = () => ++window.previewCalls;</script>`;

test('packed MV3 requires agreement on exam pages without invoking the preview action', { timeout: 60000 }, async (t) => {
  // Give the real worker a reachable, unsigned notice. No grant, business
  // admission or consent mutation is available in this loopback fixture.
  const token = 'tk_owned_exam_fixture', deviceCredential = 'agd_' + 'a'.repeat(43);
  const body = '本机考试入口测试协议\n'.repeat(100);
  const status = { version: 'v-exam', content_hash: createHash('sha256').update(body).digest('hex'),
    deviceId: randomUUID(), needsAcceptance: true };
  let enrollments = 0, statusReads = 0, browser;
  const unexpected = [];
  const server = createServer((req, res) => {
    res.setHeader('Access-Control-Allow-Origin', '*');
    res.setHeader('Access-Control-Allow-Methods', 'GET, POST, OPTIONS');
    res.setHeader('Access-Control-Allow-Headers', 'Authorization, Content-Type, X-Client-Mode, X-Agreement-Device, X-Device-Id');
    const reply = (value, code = 200) => res.writeHead(code, { 'Content-Type': 'application/json', 'Cache-Control': 'no-store' }).end(JSON.stringify(value));
    const path = req.url.split('?')[0];
    if (req.method === 'OPTIONS' && ['/api/agreements/devices', '/api/agreements/status', '/api/agreements/current'].includes(path))
      return res.writeHead(204).end();
    if (req.method === 'POST' && req.url === '/api/agreements/devices' && !req.headers.authorization
        && req.headers['x-client-mode'] === 'extension') {
      enrollments++;
      return reply({ deviceId: status.deviceId, deviceCredential }, 201);
    }
    if (req.method === 'GET' && req.headers.authorization === 'Bearer ' + token
        && req.headers['x-agreement-device'] === deviceCredential && req.headers['x-client-mode'] === 'extension') {
      if (req.url === '/api/agreements/status') { statusReads++; return reply(status); }
      if (req.url === '/api/agreements/current?version=' + status.version)
        return reply({ ...status, type: 'user_agreement', body, summary: '本机测试', publishedAt: '2026-12-01T00:00:00Z' });
    }
    unexpected.push(req.method + ' ' + path);
    reply({}, 403);
  });
  t.after(async () => {
    try { await browser?.close(); }
    finally {
      server.closeAllConnections();
      if (server.listening) await new Promise(done => server.close(done));
    }
  });
  server.listen(0, '127.0.0.1');
  await once(server, 'listening');
  const base = 'http://127.0.0.1:' + server.address().port;
  const ext = join(createTestDirectory('exam-diagnostics'), 'extension');
  await cp(resolve('dist'), ext, { recursive: true });
  const configPath = join(ext, 'extension-agreement-config.js');
  const config = await readFile(configPath, 'utf8');
  assert.match(config, /^export const defaultBase = .*;$/m);
  await writeFile(configPath, config.replace(/^export const defaultBase = .*;$/m, 'export const defaultBase = ' + JSON.stringify(base) + ';'));
  browser = await puppeteer.launch({
    headless: true, pipe: true, enableExtensions: [ext], executablePath: process.env.CX_BROWSER_EXECUTABLE,
    args: [...diagnosticBrowserArgs, ...(process.platform === 'linux' ? ['--no-sandbox'] : [])]
  });
  const worker = await browser.waitForTarget(target => target.type() === 'service_worker'
    && /^chrome-extension:\/\/[a-p]{32}\/extension-worker\.js$/.test(target.url()));
  const settings = await browser.newPage();
  await settings.goto(new URL('extension-tiku-settings.html', worker.url()).href);
  await settings.evaluate(() => chrome.storage.local.set({ 'cx.new.study.enableAnswer': true }));
  const page = await browser.newPage();
  const logs = [];
  const errors = [];
  const searchRequests = [];
  page.on('pageerror', error => errors.push(error.message));
  page.on('console', message => {
    if (message.text().startsWith(prefix)) logs.push(message.text().slice(prefix.length));
  });
  await page.setRequestInterception(true);
  page.on('request', request => {
    const url = new URL(request.url());
    if (/^\/api\/search(?:\/|$)/.test(url.pathname)) searchRequests.push(request.method());
    if (url.origin === origin && request.isNavigationRequest()) {
      const body = url.pathname === ordinary && url.searchParams.has('iframe')
        ? `<!doctype html><iframe src="${answering}?enc=${privateMarker}"></iframe>` : examPage;
      void request.respond({ status: 200, contentType: 'text/html; charset=utf-8', body }).catch(() => {});
    } else if (url.protocol === 'chrome-extension:') {
      void request.continue().catch(() => {});
    } else {
      void request.abort().catch(() => {});
    }
  });

  const events = () => logs.map(line => {
    assert.doesNotMatch(line, new RegExp(`${privateMarker}|${token}|${deviceCredential}|fixture\\.chaoxing\\.com|enc=`));
    const event = JSON.parse(line);
    assert.equal(event.mode, 'browser-extension');
    return event;
  });
  const inFrame = (event, frame = 'top') => record => record.event === event && record.frame === frame;
  const readyTimeoutMs = 10_000;
  const open = async (path, ...required) => {
    logs.length = 0;
    await page.goto(origin + path);
    await page.waitForSelector('#panel-common-work-results', { timeout: readyTimeoutMs });
    // The panel belongs to the top page. Allow the target frame its own
    // startup budget, regardless of the order of its two console events.
    const deadline = performance.now() + readyTimeoutMs;
    while (performance.now() < deadline) {
      const output = events();
      if (required.every(matches => output.some(matches))) return output;
      await sleep(100);
    }
    return events();
  };
  const checkBlocked = async (path, entry, frame, reason) => {
    const before = statusReads;
    const output = await open(path, inFrame('runtime-ready', frame), inFrame('entry-skipped', frame));
    const expected = frame === 'top' ? path : answering + '?enc=' + privateMarker;
    const exam = page.frames().find(candidate => candidate.url() === origin + expected);
    assert.ok(exam);
    assert.equal(exam === page.mainFrame(), frame === 'top');
    const ready = output.some(inFrame('runtime-ready', frame));
    if (frame === 'iframe' && !ready) {
      // The hosted reporter keeps error codes but discards assertion values.
      // Record only fixed markers, never a URL, raw console text or response.
      const loaded = await exam.evaluate(() => document.readyState === 'complete');
      const code = [
        'ERR_IFRAME_READY_MISSING', loaded ? 'LOADED' : 'LOADING',
        output.some(inFrame('runtime-waiting', frame)) ? 'WAIT' : 'NO_WAIT',
        output.some(inFrame('entry-skipped', frame)) ? 'SKIP' : 'NO_SKIP',
        statusReads > before ? 'STATUS' : 'NO_STATUS',
        errors.length ? 'PAGE_ERROR' : 'NO_ERROR'
      ].join('_');
      throw Object.assign(new Error('The owned iframe did not report runtime-ready'), { code });
    }
    assert.ok(ready, JSON.stringify(output));
    assert.deepEqual(output.filter(record => record.event === 'entry-skipped'),
      [{ mode: 'browser-extension', event: 'entry-skipped', entry, frame, reason }], JSON.stringify(output));
    assert.ok(output.every(record => ['runtime-waiting', 'runtime-ready', 'entry-skipped'].includes(record.event)), JSON.stringify(output));
    assert.equal(await exam.evaluate(() => window.previewCalls), 0);
    assert.equal(await exam.$('.swal2-confirm'), null);
    if (reason === 'agreement-required') {
      assert.ok(statusReads > before, 'the unsigned worker must read current agreement status');
    }
  };
  // With no key the exam exits before checking consent. Exercise that
  // distinct early exit, then configure a real provider binding without signing.
  await checkBlocked(answering, 'answering', 'top', 'auto-answer-disabled');
  assert.equal(enrollments, 0);
  assert.equal(statusReads, 0);
  await page.goto('about:blank');
  const saved = await settings.evaluate((base, key) => chrome.runtime.sendMessage({
    kind: 'chaoxing-plus:agreement', operation: 'configure-source', base, key
  }), base, token);
  assert.deepEqual(saved, { sourceSaved: true, serviceBase: base });
  const view = await settings.evaluate(async () => (await chrome.storage.local.get('agreement.view.v1'))['agreement.view.v1']);
  assert.equal(view?.phase, 'pending');
  assert.equal(view.pendingVersion, status.version);
  assert.equal(view.document?.hash, status.content_hash);
  assert.equal(view.acceptedVersion, null);
  // Hosted logs retain only stack locations. Keep one call site per route.
  await checkBlocked(`${answering}?enc=${privateMarker}`, 'answering', 'top', 'agreement-required');
  await checkBlocked(preview, 'preview', 'top', 'agreement-required');
  await checkBlocked(`${prefixedPreview}?enc=${privateMarker}`, 'preview', 'top', 'agreement-required');
  await checkBlocked(ordinary + '?iframe', 'answering', 'iframe', 'agreement-required');
  const list = await open(examList, inFrame('runtime-ready'));
  assert.ok(list.some(record => record.event === 'runtime-ready' && record.frame === 'top'), JSON.stringify(list));
  assert.equal(list.some(record => record.event === 'entry-skipped'), false, JSON.stringify(list));
  const review = await open(prefixedPreview + '-browse', inFrame('runtime-ready'), inFrame('entry-skipped'));
  assert.ok(review.some(inFrame('runtime-ready')), JSON.stringify(review));
  assert.ok(review.some(record => record.event === 'entry-skipped' && record.frame === 'top'
    && record.reason === 'unsupported-preview-path'), JSON.stringify(review));
  assert.equal(review.some(record => record.event === 'countdown-started' || record.event === 'answer-started'), false, JSON.stringify(review));
  assert.equal(await page.$('.swal2-confirm'), null);
  assert.deepEqual(await open(ordinary), []);
  assert.equal(enrollments, 1);
  assert.deepEqual(unexpected, []);
  assert.deepEqual(searchRequests, []);
  assert.deepEqual(errors, []);
});
