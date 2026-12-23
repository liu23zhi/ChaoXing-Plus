import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { runInNewContext } from 'node:vm';
import { loadCompiledTypeScriptModule } from './test-helpers/load-compiled-typescript.mjs';

test('the isolated settings bridge waits for withdrawal state and rejects an older startup snapshot', async () => {
  const key = 'cx.new.study.enableAnswer';
  const lock = 'agreement.settings-locked.v1';
  const events = new Map(), reads = [], writes = [];
  let changed;
  // Leave the document in loading state so storage can deliver its change
  // notification before the initial asynchronous get has returned.
  const scope = {
    window: { addEventListener() {} }, mountCxAgreement() {}, btoa, Event, CustomEvent,
    location: { href: 'https://school.chaoxing.com/' },
    document: {
      documentElement: { setAttribute() {}, removeAttribute() {} }, readyState: 'loading',
      addEventListener(name, listener) { events.set(name, listener); },
      dispatchEvent() {}, querySelectorAll: () => []
    },
    chrome: { runtime: {}, storage: {
      onChanged: { addListener(listener) { changed = listener; } },
      local: { get(keys, reply) { reads.push(reply); }, set(values) { writes.push(values[key]); } }
    } }
  };
  runInNewContext(await readFile(new URL('../src/extension-entry.js', import.meta.url), 'utf8'), scope);
  const edit = () => events.get('chaoxing-plus:shared-store-sync')({ detail: { [key]: false } });
  edit();
  assert.deepEqual(writes, [], 'no answer settings writes before the first snapshot');
  changed({ [lock]: { newValue: true } }, 'local');
  reads.shift()({});
  edit();
  assert.deepEqual(writes, [], 'a stale snapshot cannot unlock the bridge');
  changed({ [lock]: { oldValue: true } }, 'local');
  edit();
  assert.deepEqual(writes, []);
  reads.shift()({});
  edit();
  assert.deepEqual(writes, [false], 'a fresh snapshot with both markers absent restores editing');
});

test('the ordinary native bridge validates the literal host input before exposing a personal token', async () => {
  const code = (await Promise.all(['ordinary-provider.js', 'extension-entry.js'].map(name =>
    readFile(new URL('../src/' + name, import.meta.url), 'utf8')))).join('\n');
  const provider = 'common.settings.tiku-adapter.baseurl', credential = 'common.settings.tiku-adapter.key';
  const base = 'http://127.0.0.1:8060', token = 'tk_fixture';
  function boot(raw, overrides = {}) {
    const host = { [provider]: raw, [credential]: token, 'common.settings.device-id': 'fixture',
      'common.settings.device-instance': '01234567-89ab-4cde-8f01-23456789abcd', ...overrides };
    const scope = {
      window: new EventTarget(), mountCxAgreement() {}, btoa, Event, EventTarget, CustomEvent, URL,
      location: { href: 'https://fixture.chaoxing.com/' },
      document: { documentElement: { removeAttribute() {} }, readyState: 'loading',
        addEventListener() {}, dispatchEvent() {}, querySelectorAll: () => [] },
      chrome: {
        runtime: { getManifest: () => ({ version_name: '普通 Windows 原生通道 v1', permissions: ['nativeMessaging'] }) },
        storage: { local: { get(_keys, reply) { reply(host); } } }
      }
    };
    runInNewContext(code, scope);
    const bridge = scope.__CXPLUS_PRIVATE_SETTINGS__;
    assert.equal(bridge.get(credential), undefined);
    bridge.nativeAuthorization(true);
    return bridge;
  }
  for (const [raw, canonical] of [
    ['http://10.10.4.7:8680', 'http://10.10.4.7:8680'],
    ['http://[::1]:8060', 'http://[::1]:8060'],
    ['http://[FC01:0:0::a]:8680/api', 'http://[fc01::a]:8680'],
    ['http://[fe80::1]:8680', 'http://[fe80::1]:8680'],
    ['http://172.16.0.1:8680', 'http://172.16.0.1:8680'],
    ['http://192.168.1.10:8680/api/', 'http://192.168.1.10:8680'],
    [base, base], [base + '/adapter-service/', base], ['HTTP://127.0.0.1:80/API', 'http://127.0.0.1'],
    ['HTTPS://FIXTURE.invalid:443/api/', 'https://fixture.invalid']
  ]) {
    const bridge = boot(raw);
    assert.equal(bridge.get(provider), canonical);
    assert.equal(bridge.get(credential), token);
  }
  for (const raw of ['http://192.168.001.1', 'http://172.32.0.1', 'http://10.0.0.1:080',
    'http://[::ffff:127.0.0.1]', 'http://[::ffff:7f00:1]', 'http://[::1]:080',
    'http://[fe80::1%25eth0]:8680', 'http://[2001:db8::1]', 'http://[fec0::2]', 'http://[::]', 'http://private.lan', 'http://fixture.invalid', 'http://127.1:8060', 'http://127.0.0.1:0080',
    'http://127.0.0.1:65536', 'http://user@127.0.0.1', base + '/other', base + '?']) {
    assert.equal(boot(raw).get(credential), undefined);
  }
  for (const overrides of [{ [credential]: 'sr_fixture' }, { 'common.settings.device-instance': 'invalid' },
    { 'common.settings.device-id': '' }, { 'common.settings.tiku-adapter.script-identity': 'script' }]) {
    assert.equal(boot(base, overrides).locked(), true);
  }
});

test('the ordinary native bridge unlocks a signed tokenless host profile with an empty credential', async () => {
  const code = (await Promise.all(['ordinary-provider.js', 'extension-entry.js'].map(name =>
    readFile(new URL('../src/' + name, import.meta.url), 'utf8')))).join('\n');
  const base = 'http://127.0.0.1:8060';
  const scope = {
    window: new EventTarget(), mountCxAgreement() {}, btoa, Event, EventTarget, CustomEvent, URL,
    location: { href: 'https://fixture.chaoxing.com/' },
    document: { documentElement: { removeAttribute() {} }, readyState: 'loading',
      addEventListener() {}, dispatchEvent() {}, querySelectorAll: () => [] },
    chrome: {
      runtime: { getManifest: () => ({ version_name: '普通 Windows 原生通道 v1', permissions: ['nativeMessaging'] }) },
      storage: { local: { get(_keys, reply) { reply({
        'common.settings.tiku-adapter.baseurl': base,
        'common.settings.tiku-adapter.key': '',
        'common.settings.device-id': 'fixture',
        'common.settings.device-instance': '01234567-89ab-4cde-8f01-23456789abcd'
      }); } } }
    }
  };
  runInNewContext(code, scope);
  const bridge = scope.__CXPLUS_PRIVATE_SETTINGS__;
  bridge.nativeAuthorization(true);
  assert.equal(bridge.get('common.settings.tiku-adapter.baseurl'), base);
  assert.equal(bridge.get('common.settings.tiku-adapter.key'), '');
  assert.equal(bridge.locked(), false);
});

test('ordinary packaged browser gate stops the real task, synchronous, AI and evidence entry points before fetch', async () => {
  const old = { window: globalThis.window, document: globalThis.document, chrome: globalThis.chrome, online: globalThis.navigator, fetch: globalThis.fetch };
  const events = new EventTarget();
  const requests = [];
  Object.defineProperty(globalThis, 'window', { configurable: true, value: new EventTarget() });
  Object.defineProperty(globalThis, 'document', { configurable: true, value: events });
  Object.defineProperty(globalThis, 'navigator', { configurable: true, value: { onLine: true } });
  globalThis.__CXPLUS_BROWSER_AGREEMENT_GATE__ = true;
  globalThis.fetch = async (url, opts) => {
    requests.push({ url, method: opts.method });
    return Response.json({ success: true, data: { taskId: 't1' } });
  };
  try {
    const { requestTikuAdapterSearchTask, createTikuAdapterAnswererWrapper, requestTikuAdapterAIFallback, requestTikuAdapterAnswerEvidence } =
      await loadCompiledTypeScriptModule('src/projects/tiku-adapter-config.ts');
    const config = { baseurl: 'https://tiku.fixture.test', key: 'fixture-key', asyncSearch: false };
    const wrapper = createTikuAdapterAnswererWrapper(config);
    const gateOps = [];
    let allowed = false, revokeDuringAdmission = false;
    Object.defineProperty(globalThis, 'chrome', { configurable: true, value: {
      runtime: { id: 'owned-fixture', sendMessage: async ({ operation }) => {
        gateOps.push(operation);
        if (operation === 'admit-device') {
          if (revokeDuringAdmission) allowed = false;
          return { deviceId: 'fixture-device', clientInstance: 'a37f6e93-7a24-41b5-a50a-441726fbf602' };
        }
        assert.equal(operation, 'authorize');
        return { allowed };
      } }
    } });
    await assert.rejects(requestTikuAdapterSearchTask(config, {}), /阅读并同意/);
    await assert.rejects(wrapper.executeRequest({ data: {}, timeoutMs: 500 }), /阅读并同意/);
    await assert.rejects(requestTikuAdapterAIFallback(config, { title: 'fixture' }), /阅读并同意/);
    await assert.rejects(requestTikuAdapterAnswerEvidence(config, { title: 'fixture', evidence: {} }), /阅读并同意/);
    assert.equal(requests.length, 0);
    assert.ok(!gateOps.includes('admit-device'), 'denied calls must not initiate device admission');
    allowed = true;
    revokeDuringAdmission = true;
    const before = gateOps.length;
    await assert.rejects(requestTikuAdapterAnswerEvidence(config, { title: 'fixture', evidence: {} }), /阅读并同意/);
    assert.deepEqual(gateOps.slice(before), ['authorize', 'admit-device', 'authorize']);
    assert.equal(requests.length, 0, 'a change while admission is pending cannot send evidence');
    revokeDuringAdmission = false;
    allowed = true;
    await wrapper.executeRequest({ data: {}, timeoutMs: 500 });
    assert.deepEqual(requests, [{ url: config.baseurl + '/api/search', method: 'POST' }]);
    globalThis.__CXPLUS_BROWSER_AGREEMENT_GATE__ = false;
    allowed = false;
    await wrapper.executeRequest({ data: {}, timeoutMs: 500 });
    assert.equal(requests.length, 2, 'the injected non-extension build does not participate');
  } finally {
    delete globalThis.__CXPLUS_BROWSER_AGREEMENT_GATE__;
    Object.defineProperty(globalThis, 'window', { configurable: true, value: old.window });
    Object.defineProperty(globalThis, 'document', { configurable: true, value: old.document });
    Object.defineProperty(globalThis, 'navigator', { configurable: true, value: old.online });
    globalThis.fetch = old.fetch;
    if (old.chrome) Object.defineProperty(globalThis, 'chrome', { configurable: true, value: old.chrome });
    else delete globalThis.chrome;
  }
});

test('packaging uses the same consent renderer for the MV3 target pages and the internal install page', async () => {
  const build = await readFile('build.mjs', 'utf8');
  const worker = await readFile('src/extension-worker.js', 'utf8');
  const html = await readFile('src/extension-agreement.html', 'utf8');
  assert.match(build, /['"]extension-agreement-view\.js['"].*['"]extension-agreement-content\.js['"]/s);
  assert.match(worker, /registerAgreement/);
  assert.match(html, /extension-agreement-view\.js/);
  assert.match(html, /extension-agreement-content\.js/);
});

test('ordinary answer application and final save/submit revalidate even if work started before an update', async () => {
  const source = await readFile('src/projects/cx.ts', 'utf8');
  const chapter = source.slice(source.indexOf('  async chapter('), source.indexOf('function getWorkOrExamTitleSelector'));
  assert.match(chapter, /work: async \(ctx\) => \{\s*await requireTikuWorkAgreement\(\)/);
  assert.match(chapter, /const performChapterAction = async[^]*?await requireTikuWorkAgreement\(\)[^]*?checkChapterTask\(\)/);
  assert.match(chapter, /const saveChapter = async[^]*?await requireTikuWorkAgreement\(\)[^]*?resolveChapterAction\('noSubmit'\)/);
  const homework = source.slice(source.indexOf('  const createWorkOrExamWorker ='), source.indexOf('  async function retryUnfinishedWorkOrExamQuestionAtIndex'));
  assert.match(homework, /work: async \(ctx\) => \{\s*await requireTikuWorkAgreement\(\)/);
  assert.match(source, /await waitForTabAnswerContinue\(\);\s*await requireTikuWorkAgreement\(\);\s*if \(shouldSubmit\)/);
});

for (const mode of ['extension', 'ordinary native', 'ordinary native loopback']) {
  test(mode + ' status, health and polling need a current grant for each network read', async t => {
    const native = mode !== 'extension';
    const names = ['chrome', 'window', 'navigator', 'fetch', '__CXPLUS_BROWSER_AGREEMENT_GATE__', '__CXPLUS_ORDINARY_NATIVE__',
      '__CXPLUS_PRIVATE_SETTINGS__'];
    const previous = names.map(k => [k, Object.getOwnPropertyDescriptor(globalThis, k)]);
    t.after(() => {
      for (const [k, old] of previous) {
        if (old) Object.defineProperty(globalThis, k, old);
        else delete globalThis[k];
      }
    });
    const baseurl = mode === 'ordinary native loopback' ? 'http://127.0.0.1:8060' : 'https://owned.fixture.invalid/provider';
    const key = 'tk_owned-key';
    const id = '87b7affd-0846-48d7-b169-bb5caf48eb81';
    const identity = { deviceId: 'owned-device', clientInstance: id };
    const sent = [], checks = [];
    let allowed = false, revokeAt = '', revision = 1, onAuthorize;
    Object.defineProperty(globalThis, 'window', { configurable: true, value: new EventTarget() });
    Object.defineProperty(globalThis, 'navigator', { configurable: true, value: { onLine: true } });
    globalThis.__CXPLUS_BROWSER_AGREEMENT_GATE__ = true;
    globalThis.__CXPLUS_ORDINARY_NATIVE__ = native;
    globalThis.__CXPLUS_PRIVATE_SETTINGS__ = {
      has: () => true, revision: () => revision, set: () => assert.fail('no new identity'),
      get: k => ({ 'common.settings.device-id': identity.deviceId, 'common.settings.device-instance': native ? id : '',
        'common.settings.tiku-adapter.baseurl': baseurl, 'common.settings.tiku-adapter.key': key })[k]
    };
    globalThis.chrome = { runtime: { id: 'owned', async sendMessage(message) {
      if (message.operation === 'admit-device') return identity;
      checks.push(message);
      onAuthorize?.();
      return { allowed };
    } } };
    globalThis.fetch = async (url, init) => {
      const path = url.slice(baseurl.length);
      sent.push(path);
      assert.equal(init.headers.Authorization, 'Bearer ' + key);
      assert.equal(init.headers['X-Device-Id'], identity.deviceId);
      assert.equal(init.headers['X-Client-Mode'], native ? 'native_browser' : 'extension');
      assert.equal(init.headers['X-Agreement-Device'], undefined);
      assert.equal(init.redirect, 'error');
      if (path === revokeAt) allowed = false;
      if (path === '/api/search/health') return Response.json({ success: true, status: 'succeeded', taskId: 'probe',
        statusUrl: baseurl + '/api/search/status?taskId=probe' });
      if (path === '/api/search/status?taskId=probe') return Response.json({ success:true, status:'succeeded',
        taskId:'probe', result:{ answer:{} } });
      if (path === '/api/search/tasks') return Response.json({ success:true, status:'pending', taskId:'started',
        statusUrl:baseurl + '/api/search/status?taskId=started' });
      return Response.json({ status:'healthy', retained: 0, searchPoints: [] });
    };
    const http = await loadCompiledTypeScriptModule('src/projects/status-panel-http.ts');
    const cfg = await loadCompiledTypeScriptModule('src/projects/tiku-adapter-config.ts');
    const refresh = http.createServiceStatusHttpFetcher({
      getConfig: () => ({ baseurl, accessKey:key, revision }),
      includeSearchHistory: true, requester:http.fetchServiceStatusRequester
    });
    const current = () => refresh({ now:Date.now() });
    const denied = await current();
    assert.deepEqual(sent, [], 'cached device information is not a grant for server status');
    assert.equal(denied.kind, 'agreement-required');
    assert.equal((await cfg.testTikuAdapterConfig({baseurl,key})).state, 'agreement-required');
    const { gmRequest } = await loadCompiledTypeScriptModule('src/runtime/gm.ts');
    await assert.rejects(gmRequest(baseurl + '/api/search', { headers: { Authorization: 'Bearer ' + key } }), /阅读并同意/);
    assert.deepEqual(sent, []);
    allowed = true;
    if (native) {
      const { hasTikuAgreement } = await loadCompiledTypeScriptModule('src/runtime/agreement-gate.ts');
      const before = checks.length;
      assert.equal(await hasTikuAgreement('https://other.invalid', key), false);
      assert.equal(await hasTikuAgreement('http://127.0.0.1:8061', key), false);
      assert.equal(await hasTikuAgreement('http://127.1:8060', key), false);
      assert.equal(await hasTikuAgreement(baseurl, 'another-fixture'), false);
      assert.equal(checks.length, before, 'the host boolean cannot authorize a substituted provider or credential');
    }
    revokeAt = '/api/service-status/summary';
    assert.equal((await current()).kind, 'agreement-required');
    assert.deepEqual(sent.splice(0), [revokeAt], 'withdrawal during the summary must suppress the series and its previous data');
    allowed = true;
    revokeAt = '';
    onAuthorize = () => revision++;
    assert.equal(await current(), null);
    assert.deepEqual(sent, [], 'an old provider cannot receive a request after a source change during authorization');
    onAuthorize = undefined;
    await current();
    assert.deepEqual(sent.splice(0), ['/api/service-status/summary','/api/service-status/series']);
    assert.equal((await cfg.testTikuAdapterConfig({baseurl,key})).state, 'ok');
    assert.deepEqual(sent.splice(0), ['/api/search/health']);
    revokeAt = '/api/search/tasks';
    await assert.rejects(cfg.requestTikuAdapterSearchTask({baseurl,key}, {}, {
      pollIntervalMs: 1, maxConsecutiveFailures: 1, retryAttempts: 1, statusTimeoutMs: 500, healthProbeDelayMs: 0
    }));
    assert.deepEqual(sent, ['/api/search/health', '/api/search/status?taskId=probe', '/api/search/tasks']);
    assert.ok(checks.every(c => c.operation === 'authorize' && (native ? !('base' in c || 'keyHash' in c) : c.base === baseurl)));
  });
}
