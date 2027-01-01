import test from 'node:test';
import assert from 'node:assert/strict';
import { createHash, randomUUID } from 'node:crypto';
import { register } from 'node:module';

register('./scripts/ci/ts-source-hooks.mjs', new URL('../', import.meta.url));
const { request } = await import('../src/core/utils/request.js');
const device = await import('../src/runtime/device-identity.js');
const base = 'https://owned-admission.invalid', url = base + '/api/search', key = 'synthetic-ordinary-key';
const authorization = { Authorization: 'Bearer ' + key };
const keyHash = createHash('sha256').update(key).digest('hex');
const storageKey = 'common.settings.device-id';
const sourceKey = 'common.settings.tiku-adapter.baseurl';
const rejected = randomUUID(), accepted = randomUUID(), clientInstance = randomUUID();
const known = '设备登记未确认';

async function owned(fn) {
  const oldFetch = globalThis.fetch;
  const oldNavigator = Object.getOwnPropertyDescriptor(globalThis, "navigator");
  const oldWindow = Object.getOwnPropertyDescriptor(globalThis, "window");
  Object.defineProperty(globalThis, "navigator", { configurable: true, value: { onLine: true } });
  Object.defineProperty(globalThis, "window", { configurable: true, value: new EventTarget() });
  const fixture = { id: rejected, base, allowedUrl: url, revision: 1, messages: [], requests: [], reply: () => undefined,
    answer: () => Response.json({ answer: { answerText: 'owned synthetic response' } }) };
  globalThis.__CXPLUS_BROWSER_AGREEMENT_GATE__ = true;
  globalThis.__CXPLUS_PRIVATE_SETTINGS__ = {
    has: name => name === storageKey || name === sourceKey, get: name => name === sourceKey ? fixture.base : fixture.id,
    revision: () => fixture.revision,
    set: () => assert.fail('content must not persist an ordinary device')
  };
  globalThis.chrome = { runtime: { id: 'owned', async sendMessage(message) {
    fixture.messages.push(message);
    return fixture.reply(message);
  } } };
  globalThis.fetch = async (requestUrl, init) => {
    assert.equal(requestUrl, fixture.allowedUrl);
    fixture.requests.push(init.headers);
    return fixture.answer(init);
  };
  try { await fn(fixture); } finally {
    globalThis.fetch = oldFetch;
    if (oldNavigator) Object.defineProperty(globalThis, "navigator", oldNavigator); else delete globalThis.navigator;
    if (oldWindow) Object.defineProperty(globalThis, "window", oldWindow); else delete globalThis.window;
    delete globalThis.chrome;
    delete globalThis.__CXPLUS_PRIVATE_SETTINGS__;
    delete globalThis.__CXPLUS_BROWSER_AGREEMENT_GATE__;
    device.__resetDeviceIdentityCacheForTests();
  }
}

test('ordinary HTTP stays blocked without a receipt and uses only the worker pair when ready', () => owned(async f => {
  assert.deepEqual(device.tikuAdapterDeviceHeaders(), {});
  assert.equal(device.getDeviceIdentity().deviceId, '');
  assert.equal(device.regenerateDeviceId(rejected), undefined);
  await assert.rejects(request(url, { headers: authorization, timeoutMs: 2000 }), { message: new RegExp(known) });
  assert.equal(f.requests.length, 0);
  assert.deepEqual(f.messages, [{ kind: 'chaoxing-plus:agreement', operation: 'admit-device', base, keyHash }]);
  f.reply = m => m.operation === 'authorize' ? { allowed: false } : { deviceId: accepted, clientInstance };
  await assert.rejects(request(url, { headers: authorization, timeoutMs: 2000 }), /阅读并同意/);
  assert.equal(f.requests.length, 0, 'a previously confirmed device does not outlive withdrawal');
  f.reply = m => m.operation === 'authorize' ? { allowed: true } : { deviceId: accepted, clientInstance };
  await request(url, { headers: authorization, timeoutMs: 2000 });
  assert.equal(f.requests[0]['X-Device-Id'], accepted);
  assert.equal(f.requests[0]['X-Device-Instance'], clientInstance);
  assert.equal(f.id, rejected, 'the request path cannot change the local mirror even after a matched reply');
}));

test('the same business request can replay once only, after the worker confirmed a different ID', () => owned(async f => {
  let id = rejected;
  f.reply = message => {
    if (message.operation === 'authorize') return { allowed: true };
    if (message.rejectedId === rejected) id = accepted;
    return { deviceId: id, clientInstance };
  };
  f.answer = () => Response.json({ code: 'DEVICE_ID_CONFLICT' }, { status: 409 });
  await assert.rejects(request(url, { headers: authorization, timeoutMs: 2000 }), { status: 409 });
  assert.deepEqual(f.requests.map(v => v['X-Device-Id']), [rejected, accepted]);
  assert.equal(f.messages.filter(v => v.rejectedId).length, 1);
}));

test('switching provider settings while conflict replay awaits consent preserves the original 409', () => owned(async f => {
  let signalChecking;
  let allowReplay;
  const checking = new Promise(resolve => { signalChecking = resolve; });
  const consent = new Promise(resolve => { allowReplay = resolve; });
  f.reply = message => {
    if (message.operation === 'authorize') {
      if (!f.requests.length) return { allowed: true };
      signalChecking();
      return consent;
    }
    if (message.rejectedId === rejected) f.id = accepted;
    return { deviceId: f.id, clientInstance };
  };
  f.answer = () => f.requests.length === 1
    ? Response.json({ code: 'DEVICE_ID_CONFLICT' }, { status: 409 })
    : Response.json({ answer: { answerText: 'unexpected replay' } });
  const pending = assert.rejects(request(url, { headers: authorization, timeoutMs: 2000 }), { status: 409 });
  await checking;
  f.revision++;
  f.base = 'https://another-owned-provider.invalid';
  allowReplay({ allowed: true });
  await pending;
  assert.deepEqual(f.requests.map(v => v['X-Device-Id']), [rejected]);
}));

test('malformed receipt or account switch does not dispatch protected HTTP', () => owned(async f => {
  f.reply = () => ({ deviceId: accepted, clientInstance, key: 'must not be accepted' });
  await assert.rejects(request(url, { headers: authorization, timeoutMs: 2000 }), { message: new RegExp(known) });
  f.reply = () => { f.revision++; return { deviceId: accepted, clientInstance }; };
  await assert.rejects(request(url, { headers: authorization, timeoutMs: 2000 }), { message: new RegExp(known) });
  assert.equal(f.requests.length, 0);
}));

test('read-only lookup is not an enrollment and caller-supplied device cannot bypass the ordinary gate', () => owned(async f => {
  assert.deepEqual(await device.tikuAdapterAdmittedDeviceHeaders({ baseurl: base, key }, { readOnly: true }), {});
  assert.equal(f.messages[0].readOnly, true);
  await assert.rejects(request(url, { headers: { ...authorization, 'X-Device-Id': rejected }, timeoutMs: 2000 }),
    { message: new RegExp(known) });
  assert.equal(f.requests.length, 0);
}));


test('an unrelated owned service under /api is not TiKuHelper, without headers, even on the same origin', () => owned(async f => {
  f.base = base + '/tiku';
  for (const other of [base + '/other/api/config', 'https://owned-secondary.invalid/api/config']) {
    f.allowedUrl = other;
    await request(other, {headers: {Accept: 'application/json'}, timeoutMs: 2000});
  }
  assert.equal(f.messages.length, 0);
  assert.equal(f.requests.length, 2);
  assert.equal(f.requests.some(h => h['X-Device-Id'] || h['X-Device-Instance']), false);
  f.allowedUrl = f.base + '/api/search';
  await assert.rejects(request(f.allowedUrl, {headers: {}, timeoutMs: 2000}), { message: new RegExp(known) });
  assert.equal(f.requests.length, 2, 'the actual configured provider cannot bypass admission by omitting a key');
}));

test('ordinary worker accepts inherited same-origin child documents but not opaque or unowned senders', async () => {
  const { registerAgreement } = await import('../src/extension-agreement-worker.js');
  const reads = [];
  let listener;
  const entry = { addListener() {} };
  registerAgreement({
    runtime: { id: 'owned', getURL: name => 'chrome-extension://owned/' + name,
      onMessage: { addListener: fn => { listener = fn; } }, onInstalled: entry },
    storage: { local: { async get(keys) { reads.push(keys); return {}; } }, onChanged: entry },
    tabs: { onRemoved: entry }
  }, base);
  const sender = { id: 'owned', tab: { id: 7 }, frameId: 1, documentId: 'owned-doc', documentLifecycle: 'active',
    url: 'about:blank', origin: 'https://fixture.chaoxing.com' };
  const message = { kind: 'chaoxing-plus:agreement', operation: 'admit-device', base, keyHash, readOnly: true };
  for (const accepted of [sender, { ...sender, url: 'about:srcdoc' }]) {
    const reply = await new Promise((resolve, reject) => {
      if (!listener(message, accepted, resolve)) reject(new Error('same-origin child was rejected'));
    });
    assert.equal(reply, null, 'eligible sender does not replace the missing owner/receipt');
  }
  assert.equal(reads.filter(keys => keys.includes('agreement.withdrawal-hold.v1')).length, 2);
  assert.equal(reads.filter(keys => keys.includes(sourceKey)).length, 2);
  const beforeRejected = reads.length;
  for (const rejected of [{ ...sender, id: 'other-extension' }, { ...sender, origin: 'null' },
    { ...sender, origin: 'https://fixture.invalid' }, { ...sender, frameId: 0 },
    { ...sender, documentLifecycle: 'prerender' }, { ...sender, url: 'data:text/plain,owned' }]) {
    assert.equal(listener(message, rejected, () => assert.fail('not an authorized sender')), false);
  }
  assert.equal(reads.length, beforeRejected, 'untrusted messages cannot even read storage');
});

test('an extension-owned resource retry checks consent again without leaking device identity to the resource host', () => owned(async f => {
  f.allowedUrl = 'https://owned-resource.invalid/table.json';
  let allowed = true, checks = 0;
  f.answer = () => {
    allowed = false;
    return Response.json({}, { status: 503 });
  };
  await assert.rejects(request(f.allowedUrl, {
    authorize: async () => { checks++; return allowed; }, retry: {maxAttempts: 3, delayMs: 0}
  }), /阅读并同意/);
  assert.equal(checks, 2);
  assert.deepEqual(f.requests, [undefined]);
}));

test('a live agreement rejection forces a new worker observation and never retries the refused operation', () => owned(async f => {
  f.reply = m => m.operation === 'admit-device' ? {deviceId: accepted,clientInstance} : {allowed:true};
  f.answer = () => Response.json({code:'agreement_required',clientKind:'extension'}, {status:403});
  await assert.rejects(request(url, {headers:authorization, timeoutMs:2000}), /阅读并同意/);
  assert.equal(f.requests.length,1);
  assert.equal(f.requests[0]['X-Client-Mode'],'extension');
  assert.equal(f.requests[0]['X-Agreement-Device'],undefined);
  assert.deepEqual(f.messages.at(-1),{kind:'chaoxing-plus:agreement',operation:'agreement-required'});
}));
