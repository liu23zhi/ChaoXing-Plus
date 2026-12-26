import assert from 'node:assert/strict';
import test from 'node:test';
import { createRequire } from 'node:module';
import { createServer } from 'node:http';
import { once } from 'node:events';
import { cp, readFile, writeFile } from 'node:fs/promises';
import { join, resolve } from 'node:path';
import { createTestDirectory } from './test-helpers/temp-directory.mjs';
import { diagnosticBrowserArgs } from './test-helpers/local-diagnostic-page.mjs';

const puppeteer = createRequire(resolve(process.env.CX_BROWSER_DEPENDENCIES || '.', 'package.json'))('puppeteer');
const dist = resolve(process.env.CX_POPUP_DIST || 'dist');
const enabledKey = 'common.settings.extension-enabled';
const diagnosticsKey = 'extension.diagnostics.enabled.v2';
const preferences = { [enabledKey]: false, [diagnosticsKey]: false, 'cx.new.study.deepThinking': true,
  't15.fixture.unrelated': 'not touched' };
const chromeArgs = [
  ...diagnosticBrowserArgs,
  ...(process.platform === 'linux' && process.getuid?.() === 0 ? ['--no-sandbox', '--disable-setuid-sandbox'] : []),
  '--host-resolver-rules=MAP * ~NOTFOUND, EXCLUDE 127.0.0.1'
];
const viewport = { width: 320, height: 690 };
const status = (page, id) => page.$eval('#' + id, el => ({
  text: el.textContent.trim(), phase: el.dataset.phase, role: el.getAttribute('role')
}));
const waitPhase = (page, id, phase) => page.waitForFunction((id, phase) =>
  document.getElementById(id)?.dataset.phase === phase, { timeout: 6000 }, id, phase);
const detail = (page, id) => page.$eval('#' + id, el => ({ checked: el.checked, disabled: el.disabled }));

async function measurePopup(page, scenario) {
  const layout = await page.evaluate(() => ({
    width: innerWidth, scroll: document.documentElement.scrollWidth,
    scale: getComputedStyle(document.documentElement).zoom,
    rects: [...document.querySelectorAll('.card, .switch-row, #extension-enabled, #agreement-state, #diagnostics-state, #open-chaoxing, #open-settings, #open-agreement, summary, #thinking-help')]
      .filter(el => el.getClientRects().length > 0)
      .map(el => {
        const r = el.getBoundingClientRect();
        return { id: el.id || el.className, left: r.left, right: r.right, width: r.width };
      })
  }));
  assert.ok(layout.scroll <= layout.width + 1, scenario + ': horizontal document overflow: ' + JSON.stringify(layout));
  for (const rect of layout.rects) {
    assert.ok(rect.left >= -1 && rect.right <= layout.width + 1 && rect.width > 0,
      scenario + ': out-of-viewport control ' + JSON.stringify(rect));
  }
  return layout;
}

test('short viewports keep the agreement heading and actions reachable', async t => {
  const browser = await puppeteer.launch({ headless: true, executablePath: process.env.CX_BROWSER_EXECUTABLE,
    args: chromeArgs, defaultViewport: { width: 320, height: 360 } });
  t.after(() => browser.close());
  const page = await browser.newPage();
  await page.addScriptTag({ path: join(dist, 'extension-agreement-view.js') });
  const bounds = await page.evaluate(() => {
    const view = mountCxAgreement({ internal: false, send: async () => null });
    view.render({ phase: 'pending', pendingVersion: '1', canSign: true, document: {
      version: '1', summary: '本次更新涉及权限范围、附加说明、日志回传、隐私处理和协议撤回流程的变更。',
      hash: 'sample', body: '本机测试协议。\n'.repeat(50)
    } });
    const shadow = document.querySelector('#cx-plus-agreement').shadowRoot;
    const card = shadow.querySelector('.card');
    const headingTop = shadow.querySelector('h2').getBoundingClientRect().top;
    card.scrollTop = card.scrollHeight;
    const button = shadow.querySelector('.accept');
    const rect = button.getBoundingClientRect();
    const content = shadow.querySelector('.body');
    return { headingTop, top: rect.top, bottom: rect.bottom, disabled: button.disabled,
      scrollable: content.scrollHeight > content.clientHeight, read: content.scrollTop };
  });
  assert.ok(bounds.headingTop >= 0 && bounds.top >= 0 && bounds.bottom <= 360, JSON.stringify(bounds));
  assert.ok(bounds.scrollable && bounds.disabled && bounds.read === 0, '滚动卡片不能计为已读完正文');
});

test('ordinary packaged popup rendering distinguishes pending, saved, unavailable and permission states', { timeout: 55_000 }, async t => {
  const assets = {};
  for (const name of ['popup.html', 'popup.js', 'extension-agreement-core.js', 'extension-deep-thinking.js', 'ordinary-provider.js']) {
    assets['/' + name] = await readFile(join(dist, name));
  }
  // The compiled popup is served verbatim; only its browser APIs are simulated.
  // No outgoing requests or real settings, models, course pages or credentials.
  const server = createServer((req, res) => {
    const found = assets[req.url];
    if (!found) return res.writeHead(404).end();
    res.writeHead(200, { 'Content-Type': req.url.endsWith('.html') ? 'text/html;charset=utf-8' : 'text/javascript;charset=utf-8' }).end(found);
  });
  server.listen(0, '127.0.0.1'); await once(server, 'listening');
  const root = createTestDirectory('t15-owned-popup');
  let browser;
  t.after(async () => {
    await browser?.close();
    server.closeAllConnections();
    await new Promise(done => server.close(done));
  });
  browser = await puppeteer.launch({ headless: true, executablePath: process.env.CX_BROWSER_EXECUTABLE,
    userDataDir: join(root, 'profile'), args: chromeArgs, defaultViewport: viewport });
  const page = await browser.newPage();
  page.on('pageerror', error => t.diagnostic('fixture popup page error: ' + error.message));
  page.on('response', response => { if (!response.ok() && !response.url().endsWith('/favicon.ico')) t.diagnostic('fixture response ' + response.status() + ': ' + new URL(response.url()).pathname); });
  await page.evaluateOnNewDocument((initial) => {
    const owned = window.ownedT15 = { values: { ...initial }, writes: [], observers: [], blocked: false,
      pendingRead: [], pendingSave: [], holdRead: true, holdSave: false, failRead: false, failSave: false,
      manifestVersionName: location.hash === '#native-fixture' ? '普通 Windows 原生通道 v1' : '',
      diagnosticsState: 'waiting-agreement', inspectorCalls: 0, tabs: [] };
    const local = {
      get(key, callback) {
        const work = (owned.holdRead ? new Promise(resolve => owned.pendingRead.push(resolve)) : Promise.resolve())
          .then(() => {
            if (owned.failRead) throw new Error('synthetic unavailable preference');
            return Object.fromEntries([key].flat().filter(k => Object.hasOwn(owned.values,k)).map(k => [k,owned.values[k]]));
          });
        if (callback) {
          void work.then(callback, () => callback(undefined));
          return;
        }
        return work;
      },
      async set(changes) {
        owned.writes.push(changes);
        if (owned.holdSave) await new Promise(resolve => owned.pendingSave.push(resolve));
        if (owned.failSave) throw new Error('synthetic failed preference save');
        Object.assign(owned.values, changes);
        for (const listener of owned.observers) listener(changes, 'local');
      }
    };
    Object.assign(window.chrome || (window.chrome = {}), {
      storage: { local, onChanged: { addListener: listener => owned.observers.push(listener) } },
      runtime: {
        getManifest: () => ({ version_name: owned.manifestVersionName }),
        async sendMessage(m) {
          if (m.kind !== 'chaoxing-plus:extension-diagnostics' || m.op !== 'inspect') throw new Error('unexpected message');
          owned.inspectorCalls++;
          if (owned.blocked) throw new Error('synthetic unavailable service');
          return { state: owned.diagnosticsState };
        }
      },
      tabs: { create: (...args) => owned.tabs.push(args) }
    });
  }, { ...preferences, [diagnosticsKey]: true });
  await page.goto('http://127.0.0.1:' + server.address().port + '/popup.html', { waitUntil:'load' });
  assert.deepEqual(await detail(page, 'extension-enabled'), { checked: false, disabled: true },
    'before local storage returns, do not show or allow an unconfirmed enable');
  assert.equal((await status(page,'extension-enabled-state')).role, 'status');
  await page.evaluate(() => {
    ownedT15.holdRead = false;
    for (const release of ownedT15.pendingRead.splice(0)) release();
  });
  try {
    await waitPhase(page,'extension-enabled-state','ready');
    await waitPhase(page,'diagnostics-state','waiting-agreement');
  } catch (error) {
    t.diagnostic(JSON.stringify(await page.evaluate(() => ({ state: document.querySelector('#extension-enabled-state').outerHTML,
      local: typeof chrome.storage?.local?.get, requests: ownedT15.observers.length, remaining: ownedT15.pendingRead.length }))));
    throw error;
  }
  assert.equal((await status(page,'extension-enabled-state')).text,'已关闭');
  assert.match((await status(page,'diagnostics-state')).text,/请先确认当前用户协议/u);
  assert.equal(await page.$('#diagnostics-enabled'), null);
  assert.equal((await status(page,'diagnostics-state')).role, 'status');
  assert.match(await page.$eval('#diagnostics-hint', e => e.textContent), /自动开启.*撤回/u);
  assert.deepEqual(await page.evaluate(() => ownedT15.writes), []);

  await page.evaluate(() => { ownedT15.holdSave = true; ownedT15.failSave = true; });
  await page.click('#extension-enabled');
  await waitPhase(page, 'extension-enabled-state', 'saving');
  assert.deepEqual(await detail(page, 'extension-enabled'), { checked:false, disabled:true });
  await page.evaluate(() => ownedT15.pendingSave.shift()());
  await waitPhase(page,'extension-enabled-state','error');
  assert.match((await status(page,'extension-enabled-state')).text,/保存失败.*保留上次设置/u);
  assert.deepEqual(await detail(page,'extension-enabled'), { checked:false, disabled:false });

  await page.evaluate(() => { ownedT15.holdSave = ownedT15.failSave = false; });
  await page.click('#extension-enabled');
  await waitPhase(page, 'extension-enabled-state', 'ready');
  assert.equal((await status(page,'extension-enabled-state')).text,'已启用');

  await page.evaluate(() => {
    ownedT15.blocked = true;
    for (const listener of ownedT15.observers) listener({ 'agreement.view.v1': {} }, 'local');
  });
  await waitPhase(page,'diagnostics-state','unavailable');
  assert.equal(await page.$('#diagnostics-retry'), null,
    'diagnostics inspection can wake transport; disallow a new retry button on a remote-result error');
  assert.match((await status(page,'diagnostics-state')).text,/暂时无法确认.*重新打开/u);
  await page.evaluate(() => {
    ownedT15.blocked = false; ownedT15.diagnosticsState = 'policy-disabled';
    for (const listener of ownedT15.observers) listener({ 'agreement.view.v1': {} }, 'local');
  });
  await waitPhase(page,'diagnostics-state','policy-disabled');
  assert.match((await status(page,'diagnostics-state')).text, /管理员已关闭/u);

  // Only the local preference reads get an explicit retry. The control never
  // sends a new worker message, which could resume an authorized outbox.
  await page.evaluate(() => {
    ownedT15.failRead = true; ownedT15.blocked = true;
    for (const listener of ownedT15.observers) listener({ 'common.settings.extension-enabled': {}, 'agreement.view.v1': {} }, 'local');
  });
  await waitPhase(page,'extension-enabled-state','unavailable');
  await waitPhase(page,'diagnostics-state','unavailable');
  assert.deepEqual(await detail(page,'extension-enabled'), { checked:true, disabled:true });
  await page.evaluate(() => {
    ownedT15.failRead = false;
    delete ownedT15.values['common.settings.extension-enabled'];
  });
  const beforeLocalRetry = await page.evaluate(() => ({ writes:ownedT15.writes.length, inspectorCalls:ownedT15.inspectorCalls }));
  await page.click('#extension-enabled-retry');
  await waitPhase(page,'extension-enabled-state','ready');
  assert.equal((await status(page,'extension-enabled-state')).text,'已启用', 'missing legacy key defaults to on only after verified read');
  assert.deepEqual(await page.evaluate(() => ({ writes:ownedT15.writes.length, inspectorCalls:ownedT15.inspectorCalls })),
    beforeLocalRetry, 'retries neither inspect a worker nor mutate preferences');
  for (const phase of ['enabled', 'withdrawal-unconfirmed', 'withdrawn', 'enabled']) {
    await page.evaluate(next => {
      ownedT15.blocked = false;
      ownedT15.diagnosticsState = next;
      for (const listener of ownedT15.observers) listener({ 'agreement.view.v1': {} }, 'local');
    }, phase);
    await waitPhase(page, 'diagnostics-state', phase);
  }
  const changeLocal = (key, value) => page.evaluate(({key,value}) => {
    if (value === undefined) delete ownedT15.values[key];
    else ownedT15.values[key] = value;
    for (const listener of ownedT15.observers) listener({[key]:{newValue:value}},'local');
  }, {key,value});
  const summary = '#thinking-guide summary';
  const snapshot = () => page.evaluate(() => [ownedT15.writes, ownedT15.inspectorCalls, ownedT15.tabs]);
  const beforeGuide = await snapshot();
  assert.equal(await page.$eval('#thinking-state', e => e.textContent), '已开启（旧设置）');
  await page.focus(summary);
  await page.keyboard.press('Space');
  await page.waitForSelector('#thinking-guide[open] #thinking-help', { visible: true });
  assert.match(await page.$eval('#thinking-help', e => e.textContent), /答题设置.*AI 搜题.*费用/u);
  for (const [key, value, expected] of [
    ['deepThinkingEnabled', false, '未选择'],
    ['hasPromptedDeepThinking', true, '已关闭'],
    ['deepThinkingEnabled', true, '已开启'],
    ['deepThinkingEnabled', 'not-a-choice', '未选择']
  ]) {
    await changeLocal(key, value);
    await page.waitForFunction(text => document.querySelector('#thinking-state').textContent === text, {}, expected);
  }
  assert.deepEqual(await snapshot(), beforeGuide, 'the guide never prompts, writes, starts inspection or opens a tab');

  const view = 'agreement.view.v1', hold = 'agreement.withdrawal-hold.v1', lock = 'agreement.settings-locked.v1';
  const signed = { phase: 'accepted', acceptedVersion: 'v1', document: { version: 'v1', body: 'fixture-internal' } };
  for (const [value, phase] of [
    [{ phase: 'pending' }, 'pending'], [{ phase: 'fixture-internal' }, 'unavailable'],
    [{ ...signed, acceptedVersion: 'older' }, 'unavailable'],
    [{ ...signed, publicReadOnly: true }, 'unavailable'],
    [{ ...signed, phase: 'accepted-offline' }, 'accepted-offline'], [signed, 'accepted']
  ]) {
    await changeLocal(view, value);
    await waitPhase(page, 'agreement-state', phase);
    assert.doesNotMatch(await page.evaluate(() => document.body.innerText), /fixture-internal|题库服务已就绪|已连接/u);
  }
  await page.setOfflineMode(true);
  await waitPhase(page, 'agreement-state', 'accepted-offline');
  await page.setOfflineMode(false);
  await waitPhase(page, 'agreement-state', 'accepted');
  await changeLocal(hold,'withdrawal-unconfirmed');
  await page.waitForSelector('#open-settings[aria-disabled="true"]:not([href])');
  await waitPhase(page, 'agreement-state', 'withdrawal-unconfirmed');
  assert.match(await page.$eval('#thinking-help', e => e.textContent), /答题设置暂不可用/u);
  assert.equal((await detail(page,'open-chaoxing')).disabled,false);
  assert.equal((await detail(page,'extension-enabled')).disabled,false);
  assert.ok(await page.$('#open-agreement[href]'));
  await page.click('#open-settings');
  assert.deepEqual(await page.evaluate(() => ownedT15.tabs),[]);
  await changeLocal(hold,'withdrawn');
  await waitPhase(page, 'agreement-state', 'withdrawn');
  await changeLocal(lock,true);
  await changeLocal(view,{phase:'sync-pending'});
  await changeLocal(hold,undefined);
  await waitPhase(page, 'agreement-state', 'sync-pending');
  assert.ok(await page.$('#open-settings:not([href])'),'the re-sign is still pending');
  await changeLocal(view,signed);
  await waitPhase(page, 'agreement-state', 'unavailable');
  assert.ok(await page.$('#open-settings:not([href])'),'a stale accepted view cannot clear the lock');
  await changeLocal(lock,undefined);
  await waitPhase(page, 'agreement-state', 'accepted');
  await page.waitForSelector('#open-settings[href]');
  assert.equal((await detail(page,'open-chaoxing')).disabled,false);
  assert.ok(await page.evaluate(key => ownedT15.writes.every(write => !Object.hasOwn(write,key)), diagnosticsKey));

  await page.evaluate(() => { ownedT15.holdSave = true; ownedT15.failSave = true; });
  await page.click('#extension-enabled');
  await waitPhase(page,'extension-enabled-state','saving');
  await page.evaluate(() => {
    const key = 'common.settings.extension-enabled';
    ownedT15.values[key] = false;
    for (const listener of ownedT15.observers) listener({ [key]: { newValue: false } }, 'local');
    ownedT15.pendingSave.shift()();
  });
  await waitPhase(page,'extension-enabled-state','error');
  assert.match((await status(page,'extension-enabled-state')).text,/其他窗口更改.*重新读取/u);
  assert.equal((await detail(page,'extension-enabled')).disabled,true);
  await page.click('#extension-enabled-retry');
  await waitPhase(page,'extension-enabled-state','ready');
  assert.deepEqual(await detail(page,'extension-enabled'),{checked:false,disabled:false});

  const narrow = await measurePopup(page, '320 CSS px');
  assert.equal(narrow.width,320);
  await page.evaluate(() => { document.documentElement.style.zoom = '2'; });
  const zoom = await measurePopup(page, 'actual Chromium CSS zoom 200% in 320px');
  assert.equal(Number(zoom.scale),2);
  await page.focus('#extension-enabled'); await page.keyboard.press('Tab');
  assert.equal(await page.evaluate(() => document.activeElement.id), 'open-chaoxing');
  await page.keyboard.press('Tab');
  assert.equal(await page.evaluate(() => document.activeElement.id), 'open-settings');
  await page.keyboard.press('Tab');
  assert.equal(await page.evaluate(() => document.activeElement.id), 'open-agreement');
  await page.keyboard.press('Tab');
  assert.ok(await page.$('summary:focus'));
  assert.equal(await page.evaluate(() => ownedT15.tabs.length), 0, 'no external homepage was opened');
  t.diagnostic(JSON.stringify({ narrow, zoom, controls: 'keyboard+layout', preferenceParser: 'actual popup' }));

  await page.evaluate(() => { location.hash = 'native-fixture'; });
  await page.reload();
  await waitPhase(page, 'diagnostics-state', 'host-managed');
  assert.equal(await page.$eval('.local-links', el => el.hidden), true);
  assert.match((await status(page, 'agreement-state')).text, /Windows 客户端/u);
  assert.match(await page.$eval('#thinking-state', el => el.textContent), /Windows 客户端/u);
  assert.deepEqual(await snapshot(), [[], 0, []]);
});

test('real ordinary extension reload keeps older stored preferences and never rewrites them', { timeout: 110_000 }, async t => {
  const root = createTestDirectory('t15-popup-profile-upgrade');
  const ext = join(root,'extension'), profile = join(root,'profile');
  const baseline = process.env.CX_POPUP_BASELINE_DIST ? resolve(process.env.CX_POPUP_BASELINE_DIST) : dist;
  await cp(baseline, ext, { recursive:true });
  // Prevent agreement bootstrap from contacting any real provider even on an
  // Actions runner. Only the scratch package default is replaced.
  const blockOutbound = () => writeFile(join(ext,'extension-agreement-config.js'),
    "export const defaultBase = 'https://127.0.0.1:1';\n");
  await blockOutbound();
  let browser;
  t.after(async () => { await browser?.close(); });
  async function open() {
    browser = await puppeteer.launch({ headless:true, pipe:true, userDataDir:profile,
      enableExtensions:true, executablePath:process.env.CX_BROWSER_EXECUTABLE,
      timeout:25_000, protocolTimeout:18_000, defaultViewport:viewport,
      args:[...chromeArgs,'--load-extension=' + ext] });
    const worker = await browser.waitForTarget(t => t.type()==='service_worker' &&
      /^chrome-extension:\/\/[a-p]{32}\/extension-worker\.js$/u.test(t.url()), {timeout:22000});
    const page = await browser.newPage();
    const address = new URL('popup.html',worker.url()).href;
    await page.goto(address);
    return { page, address };
  }
  const previous = await open();
  await previous.page.evaluate(values => chrome.storage.local.set(values), preferences);
  assert.deepEqual(await previous.page.evaluate(keys => chrome.storage.local.get(keys),Object.keys(preferences)),preferences);
  await browser.close(); browser = undefined;
  await cp(dist,ext,{recursive:true});
  await blockOutbound();
  const next = await open();
  if (baseline !== dist) {
    // Replacing an unpacked directory while the browser is closed does not
    // reinstall its service worker. Exercise the explicit developer reload.
    const id = await browser.installExtension(ext);
    assert.equal(id, new URL(previous.address).hostname);
    next.page = await browser.newPage();
    await next.page.goto(next.address);
  }
  assert.equal(next.address,previous.address,'same profile and unpacked ID across builds');
  await waitPhase(next.page,'extension-enabled-state','ready');
  const result = await next.page.evaluate(keys => chrome.storage.local.get(keys),Object.keys(preferences));
  assert.deepEqual(result,preferences,'existing settings and unrelated value unchanged');
  assert.equal((await status(next.page,'extension-enabled-state')).text,'已关闭');
  await next.page.waitForFunction(() => document.querySelector('#thinking-state').textContent === '已开启（旧设置）');
  assert.deepEqual(await detail(next.page,'extension-enabled'),{checked:false,disabled:false});
  assert.equal(await next.page.$('#diagnostics-enabled'), null);
  assert.equal(await next.page.$$eval('[role="switch"]', switches => switches.length), 1);
  const settingsURL = new URL('extension-tiku-settings.html', next.address).href;
  const opening = browser.waitForTarget(t => t.type() === 'page' && t.url() === settingsURL, {timeout: 8500});
  await next.page.click('#open-settings');
  const settings = await (await opening).page();
  await settings.waitForSelector('.source-save:enabled', {timeout: 8000});
  assert.deepEqual(await settings.$$eval('.actions button', buttons => buttons.map(b=>b.textContent)),
    ['保存', '取消', '删除已保存的令牌', '跳转到网站']);
  assert.equal(await settings.$eval('.source-key', el=>el.value), '');
  assert.equal(await settings.$eval('#token-hint', el=>el.innerText), '尚未保存访问令牌。需要使用时，请输入令牌。');
  assert.equal(await settings.$eval('.source-clear', el=>el.disabled), true);
  assert.equal(await settings.evaluate(() => window.opener), null);
  t.diagnostic('actual MV3 local archive reopen and upgrade; baseline=' + (baseline === dist ? 'same build with old-format keys' : 'previous code'));
});

test('the toolbar sizes the packaged action popup from its content, not its initial narrow viewport', {
  skip: process.platform === 'linux' && !process.env.DISPLAY, timeout: 50_000
}, async t => {
  const root = createTestDirectory('popup-action');
  const ext = join(root, 'extension');
  await cp(dist, ext, { recursive: true });
  await writeFile(join(ext, 'extension-agreement-config.js'), "export const defaultBase = '';\n");
  const browser = await puppeteer.launch({ headless: false, pipe: true, enableExtensions: true, defaultViewport: null,
    userDataDir: join(root, 'profile'), executablePath: process.env.CX_BROWSER_EXECUTABLE,
    args: [...chromeArgs, '--load-extension=' + ext, '--window-size=1280,800'] });
  t.after(() => browser.close());
  const target = await browser.waitForTarget(t => t.type() === 'service_worker' && t.url().endsWith('/extension-worker.js'));
  const worker = await target.worker();
  await worker.evaluate(key => chrome.storage.local.set({ [key]: false }), enabledKey);
  const [tab] = await browser.pages();
  await tab.bringToFront();
  await worker.evaluate(() => chrome.action.openPopup());
  const url = new URL('popup.html', target.url()).href;
  const popup = await browser.waitForTarget(t => t.url() === url, { timeout: 8000 });
  const contexts = await worker.evaluate(() => chrome.runtime.getContexts({ contextTypes: ['POPUP'] }));
  assert.ok(contexts.some(c => c.documentUrl === url && c.tabId === -1));
  const cdp = await popup.createCDPSession();
  const result = await cdp.send('Runtime.evaluate', {
    expression: `(async () => {
      const get = s => document.querySelector(s);
      for (let i = 0; i < 80 && get('#extension-enabled-state')?.dataset.phase !== 'ready'; i++)
        await new Promise(resolve => setTimeout(resolve, 50));
      await document.fonts.ready;
      await new Promise(resolve => requestAnimationFrame(() => requestAnimationFrame(resolve)));
      const lines = id => Math.round(get(id).getBoundingClientRect().height / parseFloat(getComputedStyle(get(id)).lineHeight));
      get('#open-agreement').scrollIntoView({ block: 'nearest' });
      return { width: innerWidth, height: innerHeight, scrollWidth: document.documentElement.scrollWidth,
        title: lines('.title'), label: lines('#extension-title'), state: get('#extension-enabled-state')?.textContent,
        switchCount: document.querySelectorAll('[role="switch"]').length,
        bottom: get('#open-agreement').getBoundingClientRect().bottom };
    })()`, awaitPromise: true, returnByValue: true
  });
  assert.equal(result.exceptionDetails, undefined);
  const metrics = result.result.value;
  t.diagnostic(JSON.stringify(metrics));
  assert.ok(metrics.width >= 320 && metrics.scrollWidth <= metrics.width);
  assert.equal(metrics.title, 1);
  assert.equal(metrics.label, 1);
  assert.equal(metrics.switchCount, 1);
  assert.equal(metrics.state, '已关闭');
  assert.ok(metrics.bottom > 0 && metrics.bottom <= metrics.height + 1);
});
