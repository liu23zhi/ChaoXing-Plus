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
const target = { id: ext, frameId: 0, tab: { id: 1 }, url: 'https://owned.chaoxing.com:123/settings' };
const extensionURL = page => 'chrome-extension://' + ext + '/' + page;
const trusted = { ...target, url: extensionURL('extension-deep-thinking-settings.html') };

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
  const values = { [view]: { phase: 'pending' } };
  const writes = [];
  let onMessage;
  let failRead = false;
  let failWrite = false;
  const chrome = {
    runtime: { id: ext, getURL: extensionURL, onMessage: { addListener(listener) { onMessage = listener; } } },
    storage: { local: {
      async get(keys) {
        if (failRead) { failRead = false; throw Error('owned read failure'); }
        return Object.fromEntries(keys.map(key => [key, values[key]]));
      },
      async set(patch) {
        if (failWrite) { failWrite = false; throw Error('owned write failure'); }
        writes.push(patch);
        Object.assign(values, patch);
      }
    } }
  };
  bind();
  function bind() { registerDeepThinking(chrome); }
  const send = (message, sender = trusted) => new Promise(resolve => {
    const handled = onMessage({ kind: DEEP_THINKING_KIND, ...message }, sender, resolve);
    if (!handled) resolve(undefined);
  });
  const choice = value => ({ operation: 'choose', enabled: value });
  const change = (value, expected) => ({ operation: 'change', enabled: value, expected });
  for (const sender of [
    { ...trusted, id: 'external' }, { ...trusted, frameId: 1 }, target,
    { ...trusted, url: extensionURL('popup.html') }, { ...trusted, url: extensionURL('popup.html#deep-thinking') },
    { ...trusted, url: extensionURL('extension-agreement.html') },
    { ...trusted, url: 'about:blank' }, { ...trusted, tab: undefined }
  ]) assert.equal(await send(choice(true), sender), undefined);
  assert.equal(await send(choice('true')), undefined);
  assert.equal(await send({ operation: 'change', enabled: true }), undefined);
  assert.deepEqual(await send(choice(true)), { saved: false });

  values[view].phase = 'accepted';
  values['common.settings.device-instance'] = 'owned-host-marker';
  assert.deepEqual(await send(choice(true)), { saved: false });
  delete values['common.settings.device-instance'];
  values['common.settings.extension-enabled'] = false;
  assert.deepEqual(await send(choice(true)), { saved: false });
  delete values['common.settings.extension-enabled'];
  failRead = true;
  assert.deepEqual(await send(choice(true)), { saved: false });
  failWrite = true;
  assert.deepEqual(await send(choice(true)), { saved: false });
  assert.deepEqual(writes, []);
  assert.equal(Object.hasOwn(values, prompted), false);
  assert.deepEqual(await send(change(true, false)), { saved: false });

  assert.deepEqual(await Promise.all([send(choice(false)), send(choice(true), { ...trusted, tab: { id: 2 } })]),
    [{ saved: true }, { saved: true }]); // both receive confirmed state, only the first choice writes
  assert.deepEqual(writes, [{ [enabled]: false, [prompted]: true, [legacy]: false }]);
  bind(); // MV3 worker restarted; durable choice still wins over a stale prompt.
  await send(choice(true));
  assert.equal(writes.length, 1);
  assert.deepEqual(await send(change(true, true)), { saved: false }, 'stale panel switch cannot revert another tab');
  assert.deepEqual(await send(change(true, false)), { saved: true });
  assert.deepEqual(writes[1], { [enabled]: true, [prompted]: true, [legacy]: true });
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


test('web documents can request one trusted popup but cannot persist a preference', async () => {
  let listener;
  let persisted = false;
  let openId;
  const values = { [view]: { phase: 'pending' } };
  const session = {};
  const opened = [];
  const focused = [];
  const chrome = {
    runtime: { id: ext, getURL: extensionURL, onMessage: { addListener(fn) { listener = fn; } } },
    windows: {
      async create(config) {
        opened.push(config);
        openId = opened.length;
        return { id: openId };
      },
      async get(id) { if (openId !== id) throw Error('Closed'); },
      async update(id, config) { await this.get(id); focused.push(config); },
    },
    storage: {
      local: { async get() { return values; }, async set() { persisted = true; } },
      session: { async get() { return session; }, async set(patch) { Object.assign(session, patch); } },
    },
  };
  registerDeepThinking(chrome);
  const send = (body, sender = target) => new Promise(resolve => {
    if (!listener({ kind: DEEP_THINKING_KIND, ...body }, sender, resolve)) resolve(undefined);
  });
  const direct = await send({ operation: 'choose', enabled: true });
  const mixed = await send({ operation: 'open', enabled: true });
  assert.equal(direct, undefined);
  assert.equal(mixed, undefined);
  assert.deepEqual(await send({ operation: 'prompt' }), { opened: false });
  values[view].phase = 'accepted';
  const prompt = { operation: 'prompt' };
  assert.deepEqual(await Promise.all([send(prompt), send(prompt, { ...target, tab: { id: 2 } })]),
    [{ opened: true }, { opened: true }]);
  const expected = { url: extensionURL('extension-deep-thinking-settings.html'), type: 'popup', width: 520, height: 400 };
  assert.deepEqual(opened, [expected]);
  registerDeepThinking(chrome); // Worker reactivation must not create another popup.
  assert.deepEqual(await send({ operation: 'open' }), { opened: true });
  assert.deepEqual(opened, [expected]);
  assert.deepEqual(focused, [{ focused: true }]);
  openId = undefined;
  assert.deepEqual(await send(prompt), { opened: true });
  assert.deepEqual(opened, [expected, expected]);
  values[prompted] = true;
  values[enabled] = false;
  assert.deepEqual(await send(prompt), { opened: false }, 'automatic choice is already recorded');
  assert.equal(persisted, false);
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
  const document = Object.assign(new EventTarget(), { visibilityState: 'hidden' });
  const presentation = new EventTarget();
  let accepted = false;
  let canOpen = false;
  presentation.isAccepted = () => accepted;
  const operations = [];
  const api = {};
  runInNewContext(compiled, {
    exports: api, window, document, location: { href: target.url }, setTimeout, clearTimeout,
    __CXPLUS_AGREEMENT_PRESENTATION__: presentation,
    chrome: {
      storage: { local: { get: async () => ({}) }, onChanged: { addListener() {}, removeListener() {} } },
      runtime: { sendMessage: async ({ operation }) => { operations.push(operation); return { opened: canOpen }; } },
    },
    require(name) {
      if (name === '../extension-deep-thinking.js') return {
        DEEP_THINKING_KIND, DEEP_THINKING_KEYS: [], isDeepThinkingTarget: () => true, readDeepThinkingState,
      };
      if (name === './agreement-gate.js') return { browserExtensionRuntime: () => ({}) };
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
  assert.deepEqual(operations, ['prompt'], 'simultaneous events may only request one popup');
  await new Promise(resolve => setImmediate(resolve));
  canOpen = true;
  window.dispatchEvent(new Event('focus'));
  await new Promise(resolve => setImmediate(resolve));
  presentation.dispatchEvent(new Event('change'));
  assert.deepEqual(operations, ['prompt', 'prompt'], 'focus can retry one failed attempt, not a successful one');
  assert.equal(await api.openBrowserDeepThinkingSettings(), true);
  assert.deepEqual(operations, ['prompt', 'prompt', 'open']);
  window.dispatchEvent(new Event('pagehide'));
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
