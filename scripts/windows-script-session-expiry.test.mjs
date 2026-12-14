import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { resolve } from 'node:path';
import { pathToFileURL } from 'node:url';
import vm from 'node:vm';

const fromRepo = (file) => pathToFileURL(resolve(file));
const bootstrap = await readFile(fromRepo('windows/share-file/windows-bootstrap.js'), 'utf8');
const url = 'https://example.invalid/';
const kind = 'script-session-expired';
const eventName = 'chaoxing-plus:' + kind;
const prefix = '__CX_WIN_MSG__';

function makePage({ top = true, registration = 'available' } = {}) {
  const messages = [];
  const window = new EventTarget();
  window.self = window;
  window.top = top ? window : {};
  window.location = { href: url, origin: 'https://example.invalid', pathname: '/' };
  let registrations = 0;
  const addEventListener = window.addEventListener.bind(window);
  if (registration === 'missing') window.addEventListener = undefined;
  else window.addEventListener = (name, handler, options) => {
    if (name === eventName) {
      registrations += 1;
      if (registration === 'throws') throw new Error('fixture rejected registration');
    }
    addEventListener(name, handler, options);
  };
  const context = vm.createContext({
    window,
    document: { readyState: 'complete', addEventListener() {} },
    console: { log(value) { messages.push(String(value)); } }
  });
  const readMessages = () => messages.filter((value) => value.startsWith(prefix));
  const decoded = () => readMessages().map((value) => JSON.parse(value.slice(prefix.length)));
  return {
    evaluate: (source) => vm.runInContext(source, context),
    dispatchExpiry: () => window.dispatchEvent(new Event(eventName)),
    expiryMessages: () => decoded().filter((message) => message.kind === kind),
    get ready() { return decoded().some((message) => message.kind === 'ready'); },
    get registrations() { return registrations; }
  };
}

test('the native bootstrap signals ready even without an expiry listener API', () => {
  for (const options of [{}, {top: false}, {registration: 'missing'}, {registration: 'throws'}]) {
    const page = makePage(options);
    page.evaluate('window.__CX_WIN_CONFIG_JSON__ = {}; window.__CX_WIN_INSTANCE__ = "fixture";');
    page.evaluate(bootstrap);
    assert.equal(page.ready, true);
    page.dispatchExpiry();
    assert.equal(page.registrations, 0);
    assert.deepEqual(page.expiryMessages(), []);
  }
});
