import { cp, writeFile } from 'node:fs/promises';
import { join, resolve } from 'node:path';
import { createTestDirectory } from './temp-directory.mjs';
import { diagnosticBrowserArgs } from './local-diagnostic-page.mjs';

// The packaged panel starts only after extension-entry.js completes in the
// isolated MV3 world. A plain script tag cannot exercise this launch path.
export async function launchPanelBrowser(puppeteer, executablePath, service = 'http://127.0.0.1:9') {
  const extension = join(createTestDirectory('panel-browser'), 'extension');
  await cp(resolve('dist'), extension, { recursive: true });
  await writeFile(join(extension, 'extension-agreement-config.js'),
    'export const defaultBase = ' + JSON.stringify(service) + ';\n');
  const browser = await puppeteer.launch({
    headless: true, pipe: true, executablePath, protocolTimeout: 30000,
    enableExtensions: [extension], args: diagnosticBrowserArgs
  });
  try {
    await browser.waitForTarget(target => target.type() === 'service_worker'
      && target.url().endsWith('/extension-worker.js'), { timeout: 45000 });
    return browser;
  } catch (error) {
    await browser.close();
    throw error;
  }
}

let sequence = 0;
export async function openExtensionPanel(page, results, theme, responses = {}) {
  // Give each case a distinct origin in the extension's default browser
  // context. Only the owned HTML, explicit fixtures and bundled frames load.
  const url = 'https://a.chaoxing.com:' + (20000 + sequence++) + '/exam-ans/exam/list';
  await page.setRequestInterception(true);
  page.on('request', async request => {
    if (request.url() === url && request.isNavigationRequest()) {
      void request.respond({
        status: 200, contentType: 'text/html;charset=utf-8',
        body: '<!doctype html><html lang="zh-CN"><title>面板视觉回归</title><main aria-label="本机测试页面"></main></html>'
      });
    } else if (Object.hasOwn(responses, request.url())) {
      const fixture = responses[request.url()];
      const body = request.method() === 'OPTIONS' ? null : typeof fixture === 'function' ? await fixture(request) : fixture;
      if (page.isClosed()) return;
      void request.respond({
        status: 200, contentType: 'application/json', body: JSON.stringify(body),
        headers: {
          'Access-Control-Allow-Origin': '*', 'Access-Control-Allow-Methods': 'GET, OPTIONS',
          'Access-Control-Allow-Headers': 'Authorization, Content-Type, X-Client-Mode, X-Device-Id, X-Device-Instance'
        }
      });
    } else if (request.url().startsWith('chrome-extension://')) {
      void request.continue();
    } else {
      void request.abort();
    }
  });
  await page.evaluateOnNewDocument((rows, palette) => {
    if (window !== window.top) return;
    localStorage.setItem('common.work-results.results', JSON.stringify(rows));
    if (palette) localStorage.setItem('common.settings.windows-panel-theme', JSON.stringify(palette));
  }, results, theme);
  await page.goto(url);
  await page.waitForSelector('#panel-common-work-results[data-chaoxing-plus-theme]');
}
