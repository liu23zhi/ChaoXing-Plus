import test from 'node:test';
import assert from 'node:assert/strict';
import http from 'node:http';
import { spawn } from 'node:child_process';
import { createHash } from 'node:crypto';
import { once } from 'node:events';

function run(exe, env) {
  return new Promise((resolve, reject) => {
    const child = spawn(exe, [], { windowsHide: true, env: { ...process.env, ...env } });
    let stdout = '', stderr = '';
    child.stdout.on('data', value => { stdout += value; });
    child.stderr.on('data', value => { stderr += value; });
    const timer = setTimeout(() => { child.kill(); reject(new Error(`native adapter test timed out\n${stdout}${stderr}`)); }, 30_000);
    child.once('error', error => { clearTimeout(timer); reject(error); });
    child.once('close', code => { clearTimeout(timer); resolve({ code, stdout, stderr }); });
  });
}

test('native adapter keeps device consent separate from protected transport and public downloads', {
  skip: !process.env.CX_NATIVE_ADAPTER_EXE,
  timeout: 180_000
}, async () => {
  const packageBytes = Buffer.from('Cr24mock-crx-package');
  assert.equal(packageBytes.length, 20);
  const hash = createHash('sha256').update(packageBytes).digest('hex');
  const agreement = [
    ['POST', '/api/agreements/devices', '', 201],
    ['GET', '/api/agreements/status', '', 200],
    ['GET', '/api/agreements/current?version=v1.3-extension', '', 200],
    ['GET', '/api/agreements/decisions', '', 200],
    ['POST', '/api/agreements/decisions', '{"action":"accept"}', 200],
    ['POST', '/api/agreements/decisions', '{"action":"withdraw"}', 200],
    ['GET', '/api/agreements/current?version=v1.0', '', 302]
  ];
  const ordinary = [
    ...agreement.slice(1), // The device is already enrolled.
    ['GET', '/api/user/device-quota', '', 200],
    ['GET', '/api/search/health', '', 200],
    ['GET', '/api/search/health', '', 307]
  ];
  const local = [
    ['GET', '/api/agreements/decisions', ''],
    ['GET', '/api/extension-logs/receipt-policy?mode=native_browser', ''],
    ['POST', '/api/extension-logs/batches', '{}'],
    ['POST', '/api/search?use=local', '{"question":"owned"}']
  ];
  const personal = 'Bearer tk_owned_local_fixture';
  let scenario = '', requests = [], connections = 0, handlerError;
  const server = http.createServer(async (req, res) => {
    try {
      const body = Buffer.concat(await Array.fromAsync(req)).toString('utf8');
      requests.push(req.url);
      assert.equal(req.headers['x-script-identity'], undefined);
      assert.equal(req.headers['x-script-token'], undefined);
      assert.equal(req.headers['x-script-launcher'], undefined);
      if (scenario === 'native-browser-log') {
        assert.equal(req.method, 'POST');
        assert.equal(req.url, '/api/extension-logs/native-browser-run-log');
        assert.equal(req.headers.authorization, personal);
        assert.equal(req.headers.cookie, undefined);
        assert.equal(req.headers['x-client-mode'], 'native_browser');
        assert.equal(req.headers['x-device-id'], undefined);
        assert.equal(req.headers['x-agreement-device'], 'agd_0123456789abcdefghijklmnopqrstuvwxyzABCDEFG');
        const packet = JSON.parse(body);
        assert.deepEqual(Object.keys(packet).sort(), ['browser_id', 'device_id', 'launch_id', 'started_at', 'text', 'truncated', 'version']);
        assert.equal(packet.version, '6.3.1');
        assert.equal(packet.device_id, 'host-device-id');
        assert.equal(packet.browser_id, 'browser-fixture');
        assert.equal(packet.launch_id, '11111111-1111-4111-8111-111111111111');
        assert.equal(packet.started_at, '2026-12-25T01:02:03.000Z');
        assert.equal(packet.truncated, false);
        assert.match(packet.text, /\[start\] Native multi-browser host started\n.*\[stop\] Browser process exited on its own/);
        res.writeHead(204);
        return res.end();
      }
      if (scenario === 'local-test') {
        assert.deepEqual([req.method, req.url, body], local[requests.length - 1]);
        assert.equal(req.headers.authorization, personal);
        assert.equal(req.headers.cookie, undefined);
        assert.equal(req.headers['x-client-mode'], 'native_browser');
        assert.equal(req.headers['x-device-id'], [1, 4].includes(requests.length) ? '12345678-1234-4234-8234-123456789abc' : undefined);
        assert.equal(req.headers['x-agreement-device'], requests.length === 4 ? undefined : 'agd_0123456789abcdefghijklmnopqrstuvwxyzABCDEFG');
        res.writeHead(200, { 'Content-Type': 'application/json' });
        return res.end('{}');
      }
      const deviceProbe = scenario === 'ordinary-token' && ['/api/user/device-quota', '/api/search/health'].includes(req.url);
      assert.equal(req.headers['x-device-id'], deviceProbe ? '12345678-1234-4234-8234-123456789abc' : undefined);
      assert.equal(req.headers.cookie, undefined, 'native requests must not reuse web cookies');
      const json = (status, value) => { res.writeHead(status, { 'Content-Type': 'application/json' }); res.end(JSON.stringify(value)); };
      if (scenario === 'agreement' || scenario === 'ordinary-token') {
        const authenticated = scenario === 'ordinary-token';
        const [method, url, expectedBody, status] = (authenticated ? ordinary : agreement)[requests.length - 1];
        assert.deepEqual([req.method, req.url, body], [method, url, expectedBody]);
        assert.equal(req.headers.authorization, authenticated ? personal : undefined);
        assert.equal(req.headers['x-agreement-device'], deviceProbe || url === '/api/agreements/devices'
          ? undefined : 'agd_0123456789abcdefghijklmnopqrstuvwxyzABCDEFG');
        res.setHeader('Set-Cookie', 'owned_fixture=ignored; Path=/');
        if (status === 302 || status === 307) res.setHeader('Location', '/unexpected-redirect');
        return json(status, {});
      }
      assert.equal(body, '');
      assert.equal(req.headers['x-agreement-device'], undefined);
      if (scenario === 'script-address') {
        assert.equal(req.method, 'HEAD');
        assert.equal(req.headers.authorization, undefined);
        const marker = { 'X-Tiku-Script-Address': 'available' };
        if (['/', '/available'].includes(req.url)) res.writeHead(204, marker);
        else if (req.url === '/no-marker') res.writeHead(204);
        else if (req.url === '/web-ui') res.writeHead(200, marker);
        else if (req.url === '/redirect') res.writeHead(302, { Location: '/redirect-target' });
        else throw new Error(`unexpected probe path ${req.url}`);
        return res.end();
      }
      assert.equal(req.method, 'GET');
      if (scenario === 'bearer' || scenario === 'unauthorized') {
        assert.equal(req.url, '/api/user/device-quota');
        assert.equal(req.headers.authorization, personal);
        return json(scenario === 'bearer' ? 200 : 401, {});
      }
      assert.equal(req.headers.authorization, undefined, 'public extension requests must not include any credential');
      if (req.url === '/api/extensions/edge/latest') {
        const metadata = { source: 'edge', extensionId: 'lcmeenlnjihhjcjoakekikoaldigonac', version: '1.2.3.4', size: packageBytes.length, sha256: hash, downloadUrl: `/api/extensions/edge/download?sha256=${hash}` };
        if (scenario === 'hash') metadata.sha256 = '0'.repeat(64), metadata.downloadUrl = `/api/extensions/edge/download?sha256=${metadata.sha256}`;
        if (scenario === 'size') metadata.size++;
        if (scenario === 'version') metadata.version = '../bad';
        if (scenario === 'source') metadata.source = 'chrome';
        if (scenario === 'url') metadata.downloadUrl = `http://127.0.0.1/steal?sha256=${hash}`;
        if (scenario === 'redirect') { res.writeHead(302, { Location: '/unexpected-redirect' }); return res.end(); }
        return json(200, metadata);
      }
      if (req.url.startsWith('/api/extensions/edge/download?sha256=')) { res.writeHead(200, { 'Content-Type': 'application/x-chrome-extension' }); return res.end(packageBytes); }
      throw new Error(`unexpected request ${req.method} ${req.url}`);
    } catch (error) { handlerError = error; res.writeHead(500); res.end('mock assertion failed'); }
  });
  server.on('connection', () => { connections++; });
  server.listen(0, '127.0.0.1');
  await once(server, 'listening');
  try {
    for (scenario of ['script-address', 'bearer', 'unauthorized', 'agreement', 'ordinary-token', 'local-test', 'native-browser-log', 'insecure', 'extension', 'hash', 'size', 'version', 'source', 'url', 'redirect']) {
      requests = []; connections = 0; handlerError = undefined;
      const result = await run(process.env.CX_NATIVE_ADAPTER_EXE, {
        CX_ADAPTER_TEST_BASE: `http://127.0.0.1:${server.address().port}${['script-address', 'agreement', 'ordinary-token', 'local-test', 'native-browser-log', 'insecure'].includes(scenario) ? '' : '/adapter-service'}`,
        CX_ADAPTER_TEST_SCENARIO: scenario
      });
      if (handlerError) throw handlerError;
      assert.equal(result.code, 0, `${scenario}: ${result.stdout}${result.stderr}`);
      assert.match(result.stdout, /NATIVE ADAPTER TESTS PASS/);
      if (scenario === 'script-address') {
        assert.deepEqual(requests, ['/available', '/', '/available', '/available', '/available', '/no-marker', '/web-ui', '/redirect']);
      }
      if (scenario === 'agreement') assert.deepEqual(requests, agreement.map(([, url]) => url));
      if (scenario === 'ordinary-token') assert.deepEqual(requests, ordinary.map(([, url]) => url));
      if (scenario === 'local-test') assert.deepEqual(requests, local.map(([, url]) => url));
      if (scenario === 'native-browser-log') assert.deepEqual(requests, ['/api/extension-logs/native-browser-run-log']);
      if (scenario === 'insecure') {
        assert.deepEqual(requests, [], 'invalid credentials, unsupported routes and diagnostics must not be sent');
        assert.equal(connections, 0, 'rejected requests must not open a connection');
      }
      if (scenario === 'bearer' || scenario === 'unauthorized') {
        assert.deepEqual(requests, ['/api/user/device-quota'], 'a rejected token must not trigger another request');
      }
      if (['extension', 'hash', 'size'].includes(scenario)) assert.equal(requests.length, 2, 'latest and exact query download must both run');
      if (['version', 'source', 'url', 'redirect'].includes(scenario)) assert.equal(requests.length, 1, 'invalid metadata or redirects must not download');
    }
  } finally { await new Promise(resolve => server.close(resolve)); }
});

test('native service HWND saves the address and optional token with one action and no connection', {
  skip: !process.env.CX_NATIVE_ACCOUNT_WINDOW_EXE || process.env.CX_TEST_NATIVE_WINDOW !== '1',
  timeout: 120_000
}, async () => {
  let connections = 0;
  const server = http.createServer();
  server.on('connection', socket => { connections++; socket.destroy(); });
  server.listen(0, '127.0.0.1');
  await once(server, 'listening');
  const host = '127.0.0.1:' + server.address().port;
  try {
    for (const [scenario, dpi] of [
      ['unsigned', '144'], ['forget', '144'], ['no-token', '96'], ['website', '120'], ['website-local', '96'], ['website-invalid', '96'],
      ['save-address', '96'], ['save-same', '120'], ['accept', '144'], ['accept-local', '144'], ['replace', '96'], ['invalid', '192'],
      ['keyboard-token', '96'], ['keyboard-address', '144'], ['keyboard-both', '120'], ['keyboard-empty', '96'],
      ['escape', '120'], ['cancel', '96'], ['close', '144'], ['quit', '96']
    ]) {
      const result = await run(process.env.CX_NATIVE_ACCOUNT_WINDOW_EXE, {
        CX_ADAPTER_TEST_BASE: 'https://' + host, CX_ACCOUNT_TEST_LOCAL: 'http://' + host,
        CX_ACCOUNT_TEST_SCENARIO: scenario, CXPLUS_NATIVE_UI_DPI: dpi
      });
      assert.equal(result.code, 0, scenario + '/' + dpi + ': ' + result.stdout + result.stderr);
      assert.match(result.stdout, /NATIVE ACCOUNT WINDOW TESTS PASS/);
      assert.equal(connections, 0, scenario + ' must not open a socket');
    }
  } finally { await new Promise(resolve => server.close(resolve)); }
});
