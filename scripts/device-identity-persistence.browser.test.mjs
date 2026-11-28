import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { copyFile, mkdir, readFile, writeFile } from 'node:fs/promises';
import { dirname, join } from 'node:path';
import test from 'node:test';
import puppeteer from 'puppeteer';
import ts from '@typescript/typescript6';
import { createTestDirectory } from './test-helpers/temp-directory.mjs';
import { diagnosticBrowserArgs } from './test-helpers/local-diagnostic-page.mjs';

const deviceKey = 'common.settings.device-id';
const pending = 'agreement.pending-device-admission.v1';
const confirmed = 'agreement.device-admission.v1';
const fixtureBase = 'https://fixture.invalid';
const fixtureKey = 'local-fixture';
const body = 'Owned T07 synthetic agreement';
const hash = createHash('sha256').update(body).digest('hex');
const manifest = {
  manifest_version: 3, name: 'Owned admission storage fixture', version: '1.0',
  permissions: ['storage'], background: { service_worker: 'worker.js', type: 'module' }
};
const inputs = [
  'src/core/utils/request.ts', 'src/core/utils/tiku-adapter-error.ts',
  'src/runtime/device-identity.ts', 'src/runtime/agreement-gate.ts', 'src/runtime/store.ts'
];

test('real Chrome stores an identity only after a matching receipt and an atomic commit, then reuses it across pages', {
  timeout: 90000
}, async t => {
  const root = createTestDirectory('owned-device-admission-chrome'), extension = join(root, 'extension');
  await mkdir(extension);
  await writeFile(join(extension, 'manifest.json'), JSON.stringify(manifest));
  for (const file of ['extension-entry.js', 'extension-agreement-worker.js', 'extension-agreement-core.js', 'ordinary-native-authority.js']) {
    await copyFile('src/' + file, join(extension, file));
  }
  await writeFile(join(extension, 'worker.js'), [
    "import { registerAgreement } from './extension-agreement-worker.js';",
    'const base = ' + JSON.stringify(fixtureBase) + ', key = ' + JSON.stringify(fixtureKey) + ';',
    'const confirmed = ' + JSON.stringify(confirmed) + ', device = ' + JSON.stringify(deviceKey) + ', pending = ' + JSON.stringify(pending) + ';',
    'const body = ' + JSON.stringify(body) + ', hash = ' + JSON.stringify(hash) + ';',
    "const subject = '31111111-2222-4333-8444-555555555555', proof = 'agd_' + 'b'.repeat(43);",
    'globalThis.fetch = async (url, init) => {',
    "  if (!url.startsWith(base + '/api/')) throw new Error('outside fixture');",
    "  const endpoint = new URL(url).pathname;",
    "  if (endpoint === '/api/agreements/devices' && init.method === 'POST') return Response.json({ deviceId: subject, deviceCredential: proof });",
    "  if (init.headers?.Authorization !== 'Bearer ' + key) return new Response('', { status: 401 });",
    "  if (endpoint === '/api/user/device-admission' && init.method === 'POST') {",
    "    const state = await chrome.storage.local.get([device, pending, confirmed]);",
    '    const attempt = JSON.parse(init.body);',
    '    if (state[device] || state[confirmed] || state[pending]?.device !== attempt.deviceId) throw new Error("bad staging");',
    "    const { packets = [], useQuota } = await chrome.storage.session.get(['packets', 'useQuota']);",
    '    await chrome.storage.session.set({ packets: [...packets, attempt] });',
    '    if (useQuota) {',
    "      const filler = 'fixture-quota', used = await chrome.storage.local.getBytesInUse(null);",
    "      await chrome.storage.local.set({ [filler]: 'x'.repeat(chrome.storage.local.QUOTA_BYTES - used - filler.length - 2) });",
    '    }',
    '    return Response.json({ admitted: true, deviceId: attempt.deviceId });',
    '  }',
    "  if (init.headers?.['X-Agreement-Device'] !== proof) return new Response('', { status: 403 });",
    "  return Response.json({ version: 'v1', deviceId: subject, needsAcceptance: false, content_hash: hash,",
    "    type: 'user_agreement', summary: 'Owned T07 fixture', body, publishedAt: '2026-11-29T00:00:00Z' });",
    '};',
    'registerAgreement(chrome, base);'
  ].join('\n'));
  await writeFile(join(extension, 'boot.js'),
    'globalThis.mountCxAgreement = () => {}; globalThis.__CXPLUS_BROWSER_AGREEMENT_GATE__ = true;');
  await writeFile(join(extension, 'extension-agreement.html'), '<!doctype html><title>Owned admission fixture</title>' +
    '<script src="boot.js"></script><script src="extension-entry.js"></script><script type="module" src="probe.js"></script>');
  for (const file of inputs) {
    const path = join(extension, file.replace(/\.ts$/, '.js'));
    await mkdir(dirname(path), { recursive: true });
    const source = await readFile(file, 'utf8');
    await writeFile(path, ts.transpileModule(source, {
      compilerOptions: { target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.ESNext }
    }).outputText);
  }
  await writeFile(join(extension, 'probe.js'), [
    "import { request } from './src/core/utils/request.js';",
    "import { getDeviceIdentity, tikuAdapterAdmittedDeviceHeaders } from './src/runtime/device-identity.js';",
    'const key = ' + JSON.stringify(deviceKey) + ', confirmed = ' + JSON.stringify(confirmed) + ', pending = ' + JSON.stringify(pending) + ';',
    'const baseurl = ' + JSON.stringify(fixtureBase) + ', token = ' + JSON.stringify(fixtureKey) + ';',
    'globalThis.findDevice = () => getDeviceIdentity().deviceId;',
    'globalThis.lookupDevice = () => tikuAdapterAdmittedDeviceHeaders({ baseurl, key: token }, { readOnly: true });',
    'globalThis.exerciseAdmission = async () => {',
    '  const calls = [], old = globalThis.fetch;',
    '  globalThis.fetch = async (url, init) => {',
    "    if (url !== baseurl + '/api/search') throw Error('unexpected business request');",
    "    calls.push(init.headers['X-Device-Id']);",
    "    return Response.json({ answer: { answerText: 'owned' } });",
    '  };',
    "  let outcome = 'ok';",
    "  try { await request(baseurl + '/api/search', { headers: { Authorization: 'Bearer ' + token } }); }",
    "  catch (e) { outcome = e.message; } finally { globalThis.fetch = old; }",
    '  const d = await chrome.storage.local.get([key, pending, confirmed]);',
    "  const { packets = [] } = await chrome.storage.session.get('packets');",
    '  return { outcome, calls, packets, stored: d[key] ?? null, pending: d[pending] ?? null, confirmed: d[confirmed] ?? null,',
    '    pageLocalId: localStorage.getItem(key),',
    "    pageAttribute: document.documentElement.getAttribute('data-chaoxing-plus-shared-common-settings-device-id') };",
    '};'
  ].join('\n'));

  const browser = await puppeteer.launch({
    headless: true, enableExtensions: [extension], userDataDir: join(root, 'profile'),
    executablePath: process.env.CX_BROWSER_EXECUTABLE, args: diagnosticBrowserArgs
  });
  t.after(() => browser.close());
  const target = await browser.waitForTarget(item => item.type() === 'service_worker' && item.url().endsWith('/worker.js'));
  const url = new URL('extension-agreement.html', target.url()).href;
  const page = await browser.newPage();
  await page.goto(url);
  await page.waitForFunction(() => typeof globalThis.exerciseAdmission === 'function');
  await page.evaluate(async ({ base, key }) => {
    await chrome.storage.local.set({ 'common.settings.tiku-adapter.baseurl': base, 'common.settings.tiku-adapter.key': key });
    await chrome.storage.session.set({ useQuota: true });
  }, { base: fixtureBase, key: fixtureKey });
  const observed = await page.evaluate(() => chrome.runtime.sendMessage({
    kind: 'chaoxing-plus:agreement', operation: 'refresh', online: true
  }));
  assert.equal(observed.phase, 'accepted');
  assert.equal(await page.evaluate(() => globalThis.findDevice()), '');
  assert.deepEqual(await page.evaluate(() => globalThis.lookupDevice()), {});
  const blocked = await page.evaluate(() => globalThis.exerciseAdmission());
  assert.match(blocked.outcome, /设备登记未确认/);
  assert.equal(blocked.packets.length, 1, 'fixture reached the real storage quota after an authoritative reply');
  assert.equal(blocked.stored, null);
  assert.equal(blocked.confirmed, null);
  assert.deepEqual(blocked.calls, []);
  assert.equal(blocked.pending.device, blocked.packets[0].deviceId);
  assert.equal(Object.hasOwn(blocked.pending, 'clientInstance'), false);

  await page.evaluate(async () => {
    await chrome.storage.local.remove('fixture-quota');
    await chrome.storage.session.set({ useQuota: false });
  });
  const ok = await page.evaluate(() => globalThis.exerciseAdmission());
  assert.equal(ok.outcome, 'ok');
  assert.equal(ok.packets.length, 2);
  assert.equal(ok.packets[0].deviceId, ok.packets[1].deviceId);
  assert.equal(ok.stored, ok.packets[1].deviceId);
  assert.equal(ok.stored, ok.confirmed.deviceId);
  assert.equal(ok.pending, null);
  assert.deepEqual(ok.calls, [ok.stored]);
  assert.equal(ok.pageLocalId, null);
  assert.equal(ok.pageAttribute, null);

  const second = await browser.newPage();
  await second.goto(url);
  await second.waitForFunction(() => typeof globalThis.lookupDevice === 'function');
  assert.equal((await second.evaluate(() => globalThis.lookupDevice()))['X-Device-Id'], ok.stored);
  await second.reload();
  await second.waitForFunction(() => typeof globalThis.lookupDevice === 'function');
  assert.equal((await second.evaluate(() => globalThis.lookupDevice()))['X-Device-Id'], ok.stored);
  assert.equal(await second.evaluate(async () => (await chrome.storage.session.get('packets')).packets.length), 2);
  t.diagnostic('Chrome quota stopped business dispatch; the same pending ID was committed after a matched reply and reused across reload');
});
