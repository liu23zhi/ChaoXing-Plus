import test from 'node:test';
import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import http from 'node:http';
import { mkdtemp, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import path from 'node:path';

test('compiled native script lease binds identity, heartbeat and the fixed deadline', {
  skip: !process.env.CX_NATIVE_SCRIPT_LEASE_EXE
}, async (t) => {
  let received = 0;
  const server = http.createServer((req, res) => {
    assert.equal(req.method, 'POST');
    assert.ok(['/heartbeat', '/slow-heartbeat'].includes(req.url));
    assert.equal(req.headers.authorization, 'Bearer sr_fixture');
    assert.match(req.headers['x-script-identity'], /^[a-f0-9]{64}$/u);
    ++received;
    res.writeHead(200, { 'Content-Type': 'application/json' });
    if (req.url === '/slow-heartbeat') {
      res.write('{');
      const timer = setInterval(() => res.write(' '), 30);
      res.once('close', () => clearInterval(timer));
      return;
    }
    res.end('{"expiresAt":"2099-01-01T00:00:00Z"}');
  });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(() => new Promise(resolve => server.close(resolve)));
  const child = spawn(process.env.CX_NATIVE_SCRIPT_LEASE_EXE, [], {
    windowsHide: true,
    env: { ...process.env, CX_SCRIPT_LEASE_TEST_ORIGIN: `http://127.0.0.1:${server.address().port}` }
  });
  let output = '';
  child.stdout.on('data', value => { output += value; });
  child.stderr.on('data', value => { output += value; });
  const result = await new Promise((resolve, reject) => {
    const timeout = setTimeout(() => { child.kill(); reject(new Error('native lease fixture timed out')); }, 15000);
    child.once('error', reject);
    child.once('close', code => { clearTimeout(timeout); resolve(code); });
  });
  assert.equal(result, 0, output);
  assert.match(output, /NATIVE SCRIPT LEASE TESTS PASS/u);
  assert.doesNotMatch(output, /^FAIL /mu);
  assert.equal(received, 2);
});

test('compiled native read-only listing never consumes the bootstrap activation ticket', {
  skip: !process.env.CX_NATIVE_HOST_EXE, timeout: 30000
}, async t => {
  const directory = await mkdtemp(path.join(tmpdir(), 'cx-native-readonly-lease-'));
  t.after(() => rm(directory, { recursive: true, force: true, maxRetries: 5, retryDelay: 50 }));
  let requests = 0;
  const server = http.createServer((_req, res) => {
    ++requests;
    res.writeHead(400, { 'Content-Type': 'application/json' });
    res.end('{"message":"read-only paths must not activate"}');
  });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(() => new Promise(resolve => server.close(resolve)));
  const origin = `http://127.0.0.1:${server.address().port}`;
  const bootstrap = Buffer.from(JSON.stringify({ noDiskWrite: true, settings: {
    'common.settings.tiku-adapter.baseurl': origin,
    'common.settings.tiku-adapter.script-session-url': origin + '/api/script-command/fixture/activate',
    'common.settings.tiku-adapter.script-activation-token': 'DO_NOT_CONSUME_READONLY_TICKET'
  } })).toString('base64');
  const child = spawn(process.env.CX_NATIVE_HOST_EXE,
    ['--console', '--list-clients', '--no-disk-write', '--no-scan-all', '--quiet', '--data-dir', directory], {
      windowsHide: true, cwd: directory,
      env: { ...process.env, USERPROFILE: directory, CXPLUS_SCRIPT_BOOTSTRAP_B64: bootstrap }
    });
  let output = '';
  child.stdout.on('data', bytes => { output += bytes; });
  child.stderr.on('data', bytes => { output += bytes; });
  const code = await new Promise((resolve, reject) => {
    const timer = setTimeout(() => { child.kill(); reject(new Error('read-only native fixture timed out')); }, 20000);
    child.once('error', err => { clearTimeout(timer); reject(err); });
    child.once('close', code => { clearTimeout(timer); resolve(code); });
  });
  assert.equal(requests, 0, 'listing must not activate or heartbeat a script session');
  assert.equal(code, 0, output);
  assert.doesNotMatch(output, /DO_NOT_CONSUME_READONLY_TICKET/u);
});

test('native lease wiring: heartbeat flag reaches the host tick and keeps its own stop reason', async () => {
  // 远程自毁（TiKuHelper 2026-12-06）的接线钉子。三层各断言一条，缺任一层
  // 都会「实现看着对但功能不生效」：
  //   1. 心跳线程只在 JSON 原始类型且值为 true 时置标记（字符串 "true" 不算）；
  //   2. 宿主主循环 tick 读取标记并走完整自毁链，而不是只停客户端；
  //   3. 自毁完成后 stopReason 保留 remote-destruct，便于与本地按键自毁区分。
  const { readFile } = await import('node:fs/promises');
  const leaseSource = await readFile(new URL('../windows/native-source/script-lease.c', import.meta.url), 'utf8');
  assert.match(leaseSource, /tokens\[destroy\]\.type == 'p'/, 'destroy must require a JSON primitive, not a string');
  assert.match(leaseSource, /InterlockedExchange\(&lease_destroy, TRUE\)/, 'literal true must set the directive flag');
  assert.match(leaseSource, /InterlockedExchange\(&lease_destroy, FALSE\)/, 'forgetting the lease must clear the flag');
  const hostSource = await readFile(new URL('../windows/native-source/host.c', import.meta.url), 'utf8');
  assert.match(hostSource, /cx_script_lease_destroyed\(\)[\s\S]{0,400}h_silent_begin_destruct\(FALSE\)/,
    'the host tick must turn the flag into the full self-destruct chain');
  assert.match(hostSource, /"remote-destruct"/, 'remote destruction keeps its own stop reason');
});
