import test from 'node:test';
import assert from 'node:assert/strict';
import { resolve } from 'node:path';
import { setTimeout as sleep } from 'node:timers/promises';
import puppeteer from 'puppeteer';
import { diagnosticBrowserArgs } from './test-helpers/local-diagnostic-page.mjs';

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
  const browser = await puppeteer.launch({
    headless: true, pipe: true, enableExtensions: [resolve('dist')], executablePath: process.env.CX_BROWSER_EXECUTABLE,
    args: [...diagnosticBrowserArgs, ...(process.platform === 'linux' ? ['--no-sandbox'] : [])]
  });
  t.after(() => browser.close());
  await browser.waitForTarget(target => target.type() === 'service_worker'
    && /^chrome-extension:\/\/[a-p]{32}\/extension-worker\.js$/.test(target.url()));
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
    assert.doesNotMatch(line, new RegExp(`${privateMarker}|fixture\\.chaoxing\\.com|enc=`));
    const event = JSON.parse(line);
    assert.equal(event.mode, 'browser-extension');
    return event;
  });
  const open = async (path, terminal) => {
    logs.length = 0;
    await page.goto(origin + path);
    await page.waitForSelector('#panel-common-work-results', { timeout: 10000 });
    for (let attempt = 0; terminal && !events().some(terminal) && attempt < 30; attempt++) await sleep(100);
    return events();
  };
  for (const [path, entry, frame] of [
    [`${answering}?enc=${privateMarker}`, 'answering', 'top'],
    [preview, 'preview', 'top'],
    [`${prefixedPreview}?enc=${privateMarker}`, 'preview', 'top'],
    [ordinary + '?iframe', 'answering', 'iframe']
  ]) {
    const output = await open(path, record => record.event === 'entry-skipped' && record.frame === frame);
    assert.ok(output.some(record => record.event === 'runtime-ready' && record.frame === frame), JSON.stringify(output));
    assert.ok(output.some(record => record.event === 'entry-skipped' && record.entry === entry
      && record.frame === frame && record.reason === 'agreement-required'), JSON.stringify(output));
    const exam = page.frames().find(candidate => candidate.url().includes(entry === 'preview' ? preview : answering));
    assert.ok(exam);
    assert.equal(await exam.evaluate(() => window.previewCalls), 0);
    assert.equal(await exam.$('.swal2-confirm'), null);
  }
  const list = await open(examList);
  assert.ok(list.some(record => record.event === 'runtime-ready' && record.frame === 'top'), JSON.stringify(list));
  assert.equal(list.some(record => record.event === 'entry-skipped'), false, JSON.stringify(list));
  const review = await open(prefixedPreview + '-browse', record => record.event === 'entry-skipped');
  assert.ok(review.some(record => record.event === 'runtime-ready'), JSON.stringify(review));
  assert.ok(review.some(record => record.event === 'entry-skipped'
    && record.reason === 'unsupported-preview-path'), JSON.stringify(review));
  assert.equal(review.some(record => record.event === 'countdown-started' || record.event === 'answer-started'), false, JSON.stringify(review));
  assert.equal(await page.$('.swal2-confirm'), null);
  assert.deepEqual(await open(ordinary), []);
  assert.deepEqual(searchRequests, []);
  assert.deepEqual(errors, []);
});
