// 141 §4.2 / §6.3：`DEVICE_ID_CONFLICT` 冲突后重新生成并**只重试一次**。
//
// 重试上限是这条链路上最危险的参数：
//   - 重试 0 次：一次镜像复制就让后到的那份永久不可用（要用户手动清 storage）
//   - 重试 N 次：每次冲突都换一个新 device_id，服务端逐个登记
//     ⇒ **该账号的设备槽位被一个个耗尽**，而用户看到的是「设备数量已达上限」
//
// 所以这里既断言「会重试」（否则功能没生效），也断言「只重试一次」
// （否则第二次冲突会被吞掉、或陷入换 ID 循环）。
import test from 'node:test';
import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { registerAgreement } from '../src/extension-agreement-worker.js';
import { register } from 'node:module';

register('./scripts/ci/ts-source-hooks.mjs', new URL('../', import.meta.url));

const { request } = await import('../src/core/utils/request.js');
const { DEVICE_ID_HEADER, DEVICE_INSTANCE_HEADER, DEVICE_ID_CONFLICT_CODE, regenerateDeviceId } =
  await import('../src/runtime/device-identity.js');

const ADAPTER_URL = 'https://conflict.adapter.test/api/search';
const AUTH = { Authorization: 'Bearer tk-conflict-test' };

async function withFetch(handler, body) {
  const original = globalThis.fetch;
  globalThis.fetch = handler;
  try {
    return await body();
  } finally {
    globalThis.fetch = original;
  }
}

/** 造一个 409 + DEVICE_ID_CONFLICT 响应。 */
function conflictResponse() {
  return Response.json(
    { code: DEVICE_ID_CONFLICT_CODE, message: '设备标识冲突' },
    { status: 409 }
  );
}

test('★ 409 冲突 → 换 device_id 后重试一次并成功', async () => {
  const calls = [];
  await withFetch(async (url, init) => {
    calls.push({ url, init });
    if (calls.length === 1) return conflictResponse();
    return Response.json({ answer: { answerText: 'A' } });
  }, async () => {
    const result = await request(ADAPTER_URL, { headers: AUTH, timeoutMs: 5000 });
    assert.deepEqual(result, { answer: { answerText: 'A' } });
  });

  assert.equal(calls.length, 2, '冲突后必须重试恰好一次');
  const firstId = calls[0].init.headers[DEVICE_ID_HEADER];
  const secondId = calls[1].init.headers[DEVICE_ID_HEADER];
  assert.notEqual(secondId, firstId, '重试必须带**新的** device_id，否则再撞同一个冲突');
  assert.equal(calls[1].init.headers[DEVICE_INSTANCE_HEADER], calls[0].init.headers[DEVICE_INSTANCE_HEADER],
    'instance 表示「这次运行」，换 device_id 不该动它');
});

test('★★ 第二次仍 409 → 只重试一次，然后把错误抛出来（不吞、不循环）', async () => {
  const calls = [];
  await withFetch(async (url, init) => {
    calls.push({ url, init });
    return conflictResponse();
  }, async () => {
    await assert.rejects(
      request(ADAPTER_URL, { headers: AUTH, timeoutMs: 5000 }),
      (error) => {
        // 第二次冲突按普通错误抛出，不能返回「成功」也不能返回 undefined。
        assert.ok(error, '必须抛错');
        assert.equal(error.status, 409, '应保留 409 状态码');
        return true;
      }
    );
  });

  assert.equal(calls.length, 2, `必须恰好 2 次请求（初次 + 一次重试），实际 ${calls.length} 次 —— 多一次就会耗尽设备槽位`);
  assert.notEqual(
    calls[1].init.headers[DEVICE_ID_HEADER],
    calls[0].init.headers[DEVICE_ID_HEADER],
    '重试必须换 ID'
  );
});

test('★ 409 但错误码不是 DEVICE_ID_CONFLICT → 不换 ID、不重试', async () => {
  const calls = [];
  await withFetch(async (url, init) => {
    calls.push({ url, init });
    return Response.json({ code: 'SOME_OTHER_CONFLICT', message: '同一题目正在被处理' }, { status: 409 });
  }, async () => {
    await assert.rejects(request(ADAPTER_URL, { headers: AUTH, timeoutMs: 5000 }));
  });

  assert.equal(calls.length, 1, '非设备冲突的 409 不该触发换 ID 重试');
});

test('★ 200 响应体里带 DEVICE_ID_CONFLICT → 不触发换 ID（只认 409）', async () => {
  const calls = [];
  await withFetch(async (url, init) => {
    calls.push({ url, init });
    return Response.json({ code: DEVICE_ID_CONFLICT_CODE, answer: { answerText: 'A' } });
  }, async () => {
    const result = await request(ADAPTER_URL, { headers: AUTH, timeoutMs: 5000 });
    assert.deepEqual(result, { code: DEVICE_ID_CONFLICT_CODE, answer: { answerText: 'A' } });
  });

  assert.equal(calls.length, 1, '200 不是冲突响应，不该重试');
});

test('冲突重试对 POST 也生效（业务上不会重放的请求也必须换一次 ID）', async () => {
  const calls = [];
  await withFetch(async (url, init) => {
    calls.push({ url, init });
    if (calls.length === 1) return conflictResponse();
    return Response.json({ answer: { answerText: 'A' } });
  }, async () => {
    await request(ADAPTER_URL, { method: 'post', headers: AUTH, data: { q: 'x' }, timeoutMs: 5000 });
  });

  assert.equal(calls.length, 2, 'POST 的 maxAttempts 恒为 1，但设备冲突重试必须独立于它');
  assert.notEqual(calls[1].init.headers[DEVICE_ID_HEADER], calls[0].init.headers[DEVICE_ID_HEADER]);
  // body 必须原样重发（这是同一次业务操作，只是身份换了）。
  assert.equal(calls[1].init.body, calls[0].init.body);
});

test('a confirmed 409 permits just one recovery replay even if it ends in a transport failure', async () => {
  const calls = [];
  await withFetch(async (url, init) => {
    calls.push({ url, init });
    if (calls.length === 1) return conflictResponse();
    if (calls.length === 2) throw new TypeError('Failed to fetch');
    return Response.json({ answer: { answerText: 'A' } });
  }, async () => {
    await assert.rejects(request(ADAPTER_URL, {
      headers: AUTH,
      retry: { maxAttempts: 3, delayMs: 0 },
      timeoutMs: 5000
    }), /Failed to fetch/);
  });
  assert.equal(calls.length, 2, 'the remaining transport budget cannot send a third request after conflict recovery');
});

test('regenerateDeviceId 的落点一致：冲突后用过的 ID 不会在后续请求里复活', async () => {
  const ids = [];
  await withFetch(async (url, init) => {
    ids.push(init.headers[DEVICE_ID_HEADER]);
    if (ids.length === 1) return conflictResponse();
    if (ids.length === 2) return conflictResponse();
    return Response.json({ answer: { answerText: 'A' } });
  }, async () => {
    await assert.rejects(request(ADAPTER_URL, { headers: AUTH, timeoutMs: 5000 }));
  });

  // 初次 + 一次重试 = 2 个不同 ID；第三次请求不存在（不循环）。
  assert.equal(ids.length, 2, '只应有 2 次请求');
  assert.notEqual(ids[0], ids[1]);
  assert.equal(new Set(ids).size, 2, '两次请求必须用两个不同的 ID');
});

test('直接调 regenerateDeviceId 是幂等可用：连续调用得到不同 ID', () => {
  const a = regenerateDeviceId();
  const b = regenerateDeviceId();
  assert.match(a, /^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/u);
  assert.match(b, /^[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$/u);
  assert.notEqual(a, b);
});

test('host-owned browser retains the injected device and session after a conflict instead of rewriting either', async () => {
  const device = 'fixture-native-host';
  const instance = 'ac67a37a-668f-4918-bb9e-bd219ab2b107';
  const key = 'common.settings.device-id', instanceKey = 'common.settings.device-instance';
  const values = new Map([[key, JSON.stringify(device)], [instanceKey, JSON.stringify(instance)]]);
  const before = globalThis.localStorage;
  globalThis.localStorage = { getItem: k => values.get(k) ?? null, setItem: (k,v) => values.set(k,v) };
  const { __resetDeviceIdentityCacheForTests: reset } = await import('../src/runtime/device-identity.js');
  reset();
  const ids = [];
  try {
    await withFetch(async (_url, init) => {
      ids.push([init.headers[DEVICE_ID_HEADER], init.headers[DEVICE_INSTANCE_HEADER]]);
      return conflictResponse();
    }, async () => {
      await assert.rejects(request(ADAPTER_URL, { headers: AUTH }), error => error.status === 409);
    });
    assert.deepEqual(ids, [[device, instance]]);
    assert.equal(JSON.parse(values.get(key)), device);
    assert.equal(JSON.parse(values.get(instanceKey)), instance);
  } finally { globalThis.localStorage = before; reset(); }
});

test('script-authenticated conflict surfaces without changing the ordinary device ID or replaying the request', async () => {
  const calls = [];
  await withFetch(async (_url, init) => { calls.push(init); return conflictResponse(); }, async () => {
    await assert.rejects(request(ADAPTER_URL, {
      headers: { ...AUTH, 'x-script-identity': 'owned-fixture' }
    }), error => error.status === 409);
  });
  assert.equal(calls.length, 1);
});

test('parallel responses for the same retired device reuse a single replacement and follow the persisted profile value', async () => {
  const device = 'fixture-profile-before';
  const key = 'common.settings.device-id';
  const values = new Map([[key, JSON.stringify(device)]]);
  const writes = [], extensionWrites = [];
  const before = globalThis.localStorage, previousChrome = globalThis.chrome;
  globalThis.localStorage = { getItem: k => values.get(k) ?? null,
    setItem: (k, v) => { values.set(k,v); writes.push(JSON.parse(v)); } };
  globalThis.chrome = { storage: { local: { set: (items, cb) => { extensionWrites.push(items); cb(); } } } };
  const { getDeviceIdentity, __resetDeviceIdentityCacheForTests: reset } = await import('../src/runtime/device-identity.js');
  reset();
  const ids = [];
  try {
    await withFetch(async (_url, init) => {
      const id = init.headers[DEVICE_ID_HEADER]; ids.push(id);
      // Yield so both first requests used the same original ID; no network access.
      return id === device ? conflictResponse() : Response.json({ ok:true });
    }, () => Promise.all([request(ADAPTER_URL, { headers: AUTH }), request(ADAPTER_URL, { headers: AUTH })]));
    assert.equal(ids.length, 4);
    assert.deepEqual(ids.slice(0,2), [device,device]);
    assert.notEqual(ids[2],device);
    assert.deepEqual(ids.slice(2), [ids[2],ids[2]]);
    assert.equal(JSON.parse(values.get(key)), ids[2]);
    assert.deepEqual(writes, [ids[2]]);
    assert.deepEqual(extensionWrites, [{ [key]: ids[2] }]);
    // Simulate hydration from another extension tab; the old in-memory ID must not win.
    values.set(key, JSON.stringify('fixture-profile-synchronized'));
    assert.equal(getDeviceIdentity().deviceId, 'fixture-profile-synchronized');
  } finally { globalThis.localStorage = before; globalThis.chrome = previousChrome; reset(); }
});

test('when the shared device write does not take effect, a conflict surfaces without replaying the old ID', async () => {
  const key = 'common.settings.device-id', device = 'fixture-read-only-profile';
  const before = globalThis.localStorage;
  globalThis.localStorage = { getItem: k => k === key ? JSON.stringify(device) : null,
    setItem() { throw new Error('fixture storage is read only'); } };
  const { getDeviceIdentity, __resetDeviceIdentityCacheForTests: reset } = await import('../src/runtime/device-identity.js');
  reset();
  const ids = [];
  try {
    await withFetch(async (_url, init) => { ids.push(init.headers[DEVICE_ID_HEADER]); return conflictResponse(); }, async () => {
      await assert.rejects(request(ADAPTER_URL, { headers: AUTH }), error => error.status === 409);
    });
    assert.deepEqual(ids, [device]);
    assert.equal(getDeviceIdentity().deviceId, device);
  } finally { globalThis.localStorage = before; reset(); }
});

test('a caller-owned explicit device header is not replayed or reidentified by the ordinary profile', async () => {
  const calls = [];
  await withFetch(async (_url, init) => { calls.push(init); return conflictResponse(); }, async () => {
    await assert.rejects(request(ADAPTER_URL, {
      headers: { ...AUTH, [DEVICE_ID_HEADER]: 'fixture-external-owner-device' }
    }), error => error.status === 409);
  });
  assert.equal(calls.length, 1);
  assert.equal(calls[0].headers[DEVICE_ID_HEADER], 'fixture-external-owner-device');
});

const provider = new URL(ADAPTER_URL).origin;
const accessKey = 'tk-conflict-test';
const hash = value => createHash('sha256').update(value).digest('hex');
const keyHash = hash(accessKey);
const deviceKey = 'common.settings.device-id';
const sourceKey = 'common.settings.tiku-adapter.baseurl';
const replacementKey = 'agreement.last-device-replacement.v1';
const pendingKey = 'agreement.pending-device-admission.v1';
const receiptKey = 'agreement.device-admission.v1';
const original = 'fixture-old-isolated-device';
const replacement = '4dff6f99-ce5c-4f45-82b3-d39d14eaf342';
const newer = 'fixture-newer-cross-tab-id';
const conflict = { status: 409 };
const flush = () => new Promise(resolve => setImmediate(resolve));

function deferred() {
  let resolve;
  const promise = new Promise(settle => { resolve = settle; });
  return { promise, resolve };
}

async function isolatedProfile(dispatch, testBody) {
  const names = ['window', 'navigator', 'localStorage', 'chrome', '__CXPLUS_BROWSER_AGREEMENT_GATE__', '__CXPLUS_PRIVATE_SETTINGS__'];
  const descriptors = names.map(k => [k, Object.getOwnPropertyDescriptor(globalThis, k)]);
  let mirror = original;
  const messages = [], contentWrites = [], eventTarget = new EventTarget();
  for (const [name, value] of Object.entries({
    window: eventTarget, navigator: { onLine: true }, localStorage: { getItem: () => null },
    chrome: { runtime: { id: 'owned-fixture', sendMessage(message) {
      messages.push(message);
      return dispatch(message);
    } }, storage: { local: { set: values => { contentWrites.push(values); } } } },
    __CXPLUS_BROWSER_AGREEMENT_GATE__: true,
    __CXPLUS_PRIVATE_SETTINGS__: {
      has: k => k === deviceKey || k === sourceKey, get: k => k === sourceKey ? provider : mirror, revision: () => 1,
      set: (k, value) => { contentWrites.push({ [k]: value }); }
    }
  })) Object.defineProperty(globalThis, name, { configurable: true, writable: true, value });
  const { getDeviceIdentity, __resetDeviceIdentityCacheForTests: reset } = await import('../src/runtime/device-identity.js');
  reset();
  try {
    await testBody({
      messages, passiveId: () => getDeviceIdentity().deviceId,
      publish: id => { mirror = id; }
    });
  } finally {
    eventTarget.dispatchEvent(new Event('pagehide'));
    for (const [name, descriptor] of descriptors) {
      if (descriptor) Object.defineProperty(globalThis, name, descriptor);
      else delete globalThis[name];
    }
    reset();
  }
  assert.deepEqual(contentWrites, [], 'the content script must never persist or rotate the device');
  for (const message of messages) {
    assert.deepEqual(message, { kind: 'chaoxing-plus:agreement', operation: message.operation, base: provider, keyHash,
      ...(Object.hasOwn(message, 'rejectedId') ? { rejectedId: original } : {}) });
    assert.ok(['admit-device', 'authorize'].includes(message.operation));
  }
}

const receipt = deviceId => ({ base: provider, keyHash, deviceId });
const operations = f => f.messages.map(m => m.rejectedId ? 'recover' : m.operation);
const authorizeOps = f => f.messages.filter(m => m.operation === 'authorize');
const grant = { version: 'v1', body: 'Owned conflict fixture agreement.', summary: 'Owned conflict fixture',
  publishedAt: '2026-01-01T00:00:00Z' };

async function workerProfile(testBody) {
  const memory = {
    [sourceKey]: provider, 'common.settings.tiku-adapter.key': accessKey,
    'agreement.approved-provider.v1': { base: provider, rawBase: provider, key: accessKey },
    [deviceKey]: original, [receiptKey]: receipt(original)
  };
  // The server has a signed decision for each fixture subject. Stage is seeded
  // only after the initial business dispatch, simulating a concurrent tab
  // already having consumed its admission conflict and accepted the new subject.
  const credentials = new Map([original, replacement, newer].map((id, i) => {
    const deviceId = '00000000-0000-4000-8000-00000000000' + (i + 1);
    const deviceCredential = 'agd_' + String(i + 1).repeat(43);
    const scope = hash(JSON.stringify([provider, id]));
    memory['agreement.device.' + scope] = { deviceId, deviceCredential };
    memory['agreement.cache.' + scope] = { deviceId, acceptedVersion: grant.version,
      document: { ...grant, hash: hash(grant.body) } };
    return [deviceCredential, deviceId];
  }));
  const writing = deferred(), write = deferred(), checking = deferred(), decision = deferred();
  const replayChecking = deferred(), replayReply = deferred();
  const writes = [], admissions = [], workerReplies = new Set(), workerFailures = [];
  let listener, holdDecision = false, holdReplay = false, allow = true;
  const noListener = { addListener() {} };
  const workerChrome = {
    runtime: { id: 'owned-fixture', getURL: name => 'chrome-extension://owned-fixture/' + name,
      onMessage: { addListener: fn => { listener = fn; } }, onInstalled: noListener },
    storage: { local: {
      get: async keys => Object.fromEntries(keys.map(k => [k, structuredClone(memory[k])])),
      async set(values) {
        if (Object.hasOwn(values, deviceKey)) {
          writes.push(structuredClone(values));
          writing.resolve();
          if (!(await write.promise)) throw new Error('fixture storage rejected the write');
        }
        Object.assign(memory, structuredClone(values));
      },
      async remove(keys) { for (const k of keys) delete memory[k]; }
    }, onChanged: noListener },
    tabs: { onRemoved: noListener }
  };
  await withFetch(async (url, init) => {
    try {
      assert.equal(init.headers.Authorization, AUTH.Authorization);
      if (url === provider + '/api/user/device-admission') {
        assert.equal(init.method, 'POST');
        const packet = JSON.parse(init.body);
        admissions.push(packet);
        if (packet.deviceId !== replacement) return Response.json({ code: 'UNAVAILABLE' }, { status: 503 });
        return Response.json({ admitted: true, deviceId: replacement });
      }
      assert.equal(url, provider + '/api/agreements/status');
      const deviceId = credentials.get(init.headers['X-Agreement-Device']);
      assert.ok(deviceId, 'status must use a signed fixture subject');
      if (holdDecision) {
        checking.resolve();
        await decision.promise;
      }
      return Response.json({ deviceId, version: grant.version, content_hash: hash(grant.body), needsAcceptance: !allow });
    } catch (error) {
      workerFailures.push(error); // Worker operations fail closed; surface unexpected fixture traffic in the test.
      throw error;
    }
  }, () => registerAgreement(workerChrome, provider));

  const sender = { id: workerChrome.runtime.id, tab: { id: 1 }, frameId: 0, documentId: 'fixture',
    documentLifecycle: 'active', origin: 'https://fixture.chaoxing.com', url: 'https://fixture.chaoxing.com/class' };
  const dispatch = message => {
    const task = new Promise(resolve => {
      if (!listener(message, sender, resolve)) {
        workerFailures.push(new Error('Worker rejected fixture message: ' + JSON.stringify(message)));
        resolve(null);
      }
    }).then(async reply => {
      if (holdReplay && message.operation === 'admit-device' && !message.rejectedId) {
        replayChecking.resolve();
        await replayReply.promise;
      }
      return reply;
    });
    workerReplies.add(task);
    void task.finally(() => workerReplies.delete(task));
    return task;
  };
  await isolatedProfile(dispatch, async f => {
    try {
      await testBody({ ...f, writes, admissions, writing: writing.promise, checking: checking.promise,
        workerIdle: () => Promise.all([...workerReplies]),
        stage() { memory[pendingKey] = { base: provider, keyHash, previous: original,
          device: replacement, rotated: true, stopped: false }; },
        commit: () => write.resolve(true),
        fail: () => write.resolve(false),
        holdDecision() { holdDecision = true; },
        holdReplayAdmission() { holdReplay = true; },
        replayChecking: replayChecking.promise,
        releaseReplayAdmission: replayReply.resolve,
        releaseDecision(allowed) { allow = allowed; decision.resolve(); },
        stored: () => memory[deviceKey],
        crossTab({ id, confirmedId, marker }) {
          memory[deviceKey] = id;
          memory[receiptKey] = confirmedId ? receipt(confirmedId) : undefined;
          memory[replacementKey] = marker;
        }
      });
    } finally {
      write.resolve(false);
      decision.resolve();
      replayReply.resolve();
      await Promise.all([...workerReplies]);
    }
  });
  assert.deepEqual(workerFailures, []);
}

function conflictThenAnswer(f, calls, action = () => f.stage(), signals = []) {
  return async (_url, init) => {
    const id = init.headers[DEVICE_ID_HEADER];
    calls.push(id);
    signals.push(init.signal);
    if (id !== original) return Response.json({ accepted: true });
    await action();
    return conflictResponse();
  };
}

test('parallel recoveries wait for the Worker write and replay one confirmed pair without relying on mirror hydration', async () => {
  await workerProfile(async f => {
    const calls = [], firstPair = deferred(), instances = [];
    await withFetch(async (url, init) => {
      instances.push(init.headers[DEVICE_INSTANCE_HEADER]);
      return conflictThenAnswer(f, calls, async () => {
        if (calls.length === 2) { f.stage(); firstPair.resolve(); }
        await firstPair.promise;
      })(url, init);
    }, async () => {
      const inFlight = Promise.all([
        request(ADAPTER_URL, { headers: AUTH, timeoutMs: 3000 }),
        request(ADAPTER_URL, { headers: AUTH, timeoutMs: 3000 })
      ]);
      await f.writing;
      assert.deepEqual(calls, [original, original]);
      assert.equal(f.stored(), original, 'an in-flight write or HTTP admission receipt is not durable confirmation');
      assert.equal(f.passiveId(), original);
      f.commit();
      assert.deepEqual(await inFlight, [{ accepted: true }, { accepted: true }]);
      assert.deepEqual(calls, [original, original, replacement, replacement]);
      assert.equal(f.messages.filter(m => m.rejectedId === original).length, 2);
      assert.deepEqual(f.admissions, [{ deviceId: replacement, clientInstance: instances[0] }]);
      assert.match(instances[0], /^[a-f0-9-]{36}$/);
      assert.deepEqual(instances, Array(4).fill(instances[0]));
      assert.deepEqual(f.writes, [{ [deviceKey]: replacement, [receiptKey]: receipt(replacement),
        [pendingKey]: null, [replacementKey]: replacement }]);
      assert.equal(f.stored(), replacement);
      assert.equal(f.passiveId(), '', 'the stale content mirror must not advertise the admitted device');
      f.publish(replacement);
      assert.equal(f.passiveId(), replacement, 'passive identity is available only after the mirror catches up');
    });
  });
});

test('a rejected Worker storage write retains the previous device and surfaces the original 409', async () => {
  await workerProfile(async f => {
    const calls = [];
    await withFetch(conflictThenAnswer(f, calls), async () => {
      const rejected = assert.rejects(request(ADAPTER_URL, { headers: AUTH }), conflict);
      await f.writing;
      f.fail();
      await rejected;
    });
    assert.deepEqual(calls, [original]);
    assert.equal(f.stored(), original);
    assert.equal(authorizeOps(f).length, 1, 'only the initial request can check consent');
  });
});

test('recovery does not resend when the Worker no longer sees agreement consent after committing the replacement', async () => {
  await workerProfile(async f => {
    const calls = [];
    await withFetch(conflictThenAnswer(f, calls), async () => {
      const rejected = assert.rejects(request(ADAPTER_URL, { headers: AUTH }), conflict);
      await f.writing;
      f.holdDecision();
      f.releaseDecision(false);
      f.commit();
      await rejected;
      assert.equal(f.stored(), replacement);
      assert.deepEqual(operations(f), ['admit-device', 'authorize', 'recover', 'admit-device', 'authorize']);
    });
    assert.deepEqual(calls, [original]);
  });
});

test('an observed cross-tab device is reusable only with a matching durable Worker admission', async () => {
  for (const [scenario, state, replay] of [
    ['mirror-only', { id: original, confirmedId: original }, false],
    ['missing-receipt', { id: replacement, marker: replacement }, false],
    ['wrong-receipt', { id: replacement, confirmedId: original, marker: replacement }, false],
    ['confirmed', { id: replacement, confirmedId: replacement, marker: replacement }, true]
  ]) {
    await workerProfile(async f => {
      const calls = [];
      await withFetch(conflictThenAnswer(f, calls, () => {
        f.crossTab(state);
        f.publish(replacement);
      }), async () => {
        const result = request(ADAPTER_URL, { headers: AUTH });
        if (replay) assert.deepEqual(await result, { accepted: true });
        else await assert.rejects(result, conflict);
      });
      assert.deepEqual(calls, replay ? [original, replacement] : [original], scenario);
      assert.deepEqual(f.writes, [], 'the Worker must not overwrite a shared ID to adopt a mirror');
      if (scenario !== 'mirror-only') assert.deepEqual(f.admissions, []);
    });
  }
});

const timedRecovery = { headers: AUTH, timeoutMs: 4500, retry: { maxAttempts: 3, delayMs: 0 } };

function recoveryClock(t) {
  t.mock.timers.enable({ apis: ['Date', 'setTimeout'], now: 1000 });
  return t.mock.timers;
}

function observeRequest(opts = timedRecovery) {
  const observed = {};
  observed.finished = request(ADAPTER_URL, opts).then(
    result => { observed.result = result; },
    error => { observed.error = error; }
  );
  return observed;
}

test('slow Worker storage failure preserves the confirmed 409 despite available transport attempts', async t => {
  const clock = recoveryClock(t);
  await workerProfile(async f => {
    const calls = [];
    await withFetch(conflictThenAnswer(f, calls), async () => {
      const observed = observeRequest();
      await f.writing;
      clock.tick(1600); // Past the 1500 ms transport slice, still within the 4500 ms overall budget.
      f.fail();
      await observed.finished;
      assert.equal(observed.error?.status, 409);
      assert.deepEqual(calls, [original]);
      assert.equal(f.stored(), original);
    });
  });
});

test('slow Worker confirmation can replay once past the transport slice but within the overall deadline', async t => {
  const clock = recoveryClock(t);
  await workerProfile(async f => {
    const calls = [], signals = [];
    await withFetch(conflictThenAnswer(f, calls, undefined, signals), async () => {
      const observed = observeRequest();
      await f.writing;
      clock.tick(1600);
      f.commit();
      await observed.finished;
      assert.equal(signals[0].aborted, false, 'the completed fetch body has no remaining transport timer');
      assert.deepEqual(observed.result, { accepted: true });
      assert.deepEqual(calls, [original, replacement]);
      assert.deepEqual(operations(f), ['admit-device', 'authorize', 'recover', 'admit-device', 'authorize']);
    });
  });
});

test('slow trusted refusal after a confirmed conflict preserves 409 without a replay', async t => {
  const clock = recoveryClock(t);
  await workerProfile(async f => {
    const calls = [];
    await withFetch(conflictThenAnswer(f, calls), async () => {
      const observed = observeRequest();
      await f.writing;
      f.holdDecision();
      f.commit();
      await f.checking;
      clock.tick(1600);
      f.releaseDecision(false);
      await observed.finished;
      assert.equal(observed.error?.status, 409);
      assert.deepEqual(calls, [original]);
    });
  });
});

for (const stage of ['admission', 'consent']) {
  test(`overall deadline stops waiting for replay ${stage} without losing the confirmed 409`, async t => {
    const clock = recoveryClock(t);
    await workerProfile(async f => {
      const calls = [];
      await withFetch(conflictThenAnswer(f, calls), async () => {
        const observed = observeRequest({ ...timedRecovery, timeoutMs: 1200 });
        await f.writing;
        if (stage === 'admission') f.holdReplayAdmission();
        else f.holdDecision();
        f.commit();
        await (stage === 'admission' ? f.replayChecking : f.checking);
        clock.tick(1200);
        await flush();
        const settledAtDeadline = observed.error;
        if (stage === 'admission') f.releaseReplayAdmission();
        else f.releaseDecision(true);
        await f.workerIdle();
        await observed.finished;
        await flush();
        assert.equal(settledAtDeadline?.status, 409);
        assert.equal(settledAtDeadline, observed.error);
        assert.deepEqual(calls, [original]);
        assert.deepEqual(operations(f), ['admit-device', 'authorize', 'recover', 'admit-device',
          ...(stage === 'consent' ? ['authorize'] : [])]);
      });
    });
  });
}

test('external cancellation interrupts the pending Worker receipt without authorizing or replaying', async t => {
  recoveryClock(t);
  await workerProfile(async f => {
    const calls = [], caller = new AbortController(), reason = new DOMException('fixture canceled', 'AbortError');
    await withFetch(conflictThenAnswer(f, calls), async () => {
      const observed = observeRequest({ ...timedRecovery, signal: caller.signal });
      await f.writing;
      caller.abort(reason);
      await observed.finished;
      assert.equal(observed.error, reason);
      f.commit();
      await f.workerIdle();
      await flush();
      assert.equal(f.stored(), replacement, 'a dispatched Worker write can independently complete');
      assert.deepEqual(calls, [original]);
      assert.deepEqual(operations(f), ['admit-device', 'authorize', 'recover']);
    });
  });
});

test('late Worker persistence after the overall deadline cannot start consent or replay', async t => {
  const clock = recoveryClock(t);
  await workerProfile(async f => {
    const calls = [];
    await withFetch(conflictThenAnswer(f, calls), async () => {
      const observed = observeRequest({ ...timedRecovery, timeoutMs: 1200 });
      await f.writing;
      clock.tick(1200);
      await observed.finished;
      assert.equal(observed.error?.status, 409);
      f.commit();
      await f.workerIdle();
      await flush();
      assert.equal(f.stored(), replacement);
      assert.deepEqual(calls, [original]);
      assert.deepEqual(operations(f), ['admit-device', 'authorize', 'recover']);
    });
  });
});

test('a device changed again during the live consent check cannot authorize the only replay', async () => {
  await workerProfile(async f => {
    const calls = [];
    await withFetch(conflictThenAnswer(f, calls), async () => {
      const observed = observeRequest();
      await f.writing;
      f.holdDecision();
      f.commit();
      await f.checking;
      f.crossTab({ id: newer, confirmedId: newer, marker: newer });
      f.publish(newer);
      f.releaseDecision(true);
      await observed.finished;
      assert.equal(observed.error?.status, 409);
      assert.deepEqual(calls, [original]);
    });
  });
});

for (const end of ['caller abort', 'overall deadline']) {
  test(`the content digest completing after ${end} cannot dispatch conflict recovery or replay consent`, async t => {
    const clock = recoveryClock(t);
    const reason = new DOMException('fixture canceled during digest', 'AbortError');
    const originalCrypto = Object.getOwnPropertyDescriptor(globalThis, 'crypto'), real = globalThis.crypto;
    for (const stage of ['recover', 'admit-device', 'authorize']) {
      let number = 0;
      const started = deferred(), digest = deferred();
      const validDigest = Buffer.from(keyHash, 'hex');
      const stopAt = { recover: 3, 'admit-device': 4, authorize: 5 }[stage];
      const controller = new AbortController();
      try {
        Object.defineProperty(globalThis, 'crypto', { configurable: true, value: { subtle: {
          digest(algorithm, input) {
            assert.equal(algorithm, 'SHA-256');
            assert.equal(new TextDecoder().decode(input), accessKey);
            number++;
            if (number === stopAt) { started.resolve(); return digest.promise; }
            return real.subtle.digest(algorithm, input);
          }
        } } });
        let id = original;
        await isolatedProfile(async msg => {
          if (msg.operation === 'authorize') return { allowed: true };
          if (msg.rejectedId) id = replacement;
          return { deviceId: id, clientInstance: 'f7752f77-d8d3-4484-9865-50169c46b8b7' };
        }, async f => {
          const calls = [];
          await withFetch(conflictThenAnswer(f, calls, () => {}), async () => {
            const observed = observeRequest({ ...timedRecovery, timeoutMs: 1200, signal: controller.signal });
            await started.promise;
            const expected = ['admit-device', 'authorize', 'recover', 'admit-device'].slice(0, stopAt - 1);
            assert.deepEqual(operations(f), expected);
            if (end === 'caller abort') controller.abort(reason);
            else clock.tick(1200);
            await flush();
            const settled = observed.error;
            digest.resolve(validDigest);
            await observed.finished;
            await flush();
            // The completed 409 is surfaced after a deadline; a caller abort always wins.
            if (end === 'caller abort') assert.equal(observed.error, reason);
            else assert.equal(observed.error?.status, 409);
            assert.equal(settled, observed.error, stage + ' must stop waiting immediately');
            assert.deepEqual(operations(f), expected, 'a late digest must not send a new privileged Worker operation');
            assert.deepEqual(calls, [original]);
          });
        });
      } finally {
        digest.resolve(validDigest);
        if (originalCrypto) Object.defineProperty(globalThis, 'crypto', originalCrypto);
        else delete globalThis.crypto;
      }
    }
  });
}
