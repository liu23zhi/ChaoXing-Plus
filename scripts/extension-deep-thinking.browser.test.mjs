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
import { openssl } from './test-helpers/openssl.mjs';

const keys = ['deepThinkingEnabled', 'hasPromptedDeepThinking', 'cx.new.study.deepThinking'];
const dialog = '#cx-plus-deep-thinking-dialog';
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
  execFileSync(openssl, ['req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1',
    '-subj', '/CN=localhost', '-addext', 'subjectAltName=DNS:localhost,DNS:guide.chaoxing.com,DNS:outside.test',
    '-keyout', keyPath, '-out', certPath], { stdio: 'ignore', windowsHide: true });
  const spki = hash(execFileSync(openssl, ['pkey', '-pubin', '-outform', 'DER'], {
    input: execFileSync(openssl, ['x509', '-in', certPath, '-noout', '-pubkey'])
  })).digest('base64');
  let consents = 0, searchCalls = 0;
  const service = createServer({ key: readFileSync(keyPath), cert: readFileSync(certPath) }, (req, res) => {
    res.setHeader('Access-Control-Allow-Origin', '*');
    res.setHeader('Access-Control-Allow-Headers', 'Authorization, Content-Type, X-Client-Mode, X-Agreement-Device, X-Device-Id, X-Device-Instance, Idempotency-Key');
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
    executablePath: process.env.CX_BROWSER_EXECUTABLE, enableExtensions: [path],
    args: ['--no-sandbox', '--disable-background-networking', '--no-proxy-server',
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
  const isGuideUrl = url => url.split(/[?#]/)[0] === trustedUrl;
  const popupTargets = () => browser.targets().filter(target => target.type() === 'page' && isGuideUrl(target.url()));
  const isGuide = frame => isGuideUrl(frame.url());
  const hosts = new Set();
  let first = await browser.newPage();
  const errors = [];
  const observe = page => {
    hosts.add(page);
    page.on('pageerror', error => errors.push(error.message));
  };
  const embeddedGuides = () => [...hosts].filter(page => !page.isClosed())
    .flatMap(page => page.frames().filter(isGuide));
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
  assert.equal(embeddedGuides().length, 0, 'unsigned agreement cannot mount a choice frame');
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
  async function guide(page) {
    const confirmation = await page.waitForFrame(isGuide, { timeout: 12000 }).catch(async error => {
      const surfaces = await Promise.all([...hosts].filter(host => !host.isClosed()).map(host => host.evaluate(selector => ({
        visible: document.visibilityState, shell: Boolean(document.querySelector(selector)),
        agreement: document.querySelector('#cx-plus-agreement')?.shadowRoot.querySelector('.status').textContent
      }), dialog)));
      const active = await settings.evaluate(async () => Object.entries((await chrome.storage.session.get('deep-thinking.inline-dialogs'))
        ['deep-thinking.inline-dialogs'] ?? {}).map(([tab, grant]) => ({ tab, bound: Boolean(grant.frameDocument) })));
      throw new Error('Waiting for a same-page deep-thinking frame: ' + JSON.stringify({ surfaces, active, preference: await read() }), { cause: error });
    });
    await confirmation.waitForSelector('.swal2-popup', { visible: true, timeout: 12000 });
    assert.equal(confirmation.parentFrame(), page.mainFrame(), 'the same top-level page owns the choice frame');
    assert.equal(popupTargets().length, 0, 'do not open a standalone settings page');
    assert.deepEqual(await page.$eval(dialog, shell => ({
      closedShadow: shell.shadowRoot === null,
      leakedSwal: Boolean(document.querySelector('.swal2-popup')),
    })), { closedShadow: true, leakedSwal: false });
    return confirmation;
  }
  async function noGuide() {
    for (let attempt = 0; attempt < 120 && embeddedGuides().length; attempt++) await sleep(50);
    assert.equal(embeddedGuides().length, 0);
    assert.equal(popupTargets().length, 0);
  }
  async function reloadHost(page) {
    await page.bringToFront();
    await page.reload({ waitUntil: 'domcontentloaded', timeout: 12000 });
  }
  async function modalInput(action) {
    // The iframe can be removed before Chromium acknowledges the last input event.
    try { await action(); } catch (error) {
      if (!/Target closed|detached|Execution context was destroyed/i.test(error.message)) throw error;
    }
  }
  async function escape(confirmation) {
    const page = confirmation.page();
    await page.bringToFront();
    await confirmation.focus('.swal2-popup');
    await modalInput(() => page.keyboard.press('Escape'));
  }
  async function closeGuide(confirmation) {
    // Wait for the frame's own visibility check so the close click lands on
    // the settled dialog, including while a previous page is being replaced.
    await confirmation.waitForSelector('#deep-thinking-enable:enabled', { timeout: 12000 });
    await modalInput(() => confirmation.click('.swal2-close'));
    await noGuide();
  }
  async function openSettings(page) {
    await page.bringToFront();
    const windows = () => settings.evaluate(async () => (await chrome.windows.getAll()).map(item => item.id).sort());
    const before = { windows: await windows(), pages: (await browser.pages()).length };
    await page.click('[data-cx-deep-thinking-toggle]');
    const confirmation = await guide(page);
    assert.deepEqual({ windows: await windows(), pages: (await browser.pages()).length }, before,
      'the production toggle reuses the current page and window');
    const surface = await confirmation.evaluate(() => ({
      protocol: location.protocol,
      topLevel: window === window.top,
      noOpener: window.opener === null,
      costNotice: document.getElementById('deep-thinking-description').textContent.includes('费用也可能更高'),
    }));
    assert.deepEqual(surface, { protocol: 'chrome-extension:', topLevel: false, noOpener: true, costNotice: true });
    return confirmation;
  }
  async function confirm(confirmation, value) {
    const button = value ? '#deep-thinking-enable' : '#deep-thinking-disable';
    await confirmation.page().bringToFront();
    await confirmation.waitForSelector(button + ':enabled', { timeout: 12000 });
    await modalInput(() => confirmation.click(button));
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
    // Previous builds may have opened their own top-level guide before upgrading.
    // It is not part of the candidate's page and must not survive into its assertion.
    for (const target of popupTargets()) await (await target.page())?.close();
    first = await browser.newPage();
    observe(first);
    await first.bringToFront();
    await first.goto(url);
    await first.waitForFunction(selector => document.querySelector(selector)?.hidden === true, { timeout: 12000 }, agree);
    assert.equal(consents, 1, 'the same-scope accepted page did not need another consent submission');
    t.diagnostic('T02 fixture: real same-ID upgrade preserved completed T04 without an agreement tab; target page remains accepted');
  }
  // Opening popup.html for storage assertions leaves the guide's tab hidden.
  // Bring its owner back to the foreground before checking the rendered dialog.
  await first.bringToFront();
  let offered = await guide(first);
  assert.equal(upgradeAgreementTabs.size, 0, 'no delayed agreement tab while the accepted target and guide start');
  t.diagnostic('T02 fixture: guide opened');
  const initialChoice = oldDist ? { [keys[2]]: false } : {};
  assert.deepEqual(await read(), initialChoice);
  for (const frame of first.frames().filter(frame => frame !== first.mainFrame() && frame !== offered)) {
    assert.equal(await frame.$(dialog), null, 'never mounts in an ordinary child frame');
  }
  await first.waitForSelector('#panel-common-work-results');
  await checked(first, false);
  assert.deepEqual(await offered.$$eval('.swal2-confirm, .swal2-deny',
    buttons => buttons.map(button => button.textContent.trim())), ['立即开启', '暂不开启']);
  await offered.evaluate(() => document.querySelector('.swal2-confirm').click());
  assert.deepEqual(await read(), initialChoice, 'synthetic click does not save');
  await first.mouse.click(5, 5);
  assert.deepEqual(await read(), initialChoice, 'backdrop interaction writes nothing');
  await escape(offered);
  await noGuide();
  assert.deepEqual(await read(), initialChoice, 'Escape does not save');
  await reloadHost(first);
  offered = await guide(first);
  await closeGuide(offered);
  assert.deepEqual(await read(), initialChoice, 'close button does not save');
  await reloadHost(first);
  offered = await guide(first);
  const second = await browser.newPage();
  observe(second);
  await second.bringToFront();
  await second.goto(url);
  await checked(second, false);
  assert.deepEqual(embeddedGuides(), [offered], 'only one tab may automatically present the choice');
  await escape(offered);
  await noGuide();
  assert.deepEqual(await read(), initialChoice, 'dismissal after changing tabs does not save');
  await reloadHost(first);
  await confirm(await guide(first), false);
  t.diagnostic('T02 fixture: trusted in-tab decline');
  await Promise.all([checked(first, false), checked(second, false)]);
  await assertState(false);
  await reloadHost(first);
  await first.waitForSelector('#panel-common-work-results');
  await checked(first, false);
  await noGuide();

  // Reset the fixture with no Chaoxing tab visible; the current tab would
  // otherwise legitimately acquire the single automatic guide before reload.
  await settings.bringToFront();
  await clear(); // Simulates a fresh preference while retaining the agreement.
  await reloadHost(second);
  await confirm(await guide(second), true);
  t.diagnostic('T02 fixture: trusted in-tab opt-in');
  await Promise.all([checked(first, true), checked(second, true)]);
  await assertState(true);
  await first.evaluate(selector => {
    localStorage.setItem('cx.new.study.deepThinking', 'false');
    document.documentElement.setAttribute('data-chaoxing-plus-shared-cx-new-study-deepThinking', 'false');
    document.dispatchEvent(new CustomEvent('chaoxing-plus:shared-store-sync', { detail: {
      'cx.new.study.deepThinking': false, 'common.settings.work-options': { deepThinking: true },
      deepThinkingEnabled: false, hasPromptedDeepThinking: false
    }}));
    if (document.querySelector(selector)) throw Error('unexpected guide');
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
  await escape(manualOn); // Cancel manual enable; no write.
  await noGuide();
  await assertState(false);
  await confirm(await openSettings(first), true);
  await Promise.all([checked(first, true), checked(second, true)]);
  await assertState(true);
  t.diagnostic('T02 fixture: manual switch synced both directions');

  await settings.bringToFront();
  await clear();
  await set({ [keys[2]]: true, 'common.settings.work-options': { deepThinking: false } });
  await reloadHost(first);
  await checked(first, true);
  offered = await guide(first);
  assert.deepEqual(await read(), { [keys[2]]: true }, 'legacy true preserved but not inferred to be an explicit recorded choice');
  await closeGuide(offered);
  await first.close();
  await set({ [keys[0]]: 'false', [keys[1]]: true, [keys[2]]: 'true', 'common.settings.work-options': { deepThinking: 'true' } });
  await reloadHost(second);
  offered = await guide(second);
  await checked(second, false);
  // Model the interval between the durable stop and the next rendered view.
  // The already-open extension frame must close without waiting for a reload.
  const beforeStop = await read();
  await set({ 'agreement.withdrawal-hold.v1': 'withdrawal-unconfirmed' });
  await noGuide();
  assert.deepEqual(await read(), beforeStop, 'a local withdrawal never chooses a preference');
  const outside = await browser.newPage();
  await outside.goto('https://outside.test:' + port + '/');
  assert.equal(await outside.$(dialog), null);
  await noGuide();
  assert.deepEqual(errors, []);
  assert.equal(searchCalls, 0, 'a preference alone may not call a model, search API, or change billable behavior');
  assert.equal(consents, 1, 'guide never signs or resubmits the agreement');
});
