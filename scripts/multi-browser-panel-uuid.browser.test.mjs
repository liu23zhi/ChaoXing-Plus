import test from 'node:test';
import assert from 'node:assert/strict';
import { existsSync } from 'node:fs';
import { readFile } from 'node:fs/promises';
import { resolve } from 'node:path';
import { resolveTestPath } from './test-helpers/temp-directory.mjs';

const root = resolveTestPath('.');
const WINDOWS_BUNDLE = resolve(root, 'dist-windows/chaoxing-plus.windows.js');
const BOOTSTRAP = resolve(root, 'windows/share-file/windows-bootstrap.js');
const PANEL = '#panel-common-work-results';
const BROWSER_UUID = '22222222-3333-4444-8555-666666666666';

async function openMultiBrowserPanel(executablePath, { ordinaryNative = true } = {}) {
  const { default: puppeteer } = await import('puppeteer-core');
  const browser = await puppeteer.launch({
    headless: true,
    executablePath,
    protocolTimeout: 30000,
    args: ['--no-first-run', '--no-default-browser-check', '--no-proxy-server', '--disable-background-networking']
  });
  const context = await browser.createBrowserContext();
  const page = await context.newPage();
  page.setDefaultTimeout(20000);
  await page.setViewport({ width: 1100, height: 900, deviceScaleFactor: 1 });
  await page.setRequestInterception(true);
  page.on('request', request => {
    if (request.isNavigationRequest()) {
      void request.respond({
        status: 200,
        contentType: 'text/html; charset=utf-8',
        body: '<!doctype html><html><head><title>模拟考试页</title></head><body><main>模拟考试页面</main></body></html>'
      });
      return;
    }
    void request.abort();
  });
  await page.goto('https://a.chaoxing.com/exam-ans/exam/list');
  await page.evaluate(() => { localStorage.clear(); });
  const bootstrap = await readFile(BOOTSTRAP, 'utf8');
  const bundle = await readFile(WINDOWS_BUNDLE, 'utf8');
  await page.evaluate(({ bootstrap, config, browserUuid, ordinaryNative }) => {
    window.__CX_WIN_INSTANCE__ = 'multi-browser-panel-uuid';
    window.__CX_WIN_CONFIG_JSON__ = config;
    window.__CXPLUS_ORDINARY_NATIVE__ = ordinaryNative;
    (0, eval)(bootstrap);
    // The browser-local instance key is what the host injects into each
    // temporary browser profile. Keep it visible to runtimeStore for this fixture.
    localStorage.setItem('common.settings.device-instance', JSON.stringify(browserUuid));
  }, {
    bootstrap,
    browserUuid: BROWSER_UUID,
    ordinaryNative,
    config: {
      'common.settings.extension-enabled': true,
      'common.settings.windows-panel-enabled': true,
      'common.settings.windows-no-disk-write': false,
      // Even a previously saved expanded preference must not beat the
      // multi-browser default: each fresh browser window starts collapsed.
      'common.settings.windows-panel-collapsed': false
    }
  });
  await page.addScriptTag({ content: bundle });
  await page.waitForSelector(`${PANEL} [data-cx-exam-assistant]`, { timeout: 20000 });
  return { browser, page };
}

test('multi-browser floating panel title shows its browser UUID and starts collapsed', {
  timeout: 120000
}, async t => {
  if (!existsSync(WINDOWS_BUNDLE)) return t.skip('dist-windows 未构建（先 npm run build:windows）');
  const executablePath = process.env.CX_BROWSER_EXECUTABLE;
  if (!executablePath) return t.skip('未设置 CX_BROWSER_EXECUTABLE');
  const { browser, page } = await openMultiBrowserPanel(executablePath);
  t.after(async () => { await browser.close(); });
  const state = await page.evaluate((selector, uuid) => {
    const root = document.querySelector(selector);
    const title = root.querySelector('[data-cx-panel-title="true"]');
    const identity = title?.querySelector('[data-cx-panel-browser-uuid="true"]');
    const body = root.querySelector('[data-cx-exam-assistant]');
    const hint = title?.parentElement ? Array.from(title.parentElement.children).find(node => node !== title) : undefined;
    return {
      title: title?.textContent ?? '',
      browserUuid: identity?.textContent ?? '',
      collapsedHint: hint?.textContent ?? '',
      bodyVisible: Boolean(body && body.getClientRects().length),
      configText: root.textContent || '',
      activeFlag: window.__CXPLUS_ORDINARY_NATIVE__ === true
    };
  }, PANEL, BROWSER_UUID);
  assert.equal(state.activeFlag, true);
  assert.equal(state.title, `超星学习助手浏览器 UUID：${BROWSER_UUID}`);
  assert.equal(state.browserUuid, `浏览器 UUID：${BROWSER_UUID}`);
  assert.equal(state.collapsedHint, '点击展开 · 可拖动');
  assert.equal(state.bodyVisible, false, '新多浏览器页面必须默认折叠，即使配置里有旧的展开偏好');
  assert.match(state.configText, /考试答题助手/);
  for (const removed of ['题库配置', '题库状态', '暂停答题', '继续答题', '清空结果', '答题设置']) {
    assert.equal(state.configText.includes(removed), false, `多浏览器页面不应显示 ${removed}`);
  }
});
