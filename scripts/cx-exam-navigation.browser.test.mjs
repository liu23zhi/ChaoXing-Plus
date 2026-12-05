import test, { after, before } from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import puppeteer from 'puppeteer';

const origin = 'https://exam-fixture.chaoxing.com';
const primaryPath = '/exam-ans/exam/test/reVersionTestStartNew';
const alternatePath = '/mooc-ans/exam/test/reVersionTestStartNew';
const nativePath = '/exam/test/reVersionTestStartNew';
const previewPath = '/mooc2/exam/preview';
let browser;
let bundle;

before(async () => {
  bundle = await readFile('dist-windows/chaoxing-plus.windows.js', 'utf8');
  browser = await puppeteer.launch({
    executablePath: process.env.CX_BROWSER_EXECUTABLE,
    headless: true,
    args: ['--no-first-run', '--no-default-browser-check', '--no-proxy-server', '--disable-background-networking']
  });
});

after(async () => { await browser?.close(); });

async function openExam(t, { path = primaryPath, preview = 'navigate', next = false } = {}) {
  const page = await browser.newPage();
  t.after(() => page.close());
  const requests = [];
  const pageErrors = [];
  const consoleErrors = [];
  page.on('pageerror', (error) => pageErrors.push(error.message));
  page.on('console', (message) => { if (message.type() === 'error') consoleErrors.push(message.text()); });
  await page.setRequestInterception(true);
  page.on('request', async (request) => {
    const url = new URL(request.url());
    if (url.origin !== origin) {
      await request.abort();
      return;
    }
    const pathname = url.pathname;
    if ([primaryPath, alternatePath, nativePath].includes(pathname)) {
      const definePreview = `const openPreview = async function () {
        if (this !== window && '${preview}' !== 'control') throw new Error('wrong preview receiver');
        await fetch('/fixture/preview-attempt', { method: 'POST' });
        if (['navigate', 'late', 'control'].includes('${preview}')) location.href = '${previewPath}';
      };`;
      await request.respond({
        status: 200, contentType: 'text/html; charset=utf-8',
        body: `<!doctype html><meta charset="utf-8">
          <div class="mark_info">${preview === 'forbidden' ? '不允许整卷预览' : '题量: 2'}</div>
          <a href="javascript:;" onclick="topreview();">整卷预览</a>
          <div class="questionLi singleQuesId" data="1">
            <div class="splitS-left"><h3 class="mark_name">1. <span>多选题</span><div>Fixture question</div></h3></div>
            <form id="submitTest"><input type="hidden" name="type" value="0">
              <input type="hidden" name="type1" value="1"><input type="hidden" id="answer1">
              <div class="answerBg" onclick="selectOption(this)"><span class="num_option_dx" data="x">A</span><div class="answer_p">First</div></div>
              <div class="answerBg" onclick="selectOption(this)"><span class="num_option_dx" data="y">B</span><div class="answer_p">Second</div></div>
            </form>
          </div>
          ${next ? '<a href="javascript:;" onclick="getTheNextQuestion( 1 );">下一题</a>' : ''}
          <script>
            function selectOption(row) {
              row.firstElementChild.classList.toggle('check_answer_dx');
              document.querySelector('#answer1').value = [...document.querySelectorAll('.check_answer_dx')]
                .map((option) => option.getAttribute('data')).join('');
            }
            window.nextCalls = 0;
            function getTheNextQuestion(direction) {
              if (direction !== 1) return;
              window.nextCalls++;
              window.answerBeforeNext = document.querySelector('#answer1').value;
              const oldQuestion = document.querySelector('.singleQuesId');
              setTimeout(() => oldQuestion.remove(), 600);
              setTimeout(() => {
                const nextQuestion = oldQuestion.cloneNode(true);
                nextQuestion.querySelector('h3 div').textContent = 'Second fixture question';
                nextQuestion.querySelector('#answer1').value = '';
                nextQuestion.querySelectorAll('.check_answer_dx').forEach((option) => option.classList.remove('check_answer_dx'));
                document.querySelector('[onclick^=getTheNextQuestion]').replaceWith(nextQuestion);
              }, 1400);
            }
            ${definePreview}
            ${preview === 'late' ? 'setTimeout(() => { window.topreview = openPreview; }, 3400);'
                : preview === 'control' ? 'const topreview = openPreview;' : 'window.topreview = openPreview;'}
          </script>`
      });
    } else if (pathname === previewPath) {
      await request.respond({ status: 200, contentType: 'text/html', body: '<!doctype html><h1>Preview fixture</h1>' });
    } else if (pathname === '/fixture/preview-attempt') {
      requests.push('preview');
      await request.respond({ status: 200, body: 'ok' });
    } else if (request.method() === 'POST' && pathname.endsWith('/search')) {
      requests.push(JSON.parse(request.postData()));
      await request.respond({ status: 200, contentType: 'application/json',
        body: JSON.stringify({ question: requests.at(-1).question, type: 1, answer: { answerKeyText: 'AB' } }) });
    } else {
      await request.respond({ status: 404 });
    }
  });
  await page.goto(origin + path);
  await page.evaluate((baseurl) => {
    window.__CX_WIN_HOST__ = true;
    const settings = {
      'common.settings.tiku-adapter.baseurl': baseurl,
      'common.settings.tiku-adapter.key': 'fixture-key',
      'common.settings.work-options': { thread: 1, searchDelaySeconds: 0, stopSecondWhenFinish: 0,
        redundanceWordsText: '', answerSeparators: '#,|', answerMatchMode: 'includes' },
      'common.settings.windows-show-answer-dialog': false,
      'common.settings.windows-answer-retry': 0,
      'cx.new.study.upload': 'save',
      'cx.new.study.enableLocalQuestionCache': false,
      'cx.new.study.enableAIFallbackAnswer': false,
      'cx.new.study.useAsyncTikuSearch': false
    };
    for (const [key, value] of Object.entries(settings)) localStorage.setItem(key, JSON.stringify(value));
  }, origin);
  await page.evaluate(bundle);
  return { page, requests, pageErrors, consoleErrors };
}

for (const options of [{ path: nativePath }, { path: alternatePath }, { preview: 'late' }, { preview: 'control' }]) {
  test(`Windows bundle follows the native preview action once (${Object.values(options)[0]})`, async (t) => {
    const { page, requests, pageErrors } = await openExam(t, options);
    await page.waitForSelector('h1', { timeout: 8500 });
    assert.equal(new URL(page.url()).pathname, previewPath);
    assert.deepEqual(requests, ['preview']);
    assert.deepEqual(pageErrors, []);
  });
}

test('Windows bundle falls back to answering if the preview action does not navigate', async (t) => {
  const { page, requests, pageErrors, consoleErrors } = await openExam(t, { preview: 'no-navigation' });
  try {
    await page.waitForFunction(() => document.querySelector('#answer1')?.value === 'xy', { timeout: 17000 });
  } catch (error) {
    t.diagnostic(JSON.stringify({ requests, pageErrors, consoleErrors, applied: await page.$eval('#answer1', (element) => element.value),
      panel: await page.$eval('#panel-common-work-results', (element) => element.textContent) }));
    throw error;
  }
  assert.equal(new URL(page.url()).pathname, primaryPath);
  assert.equal(requests.filter((entry) => entry === 'preview').length, 1);
  const search = requests.find((entry) => entry?.question === 'Fixture question');
  assert.equal(search?.type, 1);
  assert.deepEqual(search.options, ['A. First', 'B. Second']);
  assert.deepEqual(pageErrors, []);
});

test('Windows bundle obeys the preview restriction and advances a stepwise question once', async (t) => {
  const { page, requests, pageErrors } = await openExam(t, { preview: 'forbidden', next: true });
  await page.waitForFunction(() => document.querySelector('h3 div')?.textContent === 'Second fixture question'
    && document.querySelector('#answer1')?.value === 'xy', { timeout: 7000 });
  assert.deepEqual(await page.evaluate(() => ({ nextCalls: window.nextCalls, answerBeforeNext: window.answerBeforeNext })),
    { nextCalls: 1, answerBeforeNext: 'xy' });
  assert.equal(requests.filter((entry) => entry === 'preview').length, 0);
  assert.deepEqual(requests.map((entry) => [entry.question, entry.type]),
    [['Fixture question', 1], ['Second fixture question', 1]]);
  assert.deepEqual(pageErrors, []);
});
