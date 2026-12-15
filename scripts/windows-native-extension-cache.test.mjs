import test from 'node:test';
import { signer } from './test-helpers/signed-crx-fixture.mjs';
import assert from 'node:assert/strict';
import http from 'node:http';
import { spawn } from 'node:child_process';
import { createHash } from 'node:crypto';
import { mkdtemp, readFile, readdir, rm, stat, writeFile } from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';

function run(exe, env) {
  return new Promise((resolve, reject) => {
    const child = spawn(exe, [], { windowsHide: true, env: { ...process.env, ...env } });
    let stdout = '', stderr = '';
    child.stdout.on('data', value => { stdout += value; });
    child.stderr.on('data', value => { stderr += value; });
    const timer = setTimeout(() => { child.kill(); reject(new Error(`native extension cache test timed out\n${stdout}${stderr}`)); }, 30_000);
    child.once('error', error => { clearTimeout(timer); reject(error); });
    child.once('close', code => { clearTimeout(timer); resolve({ code, stdout, stderr }); });
  });
}

test('native extension cache is verified, atomic, refreshable and disabled by no-disk-write', {
  skip: !process.env.CX_NATIVE_EXTENSION_CACHE_EXE,
  timeout: 180_000
}, async () => {
  const packageBytes = Buffer.from('Cr24mock-crx-package');
  const hash = createHash('sha256').update(packageBytes).digest('hex');
  let requests = [], handlerError, serviceVersion = '1.2.3.4';
  const server = http.createServer(async (req, res) => {
    try {
      requests.push({ method: req.method, url: req.url, auth: req.headers.authorization });
      assert.equal(req.headers.authorization, undefined, 'public extension requests must not include credentials');
      const json = (status, value) => { res.writeHead(status, { 'Content-Type': 'application/json' }); res.end(JSON.stringify(value)); };
      if (req.method === 'GET' && req.url === '/api/extensions/edge/latest') {
        return json(200, {
          source: 'edge',
          extensionId: 'lcmeenlnjihhjcjoakekikoaldigonac',
          version: serviceVersion,
          size: packageBytes.length,
          sha256: hash,
          downloadUrl: `/api/extensions/edge/download?sha256=${hash}`
        });
      }
      if (req.method === 'GET' && req.url === `/api/extensions/edge/download?sha256=${hash}`) {
        res.writeHead(200, { 'Content-Type': 'application/x-chrome-extension' });
        return res.end(packageBytes);
      }
      throw new Error(`unexpected request ${req.method} ${req.url}`);
    } catch (error) { handlerError = error; res.writeHead(500); res.end('mock assertion failed'); }
  });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  let requestsTwo = [], handlerErrorTwo;
  const serverTwo = http.createServer((req, res) => {
    try {
      requestsTwo.push({ method: req.method, url: req.url, auth: req.headers.authorization });
      assert.equal(req.headers.authorization, undefined, 'public extension requests must not include credentials');
      const json = (status, value) => { res.writeHead(status, { 'Content-Type': 'application/json' }); res.end(JSON.stringify(value)); };
      if (req.method === 'GET' && req.url === '/api/extensions/edge/latest') {
        return json(200, {
          source: 'edge',
          extensionId: 'lcmeenlnjihhjcjoakekikoaldigonac',
          version: '5.6.7.8',
          size: packageBytes.length,
          sha256: hash,
          downloadUrl: `/api/extensions/edge/download?sha256=${hash}`
        });
      }
      if (req.method === 'GET' && req.url === `/api/extensions/edge/download?sha256=${hash}`) {
        res.writeHead(200, { 'Content-Type': 'application/x-chrome-extension' });
        return res.end(packageBytes);
      }
      throw new Error(`unexpected request ${req.method} ${req.url}`);
    } catch (error) { handlerErrorTwo = error; res.writeHead(500); res.end('mock assertion failed'); }
  });
  await new Promise(resolve => serverTwo.listen(0, '127.0.0.1', resolve));
  const root = await mkdtemp(path.join(os.tmpdir(), 'cx-native-extension-cache-'));
  const cacheDir = path.join(root, 'cache');
  const base = `http://127.0.0.1:${server.address().port}/adapter-service`;
  const baseTwo = `http://127.0.0.1:${serverTwo.address().port}/adapter-service`;
  const launch = (scenario, directory, baseUrl = base, version = '1.2.3.4') => run(process.env.CX_NATIVE_EXTENSION_CACHE_EXE, {
    CX_EXTENSION_CACHE_TEST_BASE: baseUrl,
    CX_EXTENSION_CACHE_TEST_DIR: directory,
    CX_EXTENSION_CACHE_TEST_SCENARIO: scenario,
    CX_EXTENSION_CACHE_TEST_VERSION: version
  });
  try {
    let result = await launch('sequence', cacheDir);
    if (handlerError) throw handlerError;
    assert.equal(result.code, 0, `sequence: ${result.stdout}${result.stderr}`);
    assert.match(result.stdout, /NATIVE EXTENSION CACHE TESTS PASS/);
    assert.equal(requests.length, 4, 'initial fetch downloads once, cache hit is local, forced refresh downloads again');
    assert.deepEqual(await readdir(cacheDir), ['edge.crxcache'], 'atomic cache write leaves no temporary files');

    serviceVersion = '2.3.4.5'; requests = []; handlerError = undefined;
    result = await launch('force-with-reader', cacheDir, base, serviceVersion);
    if (handlerError) throw handlerError;
    assert.equal(result.code, 0, `force-with-reader: ${result.stdout}${result.stderr}`);
    assert.equal(requests.length, 2, 'force-refresh downloads a new package while a compatible reader handle is open');

    requests = []; handlerError = undefined;
    result = await launch('fetch-once', cacheDir, `http://127.0.0.1:${server.address().port}/`, serviceVersion);
    if (handlerError) throw handlerError;
    assert.equal(result.code, 0, `normalized-base: ${result.stdout}${result.stderr}`);
    assert.equal(requests.length, 0, 'root URL and explicit /adapter-service suffix normalize to the same service identity');

    const cacheFile = path.join(cacheDir, 'edge.crxcache');
    const good = await readFile(cacheFile);
    const current = serviceVersion;
    serviceVersion = '2.4.0'; requests = [];
    result = await launch('reject-refresh', cacheDir, base, current);
    if (handlerError) throw handlerError;
    assert.equal(result.code, 0, result.stdout + result.stderr);
    assert.equal(requests.length, 2, 'rejected refresh must preserve a valid cache hit');
    assert.deepEqual(await readFile(cacheFile), good);
    serviceVersion = current;
    const corrupted = await readFile(cacheFile);
    corrupted[corrupted.length - 1] ^= 0xff;
    await writeFile(cacheFile, corrupted);
    requests = []; handlerError = undefined;
    result = await launch('corrupt', cacheDir, base, serviceVersion);
    if (handlerError) throw handlerError;
    assert.equal(result.code, 0, `corrupt: ${result.stdout}${result.stderr}`);
    assert.equal(requests.length, 2, 'modified cached bytes fail SHA-256 and trigger a verified online download');

    requestsTwo = []; handlerErrorTwo = undefined;
    result = await launch('fetch-once', cacheDir, baseTwo, '5.6.7.8');
    if (handlerErrorTwo) throw handlerErrorTwo;
    assert.equal(result.code, 0, `different-service: ${result.stdout}${result.stderr}`);
    assert.equal(requestsTwo.length, 2, 'a different adapter service cannot reuse the previous service cache');

    const beforeNoDisk = await readFile(cacheFile);
    requestsTwo = []; handlerErrorTwo = undefined;
    result = await launch('no-disk', cacheDir, baseTwo, '5.6.7.8');
    if (handlerErrorTwo) throw handlerErrorTwo;
    assert.equal(result.code, 0, `no-disk: ${result.stdout}${result.stderr}`);
    assert.equal(requestsTwo.length, 2, 'no-disk-write bypasses an existing cache and fetches online');
    assert.deepEqual(await readFile(cacheFile), beforeNoDisk, 'no-disk-write does not mutate an existing cache');

    const cacheBlocker = path.join(root, 'not-a-directory');
    await writeFile(cacheBlocker, 'preserve');
    requests = []; handlerError = undefined;
    result = await launch('write-fail', cacheBlocker, base, serviceVersion);
    if (handlerError) throw handlerError;
    assert.equal(result.code, 0, `write-fail: ${result.stdout}${result.stderr}`);
    assert.equal(requests.length, 2, 'cache write failure does not fail a verified online fetch');
    assert.equal(await readFile(cacheBlocker, 'utf8'), 'preserve', 'cache failure does not alter unrelated files');

    const absentCache = path.join(root, 'no-disk-cache');
    requests = []; handlerError = undefined;
    result = await launch('no-disk', absentCache, base, serviceVersion);
    if (handlerError) throw handlerError;
    assert.equal(result.code, 0, `no-disk-empty: ${result.stdout}${result.stderr}`);
    assert.equal(requests.length, 2);
    await assert.rejects(stat(absentCache), { code: 'ENOENT' }, 'no-disk-write must not create a cache directory');
  } finally {
    await rm(root, { recursive: true, force: true });
    await new Promise(resolve => server.close(resolve));
    await new Promise(resolve => serverTwo.close(resolve));
  }
});

test('private test release switches independently of a verified store cache and needs the same host capability', {
  skip: !process.env.CX_NATIVE_EXTENSION_CACHE_EXE, timeout: 90_000
}, async t => {
  const root = await mkdtemp(path.join(os.tmpdir(), 'cx-owned-delivery-'));
  const store = signer(), lab = signer();
  const script = '/* signed fixture, never executed */';
  const manifest = { name: 'Owned shared build', manifest_version: 3, version: '6.3.1',
    background: { service_worker: 'extension-worker.js', type: 'module' },
    permissions: ['storage', 'alarms', 'nativeMessaging'] };
  const pack = (owner, info) => owner.package([{ name: 'manifest.json', bytes: JSON.stringify(info) },
    { name: 'extension-worker.js', bytes: script }]);
  const official = pack(store, manifest), testData = pack(lab, manifest);
  const incompatible = pack(lab, { ...manifest, permissions: ['storage'] });
  const digest = data => createHash('sha256').update(data).digest('hex');
  let scenario, requests, failure;
  const server = http.createServer((req, res) => {
    try {
      requests.push(req.url);
      for (const field of ['authorization', 'x-agreement-device', 'cookie', 'x-device-id']) assert.equal(req.headers[field], undefined);
      const testPath = '/api/extension-test';
      const testing = req.url.startsWith(testPath + '/');
      const prefix = testing ? testPath : '/api/extensions/edge';
      const bytes = testing ? (scenario === 'incompatible' ? incompatible : testData) : official;
      const sha256 = digest(bytes);
      const downloadUrl = prefix + '/download?sha256=' + sha256;
      if (req.url === prefix + '/latest') {
        if (testing && scenario === 'disabled') return res.writeHead(404).end();
        res.writeHead(200, { 'Content-Type': 'application/json' });
        return res.end(JSON.stringify({
          source: testing ? 'test' : 'edge', extensionId: testing && scenario !== 'wrong-id' ? lab.id : store.id,
          version: manifest.version, sha256, size: bytes.length, ordinaryNative: scenario !== 'rejected-manifest',
          downloadUrl: scenario === 'wrong-source' ? '/api/extensions/edge/download?sha256=' + sha256 : downloadUrl
        }));
      }
      assert.equal(req.url, downloadUrl);
      if (scenario === 'redirect') return res.writeHead(307, { Location: '/other' }).end();
      if (scenario === 'tampered') {
        const corrupt = Buffer.from(bytes); corrupt[corrupt.length - 1] ^= 1;
        return res.end(corrupt);
      }
      res.end(bytes);
    } catch (e) { failure = e; res.writeHead(500).end(); }
  });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  t.after(async () => {
    await new Promise(resolve => server.close(resolve));
    await rm(root, { recursive: true, force: true });
  });
  const cache = path.join(root, 'cache'), file = path.join(cache, 'edge.crxcache');
  let storeSnapshot, index = 0;
  for (scenario of ['disabled', 'test', 'wrong-id', 'incompatible', 'wrong-source', 'redirect', 'rejected-manifest', 'tampered', 'disabled']) {
    requests = []; failure = null;
    const accept = ['disabled', 'test'].includes(scenario);
    const target = path.join(root, 'copy-' + index++);
    const response = await run(process.env.CX_NATIVE_EXTENSION_CACHE_EXE, {
      CX_EXTENSION_CACHE_TEST_BASE: 'http://127.0.0.1:' + server.address().port,
      CX_EXTENSION_CACHE_TEST_DIR: cache, CX_CACHE_TEST_STORE: store.id, CX_CACHE_TEST_TARGET: target,
      CX_EXTENSION_CACHE_TEST_SCENARIO: !accept ? 'reject-delivery' : scenario === 'test' ? 'test-delivery' : 'store-delivery'
    });
    if (failure) throw failure;
    assert.equal(response.code, 0, scenario + ' ' + response.stdout + response.stderr);
    assert.equal(requests[0], '/api/extension-test/latest');
    if (scenario !== 'disabled') assert.ok(requests.every(url => url.startsWith('/api/extension-test/')));
    if (scenario === 'disabled' && storeSnapshot) assert.equal(requests.length, 1, 'use only the prior verified store cache');
    if (accept) {
      const copy = JSON.parse(await readFile(path.join(target, 'manifest.json'), 'utf8'));
      assert.equal(copy.version_name, '普通 Windows 原生通道 v1');
      assert.equal(copy.key, (scenario === 'test' ? lab : store).key.toString('base64'));
      assert.deepEqual(copy.permissions, manifest.permissions);
      assert.equal(await readFile(path.join(target, 'extension-worker.js'), 'utf8'), script);
    } else await assert.rejects(stat(target), { code: 'ENOENT' });
    storeSnapshot ??= await readFile(file);
    assert.deepEqual(await readFile(file), storeSnapshot, 'a test release cannot change the store cache');
  }
});
