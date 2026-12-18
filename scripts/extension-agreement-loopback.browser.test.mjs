import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { once } from 'node:events';
import { cp, writeFile } from 'node:fs/promises';
import { createServer } from 'node:http';
import { join, resolve } from 'node:path';
import test from 'node:test';
import puppeteer from 'puppeteer';
import { createTestDirectory } from './test-helpers/temp-directory.mjs';

const token = 'owned-loopback-fixture';
const deviceId = '7075530c-7398-40eb-b5b1-9f1ce331f762';
const deviceCredential = 'agd_' + 'a'.repeat(43);
const version = 'v-local-fixture';
const publishedAt = '2026-12-01T00:00:00Z';
const body = '本机用户协议演练；仅限合成测试。\n'.repeat(150);
const sha = value => createHash('sha256').update(value).digest('hex');
const content_hash = sha(body);
const sourceKey = 'common.settings.tiku-adapter.baseurl';
const tokenKey = 'common.settings.tiku-adapter.key';
const viewKey = 'agreement.view.v1';
const wait = { timeout: 12000, polling: 100 };
const click = (page, name) => page.click('pierce/.' + name);
async function waitText(page, name, text) {
  await page.waitForFunction((cls, expected) => (document.querySelector('#cx-plus-agreement')?.shadowRoot ?? document)
    .querySelector('.' + cls)?.textContent.includes(expected), wait, name, text);
}

for (const host of ['127.0.0.1', '::1']) {
test('built MV3: private HTTP requires deliberate source confirmation before consent, diagnostics or device admission on ' + host,
  { timeout: 60000 }, async t => {
    const root = createTestDirectory('loopback-agreement');
    const extension = join(root, 'extension');
    let browser, base, accepted = false, epoch = 0, observedDecisionAt, writtenDecisionAt;
    const paths = [], privateCalls = [], rejectedProxyPaths = [], errors = [];
    const state = () => ({ version, content_hash, deviceId, epoch, accepted });
    const status = () => ({ version, content_hash, deviceId, needsAcceptance: !accepted });
    const server = createServer(async (req, res) => {
      // Chromium uses this fixture as a non-loopback forward proxy, too;
      // a broken validator cannot contact real external or LAN addresses.
      if (!req.url.startsWith('/')) {
        if (req.url.startsWith('http://192.168.42.42:') || req.url.startsWith('http://[fd12::42]:')) {
          privateCalls.push({ path: new URL(req.url).pathname, credential: !!req.headers.authorization || !!req.headers['x-agreement-device'] });
        }
        if (/^http:\/\/(?:denied\.fixture\.invalid|192\.0\.2\.17):/.test(req.url)) rejectedProxyPaths.push(req.url);
        res.writeHead(403).end();
        return;
      }
      const url = new URL(req.url, base);
      const path = url.pathname;
      paths.push(req.method + ' ' + path);
      res.setHeader('Access-Control-Allow-Origin', '*');
      res.setHeader('Access-Control-Allow-Methods', 'GET, POST, OPTIONS');
      res.setHeader('Access-Control-Allow-Headers', 'Authorization, Content-Type, X-Client-Mode, X-Agreement-Device, X-Device-Id, X-Device-Instance');
      if (req.method === 'OPTIONS') return res.writeHead(204).end();
      const reply = (value, code = 200) => res.writeHead(code, {
        'Content-Type': 'application/json', 'Cache-Control': 'no-store'
      }).end(JSON.stringify(value));
      try {
        assert.equal(req.headers['x-client-mode'], 'extension');
        if (path === '/api/agreements/devices' && req.method === 'POST') {
          assert.equal(req.headers.authorization, undefined);
          return reply({ deviceId, deviceCredential }, 201);
        }
        assert.equal(req.headers.authorization, 'Bearer ' + token);
        if (path === '/api/user/device-admission' && req.method === 'POST') {
          assert.equal(req.headers['x-agreement-device'], deviceCredential);
          assert.ok(accepted, 'ordinary admission requires current consent');
          let raw = '';
          for await (const part of req) raw += part;
          const input = JSON.parse(raw);
          assert.match(input.deviceId, /^[a-f0-9-]{36}$/);
          return reply({ admitted: true, deviceId: input.deviceId });
        }
        if (path === '/api/search/health' && req.method === 'GET') {
          assert.equal(req.headers['x-agreement-device'], undefined);
          return reply({ success: true, status: 'succeeded', taskId: 'owned-probe', statusUrl: '/api/search/status' });
        }
        assert.equal(req.headers['x-agreement-device'], deviceCredential);
        if (path === '/api/extension-logs/receipt-policy' && req.method === 'GET') {
          assert.ok(accepted);
          return reply({enabled:true,transport:'receipt-v1'});
        }
        if (path === '/api/agreements/status' && req.method === 'GET') return reply(status());
        if (path === '/api/agreements/current' && req.method === 'GET') {
          assert.equal(url.searchParams.get('version'), version);
          return reply({ ...status(), type: 'user_agreement', summary: '本机协议演练', body, publishedAt });
        }
        if (path === '/api/agreements/decisions' && req.method === 'GET') {
          observedDecisionAt ??= performance.now();
          return reply(state());
        }
        if (path === '/api/agreements/decisions' && req.method === 'POST') {
          let raw = '';
          for await (const part of req) raw += part;
          const input = JSON.parse(raw);
          assert.deepEqual(Object.keys(input).sort(), ['action', 'content_hash', 'epoch', 'request_id', 'version']);
          assert.deepEqual([input.action, input.version, input.content_hash, input.epoch], ['accept', version, content_hash, epoch]);
          assert.match(input.request_id, /^[a-f0-9-]{36}$/);
          writtenDecisionAt = performance.now();
          accepted = true;
          epoch++;
          return reply({ ...state(), request_id: input.request_id, decidedAt: publishedAt });
        }
        return reply({}, 404);
      } catch (error) {
        errors.push(error);
        if (!res.headersSent) reply({}, 400);
      }
    });
    server.on('connect', (_request, socket) => socket.destroy());
    t.after(async () => {
      try { await browser?.close(); }
      finally {
        if (server.listening) {
          server.closeAllConnections();
          await new Promise((resolve, reject) => server.close(error => error ? reject(error) : resolve()));
        }
      }
    });
    server.listen(0, host);
    await once(server, 'listening');
    const { port } = server.address();
    base = 'http://' + (host === '::1' ? '[::1]' : host) + ':' + port;
    await cp(resolve('dist'), extension, { recursive: true });
    await writeFile(join(extension, 'extension-agreement-config.js'), 'export const defaultBase = ' + JSON.stringify(base) + ';\n');
    browser = await puppeteer.launch({
      executablePath: process.env.CX_BROWSER_EXECUTABLE, headless: true, pipe: true, enableExtensions: true,
      userDataDir: join(root, 'profile'),
      args: ['--no-sandbox', '--disable-background-networking', '--disable-component-update',
        '--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1, EXCLUDE ::1',
        '--proxy-server=' + base, '--load-extension=' + extension]
    });
    const worker = await browser.waitForTarget(target => target.type() === 'service_worker' &&
      /^chrome-extension:\/\/[a-p]{32}\/extension-worker\.js$/.test(target.url()), { timeout: 15000 });
    const readerURL = new URL('extension-agreement.html', worker.url()).href;
    const settings = await browser.newPage();
    await settings.goto(new URL('extension-tiku-settings.html', readerURL).href);
    await settings.waitForSelector('.source-save:enabled', { visible: true, timeout: wait.timeout });
    assert.equal(browser.targets().some(target => target.type() === 'page' && target.url() === readerURL), false,
      'an unconfirmed loopback source must not open an onboarding tab');
    const page = await browser.newPage();
    await page.goto(readerURL);
    await settings.bringToFront();
    assert.equal(await page.$('pierce/.source-save'), null);
    const refresh = () => page.evaluate(() => chrome.runtime.sendMessage({
      kind: 'chaoxing-plus:agreement', operation: 'refresh', online: true
    }));
    assert.equal((await refresh()).phase, 'source-unconfirmed', 'even the bundled HTTP source requires a local confirmation');
    await page.evaluate(({ sourceKey, tokenKey, base, token }) => chrome.storage.local.set({ [sourceKey]: base, [tokenKey]: token }),
      { sourceKey, tokenKey, base, token });
    assert.equal((await refresh()).phase, 'source-unconfirmed', 'raw storage is not a user confirmation');
    assert.deepEqual(paths, [], 'no loopback request before explicit source confirmation');

    const save = async (url, key) => {
      await settings.$eval('.source-base', (input, value) => { input.value = value; }, url);
      await settings.$eval('.source-key', (input, value) => { input.value = value; }, key);
      await settings.click('.source-save');
    };
    for (const denied of ['http://denied.fixture.invalid:' + port, 'http://192.0.2.17:' + port]) {
      await save(denied, token);
      await waitText(settings, 'source-status', 'HTTPS');
      assert.deepEqual(await page.evaluate(key => chrome.storage.local.get(key), sourceKey), { [sourceKey]: base });
      assert.deepEqual(paths, []);
      assert.deepEqual(rejectedProxyPaths, [], 'a denied URL must not receive even a network preflight');
    }
    const lan = (host === '::1' ? 'http://[fd12::42]:' : 'http://192.168.42.42:') + port;
    await save(lan, 'tk_private_synthetic');
    await waitText(settings,'source-status','HTTP 不加密');
    assert.deepEqual(privateCalls,[]);
    assert.equal(await settings.$eval('.source-save', button => button.textContent),'确认风险并保存');
    await settings.click('.source-cancel');
    assert.deepEqual(privateCalls,[]);
    await save(base, token);
    await waitText(settings, 'source-status', '题库地址已确认');
    await page.bringToFront();
    await waitText(page, 'status', '完整阅读并同意');
    assert.equal(paths.filter(path => path === 'POST /api/agreements/devices').length, 1);
    assert.ok(paths.includes('GET /api/agreements/status'));
    assert.ok(paths.includes('GET /api/agreements/current'));
    assert.equal(await page.$eval('pierce/.accept', button => button.disabled), true);
    assert.equal(accepted, false);

    const reader = await page.$('pierce/.body');
    assert.ok(await reader.evaluate(node => node.scrollHeight > node.clientHeight), 'exercise a truly scrollable agreement');
    await reader.hover();
    await page.mouse.wheel({ deltaY: 20000 });
    await page.waitForFunction(() => document.querySelector('#cx-plus-agreement')?.shadowRoot
      ?.querySelector('.accept')?.disabled === false, wait);
    assert.equal(accepted, false, 'scrolling and waiting alone cannot sign');
    await click(page, 'accept');
    await waitText(page, 'status', '服务端已确认同意当前版本');
    assert.equal(epoch, 1);
    assert.ok(writtenDecisionAt - observedDecisionAt >= 5000, 'signed only after at least five seconds from the live read');
    assert.ok(paths.lastIndexOf('GET /api/agreements/status') > paths.indexOf('POST /api/agreements/decisions'),
      'accepted is published after re-reading the provider');
    assert.equal((await page.evaluate(key => chrome.storage.local.get(key), viewKey))[viewKey].phase, 'accepted');
    await settings.bringToFront();
    await settings.click('.source-probe');
    await waitText(settings, 'source-status', '访问令牌有效');

    const admission = await page.evaluate(({ base, keyHash }) => chrome.runtime.sendMessage({
      kind: 'chaoxing-plus:agreement', operation: 'admit-device', base, keyHash
    }), { base, keyHash: sha(token) });
    assert.ok(admission?.deviceId, 'ordinary loopback receipt authorizes the normal business device path');
    const popup = await browser.newPage();
    await popup.goto(new URL('popup.html', readerURL).href);
    assert.equal((await popup.evaluate(() => chrome.runtime.sendMessage({
      kind: 'chaoxing-plus:extension-diagnostics', op: 'inspect'
    }))).state, 'enabled', 'a signed private source can read the diagnostic policy');
    assert.ok(paths.includes('GET /api/extension-logs/receipt-policy'));
    assert.ok(!paths.some(path => path.includes('/api/extension-logs/status')), 'the production D04 pin is unchanged');
    await settings.bringToFront();
    await save(lan, 'tk_private_synthetic');
    await waitText(settings,'source-status','HTTP 不加密');
    assert.deepEqual(privateCalls, []);
    await settings.click('.source-save');
    await waitText(settings,'source-status','题库地址已确认');
    assert.ok(privateCalls.length > 0 && privateCalls.every(call => call.path === '/api/agreements/devices' && !call.credential),
      'only explicit confirmation lets a new, unrelated provider enroll an anonymous installation');
    assert.deepEqual(rejectedProxyPaths, []);
    assert.deepEqual(errors, []);
  });
}
