import test from 'node:test';
import assert from 'node:assert/strict';
import { registerAgreement } from '../src/extension-agreement-worker.js';

const instance = '01234567-89ab-4cde-8f01-23456789abcd';
const hostName = 'org.cxplus.ordinary_0123456789ab4cde8f0123456789abcd';
const sender = { id: 'owned-extension', tab: { id: 7 }, frameId: 0, documentId: 'owned-document',
  documentLifecycle: 'active', url: 'https://www.chaoxing.com/owned', origin: 'https://www.chaoxing.com' };
const request = { kind: 'chaoxing-plus:agreement', operation: 'authorize' };

function owned({ marker = { hostName, instance }, replies = [], error, timeoutMs, beforeReply } = {}) {
  const call = [], listeners = [], removed = [];
  let changed;
  const hook = { addListener() {} };
  const runtime = {
    id: sender.id, getURL: path => 'chrome-extension://owned-extension/' + path,
    onMessage: { addListener: cb => listeners.push(cb) }, onInstalled: hook,
    sendNativeMessage(name, message, reply) {
      call.push({ name, message });
      if (!timeoutMs) {
        beforeReply?.();
        runtime.lastError = error;
        try { reply(replies.shift()); } finally { delete runtime.lastError; }
      }
    }
  };
  const browser = {
    runtime, tabs: { onRemoved: hook }, storage: {
      local: { async get() { throw new Error('native authority read mutable local storage'); } },
      session: { get: async () => ({ 'cxplus.ordinary.native.v1': marker }),
        remove: async key => { removed.push(key); marker = undefined; } },
      onChanged: { addListener(fn) { changed = fn; } }
    }
  };
  registerAgreement(browser, 'https://fixture.invalid', { ordinaryNative: true, timeoutMs });
  return { call, removed, change: updates => changed(updates, 'local'), send: (data = request, source = sender) => new Promise(resolve => {
    if (!listeners[0](data, source, resolve)) resolve(undefined);
  }) };
}

test('native child gets exactly one current boolean, never forwards content fields or credentials', async () => {
  const { send, call } = owned({ replies: [{ allowed: true }, { allowed: false }] });
  assert.deepEqual(await send(), { allowed: true });
  assert.deepEqual(await send(), { allowed: false });
  const expected = { name: hostName, message: { op: 'authorize', instance } };
  assert.deepEqual(call, [expected, expected]); // no cached allow after a denial
  assert.deepEqual(await send({ ...request, base: 'https://fixture.invalid', keyHash: '0'.repeat(64) }), { allowed: false });
  assert.deepEqual(call, [expected, expected]);
});

test('first host injection and preferences keep the session, while a provider edit retires even an in-flight grant', async () => {
  const key = 'common.settings.tiku-adapter.baseurl';
  const local = 'http://127.0.0.1:8060';
  const profile = owned({ replies: [{ allowed: true }] });
  profile.change({ [key]: { newValue: local }, 'common.settings.device-instance': { newValue: instance } });
  profile.change({ 'cx.new.study.enableLocalQuestionCache': { oldValue: true, newValue: false } });
  assert.deepEqual(await profile.send(), { allowed: true });
  assert.deepEqual(profile.removed, []);
  const pending = owned({ replies: [{ allowed: true }], beforeReply() {
    pending.change({ [key]: { oldValue: local, newValue: 'http://127.0.0.1:8061' } });
  } });
  assert.deepEqual(await pending.send(), { allowed: false });
  assert.deepEqual(pending.removed, ['cxplus.ordinary.native.v1']);
  assert.deepEqual(await pending.send(), { allowed: false });
  assert.equal(pending.call.length, 1);
});

test('untrusted document, absent marker, bad reply, port errors and timeouts fail closed', async () => {
  const blocked = owned();
  for (const source of [
    { ...sender, id: 'another-extension' }, { ...sender, origin: 'https://fixture.invalid' },
    { ...sender, url: 'https://evil.chaoxing.com.invalid/' }, { ...sender, url: 'about:blank' },
    { ...sender, documentLifecycle: 'cached' }, { ...sender, documentId: undefined }
  ]) assert.notDeepEqual(await blocked.send(request, source), { allowed: true });
  assert.deepEqual(blocked.call, []);
  const absent = owned({ marker: null });
  assert.deepEqual(await absent.send(), { allowed: false });
  assert.deepEqual(absent.call, []);
  assert.deepEqual(await owned({ marker: { hostName, instance, key: 'synthetic-not-a-credential' } }).send(), { allowed: false });
  assert.deepEqual(await owned({ replies: [{ allowed: true, token: 'synthetic-not-a-credential' }] }).send(), { allowed: false });
  assert.deepEqual(await owned({ replies: [{ allowed: 'true' }] }).send(), { allowed: false });
  assert.deepEqual(await owned({ replies: [{ allowed: true }], error: { message: 'no port' } }).send(), { allowed: false });
  assert.deepEqual(await owned({ timeoutMs: 15 }).send(), { allowed: false });
});

test('native image access requires the host image notice marker and live session authorization', async () => {
  const imageRequest = { ...request, operation: 'authorize-images' };
  const old = owned({ replies: [{ allowed: true }] });
  assert.deepEqual(await old.send(imageRequest), { allowed: false });
  assert.deepEqual(await old.send(), { allowed: true });
  const marker = { hostName, instance, imageAgreement: true };
  const current = owned({ marker, replies: [{ allowed: true }, { allowed: false }, { allowed: true }] });
  assert.deepEqual(await current.send(imageRequest), { allowed: true });
  assert.deepEqual(await current.send(imageRequest), { allowed: false });
  assert.deepEqual(await current.send(), { allowed: true });
  assert.deepEqual(await current.send({ ...imageRequest, imageAgreement: true }), { allowed: false });
  assert.deepEqual(current.call, Array(3).fill({ name: hostName, message: { op: 'authorize', instance } }));
});
