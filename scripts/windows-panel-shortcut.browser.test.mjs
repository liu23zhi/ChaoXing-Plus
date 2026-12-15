import test from 'node:test';
import assert from 'node:assert/strict';
import { createRequire } from 'node:module';
import { readFile } from 'node:fs/promises';
import { resolve } from 'node:path';

test('Windows panel follows real Chromium key events in a local practice page', {
  skip: process.platform !== 'win32' && !process.env.CX_BROWSER_EXECUTABLE,
  timeout: 45_000,
}, async () => {
  const requireBrowser = createRequire(resolve(process.env.CX_BROWSER_DEPENDENCIES || '.', 'package.json'));
  const puppeteer = requireBrowser('puppeteer');
  const bootstrap = await readFile(resolve(process.env.CX_NATIVE_PANEL_BOOTSTRAP ||
    'windows/share-file/windows-bootstrap.js'), 'utf8');
  const browser = await puppeteer.launch({
    executablePath: process.env.CX_BROWSER_EXECUTABLE,
    headless: true,
    args: ['--disable-background-networking', '--no-first-run', '--no-default-browser-check',
      '--host-resolver-rules=MAP * ~NOTFOUND'],
  });
  try {
    const page = await browser.newPage();
    await page.setRequestInterception(true);
    page.on('request', request => {
      if (request.url().startsWith('data:')) void request.continue();
      else void request.abort();
    });
    await page.goto('data:text/html;charset=utf-8,' + encodeURIComponent(
      '<!doctype html><title>Local keyboard fixture</title><button>Keyboard focus</button>' +
      '<div id="panel-keyboard-fixture">Local test panel</div>'));
    await page.evaluate(() => {
      window.__CX_WIN_INSTANCE__ = 'local-panel-fixture';
      window.__CX_WIN_CONFIG_JSON__ = {
        'common.settings.extension-enabled': true,
        'script.ui.panelMode': 'hold',
        'script.ui.panelShortcut': 'Ctrl+Alt+H',
      };
      window.keyboardFixture = [];
      window.addEventListener('keydown', e => {
        window.keyboardFixture.push({ code: e.code, trusted: e.isTrusted });
      }, true);
    });
    await page.addScriptTag({ content: bootstrap });
    await page.focus('button');
    const shown = () => page.$eval('#panel-keyboard-fixture', el => getComputedStyle(el).display !== 'none');
    assert.equal(await shown(), false);

    // Check both event orders without leaving the focused local document.
    await page.keyboard.down('ControlLeft');
    await page.keyboard.down('AltLeft');
    await page.keyboard.down('KeyH');
    assert.equal(await shown(), true);
    await page.keyboard.up('KeyH');
    assert.equal(await shown(), false);
    await page.keyboard.up('AltLeft');
    await page.keyboard.up('ControlLeft');

    await page.keyboard.down('KeyH');
    await page.keyboard.down('ControlRight');
    assert.equal(await shown(), false);
    await page.keyboard.down('AltRight');
    assert.equal(await shown(), true);
    await page.keyboard.up('ControlRight');
    assert.equal(await shown(), false);
    await page.keyboard.up('AltRight');
    await page.keyboard.up('KeyH');
    assert.deepEqual(await page.evaluate(() => window.keyboardFixture.slice(-3)), [
      { code: 'KeyH', trusted: true }, { code: 'ControlRight', trusted: true }, { code: 'AltRight', trusted: true },
    ]);

    // Page-created synthetic events do not control the panel.
    await page.evaluate(() => window.dispatchEvent(new KeyboardEvent('keydown', {
      key: 'h', code: 'KeyH', ctrlKey: true, altKey: true,
    })));
    assert.equal(await shown(), false);

    await page.evaluate(() => window.__CX_WIN_ON_CONFIG__({
      kind: 'config', values: { 'script.ui.panelShortcut': 'Ctrl+Shift+A' },
    }));
    let cases = 0;
    for (const ctrl of ['ControlLeft', 'ControlRight']) {
      for (const shift of ['ShiftLeft', 'ShiftRight']) {
        for (const keys of [
          [ctrl, shift, 'KeyA'], [shift, ctrl, 'KeyA'],
          [ctrl, 'KeyA', shift], [shift, 'KeyA', ctrl],
          ['KeyA', ctrl, shift], ['KeyA', shift, ctrl],
        ]) {
          await page.keyboard.down(keys[0]);
          await page.keyboard.down(keys[1]);
          assert.equal(await shown(), false, 'an incomplete chord must stay inactive');
          await page.keyboard.down(keys[2]);
          assert.equal(await shown(), true, 'press order ' + keys.join(', '));
          await page.keyboard.down('KeyA'); // OS repeat
          assert.equal(await shown(), true);
          await page.keyboard.up(keys[0]);
          assert.equal(await shown(), false, 'release ' + keys[0]);
          await page.keyboard.up(keys[1]);
          await page.keyboard.up(keys[2]);
          cases++;
        }
      }
    }
    assert.equal(cases, 24);
    const trustedCount = await page.evaluate(() => window.keyboardFixture.slice(-96).filter(item => item.trusted).length);
    assert.equal(trustedCount, 96, 'four real keydowns per chord, including the repeat');
  } finally {
    await browser.close();
  }
});
