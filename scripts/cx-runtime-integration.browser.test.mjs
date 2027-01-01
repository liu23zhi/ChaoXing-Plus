import test, { before, after, describe } from 'node:test';
import assert from 'node:assert/strict';
import { once } from 'node:events';
import { createRequire } from 'node:module';
import { resolve } from 'node:path';
import { launchPanelBrowser } from './test-helpers/extension-panel-page.mjs';
import { startRuntimeProvider } from './test-helpers/runtime-provider.mjs';

const browserRequire = createRequire(resolve(process.env.CX_BROWSER_DEPENDENCIES ?? '.', 'package.json'));
const puppeteer = browserRequire('puppeteer');
const origin = 'https://mooc1.chaoxing.com';
const courseUrl = `${origin}/mycourse/studentstudy?courseId=course&clazzid=class&chapterId=chapter&mooc2=1`;
const workUrl = `${origin}/mooc2/work/dowork?courseId=course&classId=class&workId=work&answerId=0`;
let browser;
let provider;

function coursePage(withTask) {
  return `<!doctype html><html><head><title>Local course fixture</title></head><body>
    <input id="curCourseId" value="course"><input id="curClazzId" value="class"><input id="curChapterId" value="chapter">
    <div class="posCatalog_select posCatalog_active" id="chapter">
      <input class="jobUnfinishCount" value="1"><a onclick="getTeacherAjax('course','class','chapter')">Fixture chapter</a>
    </div><div id="prev_tab"><ul class="prev_ul"><li class="active" id="tab-1">Task tab</li></ul></div>
    ${withTask ? '<iframe id="iframe" src="/knowledge/cards?courseId=course&clazzid=class&chapterId=chapter" style="width:650px;height:600px"></iframe>' : ''}
  </body></html>`;
}

const cardsPage = `<!doctype html><html><head><title>Local cards fixture</title></head><body>
  <script>window.attachments=[{job:true,jobid:'job-A',isPassed:false,property:{_jobid:'job-A',name:'Local chapter test'}}];</script>
  <div class="ans-attach-ct"><iframe jobid="job-A" data='{"jobid":"job-A"}'
    src="/mooc-ans/api/work?courseId=course&clazzid=class&jobid=job-A" style="width:600px;height:500px"></iframe></div>
</body></html>`;

const workPage = `<!doctype html><html><head><title>Local chapter test</title></head><body>
  <div class="CeYan"><div class="ceyan_name"><h3>Local chapter test</h3></div>
  <form id="form1"><input id="jobid" name="jobid" value="job-A"><input name="courseId" value="course"><input name="clazzid" value="class">
    <div class="singleQuesId"><div class="TiMu"><input type="hidden" name="answertype1" value="0">
      <div class="Zy_TItle"><div class="clearfix">1. Fixture question</div></div><ul>
        <li><input type="radio" name="answer1" value="A"><span class="num_option">A</span><label class="after">Alpha</label></li>
        <li><input type="radio" name="answer1" value="B"><span class="num_option">B</span><label class="after">Beta</label></li>
      </ul></div></div>
  </form></div>
</body></html>`;

async function openPage(t, { withTask = false, existingPage, pageKind = 'course', hangFontTable = false, fontMarker = false } = {}) {
  const page = existingPage ?? await browser.newPage();
  page.setDefaultTimeout(20000);
  await page.setViewport({ width: 1200, height: 1000 });
  const errors = [], searches = [];
  const heldFontRequests = [];
  page.on('pageerror', error => errors.push(error.message));
  page.on('console', message => {
    // Individual script initialization failures do not prevent panel mounting.
    if (/startup failed|\] script .+ failed/.test(message.text())) errors.push(message.text());
  });
  t.after(async () => {
    await page.close();
    assert.deepEqual(errors, [], 'all scripts must initialize and run without errors');
  });
  await page.evaluateOnNewDocument(() => {
    window.__manualPrompts = 0;
    const seen = new WeakSet();
    document.addEventListener('DOMContentLoaded', () => {
      new MutationObserver(() => {
        const popup = document.querySelector('.swal2-popup:has(.swal2-cancel)');
        if (popup && popup.querySelector('.swal2-cancel')?.textContent === '手动答题' && !seen.has(popup)) {
          seen.add(popup);
          window.__manualPrompts += 1;
        }
      }).observe(document.documentElement, { childList: true, subtree: true });
    }, { once: true });
  });
  await page.setRequestInterception(true);
  page.on('request', async request => {
    const url = new URL(request.url());
    try {
      if (['chrome-extension:', 'data:', 'about:'].includes(url.protocol)) return await request.continue();
      if (url.origin === provider.base || url.pathname === '/api/search') {
        assert.equal(url.origin, provider.base);
        searches.push(request.method() + ' ' + url.pathname);
        assert.equal(url.pathname, '/api/search');
        return await provider.mockSearch(request);
      }
      if (url.pathname.includes('/resources/font/table.json')) {
        if (hangFontTable) {
          heldFontRequests.push(request);
          return;
        }
        return await request.respond({ status: 200, contentType: 'application/json', headers: { 'Access-Control-Allow-Origin': '*' }, body: '{}' });
      }
      if (request.isNavigationRequest() && url.origin === origin) {
        const markedFont = fontMarker ? '<span class="font-cxsecret">Fixture encrypted glyph</span>' : '';
        const html = url.pathname === '/knowledge/cards' ? cardsPage
          : ['/mooc-ans/api/work', '/mooc2/work/dowork'].includes(url.pathname) ? workPage.replace('<body>', `<body>${markedFont}`)
          : url.pathname === '/mycourse/studentstudy' ? coursePage(withTask) : null;
        if (html) return await request.respond({ status: 200, contentType: 'text/html; charset=utf-8', body: html });
      }
      await request.abort();
    } catch (error) {
      if (!page.isClosed()) errors.push(error.message);
      if (!request.isInterceptResolutionHandled()) await request.abort().catch(() => {});
    }
  });
  await page.goto(pageKind === 'work' ? workUrl : courseUrl);
  await page.waitForSelector('#panel-common-work-results', { timeout: 45000 });
  await page.waitForSelector('[data-chaoxing-plus-tab-pause-ready="extension"]');
  return { page, searches, heldFontRequests };
}

async function expectSearch(page, click) {
  const [response] = await Promise.all([
    page.waitForResponse(response => response.url() === provider.base + '/api/search' && response.request().method() === 'POST'),
    click()
  ]);
  assert.equal(response.status(), 200);
}

async function togglePause(page) {
  await page.bringToFront();
  const button = await pauseButton(page);
  // Chrome suspends the outgoing dialog animation in a background tab. After
  // focus returns, a visible button can still be covered for several frames.
  await page.waitForFunction(element => {
    const rect = element.getBoundingClientRect();
    return !element.disabled && element.contains(document.elementFromPoint(
      rect.left + rect.width / 2, rect.top + rect.height / 2));
  }, { timeout: 5000 }, button);
  await button.click();
  await page.waitForFunction(() => document.documentElement.getAttribute('data-chaoxing-plus-tab-pause-pending') !== 'true');
}

async function waitForPrompt(page) {
  await page.waitForFunction(() => Array.from(document.querySelectorAll('.swal2-cancel'))
    .some(button => button.textContent === '手动答题' && button.getClientRects().length > 0));
  assert.equal(await page.evaluate(() => window.__manualPrompts), 1);
}

async function pauseButton(page) {
  const button = await page.evaluateHandle(() => Array.from(document.querySelectorAll('#panel-common-work-results button'))
    .filter((element) => ['暂停答题', '继续答题'].includes(element.textContent))
    .sort((left, right) => Number(right.getClientRects().length > 0) - Number(left.getClientRects().length > 0))[0]);
  assert.ok(button.asElement(), 'the real panel must contain a pause/continue button');
  return button.asElement();
}

async function expectButton(page, text) {
  await page.waitForFunction((expectedText) => Array.from(document.querySelectorAll('#panel-common-work-results button'))
    .some((element) => element.textContent === expectedText
      && !element.disabled
      && element.getClientRects().length > 0
      && getComputedStyle(element).display !== 'none'
      && getComputedStyle(element).visibility !== 'hidden'), undefined, text);
  const button = await pauseButton(page);
  const state = await button.evaluate((element) => ({ text: element.textContent, disabled: element.disabled,
    visible: element.getClientRects().length > 0 && getComputedStyle(element).visibility !== 'hidden' }));
  assert.deepEqual(state, { text, disabled: false, visible: true });
}

// Close Chromium before the shared directory hook removes its packaged extension.
describe('packaged MV3 course UI', { concurrency: false }, () => {
  before(async () => {
    provider = await startRuntimeProvider();
    browser = await launchPanelBrowser(puppeteer, process.env.CX_BROWSER_EXECUTABLE, provider.base);
    await provider.configure(browser);
  });

  after(async () => {
    try { await browser?.close(); }
    finally { await provider?.close(); }
  });

  test('work pages show the auto-answer countdown before sending a search request', { timeout: 60000 }, async t => {
    const { page, searches } = await openPage(t, { pageKind: 'work' });
    await waitForPrompt(page);
    assert.match(await page.$eval('.swal2-html-container', el => el.textContent), /5 秒后开始自动答题/u);
    await new Promise(resolve => setTimeout(resolve, 250));
    assert.deepEqual(searches, []);
    await expectSearch(page, () => page.click('.swal2-confirm'));
    assert.equal(searches.at(-1), 'POST /api/search');
  });

  test('weak network: a hanging remote font table cannot delay the embedded panel', { timeout: 30000 }, async t => {
    const startedAt = Date.now();
    const { page, heldFontRequests } = await openPage(t, { pageKind: 'work', hangFontTable: true, fontMarker: true });
    const elapsedMs = Date.now() - startedAt;
    assert.equal(heldFontRequests.length, 1, 'the marked page should start its optional background font lookup');
    assert.ok(await page.$('#panel-common-work-results'), 'local panel must render even while the remote font request is pending');
    assert.ok(elapsedMs < 5000, `panel startup must not wait for the remote 15s font budget (elapsed=${elapsedMs}ms)`);
    // Release the intercepted request so the background task can settle before teardown.
    for (const request of heldFontRequests) {
      await request.respond({ status: 200, contentType: 'application/json', headers: { 'Access-Control-Allow-Origin': '*' }, body: '{}' });
    }
  });

  test('complete extension bundle keeps an available panel control and isolates pause by browser tab', { timeout: 60000 }, async t => {
    const { page } = await openPage(t);
    await expectButton(page, '暂停答题');
    await togglePause(page);
    await expectButton(page, '继续答题');
    await page.goto(courseUrl + '&next-section=1');
    await expectButton(page, '继续答题');
    const { page: separateTab } = await openPage(t);
    await expectButton(separateTab, '暂停答题');
    await togglePause(separateTab);
    await expectButton(separateTab, '继续答题');
    await togglePause(page);
    await expectButton(page, '暂停答题');
    await expectButton(separateTab, '继续答题');
  });

  test('complete course runtime resumes after one panel continue click following manual refusal', { timeout: 60000 }, async t => {
    const { page, searches } = await openPage(t, { withTask: true });
    await expectButton(page, '暂停答题');
    await waitForPrompt(page);
    await page.click('.swal2-cancel');
    await expectButton(page, '继续答题');
    assert.equal(await page.evaluate(() => document.documentElement.getAttribute('data-chaoxing-plus-manual-answer-decision')), 'declined');
    assert.deepEqual(searches, []);

    // A new tab gets a copy of sessionStorage, but must ask independently.
    const opened = once(page, 'popup');
    await page.evaluate(() => window.open('about:blank', '_blank'));
    const { page: newTab, searches: otherSearches } = await openPage(t, { withTask: true, existingPage: (await opened)[0] });
    await expectButton(newTab, '暂停答题');
    await waitForPrompt(newTab);
    await newTab.click('.swal2-cancel');
    await expectButton(newTab, '继续答题');
    assert.deepEqual(searches, []);
    assert.deepEqual(otherSearches, []);

    await expectSearch(page, () => togglePause(page));
    await expectButton(page, '暂停答题');
    await expectButton(newTab, '继续答题');
    assert.deepEqual(otherSearches, []);
    assert.equal(await page.evaluate(() => window.__manualPrompts), 1);
    assert.equal(await page.evaluate(() => document.documentElement.getAttribute('data-chaoxing-plus-manual-answer-decision')), 'accepted');
    assert.equal(await page.evaluate(() => document.documentElement.hasAttribute('data-chaoxing-plus-manual-answer-declined')), false);
  });
});
