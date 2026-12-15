import test from 'node:test';
import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { createHash, X509Certificate } from 'node:crypto';
import { once } from 'node:events';
import { existsSync } from 'node:fs';
import { appendFile, cp, readFile, writeFile } from 'node:fs/promises';
import { createServer as createHTTPServer } from 'node:http';
import { createServer } from 'node:https';
import { join, resolve } from 'node:path';
import puppeteer from 'puppeteer';
import { createTestDirectory } from './test-helpers/temp-directory.mjs';
import { diagnosticBrowserArgs } from './test-helpers/local-diagnostic-page.mjs';

// Build in the disposable profile's parent without touching either release
// directory. The real worker verifies the sender and private session locator.
for (const address of ['HTTPS', 'literal loopback HTTP']) test(
  'ordinary Windows extension uses only host settings and rechecks each status read over ' + address, { timeout: 60000 }, async t => {
  const local = address === 'literal loopback HTTP';
  const dir = createTestDirectory('native-settings'), ext = join(dir, 'dist');
  for (const file of ['src', 'icon', 'scripts/build', 'build.mjs', 'package.json', 'tsconfig.json']) {
    await cp(resolve(file), join(dir, file), { recursive: true });
  }
  // A fixed synthetic result is produced inside the disposable isolated-world
  // bundle. No web page or release bundle can provide a cache mutation.
  await appendFile(join(dir, 'src/projects/common.ts'), `
    document.addEventListener('owned-cache-write', () => {
      const apps = CommonProject.scripts.apps.methods.call({});
      apps.addQuestionCacheFromWorkResult([{ question: 'fixture-only-cache',
        searchInfos: [{ name: 'fixture', results: [['fixture-only-cache', 'owned answer', {}]] }] }]);
    });
    document.addEventListener('owned-cache-lookup', async () => {
      const apps = CommonProject.scripts.apps.methods.call({});
      const hit = await apps.searchAnswerInCaches('fixture-only-cache', async () => []);
      document.title = hit[0]?.results[0]?.answer === 'owned answer' ? 'owned-hit' : 'owned-miss';
    });
    document.addEventListener('owned-health-probe', async () => {
      const result = await testTikuAdapterConfig(getStoredTikuAdapterConfig());
      document.title = 'owned-health-' + result.state;
    });
  `);
  execFileSync(process.execPath, ['build.mjs'], { cwd: dir, windowsHide: true });
  // Match the Win32 preparation of its private, previously verified copy.
  const manifestFile = join(ext, 'manifest.json');
  const manifest = JSON.parse(await readFile(manifestFile));
  assert.equal(manifest.version_name, undefined);
  assert.deepEqual(manifest.permissions, ['storage', 'alarms', 'nativeMessaging']);
  await writeFile(manifestFile, JSON.stringify({ ...manifest, version_name: '普通 Windows 原生通道 v1' }));
  await appendFile(join(ext, 'extension-worker.js'), `
    globalThis.granted = true;
    globalThis.queries = 0;
    globalThis.prompts = 0;
    chrome.runtime.onMessage.addListener(m => {
      if (m?.kind === 'chaoxing-plus:deep-thinking') globalThis.prompts++;
    });
    globalThis.encryptedFile = '0'.repeat(64) + ':';
    globalThis.cacheWrites = 0;
    chrome.runtime.sendNativeMessage = async (name, input, respond) => {
      if (input.questionCacheV1) {
        const [id, revision, data] = input.questionCacheV1.split(':');
        if (!globalThis.granted || name !== 'org.cxplus.ordinary_' + id.replaceAll('-', '')) return respond({allowed:false});
        if (globalThis.encryptedFile.slice(0, 64) !== revision)
          return respond({ questionCacheV1: globalThis.encryptedFile });
        if (data) {
          const hash = await crypto.subtle.digest('SHA-256', new TextEncoder().encode(data));
          const next = [...new Uint8Array(hash)].map(x => x.toString(16).padStart(2, '0')).join('');
          globalThis.encryptedFile = next + ':' + data;
          globalThis.cacheWrites++;
        }
        return respond({ questionCacheV1: globalThis.encryptedFile.slice(0, 65) });
      }
      globalThis.queries++;
      respond({allowed: globalThis.granted && input.op === 'authorize'
        && name === 'org.cxplus.ordinary_' + input.instance.replaceAll('-', '')});
    };
  `);
  const windowsGit = join(process.env.ProgramFiles || 'C:\\Program Files', 'Git', 'usr', 'bin', 'openssl.exe');
  const openssl = process.platform === 'win32' && existsSync(windowsGit) ? windowsGit : 'openssl';
  const certPath = join(dir, 'cert.pem'), keyPath = join(dir, 'key.pem');
  execFileSync(openssl, ['req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1',
    '-subj', '/CN=fixture.chaoxing.com', '-addext', 'subjectAltName=DNS:fixture.chaoxing.com',
    '-keyout', keyPath, '-out', certPath], { stdio: 'ignore', windowsHide: true });
  const cert = await readFile(certPath), key = await readFile(keyPath);
  const pin = createHash('sha256').update(new X509Certificate(cert).publicKey.export({ type: 'spki', format: 'der' })).digest('base64');
  const token = 'tk_ordinary-owned-fixture', device = 'owned-host-device';
  const instance = 'f5339111-988f-48ad-af50-a832bcdf1121';
  const calls = [];
  let redirectProbe = false;
  const serve = (req, res) => {
    if (!req.socket.encrypted) {
      res.setHeader('Access-Control-Allow-Origin', pageBase);
      res.setHeader('Access-Control-Allow-Methods', 'GET');
      res.setHeader('Access-Control-Allow-Headers', 'Authorization, X-Client-Mode, X-Device-Id, X-Device-Instance');
      if (req.method === 'OPTIONS') return res.writeHead(204).end();
    }
    if (!req.url.startsWith('/api/')) return res.writeHead(200, { 'Content-Type': 'text/html' }).end('<!doctype html><title>Owned</title><main></main>');
    calls.push({ path: req.url.split('?')[0], token: req.headers.authorization === 'Bearer ' + token && req.headers['x-client-mode'] === 'native_browser',
      device: req.headers['x-device-id'] === device, instance: req.headers['x-device-instance'] === instance });
    if (redirectProbe && req.url === '/api/search/health') return res.writeHead(307, { Location: pageBase + '/api/redirected' }).end();
    res.writeHead(200, { 'Content-Type': 'application/json' }).end(JSON.stringify(req.url === '/api/search/health'
      ? { success:true, status:'succeeded', taskId:'fixture', statusUrl:'/api/search/status?taskId=fixture' }
      : { schemaVersion: 1, status: 'healthy', retained: 0 }));
  };
  const listener = createServer({ cert, key }, serve);
  listener.listen(0, '127.0.0.1');
  await once(listener, 'listening');
  t.after(async () => { listener.closeAllConnections(); await new Promise(resolve => listener.close(resolve)); });
  const pageBase = 'https://fixture.chaoxing.com:' + listener.address().port;
  let base = pageBase;
  if (local) {
    const api = createHTTPServer(serve);
    api.listen(0, '127.0.0.1');
    await once(api, 'listening');
    t.after(async () => { api.closeAllConnections(); await new Promise(resolve => api.close(resolve)); });
    base = 'http://127.0.0.1:' + api.address().port;
  }
  const browser = await puppeteer.launch({ headless: true, pipe: true, enableExtensions: true, executablePath: process.env.CX_BROWSER_EXECUTABLE,
    userDataDir: join(dir, 'profile'), args: [...diagnosticBrowserArgs.map(s => s.replace('MAP * ~NOTFOUND', 'MAP fixture.chaoxing.com 127.0.0.1, MAP * ~NOTFOUND')),
      '--load-extension=' + ext, '--ignore-certificate-errors-spki-list=' + pin] });
  t.after(() => browser.close());
  const target = await browser.waitForTarget(item => item.type() === 'service_worker' && item.url().endsWith('/extension-worker.js'));
  const worker = await target.worker();
  await worker.evaluate(async (base, token, device, instance) => {
    await chrome.storage.local.set({ 'common.settings.tiku-adapter.baseurl': base, 'common.settings.tiku-adapter.key': token,
      'common.settings.device-id': device, 'common.settings.device-instance': instance, 'cx.new.study.deepThinking': true });
    await chrome.storage.session.set({ 'cxplus.ordinary.native.v1': { instance, hostName: 'org.cxplus.ordinary_' + instance.replaceAll('-', '') } });
  }, local ? base + '/adapter-service/' : base, token, device, instance);
  const page = await browser.newPage();
  await page.goto(pageBase + '/owned');
  const status = '[data-cx-panel-tab="status"]';
  const study = '[data-cx-panel-tab="study"]';
  await page.waitForSelector(status + ':enabled', { timeout: 9000 });
  await page.click(study);
  await page.waitForFunction(() => document.querySelector('[data-cx-deep-thinking-toggle]:disabled')?.textContent.includes('由 Windows 客户端管理'),
    { timeout: 4000 });
  assert.equal(await page.$eval('[data-cx-deep-thinking-toggle]', el => el.getAttribute('aria-pressed')), 'true');
  assert.equal(await page.evaluate((token, device) => {
    const text = document.documentElement.outerHTML + JSON.stringify(localStorage);
    return text.includes(token) || text.includes(device) || !!globalThis.__CXPLUS_PRIVATE_SETTINGS__;
  }, token, device), false);
  await page.evaluate(() => document.dispatchEvent(new CustomEvent('chaoxing-plus:shared-store-sync', { detail: {
    'common.settings.tiku-adapter.key': 'tk_spoof', 'common.settings.tiku-adapter.baseurl': 'https://other.invalid',
    'common.settings.device-id': 'spoof', 'cx.new.study.deepThinking': false
  } })));
  await t.test('cache survives a fresh profile and clearing retires earlier memory hits', {timeout: 35000}, async () => {
    const cacheTab = '[data-cx-panel-tab="cache"]';
    await page.click(cacheTab);
    await page.evaluate(() => {
      const fake = { 'common.apps.question-caches': [{title:'stale', answer:'wrong'}] };
      for (const type of ['chaoxing-plus:shared-store-sync', 'chaoxing-plus:shared-store-hydrate'])
        document.dispatchEvent(new CustomEvent(type, { detail: fake }));
      document.dispatchEvent(new Event('owned-cache-write'));
    });
    await page.waitForFunction(() => document.body.innerText.includes('fixture-only-cache'), { timeout: 7000 });
    await page.evaluate(() => document.dispatchEvent(new Event('owned-cache-lookup')));
    await page.waitForFunction(() => document.title === 'owned-hit', { timeout: 5000 });
    const file = await worker.evaluate(() => globalThis.encryptedFile);
    assert.ok(file.length > 100 && !file.includes('owned answer') && !file.includes(token));
    assert.equal(await page.evaluate(() => localStorage.getItem('common.apps.question-caches')), null);
    assert.equal(await worker.evaluate(async () => Object.hasOwn(await chrome.storage.local.get(null), 'common.apps.question-caches')), false);
    const other = await puppeteer.launch({ headless: true, pipe: true, enableExtensions: true, executablePath: process.env.CX_BROWSER_EXECUTABLE,
      userDataDir: join(dir, 'other-profile'), args: [...diagnosticBrowserArgs.map(s => s.replace('MAP * ~NOTFOUND', 'MAP fixture.chaoxing.com 127.0.0.1, MAP * ~NOTFOUND')),
        '--load-extension=' + ext, '--ignore-certificate-errors-spki-list=' + pin] });
    try {
      const w = await (await other.waitForTarget(t => t.type() === 'service_worker' && t.url().endsWith('/extension-worker.js'))).worker();
      // Only the encrypted native file crosses between profiles, never browser
      // storage, cache rows, or the previous session's authorization reply.
      await w.evaluate(async (base, token, device, file) => {
        const instance = crypto.randomUUID();
        globalThis.encryptedFile = file;
        await chrome.storage.session.set({ 'cxplus.ordinary.native.v1': { instance, hostName: 'org.cxplus.ordinary_' + instance.replaceAll('-', '') } });
        await chrome.storage.local.set({ 'common.settings.tiku-adapter.baseurl': base, 'common.settings.tiku-adapter.key': token,
          'common.settings.device-id': device, 'common.settings.device-instance': instance });
      }, local ? base + '/api/' : base, token, device, file);
      const second = await other.newPage();
      await second.goto(pageBase + '/owned');
      await second.waitForSelector(cacheTab + ':enabled', {timeout:7000});
      await second.click(cacheTab);
      await second.waitForFunction(() => document.body.innerText.includes('fixture-only-cache'), { timeout: 7000 });
      assert.equal(await second.evaluate(() => document.body.innerText.includes('wrong')), false);
      await second.evaluate(() => document.dispatchEvent(new Event('owned-cache-lookup')));
      await second.waitForFunction(() => document.title === 'owned-hit', { timeout: 5000 });
      const button = await second.evaluateHandle(() => [...document.querySelectorAll('button')].find(b => b.innerText === '清空缓存' && b.offsetWidth));
      await button.asElement().click();
      await w.evaluate(async () => {
        for (let i=0; !globalThis.cacheWrites && i<70; i++) await new Promise(r=>setTimeout(r,50));
        if (!globalThis.cacheWrites) throw Error('cache clear was not committed');
      });
      await worker.evaluate(snapshot => { globalThis.encryptedFile = snapshot; }, await w.evaluate(() => globalThis.encryptedFile));
      await page.evaluate(() => document.dispatchEvent(new Event('owned-cache-lookup')));
      await page.waitForFunction(() => document.title === 'owned-miss', {timeout:5000});
      assert.equal(await page.evaluate(() => document.body.innerText.includes('fixture-only-cache')), false);
      assert.deepEqual(calls, [], 'local cache operations did not contact the provider');
    } finally { await other.close(); }
  });
  const initial = await worker.evaluate(() => globalThis.queries);
  const probe = async state => {
    await page.evaluate(() => document.dispatchEvent(new Event('owned-health-probe')));
    await page.waitForFunction(expected => document.title === 'owned-health-' + expected, { timeout: 5000 }, state);
  };
  await probe('ok');
  assert.deepEqual(calls.splice(0), [{ path: '/api/search/health', token: true, device: true, instance: true }]);
  if (local) {
    redirectProbe = true;
    await probe('server-error');
    assert.deepEqual(calls.splice(0).map(call => call.path), ['/api/search/health'], 'a redirect must not transfer device headers');
    redirectProbe = false;
  }
  await page.click(status);
  await page.waitForSelector('[data-cx-status-kind="empty"]', { timeout: 5500 });
  assert.deepEqual(calls, ['/api/service-status/summary', '/api/service-status/series'].map(path => ({ path, token: true, device: true, instance: true })));
  assert.ok(await worker.evaluate(() => globalThis.queries) >= initial + (local ? 4 : 3));
  assert.equal(await worker.evaluate(() => globalThis.prompts), 0);
  await worker.evaluate(() => { globalThis.granted = false; });
  await page.click('[data-cx-panel-tab="overview"]');
  await page.click(status);
  await page.waitForSelector(status + ':disabled', { timeout: 5000 });
  assert.equal(await page.$('[data-cx-status-kind], details[data-cx-panel-settings]'), null);
  assert.equal(calls.length, 2);
  const background = await browser.newPage();
  await worker.evaluate(() => { globalThis.granted = true; });
  await page.bringToFront();
  await page.waitForSelector(status + ':enabled', { timeout: 5000 });
  await worker.evaluate(async (base, token) => {
    await chrome.storage.session.remove('cxplus.ordinary.native.v1');
    await chrome.storage.local.set({ 'agreement.approved-provider.v1': { base, rawBase: base, key: token } });
  }, base, token);
  await page.reload();
  await page.waitForSelector(status + ':disabled', { timeout: 5000 });
  assert.equal(calls.length, 2, 'a browser provider binding cannot replace a missing native session');
  await worker.evaluate(async instance => {
    await chrome.storage.local.remove('agreement.approved-provider.v1');
    await chrome.storage.session.set({ 'cxplus.ordinary.native.v1': { instance, hostName: 'org.cxplus.ordinary_' + instance.replaceAll('-', '') } });
  }, instance);
  await background.bringToFront();
  await page.bringToFront();
  await page.waitForSelector(status + ':enabled', { timeout: 5000 });
  await worker.evaluate(next => chrome.storage.local.set({ 'common.settings.tiku-adapter.baseurl': next }),
    local ? 'http://127.0.0.1:' + listener.address().port : 'https://other.invalid');
  await page.waitForSelector(status + ':disabled', { timeout: 5000 });
  assert.equal(calls.length, 2, 'a changed local origin cannot inherit the session');
  await page.reload();
  await page.waitForSelector(status, { timeout: 5000 });
  assert.equal(await page.$eval(status, el => el.disabled), true,
    'a fresh document cannot inherit the old host grant at a different provider');
  assert.equal(await worker.evaluate(async () => Object.hasOwn(await chrome.storage.local.get(null), 'agreement.approved-provider.v1')), false);
});
