import test from 'node:test';
import assert from 'node:assert/strict';
import { execFile } from 'node:child_process';
import { once } from 'node:events';
import { mkdtemp, readFile, readdir, rm, writeFile } from 'node:fs/promises';
import { createServer } from 'node:http';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { promisify } from 'node:util';
import { inflateSync } from 'node:zlib';
import './owned-windows-cache.mjs';

// These are the component checks from mixed host suites. A missing driver
// must fail the owned Windows job even if another component is available.
const run = promisify(execFile);
async function fixture(variable, args = [], options = {}) {
  const exe = process.env[variable];
  assert.ok(exe, 'Missing standalone driver: ' + variable);
  const { stdout, stderr } = await run(exe, args, { windowsHide: true, timeout: 20_000, ...options });
  assert.equal(stderr, '');
  assert.doesNotMatch(stdout, /^FAIL /mu);
  return stdout;
}

async function ownedDirectory(t) {
  const dir = await mkdtemp(join(tmpdir(), 'cx-module-'));
  t.after(() => rm(dir, { recursive: true, force: true, maxRetries: 3 }));
  return dir;
}

test('native JSON driver executes all parser checks', async () => {
  const out = await fixture('CX_NATIVE_JSON_EXE');
  const summary = /^tests=([1-9]\d*) failures=0\r?$/mu.exec(out);
  assert.ok(summary, out);
  assert.equal(out.match(/^PASS /gmu)?.length, Number(summary[1]));
  assert.match(out, /PASS token capacity exhaustion fails safely/u);
});

test('native loopback transport handles time budgets and partial frames', async () => {
  const out = await fixture('CX_NATIVE_TRANSPORT_EXE', ['--protocol-self-test']);
  assert.match(out, /PROTOCOL SELF TEST PASS/u);
  for (const label of [
    'zero Upgrade timeout performs no connection',
    'zero timeout never waits for an empty socket',
    'positive timeout bounds an idle socket',
    'scheduler delay does not enlarge a polling wait budget',
    'partial header resumes on the next read',
    'continuation completes a preserved fragmented message',
    'continuous control frames respect the total deadline',
    'zero timeout yields after a bounded control-frame batch'
  ]) assert.ok(out.includes('PASS ' + label), label);
});

test('native DPI transactions restore the private test key and preserve its canary', async () => {
  const out = await fixture('CX_NATIVE_DPI_EXE');
  assert.match(out, /PASS all test scenarios preserve the unrelated canary/u);
  assert.match(out, /PASS only the owned PID registry key is removed/u);
  assert.match(out, /NATIVE DPI TESTS PASS/u);
});

test('native snapshot and listener checks distinguish absence from enumeration failure', async () => {
  const out = await fixture('CX_NATIVE_PROCESS_CHECK_EXE');
  assert.match(out, /NATIVE PROCESS CHECK TESTS PASS/u);
  for (const label of [
    'listener probe classifies absent IPv4 and IPv6 listeners',
    'listener probe classifies IPv4 table query failure',
    'listener probe classifies IPv6 table query failure',
    'listener probe classifies wildcard binding without permitting it',
    'listener probe classifies IPv6-only binding without permitting it',
    'listener probe classifies dual-stack binding without permitting it',
    'listener probe classifies unregistered root identity',
    'legacy listener ownership wrapper preserves rejection',
    'owned process tree rejects incomplete enumeration before trusting identities'
  ]) assert.ok(out.includes('PASS ' + label), label);
});

test('native diagnostics capture the fixture HWND and produce a decodable RGB PNG', async t => {
  const dir = await ownedDirectory(t);
  const out = await fixture('CX_NATIVE_DIAGNOSTICS_EXE', [], {
    env: { ...process.env, CX_DIAGNOSTICS_TEST_DIR: dir }
  });
  assert.match(out, /DIAGNOSTICS SELF-TEST PASS/u);
  const files = await readdir(dir, { recursive: true });
  const snapshot = files.find(file => file.endsWith('window-capture.png'));
  assert.ok(snapshot, 'missing HWND snapshot');
  const png = await readFile(join(dir, snapshot));
  assert.deepEqual([...png.subarray(0, 8)], [137, 80, 78, 71, 13, 10, 26, 10]);
  assert.equal(png.toString('latin1', 12, 16), 'IHDR');
  const width = png.readUInt32BE(16), height = png.readUInt32BE(20);
  assert.ok(width > 0 && height > 0);
  assert.equal(png[24], 8);
  assert.equal(png[25], 2);
  const chunks = [];
  for (let offset = 8; offset + 12 <= png.length;) {
    const length = png.readUInt32BE(offset);
    assert.ok(offset + 12 + length <= png.length);
    if (png.toString('latin1', offset + 4, offset + 8) === 'IDAT') {
      chunks.push(png.subarray(offset + 8, offset + 8 + length));
    }
    offset += 12 + length;
  }
  const rows = inflateSync(Buffer.concat(chunks));
  const stride = 1 + width * 3;
  assert.equal(rows.length, height * stride);
  for (let row = 0; row < height; row++) assert.equal(rows[row * stride], 0);
});

test('standalone native options parser reads config.example.json without changing it', async t => {
  const cwd = await ownedDirectory(t);
  const file = join(cwd, 'example.json');
  const assertUnchanged = async expected => {
    assert.deepEqual(await readdir(cwd), ['example.json']);
    assert.equal(await readFile(file, 'utf8'), expected);
  };
  const source = await readFile(new URL('../../windows/share-file/config.example.json', import.meta.url), 'utf8');
  const changed = JSON.parse(source);
  changed.settings['common.settings.windows-answer-threads'] = 2;
  changed.settings['common.settings.windows-panel-width'] = 520;
  for (const [input, threads, width] of [[source, 4, 460], [JSON.stringify(changed), 2, 520]]) {
    await writeFile(file, input);
    const result = JSON.parse(await fixture('CX_NATIVE_OWNED_MODULES_EXE', ['settings'], { cwd }));
    assert.equal(result['common.settings.windows-panel-theme'], 'pink');
    assert.equal(result['common.settings.windows-panel-width'], width);
    assert.equal(result['common.settings.windows-answer-mode'], 'auto');
    assert.equal(result['common.settings.windows-answer-key'], 'F8');
    assert.equal(result['common.settings.windows-answer-threads'], threads);
    assert.equal(result['common.settings.windows-no-disk-write'], true);
    assert.equal(result['common.settings.extension-enabled'], true);
    assert.equal('common.settings.tiku-adapter.key' in result, false);
    await assertUnchanged(input);
  }
  const truncated = '{"settings":{"common.settings.windows-panel-width":';
  await writeFile(file, truncated);
  await assert.rejects(fixture('CX_NATIVE_OWNED_MODULES_EXE', ['settings'], { cwd }), { code: 2, stdout: '' });
  await assertUnchanged(truncated);
});

test('native WinHTTP heartbeat sends the fixture identity only to loopback and bounds a slow reply', async t => {
  const received = [];
  const server = createServer((request, response) => {
    received.push([request.method, request.url, request.headers.authorization, request.headers['x-script-identity']]);
    response.writeHead(200, { 'Content-Type': 'application/json' });
    if (request.url === '/slow-heartbeat') {
      response.write('{');
      const timer = setInterval(() => response.write(' '), 30);
      response.once('close', () => clearInterval(timer));
    } else {
      response.end('{"ok":true}');
    }
  });
  server.listen(0, '127.0.0.1');
  await once(server, 'listening');
  t.after(() => { server.close(); server.closeAllConnections(); });
  await fixture('CX_NATIVE_OWNED_MODULES_EXE', ['heartbeat', String(server.address().port)], { timeout: 10_000 });
  assert.deepEqual(received, ['/heartbeat', '/slow-heartbeat'].map(path =>
    ['POST', path, 'Bearer sr_owned_fixture', '0123456789abcdef'.repeat(4)]));
  await assert.rejects(fixture('CX_NATIVE_OWNED_MODULES_EXE', ['heartbeat', '0']), { code: 5 });
});
