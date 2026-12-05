import test from 'node:test';
import assert from 'node:assert/strict';
import { createServer } from 'node:https';
import { execFileSync } from 'node:child_process';
import { once } from 'node:events';
import { createHash } from 'node:crypto';
import { cpSync, readFileSync, renameSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import { setTimeout as sleep } from 'node:timers/promises';
import puppeteer from 'puppeteer';
import { createTestDirectory } from './test-helpers/temp-directory.mjs';

const keys = ['deepThinkingEnabled', 'hasPromptedDeepThinking', 'cx.new.study.deepThinking'];
const dialog = '#cx-deep-thinking-guide';
const agree = '#cx-plus-agreement';
const hash = value => createHash('sha256').update(value);
const body = '本地引导测试专用协议。\n'.repeat(400);
const deviceId = '7075530c-7398-40eb-b5b1-9f1ce331f762';

const click = async (page, selector) => { await page.bringToFront(); await page.click('pierce/' + selector); };

test('ordinary MV3: consent first, explicit choice, trusted isolation and production controls across tabs/reloads', { timeout: 90000 }, async t => {
  const dir = createTestDirectory('deep-thinking-chrome');
  const path = join(dir, 'extension');
  const oldDist = process.env.CX_DEEP_THINKING_OLD_DIST;
  const candidate = resolve(process.env.CX_DEEP_THINKING_DIST || 'dist');
  cpSync(oldDist ? resolve(oldDist) : candidate, path, { recursive: true });
  if (oldDist) {
    const manifestPath = join(path, 'manifest.json');
    const manifest = JSON.parse(readFileSync(manifestPath, 'utf8'));
    writeFileSync(manifestPath, JSON.stringify({ ...manifest, version: '0.0.0.1' }));
  }
  const keyPath = join(dir, 'key.pem'), certPath = join(dir, 'cert.pem');
  execFileSync('openssl', ['req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1',
    '-subj', '/CN=localhost', '-addext', 'subjectAltName=DNS:localhost,DNS:guide.chaoxing.com,DNS:outside.test',
    '-keyout', keyPath, '-out', certPath], { stdio: 'ignore' });
  const spki = hash(execFileSync('openssl', ['pkey', '-pubin', '-outform', 'DER'], {
    input: execFileSync('openssl', ['x509', '-in', certPath, '-noout', '-pubkey'])
  })).digest('base64');
  let consents = 0, searchCalls = 0;
  const service = createServer({ key: readFileSync(keyPath), cert: readFileSync(certPath) }, (req, res) => {
    res.setHeader('Access-Control-Allow-Origin', '*');
    res.setHeader('Access-Control-Allow-Headers', 'Authorization, Content-Type, X-Agreement-Device, X-Device-Id, X-Device-Instance, Idempotency-Key');
    res.setHeader('Access-Control-Allow-Methods', 'GET, POST, OPTIONS');
    if (req.method === 'OPTIONS') return res.writeHead(204).end();
    const pathname = new URL(req.url, 'https://localhost').pathname;
    const data = { version: 'v1', deviceId, content_hash: hash(body).digest('hex'), needsAcceptance: consents === 0 };
    const reply = (value, code = 200) => res.writeHead(code, { 'Content-Type': 'application/json' }).end(JSON.stringify(value));
    if (pathname === '/api/agreements/devices') return reply({ deviceId, deviceCredential: 'agd_' + 'j'.repeat(43) }, 201);
    if (pathname === '/api/agreements/status') return reply(data);
    if (pathname === '/api/agreements/decisions') return reply({}, 404); // This fixture uses the legacy consents endpoint.
    if (pathname === '/api/agreements/current') return reply({ ...data, type: 'user_agreement', body, summary: '离线夹具', publishedAt: '2026-11-01T00:00:00Z' });
    if (pathname === '/api/agreements/consents' && req.method === 'POST') {
      consents++;
      return reply({ accepted: true, version: 'v1', deviceId, acceptedAt: '2026-11-01T00:00:00Z' });
    }
    if (pathname.startsWith('/api/search')) { searchCalls++; return reply({}, 418); }
    res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8' }).end(
      '<!doctype html><title>Owned passive guide fixture</title><main>Owned fixture</main>' +
      (pathname === '/' ? '<iframe src="/idle" title="owned child"></iframe>' : ''));
  });
  service.listen(0, '127.0.0.1');
  await once(service, 'listening');
  const port = service.address().port;
  const patchBase = (extension = path) => writeFileSync(join(extension, 'extension-agreement-config.js'), 'export const defaultBase = ' + JSON.stringify('https://localhost:' + port));
  patchBase();
  let browser;
  t.after(async () => {
    await browser?.close();
    service.closeAllConnections();
    await new Promise(resolve => service.close(resolve));
  });
  const launch = () => puppeteer.launch({ userDataDir: join(dir, 'profile'), headless: true,
    executablePath: process.env.CX_BROWSER_EXECUTABLE, enableExtensions: oldDist ? true : [path],
    ignoreDefaultArgs: oldDist ? ['--disable-extensions'] : undefined,
    args: [...(oldDist ? ['--load-extension=' + path] : []),
      '--no-sandbox', '--disable-background-networking', '--no-proxy-server',
      '--ignore-certificate-errors-spki-list=' + spki,
      '--host-resolver-rules=MAP guide.chaoxing.com 127.0.0.1, MAP outside.test 127.0.0.1, MAP * ~NOTFOUND, EXCLUDE localhost']
  });
  browser = await launch();
  const internal = await (await browser.waitForTarget(target => target.type() === 'page'
    && target.url().endsWith('/extension-agreement.html'))).page();
  const internalUrl = internal.url();
  assert.equal(await internal.$(dialog), null, 'no guide on the extension agreement page');
  const url = 'https://guide.chaoxing.com:' + port + '/';
  const trustedUrl = new URL('extension-deep-thinking-settings.html', internalUrl).href;
  const isGuide = target => target.type() === 'page' && target.url() === trustedUrl;
  const popupTargets = () => browser.targets().filter(isGuide);
  let first = await browser.newPage();
  const errors = [];
  const observe = page => page.on('pageerror', error => errors.push(error.message));
  observe(first);
  await first.bringToFront();
  await first.goto(url);
  await first.waitForFunction(selector => !document.querySelector(selector)?.shadowRoot.querySelector('.accept').hidden
    && Boolean(document.querySelector(selector)?.shadowRoot.querySelector('.body').textContent), { timeout: 12000 }, agree)
    .catch(async error => {
      console.error('agreement fixture', await first.evaluate(selector => document.querySelector(selector)?.shadowRoot.querySelector('.status').textContent, agree));
      throw error;
    });
  assert.equal(popupTargets().length, 0, 'guide may not cover unsigned agreement');
  assert.equal(await first.$(dialog), null);
  await first.evaluate(selector => {
    const el = document.querySelector(selector).shadowRoot.querySelector('.body');
    el.scrollTop = el.scrollHeight;
  }, agree);
  await first.waitForFunction(selector => document.querySelector(selector)?.shadowRoot.querySelector('.accept').disabled === false, {}, agree);
  await click(first, '.accept');
  await first.waitForFunction(selector => document.querySelector(selector)?.hidden === true, {}, agree);
  assert.equal(consents, 1);
  t.diagnostic('T02 fixture: agreement accepted');
  let settings = await browser.newPage();
  await settings.goto(new URL('popup.html', internalUrl).href);
  const read = () => settings.evaluate(keys => chrome.storage.local.get(keys), keys);
  const set = data => settings.evaluate(data => chrome.storage.local.set(data), data);
  const clear = () => settings.evaluate(keys => chrome.storage.local.remove(keys), [...keys, 'common.settings.work-options']);
  const settingsTab = page => page.click('[data-cx-panel-tab="study"]');
  const checked = (page, value) => page.waitForFunction(value => {
    const toggle = document.querySelector('[data-cx-deep-thinking-toggle]');
    return toggle?.getAttribute('aria-pressed') === String(value)
      && toggle.textContent.includes(value ? '已开启' : '已关闭');
  }, { timeout: 12000, polling: 60 }, value);
  const assertState = async value => assert.deepEqual(await read(), {
    [keys[0]]: value, [keys[1]]: true, [keys[2]]: value
  });
  async function guide() {
    const confirmation = await (await browser.waitForTarget(isGuide, { timeout: 12000 })).page();
    await confirmation.bringToFront();
    await confirmation.waitForSelector('.swal2-popup', { visible: true, timeout: 12000 });
    return confirmation;
  }
  async function noGuide() {
    for (let attempt = 0; attempt < 120 && popupTargets().length; attempt++) await sleep(50);
    assert.equal(popupTargets().length, 0);
  }
  async function reloadHost(page) {
    await page.bringToFront();
    await page.reload({ waitUntil: 'domcontentloaded', timeout: 12000 });
  }
  async function popupInput(action) {
    // The popup can close before Chromium acknowledges the last input event.
    try { await action(); } catch (error) {
      if (!/Target closed/.test(error.message)) throw error;
    }
  }
  async function openSettings(page) {
    await page.bringToFront();
    await page.click('[data-cx-deep-thinking-toggle]');
    const confirmation = await guide();
    observe(confirmation);
    await confirmation.waitForSelector('#deep-thinking-settings', { visible: true });
    const surface = await confirmation.evaluate(() => ({
      protocol: location.protocol,
      topLevel: window === window.top,
      noOpener: window.opener === null,
      costNotice: document.getElementById('deep-thinking-description').textContent.includes('费用也可能更高'),
      notExposed: !chrome.runtime.getManifest().web_accessible_resources
        .some(item => item.resources.some(resource => resource === 'extension-deep-thinking-settings.html' || resource.includes('*')))
    }));
    assert.deepEqual(surface, { protocol: 'chrome-extension:', topLevel: true, noOpener: true, costNotice: true, notExposed: true });
    return confirmation;
  }
  async function confirm(confirmation, value) {
    const button = value ? '#deep-thinking-enable' : '#deep-thinking-disable';
    await confirmation.bringToFront();
    await confirmation.waitForSelector(button + ':enabled', { timeout: 12000 });
    await popupInput(() => confirmation.click(button));
    await settings.waitForFunction((storageKeys, expected) => chrome.storage.local.get(storageKeys)
      .then(record => record[storageKeys[0]] === expected && record[storageKeys[1]] === true
        && record[storageKeys[2]] === expected), { timeout: 12000, polling: 60 }, keys, value);
    await noGuide();
  }

  const upgradeAgreementTabs = new Set();
  if (oldDist) {
    assert.deepEqual(await read(), {});
    const readInstallState = () => settings.evaluate(async () => (await chrome.storage.local.get('agreement.install.v1'))['agreement.install.v1']);
    assert.equal(await readInstallState(), 'complete', 'upgrade starts on an already signed profile');
    await set({ [keys[2]]: false }); // Presence of old false is not informed choice.
    const management = await browser.newPage();
    await management.goto('chrome://extensions', { waitUntil: 'domcontentloaded' });
    await management.waitForSelector('pierce/#devMode', { timeout: 12000 });
    const developerMode = await management.$('pierce/#devMode');
    if (!await developerMode.evaluate(el => el.checked)) await developerMode.click();
    await management.waitForFunction(() => document.querySelector('extensions-manager').shadowRoot
      .querySelector('extensions-toolbar').shadowRoot.querySelector('#devMode').checked, { timeout: 12000 });
    await management.close();

    const id = new URL(internalUrl).hostname;
    const cdp = await browser.target().createCDPSession();
    const registered = async () => (await cdp.send('Extensions.getExtensions')).extensions
      .filter(item => item.path === path).map(({ id, version, enabled }) => ({ id, version, enabled }));
    assert.deepEqual(await registered(), [{ id, version: '0.0.0.1', enabled: true }]);
    await first.close();
    await internal.close();
    const watchAgreementTab = target => {
      if (target.type() === 'page' && target.url().split(/[?#]/)[0] === internalUrl) upgradeAgreementTabs.add(target);
    };
    // A new target may first be reported as about:blank, then navigate.
    browser.on('targetcreated', watchAgreementTab);
    browser.on('targetchanged', watchAgreementTab);
    t.after(() => {
      browser.off('targetcreated', watchAgreementTab);
      browser.off('targetchanged', watchAgreementTab);
    });
    const candidateStage = join(dir, 'candidate');
    cpSync(candidate, candidateStage, { recursive: true });
    patchBase(candidateStage);
    const { version } = JSON.parse(readFileSync(join(candidateStage, 'manifest.json'), 'utf8'));
    assert.notEqual(version, '0.0.0.1');
    renameSync(path, join(dir, 'old-extension'));
    renameSync(candidateStage, path);
    await settings.evaluate(() => { chrome.runtime.reload(); }); // Real MV3 update; do not just restart the profile.
    let updated = await registered();
    for (let attempt = 0; attempt < 160 && !updated.some(item => item.id === id && item.version === version && item.enabled); attempt++) {
      await sleep(100);
      updated = await registered();
    }
    assert.deepEqual(updated, [{ id, version, enabled: true }]);
    settings = await browser.newPage();
    await settings.goto(new URL('popup.html', internalUrl).href);
    assert.equal(await settings.evaluate(() => chrome.runtime.id), id);
    assert.equal(upgradeAgreementTabs.size, 0, 'extension upgrade must not open the agreement reader');
    assert.equal(await readInstallState(), 'complete', 'extension upgrade must not reset completed onboarding');
    first = await browser.newPage();
    observe(first);
    await first.bringToFront();
    await first.goto(url);
    await first.waitForFunction(selector => document.querySelector(selector)?.hidden === true, { timeout: 12000 }, agree);
    assert.equal(consents, 1, 'the same-scope accepted page did not need another consent submission');
    t.diagnostic('T02 fixture: real same-ID upgrade preserved completed T04 without an agreement tab; target page remains accepted');
  }
  let offered = await guide();
  assert.equal(upgradeAgreementTabs.size, 0, 'no delayed agreement tab while the accepted target and guide start');
  t.diagnostic('T02 fixture: guide opened');
  const initialChoice = oldDist ? { [keys[2]]: false } : {};
  assert.deepEqual(await read(), initialChoice);
  assert.equal(await first.$(dialog), null, 'the website cannot host the choice UI');
  assert.equal(await first.frames()[1].$(dialog), null, 'never mounts in a child frame');
  await first.waitForSelector('#panel-common-work-results');
  await checked(first, false);
  assert.deepEqual(await offered.$$eval('.swal2-confirm, .swal2-deny',
    buttons => buttons.map(button => button.textContent.trim())), ['立即开启', '暂不开启']);
  await offered.evaluate(() => document.querySelector('.swal2-confirm').click());
  assert.deepEqual(await read(), initialChoice, 'synthetic click does not save');
  await offered.mouse.click(5, 5);
  assert.deepEqual(await read(), initialChoice, 'backdrop interaction writes nothing');
  await popupInput(() => offered.keyboard.press('Escape'));
  await noGuide();
  assert.deepEqual(await read(), initialChoice, 'Escape does not save');
  await reloadHost(first);
  offered = await guide();
  await popupInput(() => offered.click('.swal2-close'));
  await noGuide();
  assert.deepEqual(await read(), initialChoice, 'close button does not save');
  await reloadHost(first);
  offered = await guide();
  const second = await browser.newPage();
  observe(second);
  await second.bringToFront();
  await second.goto(url);
  await checked(second, false);
  assert.equal(popupTargets().length, 1, 'tabs share one choice popup');
  await offered.close();
  assert.deepEqual(await read(), initialChoice, 'window close does not save');
  await reloadHost(first);
  await confirm(await guide(), false);
  t.diagnostic('T02 fixture: trusted popup decline');
  await Promise.all([checked(first, false), checked(second, false)]);
  await assertState(false);
  await reloadHost(first);
  await first.waitForSelector('#panel-common-work-results');
  await checked(first, false);
  await noGuide();

  await clear(); // Simulates a fresh preference while retaining the agreement.
  await reloadHost(second);
  await confirm(await guide(), true);
  t.diagnostic('T02 fixture: trusted popup opt-in');
  await Promise.all([checked(first, true), checked(second, true)]);
  await assertState(true);
  await first.evaluate(selector => {
    localStorage.setItem('cx.new.study.deepThinking', 'false');
    document.documentElement.setAttribute('data-chaoxing-plus-shared-cx-new-study-deepThinking', 'false');
    document.dispatchEvent(new CustomEvent('chaoxing-plus:shared-store-sync', { detail: {
      'cx.new.study.deepThinking': false, 'common.settings.work-options': { deepThinking: true },
      deepThinkingEnabled: false, hasPromptedDeepThinking: false
    }}));
    if (document.querySelector(selector)?.shadowRoot.querySelector('dialog[open]')) throw Error('unexpected guide');
  }, dialog);
  await assertState(true);
  assert.equal(await settings.evaluate(async () => (await chrome.storage.local.get('common.settings.work-options'))['common.settings.work-options']), undefined);
  await first.bringToFront();
  await first.reload({ waitUntil: 'domcontentloaded', timeout: 12000 });
  await checked(first, true);
  t.diagnostic('T02 fixture: reloaded true');
  assert.equal(await first.evaluate(() => localStorage.getItem('cx.new.study.deepThinking')), null, 'no page-readable mirror');
  t.diagnostic('T02 fixture: recorded exclusive storage');
  await settingsTab(first);
  t.diagnostic('T02 fixture: panel settings');
  const manualOff = await openSettings(first);
  await assertState(true); // navigating from the production control does not write
  await confirm(manualOff, false);
  await Promise.all([checked(first, false), checked(second, false)]);
  await assertState(false);
  const manualOn = await openSettings(first);
  await manualOn.waitForSelector('#deep-thinking-enable:enabled', { timeout: 12000 });
  await manualOn.evaluate(() => document.getElementById('deep-thinking-enable').click());
  await assertState(false);
  await manualOn.close(); // Cancel manual enable; no write.
  await noGuide();
  await assertState(false);
  await confirm(await openSettings(first), true);
  await Promise.all([checked(first, true), checked(second, true)]);
  await assertState(true);
  t.diagnostic('T02 fixture: manual switch synced both directions');

  await clear();
  await set({ [keys[2]]: true, 'common.settings.work-options': { deepThinking: false } });
  await reloadHost(first);
  await checked(first, true);
  offered = await guide();
  assert.deepEqual(await read(), { [keys[2]]: true }, 'legacy true preserved but not inferred to be an explicit recorded choice');
  await offered.close();
  await first.close();
  await set({ [keys[0]]: 'false', [keys[1]]: true, [keys[2]]: 'true', 'common.settings.work-options': { deepThinking: 'true' } });
  await reloadHost(second);
  offered = await guide();
  await checked(second, false);
  await offered.close();
  const outside = await browser.newPage();
  await outside.goto('https://outside.test:' + port + '/');
  assert.equal(await outside.$(dialog), null);
  await noGuide();
  assert.deepEqual(errors, []);
  assert.equal(searchCalls, 0, 'a preference alone may not call a model, search API, or change billable behavior');
  assert.equal(consents, 1, 'guide never signs or resubmits the agreement');
});
