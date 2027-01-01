import test from 'node:test';
import { createServer } from 'node:http';
import { once } from 'node:events';
import { createHash } from 'node:crypto';
import { diagnosticBrowserArgs } from './test-helpers/local-diagnostic-page.mjs';
import { launchPanelBrowser, openExtensionPanel } from './test-helpers/extension-panel-page.mjs';
import assert from 'node:assert/strict';
import { existsSync } from 'node:fs';
import { readFile } from 'node:fs/promises';
import { resolve } from 'node:path';
import { resolveTestPath } from './test-helpers/temp-directory.mjs';

// 判据 ①：七个页签都能点，**切走再切回滚动位置不变**。
//
// 为什么必须用真实 bundle + 真浏览器：
// 滚动位置保留靠的是 `createPanelTabPanel` 的 `display:none`（节点不销毁 → scrollTop 自然保留）。
// 在假 DOM 里 `scrollTop` 恒为 0，断言「切回来还是 0」恒真 —— 那是假钉子。
// 这里必须真的把列表滚起来、真的点页签、真的量 scrollTop。

const root = resolveTestPath('.');
const EXTENSION_BUNDLE = resolve(root, 'dist/chaoxing-plus.js');
const WINDOWS_BUNDLE = resolve(root, 'dist-windows/chaoxing-plus.windows.js');
const BOOTSTRAP = resolve(root, 'windows/share-file/windows-bootstrap.js');
const PANEL = '#panel-common-work-results';
const EXAM_URL = 'https://a.chaoxing.com/exam-ans/exam/list';

// The extension reads its own settings. Keep the entire test local and use
// the real settings form with an already accepted synthetic agreement.
async function startPanelService(t) {
  const body = '本机界面测试。';
  const deviceId = '7075530c-7398-40eb-b5b1-9f1ce331f762';
  const status = { deviceId, version: 'v1', content_hash: createHash('sha256').update(body).digest('hex'), needsAcceptance: false };
  const service = createServer((req, res) => {
    res.setHeader('Access-Control-Allow-Origin', '*');
    res.setHeader('Access-Control-Allow-Headers', 'Content-Type, Authorization, X-Client-Mode, X-Agreement-Device, X-Device-Id, X-Device-Instance');
    res.setHeader('Access-Control-Allow-Methods', 'GET, POST, OPTIONS');
    if (req.method === 'OPTIONS') return res.writeHead(204).end();
    const path = req.url.split('?')[0];
    const reply = (value, code = 200) => res.writeHead(code, { 'Content-Type': 'application/json' }).end(JSON.stringify(value));
    if (path === '/api/agreements/devices') return reply({ deviceId, deviceCredential: 'agd_' + 'a'.repeat(43) }, 201);
    if (path === '/api/agreements/status') return reply(status);
    if (path === '/api/agreements/current') return reply({
      ...status, type: 'user_agreement', body, summary: '本机演练', publishedAt: '2026-12-01T00:00:00Z'
    });
    return reply({}, 404);
  });
  service.listen(0, '127.0.0.1');
  await once(service, 'listening');
  t.after(() => { service.closeAllConnections(); service.close(); });
  return 'http://127.0.0.1:' + service.address().port;
}

async function openStatusPanel(browser, base, readSeries = value => value) {
  const target = await browser.waitForTarget(t => t.type() === 'service_worker' && t.url().endsWith('/extension-worker.js'));
  const worker = await target.worker();
  await worker.evaluate(() => chrome.storage.local.set({ hasPromptedDeepThinking: true, deepThinkingEnabled: false }));
  const settings = await browser.newPage();
  await settings.goto(new URL('extension-tiku-settings.html', target.url()).href);
  await settings.waitForSelector('.source-key:enabled');
  await settings.type('.source-key', 'synthetic-status-key');
  await settings.click('.source-save');
  await settings.waitForFunction(() => document.querySelector('.source-status').textContent.includes('已确认'));
  await settings.close();

  const now = Date.now();
  const timing = { asOf: new Date(now).toISOString(), restartedAt: new Date(now - 86400000).toISOString() };
  const sample = { totalRequests: 3, successRequests: 3, avgLatencyMs: 80 };
  const page = await browser.newPage();
  await page.setViewport({ width: 1100, height: 900, deviceScaleFactor: 1 });
  await openExtensionPanel(page, FIXTURE_RESULTS, undefined, {
    [base + '/api/service-status/summary']: {
      ...timing, status: 'healthy', windowMinutes: 5, retained: 288, endpoints: { search: { ...sample, samples: 5 } }
    },
    [base + '/api/service-status/series']: request => readSeries({
      ...timing, latestSampleAt: timing.asOf,
      searchPoints: Array.from({ length: 288 }, (_, index) => ({ minute: Math.floor(now / 60000) - index * 5, ...sample }))
    }, request)
  });
  await page.waitForSelector(PANEL + ' [data-cx-panel-tab]');
  return page;
}

// 结果条数必须足够多，让 `[data-work-results-list]`（maxHeight 260px）真的可滚动。
const FIXTURE_RESULTS = Array.from({ length: 24 }, (_, index) => ({
  question: `滚动位置回归题 ${index + 1}`,
  type: 'single',
  requested: true,
  resolved: true,
  finish: true,
  searchInfos: [{ name: 'tikuAdapter', results: [[`滚动位置回归题 ${index + 1}`, '选项 A', {}]] }]
}));

let browser;

async function openWindowsPanel() {
  const context = await browser.createBrowserContext();
  const page = await context.newPage();
  page.setDefaultTimeout(20000);
  await page.setViewport({ width: 1100, height: 900, deviceScaleFactor: 1 });
  await page.setRequestInterception(true);
  page.on('request', (request) => {
    if (request.isNavigationRequest()) {
      void request.respond({
        status: 200,
        contentType: 'text/html; charset=utf-8',
        body: '<!doctype html><html><head><title>模拟考试页</title></head><body><main>模拟考试页面</main></body></html>'
      });
      return;
    }
    void request.abort();
  });
  await page.goto(EXAM_URL);
  await page.evaluate(() => { localStorage.clear(); });
  const bootstrapSource = await readFile(BOOTSTRAP, 'utf8');
  const windowsBundle = await readFile(WINDOWS_BUNDLE, 'utf8');
  await page.evaluate(({ bootstrap, config, results }) => {
    window.__CX_WIN_INSTANCE__ = 'status-scroll';
    window.__CX_WIN_CONFIG_JSON__ = config;
    (0, eval)(bootstrap);
    localStorage.setItem('common.work-results.results', JSON.stringify(results));
  }, {
    bootstrap: bootstrapSource,
    config: {
      'common.settings.extension-enabled': true,
      'common.settings.windows-panel-enabled': true,
      'common.settings.windows-no-disk-write': false,
      'common.settings.windows-panel-collapsed': false,
    },
    results: FIXTURE_RESULTS
  });
  await page.addScriptTag({ content: windowsBundle });
  await page.waitForSelector(PANEL + ' [data-cx-exam-assistant]', { timeout: 20000 });
  return { page, context };
}

test('七个页签都能点，切走再切回滚动位置不变', async (t) => {
  if (!existsSync(EXTENSION_BUNDLE)) {
    return t.skip('dist 未构建（先 npm run build）');
  }
  const executablePath = process.env.CX_BROWSER_EXECUTABLE;
  if (!executablePath) return t.skip('未设置 CX_BROWSER_EXECUTABLE');

  const puppeteer = (await import('puppeteer-core')).default;
  const base = await startPanelService(t);
  browser = await launchPanelBrowser(puppeteer, executablePath, base);

  try {
    const page = await openStatusPanel(browser, base);
    try {
      const tabs = await page.$$eval('[data-cx-panel-tab]', nodes =>
        nodes.map(node => [node.dataset.cxPanelTab, node.textContent]));
      assert.deepEqual(tabs, [
        ['overview', '结果'], ['tiku', '题库配置'], ['status', '题库状态'], ['cache', '缓存'],
        ['study', '学习设置'], ['answer', '答题设置'], ['agreement', '用户协议']
      ]);
      // The panel deduplicates in-flight refreshes. Finish the request for
      // each visit before leaving, so the next visit observes its own GET.
      const selectStatus = async () => {
        const [response] = await Promise.all([
          page.waitForResponse(r => r.url() === base + '/api/service-status/series' &&
            r.request().method() === 'GET', { timeout: 10000 }),
          page.click('[data-cx-panel-tab="status"]')
        ]);
        assert.equal(response.status(), 200);
        await page.waitForNetworkIdle({ idleTime: 150, timeout: 10000 });
      };
      const tabIds = tabs.map(([id]) => id);
      for (const id of tabIds) {
        if (id === 'status') await selectStatus();
        else await page.click(`[data-cx-panel-tab="${id}"]`);
        await page.waitForFunction(({ selector, tab }) => {
          const panel = document.querySelector(selector)?.querySelector(`[data-cx-panel-tab-panel="${tab}"]`);
          return Boolean(panel && panel.getClientRects().length > 0);
        }, { timeout: 5000 }, { selector: PANEL, tab: id });
        const visible = await page.evaluate((selector) => Array.from(
          document.querySelector(selector).querySelectorAll('[data-cx-panel-tab-panel]')
        ).filter((node) => node.getClientRects().length > 0).map((node) => node.dataset.cxPanelTabPanel), PANEL);
        assert.deepEqual(visible, [id], `点「${id}」后只应有它可见，实际 ${JSON.stringify(visible)}`);
      }

      // ---- 判据 ①：滚动位置保持 ----
      await page.click('[data-cx-panel-tab="overview"]');
      await page.waitForFunction((selector) => {
        const panel = document.querySelector(selector)?.querySelector('[data-cx-panel-tab-panel="overview"]');
        return Boolean(panel && panel.getClientRects().length > 0);
      }, { timeout: 5000 }, PANEL);

      // 先切到「题目列表」视图：数值视图下整个列表只有一行按钮，scrollHeight == clientHeight，
      // 根本滚不动（实测 scrollHeight=130 / clientHeight=130），断言「切回来还在原位」会恒真。
      // 题目列表视图渲染 24 个卡片，配合 applyScrollPaneStyle(list, 260) 才真的可滚。
      //
      // 注意目标容器是 `[data-work-results-list]` 而**不是**面板 root：
      // 切页签时 `pendingTabScrollReset` 会把 root / body 的 scrollTop 归零（设计如此，
      // 避免新页签停在半截），只有各 tab 内部容器的滚动位置才是「切回来不变」的对象。
      await page.evaluate((selector) => {
        const panel = document.querySelector(selector);
        const button = Array.from(panel.querySelectorAll('button'))
          .find((node) => node.textContent === '切换为题目列表');
        if (!button) throw new Error('找不到「切换为题目列表」按钮');
        button.click();
      }, PANEL);
      await page.waitForFunction((selector) => {
        const list = document.querySelector(selector).querySelector('[data-work-results-list="true"]');
        return Boolean(list && list.children.length >= 20);
      }, { timeout: 10000 }, PANEL);

      const scrolled = await page.evaluate((selector) => {
        const list = document.querySelector(selector).querySelector('[data-work-results-list="true"]');
        const maxScroll = list.scrollHeight - list.clientHeight;
        list.scrollTop = Math.min(120, maxScroll);
        return { maxScroll, afterScroll: list.scrollTop, items: list.children.length };
      }, PANEL);

      assert.ok(scrolled.items >= 20, `题目列表视图必须有足够条目，实际 ${scrolled.items}`);
      assert.ok(scrolled.maxScroll > 0, `列表必须可滚动，实际 maxScroll=${scrolled.maxScroll}`);
      assert.ok(scrolled.afterScroll > 0,
        `列表必须真的滚起来（maxScroll=${scrolled.maxScroll}），否则「切回来还在原位」是恒真断言`);

      // 切到 status，再切回 overview。
      await selectStatus();
      await page.waitForFunction((selector) => {
        const panel = document.querySelector(selector)?.querySelector('[data-cx-panel-tab-panel="status"]');
        return Boolean(panel && panel.getClientRects().length > 0);
      }, { timeout: 5000 }, PANEL);
      await page.click('[data-cx-panel-tab="overview"]');
      await page.waitForFunction((selector) => {
        const panel = document.querySelector(selector)?.querySelector('[data-cx-panel-tab-panel="overview"]');
        return Boolean(panel && panel.getClientRects().length > 0);
      }, { timeout: 5000 }, PANEL);

      const restored = await page.evaluate((selector) => {
        const list = document.querySelector(selector).querySelector('[data-work-results-list="true"]');
        return {
          scrollTop: list ? list.scrollTop : -1,
          maxScroll: list ? list.scrollHeight - list.clientHeight : -1,
          items: list ? list.children.length : -1
        };
      }, PANEL);

      assert.equal(restored.scrollTop, scrolled.afterScroll,
        `切走再切回应保留滚动位置（scrollTop 应为 ${scrolled.afterScroll}），实际 ${restored.scrollTop}`);
      // 交叉验证：切回来后列表仍可滚（证明不是内容变短导致 scrollTop 被夹到某个值）。
      assert.ok(restored.maxScroll > 0 && restored.items >= 20,
        `切回来后列表必须仍是同一个可滚动的长列表，实际 maxScroll=${restored.maxScroll} items=${restored.items}`);

      await selectStatus();

      // 普通用户只看搜题接口。单行 288 格色带展开后可查看每分钟的样本。
      const band = PANEL + ' [data-cx-status-band="search"]';
      await page.waitForSelector(band + ' [data-cx-status-coverage="traffic"]', { timeout: 10000 });
      await page.focus(PANEL + ' [data-cx-status-search] button');
      await page.keyboard.press('Tab');
      await page.waitForSelector(band + '[aria-expanded="true"]', { timeout: 5000 });
      await page.keyboard.press('End');
      const status = await page.$eval(PANEL + ' [data-cx-status-panel]', root => {
        const strip = root.querySelector('[data-cx-status-band]');
        return {
          mode: root.dataset.cxStatusMode,
          heading: root.querySelector('[data-cx-status-search]').textContent,
          count: strip.querySelectorAll('[data-cx-status-bucket]').length,
          wrap: getComputedStyle(strip).flexWrap,
          detail: root.querySelector('[data-cx-status-bucket-detail]').textContent,
          minutes: root.querySelector('[data-cx-status-zoom]:not([hidden]) [aria-label="真实分钟观测"]')?.children.length,
          globalSummary: Boolean(root.querySelector('[data-cx-status-summary], [data-cx-status-minutes]'))
        };
      });
      assert.equal(status.mode, 'search');
      assert.match(status.heading, /搜题接口.*正常/);
      assert.equal(status.count, 288);
      assert.equal(status.wrap, 'nowrap');
      assert.match(status.detail, /全部成功.*3 次请求/);
      assert.equal(status.minutes, 5);
      assert.equal(status.globalSummary, false);
      const controls = await page.$eval(PANEL + ' [data-cx-status-panel]', root => ({
        focus: getComputedStyle(document.activeElement).outlineStyle,
        heights: Array.from(root.querySelectorAll('button'), button => button.getBoundingClientRect().height)
      }));
      assert.notEqual(controls.focus, 'none');
      assert.ok(controls.heights.every(height => height >= 32), JSON.stringify(controls.heights));
    } finally {
      await page.close();
    }
  } finally {
    await browser?.close();
    browser = undefined;
  }
});

test('状态页异步更新保留正在阅读的时段和焦点，用户离开后不抢焦点', { timeout: 45000 }, async t => {
  if (!existsSync(EXTENSION_BUNDLE) || !process.env.CX_BROWSER_EXECUTABLE) {
    return t.skip('需要构建好的扩展及 CX_BROWSER_EXECUTABLE');
  }
  const base = await startPanelService(t);
  const puppeteer = (await import('puppeteer-core')).default;
  const browser = await launchPanelBrowser(puppeteer, process.env.CX_BROWSER_EXECUTABLE, base);
  let pending;
  t.after(() => {
    pending?.gate.resolve();
    return browser.close();
  });
  const band = PANEL + ' [data-cx-status-band="search"]';
  const detail = PANEL + ' [data-cx-status-bucket-detail]';
  const refresh = PANEL + ' [data-cx-status-search] button';
  const statusTab = PANEL + ' [data-cx-panel-tab="status"]';
  const resultsTab = PANEL + ' [data-cx-panel-tab="overview"]';
  const url = base + '/api/service-status/series';
  const page = await openStatusPanel(browser, base, async (value, request) => {
    if (!pending) return value;
    const { gate, started, delay, minutes, requests } = pending;
    started.resolve(request);
    // Wait for user interaction as well as the simulated response time.
    await Promise.all([gate.promise, new Promise(resolve => setTimeout(resolve, delay))]);
    const at = new Date(Date.parse(value.asOf) + minutes * 60000).toISOString();
    return { ...value, asOf: at, latestSampleAt: requests === 0 ? null : at, searchPoints: requests === 0 ? [] :
      value.searchPoints.map(p => ({ ...p, minute: p.minute + minutes, totalRequests: requests, successRequests: requests })) };
  });
  const begin = async (trigger, minutes, requests, delay = 0) => {
    // The keyboard-opened magnifier can cover the refresh button. Dismiss it
    // before clicking, then return to the band while the response is held.
    if (trigger === refresh && await page.$(band + '[aria-expanded="true"]')) {
      await page.keyboard.press('Escape');
      await page.waitForSelector(band + '[aria-expanded="false"]', { timeout: 5000 });
    }
    const gate = Promise.withResolvers();
    // Puppeteer serializes request listeners. A later waitForRequest cannot
    // observe the held request until this fixture has already released it.
    const started = Promise.withResolvers();
    pending = { gate, started, minutes, requests, delay };
    const timer = setTimeout(() => started.reject(new Error('No history request for ' + trigger)), 8000);
    const [request] = await Promise.all([started.promise, page.click(trigger)]).finally(() => clearTimeout(timer));
    assert.equal(request.url(), url);
    assert.equal(request.method(), 'GET');
    return async () => {
      // The fixture cannot respond before this point. Listen only for the
      // request we actually started and await the result immediately.
      const response = page.waitForResponse(r => r.request() === request, { timeout: 8000 });
      gate.resolve();
      assert.equal((await response).status(), 200);
      pending = undefined;
      await page.waitForNetworkIdle({ idleTime: 150, timeout: 5000 });
    };
  };
  const inspect = () => page.$eval(band, node => ({
    expanded: node.getAttribute('aria-expanded'),
    focused: node === document.activeElement,
    interval: document.getElementById(node.getAttribute('aria-describedby')).textContent.split(' · ')[0]
  }));
  const focusBand = async () => {
    await page.focus(refresh);
    await page.keyboard.press('Tab');
    await page.waitForSelector(band + '[aria-expanded="true"]', { timeout: 5000 });
  };
  await page.click(statusTab);
  await page.waitForSelector(band + ' [data-cx-status-coverage="traffic"]', { timeout: 10000 });
  await page.click(resultsTab);
  const finish = await begin(statusTab, 5, 7, 600);
  await focusBand();
  await page.keyboard.press('Home');
  await page.keyboard.press('ArrowRight');
  const before = await inspect();
  assert.equal(before.focused, true);
  const previous = await page.$(band);
  await finish();
  await page.waitForFunction(sel => document.querySelector(sel)?.textContent.includes('7 次请求'), { timeout: 8000 }, detail);
  assert.deepEqual(await inspect(), before, '窗口推进五分钟后，选中的是同一个时段而非同一格序号');
  assert.equal(await previous.evaluate(node => node.isConnected), true);
  await previous.dispose();

  const empty = await begin(refresh, 5, 0);
  await focusBand();
  await page.keyboard.press('Home');
  await empty();
  assert.deepEqual(await inspect(), before);
  assert.match(await page.$eval(detail, node => node.textContent), /暂无采样/);
  assert.equal(await page.$$eval(band + ' [data-cx-status-coverage="traffic"]', cells => cells.length), 0);

  const expired = await begin(refresh, 10, 9);
  await focusBand();
  await page.keyboard.press('Home');
  await expired();
  const current = await inspect();
  assert.ok(current.focused && current.expanded === 'true');
  const latest = await page.$$eval(band + ' [data-cx-status-bucket]', cells => cells.at(-1).title.split(' · ')[0]);
  assert.equal(current.interval, latest, '完整移出 24 小时窗口的时段回退到最新一格');
  assert.match(await page.$eval(detail, node => node.textContent), /9 次请求/);

  const leave = await begin(refresh, 10, 11);
  await focusBand();
  await page.keyboard.press('Escape');
  await page.focus(refresh);
  await leave();
  assert.equal((await inspect()).expanded, 'false');
  assert.ok(await page.$eval(refresh, button => button === document.activeElement));

  const switchTab = await begin(refresh, 15, 13);
  await page.click(resultsTab);
  await page.focus(resultsTab);
  await switchTab();
  assert.ok(await page.$eval(resultsTab, button =>
    button === document.activeElement && button.getAttribute('aria-selected') === 'true'));
});

test('Windows 端只显示考试答题助手四区，长答题结果仍可滚动', async (t) => {
  if (!existsSync(WINDOWS_BUNDLE)) return t.skip('dist-windows 未构建（先 npm run build:windows）');
  const executablePath = process.env.CX_BROWSER_EXECUTABLE;
  if (!executablePath) return t.skip('未设置 CX_BROWSER_EXECUTABLE');

  const puppeteer = (await import('puppeteer-core')).default;
  browser = await puppeteer.launch({
    headless: true,
    executablePath,
    protocolTimeout: 30000,
    args: diagnosticBrowserArgs
  });

  try {
    const { page, context } = await openWindowsPanel();
    try {
      const layout = await page.evaluate((selector) => {
        const root = document.querySelector(selector);
        return {
          tabs: root.querySelectorAll('[data-cx-panel-tab]').length,
          panels: root.querySelectorAll('[data-cx-panel-tab-panel]').length,
          assistant: Boolean(root.querySelector('[data-cx-exam-assistant]')),
          sections: Array.from(root.querySelectorAll('[data-cx-exam-section]')).map((node) => node.dataset.cxExamSection),
          displays: Array.from(root.querySelectorAll('[data-cx-exam-display]')).map((node) => node.dataset.cxExamDisplay),
          status: root.querySelector('[data-cx-panel-status]')?.textContent ?? '',
          progress: Array.from(root.querySelectorAll('[data-cx-exam-display]')).map((node) => node.textContent),
          text: root.textContent,
          items: root.querySelectorAll('[data-work-results-list="true"] > *').length
        };
      }, PANEL);
      assert.equal(layout.assistant, true);
      assert.equal(layout.tabs, 0, 'Windows 考试助手不再保留页签');
      assert.equal(layout.panels, 0, 'Windows 考试助手不再保留配置/状态页签内容');
      assert.deepEqual(layout.sections, ['status', 'displays', 'results']);
      assert.deepEqual(layout.displays, ['答题显示', '搜题显示']);
      assert.match(layout.status, /已完成/);
      assert.match(layout.progress[0], /答题显示.*24\/24.*已答题/);
      assert.match(layout.progress[1], /搜题显示.*24\/24.*已搜题/);
      assert.match(layout.text, /答题结果/);
      for (const removed of ['题库配置', '题库状态', '暂停答题', '继续答题', '清空结果', '重答本题', '答题设置', '缓存题目']) {
        assert.equal(layout.text.includes(removed), false, `Windows 考试助手不应显示 ${removed}`);
      }
      assert.equal(layout.items, 24, '答题结果应直接渲染为题目列表，不依赖已移除的切换按钮');

      const scrolled = await page.evaluate((selector) => {
        const root = document.querySelector(selector);
        const rect = root.getBoundingClientRect();
        const list = root.querySelector('[data-work-results-list="true"]');
        const detail = root.querySelector('[data-cx-exam-detail="true"]');
        const maxScroll = list.scrollHeight - list.clientHeight;
        list.scrollTop = Math.min(120, maxScroll);
        return {
          rootScrollOverflow: root.scrollHeight - root.clientHeight,
          rootBottom: Math.round(rect.bottom),
          viewportHeight: window.innerHeight,
          detailVisible: Boolean(detail && detail.getBoundingClientRect().height > 0 && detail.getBoundingClientRect().bottom <= window.innerHeight),
          maxScroll,
          afterScroll: list.scrollTop,
          items: list.children.length
        };
      }, PANEL);
      assert.ok(scrolled.rootScrollOverflow <= 1,
        `Windows 考试面板外层不应需要滚动，实际 scrollOverflow=${scrolled.rootScrollOverflow}`);
      assert.ok(scrolled.rootBottom <= scrolled.viewportHeight,
        `Windows 考试面板底边不应超出视口，bottom=${scrolled.rootBottom} viewport=${scrolled.viewportHeight}`);
      assert.equal(scrolled.detailVisible, true, '选中题目的答案详情区必须在视口内完整可见');
      assert.ok(scrolled.maxScroll > 0, `24 题长列表时左栏题目列表必须可内部滚动，实际 maxScroll=${scrolled.maxScroll}`);
      assert.ok(scrolled.afterScroll > 0 && scrolled.items === 24,
        `答题结果列表必须真的滚起来，实际 ${JSON.stringify(scrolled)}`);

      // 验证 1280×720（含 1080p@150% DPI）下外层零滚动且完整显示。
      await page.setViewport({ width: 1280, height: 720 });
      const hd = await page.evaluate((selector) => {
        const root = document.querySelector(selector);
        const rect = root.getBoundingClientRect();
        return {
          overflow: root.scrollHeight - root.clientHeight,
          bottom: Math.round(rect.bottom),
          viewportHeight: window.innerHeight
        };
      }, PANEL);
      assert.ok(hd.overflow <= 1 && hd.bottom <= hd.viewportHeight,
        `1280x720 下外层面板必须完整免滚显示，实际 ${JSON.stringify(hd)}`);
    } finally {
      await context.close();
    }
  } finally {
    await browser?.close();
    browser = undefined;
  }
});
