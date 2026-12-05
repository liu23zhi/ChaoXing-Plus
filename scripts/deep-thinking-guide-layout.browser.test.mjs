import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import ts from '@typescript/typescript6';
import puppeteer from 'puppeteer';

test('deep-thinking guide fits desktop and narrow viewports even with a 100px root font', { timeout: 30000 }, async t => {
  const source = await readFile(new URL('../src/runtime/deep-thinking-view.ts', import.meta.url), 'utf8');
  const { outputText } = ts.transpileModule(source, {
    compilerOptions: { target: ts.ScriptTarget.ES2020, module: ts.ModuleKind.CommonJS },
  });
  const browser = await puppeteer.launch({
    executablePath: process.env.CX_BROWSER_EXECUTABLE,
    headless: true,
    args: ['--no-sandbox', '--disable-background-networking'],
  });
  t.after(() => browser.close());
  const page = await browser.newPage();
  await page.setOfflineMode(true);
  await page.setContent('<!doctype html><meta charset="UTF-8"><style>html{font-size:100px}body{font-size:16px;min-width:720px}</style><main>Local layout fixture</main>');
  await page.evaluate(code => {
    const exports = {};
    new Function('exports', code)(exports);
    window.configureCalls = 0;
    const view = exports.mountDeepThinkingDialog({
      open: async () => { window.configureCalls++; return true; },
      dismiss: () => view.destroy(),
    });
  }, outputText);
  const selector = '#cx-deep-thinking-guide';
  for (const [width, height, expectedWidth] of [[1280, 800, 464], [320, 480, 288], [320, 148, 288]]) {
    await page.setViewport({ width, height });
    const layout = await page.evaluate(selector => {
      const shadow = document.querySelector(selector).shadowRoot;
      const dialog = shadow.querySelector('dialog[open]');
      const box = dialog.getBoundingClientRect();
      return {
        rootFont: getComputedStyle(document.documentElement).fontSize,
        width: box.width, top: box.top, bottom: box.bottom, left: box.left, right: box.right,
        padding: getComputedStyle(dialog).paddingTop,
        headingFont: getComputedStyle(shadow.querySelector('h2')).fontSize,
        closeWidth: shadow.querySelector('button.close').getBoundingClientRect().width,
        horizontalOverflow: dialog.scrollWidth > dialog.clientWidth,
        verticalScroll: dialog.scrollHeight > dialog.clientHeight,
      };
    }, selector);
    assert.equal(layout.rootFont, '100px');
    assert.equal(layout.width, expectedWidth, 'guide width must not use the site root font size');
    assert.equal(layout.padding, '24px');
    assert.equal(layout.headingFont, '20.8px');
    assert.equal(layout.closeWidth, 40);
    assert.ok(layout.left >= 16 && layout.right <= width - 16);
    assert.ok(layout.top >= 16 && layout.bottom <= height - 16);
    assert.equal(layout.horizontalOverflow, false);
    assert.equal(layout.verticalScroll, height === 148);
  }
  await page.setViewport({ width: 320, height: 480 });
  await page.click('pierce/button.configure');
  assert.equal(await page.evaluate(() => window.configureCalls), 1);
  await page.keyboard.press('Escape');
  await page.waitForSelector(selector, { hidden: true });
});
