import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { resolve } from 'node:path';
import vm from 'node:vm';

const bootstrapPath = resolve(process.cwd(), 'windows', 'share-file', 'windows-bootstrap.js');

class FakeElement {
  constructor(tagName) {
    this.tagName = String(tagName || '').toUpperCase();
    this.nodeType = 1;
    this.children = [];
    this.attributes = new Map();
    this.id = '';
    this.style = {};
    this.dataset = {};
    this.listeners = new Map();
  }

  addEventListener(type, callback) {
    this.listeners.set(String(type), callback);
  }

  setAttribute(name, value) {
    this.attributes.set(String(name), String(value));
    if (name === 'id') this.id = String(value);
  }

  getAttribute(name) {
    return this.attributes.has(String(name)) ? this.attributes.get(String(name)) : null;
  }

  removeAttribute(name) {
    this.attributes.delete(String(name));
  }

  appendChild(node) {
    this.children.push(node);
    return node;
  }

  removeChild(node) {
    const index = this.children.indexOf(node);
    if (index >= 0) this.children.splice(index, 1);
    return node;
  }

  get firstChild() {
    return this.children.length > 0 ? this.children[0] : null;
  }
}

function createHarness({ config = {}, instance = 'test-instance', styleText = '/*swal*/', readyState = 'complete', withDocumentElement = true, silent = null, isTopFrame = true, screen = null, viewport = null, topDocument = null, href = 'https://mooc1.chaoxing.com/exam-ans/exam/test/examcode/examlist?secret=1' } = {}) {
  const messages = [];
  const storage = new Map();
  const storageCalls = [];
  const listeners = new Map();
  const dispatched = [];
  const createdElements = [];
  const locationUrl = new URL(href);

  const documentObject = {
    readyState,
    documentElement: withDocumentElement ? new FakeElement('html') : null,
    head: null,
    body: null,
    addEventListener(type, callback) {
      if (!listeners.has(type)) listeners.set(type, []);
      listeners.get(type).push(callback);
    },
    removeEventListener(type, callback) {
      const list = listeners.get(type);
      if (!list) return;
      const index = list.indexOf(callback);
      if (index >= 0) list.splice(index, 1);
    },
    dispatchEvent(event) {
      dispatched.push(event);
      const list = listeners.get(event && event.type ? event.type : '') || [];
      for (const callback of [...list]) callback(event);
      return true;
    },
    createElement(tagName) {
      const element = new FakeElement(tagName);
      createdElements.push(element);
      return element;
    },
    createTextNode(text) {
      return { nodeType: 3, textContent: String(text) };
    },
    getElementById(id) {
      return createdElements.find((element) => element.id === id) || null;
    }
  };
  documentObject.head = documentObject.createElement('head');
  documentObject.body = documentObject.createElement('body');
  documentObject.querySelectorAll = () => [];

  const consoleObject = {
    log: (...args) => { messages.push(String(args[0])); },
    warn: () => {},
    error: () => {}
  };

  const windowObject = {
    location: {
      href,
      origin: locationUrl.origin,
      pathname: locationUrl.pathname
    },
    localStorage: {
      getItem: (key) => { storageCalls.push(['get', key]); return storage.has(key) ? storage.get(key) : null; },
      setItem: (key, value) => { storageCalls.push(['set', key, String(value)]); storage.set(key, String(value)); },
      removeItem: (key) => { storageCalls.push(['remove', key]); storage.delete(key); }
    },
    crypto: {
      getRandomValues(array) {
        for (let index = 0; index < array.length; index += 1) array[index] = (index * 37 + 11) & 0xff;
        return array;
      }
    },
    __CX_WIN_CONFIG_JSON__: config,
    __CX_WIN_INSTANCE__: instance,
    __CX_WIN_STYLE_TEXT__: styleText
  };
  const windowListeners = new Map();
  windowObject.addEventListener = (type, callback) => {
    if (typeof callback !== 'function') return;
    if (!windowListeners.has(type)) windowListeners.set(type, []);
    windowListeners.get(type).push(callback);
  };
  windowObject.removeEventListener = (type, callback) => {
    const list = windowListeners.get(type);
    if (!list) return;
    const index = list.indexOf(callback);
    if (index >= 0) list.splice(index, 1);
  };
  windowObject.dispatchEvent = (event) => {
    const list = windowListeners.get(event && event.type ? event.type : '') || [];
    for (const callback of [...list]) callback(event);
    return true;
  };
  if (silent) windowObject.__CX_WIN_SILENT__ = silent;
  if (screen) windowObject.screen = screen;
  if (viewport) {
    windowObject.innerWidth = viewport.width;
    windowObject.innerHeight = viewport.height;
  }
  windowObject.window = windowObject;
  windowObject.self = windowObject;
  // 子 frame 用独立对象模拟 top，以区分键盘监听和顶层全屏上报。
  windowObject.top = isTopFrame ? windowObject : (topDocument ? { document: topDocument } : {});
  windowObject.Element = FakeElement;
  windowObject.KeyboardEvent = class FakeKeyboardEvent {
    constructor(type, init = {}) {
      this.type = type;
      this.key = init.key;
      this.code = init.code;
      this.ctrlKey = Boolean(init.ctrlKey);
      this.altKey = Boolean(init.altKey);
      this.shiftKey = Boolean(init.shiftKey);
      this.metaKey = Boolean(init.metaKey);
      this.bubbles = Boolean(init.bubbles);
      this.cancelable = Boolean(init.cancelable);
      this.defaultPrevented = false;
    }
    preventDefault() { this.defaultPrevented = true; }
    stopPropagation() {}
  };
  windowObject.MutationObserver = class FakeMutationObserver {
    constructor(callback) { this.callback = callback; }
    observe() {}
    disconnect() {}
  };
  windowObject.getComputedStyle = () => ({ display: 'block' });
  windowObject.CustomEvent = class FakeCustomEvent {
    constructor(type, init) {
      this.type = type;
      this.detail = init ? init.detail : undefined;
    }
  };

  const intervals = new Map();
  let nextIntervalId = 1;
  const timeouts = new Map();
  let nextTimeoutId = 1;
  let fakeNow = 0;
  windowObject.setTimeout = (callback, milliseconds = 0) => {
    const id = nextTimeoutId++;
    timeouts.set(id, { callback, due: fakeNow + Math.max(0, Number(milliseconds) || 0) });
    return id;
  };
  windowObject.clearTimeout = (id) => { timeouts.delete(id); };
  const sandbox = {
    window: windowObject,
    document: documentObject,
    console: consoleObject,
    CustomEvent: windowObject.CustomEvent,
    Element: FakeElement,
    // 静默全屏轮询使用可控的假定时器，测试显式调用 tickIntervals()。
    setInterval: (callback, milliseconds) => {
      const id = nextIntervalId++;
      intervals.set(id, { callback, milliseconds });
      return id;
    },
    clearInterval: (id) => { intervals.delete(id); }
  };
  const context = vm.createContext(sandbox);

  async function run() {
    const source = await readFile(bootstrapPath, 'utf8');
    vm.runInContext(source, context, { filename: 'windows-bootstrap.js' });
  }

  function parseMessages() {
    return messages
      .filter((message) => message.startsWith('__CX_WIN_MSG__'))
      .map((message) => JSON.parse(message.slice('__CX_WIN_MSG__'.length)));
  }

  function fireDomContentLoaded() {
    const list = listeners.get('DOMContentLoaded') || [];
    for (const callback of [...list]) callback({ type: 'DOMContentLoaded' });
  }

  function fireWindowEvent(event) {
    return windowObject.dispatchEvent(event);
  }

  function fireDocumentEvent(event) {
    return documentObject.dispatchEvent(event);
  }

  function tickIntervals() {
    for (const { callback } of [...intervals.values()]) callback();
  }

  function advanceTime(milliseconds) {
    fakeNow += Math.max(0, Number(milliseconds) || 0);
    let runs = 0;
    while (runs < 1000) {
      const due = [...timeouts.entries()].filter(([, timer]) => timer.due <= fakeNow)
        .sort((a, b) => a[1].due - b[1].due || a[0] - b[0])[0];
      if (!due) break;
      timeouts.delete(due[0]);
      due[1].callback();
      runs += 1;
    }
  }

  return {
    window: windowObject,
    document: documentObject,
    storage,
    storageCalls,
    messages,
    dispatched,
    parseMessages,
    run,
    fireDomContentLoaded,
    fireWindowEvent,
    fireDocumentEvent,
    tickIntervals,
    advanceTime,
    timeouts,
    intervals
  };
}

test('bootstrap 水合共享配置、建立 host bridge 并发送 ready', async () => {
  const harness = createHarness({
    config: {
      'common.settings.extension-enabled': true,
      'common.settings.theme': 'pink',
      'cx.new.study.auto': { enabled: true },
      'common.work-results.results': [{ secret: true }],
      'other.key': 'ignored'
    }
  });
  await harness.run();

  assert.equal(typeof harness.window.__CX_WIN_HOST__, 'object');
  assert.equal(harness.window.__CX_WIN_HOST__.version, '1.0.0');
  assert.equal(harness.storage.get('common.settings.theme'), '"pink"');
  assert.equal(harness.storage.has('other.key'), false);
  assert.equal(harness.storage.has('common.work-results.results'), false);
  assert.equal(
    harness.document.documentElement.getAttribute('data-chaoxing-plus-shared-common-settings-theme'),
    '"pink"'
  );
  const styleElement = harness.document.getElementById('chaoxing-plus-windows-swal-style');
  assert.notEqual(styleElement, null);
  assert.equal(styleElement.children[0].textContent, '/*swal*/');
  const messages = harness.parseMessages();
  assert.equal(messages.some((message) => message.kind === 'ready'), true);
  assert.equal(messages.some((message) => message.kind === 'disabled'), false);
});

function diagnosticSnapshot(instance = 'test-instance', entries = [{ sequence: 1, elapsedMs: 0, level: 'info', code: 'host-started' }]) {
  return { source: 'chaoxing-plus-windows-host', instance, entries };
}

test('bootstrap keeps a defensive bounded diagnostics snapshot entirely in memory', async () => {
  const harness = createHarness({ config: { 'common.settings.windows-no-disk-write': true } });
  await harness.run();
  const host = harness.window.__CX_WIN_HOST__;
  const messages = harness.messages.length;
  const storageCalls = harness.storageCalls.length;
  const snapshot = diagnosticSnapshot();
  assert.equal(host.setDiagnostics(snapshot), true);
  snapshot.entries[0].code = 'page-error';
  const copy = host.getDiagnostics();
  assert.equal(copy[0].code, 'host-started');
  copy[0].code = 'config-failed';
  copy.push({ sequence: 2 });
  assert.equal(host.getDiagnostics().length, 1);
  assert.equal(host.getDiagnostics()[0].code, 'host-started');
  const eventCount = () => harness.dispatched.filter((event) => event.type === 'chaoxing-plus:windows-host-diagnostics').length;
  assert.equal(eventCount(), 1);
  assert.equal(host.setDiagnostics(diagnosticSnapshot()), true);
  assert.equal(eventCount(), 1, 'duplicate snapshots do not notify or append');
  assert.equal(harness.messages.length, messages, 'diagnostics must not enter the host config channel');
  assert.equal(harness.storageCalls.length, storageCalls);
  assert.equal(harness.dispatched.find((event) => event.type === 'chaoxing-plus:windows-host-diagnostics').detail, undefined);
});

test('bootstrap rejects malformed diagnostics atomically and accepts only fixed codes and sorted safe sequences', async () => {
  const harness = createHarness();
  await harness.run();
  const host = harness.window.__CX_WIN_HOST__;
  assert.equal(host.setDiagnostics(diagnosticSnapshot()), true);
  const invalid = [
    { ...diagnosticSnapshot(), source: 'other' }, diagnosticSnapshot('old-instance'),
    diagnosticSnapshot('', []), diagnosticSnapshot('test-instance', {}),
    diagnosticSnapshot('test-instance', Array.from({ length: 101 }, (_, index) => ({ sequence: index + 1, elapsedMs: index, level: 'info', code: 'session-connected' }))),
    ...[
      { sequence: 0 }, { sequence: 1.5 }, { sequence: 9007199254740992 },
      { elapsedMs: -1 }, { elapsedMs: Infinity }, { elapsedMs: '1' },
      { level: 'debug' }, { code: 'arbitrary message' }
    ].map((patch) => diagnosticSnapshot('test-instance', [{ sequence: 2, elapsedMs: 1, level: 'info', code: 'bundle-ready', ...patch }])),
    diagnosticSnapshot('test-instance', [
      { sequence: 2, elapsedMs: 1, level: 'info', code: 'bundle-ready' },
      { sequence: 2, elapsedMs: 2, level: 'warn', code: 'session-retry' }
    ])
  ];
  for (const snapshot of invalid) assert.equal(host.setDiagnostics(snapshot), false, JSON.stringify(snapshot));
  assert.equal(host.getDiagnostics()[0].code, 'host-started');
  const bounded = Array.from({ length: 100 }, (_, index) => ({ sequence: index + 10, elapsedMs: index / 2, level: 'info', code: 'session-connected' }));
  assert.equal(host.setDiagnostics(diagnosticSnapshot('test-instance', bounded)), true);
  assert.equal(host.getDiagnostics().length, 100);
});

test('bootstrap preserves diagnostics on same-instance reconnect and clears before a new host takes over', async () => {
  const harness = createHarness();
  await harness.run();
  const host = harness.window.__CX_WIN_HOST__;
  host.setDiagnostics(diagnosticSnapshot());
  await harness.run();
  assert.equal(host.getDiagnostics().length, 1);
  harness.window.__CX_WIN_INSTANCE__ = 'next-instance';
  await harness.run();
  assert.equal(harness.window.__CX_WIN_HOST__, host);
  assert.equal(host.getDiagnostics().length, 0);
  assert.equal(host.setDiagnostics(diagnosticSnapshot()), false);
  assert.equal(host.setDiagnostics(diagnosticSnapshot('next-instance')), true);
  assert.equal(harness.dispatched.filter((event) => event.type === 'chaoxing-plus:windows-host-diagnostics').length, 3);
});

test('bootstrap 在 no-disk-write 配置位于整包任意位置时只写 DOM 属性，不写 localStorage', async () => {
  const harness = createHarness({
    config: {
      'common.settings.theme': 'pink',
      'cx.new.study.auto': { enabled: true },
      'common.settings.windows-no-disk-write': true
    }
  });
  await harness.run();

  assert.deepEqual(harness.storageCalls, []);
  assert.equal(harness.storage.has('common.settings.theme'), false);
  assert.equal(
    harness.document.documentElement.getAttribute('data-chaoxing-plus-shared-common-settings-theme'),
    '"pink"'
  );
  assert.equal(
    harness.document.documentElement.getAttribute('data-chaoxing-plus-shared-cx-new-study-auto'),
    '{"enabled":true}'
  );
});

test('bootstrap 在动态配置整包开启 no-disk-write 后不写 localStorage，仍回传内存配置同步', async () => {
  const harness = createHarness({
    config: { 'common.settings.extension-enabled': true }
  });
  await harness.run();
  harness.storageCalls.length = 0;

  harness.window.__CX_WIN_ON_CONFIG__({
    kind: 'config',
    values: {
      'common.settings.theme': 'pink',
      'common.settings.windows-no-disk-write': true
    }
  });
  assert.deepEqual(harness.storageCalls, []);
  assert.equal(harness.storage.has('common.settings.theme'), false);
  assert.equal(
    harness.document.documentElement.getAttribute('data-chaoxing-plus-shared-common-settings-theme'),
    '"pink"'
  );

  harness.document.dispatchEvent({
    type: 'chaoxing-plus:shared-store-sync',
    detail: { 'common.settings.theme': 'blue' }
  });
  assert.equal(harness.parseMessages().some((message) => message.kind === 'config-sync'), true);
});

test('bootstrap 在 documentElement 未就绪时延迟写属性，并在 DOMContentLoaded 后发 ready', async () => {
  const harness = createHarness({
    config: { 'common.settings.a': 1 },
    readyState: 'loading',
    withDocumentElement: false
  });
  await harness.run();
  assert.equal(harness.parseMessages().some((message) => message.kind === 'ready'), false);
  assert.equal(harness.storage.get('common.settings.a'), '1');
  harness.document.documentElement = new FakeElement('html');
  harness.fireDomContentLoaded();
  assert.equal(harness.document.documentElement.getAttribute('data-chaoxing-plus-shared-common-settings-a'), '1');
  assert.equal(harness.parseMessages().some((message) => message.kind === 'ready'), true);
});

test('bootstrap 的 replaceChildren polyfill 与随机 UUID 兜底可用', async () => {
  const harness = createHarness({ config: { 'common.settings.extension-enabled': true } });
  await harness.run();
  const element = new FakeElement('div');
  element.appendChild({ nodeType: 3, textContent: 'old' });
  assert.equal(typeof element.replaceChildren, 'function');
  element.replaceChildren('a', { nodeType: 3, textContent: 'b' });
  assert.equal(element.children.length, 2);
  assert.equal(element.children[0].nodeType, 3);
  assert.equal(element.children[0].textContent, 'a');
  assert.equal(typeof harness.window.crypto.randomUUID, 'function');
  assert.match(harness.window.crypto.randomUUID(), /^[0-9a-f-]{36}$/);
});

test('bootstrap 在总开关关闭时只上报 disabled，不请求业务注入', async () => {
  const harness = createHarness({
    config: { 'common.settings.extension-enabled': false }
  });
  await harness.run();
  const messages = harness.parseMessages();
  assert.equal(messages.some((message) => message.kind === 'disabled'), true);
  assert.equal(messages.some((message) => message.kind === 'ready'), false);
  assert.equal(typeof harness.window.__CX_WIN_HOST__, 'object');
});

test('bootstrap 回传配置变更时只同步共享键，并执行宿主的配置广播', async () => {
  const harness = createHarness({ config: { 'common.settings.extension-enabled': true } });
  await harness.run();
  harness.document.dispatchEvent({
    type: 'chaoxing-plus:shared-store-sync',
    detail: {
      'common.settings.b': 5,
      'other.key': 1
    }
  });
  const syncMessage = harness.parseMessages().find((message) => message.kind === 'config-sync');
  assert.equal(syncMessage.source, 'chaoxing-plus-windows');
  assert.equal(syncMessage.instance, 'test-instance');
  assert.deepEqual(syncMessage.detail, { 'common.settings.b': 5 });

  harness.window.__CX_WIN_ON_CONFIG__({
    kind: 'config',
    values: {
      'common.settings.b': 6,
      'other.key': 2
    }
  });
  assert.equal(harness.storage.get('common.settings.b'), '6');
  assert.equal(harness.storage.has('other.key'), false);
  const hydrateEvent = harness.dispatched.find((event) => event.type === 'chaoxing-plus:shared-store-hydrate');
  assert.deepEqual(JSON.parse(JSON.stringify(hydrateEvent.detail)), { 'common.settings.b': 6 });
});

test('bootstrap 安装面板生命周期观测并上报 panel-state', async () => {
  const harness = createHarness({ config: { 'common.settings.extension-enabled': true } });
  await harness.run();
  const messages = harness.parseMessages();
  const panelState = messages.find((message) => message.kind === 'panel-state');
  assert.notEqual(panelState, undefined);
  assert.equal(typeof panelState.detail.count, 'number');
  assert.equal(typeof panelState.detail.visible, 'number');
  const source = await readFile(bootstrapPath, 'utf8');
  assert.equal(source.includes('function installPanelLifecycleObserver()'), true);
  assert.equal(source.includes("report('panel-state'"), true);
  assert.equal(source.includes('data-chaoxing-plus-panel-owner'), true);
});

test('bootstrap 在考试相关页面提前挂载折叠面板壳', async () => {
  const harness = createHarness({ config: { 'common.settings.extension-enabled': true } });
  await harness.run();

  const messages = harness.parseMessages();
  const shellMessage = messages.find((message) => message.kind === 'panel-shell');
  assert.notEqual(shellMessage, undefined);
  const shell = harness.document.getElementById('panel-common-work-results');
  assert.notEqual(shell, null);
  assert.equal(shell.getAttribute('data-cx-win-panel-shell'), '1');
  assert.equal(shell.getAttribute('data-chaoxing-plus-theme'), 'neutral');
  assert.equal(harness.document.body.children.includes(shell), true);
  assert.equal(harness.document.documentElement.getAttribute('data-chaoxing-plus-panel-owner'), harness.window.location.href);

  const source = await readFile(bootstrapPath, 'utf8');
  assert.equal(source.includes('function mountPanelShell()'), true);
  assert.equal(source.includes("send('panel-shell'"), true);
  assert.equal(source.includes('__CX_WIN_SHELL_EXPAND_REQUESTED__'), true);
});

test('bootstrap 折叠壳按 --panel-theme 着色，未知主题回退 pink 并支持热更新', async () => {
  for (const [theme, expected] of [['pink', 'pink'], ['blue', 'blue'], ['green', 'green'], ['light-purple', 'pink'], ['', 'pink']]) {
    const harness = createHarness({
      config: {
        'common.settings.extension-enabled': true,
        'common.settings.windows-panel-theme': theme
      }
    });
    await harness.run();
    const shell = harness.document.getElementById('panel-common-work-results');
    assert.notEqual(shell, null, theme);
    assert.equal(shell.getAttribute('data-chaoxing-plus-theme'), expected, theme);
  }
  const harness = createHarness({ config: { 'common.settings.extension-enabled': true } });
  await harness.run();
  const shell = harness.document.getElementById('panel-common-work-results');
  harness.window.__CX_WIN_ON_CONFIG__({
    kind: 'config',
    values: { 'common.settings.windows-panel-theme': 'green' }
  });
  assert.equal(shell.getAttribute('data-chaoxing-plus-theme'), 'green');
  assert.equal(harness.window.__CX_WIN_CONFIG_JSON__ !== undefined, true);

  const source = await readFile(bootstrapPath, 'utf8');
  assert.equal(source.includes('function applyPanelShellTheme('), true);
  assert.equal(source.includes("PANEL_THEME_STYLES = {"), true);
  for (const gradient of ['#fff0f7', '#f0f6ff', '#ecfdf5']) {
    assert.equal(source.includes(gradient), true, gradient);
  }
});

test('bootstrap 在宿主关闭 Windows 面板时不挂载面板壳', async () => {
  const harness = createHarness({
    config: {
      'common.settings.extension-enabled': true,
      'common.settings.windows-panel-enabled': false
    }
  });
  await harness.run();

  assert.equal(harness.document.getElementById('panel-common-work-results'), null);
  assert.equal(harness.parseMessages().some((message) => message.kind === 'panel-shell'), false);
  assert.equal(harness.parseMessages().some((message) => message.kind === 'panel-state'), false);
});

test('bootstrap 折叠壳使用启动参数提供的面板位置和宽度', async () => {
  const harness = createHarness({
    config: {
      'common.settings.extension-enabled': true,
      'common.settings.windows-panel-top': 28,
      'common.settings.windows-panel-right': 42,
      'common.settings.windows-panel-width': 520
    }
  });
  await harness.run();

  const shell = harness.document.getElementById('panel-common-work-results');
  assert.equal(shell.style.top, '28px');
  assert.equal(shell.style.right, '42px');
  assert.equal(shell.style.width, '520px');
});

test('bootstrap 在非考试/答题页面不挂载面板壳', async () => {
  const harness = createHarness({
    config: { 'common.settings.extension-enabled': true },
    href: 'https://passport2.chaoxing.com/login?loginType=4&fid=2182'
  });
  await harness.run();
  assert.equal(harness.document.getElementById('panel-common-work-results'), null);
  assert.equal(harness.parseMessages().some((message) => message.kind === 'panel-shell'), false);
});

test('bootstrap 在面板壳上点击展开会记录请求标记', async () => {
  const harness = createHarness({ config: { 'common.settings.extension-enabled': true } });
  await harness.run();
  const shell = harness.document.getElementById('panel-common-work-results');
  assert.notEqual(shell, null);
  const header = shell.children[0];
  assert.notEqual(header, undefined);
  assert.equal(typeof header.listeners.get('click'), 'function');
  header.listeners.get('click')();
  assert.equal(harness.window.__CX_WIN_SHELL_EXPAND_REQUESTED__, true);
});

test('bootstrap 在同一文档重复注入时不会重复发 ready', async () => {
  const harness = createHarness({ config: { 'common.settings.extension-enabled': true } });
  await harness.run();
  const firstReadyCount = harness.parseMessages().filter((message) => message.kind === 'ready').length;
  await harness.run();
  const secondReadyCount = harness.parseMessages().filter((message) => message.kind === 'ready').length;
  assert.equal(firstReadyCount, 1);
  assert.equal(secondReadyCount, 1);
});

test('bootstrap 同实例重连复用配置桥水合新快照，不重复安装监听或面板', async () => {
  const harness = createHarness({
    config: {
      'common.settings.extension-enabled': true,
      'common.settings.theme': 'initial'
    }
  });
  await harness.run();
  const initialHost = harness.window.__CX_WIN_HOST__;
  const initialBridge = harness.window.__CX_WIN_ON_CONFIG__;
  const initialPanel = harness.document.getElementById('panel-common-work-results');
  harness.storageCalls.length = 0;
  harness.window.__CX_WIN_CONFIG_JSON__ = {
    'common.settings.extension-enabled': true,
    'common.settings.theme': 'reconnected',
    'common.settings.windows-no-disk-write': true
  };
  await harness.run();

  assert.equal(harness.window.__CX_WIN_HOST__, initialHost);
  assert.equal(harness.window.__CX_WIN_ON_CONFIG__, initialBridge);
  assert.equal(initialHost.getConfig()['common.settings.theme'], 'reconnected');
  assert.equal(initialHost.getConfig()['common.settings.windows-no-disk-write'], true);
  assert.equal(harness.document.documentElement.getAttribute('data-chaoxing-plus-shared-common-settings-theme'), '"reconnected"');
  assert.deepEqual(harness.storageCalls, []);
  assert.equal(harness.document.getElementById('panel-common-work-results'), initialPanel);
  assert.equal(harness.parseMessages().filter((message) => message.kind === 'ready').length, 1);
  assert.equal(harness.parseMessages().filter((message) => message.kind === 'panel-shell').length, 1);
  assert.equal(harness.dispatched.filter((event) => event.type === 'chaoxing-plus:shared-store-hydrate').length, 1);
  harness.document.dispatchEvent({
    type: 'chaoxing-plus:shared-store-sync',
    detail: { 'common.settings.theme': 'updated-after-reconnect' }
  });
  assert.equal(harness.parseMessages().filter((message) => message.kind === 'config-sync').length, 1);
});

test('bootstrap 新宿主接管旧文档时更新原有发送闭包和完整快照，不重复监听或面板', async () => {
  const harness = createHarness({ instance: 'native-first', config: {
    'common.settings.extension-enabled': true,
    'common.settings.theme': 'initial',
    'common.settings.retired': 'old'
  } });
  await harness.run();
  const initialHost = harness.window.__CX_WIN_HOST__;
  const initialSend = initialHost.send;
  const initialBridge = harness.window.__CX_WIN_ON_CONFIG__;
  const initialPanel = harness.document.getElementById('panel-common-work-results');
  harness.storageCalls.length = 0;
  harness.window.__CX_WIN_INSTANCE__ = 'native-second';
  harness.window.__CX_WIN_CONFIG_JSON__ = {
    'common.settings.extension-enabled': true,
    'common.settings.theme': 'second-host',
    'common.settings.windows-no-disk-write': true
  };
  await harness.run();

  assert.equal(harness.window.__CX_WIN_HOST__, initialHost);
  assert.equal(harness.window.__CX_WIN_ON_CONFIG__, initialBridge);
  assert.equal(initialHost.instance, 'native-second');
  assert.equal(initialHost.send, initialSend);
  assert.equal(initialHost.getConfig()['common.settings.theme'], 'second-host');
  assert.equal(Object.hasOwn(initialHost.getConfig(), 'common.settings.retired'), false);
  assert.equal(harness.document.documentElement.getAttribute('data-chaoxing-plus-shared-common-settings-theme'), '"second-host"');
  assert.equal(harness.document.documentElement.getAttribute('data-chaoxing-plus-shared-common-settings-retired'), null);
  assert.deepEqual(harness.storageCalls, []);
  assert.equal(harness.document.getElementById('panel-common-work-results'), initialPanel);
  assert.equal(harness.parseMessages().filter((message) => message.kind === 'panel-shell').length, 1);
  assert.equal(harness.parseMessages().filter((message) => message.kind === 'ready').length, 2);

  initialSend('config-sync', { 'common.settings.theme': 'from-original-send-function' });
  harness.document.dispatchEvent({ type: 'chaoxing-plus:shared-store-sync',
    detail: { 'common.settings.theme': 'from-original-listener' } });
  const syncMessages = harness.parseMessages().filter((message) => message.kind === 'config-sync');
  assert.equal(syncMessages.length, 2);
  assert.equal(syncMessages.every((message) => message.instance === 'native-second'), true);
  assert.deepEqual(syncMessages[1].detail, { 'common.settings.theme': 'from-original-listener' });
  await harness.run();
  assert.equal(harness.parseMessages().filter((message) => message.kind === 'ready').length, 2);
  harness.window.__CX_WIN_ON_CONFIG__({ kind: 'config', values: { 'common.settings.incremental': true } });
  assert.equal(initialHost.getConfig()['common.settings.theme'], 'second-host');
  assert.equal(initialHost.getConfig()['common.settings.incremental'], true);
});

test('bootstrap 完整快照删除旧共享配置并保留增量消息和非共享存储', async () => {
  const harness = createHarness({ config: {
    'common.settings.extension-enabled': true,
    'common.settings.retired': 'old',
    'common.settings.keep': 'retained'
  } });
  await harness.run();
  harness.storage.set('other.private', 'unrelated');
  harness.window.__CX_WIN_ON_CONFIG__({ kind: 'config', replace: true, values: {
    'common.settings.extension-enabled': true,
    'common.settings.keep': 'retained',
    'common.settings.added': 'new',
    'other.private': 'ignored'
  } });
  assert.equal(Object.hasOwn(harness.window.__CX_WIN_HOST__.getConfig(), 'common.settings.retired'), false);
  assert.equal(Object.hasOwn(harness.window.__CX_WIN_HOST__.getConfig(), 'other.private'), false);
  assert.equal(harness.document.documentElement.getAttribute('data-chaoxing-plus-shared-common-settings-retired'), null);
  assert.equal(harness.storage.has('common.settings.retired'), false);
  assert.equal(harness.storage.get('other.private'), 'unrelated');
  assert.deepEqual(JSON.parse(JSON.stringify(harness.dispatched.find((event) =>
    event.type === 'chaoxing-plus:shared-store-remove').detail)), ['common.settings.retired']);
  assert.equal(harness.parseMessages().some((message) => message.kind === 'config-sync'), false);
  harness.window.__CX_WIN_ON_CONFIG__({ kind: 'config', values: { 'common.settings.retired': 'restored' } });
  assert.equal(harness.window.__CX_WIN_HOST__.getConfig()['common.settings.keep'], 'retained');
  assert.equal(harness.window.__CX_WIN_HOST__.getConfig()['common.settings.retired'], 'restored');
  assert.equal(harness.storage.get('common.settings.retired'), '"restored"');
});

test('bootstrap no-disk-write 完整快照删除内存及 DOM 镜像但不触碰旧磁盘值', async () => {
  const harness = createHarness({ config: {
    'common.settings.windows-no-disk-write': true,
    'common.settings.retired': 'memory-value'
  } });
  harness.storage.set('common.settings.retired', '"old-disk-value"');
  await harness.run();
  harness.storageCalls.length = 0;
  harness.window.__CX_WIN_ON_CONFIG__({ kind: 'config', replace: true,
    values: { 'common.settings.windows-no-disk-write': true } });
  assert.equal(Object.hasOwn(harness.window.__CX_WIN_HOST__.getConfig(), 'common.settings.retired'), false);
  assert.equal(harness.document.documentElement.getAttribute('data-chaoxing-plus-shared-common-settings-retired'), null);
  assert.equal(harness.storage.get('common.settings.retired'), '"old-disk-value"');
  assert.deepEqual(harness.storageCalls, []);
});

test('bootstrap 完整快照清理未就绪属性队列并容忍不透明 origin，重新添加可恢复', async () => {
  const harness = createHarness({ config: { 'common.settings.retired': 'old' },
    readyState: 'loading', withDocumentElement: false });
  await harness.run();
  Object.defineProperty(harness.window, 'localStorage', { get() { throw new Error('SecurityError'); } });
  harness.window.__CX_WIN_ON_CONFIG__({ kind: 'config', replace: true, values: {} });
  harness.document.documentElement = new FakeElement('html');
  harness.fireDomContentLoaded();
  assert.equal(harness.document.documentElement.getAttribute('data-chaoxing-plus-shared-common-settings-retired'), null);
  assert.equal(Object.hasOwn(harness.window.__CX_WIN_HOST__.getConfig(), 'common.settings.retired'), false);
  harness.window.__CX_WIN_ON_CONFIG__({ kind: 'config', replace: true,
    values: { 'common.settings.retired': 'restored' } });
  assert.equal(harness.document.documentElement.getAttribute('data-chaoxing-plus-shared-common-settings-retired'), '"restored"');
  assert.equal(harness.window.__CX_WIN_HOST__.getConfig()['common.settings.retired'], 'restored');
});

test('bootstrap 同文档重连使用完整快照删除已移除的共享配置', async () => {
  const harness = createHarness({ config: { 'common.settings.retired': 'old' } });
  await harness.run();
  harness.window.__CX_WIN_CONFIG_JSON__ = {};
  await harness.run();
  assert.equal(Object.hasOwn(harness.window.__CX_WIN_HOST__.getConfig(), 'common.settings.retired'), false);
  assert.equal(harness.storage.has('common.settings.retired'), false);
  assert.equal(harness.document.documentElement.getAttribute('data-chaoxing-plus-shared-common-settings-retired'), null);
});


function silentKeydown(key, { ctrl = true, alt = true, shift = true } = {}) {
  return {
    type: 'keydown',
    key,
    ctrlKey: ctrl,
    altKey: alt,
    shiftKey: shift,
    repeat: false,
    prevented: 0,
    preventDefault() { this.prevented += 1; },
    stopPropagation() {}
  };
}

test('顶层文档上报已配置的自毁快捷键', async () => {
  const harness = createHarness({
    config: {},
    silent: { clientPid: 1234, selfDestructKeys: ['Ctrl+Alt+Shift+E', 'F8'] }
  });
  await harness.run();
  const hotkey = silentKeydown('E');
  harness.fireWindowEvent(hotkey);
  harness.fireWindowEvent(silentKeydown('F8', { ctrl: false, alt: false, shift: false }));
  harness.fireWindowEvent(silentKeydown('S'));
  const shortcuts = harness.parseMessages()
    .filter((message) => message.kind === 'silent-hotkey')
    .map((message) => String(message.detail.shortcut).toLowerCase());
  assert.deepEqual(shortcuts, ['ctrl+alt+shift+e', 'f8'], '只上报配置里的自毁快捷键');
  assert.equal(hotkey.prevented, 1, '命中自毁键后要吞掉页面默认处理');
});

test('考试子 frame 响应自毁快捷键，但不把 iframe 尺寸当成退出全屏', async () => {
  const harness = createHarness({
    config: {},
    isTopFrame: false,
    silent: { clientPid: 4321, selfDestructKeys: ['Ctrl+Alt+Shift+E', 'F8'] },
    screen: { width: 1920, height: 1080 },
    viewport: { width: 320, height: 200 }
  });
  await harness.run();
  const hotkey = silentKeydown('F8', { ctrl: false, alt: false, shift: false });
  harness.fireWindowEvent(hotkey);
  harness.fireWindowEvent(silentKeydown('E'));
  harness.fireWindowEvent({ ...silentKeydown('F8', { ctrl: false, alt: false, shift: false }), repeat: true });
  harness.fireWindowEvent(silentKeydown('S'));
  harness.fireWindowEvent({ type: 'resize' });
  harness.fireDocumentEvent({ type: 'fullscreenchange' });
  const silentMessages = harness.parseMessages()
    .filter((message) => message.kind === 'silent-hotkey' || message.kind === 'silent-fullscreen');
  assert.deepEqual(silentMessages.map(message => [message.kind, message.detail.shortcut]),
    [['silent-hotkey', 'F8'], ['silent-hotkey', 'ctrl+alt+shift+E']],
    '已注入的考试子 frame 只上报已配置且非重复的快捷键，不上报全屏事件');
  assert.equal(hotkey.prevented, 1);
});

test('静默全屏状态按顶层文档尺寸上报进入与退出', async () => {
  const harness = createHarness({
    config: {},
    silent: { clientPid: 777, selfDestructKeys: [] },
    screen: { width: 1920, height: 1080 },
    viewport: { width: 1920, height: 1080 }
  });
  await harness.run();
  let messages = harness.parseMessages().filter((message) => message.kind === 'silent-fullscreen');
  assert.equal(messages.length, 0, '文档启动的一次瞬时尺寸不立即上报全屏');
  harness.tickIntervals();
  assert.equal(messages.length, 0, '首次轮询只建立候选，连续稳定前不上报');
  harness.tickIntervals();
  messages = harness.parseMessages().filter((message) => message.kind === 'silent-fullscreen');
  assert.equal(messages.length, 1, '连续两次轮询确认全屏后上报一次');
  assert.equal(messages[0].detail.fullscreen, true);
  assert.equal(messages[0].detail.pid, 777);
  assert.equal(messages[0].detail.width, 1920);
  assert.equal(messages[0].detail.height, 1080);
  assert.equal(messages[0].detail.screenWidth, 1920);
  assert.equal(messages[0].detail.screenHeight, 1080);

  harness.window.innerHeight = 900;
  harness.fireWindowEvent({ type: 'resize' });
  messages = harness.parseMessages().filter((message) => message.kind === 'silent-fullscreen');
  assert.equal(messages.length, 2);
  assert.equal(messages.at(-1).detail.fullscreen, false, '已确认全屏后的窗口退出要上报 false');
  assert.equal(messages.at(-1).detail.height, 900);
});

test('新文档需连续轮询确认全屏，确认后的真实退出仍即时上报', async () => {
  const harness = createHarness({
    config: {},
    silent: { clientPid: 778, selfDestructKeys: [] },
    screen: { width: 1920, height: 1080 },
    viewport: { width: 1904, height: 1040 }
  });
  await harness.run();

  // 新文档首次轮询若瞬时达到全屏阈值，只算一个候选采样。
  harness.window.innerWidth = 1920;
  harness.window.innerHeight = 1080;
  harness.tickIntervals();
  harness.tickIntervals();
  let messages = harness.parseMessages().filter((message) => message.kind === 'silent-fullscreen');
  assert.equal(messages.length, 1);
  assert.equal(messages[0].detail.fullscreen, true);

  // 真实退出仍即时上报。
  harness.window.innerHeight = 1040;
  harness.fireWindowEvent({ type: 'resize' });
  messages = harness.parseMessages().filter((message) => message.kind === 'silent-fullscreen');
  assert.equal(messages.at(-1).detail.fullscreen, false);
});

test('首次布局的单个全屏或非全屏毛刺不产生进入或退出报告', async () => {
  const harness = createHarness({
    config: {},
    silent: { clientPid: 779, selfDestructKeys: [] },
    screen: { width: 1920, height: 1080 },
    viewport: { width: 1920, height: 1080 }
  });
  await harness.run();
  harness.tickIntervals(); // 一次全屏候选
  harness.window.innerHeight = 1000;
  harness.fireWindowEvent({ type: 'resize' }); // 布局恢复非全屏：候选作废，绝不上报退出
  harness.tickIntervals();
  harness.fireWindowEvent({ type: 'resize' });
  let messages = harness.parseMessages().filter((message) => message.kind === 'silent-fullscreen');
  assert.deepEqual(messages, [], '从未确认全屏时，非全屏读数既不上报进入也不上报退出');

  // 后续真正稳定进入再退出仍然正常上报。
  harness.window.innerHeight = 1080;
  harness.tickIntervals();
  harness.tickIntervals();
  harness.window.innerHeight = 1000;
  harness.fireWindowEvent({ type: 'resize' });
  messages = harness.parseMessages().filter((message) => message.kind === 'silent-fullscreen');
  assert.deepEqual(messages.map((message) => message.detail.fullscreen), [true, false]);
});

test('没有 __CX_WIN_SILENT__ 时扩展注入不安装静默控制', async () => {
  const harness = createHarness({ config: {} });
  await harness.run();
  harness.fireWindowEvent(silentKeydown('F8', { ctrl: false, alt: false, shift: false }));
  const silentMessages = harness.parseMessages()
    .filter((message) => message.kind === 'silent-hotkey' || message.kind === 'silent-fullscreen');
  assert.deepEqual(silentMessages, []);
});
test('bootstrap 支持宿主强制在所有页面显示面板（--panel-all-pages）', async () => {
  const source = await readFile(bootstrapPath, 'utf8');
  assert.match(source, /__CX_WIN_PANEL_ALL_PAGES__/u);
  assert.match(source, /panelAllPagesForced\(\)/u);
  const business = await readFile(resolve(process.cwd(), 'src', 'projects', 'common.ts'), 'utf8');
  assert.match(business, /__CX_WIN_PANEL_ALL_PAGES__/u);
  const host = await readFile(resolve(process.cwd(), 'windows', 'native-source', 'host.c'), 'utf8');
  assert.match(host, /__CX_WIN_PANEL_ALL_PAGES__/u);
  assert.match(host, /panelAllPages/u);
});

test('客户端取证抓屏窗口期可以隐藏面板（__CX_WIN_CAPTURE_GUARD__）', async () => {
  const source = await readFile(bootstrapPath, 'utf8');
  assert.match(source, /__CX_WIN_CAPTURE_GUARD__/u, '页面必须能读到拍照期的隐藏标记');
  assert.match(source, /__CX_WIN_APPLY_CAPTURE_GUARD__/u, '必须暴露一个宿主可直接调用的隐藏函数');
  assert.match(source, /data-cx-win-capture/u, '必须给文档根留一个可观测标记');
  assert.match(source, /shell\.style\.display = hidden \? 'none' : ''/u, '隐藏要真正作用在已挂载的面板壳上');
  // 壳后挂载（SPA 换 body）时不能忘记当前状态。
  assert.match(source, /parent\.appendChild\(root\);\s*\n\s*\/\/[^\n]*\n\s*applyPanelHoldModeIn\(doc\);/u,
    '壳挂载后必须立刻套用按住隐藏，否则先闪成常显');
  assert.match(source, /applyPanelHoldModeIn\(doc\);[\s\S]{0,200}?applyCaptureGuard\(\);/u,
    '挂载后仍要在拍照窗口期隐藏');
  const cdp = await readFile(resolve(process.cwd(), 'scripts', 'windows-client-cdp.ps1'), 'utf8');
  assert.match(cdp, /function Set-CdpCaptureGuard/u);
  assert.match(cdp, /__CX_WIN_APPLY_CAPTURE_GUARD__\(\)/u, 'CDP 侧必须调用隐藏函数，只改全局变量不会立刻生效');
  const injection = await readFile(resolve(process.cwd(), 'scripts', 'windows-real-client-injection.ps1'), 'utf8');
  assert.match(injection, /Watch-ClientCaptureGuard/u, '真实客户端回归必须盯住拍照窗口期');
  assert.match(injection, /\[PowerShell\]::Create\(\)/u, '守卫必须跑在本进程 runspace 里，不能新起进程');
  assert.doesNotMatch(injection, /Start-Job/u, '拍照守卫不得引入新的宿主进程');
  // 客户端按进程/窗口名做"冲突软件"检测：考试期只允许存在启动客户端的那一个宿主进程，
  // 不得再拉起 powershell/cmd/node/wscript 之类的辅助进程，也不得落盘可执行文件。
  assert.equal((injection.match(/Start-Process\s+-FilePath\s+\$NativeHost/gu) || []).length, 1,
    '只允许启动客户端宿主这一个进程');
  assert.doesNotMatch(injection, /Start-Process[^\n]*(powershell|pwsh|cmd\.exe|node\.exe|wscript)/iu,
    '不得用子进程绕过不加进程的约束');
  assert.doesNotMatch(injection, /WriteAllBytes\([^)]*\.(exe|dll)/iu, '不得在客户端目录落盘可执行文件');
});

test('面板按键切换：短按显示或隐藏，长按立即紧急隐藏，失焦收起', async () => {
  const harness = createHarness({
    config: {
      'common.settings.extension-enabled': true,
      'common.settings.windows-panel-enabled': false,
      'script.ui.panelMode': 'hold',
      'script.ui.panelShortcut': 'Ctrl+Alt+H'
    }
  });
  await harness.run();

  assert.equal(harness.document.documentElement.getAttribute('data-cx-win-panel-hold'), '1',
    '按键切换模式必须给文档根打标记，CSS 才有作用对象');
  assert.ok(harness.document.body.children.some((child) => child.id === 'panel-common-work-results'),
    '按键切换模式必须先挂面板壳，否则按键没有可显示的东西');
  const style = harness.document.getElementById('chaoxing-plus-windows-panel-hold-style');
  assert.ok(style, '必须注入隐藏规则');
  const css = style.children.map((node) => node.textContent).join('');
  assert.match(css, /data-cx-win-panel-hold/u);
  assert.match(css, /data-cx-win-panel-visible/u);
  assert.match(css, /display:none !important/u);
  assert.doesNotMatch(css, /\[id\^="panel-"\][^}]*display\s*:\s*block/u, '显示时不能覆写业务面板自己的 display');
  assert.match(css, /#cx-plus-top-center-notice\{display:none/u);
  assert.match(css, /#chaoxing-plus-windows-held-notice\{display:block/u);

  const visible = () => harness.document.documentElement.getAttribute('data-cx-win-panel-visible') === '1';
  const tap = () => {
    harness.fireWindowEvent({ type: 'keydown', key: 'H', ctrlKey: true, altKey: true, shiftKey: false });
    harness.fireWindowEvent({ type: 'keyup', key: 'H', ctrlKey: true, altKey: true, shiftKey: false });
  };

  harness.fireWindowEvent({ type: 'keydown', key: 'H', ctrlKey: true, altKey: true, shiftKey: false });
  assert.equal(visible(), false, '完整按下仍处于短按判定窗口，不先闪现面板');
  harness.fireWindowEvent({ type: 'keyup', key: 'H', ctrlKey: true, altKey: true, shiftKey: false });
  assert.equal(visible(), true, '短按松开后切换为显示');
  harness.advanceTime(1000);
  assert.equal(visible(), true, '短按抬起后旧定时器不得把已显示的面板隐藏');

  tap();
  assert.equal(visible(), false, '再次短按切换为隐藏');
  tap();
  assert.equal(visible(), true, '第三次短按重新显示');

  harness.fireWindowEvent({ type: 'keydown', key: 'H', ctrlKey: true, altKey: true, shiftKey: false });
  harness.advanceTime(649);
  assert.equal(visible(), true, '未到长按阈值不得提前隐藏');
  harness.advanceTime(1);
  assert.equal(visible(), false, '长按达到阈值必须立即紧急隐藏');
  harness.fireWindowEvent({ type: 'keyup', key: 'H', ctrlKey: true, altKey: true, shiftKey: false });
  assert.equal(visible(), false, '长按后的松键不得再次切换成显示');

  harness.fireWindowEvent({ type: 'keydown', key: 'H', ctrlKey: true, altKey: true, shiftKey: false });
  harness.advanceTime(650);
  harness.fireWindowEvent({ type: 'keyup', key: 'H', ctrlKey: true, altKey: true, shiftKey: false });
  assert.equal(visible(), false, '原本隐藏时长按也不得闪现或切换显示');

  tap();
  harness.fireWindowEvent({ type: 'keydown', key: 'H', ctrlKey: true, altKey: true, shiftKey: false });
  harness.advanceTime(100);
  harness.fireWindowEvent({ type: 'blur' });
  assert.equal(visible(), false, '失焦必须收起，避免面板卡在屏幕上');
  harness.fireWindowEvent({ type: 'keyup', key: 'H', ctrlKey: true, altKey: true, shiftKey: false });
  assert.equal(visible(), false, '失焦取消的按键在松键时不得重新切换');
  harness.advanceTime(1000);
  assert.equal(harness.timeouts.size, 0, '已取消或完成的按键不得遗留定时器');

  const hotkeys = harness.parseMessages().filter((message) => message.kind === 'hotkey');
  assert.deepEqual(hotkeys.map((message) => message.detail.action),
    ['panel-show', 'panel-hide', 'panel-show', 'panel-hide', 'panel-hide', 'panel-show', 'panel-hide']);
  assert.equal(hotkeys[3].detail.gesture, 'long-press');
  assert.equal(hotkeys[4].detail.gesture, 'long-press');
});

test('面板切换键完整消费按下、自动重复和松开事件，组合键不向页面下游透传', async () => {
  const harness = createHarness({
    config: {
      'common.settings.extension-enabled': true,
      'script.ui.panelMode': 'hold',
      'script.ui.panelShortcut': 'Ctrl+Alt+H'
    }
  });
  await harness.run();
  const visible = () => harness.document.documentElement.getAttribute('data-cx-win-panel-visible') === '1';
  const fire = (type, extra = {}) => {
    const event = {
      type, key: 'H', code: 'KeyH', ctrlKey: true, altKey: true, shiftKey: false, repeat: false,
      defaultPrevented: false, propagationStopped: false, immediatePropagationStopped: false,
      preventDefault() { this.defaultPrevented = true; },
      stopPropagation() { this.propagationStopped = true; },
      stopImmediatePropagation() { this.immediatePropagationStopped = true; },
      ...extra
    };
    harness.fireWindowEvent(event);
    return event;
  };
  for (const [index, event] of [fire('keydown'), fire('keydown', { repeat: true }), fire('keydown', { repeat: true }), fire('keyup')].entries()) {
    assert.equal(event.defaultPrevented, true, `event ${index} must prevent default`);
    assert.equal(event.propagationStopped, true, `event ${index} must stop propagation`);
    assert.equal(event.immediatePropagationStopped, true, `event ${index} must stop immediate propagation`);
  }
  assert.equal(visible(), true, '一次短按只切换一次');

  for (const event of [fire('keydown'), fire('keydown', { repeat: true })]) {
    assert.equal(event.defaultPrevented, true);
    assert.equal(event.immediatePropagationStopped, true);
  }
  harness.advanceTime(650);
  assert.equal(visible(), false, '第二次按住达到阈值只执行紧急隐藏');
  const release = fire('keyup');
  assert.equal(release.defaultPrevented, true);
  assert.equal(release.immediatePropagationStopped, true);
  assert.equal(visible(), false);
  assert.equal(harness.timeouts.size, 0);
});

test('原始客户端的退出或吞键组合不启用手动答题和显示面板热键', async () => {
  const blockedPanel = createHarness({
    config: {
      'common.settings.extension-enabled': true,
      'script.ui.panelMode': 'hold',
      'script.ui.panelShortcut': 'Ctrl+Shift+Q'
    }
  });
  await blockedPanel.run();
  const panelMode = blockedPanel.parseMessages().find((message) => message.kind === 'panel-mode');
  assert.equal(panelMode.detail.hasShortcut, true, '原始配置仍来自宿主，便于诊断');
  assert.equal(panelMode.detail.hasKey, false, '已证实会退出客户端的组合必须判定为不可用');
  assert.ok(blockedPanel.document.documentElement.getAttribute('data-cx-win-panel-hold'),
    '面板按键切换仍保持默认隐藏的挂载语义');
  blockedPanel.fireWindowEvent({ type: 'keydown', key: 'Q', code: 'KeyQ', ctrlKey: true, shiftKey: true });
  assert.equal(blockedPanel.document.documentElement.getAttribute('data-cx-win-panel-visible'), null);
  assert.deepEqual(blockedPanel.parseMessages().filter((message) => message.kind === 'hotkey'), []);

  for (const raw of ['Alt+F4', 'Alt+Tab', 'Ctrl+W', 'Win+S', 'Ctrl+Q', 'Ctrl+F4', 'F5', 'Ctrl+R', 'F11', 'F12', 'Ctrl+Shift+I', 'Ctrl+Shift+J', 'Alt+ArrowLeft', 'Alt+ArrowRight']) {
    const unsafe = createHarness({
      config: {
        'common.settings.extension-enabled': true,
        'script.ui.panelMode': 'hold',
        'script.ui.panelShortcut': raw
      }
    });
    await unsafe.run();
    const mode = unsafe.parseMessages().find((message) => message.kind === 'panel-mode');
    assert.equal(mode.detail.hasKey, false, `${raw} 不应被页面当成可用显示键`);
  }

  const blockedAnswer = createHarness({
    config: {
      'common.settings.extension-enabled': true,
      'common.settings.windows-answer-mode': 'manual',
      'common.settings.windows-answer-key': 'Ctrl+Shift+Q'
    }
  });
  await blockedAnswer.run();
  blockedAnswer.fireWindowEvent({ type: 'keydown', key: 'Q', code: 'KeyQ', ctrlKey: true, shiftKey: true });
  assert.deepEqual(blockedAnswer.parseMessages().filter((message) => message.kind === 'hotkey'), [],
    '危险组合不应触发手动答题或转发到其它文档');
  assert.equal(blockedAnswer.dispatched.filter((event) => event.type === 'keydown').length, 0,
    '危险组合不应生成合成键盘事件');
});

test('按键只匹配完整组合：缺少或多按修饰键都不切换', async () => {
  const harness = createHarness({
    config: {
      'common.settings.extension-enabled': true,
      'script.ui.panelMode': 'hold',
      'script.ui.panelShortcut': 'Ctrl+Alt+H'
    }
  });
  await harness.run();
  harness.fireWindowEvent({ type: 'keydown', key: 'H', ctrlKey: true, altKey: false, shiftKey: false });
  assert.equal(harness.document.documentElement.getAttribute('data-cx-win-panel-visible'), null);
  harness.fireWindowEvent({ type: 'keydown', key: 'H', ctrlKey: true, altKey: true, shiftKey: true });
  assert.equal(harness.document.documentElement.getAttribute('data-cx-win-panel-visible'), null);
  harness.fireWindowEvent({ type: 'keyup', key: 'H', ctrlKey: true, altKey: true, shiftKey: true });
  harness.fireWindowEvent({ type: 'keydown', key: 'H', ctrlKey: true, altKey: true, shiftKey: false });
  assert.equal(harness.document.documentElement.getAttribute('data-cx-win-panel-visible'), null,
    '完整组合在松开前只进入短按判定，不提前显示');
  harness.fireWindowEvent({ type: 'keyup', key: 'H', ctrlKey: true, altKey: true, shiftKey: false });
  assert.equal(harness.document.documentElement.getAttribute('data-cx-win-panel-visible'), '1');
});

test('面板组合键可先按主键再补修饰键，自动重复不重复切换，松开只切换一次', async () => {
  const harness = createHarness({
    config: {
      'common.settings.extension-enabled': true,
      'script.ui.panelMode': 'hold',
      'script.ui.panelShortcut': 'Ctrl+Alt+H'
    }
  });
  await harness.run();
  const root = harness.document.documentElement;
  const visible = () => root.getAttribute('data-cx-win-panel-visible') === '1';
  harness.fireWindowEvent({ type: 'keydown', key: 'h', code: 'KeyH' });
  harness.fireWindowEvent({ type: 'keydown', key: 'Control', code: 'ControlRight', ctrlKey: true });
  assert.equal(visible(), false);
  harness.fireWindowEvent({ type: 'keydown', key: 'Alt', code: 'AltLeft', ctrlKey: true, altKey: true });
  assert.equal(visible(), false, '组合补齐后仍要等松开才执行短按切换');
  harness.fireWindowEvent({ type: 'keydown', key: 'h', code: 'KeyH', ctrlKey: true, altKey: true, repeat: true });
  harness.fireWindowEvent({ type: 'keydown', key: 'h', code: 'KeyH', ctrlKey: true, altKey: true, repeat: true });
  assert.equal(visible(), false, '按住产生的自动重复不得反复显示或隐藏');
  harness.fireWindowEvent({ type: 'keyup', key: 'Alt', code: 'AltLeft', ctrlKey: true });
  assert.equal(visible(), true, '完整组合的一次按压只切换为显示');
  harness.fireWindowEvent({ type: 'keyup', key: 'Unidentified', code: 'KeyH', ctrlKey: true, altKey: true });
  harness.fireWindowEvent({ type: 'keyup', key: 'Control', code: 'ControlRight', ctrlKey: false });
  assert.equal(visible(), true, '其余修饰键松开不得再次改变状态');

  harness.fireWindowEvent({ type: 'keydown', key: 'Control', code: 'ControlLeft', ctrlKey: true });
  harness.fireWindowEvent({ type: 'keydown', key: 'Alt', code: 'AltRight', ctrlKey: true, altKey: true });
  harness.fireWindowEvent({ type: 'keydown', key: 'h', code: 'KeyH', ctrlKey: true, altKey: true });
  harness.fireWindowEvent({ type: 'keyup', key: 'Unidentified', code: '', ctrlKey: true, altKey: true });
  assert.equal(visible(), false, '旧内核无法识别松开的键时，仍完成已经命中的一次短按切换');
  const actions = harness.parseMessages().filter(({ kind }) => kind === 'hotkey').map(({ detail }) => detail.action);
  assert.deepEqual(actions, ['panel-show', 'panel-hide']);
});

test('仅在 key 不可用时用 code 或旧内核 keyCode 识别主键，保留布局和输入法语义', async () => {
  const harness = createHarness({
    config: {
      'common.settings.extension-enabled': true,
      'script.ui.panelMode': 'hold',
      'script.ui.panelShortcut': 'Ctrl+H'
    }
  });
  await harness.run();
  const root = harness.document.documentElement;
  const visible = () => root.getAttribute('data-cx-win-panel-visible') === '1';
  const press = (event) => harness.fireWindowEvent({ type: 'keydown', ctrlKey: true, ...event });
  const release = (event) => harness.fireWindowEvent({ type: 'keyup', ctrlKey: true, ...event });
  press({ key: 'a', code: 'KeyH', keyCode: 72 });
  assert.equal(visible(), false, '有效的布局字符优先于键位');
  release({ key: 'a', code: 'KeyH', keyCode: 72 });
  press({ key: 'Unidentified', code: 'KeyH', isComposing: true });
  release({ key: 'Unidentified', code: 'KeyH', isComposing: true });
  press({ key: 'Process', code: 'KeyH', keyCode: 229 });
  release({ key: 'Process', code: 'KeyH', keyCode: 229 });
  press({ key: 'Dead', code: 'KeyH' });
  release({ key: 'Dead', code: 'KeyH' });
  press({ key: 'Unidentified', code: 'MediaPlayPause', keyCode: 72 });
  release({ key: 'Unidentified', code: 'MediaPlayPause', keyCode: 72 });
  assert.equal(visible(), false, '不把输入法、死键或媒体键当成快捷键');
  press({ key: 'Unidentified', code: 'KeyH' });
  assert.equal(visible(), false, '命中后松开前仍处于短按判定');
  release({ key: 'h', code: 'KeyH' });
  assert.equal(visible(), true, '松开后切换为显示');
  press({ key: '\u0008', code: 'KeyH' });
  assert.equal(visible(), true, '旧内核可能只给出 Ctrl 组合产生的控制字符');
  release({ key: 'Control', ctrlKey: false });
  assert.equal(visible(), false);
  release({ key: 'h', code: 'KeyH' });
  press({ key: 'Unidentified', keyCode: 72 });
  assert.equal(visible(), false);
  release({ key: 'Unidentified', keyCode: 72 });
  assert.equal(visible(), true);
});

test('面板组合键不由 AltGr、失焦后的重复键或不完整组合触发', async () => {
  const harness = createHarness({
    config: {
      'common.settings.extension-enabled': true,
      'script.ui.panelMode': 'hold',
      'script.ui.panelShortcut': 'Ctrl+Alt+H'
    }
  });
  await harness.run();
  const root = harness.document.documentElement;
  const visible = () => root.getAttribute('data-cx-win-panel-visible') === '1';
  harness.fireWindowEvent({ type: 'keydown', key: 'h', code: 'KeyH', ctrlKey: true, altKey: true,
    getModifierState: (name) => name === 'AltGraph' });
  assert.equal(visible(), false);
  harness.fireWindowEvent({ type: 'keydown', key: 'h', code: 'KeyH', ctrlKey: true, altKey: true });
  assert.equal(visible(), false);
  harness.fireWindowEvent({ type: 'blur' });
  harness.fireWindowEvent({ type: 'keydown', key: 'h', code: 'KeyH', ctrlKey: true, altKey: true, repeat: true });
  harness.fireWindowEvent({ type: 'keydown', key: 'Alt', code: 'AltRight', ctrlKey: true, altKey: true });
  assert.equal(visible(), false);
  harness.fireWindowEvent({ type: 'keydown', key: 'h', code: 'KeyH', ctrlKey: true, altKey: true });
  harness.fireWindowEvent({ type: 'keyup', key: 'h', code: 'KeyH', ctrlKey: true, altKey: true });
  assert.equal(visible(), true);
  harness.fireDocumentEvent({ type: 'visibilitychange' });
  assert.equal(visible(), false);
  harness.fireWindowEvent({ type: 'keydown', key: 'Alt', code: 'AltRight', ctrlKey: true, altKey: true });
  assert.equal(visible(), false, '切页清掉旧的主键状态');
});

test('Ctrl+Shift+A 在修饰键快照缺失时仍遵循当前窗口的按下和松开事件', async () => {
  const harness = createHarness({ config: {
    'script.ui.panelMode': 'hold',
    'script.ui.panelShortcut': 'Ctrl+Shift+A',
  } });
  await harness.run();
  const visible = () => harness.document.documentElement.getAttribute('data-cx-win-panel-visible') === '1';
  const key = (type, code, fields = {}) => harness.fireWindowEvent({ type, code, key: 'Unidentified', ...fields });
  for (const ctrl of ['ControlLeft', 'ControlRight']) {
    for (const shift of ['ShiftLeft', 'ShiftRight']) {
      key('keydown', ctrl);
      key('keydown', shift);
      assert.equal(visible(), false);
      key('keydown', 'KeyA', { key: '\u0001' });
      assert.equal(visible(), false, '缺少修饰键标志时仍能识别完整组合，但松开前不提前显示');
      key('keyup', shift, { ctrlKey: true, shiftKey: true });
      assert.equal(visible(), true, '即使修饰键快照滞后，松开一次也只切换一次');
      key('keyup', 'KeyA');
      key('keyup', ctrl);
      harness.fireDocumentEvent({ type: 'visibilitychange' });
      assert.equal(visible(), false);
    }
  }
  key('keydown', 'KeyA', { key: 'A', ctrlKey: true });
  assert.equal(visible(), false);
  key('keyup', 'KeyA');
  key('keydown', 'ControlLeft');
  key('keydown', 'ShiftRight');
  harness.fireWindowEvent({ type: 'blur' });
  key('keydown', 'KeyA');
  assert.equal(visible(), false, '不复用离开窗口前的修饰键');
  key('keyup', 'KeyA');
  key('keydown', 'KeyA', { key: 'a', ctrlKey: true, shiftKey: true, altKey: true });
  assert.equal(visible(), false);
  key('keyup', 'KeyA');
  key('keydown', 'KeyA', { key: 'A', ctrlKey: true, shiftKey: true, keyCode: 229 });
  assert.equal(visible(), false, '保留输入法编辑键');
  key('keydown', 'KeyA', { key: 'A', ctrlKey: true, shiftKey: true });
  assert.equal(visible(), false);
  harness.fireDocumentEvent({ type: 'compositionstart' });
  assert.equal(visible(), false);
  key('keydown', 'KeyA', { key: 'A', ctrlKey: true, shiftKey: true });
  assert.equal(visible(), false);
  key('keyup', 'Unidentified', { ctrlKey: true, shiftKey: true });
  assert.equal(visible(), true, '无法识别松开的键时仍完成已经命中的一次短按');
  key('keydown', 'KeyA', { key: 'A', ctrlKey: true, shiftKey: true });
  harness.fireWindowEvent({ type: 'pagehide' });
  assert.equal(visible(), false, '页面离开后不保留显示状态');
  key('keydown', 'ControlRight');
  key('keydown', 'ShiftLeft');
  harness.window.__CX_WIN_ON_CONFIG__({ kind: 'config', values: { 'script.ui.panelShortcut': 'Ctrl+Shift+B' } });
  key('keydown', 'KeyB');
  assert.equal(visible(), false, '切换配置后重新按键');
});

test('宿主完整配置刷新保留面板切换模式；新配置生效前取消进行中的按压', async () => {
  const config = {
    'common.settings.windows-panel-enabled': true,
    'script.ui.panelMode': 'hold',
    'script.ui.panelShortcut': 'Ctrl+Alt+H'
  };
  const harness = createHarness({ config });
  await harness.run();
  const root = harness.document.documentElement;
  harness.window.__CX_WIN_ON_CONFIG__({ kind: 'config', replace: true, values: config });
  assert.equal(root.getAttribute('data-cx-win-panel-hold'), '1');
  assert.equal(root.getAttribute('data-cx-win-panel-visible'), null);

  harness.fireWindowEvent({ type: 'keydown', key: 'H', ctrlKey: true, altKey: true });
  assert.equal(root.getAttribute('data-cx-win-panel-visible'), null);
  harness.fireWindowEvent({ type: 'keyup', key: 'Control', altKey: true });
  assert.equal(root.getAttribute('data-cx-win-panel-visible'), '1');

  harness.fireWindowEvent({ type: 'keydown', key: 'H', ctrlKey: true, altKey: true });
  harness.window.__CX_WIN_ON_CONFIG__({ kind: 'config', replace: true, values: {
    ...config, 'script.ui.panelShortcut': 'F9'
  } });
  assert.equal(root.getAttribute('data-cx-win-panel-visible'), null);
  harness.fireWindowEvent({ type: 'keydown', key: 'F9' });
  assert.equal(root.getAttribute('data-cx-win-panel-visible'), null);
  harness.fireWindowEvent({ type: 'keyup', key: 'F9' });
  assert.equal(root.getAttribute('data-cx-win-panel-visible'), '1');
  harness.window.__CX_WIN_ON_CONFIG__({ kind: 'config', replace: true, values: {
    'common.settings.windows-panel-enabled': true,
    'script.ui.panelMode': 'always'
  } });
  assert.equal(root.getAttribute('data-cx-win-panel-hold'), null);
  assert.equal(root.getAttribute('data-cx-win-panel-visible'), null);
  assert.equal(harness.storage.has('script.ui.panelShortcut'), false);
});

test('答题键补发到其它可访问文档，且不在当前文档重复放行', async () => {
  const topEvents = [];
  const topDocument = {
    dispatchEvent(event) { topEvents.push(event); return true; }
  };
  const harness = createHarness({
    config: {
      'common.settings.extension-enabled': true,
      'common.settings.windows-answer-mode': 'manual',
      'common.settings.windows-answer-key': 'Ctrl+Alt+Shift+S'
    },
    isTopFrame: false,
    topDocument
  });
  await harness.run();

  harness.fireWindowEvent({ type: 'keydown', key: 'S', ctrlKey: true, altKey: true, shiftKey: true });
  assert.equal(topEvents.length, 1, '焦点文档之外必须收到一次合成按键');
  assert.equal(topEvents[0].type, 'keydown');
  assert.equal(topEvents[0].key, 'S');
  assert.equal(topEvents[0].ctrlKey, true);
  assert.equal(topEvents[0].altKey, true);
  assert.equal(topEvents[0].shiftKey, true);
  assert.equal(topEvents[0].__cxWinSyntheticKey, true, '合成事件必须可识别，避免无限转发');
  assert.equal(topEvents[0].__cxWinOriginalKeydown.key, 'S', '原始事件用于合并直达和转发的按键');
  assert.equal(harness.dispatched.filter((event) => event.type === 'keydown').length, 0,
    '同一文档不能再补发一次，否则一次按键会放行两道题');
  const hotkeys = harness.parseMessages().filter((message) => message.kind === 'hotkey');
  assert.equal(hotkeys.length, 1);
  assert.equal(hotkeys[0].detail.action, 'answer');

  harness.fireWindowEvent({ type: 'keydown', key: 'S', ctrlKey: true, altKey: false, shiftKey: true });
  harness.fireWindowEvent({ type: 'keydown', key: 'S', ctrlKey: true, altKey: true, shiftKey: true, repeat: true });
  assert.equal(topEvents.length, 1, '组合不完整时不得补发');
});

test('面板按键切换在按键缺失时仍然隐藏面板，不退化成一直显示', async () => {
  const harness = createHarness({
    config: {
      'common.settings.extension-enabled': true,
      'common.settings.windows-panel-enabled': true,
      'script.ui.panelMode': 'hold'
    }
  });
  await harness.run();
  assert.equal(harness.document.documentElement.getAttribute('data-cx-win-panel-hold'), '1',
    'hold 模式必须永远先藏面板，按键缺失也不能常显');
  assert.ok(harness.document.getElementById('chaoxing-plus-windows-panel-hold-style'));

  const report = harness.parseMessages().filter((message) => message.kind === 'panel-mode');
  assert.equal(report.length, 1, '启动时必须上报生效的面板模式供宿主日志判定');
  assert.deepEqual(report[0].detail, { mode: 'hold', hasShortcut: false, hasKey: false });

  // 没有可用按键时，按键事件既不能打开面板，也不能报错。
  harness.fireWindowEvent({ type: 'keydown', key: 'H', ctrlKey: true, altKey: true, shiftKey: false });
  assert.equal(harness.document.documentElement.getAttribute('data-cx-win-panel-visible'), null);
});

test('面板模式上报包含可用按键时的三种取值', async () => {
  const harness = createHarness({
    config: {
      'common.settings.extension-enabled': true,
      'common.settings.windows-panel-enabled': true,
      'script.ui.panelMode': 'hold',
      'script.ui.panelShortcut': 'Ctrl+Alt+H'
    }
  });
  await harness.run();
  const report = harness.parseMessages().filter((message) => message.kind === 'panel-mode');
  assert.deepEqual(report.map((message) => message.detail), [
    { mode: 'hold', hasShortcut: true, hasKey: true }
  ]);
});

test('非手动模式或未配置答题键时不安装答题键转发', async () => {
  const topEvents = [];
  const harness = createHarness({
    config: { 'common.settings.extension-enabled': true, 'common.settings.windows-answer-mode': 'auto' },
    isTopFrame: false,
    topDocument: { dispatchEvent(event) { topEvents.push(event); return true; } }
  });
  await harness.run();
  harness.fireWindowEvent({ type: 'keydown', key: 'F8' });
  assert.equal(topEvents.length, 0);
  assert.deepEqual(harness.parseMessages().filter((message) => message.kind === 'hotkey'), []);
});

test('面板按键切换在 documentElement 尚未建立时于 DOM 就绪后补应用', async () => {
  const harness = createHarness({
    config: {
      'common.settings.extension-enabled': true,
      'common.settings.windows-panel-enabled': true,
      'script.ui.panelMode': 'hold',
      'script.ui.panelShortcut': 'Ctrl+Alt+H'
    },
    withDocumentElement: false,
    readyState: 'loading'
  });
  await harness.run();
  // document_start 注入时根节点还不存在：此时什么都不能写，但按键桥必须已经装好。
  assert.equal(harness.document.documentElement, null);
  assert.equal(harness.document.getElementById('chaoxing-plus-windows-panel-hold-style'), null);

  harness.document.documentElement = new FakeElement('html');
  harness.fireDomContentLoaded();

  assert.equal(harness.document.documentElement.getAttribute('data-cx-win-panel-hold'), '1',
    'DOM 就绪后必须补上面板切换模式标记，否则面板会一直可见');
  assert.ok(harness.document.getElementById('chaoxing-plus-windows-panel-hold-style'), '隐藏规则必须补注入');
  assert.ok(harness.document.body.children.some((child) => child.id === 'panel-common-work-results'),
    '面板壳在 DOM 就绪后才挂载，必须同时已处于隐藏状态');
});

test('焦点在子 frame 时短按切换作用于顶层文档里的面板', async () => {
  const topDocument = {
    documentElement: new FakeElement('html'),
    head: null,
    createElement(tagName) { return new FakeElement(tagName); },
    createTextNode(text) { return { nodeType: 3, textContent: String(text) }; },
    getElementById() { return null; },
    addEventListener() {},
    querySelectorAll() { return []; }
  };
  topDocument.head = new FakeElement('head');
  const harness = createHarness({
    config: {
      'common.settings.extension-enabled': true,
      'common.settings.windows-panel-enabled': true,
      'script.ui.panelMode': 'hold',
      'script.ui.panelShortcut': 'Ctrl+Alt+H'
    },
    isTopFrame: false,
    topDocument
  });
  await harness.run();

  harness.fireWindowEvent({ type: 'keydown', key: 'H', ctrlKey: true, altKey: true, shiftKey: false });
  assert.equal(topDocument.documentElement.getAttribute('data-cx-win-panel-visible'), null);
  harness.fireWindowEvent({ type: 'keyup', key: 'H', ctrlKey: true, altKey: true, shiftKey: false });
  assert.equal(topDocument.documentElement.getAttribute('data-cx-win-panel-visible'), '1',
    '面板挂在顶层文档时，子 frame 里的一次短按也要切换显示状态');
  harness.fireWindowEvent({ type: 'keydown', key: 'H', ctrlKey: true, altKey: true, shiftKey: false });
  harness.fireWindowEvent({ type: 'keyup', key: 'H', ctrlKey: true, altKey: true, shiftKey: false });
  assert.equal(topDocument.documentElement.getAttribute('data-cx-win-panel-visible'), null);
});

test('bootstrap 上报全局未捕获错误与 Promise 拒绝时仅发脱敏阶段与顶层标记，不泄露错误原文且受次数上限保护', async () => {
  const harness = createHarness({
    config: {
      'common.settings.extension-enabled': true,
      'common.settings.windows-answer-mode': 'manual',
      'common.settings.windows-answer-key': 'Ctrl+Q'
    }
  });
  await harness.run();
  const pageConfig = harness.parseMessages().find((message) => message.kind === 'page-config');
  assert.equal(pageConfig?.detail?.answerBlocked, true, '危险答题快捷键应在 page-config 中标记为已阻止');

  const errWithMixedStack = new TypeError('secret-message-body-never-upload');
  errWithMixedStack.stack = [
    'TypeError: secret-message-body-never-upload',
    '    at renderPanel (chaoxing-plus.windows.js:412:18)',
    '    at thirdPartyLeak (https://mooc1.chaoxing.com/exam-ans?cpi=9988&enc=secret:77:9)',
    '    at bootInit (windows-bootstrap.js:95:4)'
  ].join('\n');
  harness.fireWindowEvent({
    type: 'error',
    error: errWithMixedStack,
    message: 'secret-token-should-never-appear'
  });
  for (let i = 0; i < 11; i += 1) {
    harness.fireWindowEvent({
      type: i % 2 === 0 ? 'unhandledrejection' : 'error',
      message: 'secret-token-should-never-appear',
      reason: { stack: 'secret-stack-trace' }
    });
  }
  const runtimeMessages = harness.parseMessages().filter((message) => message.kind === 'page-runtime');
  assert.equal(runtimeMessages.length, 8, '单文档错误上报应受上限保护，避免洪泛');
  assert.deepEqual(runtimeMessages[0].detail, {
    stage: 'window-error',
    top: true,
    errorType: 'TypeError',
    stack: 'renderPanel@chaoxing-plus.windows.js:412:18 <- bootInit@windows-bootstrap.js:95:4'
  });
  assert.deepEqual(runtimeMessages[1].detail, { stage: 'unhandled-rejection', top: true });
  const raw = JSON.stringify(runtimeMessages);
  assert.equal(raw.includes('secret-message-body'), false);
  assert.equal(raw.includes('mooc1.chaoxing.com'), false);
  assert.equal(raw.includes('thirdPartyLeak'), false);
  assert.equal(raw.includes('cpi=9988'), false);
  assert.equal(raw.includes('secret-token'), false);
  assert.equal(raw.includes('secret-stack'), false);
});

test('bootstrap 在调试模式下忽略错误与堆栈白名单过滤，上报完整原始消息、第三方调用帧、页面配置及超过8条异常', async () => {
  const harness = createHarness({
    config: {
      'common.settings.extension-enabled': true,
      'common.settings.tiku-adapter.baseurl': 'https://adapter.debug.test',
      'common.settings.windows-answer-mode': 'manual',
      'common.settings.windows-answer-key': 'F9',
      'script.ui.panelMode': 'hold',
      'script.ui.panelShortcut': 'Ctrl+Alt+H'
    }
  });
  harness.window.__CX_WIN_DEBUG_MODE__ = true;
  await harness.run();

  assert.equal(harness.window.__CX_WIN_HOST__.isDebugMode(), true);
  const pageConfig = harness.parseMessages().find((message) => message.kind === 'page-config');
  assert.equal(pageConfig?.detail?.debugMode, true);
  assert.equal(pageConfig?.detail?.baseurl, 'https://adapter.debug.test');
  assert.equal(pageConfig?.detail?.answerKey, 'F9');
  assert.equal(pageConfig?.detail?.panelShortcut, 'Ctrl+Alt+H');
  assert.equal(pageConfig?.detail?.href, harness.window.location.href);

  const errWithThirdPartyStack = new Error('raw-debug-message-value');
  errWithThirdPartyStack.name = 'CustomDebugError';
  errWithThirdPartyStack.stack = [
    'CustomDebugError: raw-debug-message-value',
    '    at thirdPartyFrame (https://mooc1.chaoxing.com/exam-ans?cpi=9988&enc=secret:77:9)',
    '    at bootInit (windows-bootstrap.js:95:4)'
  ].join('\n');

  harness.fireWindowEvent({
    type: 'error',
    error: errWithThirdPartyStack,
    message: 'raw-debug-message-value',
    filename: 'https://mooc1.chaoxing.com/exam-ans',
    lineno: 77,
    colno: 9
  });
  for (let i = 0; i < 12; i += 1) {
    harness.fireWindowEvent({
      type: 'unhandledrejection',
      reason: new Error(`rejection-detail-${i}`)
    });
  }

  const runtimeMessages = harness.parseMessages().filter((message) => message.kind === 'page-runtime');
  assert.equal(runtimeMessages.length, 13, '调试模式应放开 8 条错误上报上限');
  assert.equal(runtimeMessages[0].detail.errorType, 'CustomDebugError');
  assert.equal(runtimeMessages[0].detail.message, 'raw-debug-message-value');
  assert.equal(runtimeMessages[0].detail.stack, errWithThirdPartyStack.stack);
  assert.equal(runtimeMessages[0].detail.filename, 'https://mooc1.chaoxing.com/exam-ans');
  assert.equal(runtimeMessages[0].detail.lineno, 77);
  assert.equal(runtimeMessages[0].detail.colno, 9);
  assert.equal(runtimeMessages[0].detail.href, harness.window.location.href);
  assert.equal(runtimeMessages[12].detail.message, 'rejection-detail-11');
});
