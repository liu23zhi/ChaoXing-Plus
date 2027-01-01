import test, { after, before } from 'node:test';
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { mkdir, readFile, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import puppeteer from 'puppeteer';
import { createTestDirectory } from './test-helpers/temp-directory.mjs';
import { diagnosticBrowserArgs } from './test-helpers/local-diagnostic-page.mjs';

const url = new URL('../windows/share-file/parameter-generator.html', import.meta.url);
const safeRoot = process.env.CX_NATIVE_PARAMETER_FIXTURES_DIR || createTestDirectory('native-parameter-ci');
const prefix = 'common.settings.windows-panel-';
const exe = 'C:\\普通窗口\\chaoxing_plus.exe';
const dir = "C:\\Owned-T22-261129\\资料 O'Neil\\";
const defaultDir = 'chaoxing_plus_data';
const fields = ['nativePath', 'dataDir', 'panelEnabled', 'panelCollapsed', 'panelTop', 'panelRight', 'panelWidth', 'panelTheme',
  'extensionEnabled', 'answerThreads', 'enableAnswer', 'enableAIFallbackAnswer', 'useAsyncTikuSearch',
  'aiFallbackFailureAction', 'enableLocalQuestionCache'];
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
      fields: [...document.querySelectorAll('input:not([type=file]), select')].map(el => el.id),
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

test('the EXE-relative default, local absolute and working-directory relative settings round-trip', async () => {
  await inGenerator(async page => {
    await set(page, { answerThreads: '2' });
    assert.equal(JSON.parse((await result(page)).json).dataDir, defaultDir);
    await set(page, { nativePath: exe, answerThreads: '' });
    let out = await result(page);
    assert.match(out.cli, /--data-dir "chaoxing_plus_data"/u);
    assert.match(await page.$eval('#dataDirHelp', el => el.textContent), /chaoxing_plus_data.*EXE 同级.*启动时的工作目录/);
    assert.deepEqual(JSON.parse(out.json), { dataDir: defaultDir, settings: {
      [prefix + 'enabled']: true, [prefix + 'collapsed']: true, [prefix + 'top']: 16,
      [prefix + 'right']: 16, [prefix + 'width']: 460, [prefix + 'theme']: 'pink'
    } });
    await set(page, { nativePath: '\\\\owned-fixture\\share\\chaoxing_plus.exe' });
    out = await result(page);
    assert.equal(out.cli + out.json, '');
    assert.match(out.status, /EXE 位于网络共享目录.*本机数据目录/);
    await set(page, { dataDir: 'D:\\数据\\',
      panelEnabled: false, panelCollapsed: true, panelTop: '0', panelRight: '10000', panelWidth: '320', panelTheme: 'green' });
    out = await result(page);
    assert.match(out.cli, /--no-panel --panel-collapsed --panel-top 0 --panel-right 10000 --panel-width 320 --panel-theme green$/);
    assert.equal(JSON.parse(out.json).dataDir, 'D:\\数据\\');
    await set(page, { nativePath: exe, dataDir: '.data' });
    assert.equal(JSON.parse((await result(page)).json).dataDir, '.data');
    await set(page, { dataDir: 'owned demo\\子目录', panelWidth: '800' });
    assert.equal(JSON.parse((await result(page)).json).settings[prefix + 'width'], 800);
    assert.equal(JSON.parse((await result(page)).json).dataDir, 'owned demo\\子目录');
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
      { dataDir: '\\\\owned-fixture\\share\\数据' }, { dataDir: '//owned-fixture/share/data' },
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
    assert.equal(await page.$eval('#dataDir', input => input.value), defaultDir);
    assert.equal((await result(page)).cli, '');
  });
});

const providerFixture = new URL('./fixtures/ordinary-native-preset-v1.json', import.meta.url);
const readProvider = () => readFile(providerFixture, 'utf8');
const presetStatus = page => page.$eval('#presetStatus', el => el.textContent);
const selectPreset = async (page, path, status) => {
  const input = await page.$('#presetFile');
  assert.ok(input, 'the offline generator needs a user-selected preset file input');
  await input.uploadFile(path);
  await page.waitForFunction(() => /^(已读取|未载入)/u.test(document.getElementById('presetStatus').textContent));
  assert.ok((await presetStatus(page)).startsWith(status), await presetStatus(page));
};

test('v2 ordinary preferences are editable JSON-only, with v1 import restoring an inherited state', async () => {
  const v1 = JSON.parse(await readProvider());
  const prefs = {
    'common.settings.extension-enabled': false,
    'common.settings.windows-answer-threads': 2,
    'cx.new.study.enableAnswer': false,
    'cx.new.study.enableAIFallbackAnswer': true,
    'cx.new.study.useAsyncTikuSearch': false,
    'cx.new.study.aiFallbackFailureAction': 'skip',
    'cx.new.study.enableLocalQuestionCache': false,
  };
  const v2 = { ...v1, schema: 'ordinary-native-options/v2', config: {
    ...v1.config, settings: { ...v1.config.settings, ...prefs }
  } };
  const oldFile = join(safeRoot, 'prefs-v1.json');
  const newFile = join(safeRoot, 'prefs-v2.json');
  const invalidFile = join(safeRoot, 'prefs-invalid.json');
  await writeFile(oldFile, JSON.stringify(v1));
  await writeFile(newFile, JSON.stringify(v2));
  await inGenerator(async page => {
    await selectPreset(page, newFile, '已读取');
    assert.deepEqual(JSON.parse(await page.$eval('#presetConfig', el => el.textContent)), v2.config);
    assert.equal(await page.$eval('#extensionEnabled', el => el.value), '');
    assert.equal((await result(page)).json, '', 'file selection does not apply any change');
    await page.click('#applyPreset');
    assert.equal(await page.$eval('#nativePath', el => el.value), '');
    const applied = await result(page);
    assert.deepEqual(JSON.parse(applied.json), v2.config, 'JSON-only settings do not require the EXE path');
    assert.equal(applied.cli, '');
    assert.match(await page.$eval('#cliAvailability', el => el.textContent), /仅支持 JSON/u);
    assert.equal(await page.$eval('[data-copy="cli"]', el => el.disabled), true);
    assert.equal(await page.$eval('[data-copy="json"]', el => el.disabled), false);
    assert.equal(await page.$eval('#downloadJson', el => el.disabled), false);
    await set(page, { nativePath: exe, answerThreads: '4', enableAIFallbackAnswer: '' });
    const edited = await result(page);
    assert.equal(edited.cli, '');
    const settings = JSON.parse(edited.json).settings;
    assert.equal(settings['common.settings.windows-answer-threads'], 4);
    assert.equal(Object.hasOwn(settings, 'cx.new.study.enableAIFallbackAnswer'), false);
    assert.equal(settings['common.settings.extension-enabled'], false);

    for (const invalid of [
      { ...v2, schema: v1.schema },
      { ...v2, config: v1.config },
      JSON.stringify(v2).replace('"common.settings.windows-answer-threads":2', '"common.settings.windows-answer-threads":2.0'),
      JSON.stringify(v2).replace('"common.settings.windows-answer-threads":2', '"common.settings.windows-answer-threads":5'),
      JSON.stringify(v2).replace('"common.settings.extension-enabled":false', '"common.settings.extension-enabled":null'),
      JSON.stringify(v2).replace('"common.settings.extension-enabled":false', '"common.settings.extension-enabled":false,"common.settings.extension-enabled":true'),
      JSON.stringify(v2).replace('"cx.new.study.aiFallbackFailureAction":"skip"', '"cx.new.study.aiFallbackFailureAction":"other"'),
      { ...v2, config: { ...v2.config, settings: { ...v2.config.settings, unknown: true } } },
    ]) {
      await writeFile(invalidFile, typeof invalid === 'string' ? invalid : JSON.stringify(invalid));
      await selectPreset(page, invalidFile, '未载入');
      assert.equal(await page.$eval('#applyPreset', el => el.disabled), true);
      assert.deepEqual(await result(page), edited, 'invalid preset does not change applied options');
    }
    await selectPreset(page, oldFile, '已读取');
    assert.deepEqual(await result(page), edited, 'v1 preview does not reset applied v2 settings');
    await page.click('#applyPreset');
    const restored = await result(page);
    assert.deepEqual(JSON.parse(restored.json), v1.config);
    assert.match(restored.cli, /--data-dir/u);
    await set(page, { enableAnswer: 'true' });
    assert.equal((await result(page)).cli, '');
    await page.$eval('#advancedSettings', el => { el.open = true; });
    await page.click('#clearAdvanced');
    assert.deepEqual(await result(page), restored);
  });
});

test('provider preset: preview and note are read-only; explicit use exports only the native config', async () => {
  const source = await readProvider();
  const preset = JSON.parse(source);
  const own = join(safeRoot, 'provider');
  await mkdir(own, { recursive: true });
  const file = join(own, 'ordinary-native-preset.json');
  await writeFile(file, source, 'utf8');
  await inGenerator(async page => {
    const attempted = [];
    page.on('request', req => { if (!req.url().startsWith('file:')) attempted.push(req.url()); });
    await selectPreset(page, file, '已读取');
    assert.equal(await page.$eval('#nativePath', el => el.value), '');
    assert.equal(await page.$eval('#dataDir', el => el.value), defaultDir);
    assert.equal((await result(page)).json, '', 'selecting a file is only a preview');
    assert.deepEqual(JSON.parse(await page.$eval('#presetConfig', el => el.textContent)), preset.config);
    assert.equal(await page.$eval('#presetNote', el => el.textContent), preset.note);
    assert.equal(await page.$('#presetNote em'), null, 'provider note is text, not markup');
    await page.evaluate(() => {
      const tally = window.presetSideEffects = [];
      window.open = () => { tally.push('open'); };
      Object.defineProperty(navigator, 'clipboard', { value: { writeText: () => { tally.push('clipboard'); } } });
      HTMLAnchorElement.prototype.click = () => { tally.push('download'); };
    });
    await set(page, { nativePath: exe });
    assert.equal(JSON.parse((await result(page)).json).dataDir, defaultDir);
    await page.click('#applyPreset');
    const output = await result(page);
    assert.equal(await page.$eval('#nativePath', el => el.value), exe, 'the provider never supplies or replaces the local executable');
    assert.deepEqual(JSON.parse(output.json), preset.config);
    assert.match(output.cli, /--no-panel --panel-collapsed --panel-top 0 --panel-right 10000 --panel-width 800 --panel-theme blue$/);
    assert.doesNotMatch(output.cli + output.json, /普通原生预置|ordinary-native-options|说明是纯文本|<em>|"note"/u);
    assert.deepEqual(await page.evaluate(() => window.presetSideEffects), []);
    assert.deepEqual(attempted, []);
    const cliFile = join(own, 'ordinary-cli.txt');
    const jsonFile = join(own, 'chaoxing-plus.json');
    await writeFile(cliFile, output.cli, 'utf8');
    await writeFile(jsonFile, output.json, 'utf8');
    if (process.platform === 'win32') {
      assert.ok(process.env.CX_NATIVE_PARAMETER_PARSER_EXE, 'Windows acceptance requires the owned x86 parser');
      const r = spawnSync(process.env.CX_NATIVE_PARAMETER_PARSER_EXE, [cliFile, jsonFile, '--ordinary-preset'],
        { encoding: 'utf8', timeout: 15000, windowsHide: true });
      assert.ifError(r.error);
      assert.equal(r.status, 0, r.stderr + r.stdout);
      assert.match(r.stdout, /WIN32_ORDINARY_PRESET_OK/);
      console.log(r.stdout.trim());
    }
    await page.reload();
    assert.equal(await page.$eval('#presetConfig', el => el.textContent), '');
    assert.equal(await page.$eval('#applyPreset', el => el.disabled), true);
    assert.equal(await page.$eval('#dataDir', el => el.value), defaultDir);
  });
});

test('provider preset: invalid files clear only preview and cannot alter the form or native output', async () => {
  const source = await readProvider();
  const preset = JSON.parse(source);
  const file = join(safeRoot, 'invalid-provider.json');
  const good = join(safeRoot, 'valid-provider.json');
  await writeFile(good, source, 'utf8');
  await inGenerator(async page => {
    await set(page, { nativePath: exe, dataDir: dir, panelWidth: '573' });
    const original = await result(page);
    await selectPreset(page, good, '已读取');
    const invalids = [
      source.replace('"note":', '"note":"duplicate","n\\u006fte":'),
      source.replace('"config":', '"argv":[],"config":'),
      source.replace('"ordinary-native-options/v1"', '"ordinary-native-options/v2"'),
      source.replace('800', '800.0'),
      source.replace('800', '8e2'),
      source.replace('800', '801'),
      source.replace('false', 'null'),
      source.replace('false', '"false"'),
      JSON.stringify({ schema: preset.schema, config: preset.config }),
      JSON.stringify({ ...preset, note: '📎'.repeat(1025) }),
      JSON.stringify({ ...preset, note: '\0' }),
      JSON.stringify({ ...preset, note: '\uD800' }),
      JSON.stringify({ ...preset, config: { ...preset.config, dataDir: '\\\\server\\pipe\\name' } }),
      JSON.stringify({ ...preset, config: { ...preset.config, dataDir: '\\\\server\\share\\data' } }),
      JSON.stringify({ ...preset, config: { ...preset.config, dataDir: '\\\\server\\share\\a\u2028b' } }),
      JSON.stringify({ ...preset, config: { ...preset.config, dataDir: 'C:relative' } }),
      JSON.stringify({ ...preset, config: { ...preset.config, settings: { ...preset.config.settings, surprise: true } } }),
      source + '{}',
      ' '.repeat(32 << 10) + source,
      Buffer.from([0xff, 0xfe, 0xff]),
    ];
    for (const sample of invalids) {
      await writeFile(file, sample);
      await selectPreset(page, file, '未载入');
      assert.equal(await page.$eval('#presetConfig', el => el.textContent), '');
      assert.equal(await page.$eval('#presetNote', el => el.textContent), '');
      assert.equal(await page.$eval('#applyPreset', el => el.disabled), true);
      assert.deepEqual(await result(page), original, String(sample).slice(0, 90));
    }
    await selectPreset(page, good, '已读取');
    assert.equal(await page.$eval('#applyPreset', el => el.disabled), false);
  });
});

test('provider preset: an earlier file finishing late cannot replace the latest read-only preview', async () => {
  const source = await readProvider();
  const recent = { ...JSON.parse(source), note: '后选择的说明' };
  const newest = join(safeRoot, 'provider-latest.json');
  await writeFile(newest, JSON.stringify(recent), 'utf8');
  await inGenerator(async page => {
    assert.equal(await page.$eval('#applyPreset', el => el.disabled), true);
    await page.evaluate(source => {
      const input = document.getElementById('presetFile');
      const file = { size: source.length, arrayBuffer: () => new Promise(resolve => {
        window.releasePreviousPreset = () => resolve(new TextEncoder().encode(source).buffer);
      }) };
      Object.defineProperty(input, 'files', { configurable: true, value: [file] });
      input.dispatchEvent(new Event('change', { bubbles: true }));
      delete input.files;
    }, source);
    await selectPreset(page, newest, '已读取');
    await page.evaluate(async () => {
      window.releasePreviousPreset();
      await new Promise(resolve => setTimeout(resolve, 0));
    });
    assert.equal(await page.$eval('#presetNote', el => el.textContent), recent.note);
    assert.match(await presetStatus(page), /^已读取/u);
  });
});
