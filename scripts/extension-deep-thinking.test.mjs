import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { runInNewContext } from 'node:vm';
import ts from '@typescript/typescript6';
import { registerDeepThinking } from '../src/extension-deep-thinking-worker.js';
import { DEEP_THINKING_KIND, readDeepThinkingState } from '../src/extension-deep-thinking.js';

const legacy = 'cx.new.study.deepThinking';
const oldOptions = 'common.settings.work-options';
const enabled = 'deepThinkingEnabled';
const prompted = 'hasPromptedDeepThinking';
const view = 'agreement.view.v1';
const ext = 'extension';
const origin = 'https://owned.chaoxing.com:123';
const extensionOrigin = 'chrome-extension://' + ext;
const extensionURL = page => extensionOrigin + '/' + page;
const settingsPage = 'extension-deep-thinking-settings.html';
const webDocument = (id = 1) => ({ id: ext, frameId: 0, origin, documentId: 'top-' + id,
  tab: { id, url: origin + '/settings' }, url: origin + '/settings' });
const embeddedDocument = (id = 1) => ({ ...webDocument(id), frameId: 3, documentId: 'settings-' + id,
  origin: extensionOrigin, url: extensionURL(settingsPage) });
const target = webDocument();
const trusted = embeddedDocument();
const providerKey = 'common.settings.tiku-adapter.key';

function workerFixture({ accepted = true, useSession = true } = {}) {
  const values = { [view]: { phase: accepted ? 'accepted' : 'pending', scope: 'owned-scope',
    document: { hash: 'owned-agreement-hash' } }, [providerKey]: 'owned-provider-key' };
  const writes = [];
  const windows = [];
  const session = {};
  let onMessage, onRemoved, failRead = false, failWrite = false;
  const chrome = {
    runtime: { id: ext, getURL: extensionURL, onMessage: { addListener(listener) { onMessage = listener; } } },
    windows: { create() { windows.push('create'); throw Error('settings must stay in the current page'); } },
    tabs: { onRemoved: { addListener(listener) { onRemoved = listener; } } },
    storage: {
      local: {
        async get(keys) {
          if (failRead) { failRead = false; throw Error('owned read failure'); }
          return Object.fromEntries(keys.map(key => [key, values[key]]));
        },
        async set(patch) {
          if (failWrite) { failWrite = false; throw Error('owned write failure'); }
          writes.push(patch);
          Object.assign(values, patch);
        },
      },
      ...(useSession ? { session: {
        async get(name) { return { [name]: structuredClone(session[name]) }; },
        async set(patch) { Object.assign(session, structuredClone(patch)); },
      } } : {}),
    },
  };
  const bind = () => registerDeepThinking(chrome);
  bind();
  const send = (body, sender) => new Promise(resolve => {
    if (!onMessage({ kind: DEEP_THINKING_KIND, ...body }, sender, resolve)) resolve(undefined);
  });
  const open = (sender = target, operation = 'open') => send({ operation }, sender);
  const inspect = (token, sender = trusted) => send({ operation: 'inspect', token }, sender);
  const choice = (token, value, sender = trusted) => send({ operation: 'choose', token, enabled: value }, sender);
  const change = (token, value, expected, sender = trusted) => send({ operation: 'change', token, enabled: value, expected }, sender);
  const release = (token, sender = target) => send({ operation: 'release', token }, sender);
  return { values, writes, windows, bind, send, open, inspect, choice, change, release, remove: id => onRemoved(id),
    failRead() { failRead = true; }, failWrite() { failWrite = true; } };
}

test('strict booleans distinguish old defaults, effective legacy true, explicit false and corrupt pairs', () => {
  for (const [raw, active, done] of [
    [{}, false, false],
    [{ [legacy]: false }, false, false],
    [{ [legacy]: true }, true, false],
    [{ [legacy]: false, [oldOptions]: { deepThinking: true } }, false, false],
    [{ [oldOptions]: { deepThinking: true } }, true, false],
    [{ [oldOptions]: { deepThinking: 'true' } }, false, false],
    [{ [legacy]: 'true', [oldOptions]: { deepThinking: true } }, false, false],
    [{ [enabled]: true }, false, false],
    [{ [enabled]: 'false', [prompted]: true }, false, false],
    [{ [enabled]: true, [prompted]: 'true', [legacy]: true }, false, false],
    [{ [prompted]: true, [legacy]: true }, false, false],
    [{ [enabled]: true, [prompted]: true, [legacy]: false }, true, true],
    [{ [enabled]: false, [prompted]: true, [legacy]: true }, false, true]
  ]) assert.deepEqual(readDeepThinkingState(raw), { enabled: active, prompted: done });
});

test('worker serializes fresh choices, applies one atomic write, protects later switch and retries failures', async () => {
  const worker = workerFixture({ accepted: false });
  const { values, writes, open, inspect, choice, change } = worker;
  assert.deepEqual(await open(), { opened: false });

  values[view].phase = 'accepted';
  values['common.settings.device-instance'] = 'owned-host-marker';
  assert.deepEqual(await open(), { opened: false });
  delete values['common.settings.device-instance'];
  values['common.settings.extension-enabled'] = false;
  assert.deepEqual(await open(), { opened: false });
  delete values['common.settings.extension-enabled'];
  const { token } = await open();
  assert.deepEqual(await inspect(token), { allowed: true, enabled: false, prompted: false });
  worker.failRead();
  assert.deepEqual(await choice(token, true), { saved: false });
  worker.failWrite();
  assert.deepEqual(await choice(token, true), { saved: false });
  assert.deepEqual(writes, []);
  assert.equal(Object.hasOwn(values, prompted), false);
  assert.deepEqual(await change(token, true, false), { saved: false });

  const second = embeddedDocument(2);
  const { token: another } = await open(webDocument(2));
  assert.deepEqual(await inspect(another, second), { allowed: true, enabled: false, prompted: false });
  assert.deepEqual(await Promise.all([choice(token, false), choice(another, true, second)]),
    [{ saved: true }, { saved: true }]); // Both receive confirmed state; only the first choice writes.
  assert.deepEqual(writes, [{ [enabled]: false, [prompted]: true, [legacy]: false }]);
  worker.bind(); // The session retains the exact frame grant; the durable first choice still wins.
  assert.deepEqual(await choice(token, true), { saved: true });
  assert.equal(writes.length, 1);
  assert.deepEqual(await change(another, true, true, second), { saved: false }, 'stale panel switch cannot revert another tab');
  assert.deepEqual(await change(token, true, false), { saved: true });
  assert.deepEqual(writes[1], { [enabled]: true, [prompted]: true, [legacy]: true });
  assert.deepEqual(worker.windows, []);
});

test('tool switch and withdrawal stop an existing dialog even when the last accepted view survives worker restart', async () => {
  for (const [key, value] of [
    ['common.settings.extension-enabled', false],
    ['agreement.withdrawal-hold.v1', 'withdrawal-unconfirmed'],
    ['agreement.withdrawal-hold.v1', 'withdrawn'],
    ['agreement.settings-locked.v1', true]
  ]) {
    const worker = workerFixture();
    const { token } = await worker.open();
    assert.equal((await worker.inspect(token)).allowed, true);
    worker.values[key] = value;
    worker.bind();
    assert.equal((await worker.inspect(token)).allowed, false);
    assert.deepEqual(await worker.choice(token, true), { saved: false });
    assert.deepEqual(await worker.open(webDocument(2)), { opened: false });
    assert.deepEqual(await worker.open(webDocument(2), 'prompt'), { opened: false });
    assert.deepEqual(worker.writes, []);
    assert.equal(worker.values[view].phase, 'accepted');
  }
});

test('a dialog opened before withdrawal cannot overwrite settings after a later re-sign', async () => {
  const worker = workerFixture();
  const { token } = await worker.open();
  assert.equal((await worker.inspect(token)).allowed, true);
  worker.values['agreement.diagnostics-withdrawal-fence.v1'] = crypto.randomUUID();
  worker.bind();
  assert.deepEqual(await worker.choice(token, true), {saved:false});
  assert.deepEqual(worker.writes, []);
  const fresh = await worker.open();
  assert.equal((await worker.inspect(fresh.token)).allowed, true);
});

test('actual getWorkOptions consumes the same canonical ordinary preference as the production control', () => {
  const src = readFileSync(new URL('../src/projects/common.ts', import.meta.url), 'utf8');
  const parsed = ts.createSourceFile('common.ts', src, ts.ScriptTarget.Latest, true);
  const getWorkOptions = parsed.statements.find(node => ts.isFunctionDeclaration(node) && node.name?.text === 'getWorkOptions');
  assert.ok(getWorkOptions);
  const code = ts.transpileModule(getWorkOptions.getText(parsed), { compilerOptions: { target: ts.ScriptTarget.ES2022 } }).outputText;
  let useBrowser = true;
  let state = readDeepThinkingState();
  let old = false;
  let oldFallback = true;
  const dependencies = {
    runtimeStore: { get: (key, fallback) => key === oldOptions ? { deepThinking: oldFallback, thread: 1 } : fallback },
    WORK_OPTIONS_KEY: oldOptions, defaultWorkOptions: {}, getStoredTikuAdapterConfig: () => ({}),
    DEFAULT_TIKU_BASE_URL: 'https://owned.invalid',
    resolveTikuAdapterBaseUrl: (_value, fallback) => fallback, getTikuAdapterConfigProblem: () => true,
    getStudySettingValue: (key, fallback) => key === 'deepThinking' ? old ?? fallback : fallback,
    usesBrowserAgreementGate: () => useBrowser, browserDeepThinkingEnabled: () => state.enabled
  };
  const read = Function(...Object.keys(dependencies), code + '\nreturn getWorkOptions;')(...Object.values(dependencies));
  assert.equal(read().deepThinking, false);
  state = readDeepThinkingState({ [enabled]: true, [prompted]: true, [legacy]: false });
  assert.equal(read().deepThinking, true);
  state = readDeepThinkingState({ [enabled]: false, [prompted]: true, [legacy]: true });
  old = true;
  assert.equal(read().deepThinking, false);
  useBrowser = false;
  assert.equal(read().deepThinking, true);
  old = false;
  assert.equal(read().deepThinking, false);
  old = undefined;
  assert.equal(read().deepThinking, true);
  oldFallback = false;
  assert.equal(read().deepThinking, false);
});


test('one automatic dialog holds a lease; only its bound extension document can mutate', async () => {
  const worker = workerFixture();
  const { values, send, open, inspect, choice, release } = worker;
  assert.equal(await send({ operation: 'open', enabled: true }, target), undefined);
  for (const sender of [
    { ...target, origin: 'https://another.invalid' },
    { ...target, url: 'https://outside.invalid/settings', origin: 'https://outside.invalid' },
    { ...target, id: 'another-extension' },
    { ...target, frameId: 2 },
    { ...target, documentId: undefined },
    { ...target, documentLifecycle: 'prerender' },
  ]) assert.equal(await open(sender), undefined);

  const [first, second] = await Promise.all([open(target, 'prompt'), open(webDocument(2), 'prompt')]);
  assert.equal(first.opened, true);
  assert.match(first.token, /^[a-f0-9-]{36}$/);
  assert.deepEqual(second, { opened: false });
  const { token } = first;
  assert.deepEqual(worker.windows, []);
  assert.deepEqual(await choice(token, true), { saved: false }, 'Writes never bind an unverified frame');
  assert.equal(await inspect('aaaaaaaa-bbbb-cccc-dddd-eeeeeeeeeeee'), null, 'Arbitrary embeds do not inherit an active first-party grant');
  assert.equal(await inspect(token, embeddedDocument(2)), null, 'Grants do not cross tab IDs');
  assert.equal(await inspect(token, { ...trusted, tab: { id: 1, url: 'https://other.chaoxing.com/settings' } }), null,
    'An allowed but different host origin cannot redeem this grant');
  assert.equal(await inspect(token, { ...trusted, tab: { id: 1, url: 'https://outside.invalid/' } }), undefined);
  for (const sender of [
    { ...trusted, id: 'external' }, { ...trusted, frameId: 0 }, target,
    { ...trusted, origin }, { ...trusted, url: extensionURL('popup.html') },
    { ...trusted, url: extensionURL(settingsPage + '#copy') }, { ...trusted, url: 'about:blank' },
    { ...trusted, tab: undefined }, { ...trusted, documentId: undefined },
    { ...trusted, documentLifecycle: 'cached' },
  ]) assert.equal(await inspect(token, sender), undefined);
  assert.equal(await choice(token, 'true'), undefined);
  assert.equal(await send({ operation: 'change', token, enabled: true }, trusted), undefined);
  assert.equal(await send({ operation: 'choose', enabled: true }, trusted), undefined);
  assert.equal(await send({ operation: 'choose', token, enabled: true }, target), undefined);

  assert.deepEqual(await inspect(token), { allowed: true, prompted: false, enabled: false });
  const frameCopy = { ...trusted, frameId: 4, documentId: 'wrong-frame-document' };
  assert.equal(await inspect(token, frameCopy), null);
  assert.deepEqual(await choice(token, true, frameCopy), { saved: false });
  await release(token, { ...target, documentId: 'wrong-top-document' });
  worker.bind();
  assert.deepEqual(await inspect(token), { allowed: true, prompted: false, enabled: false },
    'Session restore retains the exact lease; a different top document cannot release it');

  values[providerKey] = 'changed-provider-key';
  assert.deepEqual(await inspect(token), { allowed: false, prompted: false, enabled: false });
  assert.deepEqual(await choice(token, true), { saved: false }, 'Old rendered choices cannot be applied to a new scope');
  await release(token);
  assert.equal(await inspect(token), null, 'An exact release revokes the frame permit');
  const fresh = await open(webDocument(2), 'prompt');
  assert.equal(fresh.opened, true);
  assert.deepEqual(await inspect(fresh.token, embeddedDocument(2)), { allowed: true, prompted: false, enabled: false });
  worker.remove(2);
  assert.equal(await inspect(fresh.token, embeddedDocument(2)), null, 'Closing the owning tab revokes the permit');
  values[prompted] = true;
  values[enabled] = false;
  assert.deepEqual(await open(target, 'prompt'), { opened: false }, 'An existing choice suppresses the automatic guide');
  assert.deepEqual(worker.writes, []);
  assert.deepEqual(worker.windows, []);
});

test('same-tab navigation replaces an abandoned mount and accepts an exact pagehide release', async () => {
  const worker = workerFixture();
  const stale = await worker.open(target, 'prompt');
  const nextPage = { ...target, documentId: 'new-top-document' };
  const fresh = await worker.open(nextPage, 'prompt');
  assert.equal(fresh.opened, true, 'the old document may disappear before its frame mounts');
  assert.notEqual(fresh.token, stale.token);
  assert.equal(await worker.inspect(stale.token), null);
  await worker.release(fresh.token, { ...nextPage, documentLifecycle: 'pending_deletion' });
  assert.equal((await worker.open(webDocument(2), 'prompt')).opened, true);
});

test('if session storage is unavailable an MV3 restart cannot revive an in-memory permit', async () => {
  const worker = workerFixture({ useSession: false });
  const { token } = await worker.open();
  assert.deepEqual(await worker.inspect(token), { allowed: true, prompted: false, enabled: false });
  worker.bind();
  assert.equal(await worker.inspect(token), null);
  assert.deepEqual(await worker.choice(token, true), { saved: false });
  assert.deepEqual(worker.writes, []);
});

test('effective preference is invalidated on relevant change and BFCache restore until authoritative read succeeds', async () => {
  const source = readFileSync(new URL('../src/runtime/deep-thinking-guide.ts', import.meta.url), 'utf8');
  const compiled = ts.transpileModule(source, { compilerOptions: {
    target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.CommonJS
  } }).outputText;
  let readFailure = false;
  let stored = { [enabled]: true, [prompted]: true, [legacy]: true };
  let writes = 0;
  let reads = 0;
  const listeners = new Set();
  const window = new EventTarget();
  window.top = window;
  const chrome = { storage: {
    local: { async get() { reads++; if (readFailure) throw Error('owned read failure'); return stored; }, async set() { writes++; } },
    onChanged: { addListener(fn) { listeners.add(fn); }, removeListener(fn) { listeners.delete(fn); } }
  } };
  const api = {};
  runInNewContext(compiled, { exports: api, window, chrome, location: { href: target.url },
    setTimeout, clearTimeout,
    require(name) {
      if (name === '../extension-deep-thinking.js') return { DEEP_THINKING_KIND, DEEP_THINKING_KEYS: [enabled, prompted, legacy, oldOptions],
        isDeepThinkingTarget: () => true, readDeepThinkingState };
      if (name === './agreement-gate.js') return { browserExtensionRuntime: () => ({}) };
      throw new Error('unexpected import: ' + name);
    }
  });
  const enabledNow = () => api.browserDeepThinkingEnabled();
  const settle = () => new Promise(resolve => setImmediate(resolve));
  await api.startBrowserDeepThinking();
  const initial = enabledNow();
  stored = { [enabled]: false, [prompted]: true, [legacy]: false };
  readFailure = true;
  for (const listener of listeners) listener({ [enabled]: true }, 'local');
  const afterChangeDuringRead = enabledNow();
  await settle();
  const afterChangedReadFailure = enabledNow();
  readFailure = false;
  let readsBeforeFocus = reads;
  window.dispatchEvent(new Event('focus'));
  await settle();
  const recoveredOff = enabledNow();
  const retriedChangedRead = reads > readsBeforeFocus;
  stored = { [enabled]: true, [prompted]: true, [legacy]: true };
  for (const listener of listeners) listener({ [enabled]: true }, 'local');
  await settle();
  const restoredTrue = enabledNow();

  window.dispatchEvent(new Event('pagehide'));
  const detached = listeners.size;
  const hidden = enabledNow();
  readFailure = true;
  stored = { [enabled]: false, [prompted]: true, [legacy]: false };
  window.dispatchEvent(new Event('pageshow'));
  await settle();
  const afterRestoreReadFailure = enabledNow();
  readFailure = false;
  readsBeforeFocus = reads;
  window.dispatchEvent(new Event('focus'));
  await settle();
  const recoveredAfterRestore = enabledNow();
  const retriedRestoredRead = reads > readsBeforeFocus;
  window.dispatchEvent(new Event('pagehide'));
  assert.deepEqual({ initial, afterChangeDuringRead, afterChangedReadFailure, recoveredOff, restoredTrue,
    detached, hidden, afterRestoreReadFailure, recoveredAfterRestore, retriedChangedRead, retriedRestoredRead, writes, durable: stored }, {
    initial: true, afterChangeDuringRead: false, afterChangedReadFailure: false, recoveredOff: false, restoredTrue: true,
    detached: 0, hidden: false, afterRestoreReadFailure: false, recoveredAfterRestore: false,
    retriedChangedRead: true, retriedRestoredRead: true, writes: 0,
    durable: { [enabled]: false, [prompted]: true, [legacy]: false }
  });
});

test('automatic choice waits for consent and a visible tab, and opens at most once per document', async () => {
  const source = readFileSync(new URL('../src/runtime/deep-thinking-guide.ts', import.meta.url), 'utf8');
  const compiled = ts.transpileModule(source, { compilerOptions: {
    target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.CommonJS
  } }).outputText;
  const window = new EventTarget();
  window.top = window;
  const mounted = [];
  const frames = [];
  const sentToFrame = [];
  const shadowModes = [];
  const element = tag => {
    const node = Object.assign(new EventTarget(), {
      tag, children: [], append(...children) { this.children.push(...children); }, setAttribute() {},
      remove() { mounted.splice(mounted.indexOf(node), 1); },
      attachShadow({ mode }) { shadowModes.push(mode); return element('shadow'); },
      showModal() { node.open = true; },
      close() { node.open = false; },
    });
    if (tag === 'iframe') {
      node.contentWindow = { postMessage: (...args) => sentToFrame.push(args) };
      frames.push(node);
    }
    return node;
  };
  const document = Object.assign(new EventTarget(), {
    visibilityState: 'hidden', documentElement: {}, body: { append: node => mounted.push(node) }, createElement: element,
  });
  class MutationObserver { observe() {} disconnect() {} }
  const presentation = new EventTarget();
  let accepted = false;
  let canOpen = false;
  presentation.isAccepted = () => accepted;
  const operations = [];
  const tokens = [];
  const api = {};
  runInNewContext(compiled, {
    exports: api, window, document, location: { href: target.url }, setTimeout, clearTimeout, MutationObserver,
    __CXPLUS_AGREEMENT_PRESENTATION__: presentation,
    chrome: {
      storage: { local: { get: async () => ({}) }, onChanged: { addListener() {}, removeListener() {} } },
      runtime: { async sendMessage({ operation, token }) {
        operations.push(operation);
        if (operation === 'release') { tokens.push(token); return null; }
        return canOpen ? { opened: true, token: 'owned-inline-permit' } : { opened: false };
      } },
    },
    require(name) {
      if (name === '../extension-deep-thinking.js') return {
        DEEP_THINKING_KIND, DEEP_THINKING_KEYS: [], DEEP_THINKING_SETTINGS_PAGE: settingsPage,
        isDeepThinkingTarget: () => true, readDeepThinkingState,
      };
      if (name === './agreement-gate.js') return { browserExtensionRuntime: () => ({ getURL: extensionURL }) };
      throw new Error('unexpected import: ' + name);
    },
  });
  await api.startBrowserDeepThinking();
  assert.deepEqual(operations, []);
  accepted = true;
  presentation.dispatchEvent(new Event('change'));
  assert.deepEqual(operations, []);
  document.visibilityState = 'visible';
  document.dispatchEvent(new Event('visibilitychange'));
  window.dispatchEvent(new Event('focus'));
  assert.deepEqual(operations, ['prompt'], 'simultaneous events may only request one dialog');
  await new Promise(resolve => setImmediate(resolve));
  canOpen = true;
  window.dispatchEvent(new Event('focus'));
  await new Promise(resolve => setImmediate(resolve));
  presentation.dispatchEvent(new Event('change'));
  assert.deepEqual(operations, ['prompt', 'prompt'], 'focus can retry one failed attempt, not a successful one');
  assert.equal(mounted.length, 1);
  assert.deepEqual(shadowModes, ['closed']);
  assert.equal(frames[0].src, extensionURL(settingsPage), 'no activation token is put in the URL');
  frames[0].dispatchEvent(new Event('load'));
  assert.equal(sentToFrame.length, 1);
  assert.equal(sentToFrame[0][0].token, 'owned-inline-permit');
  assert.equal(sentToFrame[0][1], extensionOrigin);
  assert.equal(await api.openBrowserDeepThinkingSettings(), true);
  assert.deepEqual(operations, ['prompt', 'prompt'], 'manual open reuses the already mounted dialog');
  const message = (messageOrigin, source, action) => window.dispatchEvent(Object.assign(new Event('message'), {
    origin: messageOrigin, source, data: { kind: DEEP_THINKING_KIND, action },
  }));
  message(origin, frames[0].contentWindow, 'close');
  message(extensionOrigin, {}, 'close');
  assert.equal(mounted.length, 1, 'ignores close messages without exact frame and origin');
  message(extensionOrigin, frames[0].contentWindow, 'close');
  assert.equal(mounted.length, 0);
  assert.deepEqual(tokens, ['owned-inline-permit']);
  assert.equal(await api.openBrowserDeepThinkingSettings(), true);
  assert.deepEqual(operations, ['prompt', 'prompt', 'release', 'open']);
  window.dispatchEvent(new Event('pagehide'));
  assert.equal(mounted.length, 0);
  assert.deepEqual(operations, ['prompt', 'prompt', 'release', 'open', 'release']);
});


test('regular popup initializes its original module during document load; trusted choice has a separate document', () => {
  const readSource = name => readFileSync(new URL('../src/' + name, import.meta.url), 'utf8');
  const modules = html => Array.from(html.matchAll(/<script type="module" src="([^"]+)"><\/script>/g), match => match[1]);
  const popup = readSource('popup.html');
  assert.deepEqual(modules(popup), ['./popup.js'], 'the regular popup must not defer initialization to a dynamic import');
  assert.doesNotMatch(popup, /id="deep-thinking-settings"/);
  const settings = readSource('extension-deep-thinking-settings.html');
  assert.deepEqual(modules(settings), ['./extension-deep-thinking-settings.js']);
  assert.match(settings, /id="deep-thinking-settings"/);
  assert.doesNotMatch(readSource('extension-deep-thinking-settings.js'), /import\(['"]\.\/popup\.js['"]\)/);
});
