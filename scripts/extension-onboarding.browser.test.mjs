import test from 'node:test';
import assert from 'node:assert/strict';
import { createServer } from 'node:http';
import { once } from 'node:events';
import { cp, writeFile } from 'node:fs/promises';
import { join, resolve } from 'node:path';
import { setTimeout as sleep } from 'node:timers/promises';
import puppeteer from 'puppeteer';
import { createTestDirectory } from './test-helpers/temp-directory.mjs';

const ONBOARDING_KEY = 'extension.onboarding.v1';

async function readGuide(page) {
  return page.evaluate(() => {
    const host = document.getElementById('cx-plus-onboarding');
    const root = host?.shadowRoot;
    if (!host || !root) return null;
    const dialog = root.querySelector('[data-cx-onboarding="dialog"]');
    const title = root.querySelector('[data-cx-onboarding-title]');
    const description = root.querySelector('[data-cx-onboarding-description]');
    const points = [...root.querySelectorAll('[data-cx-onboarding-points] li')].map(node => node.textContent);
    const next = root.querySelector('[data-cx-onboarding-action="next"]');
    const back = root.querySelector('[data-cx-onboarding-action="back"]');
    const actions = root.querySelector('[data-cx-onboarding-actions]');
    const status = root.querySelector('[data-cx-onboarding-status]');
    const card = root.querySelector('.card');
    const rect = card?.getBoundingClientRect();
    const step = root.querySelector('[data-cx-onboarding-step-label]');
    return {
      host: true,
      open: Boolean(dialog?.hasAttribute('open')),
      title: title?.textContent ?? '',
      description: description?.textContent ?? '',
      points,
      step: step?.textContent ?? '',
      next: next?.textContent ?? '',
      nextDisabled: Boolean(next?.disabled),
      backHidden: Boolean(back?.hidden),
      backDisabled: Boolean(back?.disabled),
      actionsHidden: Boolean(actions?.hidden),
      status: status?.textContent ?? '',
      viewport: { width: innerWidth, height: innerHeight },
      card: rect ? { left: rect.left, top: rect.top, right: rect.right, bottom: rect.bottom, width: rect.width, height: rect.height } : null,
      horizontalOverflow: document.documentElement.scrollWidth > innerWidth
    };
  });
}

async function clickGuideAction(page, action) {
  const point = await page.evaluate(action => {
    const root = document.getElementById('cx-plus-onboarding')?.shadowRoot;
    const button = root?.querySelector(`[data-cx-onboarding-action="${action}"]`);
    if (!button || button.hidden || button.disabled) return null;
    const rect = button.getBoundingClientRect();
    return { x: rect.left + rect.width / 2, y: rect.top + rect.height / 2 };
  }, action);
  assert.ok(point, `guide action ${action} must be visible and enabled`);
  await page.mouse.click(point.x, point.y);
}

async function waitForGuide(page, title) {
  await page.waitForFunction(expected => {
    const root = document.getElementById('cx-plus-onboarding')?.shadowRoot;
    const dialog = root?.querySelector('[data-cx-onboarding="dialog"]');
    const heading = root?.querySelector('[data-cx-onboarding-title]')?.textContent;
    return Boolean(dialog?.hasAttribute('open') && (!expected || heading === expected));
  }, { timeout: 12000 }, title);
  return readGuide(page);
}

test('packaged MV3 guides a fresh browser on the first main-site open, persists completion and never repeats', {
  timeout: 90000
}, async t => {
  const scratch = createTestDirectory('extension-onboarding-browser');
  const extension = join(scratch, 'extension');
  await cp(resolve('dist'), extension, { recursive: true });
  // Point the agreement/status clients at a local dead route; onboarding must
  // not wait for agreement or any network confirmation.
  await writeFile(join(extension, 'extension-agreement-config.js'),
    'export const defaultBase = "http://127.0.0.1:9";\nexport const ordinaryNative = false;\nexport const d04ProviderOrigin = "";\n');
  const server = createServer((req, res) => {
    res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8' });
    res.end('<!doctype html><meta charset="utf-8"><title>Owned onboarding fixture</title>'
      + '<style>html{font-size:27px}body{min-height:2000px;margin:0;padding:24px;background:#eef4ff}</style>'
      + '<main data-page="' + req.url + '">本地引导夹具</main>');
  });
  server.listen(0, '127.0.0.1');
  await once(server, 'listening');
  const port = server.address().port;
  let browser;
  t.after(async () => {
    try { await browser?.close(); } finally {
      server.closeAllConnections();
      await new Promise(done => server.close(done));
    }
  });
  browser = await puppeteer.launch({
    headless: true, pipe: true, executablePath: process.env.CX_BROWSER_EXECUTABLE,
    userDataDir: join(scratch, 'profile'), enableExtensions: [extension],
    args: ['--disable-background-networking', '--disable-component-update', '--no-proxy-server',
      '--host-resolver-rules=MAP www.chaoxing.com 127.0.0.1, MAP fixture.chaoxing.com 127.0.0.1, MAP * ~NOTFOUND, EXCLUDE localhost',
      ...(process.platform === 'linux' && process.getuid?.() === 0 ? ['--no-sandbox'] : [])]
  });
  const worker = await browser.waitForTarget(target => target.type() === 'service_worker'
    && target.url().endsWith('/extension-worker.js'), { timeout: 15000 });
  const extensionOrigin = worker.url().slice(0, worker.url().lastIndexOf('/'));
  const popup = async () => {
    const page = await browser.newPage();
    await page.goto(extensionOrigin + '/popup.html', { waitUntil: 'domcontentloaded' });
    return page;
  };

  // Subdomains are not this first-open guide target even with fresh storage.
  const subpage = await browser.newPage();
  await subpage.bringToFront();
  await subpage.goto(`http://fixture.chaoxing.com:${port}/subpage`, { waitUntil: 'domcontentloaded' });
  await sleep(600);
  assert.equal(await subpage.evaluate(() => Boolean(document.getElementById('cx-plus-onboarding'))), false);
  await subpage.close();

  const page = await browser.newPage();
  await page.bringToFront();
  await page.goto(`http://www.chaoxing.com:${port}/`, { waitUntil: 'domcontentloaded' });
  let guide = await waitForGuide(page, '扩展已成功加载');
  assert.equal(guide.step, '1 / 3');
  assert.equal(guide.open, true);
  assert.equal(guide.backHidden, true);
  assert.equal(guide.next, '下一步');
  assert.match(guide.description, /超星学习助手/);
  assert.ok(guide.points.length >= 2);
  assert.equal(guide.actionsHidden, true);
  const panel = await page.$('#panel-common-work-results');
  assert.ok(panel, 'a pending first-run guide must not block panel initialization');
  assert.equal(await page.evaluate(() => document.querySelectorAll('#panel-common-work-results').length), 1);

  await page.setViewport({ width: 320, height: 480 });
  await sleep(100);
  guide = await readGuide(page);
  assert.ok(guide.card && guide.card.left >= 0 && guide.card.top >= 0
    && guide.card.right <= 320.5 && guide.card.bottom <= 480.5, JSON.stringify(guide.card));
  assert.equal(guide.horizontalOverflow, false);
  await page.setViewport({ width: 1024, height: 720 });

  await clickGuideAction(page, 'next');
  guide = await waitForGuide(page, '配置题库与访问令牌');
  assert.equal(guide.step, '2 / 3');
  assert.equal(guide.backHidden, false);
  assert.equal(guide.actionsHidden, false);
  assert.match(guide.points.join('\n'), /题库设置/);
  assert.match(guide.points.join('\n'), /访问令牌/);

  await clickGuideAction(page, 'settings');
  const settingsTarget = await browser.waitForTarget(target => target.type() === 'page'
    && target.url() === extensionOrigin + '/extension-tiku-settings.html', { timeout: 5000 });
  const settingsPage = await settingsTarget.page();
  assert.ok(settingsPage);
  await settingsPage.close();
  await page.bringToFront();
  await page.waitForFunction(() => {
    const root = document.getElementById('cx-plus-onboarding')?.shadowRoot;
    return root?.querySelector('[data-cx-onboarding-status]')?.textContent.includes('题库设置');
  }, { timeout: 5000 });

  await clickGuideAction(page, 'next');
  guide = await waitForGuide(page, '开始使用');
  assert.equal(guide.step, '3 / 3');
  assert.equal(guide.next, '开始使用');
  assert.match(guide.points.join('\n'), /启用扩展/);
  assert.match(guide.points.join('\n'), /未配置访问令牌/);

  await clickGuideAction(page, 'next');
  await page.waitForFunction(() => !document.getElementById('cx-plus-onboarding'), { timeout: 8000 });
  assert.equal(await panel.evaluate(node => node === document.getElementById('panel-common-work-results')
    && document.querySelectorAll('#panel-common-work-results').length === 1), true,
    'completing the first-run guide keeps the original panel without mounting a duplicate');
  await panel.dispose();

  const control = await popup();
  const stored = await control.evaluate(key => chrome.storage.local.get(key), ONBOARDING_KEY);
  assert.equal(stored[ONBOARDING_KEY], 'complete');
  await control.close();

  await page.bringToFront();
  await page.reload({ waitUntil: 'domcontentloaded' });
  await page.waitForSelector('#panel-common-work-results', { timeout: 12000 });
  await sleep(500);
  assert.equal(await page.evaluate(() => Boolean(document.getElementById('cx-plus-onboarding'))), false,
    'a completed guide is not shown on later opens');

  const second = await browser.newPage();
  await second.bringToFront();
  await second.goto(`http://www.chaoxing.com:${port}/base`, { waitUntil: 'domcontentloaded' });
  await second.waitForSelector('#panel-common-work-results', { timeout: 12000 });
  await sleep(500);
  assert.equal(await second.evaluate(() => Boolean(document.getElementById('cx-plus-onboarding'))), false,
    'a completed guide is not shown in another tab');
  await second.close();

  // Clearing the persisted record simulates a fresh first open; skipping still
  // dismisses permanently and returns the extension runtime to normal work.
  const reset = await popup();
  await reset.evaluate(key => chrome.storage.local.remove(key), ONBOARDING_KEY);
  await reset.close();
  await page.bringToFront();
  await page.reload({ waitUntil: 'domcontentloaded' });
  guide = await waitForGuide(page, '扩展已成功加载');
  assert.equal(guide.open, true);
  await clickGuideAction(page, 'skip');
  await page.waitForFunction(() => !document.getElementById('cx-plus-onboarding'), { timeout: 8000 });
  await page.waitForSelector('#panel-common-work-results', { timeout: 12000 });
  const check = await popup();
  assert.equal((await check.evaluate(key => chrome.storage.local.get(key), ONBOARDING_KEY))[ONBOARDING_KEY], 'complete');
  await check.close();
});

