import test from 'node:test';
import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { createHash, X509Certificate } from 'node:crypto';
import { once } from 'node:events';
import { existsSync } from 'node:fs';
import { appendFile, cp, readFile } from 'node:fs/promises';
import { createServer } from 'node:https';
import { join, resolve } from 'node:path';
import puppeteer from 'puppeteer';
import { createTestDirectory } from './test-helpers/temp-directory.mjs';
import { diagnosticBrowserArgs } from './test-helpers/local-diagnostic-page.mjs';

// Build in the disposable profile's parent without touching either release
// directory. The real worker verifies the sender and private session locator.
test('ordinary Windows extension uses only host settings and rechecks each status read', { timeout: 60000 }, async t => {
  const dir = createTestDirectory('native-settings'), ext = join(dir, 'dist-native-ordinary');
  for (const file of ['src', 'icon', 'scripts/build', 'build.mjs', 'package.json', 'tsconfig.json']) {
    await cp(resolve(file), join(dir, file), { recursive: true });
  }
  execFileSync(process.execPath, ['build.mjs', '--ordinary-native'], { cwd: dir, windowsHide: true });
  await appendFile(join(ext, 'extension-worker.js'), `
    globalThis.granted = true;
    globalThis.queries = 0;
    globalThis.prompts = 0;
    chrome.runtime.onMessage.addListener(m => {
      if (m?.kind === 'chaoxing-plus:deep-thinking') globalThis.prompts++;
    });
    chrome.runtime.sendNativeMessage = (name, input, respond) => {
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
  const listener = createServer({ cert, key }, (req, res) => {
    if (!req.url.startsWith('/api/')) return res.writeHead(200, { 'Content-Type': 'text/html' }).end('<!doctype html><title>Owned</title><main></main>');
    calls.push({ path: req.url.split('?')[0], token: req.headers.authorization === 'Bearer ' + token,
      device: req.headers['x-device-id'] === device, instance: req.headers['x-device-instance'] === instance });
    res.writeHead(200, { 'Content-Type': 'application/json' }).end(JSON.stringify({ schemaVersion: 1, status: 'healthy', retained: 0 }));
  });
  listener.listen(0, '127.0.0.1');
  await once(listener, 'listening');
  t.after(async () => { listener.closeAllConnections(); await new Promise(resolve => listener.close(resolve)); });
  const base = 'https://fixture.chaoxing.com:' + listener.address().port;
  const browser = await puppeteer.launch({ headless: true, pipe: true, enableExtensions: true, executablePath: process.env.CX_BROWSER_EXECUTABLE,
    userDataDir: join(dir, 'profile'), args: [...diagnosticBrowserArgs.map(s => s.replace('MAP * ~NOTFOUND', 'MAP fixture.chaoxing.com 127.0.0.1, MAP * ~NOTFOUND')),
      '--load-extension=' + ext, '--ignore-certificate-errors-spki-list=' + pin] });
  t.after(() => browser.close());
  const target = await browser.waitForTarget(item => item.type() === 'service_worker' && item.url().endsWith('/extension-worker.js'));
  const worker = await target.worker();
  await worker.evaluate(async (base, token, device, instance) => {
    await chrome.storage.session.set({ 'cxplus.ordinary.native.v1': { instance, hostName: 'org.cxplus.ordinary_' + instance.replaceAll('-', '') } });
    await chrome.storage.local.set({ 'common.settings.tiku-adapter.baseurl': base, 'common.settings.tiku-adapter.key': token,
      'common.settings.device-id': device, 'common.settings.device-instance': instance, 'cx.new.study.deepThinking': true });
  }, base, token, device, instance);
  const page = await browser.newPage();
  await page.goto(base + '/owned');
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
  const initial = await worker.evaluate(() => globalThis.queries);
  await page.click(status);
  await page.waitForSelector('[data-cx-status-kind="empty"]', { timeout: 5500 });
  assert.deepEqual(calls, ['/api/service-status/summary', '/api/service-status/series'].map(path => ({ path, token: true, device: true, instance: true })));
  assert.ok(await worker.evaluate(() => globalThis.queries) >= initial + 2);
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
  await worker.evaluate(() => chrome.storage.local.set({ 'common.settings.tiku-adapter.baseurl': 'https://other.invalid' }));
  await page.waitForSelector(status + ':disabled', { timeout: 5000 });
  assert.equal(calls.length, 2, 'a changed local origin cannot inherit the session');
  assert.equal(await worker.evaluate(async () => Object.hasOwn(await chrome.storage.local.get(null), 'agreement.approved-provider.v1')), false);
});
