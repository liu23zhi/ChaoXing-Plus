import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { runInNewContext } from 'node:vm';

function createFakeTimers() {
  const timers = new Map();
  let nextId = 1;
  return {
    setTimeout(fn, ms) {
      const id = nextId++;
      timers.set(id, { fn, ms });
      return id;
    },
    clearTimeout(id) {
      timers.delete(id);
    },
    async flushAll() {
      const pending = Array.from(timers.entries());
      timers.clear();
      for (const [, entry] of pending) {
        entry.fn();
        await Promise.resolve();
      }
    },
    size() {
      return timers.size;
    }
  };
}

test('EXE 多浏览器弱网下 authorize 挂起或首检失败不阻塞面板启动，并自动退避重试解锁', async () => {
  const code = (await Promise.all(['ordinary-provider.js', 'extension-entry.js'].map(name =>
    readFile(new URL('../src/' + name, import.meta.url), 'utf8')))).join('\n');
  const timers = createFakeTimers();
  let authorizeCalls = 0;
  let resolveFirstAuth;
  const hostStorage = {
    'common.settings.extension-enabled': true,
    'common.settings.tiku-adapter.baseurl': 'https://tiku.example.test',
    'common.settings.tiku-adapter.key': 'tk_weak_network_fixture',
    'common.settings.device-id': 'host-device',
    'common.settings.device-instance': '01234567-89ab-4cde-8f01-23456789abcd'
  };
  const win = new EventTarget();
  const doc = new EventTarget();
  doc.readyState = 'interactive';
  doc.documentElement = { dataset: {}, setAttribute() {}, removeAttribute() {}, appendChild() {} };
  doc.body = { appendChild() {} };
  doc.head = { appendChild() {} };
  doc.getElementById = () => null;
  doc.querySelector = () => null;
  doc.querySelectorAll = () => [];
  doc.createElement = () => ({ dataset: {}, style: {}, appendChild() {} });

  const scope = {
    window: win, document: doc, navigator: { onLine: true },
    location: { href: 'https://mooc1.chaoxing.com/exam-ans/test' },
    btoa, Event, EventTarget, CustomEvent, URL,
    setTimeout: timers.setTimeout, clearTimeout: timers.clearTimeout,
    mountCxAgreement() {},
    chrome: {
      runtime: {
        id: 'ext-native-id',
        getManifest: () => ({ version_name: '普通 Windows 原生通道 v1', permissions: ['nativeMessaging'] }),
        getURL: p => 'chrome-extension://ext-native-id/' + p,
        sendMessage(msg, cb) {
          if (msg?.operation === 'authorize') {
            authorizeCalls += 1;
            const p = authorizeCalls === 1
              ? new Promise(r => { resolveFirstAuth = r; })
              : Promise.resolve({ allowed: true });
            if (typeof cb === 'function') void p.then(cb);
            return p;
          }
          if (typeof cb === 'function') cb({ paused: false });
          return Promise.resolve({ paused: false });
        }
      },
      storage: {
        onChanged: { addListener() {} },
        local: { get(_keys, reply) { reply(hostStorage); }, set() {} }
      }
    }
  };
  scope.globalThis = scope;
  win.top = win;
  win.self = win;

  runInNewContext(code, scope);
  // 即使 authorize 仍在弱网挂起，__CXPLUS_EXTENSION_BOOT__ 必须立刻放行以挂载面板，
  // 同时 settingsLocked 保持锁定不暴露令牌。
  const booted = await scope.__CXPLUS_EXTENSION_BOOT__;
  assert.equal(booted, true, '多浏览器弱网下不得因 authorize 阻塞面板启动');
  assert.equal(scope.__CXPLUS_PRIVATE_SETTINGS__.locked(), true, '授权确认前令牌必须保持锁定');
  assert.equal(scope.__CXPLUS_PRIVATE_SETTINGS__.get('common.settings.tiku-adapter.key'), undefined);

  // 第一次弱网超时返回 allowed=false 后，应安排退避重试并在恢复后自动解锁。
  resolveFirstAuth({ allowed: false });
  await new Promise(r => setImmediate(r));
  assert.equal(scope.__CXPLUS_PRIVATE_SETTINGS__.locked(), true);
  assert.ok(timers.size() >= 1, '授权失败后应自动排期重试');
  await timers.flushAll();
  await new Promise(r => setImmediate(r));
  assert.equal(authorizeCalls, 2);
  assert.equal(scope.__CXPLUS_PRIVATE_SETTINGS__.locked(), false, '重试通过后应自动解锁');
  assert.equal(scope.__CXPLUS_PRIVATE_SETTINGS__.get('common.settings.tiku-adapter.key'), 'tk_weak_network_fixture');
});

test('扩展与 windows-bootstrap 在弱网阻塞 DOMContentLoaded 时通过兜底定时器挂载且不重复触发', async () => {
  const bootstrapSource = await readFile(new URL('../windows/share-file/windows-bootstrap.js', import.meta.url), 'utf8');
  const timers = createFakeTimers();
  const logs = [];
  const doc = new EventTarget();
  doc.readyState = 'loading';
  doc.documentElement = { attributes: {}, setAttribute(k, v) { this.attributes[k] = v; }, getAttribute(k) { return this.attributes[k] ?? null; }, removeAttribute(k) { delete this.attributes[k]; }, appendChild() {} };
  doc.body = { children: [], appendChild(node) { node.parentNode = this; this.children.push(node); } };
  doc.head = { children: [], appendChild(node) { this.children.push(node); } };
  doc.getElementById = id => doc.body.children.find(n => n.id === id) || null;
  doc.querySelectorAll = () => [];
  doc.createElement = tag => ({ tagName: tag, id: '', style: {}, children: [], setAttribute() {}, getAttribute() { return null; }, appendChild(c) { this.children.push(c); }, addEventListener() {} });
  doc.createTextNode = text => ({ textContent: text });

  const win = new EventTarget();
  win.document = doc;
  win.top = win;
  win.self = win;
  win.location = { href: 'https://mooc1.chaoxing.com/exam-ans/exam/test/reVersionTestStartNew', origin: 'https://mooc1.chaoxing.com', pathname: '/exam-ans/exam/test/reVersionTestStartNew' };
  win.setTimeout = timers.setTimeout;
  win.clearTimeout = timers.clearTimeout;
  win.__CX_WIN_INSTANCE__ = 'weak-net-bootstrap';
  win.__CX_WIN_CONFIG_JSON__ = { 'common.settings.extension-enabled': true, 'common.settings.windows-panel-enabled': true };

  const scope = {
    window: win, document: doc,
    console: { log(msg) { logs.push(String(msg)); } },
    setTimeout: timers.setTimeout, clearTimeout: timers.clearTimeout
  };
  runInNewContext(bootstrapSource, scope);

  const readyBefore = logs.filter(m => m.includes('"kind":"ready"'));
  assert.equal(readyBefore.length, 0, 'loading 初始阶段尚未发 ready');
  assert.ok(timers.size() >= 1, 'loading 阶段必须注册弱网兜底定时器');

  await timers.flushAll();
  const readyAfterFallback = logs.filter(m => m.includes('"kind":"ready"'));
  assert.equal(readyAfterFallback.length, 1, 'DOMContentLoaded 阻塞时兜底定时器必须发出 ready 信号');

  // 随后页面迟到的 DOMContentLoaded 不得重复发送 ready。
  doc.readyState = 'interactive';
  doc.dispatchEvent(new Event('DOMContentLoaded'));
  const readyAfterLateDcl = logs.filter(m => m.includes('"kind":"ready"'));
  assert.equal(readyAfterLateDcl.length, 1, '迟到的 DOMContentLoaded 不得重复触发 ready');
});
