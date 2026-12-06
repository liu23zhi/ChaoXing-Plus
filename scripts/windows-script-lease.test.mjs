import test from 'node:test';
import assert from 'node:assert/strict';
import * as lease from '../windows/node-source/script-lease.mjs';
const start = Date.UTC(2026, 10, 21, 0, 0, 0);
const activationUrl = 'https://adapter.example/api/script-command/a/activate';
const heartbeatUrl = 'https://adapter.example/api/script-command/a/heartbeat';
const deadline = start + 130000;
const token = 'sr_fixture-private-token';
const identity = 'ab'.repeat(32);

function clock() {
  let now = start;
  let next = 0;
  const timers = new Map();
  return {
    now: () => now,
    setTimeoutImpl(callback, delay) {
      const id = ++next;
      timers.set(id, { callback, at: now + delay });
      return id;
    },
    clearTimeoutImpl(id) { timers.delete(id); },
    async advance(to) {
      while (true) {
        const due = [...timers].filter(([, value]) => value.at <= to).sort((a, b) => a[1].at - b[1].at)[0];
        if (!due) break;
        now = due[1].at;
        timers.delete(due[0]);
        due[1].callback();
        for (let i = 0; i < 12; i += 1) await Promise.resolve();
      }
      now = to;
      for (let i = 0; i < 12; i += 1) await Promise.resolve();
    },
    get pending() { return timers.size; }
  };
}

function settings() {
  return {
    'common.settings.tiku-adapter.baseurl': 'https://adapter.example',
    'common.settings.tiku-adapter.script-activation-token': 'activation-fixture',
    'common.settings.tiku-adapter.script-session-url': activationUrl
  };
}

function grant(extra = {}) {
  return { token, identity, heartbeatUrl, expiresAt: new Date(deadline).toISOString(), ...extra };
}

test('activation uses a fresh 32-byte identity and consumes only the one-time settings', async () => {
  assert.equal(typeof lease.activateScriptSessionFromSettings, 'function', 'the lease activation boundary is missing');
  const seen = [];
  const fetchImpl = async (url, init) => {
    seen.push({ url, init });
    return Response.json({ token, heartbeatUrl: '/api/script-command/a/heartbeat', expiresAt: new Date(deadline).toISOString() });
  };
  const firstSettings = settings();
  const first = await lease.activateScriptSessionFromSettings(firstSettings, { fetchImpl, now: () => start });
  const second = await lease.activateScriptSessionFromSettings(settings(), { fetchImpl, now: () => start });
  assert.match(first.identity, /^[a-f0-9]{64}$/u);
  assert.notEqual(first.identity, second.identity);
  assert.equal(first.heartbeatUrl, heartbeatUrl);
  assert.equal(first.token, token);
  assert.deepEqual(JSON.parse(seen[0].init.body), { activationToken: 'activation-fixture', identity: first.identity });
  assert.equal(seen[0].url, activationUrl);
  assert.equal(seen[0].init.redirect, 'error');
  assert.equal(seen[0].init.headers['Content-Type'], 'application/json');
  assert.equal(seen[0].init.headers['Cache-Control'], 'no-store');
  assert.equal(firstSettings['common.settings.tiku-adapter.key'], token);
  assert.equal(firstSettings['common.settings.tiku-adapter.script-identity'], first.identity);
  assert.equal(Object.hasOwn(firstSettings, 'common.settings.tiku-adapter.script-activation-token'), false);
  assert.equal(Object.hasOwn(firstSettings, 'common.settings.tiku-adapter.script-session-url'), false);
});

test('activation rejects an incomplete bootstrap and unsafe lease responses before installing credentials', async () => {
  assert.equal(typeof lease.activateScriptSessionFromSettings, 'function');
  assert.equal(await lease.activateScriptSessionFromSettings({}), null);
  await assert.rejects(lease.activateScriptSessionFromSettings({
    'common.settings.tiku-adapter.script-activation-token': 'activation-fixture'
  }), /激活/u);
  for (const response of [
    { heartbeatUrl: 'https://other.example/api/script-command/a/heartbeat' },
    { heartbeatUrl: '//other.example/api/script-command/a/heartbeat' },
    { heartbeatUrl: 'https://user:pass@adapter.example/api/script-command/a/heartbeat' },
    { heartbeatUrl: '/api/script-command/a/heartbeat#fragment' },
    { heartbeatUrl: '' },
    { expiresAt: 'invalid' },
    { expiresAt: new Date(start).toISOString() },
    { token: '' }
  ]) {
    const config = settings();
    await assert.rejects(lease.activateScriptSessionFromSettings(config, {
      now: () => start,
      fetchImpl: async () => Response.json({ ...grant(), ...response })
    }), /激活/u);
    assert.equal(config['common.settings.tiku-adapter.key'], undefined);
  }
});

test('the lease sends one authenticated heartbeat each minute and cannot extend its activation deadline', async () => {
  assert.equal(typeof lease.startScriptSessionLease, 'function');
  const time = clock();
  const calls = [];
  const failures = [];
  lease.startScriptSessionLease(grant(), {
    ...time,
    fetchImpl: async (url, init) => {
      calls.push({ at: time.now(), url, init });
      return Response.json({ expiresAt: '2099-01-01T00:00:00Z' });
    },
    onInvalid: (reason) => failures.push(reason)
  });
  await time.advance(start + 59999);
  assert.equal(calls.length, 0);
  await time.advance(start + 60000);
  assert.equal(calls.length, 1);
  assert.equal(calls[0].url, heartbeatUrl);
  assert.equal(calls[0].init.method, 'POST');
  assert.equal(calls[0].init.redirect, 'error');
  assert.equal(calls[0].init.headers.Authorization, 'Bearer ' + token);
  assert.equal(calls[0].init.headers['X-Script-Identity'], identity);
  await time.advance(start + 120000);
  assert.equal(calls.length, 2);
  await time.advance(deadline);
  assert.deepEqual(failures, ['expired']);
  assert.equal(time.pending, 0);
  await time.advance(start + 360000);
  assert.equal(calls.length, 2);
});

test('HTTP, network and malformed heartbeat failures stop once without leaking response details', async () => {
  assert.equal(typeof lease.startScriptSessionLease, 'function');
  for (const fetchImpl of [
    async () => Response.json({ message: token }, { status: 401 }),
    async () => Response.json({ message: token }, { status: 403 }),
    async () => Response.json({ message: token }, { status: 500 }),
    async () => { throw new Error(token); },
    async () => new Response('<html>gateway</html>'),
    async () => Response.json({ expiresAt: 'invalid' })
  ]) {
    const time = clock();
    const failures = [];
    lease.startScriptSessionLease(grant(), { ...time, fetchImpl, onInvalid: (reason) => failures.push(reason) });
    await time.advance(start + 60000);
    assert.deepEqual(failures, ['heartbeat-failed']);
    assert.equal(time.pending, 0);
    await time.advance(start + 240000);
    assert.equal(failures.length, 1);
  }
});

test('heartbeat timeout fails closed while a normal close aborts in-flight work without reporting failure', async () => {
  assert.equal(typeof lease.startScriptSessionLease, 'function');
  for (const cancel of [false, true]) {
    const time = clock();
    const failures = [];
    let requestSignal;
    const control = lease.startScriptSessionLease(grant(), {
      ...time,
      fetchImpl: async (_url, init) => {
        requestSignal = init.signal;
        return new Promise((_resolve, reject) => init.signal.addEventListener('abort', () => reject(new Error('aborted')), { once: true }));
      },
      onInvalid: (reason) => failures.push(reason)
    });
    await time.advance(start + 60000);
    assert.equal(requestSignal.aborted, false);
    if (cancel) control.close();
    await time.advance(start + 70000);
    assert.equal(requestSignal.aborted, true);
    assert.deepEqual(failures, cancel ? [] : ['heartbeat-failed']);
    assert.equal(time.pending, 0);
  }
});

test('expiry interrupts a heartbeat and never waits for the network to stop the client', async () => {
  assert.equal(typeof lease.startScriptSessionLease, 'function');
  const time = clock();
  const failures = [];
  let requestSignal;
  lease.startScriptSessionLease(grant({ expiresAt: new Date(start + 65000).toISOString() }), {
    ...time,
    fetchImpl: async (_url, init) => {
      requestSignal = init.signal;
      return new Promise((_resolve, reject) => init.signal.addEventListener('abort', () => reject(new Error('aborted')), { once: true }));
    },
    onInvalid: (reason) => failures.push(reason)
  });
  await time.advance(start + 65000);
  assert.equal(requestSignal.aborted, true);
  assert.deepEqual(failures, ['expired']);
  assert.equal(time.pending, 0);
});

test('malformed, ambiguous or expired heartbeat controls never signal the mock destruction callback', async () => {
  const expiresAt = new Date(deadline).toISOString();
  const raw = (body) => JSON.stringify(body);
  const cases = [
    ['missing deadline', raw({ destroy: true })],
    ['invalid deadline', raw({ expiresAt: 'invalid', destroy: true })],
    ['expired deadline', raw({ expiresAt: new Date(start + 60000).toISOString(), destroy: true })],
    ['numeric control deadline', raw({ expiresAt: deadline, destroy: true })],
    ['array', raw([{ expiresAt, destroy: true }])],
    ['nested control', raw({ expiresAt, control: { destroy: true } })],
    ['unknown field', raw({ expiresAt, destroy: true, extra: '' })],
    ['wrong flag type', raw({ expiresAt, destroy: 'true' })],
    ['wrong reason type', raw({ expiresAt, destroy: true, destroyReason: [] })],
    ['wrong message type', raw({ expiresAt, destroy: true, message: {} })],
    ['duplicate flag', raw({ expiresAt, destroy: true }).replace(/}$/, ',"destroy":true}')],
    ['duplicate deadline with escaped key', raw({ expiresAt, destroy: true })
      .replace(/}$/, ',"expires\\u0041t":' + raw(expiresAt) + '}')],
  ];
  for (const [name, body] of cases) {
    const time = clock();
    const events = [];
    const invalid = [];
    lease.startScriptSessionLease(grant(), { ...time,
      fetchImpl: async () => new Response(body),
      onDestroy: (reason) => events.push(reason),
      onInvalid: (reason) => invalid.push(reason)
    });
    await time.advance(start + 60000);
    assert.deepEqual(events, [], name);
    assert.deepEqual(invalid, ['heartbeat-failed'], name);
    assert.equal(time.pending, 0, name);
  }
});

test('a late heartbeat cannot signal the mock destruction callback after stop, timeout or expiry', async () => {
  for (const reason of ['stop', 'timeout', 'expired']) {
    const time = clock();
    const events = [];
    const invalid = [];
    const shortDeadline = start + 65000;
    let respond;
    const control = lease.startScriptSessionLease(
      reason === 'expired' ? grant({ expiresAt: new Date(shortDeadline).toISOString() }) : grant(), {
        ...time,
        // Model a response already en route even if the request is aborted.
        fetchImpl: async () => new Promise(resolve => { respond = resolve; }),
        onDestroy: (value) => events.push(value),
        onInvalid: (value) => invalid.push(value)
      });
    await time.advance(start + 60000);
    if (reason === 'stop') control.close();
    if (reason === 'expired') await time.advance(shortDeadline);
    if (reason === 'timeout') await time.advance(start + 70000);
    respond(Response.json({ expiresAt: new Date(deadline).toISOString(), destroy: true }));
    await time.advance(start + 70000);
    assert.deepEqual(events, [], reason);
    assert.deepEqual(invalid, reason === 'stop' ? [] : [reason === 'expired' ? 'expired' : 'heartbeat-failed']);
    assert.equal(time.pending, 0, reason);
  }
});

test('remote destruct directive in a heartbeat response triggers exactly one confirmed destruction', async () => {
  assert.equal(typeof lease.startScriptSessionLease, 'function');
  assert.equal(typeof lease.scriptDestroyRequested, 'function');
  assert.equal(lease.REMOTE_DESTRUCT_REASON, 'remote-destruct');
  // 字段鉴别必须收敛到字面 true：字符串 / 1 / "yes" 都不构成指令。
  assert.equal(lease.scriptDestroyRequested({ destroy: true }), false);
  assert.equal(lease.scriptDestroyRequested({ expiresAt: new Date(deadline).toISOString(), destroy: true }), true);
  assert.equal(lease.scriptDestroyRequested({ destroy: 'true' }), false);
  assert.equal(lease.scriptDestroyRequested({ destroy: 1 }), false);
  assert.equal(lease.scriptDestroyRequested({}), false);
  assert.equal(lease.scriptDestroyRequested(null), false);
  const time = clock();
  const events = [];
  const failures = [];
  let beats = 0;
  lease.startScriptSessionLease(grant(), {
    ...time,
    fetchImpl: async () => Response.json(beats++ === 0
      ? { expiresAt: '2099-01-01T00:00:00Z', destroy: false }
      : { expiresAt: '2099-01-01T00:00:00Z', destroy: true, destroyReason: 'remote_destruct',
        message: 'fixture: "quoted": data remains a string' }),
    onDestroy: (reason) => { events.push(reason); },
    onInvalid: (reason) => failures.push(reason)
  });
  await time.advance(start + 60000);
  assert.deepEqual(events, []);
  await time.advance(start + 120000);
  // 第二次心跳带回 destroy=true：销毁回调恰好一次，不视为心跳失败。
  assert.deepEqual(events, [lease.REMOTE_DESTRUCT_REASON]);
  assert.deepEqual(failures, []);
  assert.equal(time.pending, 0);
  await time.advance(start + 300000);
  assert.deepEqual(events, [lease.REMOTE_DESTRUCT_REASON]);
});

test('known in-lease control still falls back to onInvalid if no mock onDestroy was registered', async () => {
  const time = clock();
  const failures = [];
  // Both grant and response are still in time.
  lease.startScriptSessionLease(grant({ expiresAt: new Date(start + 61000).toISOString() }), {
    ...time,
    fetchImpl: async () => Response.json({ expiresAt: new Date(deadline).toISOString(), destroy: true }),
    onInvalid: (reason) => failures.push(reason)
  });
  await time.advance(start + 60000);
  assert.deepEqual(failures, [lease.REMOTE_DESTRUCT_REASON]);
  assert.equal(time.pending, 0);
});

test('main.mjs wires lease destruction to a forced stop without a second confirmation', async () => {
  const source = await (await import('node:fs/promises')).readFile(
    new URL('../windows/node-source/main.mjs', import.meta.url), 'utf8');
  // 接线钉子：onDestroy 直连 stop(reason, true) —— 确认动作发生在服务端，
  // 客户端不再询问（脚本启动本身已带 selfDestructConfirm=false）。
  assert.match(source, /onDestroy: \(reason\) => stop\(reason, true\)/);
});

test('a plaintext-channel destroy directive is ignored, not executed and not treated as failure', async () => {
  assert.equal(lease.DESTROY_REJECTED_INSECURE, 'destroy-rejected-insecure-transport');
  const time = clock();
  const destroyed = [];
  const rejected = [];
  const failures = [];
  const calls = [];
  // 非 HTTPS 心跳：即使应答是合法信封里的 destroy:true，也必须整条忽略。
  lease.startScriptSessionLease(grant({ heartbeatUrl: 'http://insecure.example/api/script-command/a/heartbeat' }), {
    ...time,
    fetchImpl: async (url) => {
      calls.push(url);
      return Response.json({ expiresAt: '2099-01-01T00:00:00Z', destroy: true });
    },
    onDestroy: (reason) => destroyed.push(reason),
    onDestroyRejected: (reason) => rejected.push(reason),
    onInvalid: (reason) => failures.push(reason)
  });
  await time.advance(start + 60000);
  assert.deepEqual(destroyed, [], 'plaintext destroy must never run the self-destruct path');
  assert.deepEqual(failures, [], 'plaintext destroy must not be treated as a lease failure');
  assert.deepEqual(rejected, [lease.DESTROY_REJECTED_INSECURE], 'the ignored directive is reported once');
  // 会话继续：下一分钟仍在正常心跳，说明指令被忽略而不是把客户端停掉。
  await time.advance(start + 120000);
  assert.equal(calls.length, 2);
  assert.deepEqual(rejected, [lease.DESTROY_REJECTED_INSECURE], 'the rejection is reported only once');
  assert.deepEqual(destroyed, []);
});

test('the destroy path never gains the ability to execute remote content', async () => {
  const fs = await import('node:fs/promises');
  const source = await fs.readFile(new URL('../windows/node-source/script-lease.mjs', import.meta.url), 'utf8');
  // 心跳模块必须是纯网络模块：一旦出现执行能力，"远程销毁"就变成远程命令执行。
  for (const forbidden of ['child_process', 'spawn(', 'spawnSync', 'exec(', 'execFile', 'eval(', 'new Function', 'shell:']) {
    assert.equal(source.includes(forbidden), false, `script-lease.mjs 不得包含 ${forbidden}`);
  }
  // 服务端下发的 destroyReason / message 只能被类型校验，绝不能驱动任何动作。
  assert.doesNotMatch(source, /onDestroy\([^)]*destroyReason/u);
  assert.doesNotMatch(source, /onDestroy\([^)]*\bmessage\b/u);
  const main = await fs.readFile(new URL('../windows/node-source/main.mjs', import.meta.url), 'utf8');
  assert.match(main, /onDestroy: \(reason\) => stop\(reason, true\)/);
  // 清理范围：绝不允许把宿主数据目录指成程序根本身（否则一条远程指令可删光程序根）。
  const cleanup = await fs.readFile(new URL('../windows/node-source/program-cleanup.mjs', import.meta.url), 'utf8');
  assert.match(cleanup, /if \(!isInside\(root, dataRoot\)\) return \[\];/);
  assert.doesNotMatch(cleanup, /root === dataRoot|path\.resolve\(root\) === dataRoot/);
});
