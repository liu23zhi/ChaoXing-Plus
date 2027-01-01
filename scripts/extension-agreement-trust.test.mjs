import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { loadCompiledTypeScriptModule } from './test-helpers/load-compiled-typescript.mjs';
import { createHash } from 'node:crypto';
import { createAgreementController } from '../src/extension-agreement-core.js';

const defaultBase = 'https://configured.fixture.invalid';
const otherBase = 'https://second.fixture.invalid';
const key = 'synthetic-owned-access';
const hash = data => createHash('sha256').update(data).digest('hex');
const proofId = '7075530c-7398-40eb-b5b1-9f1ce331f762';
const body = '仅用于验证信任边界，不是正式协议。';

test('authorization uses Chromium extension messaging, not page events', async (t) => {
  const saved = Object.fromEntries(['chrome', 'window', 'document', 'navigator'].map(name => [name, Object.getOwnPropertyDescriptor(globalThis, name)]));
  t.after(() => {
    for (const [name, descriptor] of Object.entries(saved)) {
      if (descriptor) Object.defineProperty(globalThis, name, descriptor); else delete globalThis[name];
    }
    delete globalThis.__CXPLUS_BROWSER_AGREEMENT_GATE__;
  });
  const calls = [];
  let reply = { allowed: false };
  Object.defineProperty(globalThis, 'chrome', { configurable: true, value: { runtime: {
    id: 'owned-fixture-extension',
    sendMessage: async msg => { calls.push(msg); return reply; },
  } } });
  Object.defineProperty(globalThis, 'window', { configurable: true, value: new EventTarget() });
  Object.defineProperty(globalThis, 'navigator', { configurable: true, value: { onLine: true } });
  // A pure content-runtime check must not access the page's event transport at all.
  Object.defineProperty(globalThis, 'document', { configurable: true, get() { throw new Error('not a trusted transport'); } });
  globalThis.__CXPLUS_BROWSER_AGREEMENT_GATE__ = true;
  const { hasTikuAgreement, hasImageAgreement } = await loadCompiledTypeScriptModule('src/runtime/agreement-gate.ts');
  assert.equal(await hasTikuAgreement(defaultBase, key), false);
  assert.deepEqual(calls, [{ kind: 'chaoxing-plus:agreement', operation: 'authorize', base: defaultBase, keyHash: hash(key) }]);
  reply = { allowed: true };
  assert.equal(await hasTikuAgreement(defaultBase, key), true);
  assert.equal(await hasImageAgreement(defaultBase, key), true);
  assert.deepEqual(calls.at(-1), { kind: 'chaoxing-plus:agreement', operation: 'authorize-images', base: defaultBase, keyHash: hash(key) });
  delete globalThis.chrome;
  assert.equal(await hasTikuAgreement(defaultBase, key), false, 'unavailable privileged recipient stays closed');
});

test('packaged ordinary runtime is an isolated content script and has no page authorization event', async () => {
  const build = await readFile('build.mjs', 'utf8');
  const content = await readFile('src/extension-agreement-content.js', 'utf8');
  const gate = await readFile('src/runtime/agreement-gate.ts', 'utf8');
  assert.match(build, /world:\s*'ISOLATED'/);
  assert.match(build, /js:\s*\[[^\]]*'chaoxing-plus\.js'/);
  assert.doesNotMatch(content + gate, /chaoxing-plus:agreement-(check|result)/);
});

function fixture(storage = {}, buildBase = defaultBase, fetchFails = false) {
  const requests = [];
  let time = 10000;
  const configBase = 'common.settings.tiku-adapter.baseurl';
  const configKey = 'common.settings.tiku-adapter.key';
  Object.assign(storage, { [configBase]: storage[configBase] ?? defaultBase, [configKey]: storage[configKey] ?? key,
    'common.settings.device-id': 'owned-fixture-profile' });
  const controller = createAgreementController({
    defaultBase: buildBase,
    read: async keys => Object.fromEntries(keys.map(k => [k, structuredClone(storage[k])])),
    write: async values => Object.assign(storage, structuredClone(values)),
    remove: async keys => keys.forEach(k => { delete storage[k]; }),
    now: () => time,
    request: async (url, init) => {
      const u = new URL(url);
      const operation = u.pathname.split('/').at(-1);
      requests.push({ origin: u.origin, operation, auth: Boolean(init.headers.Authorization) });
      if (fetchFails) throw new TypeError('Failed to fetch');
      if (operation === 'health') return Response.json({ success: true, status: 'succeeded',
        taskId: 'owned', statusUrl: '/api/search/status?taskId=owned',
        deviceAccess: { allowed: true, reason: 'already-registered', limit: 2, used: 3 } });
      if (operation === 'devices') return Response.json({ deviceId: proofId, deviceCredential: 'agd_' + 'x'.repeat(43) }, { status: 201 });
      if (operation === 'status' && storage.rejectStatus) return new Response('', { status: 401 });
      if (operation === 'current' && !u.search && Object.keys(init.headers).some(name => name !== 'X-Client-Mode')) throw Error('unwanted proof');
      if (operation === 'decisions') return new Response('', { status: 404 });
      if (operation === 'consents') storage.accepted = true;
      const status = { version: 'v1', deviceId: proofId, needsAcceptance: !storage.accepted, content_hash: hash(body) };
      return Response.json(operation === 'status' ? status : operation === 'consents'
        ? { accepted: true, acceptedAt: '2026-11-27T01:00:01Z', version: 'v1', deviceId: proofId }
        : { ...status, type: 'user_agreement', summary: 'fixture', publishedAt: '2026-11-27T01:00:00Z', body });
    }
  });
  return { storage, requests, diagnosticAuthority: controller.diagnosticAuthority,
    run: (op, data = {}) => controller.run(op, data, 'fixture:0:doc'), tick: by => { time += by; } };
}

test('HTTPS provider diagnostics distinguish address, device and transport failures', async () => {
  const baseKey = 'common.settings.tiku-adapter.baseurl';
  const url = 'https://guangzhou.zelly.cn:10086/';
  const brokenDevice = fixture({ [baseKey]: url, 'agreement.local-device.v1': null });
  delete brokenDevice.storage['common.settings.device-id'];
  const brokenView = await brokenDevice.run('refresh');
  const brokenProbe = await brokenDevice.run('diagnose');
  assert.deepEqual([brokenView.phase, brokenView.serviceBase, brokenProbe.state, brokenDevice.requests.length],
    ['device-unavailable', url, 'device-unavailable', 0]);

  const invalid = fixture({ [baseKey]: 'http://remote.fixture.invalid' });
  assert.equal((await invalid.run('diagnose')).state, 'invalid-config');
  assert.deepEqual(invalid.requests, []);
  const host = fixture({ [baseKey]: url, 'common.settings.device-instance': 'native-fixture' });
  assert.equal((await host.run('diagnose')).state, 'mode-unavailable');
  assert.deepEqual(host.requests, []);

  const unreachable = fixture({ [baseKey]: url }, defaultBase, true);
  assert.equal((await unreachable.run('diagnose')).state, 'source-unconfirmed');
  assert.deepEqual(unreachable.requests, []);
  const saved = await unreachable.run('configure-source', { base: url });
  assert.deepEqual([saved.serviceBase, saved.phase, saved.canSign],
    ['https://guangzhou.zelly.cn:10086', 'unavailable', false]);
  assert.deepEqual(await unreachable.run('diagnose'), { state: 'connection-failed' });
  assert.deepEqual(unreachable.requests, [
    { origin: 'https://guangzhou.zelly.cn:10086', operation: 'devices', auth: false }
  ]);
});

test('legacy custom destination never receives a token before explicit extension-owned source confirmation', async () => {
  const f = fixture({ 'common.settings.tiku-adapter.baseurl': otherBase });
  const view = await f.run('refresh');
  assert.equal(view.phase, 'source-unconfirmed');
  assert.ok(f.requests.every(r => !r.auth));
  const result = await f.run('confirm-source', { base: otherBase });
  assert.equal(result.phase, 'pending');
  assert.ok(f.requests.some(r => r.origin === otherBase && r.auth));
  f.storage['common.settings.tiku-adapter.baseurl'] = defaultBase;
  await f.run('refresh');
  assert.ok(f.requests.filter(r => r.origin === defaultBase).every(r => !r.auth));
});

test('loopback HTTP requires explicit provider confirmation and live consent before credentials or diagnostics', async () => {
  const loopback = 'http://127.0.0.1:8060';
  const baseKey = 'common.settings.tiku-adapter.baseurl';
  for (const token of [key, '']) {
    const f = fixture({ [baseKey]: loopback, 'common.settings.tiku-adapter.key': token }, loopback);
    assert.equal((await f.run('refresh')).phase, 'source-unconfirmed', 'even the build default needs confirmation');
    assert.deepEqual(f.requests, [], 'no local enrollment, proof or token before confirmation');
    const pending = await f.run('configure-source', { base: loopback + '/' });
    assert.equal(pending.phase, 'pending');
    assert.equal(pending.serviceBase, loopback);
    assert.deepEqual(f.requests.map(r => [r.origin, r.operation, r.auth]), [
      [loopback, 'devices', false], [loopback, 'status', Boolean(token)], [loopback, 'current', Boolean(token)]
    ]);
    const subject = { base: loopback, keyHash: hash(token) };
    assert.deepEqual(await f.run('authorize', subject), { allowed: false });
    const ref = { version: pending.document.version, hash: pending.document.hash };
    await f.run('prepare', ref);
    f.tick(4999);
    assert.equal((await f.run('accept', ref)).phase, 'pending');
    assert.equal(f.requests.filter(r => r.operation === 'consents').length, 0);
    f.tick(1);
    assert.equal((await f.run('accept', ref)).phase, 'accepted');
    assert.deepEqual(await f.run('authorize', subject), { allowed: Boolean(token) });
    const authority = await f.diagnosticAuthority();
    if (token) assert.equal(typeof authority.send, 'function');
    else assert.deepEqual(authority, { state: 'unconfigured' });
    assert.ok(f.requests.every(r => r.origin === loopback));
  }
});

test('the loopback exception rejects other HTTP authorities and does not move a pinned HTTPS token', async () => {
  const baseKey = 'common.settings.tiku-adapter.baseurl';
  for (const url of ['http://remote.fixture.invalid', 'http://192.0.2.1:8060', 'http://192.168.1.01:8060', 'http://10.1', 'http://172.32.0.1', 'http://127.1:8060',
    'http://localhost:8060', 'http://127.0.0.1.remote.fixture.invalid', 'http://127.0.0.1:8060?x=1']) {
    const f = fixture({ [baseKey]: url });
    assert.equal((await f.run('refresh')).phase, 'configuration');
    assert.match((await f.run('configure-source', { base: url, key })).sourceError, /HTTPS/);
    assert.deepEqual(f.requests, []);
  }
  const pinned = fixture();
  assert.equal((await pinned.run('refresh')).phase, 'pending');
  const calls = pinned.requests.length;
  const result = await pinned.run('configure-source', { base: 'http://127.0.0.1:8060', key });
  assert.equal(result.sourceError, '请使用当前服务签发的访问令牌。');
  assert.equal(pinned.requests.length, calls);
});

test('an old reading timer is not accepted after a worker restart, and a new reading can recover', async () => {
  const first = fixture();
  const pending = await first.run('refresh');
  const doc = { version: pending.document.version, hash: pending.document.hash };
  await first.run('prepare', doc);
  first.tick(5000);
  const resumed = fixture(first.storage);
  const stale = await resumed.run('accept', doc);
  assert.equal(stale.resetReading, true);
  assert.equal(resumed.requests.filter(r => r.operation === 'consents').length, 0);
  assert.equal((await resumed.run('prepare', doc)).phase, 'pending');
  resumed.tick(5000);
  assert.equal((await resumed.run('accept', doc)).phase, 'accepted');
  assert.equal(resumed.requests.filter(r => r.operation === 'consents').length, 1);
});

test('authority is rechecked after real health and task probes, immediately before task creation', async (t) => {
  const names = ['chrome', 'window', 'navigator', 'fetch', '__CXPLUS_BROWSER_AGREEMENT_GATE__'];
  const saved = Object.fromEntries(names.map(name => [name, Object.getOwnPropertyDescriptor(globalThis, name)]));
  t.after(() => {
    for (const [name, descriptor] of Object.entries(saved)) {
      if (descriptor) Object.defineProperty(globalThis, name, descriptor); else delete globalThis[name];
    }
  });
  let allowed = true, revokeAt = 'probe';
  const calls = [];
  Object.defineProperty(globalThis, 'chrome', { configurable: true, value: {
    runtime: { id: 'owned-fixture-extension', async sendMessage(message) {
      if (message.operation !== 'admit-device') return { allowed };
      if (revokeAt === 'receipt' && calls.length === 2) allowed = false;
      return { deviceId: '41111111-2222-4333-8444-555555555555',
        clientInstance: '51111111-2222-4333-8444-555555555555' };
    } }
  } });
  Object.defineProperty(globalThis, 'window', { configurable: true, value: new EventTarget() });
  Object.defineProperty(globalThis, 'navigator', { configurable: true, value: { onLine: true } });
  globalThis.__CXPLUS_BROWSER_AGREEMENT_GATE__ = true;
  globalThis.fetch = async (url, init) => {
    const endpoint = new URL(url).pathname;
    calls.push([endpoint, init.method]);
    if (endpoint === '/api/search/health') return Response.json({
      success: true, status: 'succeeded', taskId: 'owned-probe', statusUrl: '/api/search/status?taskId=owned-probe'
    });
    if (endpoint === '/api/search/status') {
      if (revokeAt === 'probe') allowed = false; // The harmless probe can downgrade the next write.
      return Response.json({ success: true, status: 'succeeded', taskId: 'owned-probe', result: { answer: {} } });
    }
    return Response.json({ success: true, status: 'succeeded', result: {} });
  };
  const { requestTikuAdapterSearchTask } = await loadCompiledTypeScriptModule('src/projects/tiku-adapter-config.ts');
  await assert.rejects(requestTikuAdapterSearchTask({ baseurl: defaultBase, key }, { question: 'owned test' }, {
    retryAttempts: 1, healthProbeDelayMs: 0
  }), /阅读并同意/);
  assert.deepEqual(calls, [['/api/search/health', 'GET'], ['/api/search/status', 'GET']]);
  calls.length = 0;
  allowed = true;
  revokeAt = 'receipt';
  await assert.rejects(requestTikuAdapterSearchTask({ baseurl: defaultBase, key }, { question: 'owned test' }, {
    retryAttempts: 1, healthProbeDelayMs: 0
  }), /阅读并同意/);
  assert.deepEqual(calls, [['/api/search/health', 'GET'], ['/api/search/status', 'GET']],
    'obtaining an identity asynchronously must not extend an older agreement result');
});

test('the approved provider can be explicitly diagnosed or cleared without a lookup or a leaked token in the response', async () => {
  const f = fixture();
  await f.run('refresh');
  assert.equal(f.requests.some(r => r.operation === 'health'), false);
  assert.equal((await f.run('diagnose')).state, 'agreement-required');
  assert.equal(f.requests.some(r => r.operation === 'health'), false);
  f.storage.accepted = true;
  const result = await f.run('diagnose');
  assert.equal(result.state, 'ok');
  assert.deepEqual({ limit: result.deviceLimit, used: result.deviceUsed }, { limit: 2, used: 3 });
  assert.equal(JSON.stringify(result).includes(key), false);
  assert.ok(f.requests.some(r => r.operation === 'health' && r.auth));
  f.storage.accepted = false;
  assert.equal((await f.run('diagnose')).state, 'agreement-required');
  assert.equal(f.requests.filter(r => r.operation === 'health').length, 1);
  const count = f.requests.filter(r => r.auth).length;
  assert.equal((await f.run('clear-source-key')).cleared, true);
  assert.equal(f.storage['common.settings.tiku-adapter.key'], '');
  assert.equal((await f.run('diagnose')).state, 'missing-key');
  await f.run('refresh');
  assert.equal(f.requests.filter(r => r.auth).length, count);
});

test('removing the local token preserves an explicitly confirmed loopback agreement source', async () => {
  const loopback = 'http://127.0.0.1:8060';
  const f = fixture();
  assert.equal((await f.run('configure-source', { base: loopback, key })).phase, 'pending');
  assert.equal((await f.run('clear-source-key')).cleared, true);
  const from = f.requests.length;
  const view = await f.run('refresh');
  assert.equal(view.phase, 'pending');
  assert.ok(view.document);
  assert.deepEqual(f.requests.slice(from).map(r => [r.origin, r.operation, r.auth]), [[loopback, 'status', false]]);
  f.storage.rejectStatus = true;
  const readOnly = await f.run('refresh');
  assert.equal(readOnly.publicReadOnly, true);
  assert.equal(readOnly.document?.body, body);
  assert.equal(readOnly.canSign, false);
  assert.deepEqual(f.requests.at(-1), { origin: loopback, operation: 'current', auth: false });
});

test('clearing an old local token from invalid configuration still performs no request', async () => {
  const f = fixture({ 'common.settings.tiku-adapter.baseurl': 'http://legacy.fixture.invalid' });
  assert.equal((await f.run('clear-source-key')).cleared, true);
  assert.equal(f.storage['common.settings.tiku-adapter.key'], '');
  assert.deepEqual(f.requests, []);
});


for (const raw of ['http://192.168.5.6:8060', 'http://[fd12::1]:8680', 'http://[fe80::20]:8680']) {
test('LAN HTTP requires a fresh explicit risk confirmation for ' + raw, async()=>{
  const f=fixture({'common.settings.tiku-adapter.baseurl':raw,
    'agreement.approved-provider.v1':{rawBase:raw,base:raw,key}},raw);
  assert.equal((await f.run('refresh')).phase,'source-unconfirmed');
  assert.equal((await f.run('diagnose')).state,'source-unconfirmed');
  assert.match((await f.run('configure-source',{base:raw,key})).sourceError,/明文传输/);
  assert.deepEqual(f.requests,[],'no installation or bearer before the risk choice');
  const view=await f.run('configure-source',{base:raw,key,allowLAN:true});
  assert.equal(view.phase,'pending');
  assert.equal(f.requests[0].auth,false);
  assert.equal(f.requests[1].auth,true);
  const seen=f.requests.length;
  const other='http://10.12.4.2:8060';
  assert.match((await f.run('configure-source',{base:other,key:'tk_test_other'})).sourceError,/明文传输/);
  assert.equal(f.requests.length,seen);
  assert.equal((await f.run('clear-source-key')).cleared,true);
  assert.equal((await f.run('refresh')).phase,'pending');
  assert.equal(f.requests.at(-1).auth,false);
});
}

test('IPv6 zone identifiers fail visibly before using the stored access token', async () => {
  const f = fixture();
  for (const base of ['http://[fe80::1%25eth0]:8680', 'http://[fe80::1%7]']) {
    const result = await f.run('configure-source', { base, key, allowLAN: true });
    assert.match(result.sourceError, /区号/);
  }
  assert.deepEqual(f.requests, []);
});

test('only leased exam credentials can probe for signed image support outside the MV3 build', async () => {
  const { hasImageAgreement } = await loadCompiledTypeScriptModule('src/runtime/agreement-gate.ts');
  const lease = 'sr_' + '1'.repeat(43);
  const identity = 'a'.repeat(64);
  assert.equal(await hasImageAgreement(defaultBase, key, identity), false);
  assert.equal(await hasImageAgreement(defaultBase, lease), false);
  assert.equal(await hasImageAgreement(defaultBase, lease, 'not-a-script'), false);
  assert.equal(await hasImageAgreement(defaultBase, lease, identity), true);
  assert.equal(await hasImageAgreement(defaultBase, lease, identity, () => false), false);
});

test('an existing device acceptance cannot authorize image collection under an unrelated notice', async () => {
  const f = fixture({ accepted: true });
  const scope = { base: defaultBase, keyHash: hash(key) };
  assert.equal((await f.run('authorize', scope)).allowed, true);
  assert.equal((await f.run('authorize-images', scope)).allowed, false);
  assert.equal((await f.run('authorize', scope)).allowed, true);
});

test('only a pending one-way upgrade from an earlier reviewed v1.0 notice prompts a new image decision', async () => {
  const {
    canReviewUpdatedNotice,
    EXTENSION_IMAGE_HASH,
    EXTENSION_IMAGE_HASHES,
    EXTENSION_IMAGE_V1_HASH,
    EXTENSION_STACK_HASH,
    EXTENSION_STACK_HASHES,
    EXTENSION_STACK_V1_HASH
  } = await import('../src/extension-agreement-core.js');
  const old = { version: 'v1.0', hash: '0762f23028b441737c54785ed58f3a6cbcca27aa92a2d692a03928f3fb42c016' };
  const imgV1 = { version: 'v1.0', hash: EXTENSION_IMAGE_V1_HASH };
  const stackV1 = { version: 'v1.0', hash: EXTENSION_STACK_V1_HASH };
  const next = { version: 'v1.0', content_hash: EXTENSION_IMAGE_HASH, needsAcceptance: true };
  assert.equal(EXTENSION_IMAGE_HASH, EXTENSION_STACK_HASH);
  assert.equal(EXTENSION_STACK_HASHES.has(EXTENSION_STACK_HASH), true);
  assert.equal(EXTENSION_STACK_HASHES.has(EXTENSION_STACK_V1_HASH), true);
  assert.equal(EXTENSION_STACK_HASHES.has(EXTENSION_IMAGE_V1_HASH), false);
  assert.equal(EXTENSION_STACK_HASHES.has(old.hash), false);
  assert.equal(EXTENSION_IMAGE_HASHES.has(EXTENSION_STACK_HASH), true);
  assert.equal(EXTENSION_IMAGE_HASHES.has(EXTENSION_STACK_V1_HASH), true);
  assert.equal(EXTENSION_IMAGE_HASHES.has(EXTENSION_IMAGE_V1_HASH), true);
  assert.equal(EXTENSION_IMAGE_HASHES.has(old.hash), false);
  assert.equal(canReviewUpdatedNotice(old, next), true);
  assert.equal(canReviewUpdatedNotice(imgV1, next), true);
  assert.equal(canReviewUpdatedNotice(stackV1, next), true);
  assert.equal(canReviewUpdatedNotice(imgV1, { ...next, needsAcceptance: false }), false);
  assert.equal(canReviewUpdatedNotice(stackV1, { ...next, needsAcceptance: false }), false);
  assert.equal(canReviewUpdatedNotice(old, { ...next, needsAcceptance: false }), false);
  assert.equal(canReviewUpdatedNotice({ ...old, hash: '0'.repeat(64) }, next), false);
  assert.equal(canReviewUpdatedNotice(old, { ...next, content_hash: '0'.repeat(64) }), false);
  assert.equal(canReviewUpdatedNotice({ ...old, hash: EXTENSION_IMAGE_HASH }, { ...next, content_hash: old.hash }), false);
  assert.equal(canReviewUpdatedNotice({ ...old, hash: EXTENSION_STACK_HASH }, { ...next, content_hash: EXTENSION_IMAGE_V1_HASH }), false);
  assert.equal(canReviewUpdatedNotice({ ...old, hash: EXTENSION_STACK_HASH }, { ...next, content_hash: EXTENSION_STACK_V1_HASH }), false);
});
