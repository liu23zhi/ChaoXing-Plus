import test, { after, before } from 'node:test';
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { mkdir, readFile, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import puppeteer from 'puppeteer';
import { RENDER_DIAGNOSTICS_EXPRESSION } from '../windows/node-source/diagnostics.mjs';
import { createTestDirectory } from './test-helpers/temp-directory.mjs';
import { diagnosticBrowserArgs } from './test-helpers/local-diagnostic-page.mjs';

const url = new URL('../windows/share-file/parameter-generator.html', import.meta.url);
const safeRoot = process.env.CX_NATIVE_PARAMETER_FIXTURES_DIR || createTestDirectory('native-parameter-ci');
const prefix = 'common.settings.windows-panel-';
const exe = 'C:\\普通窗口\\chaoxing_plus.exe';
const dir = "C:\\Owned-T22-261129\\资料 O'Neil\\";
const fields = ['nativePath', 'dataDir', 'panelEnabled', 'panelCollapsed', 'panelTop', 'panelRight', 'panelWidth', 'panelTheme'];
let browser;

before(async () => {
  await mkdir(safeRoot, { recursive: true });
  browser = await puppeteer.launch({
    headless: true, executablePath: process.env.CX_BROWSER_EXECUTABLE,
    args: diagnosticBrowserArgs
  });
});
after(async () => { await browser?.close(); });

async function inGenerator(callback, suffix = '') {
  const page = await browser.newPage();
  try {
    await page.setRequestInterception(true);
    page.on('request', req => { void (req.url().startsWith('file:') ? req.continue() : req.abort()); });
    await page.goto(url.href + suffix);
    await callback(page);
  } finally { await page.close(); }
}

async function set(page, values) {
  await page.evaluate(values => {
    for (const [id, value] of Object.entries(values)) {
      const el = document.getElementById(id);
      if (typeof value === 'boolean') el.checked = value;
      else el.value = value;
      el.dispatchEvent(new Event('input', { bubbles: true }));
      el.dispatchEvent(new Event('change', { bubbles: true }));
    }
  }, values);
}
async function result(page) {
  return page.evaluate(() => {
    const value = id => document.getElementById(id)?.value || '';
    return { cli: value('cli'), json: value('json'), status: document.getElementById('status')?.textContent || '' };
  });
}

test('only native EXE output exists and query parameters cannot generate anything', async () => {
  await inGenerator(async page => {
    const state = await page.evaluate(fields => ({
      fields: [...document.querySelectorAll('input, select')].map(el => el.id),
      outputs: [...document.querySelectorAll('textarea[readonly]')].map(el => el.id),
      nativePath: document.getElementById('nativePath').value,
      noFormSubmission: document.querySelectorAll('form').length === 0
    }), fields);
    assert.deepEqual(state.fields, fields);
    assert.deepEqual(state.outputs, ['cli', 'json']);
    assert.equal(state.nativePath, '');
    assert.equal(state.noFormSubmission, true);
    const output = await result(page);
    assert.equal(output.cli, '');
    assert.equal(output.json, '');
  }, '?hostType=node&nativePath=C%3A%5Cfake%5Cchaoxing_plus.exe');
});

test('CLI and JSON export the same explicit ordinary settings with pathological native path quoting', async () => {
  await inGenerator(async page => {
    await set(page, { nativePath: exe, dataDir: dir, panelEnabled: true, panelCollapsed: false,
      panelTop: '29', panelRight: '41', panelWidth: '573', panelTheme: 'blue' });
    const out = await result(page);
    assert.ok(out.cli.startsWith('"' + exe + '" --data-dir "'));
    assert.ok(out.cli.includes(dir + '\\"'), 'the path trailing backslash is doubled inside its argument quotes');
    assert.match(out.cli, /--panel --panel-expanded --panel-top 29 --panel-right 41 --panel-width 573 --panel-theme blue$/);
    assert.doesNotMatch(out.cli, /ProcessStartInfo|node\.exe|cmd\.exe|&&|\r|\n/iu);
    assert.deepEqual(JSON.parse(out.json), { dataDir: dir, settings: {
      [prefix + 'enabled']: true, [prefix + 'collapsed']: false, [prefix + 'top']: 29,
      [prefix + 'right']: 41, [prefix + 'width']: 573, [prefix + 'theme']: 'blue'
    } });
    await writeFile(join(safeRoot, 'ordinary-cli.txt'), out.cli, 'utf8');
    await writeFile(join(safeRoot, 'chaoxing-plus.json'), out.json, 'utf8');

    // Only this parser fixture is launched; neither generated text nor its named EXE is run.
    if (process.platform === 'win32') {
      assert.ok(process.env.CX_NATIVE_PARAMETER_PARSER_EXE, 'Windows acceptance requires the owned x86 parsing fixture');
      const r = spawnSync(process.env.CX_NATIVE_PARAMETER_PARSER_EXE,
        [join(safeRoot, 'ordinary-cli.txt'), join(safeRoot, 'chaoxing-plus.json')],
        { encoding: 'utf8', timeout: 15000, windowsHide: true });
      assert.ifError(r.error);
      assert.equal(r.status, 0, r.stderr + r.stdout);
      assert.match(r.stdout, /WIN32_NATIVE_EXPORT_OK/);
      console.log(r.stdout.trim());
    }
  });
});

test('defaults, numeric boundaries and valid UNC/relative directory text remain representable', async () => {
  await inGenerator(async page => {
    await set(page, { nativePath: exe });
    let out = await result(page);
    assert.ok(out.cli);
    assert.deepEqual(JSON.parse(out.json), { dataDir: '.data', settings: {
      [prefix + 'enabled']: true, [prefix + 'collapsed']: true, [prefix + 'top']: 16,
      [prefix + 'right']: 16, [prefix + 'width']: 460, [prefix + 'theme']: 'pink'
    } });
    await set(page, { nativePath: '\\\\owned-fixture\\share\\chaoxing_plus.exe', dataDir: '\\\\owned-fixture\\share\\数据\\',
      panelEnabled: false, panelCollapsed: true, panelTop: '0', panelRight: '10000', panelWidth: '320', panelTheme: 'green' });
    out = await result(page);
    assert.match(out.cli, /--no-panel --panel-collapsed --panel-top 0 --panel-right 10000 --panel-width 320 --panel-theme green$/);
    assert.equal(JSON.parse(out.json).dataDir, '\\\\owned-fixture\\share\\数据\\');
    await set(page, { dataDir: 'owned demo\\子目录', panelWidth: '800' });
    assert.equal(JSON.parse((await result(page)).json).settings[prefix + 'width'], 800);
  });
});

test('invalid executable, path or value clears both previously valid exports', async () => {
  await inGenerator(async page => {
    await set(page, { nativePath: exe });
    assert.ok((await result(page)).cli);
    for (const bad of [
      { nativePath: '.\\chaoxing_plus.exe' }, { nativePath: 'C:chaoxing_plus.exe' },
      { nativePath: 'C:\\Windows\\other.exe' }, { nativePath: '\\\\?\\C:\\App\\chaoxing_plus.exe' },
      { nativePath: '\\\\owned-fixture\\chaoxing_plus.exe' },
      { dataDir: 'C:相对' }, { dataDir: '"quoted"' }, { dataDir: '%HOME%\\temp' },
      { dataDir: '--not-a-directory' }, { dataDir: 'x'.repeat(1024) },
      { dataDir: 'C:\\tmp\\CON.txt' }, { dataDir: 'C:\\tmp.\\data' },
      { dataDir: '\\\\owned-fixture\\pipe\\not-storage' }, { dataDir: '\\\\owned-fixture\\mailslot\\not-storage' },
      { panelTop: '10001' }, { panelWidth: '801' }, { panelWidth: '572.5' }, { panelWidth: '' },
    ]) {
      await set(page, { nativePath: exe, dataDir: '.data', panelTop: '16', panelWidth: '460', ...bad });
      const out = await result(page);
      assert.equal(out.cli, '', JSON.stringify(bad));
      assert.equal(out.json, '', JSON.stringify(bad));
      assert.ok(out.status.length > 0);
      assert.equal(await page.$eval('[data-copy="cli"]', button => button.disabled), true);
      assert.equal(await page.$eval('#downloadJson', button => button.disabled), true);
    }
  });
});

test('explicit copy and JSON download publish only the displayed bytes', async () => {
  await inGenerator(async page => {
    await page.evaluate(() => {
      const observe = { copied: [], filename: '', json: '' };
      window.fixtureExport = observe;
      Object.defineProperty(navigator, 'clipboard', { value: {
        async writeText(text) { observe.copied.push(text); }
      } });
      URL.createObjectURL = blob => {
        void blob.text().then(text => { observe.json = text; });
        return 'blob:owned-offline-export';
      };
      URL.revokeObjectURL = () => {};
      HTMLAnchorElement.prototype.click = function () { observe.filename = this.download; };
    });
    await set(page, { nativePath: exe, dataDir: dir });
    const out = await result(page);
    assert.deepEqual(await page.evaluate(() => window.fixtureExport), { copied: [], filename: '', json: '' });
    await page.click('[data-copy="cli"]');
    await page.click('[data-copy="json"]');
    await page.click('#downloadJson');
    await page.waitForFunction(() => window.fixtureExport.json !== '');
    assert.deepEqual(await page.evaluate(() => window.fixtureExport), {
      copied: [out.cli, out.json], filename: 'chaoxing-plus.json', json: out.json
    });
  });
});

test('generator is a single offline file; input is never stored', async () => {
  const html = await readFile(url, 'utf8');
  assert.doesNotMatch(html, /<script[^>]+src=|<link[^>]+href=|https?:\/\//iu);
  assert.doesNotMatch(html, /localStorage|sessionStorage|indexedDB|XMLHttpRequest|WebSocket|sendBeacon|ProcessStartInfo|child_process/iu);
  await inGenerator(async page => {
    await set(page, { nativePath: exe, dataDir: dir, panelWidth: '573' });
    assert.ok((await result(page)).cli);
    await page.reload();
    assert.equal(await page.$eval('#nativePath', input => input.value), '');
    assert.equal(await page.$eval('#dataDir', input => input.value), '.data');
    assert.equal((await result(page)).cli, '');
  });
});

test('关闭 Windows 面板时页面渲染诊断不采样面板 DOM', async () => {
  const page = await browser.newPage();
  try {
    await page.setContent('<div id="panel-common-work-results" data-chaoxing-plus-theme="pink"></div>');
    const sample = await page.evaluate((expression) => {
      window.__CX_WIN_HOST__ = { getConfig: () => ({ 'common.settings.windows-panel-enabled': false }) };
      return JSON.parse(eval(expression));
    }, RENDER_DIAGNOSTICS_EXPRESSION);
    assert.equal(sample.panelDiagnosticsEnabled, false);
    assert.equal(sample.panelCount, 0);
    assert.equal(sample.topPanel, null);
  } finally { await page.close(); }
});
