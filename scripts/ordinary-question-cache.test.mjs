import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createHash, randomUUID } from 'node:crypto';
import { registerOrdinaryQuestionCache } from '../src/ordinary-question-cache.js';

const empty = '0'.repeat(64);
const kind = 'chaoxing-plus:ordinary-question-cache';
const sender = { id: 'test', origin: 'https://study.chaoxing.com', url: 'https://study.chaoxing.com/owned',
  tab: { id: 1 }, frameId: 0, documentId: 'owned', documentLifecycle: 'active' };
const example = (title, answer = '分区专用答案') => ({ title, answer, from: '本地测试', irrelevant: 'never persisted' });

function launch(disk, { base = 'https://fixture.invalid', token = 'tk_private-fixture', disabled, memory } = {}) {
  let receive, changed;
  const instance = randomUUID();
  const hostName = 'org.cxplus.ordinary_' + instance.replaceAll('-', '');
  const scope = JSON.stringify([base, token]);
  const values = { 'common.settings.tiku-adapter.baseurl': base, 'common.settings.tiku-adapter.key': token,
    'common.settings.device-instance': instance, 'cx.new.study.enableLocalQuestionCache': !disabled,
    'common.settings.windows-no-disk-write': !!memory };
  const frames = [];
  const runtime = {
    id: 'test', onMessage: { addListener: fn => { receive = fn; } },
    sendNativeMessage(host, packet, respond) {
      assert.equal(host, hostName);
      assert.deepEqual(Object.keys(packet), ['questionCacheV1']);
      const [session, revision, data, ...extra] = packet.questionCacheV1.split(':');
      assert.equal(session, instance);
      assert.deepEqual(extra, []);
      assert.match(revision, /^[a-f0-9]{64}$/);
      assert.match(data, /^[a-zA-Z0-9_-]*$/);
      assert.ok(data.length <= 768 * 1024);
      frames.push(data);
      // Two workers can arrive with the same revision. Exactly one commits.
      setImmediate(() => {
        const current = disk.get(scope) ?? { revision: empty, data: '' };
        let reply;
        if (current.revision !== revision) reply = current.revision + ':' + current.data;
        else if (!data) reply = revision + ':';
        else {
          const digest = createHash('sha256').update(data).digest('hex');
          disk.set(scope, { revision: digest, data });
          reply = digest + ':';
        }
        respond({ questionCacheV1: reply });
      });
    }
  };
  registerOrdinaryQuestionCache({
    runtime, storage: {
      onChanged: { addListener: fn => { changed = fn; } },
      session: { get: async slot => ({ [slot]: { instance, hostName } }) },
      local: { get: async () => ({ ...values }) }
    }
  });
  const send = (request, source = sender) => new Promise(resolve => {
    if (!receive({ kind, ...request }, source, resolve)) resolve(false);
  });
  return {
    frames, scope, send, runtime,
    reset() { changed({ 'common.settings.tiku-adapter.key': {} }, 'local'); },
    read: () => send({ op: 'read' }),
    append: (items, generation = 'initial') => send({ op: 'append', generation, items }),
    clear: (generation = 'initial') => send({ op: 'clear', generation })
  };
}

test('separate ordinary sessions merge concurrent edits, preserve query distinctions, and load after restart', async () => {
  const store = new Map();
  const edge = launch(store), chrome = launch(store);
  assert.deepEqual((await edge.read()).rows, []);
  const title = '只有缓存可以看到的题目';
  const a = example(title), b = example('第二道题');
  const c = { ...a, identity: { title, type: 'single', options: ['A', 'B'] } };
  await Promise.all([edge.append([a]), chrome.append([b])]);
  const read = await edge.read();
  assert.deepEqual(read.rows.map(x => x.title).sort(), [title, b.title].sort());
  assert.ok(read.rows.every(row => !('irrelevant' in row)));
  await chrome.append([{ ...a, mode: 'deep' }, a, c, { ...c, identity: { ...c.identity, options: ['B', 'A'] } }]);
  const fresh = launch(store);
  assert.equal((await fresh.read()).rows.length, 5);
  assert.equal((await edge.read()).rows.length, 5);
  assert.equal(store.size, 1);
  const payload = store.get(fresh.scope).data;
  for (const value of [title, a.answer, 'tk_private-fixture', 'fixture.invalid']) {
    assert.equal(payload.includes(value), false);
    assert.equal(Buffer.from(payload, 'base64url').includes(value), false);
  }
  for (const user of [{ base: 'https://different.invalid' }, { token: 'tk_different' }]) {
    const other = launch(store, user);
    assert.deepEqual((await other.read()).rows, []);
    store.set(other.scope, store.get(fresh.scope));
    assert.equal((await other.read()).ok, false, 'a copied file cannot be opened under a different binding');
    store.delete(other.scope);
  }
});

test('an equivalent service URL uses the same encryption key while a different service path cannot', async () => {
  const files = new Map();
  const ordinary = launch(files);
  await ordinary.append([example('path')]);
  for (const base of ['https://FIXTURE.invalid:443/', 'https://fixture.invalid/api/', 'https://fixture.invalid/adapter-service']) {
    const other = launch(files, { base });
    files.set(other.scope, files.get(ordinary.scope));
    assert.deepEqual((await other.read()).rows.map(x => x.title), ['path']);
  }
  const different = launch(files, {base:'https://fixture.invalid/other'});
  files.set(different.scope, files.get(ordinary.scope));
  assert.equal((await different.read()).ok, false);
});

test('the native cache binds literal loopback to the selected port, scheme and personal token', async () => {
  const files = new Map();
  for (const base of ['http://127.0.0.1', 'http://127.0.0.1:1', 'http://127.0.0.1:8060', 'http://127.0.0.1:65535', 'http://[::1]:8060', 'http://[fd00::1]:8680']) {
    const source = launch(files, { base });
    assert.equal((await source.append([example('loopback')])).ok, true);
    const aliases = [base + '/api', base.toUpperCase() + '/Adapter-Service/'];
    if (!new URL(base).port) aliases.push(base + ':80/');
    for (const equivalent of aliases) {
      const target = launch(files, { base: equivalent });
      files.set(target.scope, files.get(source.scope));
      assert.deepEqual((await target.read()).rows.map(row => row.title), ['loopback']);
    }
    for (const other of [{ base: 'http://127.0.0.1:8061' }, { base: base.replace('http:', 'https:') }, { base, token: 'tk_other' }]) {
      const target = launch(files, other);
      files.set(target.scope, files.get(source.scope));
      assert.equal((await target.read()).ok, false);
    }
  }
});

test('non-literal, ambiguous or untrusted native providers never reach the cache host', async () => {
  const loopback = 'http://127.0.0.1';
  const invalid = [
    'http://remote.invalid', 'http://localhost', 'http://[::2]', 'http://[2001:db8::2]', 'http://[fe80::2%256]', 'http://127.1', 'http://127.0.0.2',
    'http://127.0.0.01', 'http://0177.0.0.1', 'http://0x7f000001', 'http://2130706433', 'http://%31%32%37.0.0.1',
    'http://user:pass@127.0.0.1', 'http://@127.0.0.1', 'http:///127.0.0.1', 'http://127.0.0.1.invalid',
    'https://@fixture.invalid', 'https://fixture.invalid:', 'https://fixture.invalid:0', 'https://fixture.invalid:65536',
    'https://user:pass@fixture.invalid', 'https://fixture.invalid?', 'https://fixture.invalid#',
    ...[':', ':0', ':0080', ':65536', ':8060x', ':+80', ':80:80', ':80@remote.invalid', '/other', '/api/other',
      '/./api', '//api', '/adapter-service/api', '/%61pi', '\\api', '?', '#', '\r\n', ' ', '\0'].map(suffix => loopback + suffix)
  ];
  for (const base of invalid) {
    const profile = launch(new Map(), { base });
    assert.equal((await profile.read()).ok, false, base);
    assert.equal(profile.frames.length, 0, base);
  }
  for (const token of ['', 'sr_script', 'tk_', 'tk_new\nline']) {
    const profile = launch(new Map(), { base: loopback, token });
    assert.equal((await profile.read()).ok, false);
    assert.equal(profile.frames.length, 0);
  }
});

test('clearing invalidates outstanding snapshots without losing later additions, including across worker restarts', async () => {
  const store = new Map(), a = launch(store), b = launch(store);
  await a.append([example('old')]);
  const old = await b.read();
  const cleared = await a.clear();
  assert.ok(cleared.ok && cleared.generation !== old.generation);
  assert.deepEqual((await b.append([example('stale')], old.generation)).rows, []);
  const restarted = launch(store);
  const save = await restarted.append([example('new')], cleared.generation);
  assert.deepEqual(save.rows.map(x => x.title), ['new']);
  await b.clear(old.generation);
  assert.deepEqual((await launch(store).read()).rows.map(x => x.title), ['new']);
  await Promise.all([a.append([example('A')], cleared.generation), b.append([example('B')], cleared.generation)]);
  assert.deepEqual((await a.read()).rows.map(x => x.title).sort(), ['A', 'B', 'new']);
});

test('bounded cache supports large encrypted batches and rejects unrelated pages, malformed rows and arbitrary file choices', async () => {
  const store = new Map(), profile = launch(store);
  for (const source of [{ ...sender, origin: 'https://other.invalid' }, { ...sender, id: 'other' },
    { ...sender, documentLifecycle: 'cached' }]) {
    assert.equal(await profile.send({ op: 'read' }, source), false);
  }
  assert.equal(await profile.send({ op: 'read', path: 'file' }), false);
  assert.equal(await profile.append([{ title: 'empty', answer: '' }]), false);
  assert.equal(await profile.append([{ ...example('a'), identity: { options: false } }]), false);
  assert.equal(profile.frames.length, 0);
  const rows = Array.from({ length: 200 }, (_, i) => example('question-' + i, '文'.repeat(512)));
  await profile.append(rows);
  assert.ok(profile.frames[0].length > 65536);
  await profile.append([example('latest')]);
  const data = await launch(store).read();
  assert.equal(data.rows.length, 200);
  assert.equal(data.rows[0].title, 'latest');
  assert.equal(data.rows.at(-1).title, 'question-1');
  const many = await profile.append(rows.map(row => ({ ...row, answer: '字'.repeat(5000) })));
  assert.ok(many.rows.length > 0 && many.rows.length < 200);
});

test('disabled or memory-only sessions never touch the persistent cache, and an invalidation retires a late reply', async () => {
  const store = new Map();
  for (const opts of [{ memory: true }, { disabled: true }]) {
    const profile = launch(store, opts);
    assert.equal((await profile.read()).ok, false);
    assert.equal((await profile.append([example('local')])).ok, false);
    assert.equal(profile.frames.length, 0);
  }
  const p = launch(store);
  await p.append([example('not exposed')]);
  const pending = p.read();
  await new Promise(resolve => setImmediate(resolve));
  p.reset();
  assert.deepEqual(await pending, { ok: false });
  p.runtime.sendNativeMessage = (_host, _packet, respond) => respond({ allowed: true });
  assert.deepEqual(await p.read(), { ok: false });
});
