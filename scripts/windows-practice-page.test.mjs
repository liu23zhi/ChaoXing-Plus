import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { after, before, test } from 'node:test';
import puppeteer from 'puppeteer';
import { diagnosticBrowserArgs } from './test-helpers/local-diagnostic-page.mjs';

const url = new URL('../windows/share-file/practice.html', import.meta.url);
const correct = [1, 0, 2, 2, 0, 1];
let browser;

before(async () => {
  browser = await puppeteer.launch({
    headless: true, executablePath: process.env.CX_BROWSER_EXECUTABLE, args: diagnosticBrowserArgs,
  });
});
after(async () => { await browser?.close(); });

async function practice(callback, fixture) {
  const page = await browser.newPage();
  const errors = [];
  try {
    page.setDefaultTimeout(12000);
    page.on('pageerror', error => errors.push(error.message));
    await page.setRequestInterception(true);
    page.on('request', request => {
      if (request.url().split('?')[0] === url.href) void request.continue();
      else {
        errors.push('unexpected request');
        void request.abort();
      }
    });
    if (fixture) {
      await page.evaluateOnNewDocument(({ settings, responses }) => {
        window.calls = [];
        window.practiceSource = Object.freeze({
          settings: Object.freeze(settings),
          async answer(index, deepThinking) {
            window.calls.push([index, deepThinking, arguments.length]);
            const response = responses[index];
            if (response === 'wait') return new Promise(resolve => { window.finish = resolve; });
            if (typeof response === 'string') throw new Error(response);
            return response;
          },
        });
      }, { settings: fixture.settings || {}, responses: fixture.responses || correct });
    }
    await page.setViewport({ width: 1280, height: 845 });
    await page.goto(url.href + '?linked=true&answerMode=manual');
    await callback(page);
    assert.deepEqual(errors, []);
  } finally {
    await page.close();
  }
}

const text = (page, selector) => page.$eval(selector, node => node.textContent);
const visible = (page, selector) => page.$eval(selector, node => node.getClientRects().length > 0);
const value = (page, selector) => page.$eval(selector, node => node.value);
const calls = page => page.evaluate(() => window.calls);
const resultCount = (page, count) => page.waitForFunction(count =>
  document.getElementById('progress').textContent === count + ' / 6' &&
  !document.getElementById('status').textContent.includes('正在作答'), {}, count);
const setCount = (page, count) => page.$eval('#manualAnswerCount', (el, n) => {
  el.value = n;
  el.dispatchEvent(new Event('change', { bubbles: true }));
}, count);
async function press(page, ...keys) {
  for (const key of keys) await page.keyboard.down(key);
  for (const key of keys.reverse()) await page.keyboard.up(key);
}

test('practice is a self-contained file with one optional host slot', async () => {
  const html = await readFile(url, 'utf8');
  assert.equal(html.split('<!-- practice-host -->').length, 2);
  assert.match(html, /connect-src 'none'/);
  for (const file of ['assets.rc.in', 'multi-assets.rc.in']) {
    const resources = await readFile(new URL('../windows/native-source/' + file, import.meta.url), 'utf8');
    assert.match(resources, /CX_RESOURCE_PRACTICE_PAGE RCDATA "@PRACTICE_PAGE@"/);
    assert.match(resources, /CX_RESOURCE_WEBVIEW2_LOADER RCDATA "@WEBVIEW2_LOADER@"/);
  }
  assert.doesNotMatch(html, /https?:\/\/|<script[^>]+src=|<iframe|<form\b|localStorage|sessionStorage|indexedDB|document\.cookie|XMLHttpRequest|fetch\(|WebSocket|sendBeacon|postMessage|window\.(?:open|close)\(/i);
});

test('native local test uses on-demand WebView2, keeps direct launch native, and shows no token settings', async () => {
  const local = await readFile(new URL('../windows/native-source/home-local-exam.inc', import.meta.url), 'utf8');
  const webview = await readFile(new URL('../windows/native-source/practice-webview2.inc', import.meta.url), 'utf8');
  const direct = await readFile(new URL('../windows/native-source/practice-direct.inc', import.meta.url), 'utf8');
  const home = await readFile(new URL('../windows/native-source/home.c', import.meta.url), 'utf8');
  assert.doesNotMatch(local, /cx_ordinary_open_website|Default browser|默认浏览器/);
  assert.match(local, /cx_wv2_runtime_installed\(\)/);
  assert.match(local, /cx_wv2_ensure_runtime\(/);
  assert.match(local, /home_direct_settings_dialog\(/);
  assert.match(local, /home_direct_scan\(/);
  assert.doesNotMatch(local, /HOME_SAMPLE_SETUP|服务与令牌/);
  assert.match(webview, /CreateCoreWebView2EnvironmentWithOptions/);
  assert.match(webview, /createEnvironment\(NULL, sim->userData/);
  assert.ok(webview.includes('{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}'));
  assert.ok(webview.includes('LinkId=2124703'));
  assert.ok(webview.includes('EdgeUpdate'));
  assert.ok(webview.includes('Clients'));
  assert.equal((webview.match(/CreateFileW\(/g) || []).length >= 2, true);
  assert.match(direct, /home_direct_token_allowed/);
  assert.match(direct, /cx_test_network\(base\) != CX_PUBLIC/);
  assert.match(direct, /cx_script_lease_current_grant/);
  assert.match(home, /#define HOME_SIM_PREPARE_DONE/);
  assert.match(home, /#define HOME_SIM_WINDOW_CLOSED/);
});

test('direct self-check and automatic mode grade actual choices against all six local answers', async () => {
  await practice(async page => {
    assert.equal(await visible(page, '#host'), false);
    assert.equal(await text(page, '#source'), '离线样题');
    assert.equal(await text(page, '#question'), '下列哪个数是质数？');
    await page.click('#choices button');
    assert.equal(await text(page, '#wrong'), '1');
    assert.match(await text(page, '#feedback'), /回答错误.*正确选项为 B/);
    await page.click('#start');
    await resultCount(page, 6);
    assert.equal(await text(page, '#correct'), '6');
    assert.equal(await text(page, '#wrong'), '0');
    assert.equal(await text(page, '#failed'), '0');
    // Page requests identify a question by index only. Catch drift between
    // what the user reads and what the native host actually sends.
    const source = await readFile(new URL('../windows/native-source/home-local-exam.inc', import.meta.url), 'utf8');
    const samples = Array.from(source.matchAll(/^\s*("\{\\"question\\".*?\}")\s*\}/gm),
      ([, literal]) => JSON.parse(JSON.parse(literal)));
    assert.equal(samples.length, correct.length);
    const file = await page.$eval('#samples', el => ({ href: el.href, name: el.download }));
    assert.match(file.name, /\.json$/);
    assert.match(file.href, /^data:application\/json;charset=utf-8,/);
    const imported = JSON.parse(decodeURIComponent(file.href.split(',')[1]));
    assert.deepEqual(imported, samples.map((row, i) => ({
      ...row, answer: [row.options[correct[i]]], source_name: '本地模拟联测',
    })));
    for (const [i, answer] of correct.entries()) {
      await page.click('#marks button:nth-child(' + (i + 1) + ')');
      assert.deepEqual(samples[i], {
        question: await text(page, '#question'),
        options: await page.$$eval('#choices button', list => list.map(b => b.children[1].textContent)),
        type: 0,
      });
      assert.equal(await text(page, '#choices .correct .letter'), 'ABC'[answer]);
      assert.match(await text(page, '#feedback'), /回答正确/);
    }
    await page.click('#reset');
    assert.equal(await text(page, '#progress'), '0 / 6');
  });
});

test('manual count and chord recording reject missing, unsafe and overlapping active keys', async () => {
  await practice(async page => {
    await page.click('[value=manual]');
    await page.click('#start');
    assert.match(await text(page, '#error'), /请录制答题按键/);
    await page.click('#answerKey');
    await press(page, 'Shift', 'Control', 'Digit7');
    assert.equal(await value(page, '#answerKey'), 'Ctrl+Shift+7');
    for (const n of ['0', '1.5', '9007199254740992', '']) {
      await setCount(page, n);
      await page.click('#start');
      assert.match(await text(page, '#error'), /正整数/);
    }
    await setCount(page, 2);
    await page.click('#exitKey');
    await press(page, 'Control', 'Shift', 'Digit7');
    await page.click('#start');
    assert.match(await text(page, '#error'), /自毁按键不能与答题按键相同/);
    await page.click('#clearExit');
    await page.click('[value=hold]');
    await page.click('#start');
    assert.match(await text(page, '#error'), /请录制显示面板按键/);
    await page.click('#panelKey');
    await press(page, 'Alt', 'Space');
    assert.match(await text(page, '#recordHelp'), /不受支持/);
    await page.keyboard.press('Escape');
    assert.equal(await value(page, '#panelKey'), '');
    await page.click('#panelKey');
    await press(page, 'Control', 'Shift', 'Digit7');
    await page.click('#start');
    assert.match(await text(page, '#error'), /显示面板按键不能与答题按键相同/);
    await page.click('[value=never]');
    await page.click('#start');
    assert.equal(await visible(page, '#panel'), false);
    await press(page, 'Control', 'Shift', 'Digit7');
    await resultCount(page, 2);
    assert.equal(await text(page, '#correct'), '2');
    await page.click('#batch');
    await resultCount(page, 4);
    await page.click('#start');
    assert.match(await text(page, '#status'), /已停止/);
  });
});

test('panel shortcut toggles on short press, hides immediately on long press, and losing focus hides it', async () => {
  await practice(async page => {
    assert.equal(await value(page, '#panelKey'), 'Ctrl+Shift+8');
    assert.equal(await visible(page, '#panel'), false);
    await page.click('#start');
    await page.keyboard.down('Shift');
    await page.keyboard.down('Control');
    await page.keyboard.down('Digit8');
    assert.equal(await visible(page, '#panel'), false, 'pressing the chord only arms the short-press gesture');
    await page.keyboard.up('Shift');
    assert.equal(await visible(page, '#panel'), true, 'one short press toggles the panel on');
    await page.keyboard.up('Digit8');
    await page.keyboard.up('Control');
    assert.equal(await visible(page, '#panel'), true, 'releasing the remaining modifiers must not hide the toggled panel');

    await page.keyboard.down('Shift');
    await page.keyboard.down('Control');
    await page.keyboard.down('Digit8');
    await page.keyboard.up('Digit8');
    await page.keyboard.up('Control');
    await page.keyboard.up('Shift');
    assert.equal(await visible(page, '#panel'), false, 'a second short press toggles the panel off');

    await page.keyboard.down('Shift');
    await page.keyboard.down('Control');
    await page.keyboard.down('Digit8');
    await page.keyboard.up('Digit8');
    await page.keyboard.up('Control');
    await page.keyboard.up('Shift');
    assert.equal(await visible(page, '#panel'), true);

    await page.keyboard.down('Shift');
    await page.keyboard.down('Control');
    await page.keyboard.down('Digit8');
    await new Promise(resolve => setTimeout(resolve, 750));
    assert.equal(await visible(page, '#panel'), false, 'holding past the threshold hides before key release');
    await page.keyboard.up('Digit8');
    assert.equal(await visible(page, '#panel'), false, 'releasing after a long press must not toggle the panel back on');
    await page.keyboard.up('Control');
    await page.keyboard.up('Shift');

    await page.keyboard.down('Shift');
    await page.keyboard.down('Control');
    await page.keyboard.down('Digit8');
    await page.keyboard.up('Digit8');
    await page.keyboard.up('Control');
    await page.keyboard.up('Shift');
    assert.equal(await visible(page, '#panel'), true);
    const other = await browser.newPage();
    try {
      await other.bringToFront();
      await page.waitForSelector('#panel', { hidden: true });
    } finally {
      await other.close();
      await page.bringToFront();
    }
    await page.keyboard.press('F8');
    assert.match(await text(page, '#keyFeedback'), /自毁按键命中 F8.*仅作提示/);
    assert.equal(await text(page, '#progress'), '0 / 6');
    assert.equal(await visible(page, '#debug'), true);
    assert.match(await text(page, '#debugKey'), /自毁按键命中/);
    await page.keyboard.press('F7');
    await resultCount(page, 1);
    assert.deepEqual(await calls(page), [], 'an available host never enables itself');
  }, { settings: { answerMode: 'manual', answerKey: 'F7', exitKey: 'F8', panelMode: 'hold', panelKey: 'shift+ctrl+8', debugMode: true } });
});

test('manual linked batches ignore repeats and busy presses, apply deepThinking and stop at the remaining count', async () => {
  await practice(async page => {
    assert.equal(await page.$eval('#linked', el => el.checked), false);
    assert.match(await text(page, '#host'), /确认框中确认.*最多 6 题.*可能计费/);
    await page.click('#linked');
    await page.keyboard.press('F8');
    assert.deepEqual(await calls(page), []);
    await page.click('#start');
    assert.deepEqual(await calls(page), []);
    await page.keyboard.down('F8');
    await page.keyboard.down('F8');
    await page.keyboard.up('F8');
    await page.keyboard.press('F8');
    assert.match(await text(page, '#keyFeedback'), /忽略/);
    assert.deepEqual(await calls(page), [[0, false, 2]]);
    await page.evaluate(() => window.finish(1));
    await resultCount(page, 4);
    assert.equal((await calls(page)).length, 4);
    await page.keyboard.press('F8');
    await resultCount(page, 6);
    assert.deepEqual(await calls(page), correct.map((_, i) => [i, false, 2]));
    assert.equal(await text(page, '#correct'), '6');
    assert.equal(await visible(page, '#panel'), false);
    assert.match(await text(page, '#debugDeep'), /deepThinking=false/);
    await page.click('#reset');
    assert.equal(await page.$eval('#linked', el => el.checked), false);
  }, {
    settings: { answerMode: 'manual', answerKey: 'F8', manualAnswerCount: 4, panelMode: 'never', deepThinking: false, debugMode: true },
    responses: ['wait', ...correct.slice(1)],
  });
});

test('linked answers are checked, malformed or missing answers fail without leaking errors or guessing', async () => {
  await practice(async page => {
    await page.click('#linked');
    await page.click('#start');
    await resultCount(page, 6);
    assert.deepEqual(await calls(page), correct.map((_, i) => [i, true, 2]));
    assert.equal(await text(page, '#wrong'), '1');
    assert.equal(await text(page, '#correct'), '2');
    assert.equal(await text(page, '#failed'), '3');
    assert.doesNotMatch(await text(page, 'body'), /NEVER_DISPLAY/);
    await page.click('#marks button:nth-child(2)');
    assert.match(await text(page, '#feedback'), /本题失败/);
    assert.equal(await page.$('#choices .correct'), null);
  }, { settings: { debugMode: true, extra: 'NEVER_DISPLAY' }, responses: [0, 'NEVER_DISPLAY', 2, null, 3, 1] });
});

for (const failure of ['expired', 'unavailable']) {
  test(failure + ' stops linked requests and requires an explicit return to offline practice', async () => {
    await practice(async page => {
      await page.click('#linked');
      await page.click('#start');
      await resultCount(page, 2);
      assert.deepEqual(await calls(page), [[0, true, 2], [1, true, 2]]);
      assert.equal(await text(page, '#failed'), '1');
      assert.match(await text(page, '#message'), /关闭模拟页后重新打开/);
      assert.equal(await page.$eval('#start', el => el.disabled), true);
      await page.click('#linked');
      await page.click('[value=manual]');
      await page.click('#answerKey');
      await page.keyboard.press('F7');
      await setCount(page, 8);
      await page.click('#start');
      await page.keyboard.press('F7');
      await resultCount(page, 6);
      assert.match(await text(page, '#status'), /测试完成/);
      assert.equal((await calls(page)).length, 2);
    }, { responses: [1, failure, 2, 2, 0, 1] });
  });
}

test('reset invalidates a pending host reply and clears the rest of a manual batch', async () => {
  await practice(async page => {
    await page.click('#linked');
    await page.click('#start');
    await page.keyboard.press('F8');
    await page.waitForFunction(() => typeof window.finish === 'function');
    await page.click('#reset');
    await page.evaluate(() => window.finish(1));
    await page.waitForFunction(() => document.getElementById('status').textContent === '准备就绪');
    assert.equal(await text(page, '#progress'), '0 / 6');
    assert.deepEqual(await calls(page), [[0, true, 2]]);
    assert.equal(await page.$eval('#linked', el => el.checked), false);
  }, { settings: { answerMode: 'manual', answerKey: 'F8', manualAnswerCount: 5 }, responses: ['wait'] });
});

test('pointer and keyboard move the panel, reset and resize keep controls reachable at narrow widths', async () => {
  await practice(async page => {
    const box = () => page.$eval('#panel', el => {
      const r = el.getBoundingClientRect();
      return { x: r.left, y: r.top, right: r.right, bottom: r.bottom };
    });
    const start = await box();
    await page.mouse.move(start.x + 90, start.y + 18);
    await page.mouse.down();
    await page.mouse.move(start.x + 270, start.y - 120, { steps: 9 });
    await page.mouse.up();
    const moved = await box();
    assert.ok(moved.x > start.x + 150 && moved.y < start.y - 120);
    await page.setViewport({ width: 1, height: 1 });
    await page.setViewport({ width: 1280, height: 845 });
    assert.deepEqual(await box(), moved);
    await page.focus('#grip');
    await page.keyboard.press('ArrowLeft');
    assert.ok((await box()).x < moved.x);
    await page.setViewport({ width: 320, height: 640 });
    await page.waitForFunction(() => document.getElementById('panel').getBoundingClientRect().right <= innerWidth);
    const small = await box();
    assert.ok(small.x >= 0 && small.y >= 0 && small.bottom <= 640);
    await page.keyboard.press('Home');
    for (const width of [320, 390, 768, 1024, 1366]) {
      await page.setViewport({ width, height: 820 });
      assert.equal(await page.evaluate(() => document.documentElement.scrollWidth <= innerWidth), true);
      assert.equal(await page.$eval('#panel', el => el.classList.contains('floating')), false);
    }
  });
});
