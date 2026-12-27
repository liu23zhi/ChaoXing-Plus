import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { copyFile, mkdir, writeFile } from 'node:fs/promises';
import { join } from 'node:path';
import test from 'node:test';
import { setTimeout as sleep } from 'node:timers/promises';
import puppeteer from 'puppeteer';
import { build } from 'vite';
import { createTestDirectory } from './test-helpers/temp-directory.mjs';
import { diagnosticBrowserArgs, diagnosticPageURL, openDiagnosticPage } from './test-helpers/local-diagnostic-page.mjs';

const deviceKey = 'common.settings.device-id';
const pending = 'agreement.pending-device-admission.v1';
const confirmed = 'agreement.device-admission.v1';
const fixtureBase = 'https://fixture.invalid';
const fixtureKey = 'local-fixture';
const legacyID = '41111111-2222-4333-8444-555555555555';
const uuid = /^[a-f0-9]{8}-[a-f0-9]{4}-4[a-f0-9]{3}-[89ab][a-f0-9]{3}-[a-f0-9]{12}$/;
const body = 'Owned T07 synthetic agreement';
const hash = createHash('sha256').update(body).digest('hex');
const manifest = {
  manifest_version: 3, name: 'Owned admission storage fixture', version: '1.0',
  permissions: ['storage'], background: { service_worker: 'worker.js', type: 'module' },
  content_scripts: [{ matches: [diagnosticPageURL], world: 'ISOLATED',
    js: ['boot.js', 'ordinary-provider.js', 'extension-entry.js', 'probe.js'] }]
};

async function openFixture(t, {collision = false, rejectReplacement = false} = {}) {
  const root = createTestDirectory('owned-device-admission-chrome'), extension = join(root, 'extension');
  await mkdir(extension);
  await writeFile(join(extension, 'manifest.json'), JSON.stringify(manifest));
  for (const file of ['extension-entry.js', 'extension-agreement-worker.js', 'extension-agreement-core.js', 'ordinary-native-authority.js', 'ordinary-provider.js']) {
    await copyFile('src/' + file, join(extension, file));
  }
  await writeFile(join(extension, 'worker.js'), [
    "import { registerAgreement } from './extension-agreement-worker.js';",
    'const base = ' + JSON.stringify(fixtureBase) + ', key = ' + JSON.stringify(fixtureKey) + ';',
    'const confirmed = ' + JSON.stringify(confirmed) + ', device = ' + JSON.stringify(deviceKey) + ', pending = ' + JSON.stringify(pending) + ';',
    'const body = ' + JSON.stringify(body) + ', hash = ' + JSON.stringify(hash) + ';',
    "const subject = '31111111-2222-4333-8444-555555555555', proof = 'agd_' + 'b'.repeat(43);",
    "const nextSubject = '31111111-2222-4333-8444-555555555556', nextProof = 'agd_' + 'c'.repeat(43);",
    'const legacy = ' + JSON.stringify(collision ? legacyID : '') + ';',
    'const rejectReplacement = ' + JSON.stringify(rejectReplacement) + ';',
    'globalThis.fetch = async (url, init) => {',
    "  if (!url.startsWith(base + '/api/')) throw new Error('outside fixture');",
    "  const endpoint = new URL(url).pathname;",
    "  if (endpoint === '/api/agreements/devices' && init.method === 'POST') {",
    '    const replacement = legacy && (await chrome.storage.local.get(pending))[pending]?.rotated;',
    '    return Response.json({ deviceId: replacement ? nextSubject : subject, deviceCredential: replacement ? nextProof : proof }, {status: 201});',
    '  }',
    "  if (init.headers?.Authorization !== 'Bearer ' + key) return new Response('', { status: 401 });",
    "  if (endpoint === '/api/user/device-admission' && init.method === 'POST') {",
    "    const state = await chrome.storage.local.get([device, pending, confirmed]);",
    '    const attempt = JSON.parse(init.body);',
    '    if (state[device] !== (legacy || undefined) || state[confirmed] || state[pending]?.device !== attempt.deviceId) throw new Error("bad staging");',
    "    const { packets = [], useQuota } = await chrome.storage.session.get(['packets', 'useQuota']);",
    '    await chrome.storage.session.set({ packets: [...packets, attempt] });',
    "    if (attempt.deviceId === legacy) return Response.json({code: 'DEVICE_ID_CONFLICT'}, {status: 409});",
    "    if (legacy && !(await chrome.storage.local.get('owned-fixture-replacement-accepted'))['owned-fixture-replacement-accepted']) throw new Error('missing fresh consent');",
    "    if (rejectReplacement) return Response.json({code: 'DEVICE_ID_CONFLICT'}, {status: 409});",
    '    if (useQuota) {',
    "      const filler = 'fixture-quota', used = await chrome.storage.local.getBytesInUse(null);",
    "      await chrome.storage.local.set({ [filler]: 'x'.repeat(chrome.storage.local.QUOTA_BYTES - used - filler.length - 2) });",
    '    }',
    '    return Response.json({ admitted: true, deviceId: attempt.deviceId });',
    '  }',
    "  const sent = init.headers?.['X-Agreement-Device'];",
    "  if (sent !== proof && (!legacy || sent !== nextProof)) return new Response('', { status: 403 });",
    '  const replacement = sent === nextProof;',
    "  const accepted = !replacement || (await chrome.storage.local.get('owned-fixture-replacement-accepted'))['owned-fixture-replacement-accepted'] === true;",
    "  const date = '2026-11-29T00:00:00.000Z';",
    "  if (endpoint === '/api/agreements/decisions' && legacy) {",
    "    const state = {version: 'v1', deviceId: replacement ? nextSubject : subject, content_hash: hash, accepted, epoch: accepted ? 1 : 0};",
    "    if (init.method === 'GET') return Response.json(state);",
    '    const decision = JSON.parse(init.body);',
    "    if (!replacement || accepted || decision.action !== 'accept' || decision.epoch !== 0 || decision.version !== state.version || decision.content_hash !== hash) return Response.json({}, {status: 409});",
    "    await chrome.storage.local.set({'owned-fixture-replacement-accepted':true});",
    '    return Response.json({...state, accepted:true, epoch:1, request_id:decision.request_id, decidedAt:date});',
    '  }',
    "  return Response.json({ version: 'v1', deviceId: replacement ? nextSubject : subject, needsAcceptance: !accepted, content_hash: hash,",
    "    type: 'user_agreement', summary: 'Owned T07 fixture', body, publishedAt: '2026-11-29T00:00:00Z' });",
    '};',
    'registerAgreement(chrome, base);'
  ].join('\n'));
  await writeFile(join(extension, 'boot.js'),
    'globalThis.mountCxAgreement = () => {}; globalThis.__CXPLUS_BROWSER_AGREEMENT_GATE__ = true;');
  await writeFile(join(extension, 'extension-agreement.html'), '<!doctype html><title>Owned admission fixture</title>' +
    '<script src="boot.js"></script><script src="ordinary-provider.js"></script><script src="extension-entry.js"></script><script defer src="probe.js"></script>');
  // Use the same isolated caller as the packaged extension. The internal
  // reader can sign and inspect its own receipt but cannot authorize search.
  const input = join(root, 'probe-entry.js');
  await writeFile(input, [
    "import { request } from '../src/core/utils/request.ts';",
    "import { getDeviceIdentity, tikuAdapterAdmittedDeviceHeaders } from '../src/runtime/device-identity.ts';",
    'const key = ' + JSON.stringify(deviceKey) + ', confirmed = ' + JSON.stringify(confirmed) + ', pending = ' + JSON.stringify(pending) + ';',
    'const baseurl = ' + JSON.stringify(fixtureBase) + ', token = ' + JSON.stringify(fixtureKey) + ';',
    'async function exerciseAdmission() {',
    '  const calls = [], businessInstances = [], old = globalThis.fetch;',
    '  globalThis.fetch = async (url, init) => {',
    "    if (url !== baseurl + '/api/search') throw Error('unexpected business request');",
    "    calls.push(init.headers['X-Device-Id']);",
    "    businessInstances.push(init.headers['X-Device-Instance']);",
    "    return Response.json({ answer: { answerText: 'owned' } });",
    '  };',
    "  let outcome = 'ok';",
    "  try { await request(baseurl + '/api/search', { headers: { Authorization: 'Bearer ' + token } }); }",
    "  catch (e) { outcome = e.message; } finally { globalThis.fetch = old; }",
    '  const d = await chrome.storage.local.get([key, pending, confirmed]);',
    '  return { outcome, calls, businessInstances, stored: d[key] ?? null, pending: d[pending] ?? null, confirmed: d[confirmed] ?? null,',
    '    pageLocalId: localStorage.getItem(key),',
    "    pageAttribute: document.documentElement.getAttribute('data-chaoxing-plus-shared-common-settings-device-id') };",
    '}',
    "if (location.protocol === 'chrome-extension:') {",
    '  globalThis.findDevice = () => getDeviceIdentity().deviceId;',
    '  globalThis.lookupDevice = () => tikuAdapterAdmittedDeviceHeaders({ baseurl, key: token }, { readOnly: true });',
    '  chrome.runtime.onMessage.addListener((message, sender) => {',
    "    if (message !== 'owned-probe-ready' || sender.url !== " + JSON.stringify(diagnosticPageURL) + " || sender.frameId !== 0) return;",
    '    globalThis.exerciseAdmission = async () => {',
    "      const result = await chrome.tabs.sendMessage(sender.tab.id, 'exercise-admission');",
    "      const { packets = [] } = await chrome.storage.session.get('packets');",
    '      return { ...result, packets };',
    '    };',
    '  });',
    '} else {',
    '  chrome.runtime.onMessage.addListener((message, sender, reply) => {',
    "    if (message !== 'exercise-admission' || sender.url !== chrome.runtime.getURL('extension-agreement.html')) return false;",
    '    void exerciseAdmission().then(reply);',
    '    return true;',
    '  });',
    "  void globalThis.__CXPLUS_EXTENSION_BOOT__.then(() => chrome.runtime.sendMessage('owned-probe-ready'));",
    '}'
  ].join('\n'));
  const bundle = await build({
    configFile: false, logLevel: 'error',
    resolve: { extensions: ['.ts', '.mts', '.js', '.mjs', '.json'] },
    build: { write: false, target: 'es2022', minify: false,
      lib: { entry: input, name: 'AdmissionFixture', formats: ['iife'] } }
  });
  await writeFile(join(extension, 'probe.js'), bundle[0].output[0].code);

  let browser, url;
  async function close() {
    if (browser) {
      const closed = browser;
      await closed.close();
      browser = null;
    }
  }
  t.after(close);
  async function launch() {
    browser = await puppeteer.launch({headless: true, pipe: true, enableExtensions: true,
      userDataDir: join(root, 'profile'), executablePath: process.env.CX_BROWSER_EXECUTABLE,
      timeout: 25000, protocolTimeout: 18000, signal: t.signal,
      args: [...diagnosticBrowserArgs, '--load-extension=' + extension]});
    if (!url) {
      const target = await browser.waitForTarget(item => item.type() === 'service_worker' && item.url().endsWith('/worker.js'), {timeout: 15000});
      url = new URL('extension-agreement.html', target.url()).href;
    }
    const page = await browser.newPage();
    await page.goto(url, {timeout: 12000});
    await page.waitForFunction(() => typeof globalThis.lookupDevice === 'function', {timeout: 6000});
    await openDiagnosticPage(browser);
    await page.waitForFunction(() => typeof globalThis.exerciseAdmission === 'function', {timeout: 6000, polling: 100});
    return {browser, url, pid: browser.process().pid, page};
  }
  return {launch, close};
}

test('real Chrome stores an identity only after a matching receipt and an atomic commit, then reuses it across pages', {
  timeout: 90000
}, async t => {
  const fixture = await openFixture(t);
  const {browser, url, page} = await fixture.launch();
  await page.evaluate(async ({ base, key }) => {
    await chrome.storage.local.set({ 'common.settings.tiku-adapter.baseurl': base, 'common.settings.tiku-adapter.key': key });
    await chrome.storage.session.set({ useQuota: true });
  }, { base: fixtureBase, key: fixtureKey });
  const observed = await page.evaluate(() => chrome.runtime.sendMessage({
    kind: 'chaoxing-plus:agreement', operation: 'refresh', online: true
  }));
  assert.equal(observed.phase, 'accepted');
  assert.equal(await page.evaluate(() => globalThis.findDevice()), '');
  const statusOnly = await page.evaluate(async keys => ({
    headers: await globalThis.lookupDevice(),
    stored: await chrome.storage.local.get(keys),
    attempts: (await chrome.storage.session.get('packets')).packets ?? [],
  }), [deviceKey, pending, confirmed, 'agreement.local-device.v1']);
  assert.match(statusOnly.headers['X-Device-Id'], uuid);
  assert.match(statusOnly.headers['X-Device-Instance'], uuid);
  assert.deepEqual(Object.keys(statusOnly.stored), ['agreement.local-device.v1']);
  assert.equal(statusOnly.headers['X-Device-Id'], statusOnly.stored['agreement.local-device.v1'].id);
  assert.deepEqual(statusOnly.attempts, [], 'a status-only identity cannot register a business device');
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
  assert.match(ok.stored, uuid, 'first ordinary install confirmed a browser-generated UUIDv4');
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

function refresh(page) {
  return page.evaluate(() => chrome.runtime.sendMessage({ kind: 'chaoxing-plus:agreement', operation: 'refresh', online: true }));
}

async function collisionProfile(t, rejectReplacement) {
  const fixture = await openFixture(t, {collision: true, rejectReplacement});
  const first = await fixture.launch();
  await first.page.evaluate(({base, key, legacy, deviceKey}) => chrome.storage.local.set({
    'common.settings.tiku-adapter.baseurl': base, 'common.settings.tiku-adapter.key': key, [deviceKey]: legacy
  }), {base: fixtureBase, key: fixtureKey, legacy: legacyID, deviceKey});
  const originalConsent = await refresh(first.page);
  assert.equal(originalConsent.phase, 'accepted');
  const rejected = await first.page.evaluate(() => globalThis.exerciseAdmission());
  assert.match(rejected.outcome, /设备登记未确认/);
  assert.deepEqual(rejected.packets.map(packet => packet.deviceId), [legacyID]);
  assert.deepEqual(rejected.calls, []);
  assert.equal(rejected.stored, legacyID, '409 never publishes the pending replacement');
  assert.equal(rejected.confirmed, null);
  const candidate = rejected.pending.device;
  assert.match(candidate, uuid);
  assert.notEqual(candidate, legacyID);
  assert.equal(rejected.pending.rotated, true);
  assert.equal(Object.hasOwn(rejected.pending, 'clientInstance'), false);
  await fixture.close();

  const second = await fixture.launch();
  assert.notEqual(second.pid, first.pid, 'a different browser process uses the same profile');
  assert.equal(second.url, first.url);
  const pendingConsent = await refresh(second.page);
  assert.equal(pendingConsent.phase, 'pending');
  assert.notEqual(pendingConsent.scope, originalConsent.scope, 'the rotated candidate has its own consent scope');
  const blocked = await second.page.evaluate(() => globalThis.exerciseAdmission());
  assert.match(blocked.outcome, /设备登记未确认/);
  assert.deepEqual(blocked.packets, []);
  assert.deepEqual(blocked.calls, []);
  assert.equal(blocked.stored, legacyID);
  assert.equal(blocked.pending.device, candidate);
  const reference = {version: pendingConsent.document.version, hash: pendingConsent.document.hash};
  const reader = (operation) => second.page.evaluate(({operation, reference}) => chrome.runtime.sendMessage({
    kind: 'chaoxing-plus:agreement', operation, ...reference
  }), {operation, reference});
  assert.equal((await reader('prepare')).phase, 'pending');
  await sleep(5100);
  assert.equal((await reader('accept')).phase, 'accepted');
  return {fixture, first, second, candidate, rejected};
}

test('real Chrome collision needs fresh consent and keeps the confirmed device across cold profile starts', {timeout: 90000}, async t => {
  const {fixture, first, second, candidate, rejected} = await collisionProfile(t, false);
  const accepted = await second.page.evaluate(() => globalThis.exerciseAdmission());
  assert.equal(accepted.outcome, 'ok');
  assert.deepEqual(accepted.packets.map(packet => packet.deviceId), [candidate]);
  assert.equal(accepted.stored, candidate);
  assert.equal(accepted.confirmed.deviceId, candidate);
  assert.equal(accepted.pending, null);
  assert.deepEqual(accepted.calls, [candidate]);
  assert.match(accepted.businessInstances[0], uuid);
  assert.notEqual(accepted.packets[0].clientInstance, rejected.packets[0].clientInstance);
  await fixture.close();

  const third = await fixture.launch();
  assert.notEqual(third.pid, second.pid);
  assert.equal(third.url, first.url);
  assert.equal((await refresh(third.page)).phase, 'accepted');
  const cold = await third.page.evaluate(() => globalThis.exerciseAdmission());
  assert.equal(cold.outcome, 'ok');
  assert.equal(cold.stored, candidate);
  assert.equal(cold.confirmed.deviceId, candidate);
  assert.equal(cold.pending, null);
  assert.deepEqual(cold.packets, [], 'the next cold profile launch does not register again');
  assert.deepEqual(cold.calls, [candidate]);
  assert.match(cold.businessInstances[0], uuid);
  assert.notEqual(cold.businessInstances[0], accepted.businessInstances[0]);
  t.diagnostic('same unsigned profile, three Chrome processes: synthetic 409, new consent, exact 200, durable reuse without another admission');
});

test('real Chrome repeated collision cannot trigger a third registration after cold restart', {timeout: 90000}, async t => {
  const {fixture, first, second, candidate} = await collisionProfile(t, true);
  const stopped = await second.page.evaluate(() => globalThis.exerciseAdmission());
  assert.match(stopped.outcome, /设备登记未确认/);
  assert.deepEqual(stopped.packets.map(packet => packet.deviceId), [candidate]);
  assert.deepEqual(stopped.calls, []);
  assert.equal(stopped.stored, legacyID);
  assert.equal(stopped.confirmed, null);
  assert.equal(stopped.pending.device, candidate);
  assert.equal(stopped.pending.stopped, true);
  await fixture.close();

  const third = await fixture.launch();
  assert.notEqual(third.pid, second.pid);
  assert.equal(third.url, first.url);
  const cold = await third.page.evaluate(() => globalThis.exerciseAdmission());
  assert.match(cold.outcome, /设备登记未确认/);
  assert.deepEqual(cold.packets, [], 'an exhausted replacement budget survives closing Chrome');
  assert.deepEqual(cold.calls, []);
  assert.equal(cold.stored, legacyID);
  assert.equal(cold.confirmed, null);
  assert.equal(cold.pending.device, candidate);
  assert.equal(cold.pending.stopped, true);
  t.diagnostic('same unsigned profile, synthetic 409 twice: old shared device retained and no third admission or business dispatch after restart');
});
