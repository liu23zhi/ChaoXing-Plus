import test from 'node:test';
import assert from 'node:assert/strict';
import { createHash, X509Certificate } from 'node:crypto';
import { execFileSync } from 'node:child_process';
import { once } from 'node:events';
import { existsSync } from 'node:fs';
import { cp, readFile, writeFile } from 'node:fs/promises';
import { createServer } from 'node:https';
import { join, resolve } from 'node:path';
import { setTimeout as sleep } from 'node:timers/promises';
import puppeteer from 'puppeteer';
import { diagnosticBrowserArgs } from './test-helpers/local-diagnostic-page.mjs';
import { createTestDirectory } from './test-helpers/temp-directory.mjs';

const hostURL = 'https://fixture.chaoxing.com/owned-deep-thinking';
const guidePath = 'extension-deep-thinking-settings.html';
const agreementKey = 'agreement.view.v1';
const keys = ['deepThinkingEnabled', 'hasPromptedDeepThinking', 'cx.new.study.deepThinking'];
const deviceId = '7075530c-7398-40eb-b5b1-9f1ce331f762';
const credential = 'agd_' + 'a'.repeat(43);
const body = '此协议仅用于本机深度思考弹窗回归。';
const checksum = createHash('sha256').update(body).digest('hex');

async function eventually(check, label) {
  for (let index = 0; index < 120; index++) {
    if (await check()) return;
    await sleep(50);
  }
  assert.fail(label);
}

async function measure(page, width, height) {
  await page.setViewport({ width, height });
  const metrics = await page.evaluate(() => {
    const box = element => {
      const r = element.getBoundingClientRect();
      return { left: r.left, right: r.right, width: r.width };
    };
    return {
      width: innerWidth,
      rootFont: getComputedStyle(document.documentElement).fontSize,
      popup: box(document.querySelector('.swal2-popup')),
      buttons: [...document.querySelectorAll('.swal2-confirm, .swal2-deny, .swal2-close')].map(box),
      scrollWidth: document.documentElement.scrollWidth,
    };
  });
  assert.equal(metrics.width, width);
  assert.equal(metrics.rootFont, '16px', 'site root font cannot propagate into this extension window');
  assert.ok(metrics.scrollWidth <= width);
  assert.equal(metrics.buttons.length, 3);
  for (const rect of [metrics.popup, ...metrics.buttons]) {
    assert.ok(rect.width > 0 && rect.left >= 0 && rect.right <= width + 0.5, JSON.stringify(metrics));
  }
  return metrics;
}

test('packaged MV3 opens a trusted, narrow Swal choice after agreement; only explicit choices save', { timeout: 60_000 }, async t => {
  const scratch = createTestDirectory('deep-thinking-layout');
  const extension = join(scratch, 'extension');
  await cp(resolve('dist'), extension, { recursive: true });
  await writeFile(join(extension, 'test-deep-thinking-control.html'), '<!doctype html><title>Owned test control</title>');
  const key = join(scratch, 'tls.key'), cert = join(scratch, 'tls.crt');
  const windowsGit = join(process.env.ProgramFiles || 'C:\\Program Files', 'Git', 'usr', 'bin', 'openssl.exe');
  const openssl = process.platform === 'win32' && existsSync(windowsGit) ? windowsGit : 'openssl';
  execFileSync(openssl, ['req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1',
    '-subj', '/CN=owned-deep-thinking-loopback', '-addext', 'subjectAltName=IP:127.0.0.1',
    '-keyout', key, '-out', cert], { stdio: 'ignore', windowsHide: true });
  const [tlsKey, tlsCert] = await Promise.all([readFile(key), readFile(cert)]);
  const spki = createHash('sha256').update(new X509Certificate(tlsCert).publicKey.export({ format: 'der', type: 'spki' })).digest('base64');
  let accepted = false;
  const server = createServer({ key: tlsKey, cert: tlsCert }, (req, res) => {
    res.setHeader('Access-Control-Allow-Origin', '*');
    res.setHeader('Access-Control-Allow-Headers', 'Content-Type, X-Agreement-Device');
    res.setHeader('Access-Control-Allow-Methods', 'GET, POST, OPTIONS');
    if (req.method === 'OPTIONS') return res.writeHead(204).end();
    const route = new URL(req.url, 'https://127.0.0.1').pathname;
    const reply = (code, data) => res.writeHead(code, { 'Content-Type': 'application/json' }).end(JSON.stringify(data));
    if (route === '/api/agreements/devices' && req.method === 'POST') {
      return reply(201, { deviceId, deviceCredential: credential });
    }
    if (req.headers['x-agreement-device'] !== credential) return reply(401, {});
    const record = { deviceId, version: 'v1', content_hash: checksum, needsAcceptance: !accepted };
    if (route === '/api/agreements/status') return reply(200, record);
    if (route === '/api/agreements/current') {
      return reply(200, { ...record, type: 'user_agreement', body, summary: '测试协议', publishedAt: '2026-11-01T00:00:00Z' });
    }
    return reply(404, {});
  });
  server.listen(0, '127.0.0.1');
  let browser;
  t.after(async () => {
    try { await browser?.close(); } finally {
      server.closeAllConnections();
      await new Promise(done => server.close(done));
    }
  });
  await once(server, 'listening');
  // Only the agreement service destination differs from the real build.
  const base = 'https://127.0.0.1:' + server.address().port;
  await writeFile(join(extension, 'extension-agreement-config.js'), 'export const defaultBase = ' + JSON.stringify(base) + ';\n');
  browser = await puppeteer.launch({
    headless: true, pipe: true, executablePath: process.env.CX_BROWSER_EXECUTABLE,
    userDataDir: join(scratch, 'profile'), enableExtensions: [extension],
    args: [...diagnosticBrowserArgs, '--ignore-certificate-errors-spki-list=' + spki,
      ...(process.platform === 'linux' ? ['--no-sandbox'] : [])],
  });
  const worker = await browser.waitForTarget(target => target.type() === 'service_worker'
    && /^chrome-extension:\/\/[a-p]{32}\/extension-worker\.js$/.test(target.url()), { timeout: 12000 });
  const popupURL = new URL(guidePath, worker.url()).href;
  const control = await browser.newPage();
  await control.goto(new URL('test-deep-thinking-control.html', worker.url()).href);
  const saved = () => control.evaluate(keys => chrome.storage.local.get(keys), keys);
  const phase = () => control.evaluate(key => chrome.storage.local.get(key).then(s => s[key]?.phase), agreementKey);
  const popupTargets = () => browser.targets().filter(target => target.type() === 'page' && target.url() === popupURL);

  const host = await browser.newPage();
  host.on('pageerror', error => t.diagnostic('Owned host page error: ' + error.message));
  await host.setRequestInterception(true);
  host.on('request', request => {
    if (request.isNavigationRequest() && request.url() === hostURL) {
      void request.respond({ status: 200, contentType: 'text/html', body: '<!doctype html><meta charset="utf-8">'
        + '<style>html{font-size:100px}body{min-width:720px}</style><title>Owned fixture</title><main>Local page</main>' }).catch(() => {});
    } else if (request.url().startsWith(new URL('/', worker.url()).href)) {
      void request.continue().catch(() => {});
    } else {
      void request.abort().catch(() => {});
    }
  });
  await host.bringToFront();
  await host.goto(hostURL);
  await eventually(async () => await phase() === 'pending', 'owned agreement never reached pending');
  await host.waitForFunction(() => document.querySelector('#cx-plus-agreement')?.shadowRoot?.querySelector('.body')?.textContent.includes('本机深度思考'), { timeout: 12000 });
  assert.equal(popupTargets().length, 0, 'pending agreement must not open the guide');
  assert.deepEqual(await saved(), {});

  async function openGuide() {
    const target = browser.waitForTarget(current => current.type() === 'page' && current.url() === popupURL, { timeout: 9000 });
    const navigate = async () => {
      await host.bringToFront();
      await host.reload();
    };
    const [opened] = await Promise.all([target, navigate()]).catch(async error => {
      const surface = await host.evaluate(() => ({
        visibility: document.visibilityState,
        inPageGuide: Boolean(document.querySelector('#cx-deep-thinking-guide')),
        panel: Boolean(document.querySelector('#panel-common-work-results')),
        injected: document.documentElement.getAttribute('data-cx-plus-injected'),
      }));
      throw Error('Expected an extension-owned choice after reload; agreement=' + await phase()
        + ', host=' + JSON.stringify(surface), { cause: error });
    });
    const guide = await opened.page();
    await guide.bringToFront();
    await guide.waitForSelector('.swal2-popup', { visible: true, timeout: 9000 });
    return guide;
  }
  async function inputThatMayClose(action) {
    // Chromium can destroy the popup before acknowledging the final key/mouse event.
    try { await action(); } catch (error) {
      if (!/Target closed/.test(error.message)) throw error;
    }
  }
  async function closeAfterDismissal(guide) {
    await eventually(() => guide.isClosed(), 'the owned popup window did not close');
  }
  accepted = true; // Incoming server state, not a local agreement flag or a saved preference.
  let guide = await openGuide();
  assert.equal(await phase(), 'accepted');
  assert.deepEqual(await guide.evaluate(async () => ({
    protocol: location.protocol, top: window === window.top, noOpener: window.opener === null,
    type: (await chrome.windows.get((await chrome.tabs.getCurrent()).windowId)).type,
    notExposed: !chrome.runtime.getManifest().web_accessible_resources.some(item =>
      item.resources.some(resource => resource === 'extension-deep-thinking-settings.html' || resource.includes('*'))),
  })), { protocol: 'chrome-extension:', top: true, noOpener: true, type: 'popup', notExposed: true });
  assert.equal(await host.evaluate(() => getComputedStyle(document.documentElement).fontSize), '100px');
  assert.equal(await host.$('#cx-deep-thinking-guide, .swal2-popup'), null);
  assert.match(await guide.$eval('.swal2-html-container', el => el.textContent), /费用也可能更高/u);
  assert.deepEqual(await guide.$$eval('.swal2-confirm, .swal2-deny', buttons => buttons.map(button => button.textContent.trim())),
    ['立即开启', '暂不开启']);
  await measure(guide, 560, 500);
  await measure(guide, 320, 480);
  await guide.evaluate(() => {
    document.querySelector('.swal2-confirm').click();
    document.querySelector('.swal2-deny').click();
  });
  assert.ok(await guide.$('.swal2-popup'), 'synthetic clicks must not close or confirm Swal');
  assert.deepEqual(await saved(), {});
  await inputThatMayClose(() => guide.keyboard.press('Escape'));
  await closeAfterDismissal(guide);
  assert.deepEqual(await saved(), {}, 'Escape is not a choice');

  guide = await openGuide();
  await inputThatMayClose(() => guide.click('.swal2-close'));
  await closeAfterDismissal(guide);
  assert.deepEqual(await saved(), {}, 'X is not a choice');

  guide = await openGuide();
  await inputThatMayClose(() => guide.click('.swal2-deny'));
  const preference = value => Object.fromEntries(keys.map((key, index) => [key, index === 1 ? true : value]));
  await eventually(async () => (await saved()).hasPromptedDeepThinking === true, 'explicit deny never reached storage');
  assert.deepEqual(await saved(), preference(false));
  await closeAfterDismissal(guide);
  await host.reload();
  await host.waitForFunction(() => document.querySelector('#panel-common-work-results [data-cx-deep-thinking-toggle]')
    ?.getAttribute('aria-pressed') === 'false', { timeout: 9000 });
  assert.equal(popupTargets().length, 0, 'an explicit choice must suppress automatic prompting');

  await control.evaluate(keys => chrome.storage.local.remove(keys), keys);
  guide = await openGuide();
  await inputThatMayClose(() => guide.click('.swal2-confirm'));
  await eventually(async () => (await saved()).deepThinkingEnabled === true, 'explicit confirm never reached storage');
  assert.deepEqual(await saved(), preference(true));
  await closeAfterDismissal(guide);
  t.diagnostic('chrome-extension popup: gate, 320px, synthetic click, Escape, X, explicit deny and confirm');
});
