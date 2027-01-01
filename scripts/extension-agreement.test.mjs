import test from 'node:test';
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { setImmediate as nextTurn, setTimeout as delay } from 'node:timers/promises';
import { createAgreementController, readAgreementJSON } from '../src/extension-agreement-core.js';

const base = 'https://tiku.fixture.test/sub';
const key = 'fixture-access';
const deviceId = '7075530c-7398-40eb-b5b1-9f1ce331f762';
const secret = 'agd_' + 'a'.repeat(43);
const proof = hash(key);
function hash(value) { return createHash('sha256').update(value).digest('hex'); }
function fixture({ decisions = false } = {}) {
  let published = 'v1', acknowledged = '', bodyMode = '', disconnected = false, time = 1000;
  let publishDuringRead, stageFailure = false, statusMode = '', browserOffline = false, statusRejection;
  let epoch = 0, decisionError = 0, badReceipt = false, acceptedAt, postFailure, lastReceipt;
  const reads = [], writes = [];
  const memory = {
    'common.settings.tiku-adapter.baseurl': base,
    'common.settings.tiku-adapter.key': key,
    'common.settings.device-id': 'fixture-browser'
  };
  const body = version => 'Fixture only <script>not markup</script> ' + version
    + (bodyMode === 'same-version-change' ? ' replaced' : '');
  const service = async (url, init) => {
    const u = new URL(url);
    const endpoint = u.pathname.split('/').at(-1);
    reads.push({ endpoint, url, headers: init.headers, method: init.method, body: init.body,
      redirect: init.redirect, credentials: init.credentials });
    if (disconnected) throw Error('offline');
    if (endpoint === 'devices') return new Response(JSON.stringify({ deviceId, deviceCredential: secret }), { status: 201 });
    if (endpoint === 'current' && !u.search && Object.keys(init.headers).every(name => name === 'X-Client-Mode')) {
      return Response.json({ type: 'user_agreement', version: published, summary: 'test-only',
        body: bodyMode === 'bad-hash' ? 'Replacement' : body(published), content_hash: hash(body(published)),
        publishedAt: '2026-01-01T00:00:00Z', needsAcceptance: null });
    }
    assert.equal(init.headers['X-Agreement-Device'], secret);
    assert.equal(init.headers.Authorization, memory['common.settings.tiku-adapter.key'] ? 'Bearer ' + key : undefined);
    if (endpoint === 'status' && statusRejection) return Response.json({}, statusRejection);
    const out = {
      status: () => ({
        version: published, deviceId, needsAcceptance: acknowledged !== published,
        ...(acceptedAt && init.headers.Accept === 'application/vnd.tikuhelper.agreement-status+json' ? { acceptedAt } : {}),
        ...(statusMode === 'no-hash' ? {} : { content_hash: hash(body(published)) })
      }),
      current: () => ({
        type: 'user_agreement', version: published, summary: 'test-only', body: body(published),
        publishedAt: '2026-01-01T00:00:00Z', needsAcceptance: acknowledged !== published,
        content_hash: hash(body(published))
      }),
      consents: () => {
        const data = JSON.parse(init.body);
        assert.deepEqual(Object.keys(data), ['version']);
        if (data.version !== published) return null;
        acknowledged = data.version;
        return { accepted: true, version: data.version, deviceId, acceptedAt: '2026-01-01T00:00:01.123Z' };
      }
    };
    if (endpoint === 'decisions') {
      if (!decisions) return Response.json({}, { status: 404 });
      if (decisionError) return Response.json({}, { status: decisionError });
      const state = () => ({ version: published, content_hash: hash(body(published)), deviceId, epoch, accepted: acknowledged === published });
      if (init.method === 'GET') return Response.json(state());
      if (init.method !== 'POST') throw new Error('unexpected fixture method');
      const intent = JSON.parse(init.body);
      assert.deepEqual(Object.keys(intent).sort(), ['action', 'content_hash', 'epoch', 'request_id', 'version']);
      assert.match(intent.request_id, /^[a-f0-9-]{36}$/);
      if (lastReceipt && lastReceipt.request_id === intent.request_id && lastReceipt.epoch === epoch
        && intent.epoch + 1 === epoch && lastReceipt.version === intent.version
        && lastReceipt.accepted === (intent.action === 'accept')) return Response.json(lastReceipt);
      if (intent.version !== published || intent.content_hash !== state().content_hash || intent.epoch !== epoch) {
        return Response.json({ code: 'decision_conflict' }, { status: 409 });
      }
      assert.ok(['accept', 'withdraw'].includes(intent.action));
      if (postFailure === 'before') throw new TypeError('provider closed before commit');
      acknowledged = intent.action === 'accept' ? published : '';
      epoch++;
      lastReceipt = { ...state(), request_id: intent.request_id, decidedAt: '2026-01-01T00:00:00Z' };
      if (postFailure === 'after') throw new TypeError('committed but acknowledgement lost');
      return Response.json(badReceipt ? { ...lastReceipt, request_id: 'wrong' } : lastReceipt);
    }
    if (endpoint === 'current') {
      if (publishDuringRead) await publishDuringRead();
      if (u.searchParams.get('version') !== published) return new Response('{"code":"version_conflict"}', { status: 409 });
      if (bodyMode === 'bad-hash') return Response.json({ ...out.current(), body: 'Replacement' });
      if (bodyMode === 'too-large') return Response.json({ ...out.current(), body: 'a'.repeat(300 * 1024) });
    }
    const result = out[endpoint]?.();
    return result ? Response.json(result) : new Response('{"code":"version_conflict"}', { status: 409 });
  };
  const makeController = () => createAgreementController({
    read: async names => Object.fromEntries(names.map(name => [name, structuredClone(memory[name])])),
    write: async values => {
      writes.push(values);
      if (stageFailure && Object.keys(values).some(name => name.includes('.stage.'))) throw Error('out of space');
      Object.assign(memory, structuredClone(values));
    },
    remove: async names => { for (const name of [].concat(names)) delete memory[name]; },
    request: service,
    defaultBase: base,
    now: () => time, offline: () => browserOffline
  });
  let controller = makeController();
  const run = (op, data = {}, reader = 'tab1') => controller.run(op, data, reader);
  const advance = by => { time += by; };
  const switchLearning = value => {
    const name = 'common.settings.extension-enabled';
    const oldValue = memory[name];
    memory[name] = value;
    controller.changed({ [name]: {oldValue, newValue:value} });
  };
  return { run, reads, writes, memory, advance, switchLearning, authority: () => controller.diagnosticAuthority(), restart: () => { controller = makeController(); }, publish: version => { published = version; },
    stamp: value => { acceptedAt = value; },
    failPost: value => { postFailure = value; },
    offline: () => { disconnected = true; }, online: () => { disconnected = false; browserOffline = false; },
    setBrowserOffline: () => { browserOffline = true; },
    failStage: enabled => { stageFailure = enabled; }, omitHash: () => { statusMode = 'no-hash'; },
    rejectStatus: response => { statusRejection = response; },
    corruptBody: mode => { bodyMode = mode; }, duringCurrent: fn => { publishDuringRead = fn; },
    reviseDecision: accepted => { acknowledged = accepted ? published : ''; epoch++; },
    failDecision: status => { decisionError = status; }, badDecisionReceipt: yes => { badReceipt = yes; } };
}
const grip = state => ({ version: state.document.version, hash: state.document.hash });

test('first start has no bundled body and cannot consent until online fetch and a server receipt', async () => {
  const f = fixture();
  f.setBrowserOffline();
  await f.run('install');
  const offlineView = await f.run('refresh');
  assert.equal(offlineView.phase, 'offline');
  assert.equal(offlineView.document, null);
  assert.equal(offlineView.canSign, false);
  assert.equal(offlineView.acceptedVersion, null);
  assert.equal((await f.run('accept', { version: 'offline-unpublished', hash: 'x' })).acceptedVersion, null);
  assert.equal((await f.run('authorize', { base, keyHash: proof })).allowed, false);
  assert.equal(f.reads.length, 0);

  f.online();
  const onlineView = await f.run('refresh', { online: true });
  assert.equal(onlineView.phase, 'pending');
  assert.equal(onlineView.document.version, 'v1');
  assert.equal(onlineView.document.hash, hash(onlineView.document.body));
  assert.ok(f.reads.some(call => call.endpoint === 'current'));
  assert.equal((await f.run('authorize', { base, keyHash: proof })).allowed, false);
  await f.run('prepare', grip(onlineView));
  f.advance(5000);
  assert.equal((await f.run('accept', grip(onlineView))).acceptedVersion, 'v1');
  assert.equal(f.reads.filter(call => call.endpoint === 'consents').length, 1);
  assert.equal((await f.run('authorize', { base, keyHash: proof })).allowed, true);
});

test('new install remains incomplete until current content staged and a deliberate 5-second action receives a receipt', async () => {
  const f = fixture();
  await f.run('install');
  const view = await f.run('refresh');
  assert.equal(view.installState, 'incomplete');
  assert.equal(view.document.version, 'v1');
  assert.equal(view.document.body, 'Fixture only <script>not markup</script> v1');
  assert.deepEqual(f.reads.map(x => x.endpoint), ['devices', 'status', 'current']);
  assert.equal(f.reads[0].method, 'POST');
  assert.deepEqual(f.reads[0].headers, { 'X-Client-Mode':'extension' });
  assert.ok(f.reads.every(row => row.headers['X-Client-Mode'] === 'extension'));
  assert.equal(f.reads[1].headers['X-Device-Id'], 'fixture-browser');
  assert.equal(f.reads[2].url, base + '/api/agreements/current?version=v1');
  assert.ok(f.reads.every(x => x.redirect === 'error' && x.credentials === 'omit'));
  assert.equal((await f.run('authorize', { base, keyHash: proof })).allowed, false);
  assert.equal((await f.run('accept', grip(view))).acceptedVersion, null);
  await f.run('prepare', grip(view));
  f.advance(4999);
  assert.equal((await f.run('accept', grip(view))).acceptedVersion, null);
  assert.equal(f.reads.filter(x => x.endpoint === 'consents').length, 0);
  f.advance(1);
  assert.equal((await f.run('accept', grip(view))).acceptedVersion, 'v1');
  assert.equal((await f.run('authorize', { base, keyHash: proof })).allowed, true);
  const again = await f.run('refresh');
  assert.equal(again.installState, 'complete');
  assert.equal(again.canSign, false);
  assert.equal(JSON.stringify(again).includes(secret), false);
  assert.equal(JSON.stringify(again).includes(key), false);
});

test('a fresh profile fetches and can sign the current agreement without a question-bank token', async () => {
  const f = fixture();
  delete f.memory['common.settings.tiku-adapter.key'];
  const view = await f.run('refresh');
  assert.equal(view.phase, 'pending');
  assert.equal(view.document.version, 'v1');
  assert.equal(view.canSign, true);
  assert.ok(f.reads.every(call => !('Authorization' in call.headers)));
  await f.run('prepare', grip(view));
  f.advance(5000);
  assert.equal((await f.run('accept', grip(view))).phase, 'accepted');
  assert.equal((await f.run('authorize', { base, keyHash: proof })).allowed, false);
});

test('a rejected device or token does not prevent a public, read-only agreement fetch', async () => {
  const f = fixture();
  f.rejectStatus({ status: 401 });
  const view = await f.run('refresh');
  assert.equal(view.phase, 'configuration');
  assert.equal(view.document?.body, 'Fixture only <script>not markup</script> v1');
  assert.equal(view.publicReadOnly, true);
  assert.equal(view.canSign, false);
  assert.equal(view.canWithdraw, false);
  assert.equal(view.acceptedVersion, null);
  assert.deepEqual(f.reads.at(-1), { endpoint: 'current', url: base + '/api/agreements/current',
    headers: { 'X-Client-Mode':'extension' }, method: 'GET', body: undefined, redirect: 'error', credentials: 'omit' });
  assert.deepEqual((await f.run('refresh')).document, view.document, 'background refresh during backoff preserves read-only text');
  assert.equal((await f.run('prepare', grip(view))).canSign, false);
  f.advance(5000);
  assert.equal((await f.run('accept', grip(view))).acceptedVersion, null);
  assert.equal((await f.run('authorize', { base, keyHash: proof })).allowed, false);
  assert.equal(f.reads.some(call => call.endpoint === 'consents' || call.endpoint === 'decisions'), false);
  assert.ok(Object.keys(f.memory).every(name => !name.startsWith('agreement.cache.')));

  const corrupt = fixture();
  corrupt.rejectStatus({ status: 403 });
  corrupt.corruptBody('bad-hash');
  const denied = await corrupt.run('refresh');
  assert.equal(denied.document, null, 'an unverified public body is not rendered');
  assert.equal(denied.canSign, false);
});

test('same profile shares consent; tabs have their own timers, teardown and pending attempts are idempotent', async () => {
  const f = fixture();
  const view = await f.run('refresh');
  await f.run('prepare', grip(view), 'tab1');
  f.advance(5000);
  assert.equal((await f.run('accept', grip(view), 'tab2')).acceptedVersion, null);
  await f.run('abandon', {}, 'tab1');
  assert.equal((await f.run('accept', grip(view), 'tab1')).acceptedVersion, null);
  await f.run('prepare', grip(view), 'tab1');
  await f.run('prepare', grip(view), 'tab2');
  f.advance(5000);
  const states = await Promise.all([f.run('accept', grip(view), 'tab1'), f.run('accept', grip(view), 'tab2')]);
  assert.equal(f.reads.filter(x => x.endpoint === 'consents').length, 1);
  assert.ok(states.every(s => s.acceptedVersion === 'v1'));
});

async function acceptCurrent(f) {
  const pending = await f.run('refresh');
  await f.run('prepare', grip(pending));
  f.advance(5000);
  const accepted = await f.run('accept', grip(pending));
  assert.equal(accepted.phase, 'accepted');
  return accepted;
}

test('agreement panel time is the matched server receipt, never a local or pending timestamp', async () => {
  const f = fixture();
  const time = '2026-12-03T10:09:15Z';
  f.stamp(time);
  const signed = await acceptCurrent(f);
  assert.equal(signed.acceptedAt, time);
  assert.equal((await f.run('panel-view')).acceptedAt, time);
  f.setBrowserOffline();
  f.restart();
  assert.equal((await f.run('refresh')).acceptedAt, time, 'same-scope offline cache keeps the last confirmed timestamp');
  f.online();
  f.stamp(undefined);
  assert.equal((await f.run('refresh')).acceptedAt, undefined, 'old providers need not expose a time');
  f.stamp(time);
  f.publish('v2');
  const pending = await f.run('refresh');
  assert.equal(pending.phase, 'pending');
  assert.equal(pending.acceptedAt, undefined, 'an inconsistent pending time is ignored');
  assert.equal((await f.run('authorize', { base, keyHash: proof })).allowed, false);
});

test('first install shares a five-minute passive retry until the current agreement is ready', async () => {
  const f = fixture();
  await f.run('install');
  f.offline();
  const outage = await f.run('refresh');
  assert.equal(outage.document, null);
  assert.equal(outage.canSign, false);
  assert.equal(outage.phase, 'unavailable');
  const attempts = f.reads.length;
  f.advance(299999);
  f.online();
  f.restart();
  assert.equal((await f.run('authorize',{base,keyHash:proof})).allowed, false);
  await f.run('refresh');
  assert.equal(f.reads.length, attempts, 'extra tabs and protected actions cannot hammer the provider');
  f.advance(1);
  const pending = await f.run('refresh');
  assert.equal(pending.phase, 'pending');
  assert.equal(pending.canSign, true);
  assert.equal((await f.run('authorize',{base,keyHash:proof})).allowed, false);
});

test('signed offline presentation survives worker restart, throttles retries, and is never authority', async () => {
  const f = fixture({ decisions: true });
  const signed = await acceptCurrent(f);
  f.setBrowserOffline();
  f.restart();
  const before = f.reads.length;
  const local = await f.run('refresh');
  assert.equal(local.phase, 'accepted-offline');
  assert.equal(local.acceptedVersion, signed.document.version);
  assert.equal(local.document.hash, signed.document.hash);
  assert.equal(local.canSign, false);
  assert.equal(local.canWithdraw, false);
  assert.equal((await f.run('authorize', { base, keyHash: proof })).allowed, false);
  assert.equal(f.reads.length, before);

  f.online();
  f.offline(); // A broken provider need not change navigator.onLine.
  assert.equal((await f.run('refresh')).phase, 'accepted-offline');
  const attempts = f.reads.length;
  f.advance(299999);
  f.restart();
  assert.equal((await f.run('refresh')).phase, 'accepted-offline');
  assert.equal((await f.run('authorize', { base, keyHash: proof })).allowed, false);
  assert.equal(f.reads.length, attempts);
  f.online();
  assert.equal((await f.run('refresh', { online: true })).phase, 'accepted');
  assert.deepEqual(f.reads.slice(attempts).map(call => call.endpoint), ['status']);
});

test('offline presentation cannot cross key, device, or an observed newer agreement', async () => {
  const f = fixture();
  await acceptCurrent(f);
  const deviceKey = 'common.settings.device-id';
  const keyName = 'common.settings.tiku-adapter.key';
  f.setBrowserOffline();
  f.memory[keyName] = 'other-key';
  assert.equal((await f.run('refresh')).phase, 'offline');
  f.memory[keyName] = key;
  f.memory[deviceKey] = 'another-device';
  assert.equal((await f.run('refresh')).phase, 'offline');
  f.memory[deviceKey] = 'fixture-browser';
  f.online();
  f.publish('v2');
  f.duringCurrent(() => { throw new TypeError('connection lost after status'); });
  assert.notEqual((await f.run('refresh')).phase, 'accepted-offline');
  f.setBrowserOffline();
  f.restart();
  assert.notEqual((await f.run('refresh')).phase, 'accepted-offline');
});

test('definitive server rejection stays blocked after reconnect failure or going offline', async () => {
  for (const status of [400, 401, 403, 404, 409]) {
    const f = fixture();
    await acceptCurrent(f);
    f.rejectStatus({ status });
    assert.notEqual((await f.run('refresh')).phase, 'accepted-offline', String(status));
    f.setBrowserOffline();
    f.restart();
    assert.notEqual((await f.run('refresh')).phase, 'accepted-offline', String(status));
  }
});

test('upgraded caches need a matching previous admission, and a withdrawal blocks offline retention', async () => {
  const f = fixture({ decisions: true });
  const signed = await acceptCurrent(f);
  const cacheKey = 'agreement.cache.' + signed.scope;
  delete f.memory[cacheKey].offlineProof;
  f.memory['agreement.device-admission.v1'] = { base, keyHash: proof, deviceId: 'fixture-browser' };
  f.setBrowserOffline();
  f.restart();
  assert.equal((await f.run('refresh')).phase, 'accepted-offline');
  f.memory['agreement.device-admission.v1'].keyHash = hash('other-key');
  assert.equal((await f.run('refresh')).phase, 'offline');
  f.online();
  assert.equal((await f.run('refresh')).phase, 'accepted');
  const prepared = await f.run('prepare-withdraw', grip(signed));
  assert.equal(prepared.withdrawReady, true);
  f.offline(); // The final click was made, but its receipt and status are unreachable.
  assert.notEqual((await f.run('withdraw', grip(signed))).phase, 'accepted-offline');
  f.setBrowserOffline();
  f.restart();
  assert.equal((await f.run('refresh')).phase, 'withdrawal-unconfirmed');
});

test('the worker restores one five-minute alarm for unavailable onboarding or a retained panel, and clears it when ready', async () => {
  const { registerAgreement } = await import('../src/extension-agreement-worker.js');
  const viewKey = 'agreement.view.v1';
  let alarm, listener, storageChanged;
  const alarmState = { [viewKey]: { phase: 'unavailable', installState: 'incomplete' } };
  let scheduled = 0;
  const ignoreListener = { addListener() {} };
  registerAgreement({
    storage: {
      local: { get: async () => alarmState },
      onChanged: { addListener: fn => { storageChanged = fn; } }
    },
    alarms: {
      onAlarm: { addListener: fn => { listener = fn; } },
      get: async () => alarm,
      create: async (name, options) => { scheduled++; alarm = { name, ...options }; },
      clear: async () => { alarm = undefined; }
    },
    runtime: { getURL: path => 'chrome-extension://fixture/' + path, onMessage: ignoreListener, onInstalled: ignoreListener },
    tabs: { onRemoved: ignoreListener }
  }, base);
  await nextTurn();
  assert.equal(typeof listener, 'function');
  assert.deepEqual(alarm, { name: 'agreement.offline-recheck', periodInMinutes: 5 });
  alarmState[viewKey] = { phase: 'accepted-offline' };
  storageChanged({ [viewKey]: { newValue: alarmState[viewKey] } }, 'local');
  await nextTurn();
  assert.equal(scheduled, 1);
  alarmState[viewKey] = { phase: 'pending', installState: 'incomplete' };
  storageChanged({ [viewKey]: { newValue: alarmState[viewKey] } }, 'local');
  await nextTurn();
  assert.equal(alarm, undefined);
  alarmState['agreement.pending-consent.v1'] = { requestId: 'durably written before publish' };
  storageChanged({ 'agreement.pending-consent.v1': { newValue: alarmState['agreement.pending-consent.v1'] } }, 'local');
  await nextTurn();
  assert.equal(alarm.periodInMinutes, 5, 'worker restart between writing the intent and publishing must still retry');
});

test('network or cache failure preserves old display but cannot grant permission or adopt a new pending version', async () => {
  const f = fixture();
  const first = await f.run('refresh');
  await f.run('prepare', grip(first));
  f.advance(5000);
  await f.run('accept', grip(first));
  f.publish('v2');
  f.corruptBody('bad-hash');
  const failed = await f.run('refresh');
  assert.equal(failed.document.version, 'v1');
  assert.equal(failed.pendingVersion, null);
  assert.equal(failed.canSign, false);
  assert.equal((await f.run('authorize', { base, keyHash: proof })).allowed, false);
  const count = f.reads.length;
  await f.run('refresh');
  assert.equal(f.reads.length, count, 'failed download respects backoff');
  f.advance(300000);
  f.failStage(true);
  f.corruptBody('');
  assert.equal((await f.run('refresh')).document.version, 'v1');
  f.failStage(false);
  f.advance(300000);
  const next = await f.run('refresh');
  assert.equal(next.document.version, 'v2');
  assert.equal(next.pendingVersion, 'v2');
  assert.equal((await f.run('accept', grip(first))).canSign, true);
  await f.run('prepare', grip(next));
  f.advance(5000);
  f.offline();
  assert.equal((await f.run('accept', grip(next))).acceptedVersion, 'v1');
  assert.equal((await f.run('authorize', { base, keyHash: proof })).allowed, false);
  f.online();
  const recovered = await f.run('refresh', { online: true });
  assert.equal(recovered.canSign, true);
  assert.equal(recovered.pendingVersion, 'v2');
});

test('forced live refresh honors HTTP 429 with or without Retry-After', async () => {
  for (const retryAfter of [undefined, '10']) {
    const f = fixture();
    f.rejectStatus({ status: 429, headers: retryAfter ? { 'Retry-After': retryAfter } : {} });
    assert.equal((await f.run('refresh')).phase, 'unavailable');
    const attempts = f.reads.length;
    f.rejectStatus(undefined);
    const wait = retryAfter ? Number(retryAfter) * 1000 : 5000;
    f.advance(wait - 1);
    const limited = await f.run('refresh', { online: true });
    assert.equal(limited.phase, 'unavailable', 'explicit refresh must not bypass rate limiting');
    assert.equal(limited.canSign, false);
    assert.equal(f.reads.length, attempts);
    f.advance(1);
    assert.equal((await f.run('refresh', { online: true })).phase, 'pending');
    assert.deepEqual(f.reads.slice(attempts).map(call => call.endpoint), ['status', 'current']);
  }
});

test('a provider cannot replace an accepted v1.0 body under the same version after restart', async () => {
  const f = fixture({ decisions: true });
  f.publish('v1.0');
  f.reviseDecision(true);
  const original = await f.run('refresh');
  assert.equal(original.phase, 'accepted');
  f.corruptBody('same-version-change');
  f.restart();
  const changed = await f.run('refresh');
  assert.equal(changed.phase, 'contract');
  assert.deepEqual(changed.document, original.document);
  assert.equal(changed.canSign, false);
  assert.equal(f.reads.filter(x => x.endpoint === 'current').length, 1);
  assert.equal((await f.run('authorize', { base, keyHash: proof })).allowed, false);
  assert.equal((await f.authority()).state, 'waiting-agreement');
});

test('old contract, wrong configuration, stale read and oversized decoded bodies all fail closed', async () => {
  const f = fixture();
  f.omitHash();
  const old = await f.run('refresh');
  assert.equal(old.document, null);
  assert.equal(old.canSign, false);
  assert.equal((await f.run('authorize', { base, keyHash: proof })).allowed, false);
  const g = fixture();
  g.duringCurrent(async () => { g.publish('v2'); });
  assert.equal((await g.run('refresh')).pendingVersion, null);
  g.duringCurrent(null);
  g.advance(300000);
  g.corruptBody('too-large');
  assert.equal((await g.run('refresh')).pendingVersion, null);
  const h = fixture();
  assert.equal((await h.run('authorize', { base: 'https://other.fixture.test', keyHash: proof })).allowed, false);
  assert.equal((await h.run('authorize', { base, keyHash: hash('another-key') })).allowed, false);
  assert.equal(h.reads.length, 0);
  h.memory['common.settings.tiku-adapter.baseurl'] = 'http://different.fixture.test/';
  assert.equal((await h.run('refresh')).canSign, false);
  assert.equal(h.reads.length, 0);
});

test('a delayed response cannot write or grant across a configuration change', async () => {
  const f = fixture();
  f.duringCurrent(async () => { f.memory['common.settings.tiku-adapter.key'] = 'different'; });
  assert.equal((await f.run('refresh')).canSign, false);
  assert.equal(f.writes.some(w => Object.values(w).some(v => v?.pendingVersion === 'v1')), false);
});

test('reader limits actual streamed UTF-8 bytes, not just untrusted Content-Length', async () => {
  const bad = new Response(new ReadableStream({
    start(controller) {
      controller.enqueue(new TextEncoder().encode('a'.repeat(600)));
      controller.enqueue(new TextEncoder().encode('b'.repeat(600)));
      controller.close();
    }
  }), { headers: { 'Content-Type': 'application/json', 'Content-Length': '42' } });
  await assert.rejects(readAgreementJSON(bad, 1024));
});

test('browser installation opens only verified pending onboarding; an update leaves prior consent alone', async () => {
  const { registerAgreement } = await import('../src/extension-agreement-worker.js');
  const content = 'Fixture only';
  const status = { version: 'v1', deviceId, content_hash: hash(content), needsAcceptance: true };
  function installFixture(available) {
    const values = {};
    const slots = {};
    const tabs = [];
    const bind = name => ({ addListener: listener => { slots[name] = listener; } });
    const chrome = {
      storage: {
        local: {
          get: async keys => Object.fromEntries(keys.map(key => [key, values[key]])),
          set: async value => { Object.assign(values, value); },
          remove: async keys => { for (const key of keys) delete values[key]; }
        },
        onChanged: bind('storage')
      },
      runtime: {
        id: 'test-extension', getURL: path => 'chrome-extension://test-extension/' + path,
        onMessage: bind('message'), onInstalled: bind('installed')
      },
      tabs: {
        onRemoved: bind('removed'),
        create: async data => { tabs.push(data.url); throw Error('tab refused'); }
      }
    };
    registerAgreement(chrome, base, { request: async url => {
      if (!available) throw new TypeError('provider unreachable');
      const endpoint = new URL(url).pathname.split('/').at(-1);
      if (endpoint === 'devices') return Response.json({ deviceId, deviceCredential: secret });
      if (endpoint === 'status') return Response.json(status);
      assert.equal(endpoint, 'current');
      return Response.json({ ...status, type: 'user_agreement', body: content, summary: 'test-only',
        publishedAt: '2026-01-01T00:00:00Z' });
    } });
    return { values, slots, tabs };
  }
  async function settled(condition) {
    // WebCrypto runs outside the event loop. Counting turns can time out
    // before a digest completes when other test workers are busy.
    const deadline = performance.now() + 2000;
    while (!condition() && performance.now() < deadline) await delay(2);
    assert.ok(condition());
  }
  const outage = installFixture(false);
  outage.slots.installed({ reason: 'install' });
  await settled(() => outage.values['agreement.view.v1']?.phase === 'unavailable');
  assert.equal(outage.values['agreement.install.v1'], 'incomplete');
  assert.deepEqual(outage.tabs, [], 'the offline reader must not open automatically');

  const { slots, values, tabs } = installFixture(true);
  slots.installed({ reason: 'chrome_update' }); await nextTurn();
  assert.deepEqual(tabs, []);
  slots.installed({ reason: 'install' });
  await settled(() => tabs.length === 1);
  assert.equal(values['agreement.install.v1'], 'incomplete');
  assert.equal(values['agreement.view.v1'].pendingVersion, 'v1');
  for (const installState of ['complete', 'incomplete']) {
    const view = installState === 'complete'
      ? { phase: 'accepted', acceptedVersion: 'v1', installState }
      : { phase: 'pending', pendingVersion: 'v1', installState };
    Object.assign(values, { 'agreement.install.v1': installState, 'agreement.view.v1': view });
    slots.installed({ reason: 'update' }); await nextTurn();
    assert.deepEqual(tabs, ['chrome-extension://test-extension/extension-agreement.html']);
    assert.equal(values['agreement.install.v1'], installState);
    assert.deepEqual(values['agreement.view.v1'], view);
  }
  values['common.settings.device-instance'] = 'native-owned';
  slots.installed({ reason: 'install' }); await nextTurn();
  assert.equal(tabs.length, 1);
});

test('changing the source cannot forward the device proof or a key already tied to another base', async () => {
  const f = fixture();
  await f.run('refresh');
  const originalContacts = f.reads.length;
  f.memory['common.settings.tiku-adapter.baseurl'] = 'https://another.fixture.test/sub';
  const state = await f.run('refresh');
  assert.equal(state.phase, 'configuration');
  assert.equal(state.document, null);
  assert.equal(f.reads.length, originalContacts);
});

const decisionPosts = f => f.reads.filter(call => call.endpoint === 'decisions' && call.method === 'POST').map(x => JSON.parse(x.body));
const legacyPosts = f => f.reads.filter(call => call.endpoint === 'consents' && call.method === 'POST');
const intentKey = 'agreement.pending-consent.v1';

test('clicked consent survives restart and retries exactly the original POST after a lost acknowledgement', async () => {
  const f = fixture({ decisions: true });
  const view = await f.run('refresh');
  await f.run('prepare', grip(view));
  f.advance(5000);
  f.failPost('after');
  const queued = await f.run('accept', grip(view));
  assert.equal(queued.phase, 'sync-pending');
  assert.equal(queued.canSign, false);
  const original = decisionPosts(f)[0];
  assert.equal(f.memory[intentKey].requestId, original.request_id);
  assert.equal(JSON.stringify(f.memory[intentKey]).includes(secret), false);
  f.setBrowserOffline();
  f.restart();
  assert.equal((await f.run('refresh')).phase, 'sync-pending');
  assert.equal((await f.run('authorize', { base, keyHash: proof })).allowed, false);
  f.online();
  f.failPost();
  f.advance(300000);
  assert.equal((await f.run('refresh')).phase, 'accepted');
  assert.deepEqual(decisionPosts(f), [original, original], 'retry never creates a fresh decision ID or epoch');
  assert.equal(f.memory[intentKey], undefined);
});

test('frequent toolbar changes preserve a queued explicit decision and allow signing while learning is off', async () => {
  const f = fixture({decisions:true});
  const doc = grip(await f.run('refresh'));
  await f.run('prepare', doc);
  f.advance(5000);
  f.failPost('before');
  assert.equal((await f.run('accept', doc)).phase, 'sync-pending');
  const pending = structuredClone(f.memory[intentKey]);
  const calls = f.reads.length;
  for (const on of [false,true,false,true,false]) f.switchLearning(on);
  assert.equal(f.reads.length, calls);
  assert.deepEqual(f.memory[intentKey], pending);
  f.failPost();
  f.advance(300000);
  assert.equal((await f.run('refresh')).phase, 'accepted');
  assert.deepEqual(decisionPosts(f)[1], decisionPosts(f)[0]);
  assert.equal((await f.run('authorize', {base, keyHash:proof})).allowed, false);
  assert.equal((await f.run('prepare-withdraw', doc)).withdrawReady, true);
  assert.equal((await f.run('withdraw', doc)).phase, 'withdrawn');
  const after = f.reads.length;
  for (const on of [true,false,true]) {
    f.switchLearning(on);
    assert.equal((await f.authority()).state, 'withdrawn');
    assert.equal((await f.run('refresh')).phase, 'withdrawn');
    assert.equal((await f.run('authorize', {base, keyHash:proof})).allowed, false);
  }
  assert.equal(f.reads.length, after);
});

test('an unconfirmed local choice is discarded on new version, later withdrawal or identity change', async () => {
  for (const cause of ['publish', 'withdraw', 'key']) {
    const f = fixture({ decisions: true });
    const view = await f.run('refresh');
    await f.run('prepare', grip(view));
    f.advance(5000);
    f.failPost('before');
    assert.equal((await f.run('accept', grip(view))).phase, 'sync-pending', cause);
    if (cause === 'publish') f.publish('v2');
    if (cause === 'withdraw') { f.reviseDecision(true); f.reviseDecision(false); }
    if (cause === 'key') f.memory['common.settings.tiku-adapter.key'] = 'changed-key';
    f.failPost();
    f.advance(300000);
    f.restart();
    assert.notEqual((await f.run('refresh')).phase, 'accepted', cause);
    assert.equal(f.memory[intentKey], undefined, cause);
    assert.equal(decisionPosts(f).length, 1, 'no stale consent is sent again: ' + cause);
  }
});

test('consent and deliberate same-device withdrawal use the pre-click epoch and fresh authority', async () => {
  const f = fixture({ decisions:true });
  const pending = await f.run('refresh');
  await f.run('prepare', grip(pending));
  assert.equal(f.reads.at(-1).endpoint,'decisions','reader captures decision before click');
  f.advance(5000);
  const signed = await f.run('accept', grip(pending));
  assert.equal(signed.phase,'accepted');
  assert.equal(signed.canWithdraw,true);
  assert.equal(decisionPosts(f)[0].epoch,0);
  assert.equal(legacyPosts(f).length,0);
  let out = await f.run('withdraw', grip(signed));
  assert.equal(out.phase,'accepted');
  assert.equal(decisionPosts(f).length,1,'withdraw requires the pre-confirmation snapshot');
  out = await f.run('prepare-withdraw', grip(signed));
  assert.equal(out.withdrawReady,true);
  out = await f.run('withdraw', grip(signed));
  assert.equal(out.phase,'withdrawn');
  assert.equal(out.withdrawResult,'withdrawn');
  assert.equal(decisionPosts(f)[1].epoch,1);
  assert.equal(decisionPosts(f)[1].action,'withdraw');
  assert.match(f.memory['agreement.diagnostics-withdrawal-fence.v1'], /^[a-f0-9-]{36}$/);
  assert.notEqual(decisionPosts(f)[1].request_id,decisionPosts(f)[0].request_id);
  assert.equal((await f.run('authorize', {base,keyHash:proof})).allowed,false);
});

async function checkLocalOnlySource(f) {
  const stored = structuredClone(f.memory), hits = f.reads.length;
  assert.deepEqual(await f.run('source-settings'), {editable:true, serviceBase:base, hasToken:true, website:''});
  assert.match((await f.run('configure-source', {base:'https://other.fixture.test', key})).sourceError, /当前服务/);
  assert.deepEqual(await f.run('diagnose'), {state:'agreement-required'});
  assert.deepEqual(await f.run('authorize', {base,keyHash:proof}), {allowed:false});
  assert.equal(await f.run('admit-device', {base,keyHash:proof,readOnly:true}), null);
  assert.deepEqual(f.memory, stored);
  assert.equal(f.reads.length, hits);
}

test('withdrawal stops all passive HTTP even after a restart or an ambiguous POST, until a private explicit re-sign', async () => {
  for (const failure of [undefined, 'before', 'after']) {
    const f = fixture({ decisions: true });
    const doc = grip(await f.run('refresh'));
    await f.run('prepare', doc);
    f.advance(5000);
    assert.equal((await f.run('accept', doc)).phase, 'accepted');
    assert.equal((await f.run('prepare-withdraw', doc)).withdrawReady, true);
    f.failPost(failure);
    const pre = f.reads.length;
    const expected = failure ? 'withdrawal-unconfirmed' : 'withdrawn';
    const result = await f.run('withdraw', doc);
    assert.equal(result.phase, expected);
    assert.equal(result.canSign, false);
    assert.deepEqual(f.reads.slice(pre).map(x => [x.method,x.endpoint]), [['POST', 'decisions']]);
    const after = f.reads.length;
    f.failPost(undefined);
    for (let i = 0; i < 2; ++i) {
      f.advance(24 * 60 * 60 * 1000);
      if (i) f.restart();
      assert.equal((await f.run('refresh', {online: true})).phase, expected);
      assert.equal((await f.run('refresh')).document.hash, doc.hash);
      assert.equal((await f.run('panel-view')).phase, expected);
      assert.equal((await f.run('authorize', {base, keyHash: proof})).allowed, false);
      assert.equal(await f.run('admit-device', {base, keyHash: proof}), null);
      assert.equal((await f.run('diagnose')).state, 'agreement-required');
      assert.equal((await f.authority()).state, expected);
      await checkLocalOnlySource(f);
      assert.equal((await f.run('prepare', doc)).canSign, false);
      assert.notEqual((await f.run('accept', doc)).phase, 'accepted');
      assert.equal(f.reads.length, after, 'no passive HTTP before a trusted reader action');
    }
    const preview = await f.run('review-withdrawn');
    assert.equal(preview.canSign, true);
    await checkLocalOnlySource(f);
    const readCount = f.reads.length;
    assert.equal((await f.run('refresh', {online:true}, 'other')).phase, expected);
    assert.equal((await f.run('prepare', doc, 'other')).canSign, false);
    assert.equal((await f.run('authorize', {base, keyHash:proof})).allowed, false);
    assert.equal(f.reads.length, readCount, 'private review cannot reactivate other tabs');
    await f.run('prepare', doc);
    f.advance(5000);
    assert.equal((await f.run('accept', doc)).phase, 'accepted');
    f.restart();
    assert.equal((await f.run('source-settings')).editable, true);
    assert.equal((await f.run('authorize', {base, keyHash:proof})).allowed, true);
    assert.equal(decisionPosts(f).length, failure === 'before' ? 2 : 3);
  }
});

test('withdrawn settings can change locally without transferring credentials or restarting traffic', async () => {
  const f = fixture({decisions:true});
  const doc = grip(await acceptCurrent(f));
  await f.run('prepare-withdraw', doc);
  assert.equal((await f.run('withdraw', doc)).phase, 'withdrawn');
  const count = f.reads.length;
  const lan = 'http://192.168.1.8:8680';
  assert.match((await f.run('configure-source', {base:lan})).sourceError, /确认/);
  assert.equal((await f.run('configure-source', {base:lan, allowLAN:true})).sourceSaved, true);
  assert.deepEqual(await f.run('source-settings'), {editable:true, serviceBase:lan, hasToken:false, website:''});
  assert.equal((await f.run('configure-source', {base:lan, allowLAN:true, key:'replacement'})).sourceSaved, true);
  f.restart();
  assert.deepEqual(await f.run('source-settings'), {editable:true, serviceBase:lan, hasToken:true, website:''});
  assert.deepEqual(await f.run('clear-source-key'), {cleared:true});
  assert.equal((await f.run('source-settings')).hasToken, false);
  assert.equal((await f.run('refresh', {online:true})).phase, 'withdrawn');
  assert.equal((await f.run('diagnose')).state, 'agreement-required');
  assert.equal(f.reads.length, count);
});

test('changing a source during re-signing retires the old pending decision without contacting the new provider', async () => {
  for (const op of ['configure-source', 'clear-source-key']) {
    const f = fixture({decisions:true});
    const doc = grip(await acceptCurrent(f));
    await f.run('prepare-withdraw', doc);
    await f.run('withdraw', doc);
    await f.run('review-withdrawn');
    await f.run('prepare', doc);
    f.advance(5000);
    f.failPost('before');
    assert.equal((await f.run('accept', doc)).phase, 'sync-pending');
    const before = f.reads.length;
    const pending = structuredClone(f.memory['agreement.pending-consent.v1']);
    assert.equal((await f.run('configure-source', {base})).sourceSaved, true);
    assert.deepEqual(f.memory['agreement.pending-consent.v1'], pending, 'unchanged source retains the queued click');
    const edit = await f.run(op, op === 'configure-source' ? {base:'https://other.fixture.test'} : {});
    assert.ok(edit.cleared || edit.sourceSaved);
    assert.equal(f.memory['agreement.pending-consent.v1'], undefined);
    f.restart();
    f.failPost(undefined);
    f.advance(300001);
    assert.equal((await f.run('refresh', {online:true})).phase, 'withdrawal-unconfirmed');
    assert.equal((await f.run('diagnose')).state, 'agreement-required');
    assert.equal(f.reads.length, before);
  }
});

test('an older withdrawal keeps network operations locked until a re-sign receives confirmation', async () => {
  const f = fixture({decisions:true});
  const doc = grip(await acceptCurrent(f));
  await f.run('prepare-withdraw', doc);
  assert.equal((await f.run('withdraw', doc)).phase, 'withdrawn');
  const lock = 'agreement.settings-locked.v1', hold = 'agreement.withdrawal-hold.v1';
  assert.ok(f.writes.some(row => row[hold] === 'withdrawal-unconfirmed' && row[lock] === true));
  delete f.memory[lock]; // Earlier builds persisted only the hold.
  f.restart();
  await checkLocalOnlySource(f);
  f.offline();
  assert.equal((await f.run('review-withdrawn')).reviewFailed, true);
  await checkLocalOnlySource(f);
  f.online();
  assert.equal((await f.run('review-withdrawn')).canSign, true);
  await f.run('prepare', doc);
  f.advance(5000);
  f.failPost('before');
  assert.equal((await f.run('accept', doc)).phase, 'sync-pending');
  assert.equal(f.memory[hold], undefined);
  assert.equal(f.memory[lock], true);
  f.restart();
  await checkLocalOnlySource(f);
  f.failPost(undefined);
  f.advance(300001);
  const sync = f.run('refresh');
  const stale = f.run('clear-source-key');
  assert.equal((await sync).phase, 'accepted');
  assert.deepEqual(await stale, {cleared:false}, 'a stale write queued before confirmation remains blocked');
  assert.equal(f.memory[lock], undefined);
  const restored = await f.run('source-settings');
  assert.equal(restored.editable, true);
  assert.equal(restored.serviceBase, base);
  assert.equal(restored.hasToken, true);
});

test('private re-sign cannot authorize an early click, a stale decision, or a previous reader after restart', async () => {
  const f = fixture({ decisions:true });
  const doc = grip(await acceptCurrent(f));
  await f.run('prepare-withdraw', doc);
  assert.equal((await f.run('withdraw', doc)).phase, 'withdrawn');
  for (const cause of ['early', 'stale', 'restart']) {
    assert.equal((await f.run('review-withdrawn')).canSign, true);
    assert.equal((await f.run('prepare', doc)).canSign, true);
    const before = f.reads.length;
    f.advance(cause === 'early' ? 4999 : 5000);
    if (cause === 'restart') f.restart();
    if (cause === 'stale') { f.reviseDecision(true); f.reviseDecision(false); }
    assert.equal((await f.run('accept', doc)).phase, 'withdrawn');
    assert.equal((await f.authority()).state, 'withdrawn');
    assert.equal(decisionPosts(f).length, 2);
    if (cause !== 'stale') assert.equal(f.reads.length, before);
  }
});

test('stale read and a replayed click cannot accept after a device withdrawal', async () => {
  const f = fixture({ decisions:true });
  const pending = await f.run('refresh');
  await f.run('prepare', grip(pending), 'older');
  f.advance(5000);
  // Another client accepted then withdrew the same release before click.
  f.reviseDecision(true); f.reviseDecision(false);
  const stale = await f.run('accept', grip(pending), 'older');
  assert.equal(stale.phase,'pending');
  assert.equal(stale.resetReading,true);
  assert.equal(decisionPosts(f).length,0,'do not replay a stale intent or upgrade it to a new epoch');
  assert.equal((await f.run('authorize', {base,keyHash:proof})).allowed,false);
  await f.run('accept', grip(pending),'older');
  assert.equal(decisionPosts(f).length,0,'stale reader was discarded instead of retrying');
  await f.run('prepare', grip(pending), 'older');
  f.advance(5000);
  assert.equal((await f.run('accept', grip(pending),'older')).phase,'accepted');
  assert.equal(decisionPosts(f)[0].epoch,2);
  assert.equal(legacyPosts(f).length,0);
});

test('decision transport or receipt faults never silently downgrade to a legacy accept', async () => {
  const f = fixture({ decisions:true });
  const pending = await f.run('refresh');
  await f.run('prepare', grip(pending));
  f.advance(5000);
  f.failDecision(404); // Available at pre-click GET; POST route becomes unavailable.
  assert.notEqual((await f.run('accept', grip(pending))).phase,'accepted');
  assert.equal(legacyPosts(f).length,0);
  f.failDecision(0);
  await f.run('refresh');
  await f.run('prepare', grip(pending));
  f.advance(5000);
  f.badDecisionReceipt(true);
  assert.notEqual((await f.run('accept', grip(pending))).phase,'accepted');
  assert.equal(legacyPosts(f).length,0);
});

test('worker does not accept withdrawal messages from content, framed or wrong-origin contexts', async () => {
  const { registerAgreement } = await import('../src/extension-agreement-worker.js');
  let listener;
  const id = 'owned-fixture', origin = 'chrome-extension://' + id;
  const page = origin + '/extension-agreement.html';
  registerAgreement({
    storage: { local: {}, onChanged: { addListener() {} } },
    tabs: { onRemoved: { addListener() {} } },
    runtime: { id, getURL: () => page, onMessage: { addListener(fn) { listener = fn; } }, onInstalled: { addListener() {} } }
  }, base);
  const key = { kind:'chaoxing-plus:agreement', operation:'withdraw', version:'v1', hash:hash('owned') };
  const trustedShape = { id, url:page, origin, frameId:0, tab:{id:2}, documentId:'owned-doc' };
  for (const sender of [
    {...trustedShape,url:'https://owned.chaoxing.com/',origin:'https://owned.chaoxing.com'},
    {...trustedShape,frameId:1},
    {...trustedShape,origin:'null'},
    {...trustedShape,documentId:undefined},
    {...trustedShape,id:'different-extension'}
  ]) {
    assert.equal(listener(key,sender,()=>assert.fail('untrusted caller got a result')),false);
    assert.equal(listener({kind:key.kind, operation:'review-withdrawn'},sender,()=>assert.fail('untrusted caller could resume')),false);
  }
  assert.equal(listener({...key,epoch:2},trustedShape,()=>assert.fail('caller-supplied epoch accepted')),false);
});

test('embedded agreement panel has a scoped read-only worker route', async () => {
  const { registerAgreement } = await import('../src/extension-agreement-worker.js');
  const id = 'owned-panel', origin = 'chrome-extension://' + id;
  const route = origin + '/extension-agreement-panel.html';
  let listener;
  registerAgreement({
    storage: { local: { get: async () => ({ 'common.settings.device-id': 'existing-test-subject' }) },
      onChanged: { addListener() {} } },
    tabs: { onRemoved: { addListener() {} } },
    runtime: { id, getURL: path => origin + '/' + path, onMessage: { addListener(fn) { listener = fn; } },
      onInstalled: { addListener() {} } }
  }, base);
  const sender = { id, url: route, origin, frameId: 3, tab: { id: 2, url: 'https://owned.chaoxing.com/' }, documentId: 'frame' };
  const kind = 'chaoxing-plus:agreement';
  for (const denied of [
    { ...sender, frameId: 0 },
    { ...sender, url: route + '#forged' },
    { ...sender, origin: 'null' },
    { ...sender, tab: { id: 2, url: 'https://outside.invalid/' } }
  ]) assert.equal(listener({ kind, operation: 'panel-view' }, denied, () => assert.fail('untrusted pane')), false);
  const reply = await new Promise(resolve => assert.equal(listener({ kind, operation: 'panel-view' }, sender, resolve), true));
  assert.equal(reply, null, 'no trusted current view has been read yet');
  for (const operation of ['prepare', 'accept', 'prepare-withdraw', 'withdraw', 'configure-source']) {
    assert.equal(listener({ kind, operation }, sender, () => assert.fail('read-only pane cannot write')), false);
  }
});

test('worker only exposes non-secret source settings to the dedicated extension document', async () => {
  const { registerAgreement } = await import('../src/extension-agreement-worker.js');
  let listener;
  const id = 'owned-fixture', origin = 'chrome-extension://' + id;
  const courseUrl = 'https://owned.chaoxing.com/course';
  const sender = { id, origin, url: origin + '/extension-tiku-settings.html', frameId: 1,
    tab: { id: 2, url: courseUrl }, documentId: 'owned-settings-doc' };
  const memory = {
    'common.settings.tiku-adapter.baseurl': base + '/',
    'common.settings.tiku-adapter.key': key
  };
  registerAgreement({
    storage: { local: { get: names => Object.fromEntries(names.map(name => [name, memory[name]])) },
      onChanged: { addListener() {} } },
    tabs: { onRemoved: { addListener() {} } },
    runtime: { id, getURL: path => origin + '/' + path, onMessage: { addListener(fn) { listener = fn; } },
      onInstalled: { addListener() {} } }
  }, base);
  const message = { kind: 'chaoxing-plus:agreement', operation: 'source-settings' };
  for (const notSettings of [
    { ...sender, url: courseUrl, origin: 'https://owned.chaoxing.com', frameId: 0 },
    { ...sender, url: origin + '/extension-agreement.html', frameId: 0 },
    { ...sender, origin: 'null' },
    { ...sender, tab: { id: 2, url: 'https://unrelated.invalid/' } },
    { ...sender, documentId: undefined }
  ]) {
    for (const operation of ['source-settings', 'diagnose', 'configure-source', 'clear-source-key']) {
      assert.equal(listener({ ...message, operation, base, key }, notSettings,
        () => assert.fail('source settings rejected caller got a response')), false);
    }
  }
  for (const settings of [sender, { ...sender, frameId: 0, tab: { id: 2, url: sender.url } }]) {
    const safe = await new Promise(resolve => assert.equal(listener(message, settings, resolve), true));
    assert.deepEqual(safe, { serviceBase: base, editable: true, hasToken: true, website: new URL(base).origin + '/' });
  }
  const local = 'http://127.0.0.1:8060/subpath';
  const peek = () => new Promise(resolve => assert.equal(listener(message, sender, resolve), true));
  memory['common.settings.tiku-adapter.baseurl'] = local;
  assert.equal((await peek()).website, '', 'a raw storage change cannot approve a website');
  memory['agreement.approved-provider.v1'] = { base: local, rawBase: local, key };
  assert.deepEqual(await peek(), { serviceBase: local, editable: true, hasToken: true, website: 'http://127.0.0.1:8060/' });
  memory['common.settings.tiku-adapter.baseurl'] = 'javascript:alert(1)';
  assert.equal((await peek()).website, '', 'only an approved web origin may be opened');
  assert.equal(memory['common.settings.tiku-adapter.key'], key);
});
