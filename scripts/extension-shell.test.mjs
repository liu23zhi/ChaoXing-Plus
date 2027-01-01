import test, { before, after } from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { readFile } from 'node:fs/promises';
import { resolve } from 'node:path';
import { extensionArchive } from './build/extension-archive.mjs';

const buildScriptPath = resolve(process.cwd(), 'build.mjs');
const packageJsonPath = resolve(process.cwd(), 'package.json');
const packageLockPath = resolve(process.cwd(), 'package-lock.json');
const popupHtmlPath = resolve(process.cwd(), 'src', 'popup.html');
const popupJsPath = resolve(process.cwd(), 'src', 'popup.js');
const entryScriptPath = resolve(process.cwd(), 'src', 'extension-entry.js');
const browserRequire = createRequire(resolve(process.env.CX_BROWSER_DEPENDENCIES ?? '.', 'package.json'));
const puppeteer = browserRequire('puppeteer');
let browser;

before(async () => {
  // Keep the two Chromium layout checks from launching competing browser
  // processes when the whole test suite is running with limited concurrency.
  browser = await puppeteer.launch({
    headless: true,
    executablePath: process.env.CX_BROWSER_EXECUTABLE,
    args: process.platform === 'linux' && process.getuid?.() === 0 ? ['--no-sandbox', '--disable-setuid-sandbox'] : []
  });
});

after(async () => {
  await browser?.close();
});

const expectedDescription = '给超星网站使用的自动学习与自动搜题扩展。';
const expectedHomepage = 'https://www.chaoxing.com/';
const expectedPopupDescription = '在支持的超星页面使用学习工具。';
const expectedExtensionEnabledKey = 'common.settings.extension-enabled';

test('build script declares extension icons, popup, and updated description', async () => {
  const source = await readFile(buildScriptPath, 'utf8');

  assert.equal(source.includes("description: '给超星网站使用的自动学习与自动搜题扩展。'"), true);
  assert.equal(source.includes("default_popup: 'popup.html'"), true);
  assert.equal(source.includes("'512': 'icon_512X512.png'"), true);
});

test('browser ZIP uses the built manifest version and contains the exact extension output', async () => {
  const dist = resolve(process.cwd(), 'dist');
  const manifest = JSON.parse(await readFile(resolve(dist, 'manifest.json'), 'utf8'));
  assert.equal(typeof manifest.version, 'string');
  assert.match(manifest.version, /^\d+(?:\.\d+){1,3}$/u);
  const archive = await readFile(resolve(process.cwd(), 'chaoxing-plus-' + manifest.version + '.zip'));
  assert.ok(archive.equals(extensionArchive(dist)), 'browser ZIP and dist must come from the same build');
});

test('the independent Windows package version stays in sync with its lock file', async () => {
  const packageJson = JSON.parse(await readFile(packageJsonPath, 'utf8'));
  const packageLock = JSON.parse(await readFile(packageLockPath, 'utf8'));
  assert.match(packageJson.version, /^\d+\.\d+\.\d+$/u);
  assert.equal(packageLock.version, packageJson.version);
  assert.equal(packageLock.packages[''].version, packageJson.version);
});

test('popup page introduces the extension for Chaoxing users', async () => {
  const source = await readFile(popupHtmlPath, 'utf8');

  assert.equal(source.includes('<title>超星学习助手</title>'), true);
  assert.equal(source.includes('<h1 class="title">超星学习助手</h1>'), true);
  assert.equal(source.includes(expectedPopupDescription), true);
  assert.equal(source.includes('打开超星官网'), true);
  // 优化前的文案不允许回归
  assert.equal(source.includes('这是一个给 chaoxing.com 官方站点使用的自动学习 / 自动搜题扩展。'), false);
  assert.equal(source.includes('打开 chaoxing.com 官网'), false);
});

test('popup page ships an enable and disable switch for the whole extension', async () => {
  const source = await readFile(popupHtmlPath, 'utf8');

  const control = source.match(/<input id="extension-enabled"[^>]+>/u)?.[0];
  assert.ok(control);
  assert.match(control, /type="checkbox".*role="switch".*\bdisabled\b/u);
  assert.doesNotMatch(control, /\bchecked\b/u);
  assert.match(source, /id="extension-title">启用扩展</u);
  assert.match(source, /id="extension-enabled-state" role="status"[^>]+>正在加载扩展设置…/u);
  assert.match(source, /仅控制学习工具。切换会刷新超星页面，不影响协议和诊断。/u);
});

test('popup uses a responsive safe-area-aware layout on narrow screens', async () => {
  const source = await readFile(popupHtmlPath, 'utf8');

  assert.equal(source.includes('box-sizing: border-box;'), true);
  assert.match(source, /@media\s*\(max-width:\s*480px\)/);
  assert.equal(source.includes('width: 440px;'), true);
  assert.doesNotMatch(source, /max-height:\s*\d+dvh/u, 'avoid viewport-dependent height during toolbar sizing');
  assert.equal(source.includes('min-height: 100svh;'), false);
  assert.equal(source.includes('env(safe-area-inset-top)'), true);
  assert.equal(source.includes('env(safe-area-inset-bottom)'), true);
  assert.equal(source.includes('width: 100%;'), true);
  assert.equal(source.includes('display: block;'), true);
});

test('popup renders desktop width and mobile natural-height constraints in Chromium', { timeout: 20000 }, async () => {
  const source = await readFile(popupHtmlPath, 'utf8');
  const page = await browser.newPage();

  try {
    page.setDefaultTimeout(6000);
    const html = source.replace(/\s*<script type="module" src="\.\/popup\.js"><\/script>/u, '');

    await page.setViewport({ width: 1200, height: 800 });
    await page.setContent(html);
    const desktopLayout = await page.evaluate(() => ({
      bodyWidth: document.body.getBoundingClientRect().width,
      cardWidth: document.querySelector('.card')?.getBoundingClientRect().width,
      overflowY: getComputedStyle(document.body).overflowY
    }));
    assert.equal(desktopLayout.bodyWidth, 440);
    assert.equal(desktopLayout.cardWidth, 400);
    assert.equal(desktopLayout.overflowY, 'visible');

    await page.setViewport({ width: 390, height: 400 });
    await page.setContent(html);
    await page.$eval('.card', (card) => {
      card.append(document.createElement('div'), document.createElement('div'), document.createElement('div'), document.createElement('div'), document.createElement('div'), document.createElement('div'), document.createElement('div'), document.createElement('div'));
      card.querySelectorAll('div').forEach((item) => { item.textContent = '移动端溢出测试内容'; });
    });
    const shortMobileLayout = await page.evaluate(() => ({
      bodyWidth: document.body.getBoundingClientRect().width,
      clientHeight: document.documentElement.clientHeight,
      scrollHeight: document.documentElement.scrollHeight,
      overflowY: getComputedStyle(document.body).overflowY
    }));
    assert.equal(shortMobileLayout.bodyWidth, 390);
    assert.ok(shortMobileLayout.scrollHeight > shortMobileLayout.clientHeight);
    assert.equal(shortMobileLayout.overflowY, 'visible');
    assert.ok(await page.evaluate(() => {
      window.scrollTo(0, document.documentElement.scrollHeight);
      return document.querySelector('#open-chaoxing').getBoundingClientRect().bottom <= innerHeight;
    }), 'the document can scroll to the last control on short screens');

    await page.setViewport({ width: 390, height: 1200 });
    await page.setContent(html);
    const tallMobileLayout = await page.evaluate(() => ({
      clientHeight: document.body.clientHeight,
      scrollHeight: document.body.scrollHeight,
      maxHeight: getComputedStyle(document.body).maxHeight
    }));
    assert.ok(tallMobileLayout.clientHeight < 600);
    assert.equal(tallMobileLayout.scrollHeight, tallMobileLayout.clientHeight);
    assert.equal(tallMobileLayout.maxHeight, 'none');
  } finally {
    await page.close();
  }
});

test('popup keeps usable controls inside the extra-narrow popup viewport', { timeout: 20000 }, async () => {
  const source = await readFile(popupHtmlPath, 'utf8');
  const page = await browser.newPage();

  try {
    const html = source.replace(/\s*<script type="module" src="\.\/popup\.js"><\/script>/u, '');

    await page.setViewport({ width: 150, height: 800 });
    await page.setContent(html);
    const layout = await page.evaluate(() => {
      const body = document.body.getBoundingClientRect();
      const copy = document.querySelector('.switch-copy').getBoundingClientRect();
      const label = document.querySelector('.switch-label').getBoundingClientRect();
      const state = document.querySelector('.switch-state').getBoundingClientRect();
      const track = document.querySelector('.switch').getBoundingClientRect();
      return {
        bodyWidth: body.width, clientWidth: innerWidth, scrollWidth: document.documentElement.scrollWidth,
        copyWidth: copy.width, switchWidth: track.width, switchRight: track.right,
        labelHeight: label.height, stateHeight: state.height
      };
    });

    assert.equal(layout.bodyWidth, layout.clientWidth);
    assert.ok(layout.scrollWidth <= layout.clientWidth, 'no horizontal clipping even at 150 CSS px');
    assert.ok(layout.copyWidth >= 56 && layout.labelHeight > 0 && layout.labelHeight <= 21 && layout.stateHeight > 0,
      'a narrow layout must wrap the switch below its label instead of stacking individual characters');
    assert.ok(layout.switchWidth >= 44 && layout.switchRight <= layout.clientWidth);
  } finally {
    await page.close();
  }
});

test('popup switch persists the shared extension-enabled key that gates the content script', async () => {
  const popupSource = await readFile(popupJsPath, 'utf8');
  const entrySource = await readFile(entryScriptPath, 'utf8');

  const popupKey = popupSource.match(/const extensionEnabledKey = '([^']+)'/)?.[1];
  const entryKey = entrySource.match(/const extensionEnabledKey = '([^']+)'/)?.[1];

  assert.equal(popupKey, expectedExtensionEnabledKey);
  assert.equal(entryKey, popupKey);
  assert.match(popupSource, /bindPreference\('extension-enabled', extensionEnabledKey,/u);
  // Actual packaged runtime read, save, default, retry and old-storage checks
  // live in extension-popup-ui.browser.test.mjs (required hosted Chromium).
});

test('popup script opens the Chaoxing homepage', async () => {
  const source = await readFile(popupJsPath, 'utf8');

  assert.equal(source.includes(expectedHomepage), true);
  assert.equal(source.includes('chrome.tabs.create'), true);
});
