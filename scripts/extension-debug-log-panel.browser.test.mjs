import assert from 'node:assert/strict';
import test from 'node:test';
import { join, resolve } from 'node:path';
import puppeteer from 'puppeteer';
import { diagnosticBrowserArgs, openDiagnosticPage } from './test-helpers/local-diagnostic-page.mjs';
import { createTestDirectory } from './test-helpers/temp-directory.mjs';

const key = 'cx.new.study.enableDebugLogPanel';
const attribute = 'data-chaoxing-plus-shared-cx-new-study-enableDebugLogPanel';
const panel = '#chaoxing-plus-debug-log-panel';

test('built MV3 log window defaults to off and follows only the extension preference', { timeout: 120_000 }, async t => {
  const browser = await puppeteer.launch({
    headless: true, pipe: true, executablePath: process.env.CX_BROWSER_EXECUTABLE,
    enableExtensions: true, signal: t.signal,
    userDataDir: join(createTestDirectory('extension-log-window'), 'profile'),
    args: [...diagnosticBrowserArgs,
      ...(process.platform === 'linux' && process.getuid?.() === 0 ? ['--no-sandbox'] : [])]
  });
  t.after(() => browser.close());

  const { id } = await browser.installExtension(resolve(process.env.CX_LOG_PANEL_DIST || 'dist'));
  const settings = await browser.newPage();
  await settings.goto('chrome-extension://' + id + '/popup.html');
  const page = await openDiagnosticPage(browser);
  const workPanel = '#panel-common-work-results';
  const answerTab = workPanel + ' [data-cx-panel-tab="answer"]';
  const studyTab = workPanel + ' [data-cx-panel-tab="study"]';
  const logSwitch = workPanel + ' [data-cx-panel-tab-panel="study"] button[title^="开启后在页面右下角显示调试日志窗口"]';
  const snapshot = async () => {
    await page.waitForSelector(workPanel);
    return await page.$(panel) !== null;
  };
  assert.equal(await snapshot(), false, 'fresh profile: the log window is absent');

  // Simulate a prior build's origin mirror with no setting in this extension profile.
  await page.evaluateOnNewDocument((name, mirror) => {
    localStorage.setItem(name, 'true');
    const seed = () => document.documentElement.setAttribute(mirror, 'true');
    if (document.documentElement) seed();
    else document.addEventListener('DOMContentLoaded', seed, { once: true });
  }, key, attribute);
  await page.reload({ waitUntil: 'domcontentloaded' });
  assert.equal(await snapshot(), false, 'missing extension setting: legacy origin state cannot turn on the log window');

  await settings.evaluate(name => chrome.storage.local.set({ [name]: 'false' }), key);
  await page.reload({ waitUntil: 'domcontentloaded' });
  assert.equal(await snapshot(), false, 'non-boolean extension value does not turn on the log window');

  await page.bringToFront();
  await page.click(answerTab);
  await page.waitForSelector(workPanel + ' [data-cx-panel-tab="agreement"][aria-selected="true"]');
  assert.equal(await page.$(workPanel + ' [data-cx-panel-tab-panel="answer"] button'), null);
  // This profile has no agreement receipt. The local log switch is also
  // available in study settings independently of the protected answer tab.
  await page.click(studyTab);
  assert.match(await page.$eval(logSwitch, button => button.textContent), /已关闭/u);
  await page.click(logSwitch);
  await page.waitForSelector(panel, { visible: true });
  await settings.waitForFunction(async name => (await chrome.storage.local.get(name))[name] === true, {}, key);

  await page.reload({ waitUntil: 'domcontentloaded' });
  await page.waitForSelector(panel, { visible: true });
  await page.click(studyTab);
  assert.match(await page.$eval(logSwitch, button => button.textContent), /已开启/u);
  await page.click(logSwitch);
  await page.waitForSelector(panel, { hidden: true });
  await settings.waitForFunction(async name => (await chrome.storage.local.get(name))[name] === false, {}, key);
  await page.reload({ waitUntil: 'domcontentloaded' });
  assert.equal(await snapshot(), false, 'explicit off stays off after reload');
});
