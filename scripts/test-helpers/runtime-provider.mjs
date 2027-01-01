import assert from 'node:assert/strict';
import { createHash } from 'node:crypto';
import { once } from 'node:events';
import { createServer } from 'node:http';

const token = 'tk_synthetic_runtime_fixture';
const body = '本地课程界面回归专用协议。';
const publishedAt = '2026-12-01T00:00:00Z';
const deviceId = '7075530c-7398-40eb-b5b1-9f1ce331f762';
const credential = 'agd_' + 'a'.repeat(43);
const status = {
  deviceId, version: 'v-local', content_hash: createHash('sha256').update(body).digest('hex'),
  needsAcceptance: false, acceptedAt: publishedAt
};
const cors = {
  'Access-Control-Allow-Origin': '*',
  'Access-Control-Allow-Methods': 'GET, POST, OPTIONS',
  'Access-Control-Allow-Headers': 'Authorization, Content-Type, Idempotency-Key, X-Client-Mode, X-Agreement-Device, X-Device-Id, X-Device-Instance'
};

// The synthetic account has an existing receipt. The packaged worker still
// has to enroll, read the current agreement and obtain device admission.
export async function startRuntimeProvider() {
  const calls = [], errors = [];
  let admitted;
  const server = createServer(async (request, response) => {
    const route = request.method + ' ' + request.url.split('?')[0];
    calls.push(route);
    if (request.method === 'OPTIONS') return response.writeHead(204, cors).end();
    const reply = (value, code = 200) => response.writeHead(code, {
      ...cors, 'Content-Type': 'application/json', 'Cache-Control': 'no-store'
    }).end(JSON.stringify(value));
    const header = request.headers;
    try {
      assert.equal(header['x-client-mode'], 'extension');
      if (route === 'POST /api/agreements/devices') {
        assert.equal(header.authorization, undefined);
        return reply({ deviceId, deviceCredential: credential }, 201);
      }
      assert.equal(header.authorization, 'Bearer ' + token);
      assert.equal(header['x-agreement-device'], credential);
      if (route === 'GET /api/agreements/status') return reply(status);
      if (route === 'GET /api/agreements/current') {
        return reply({ ...status, type: 'user_agreement', summary: '合成账号', body, publishedAt });
      }
      if (route === 'POST /api/user/device-admission') {
        let raw = '';
        for await (const part of request) raw += part;
        const input = JSON.parse(raw);
        assert.match(input.deviceId, /^[a-f0-9-]{36}$/);
        admitted = input.deviceId;
        return reply({ admitted: true, deviceId: admitted });
      }
      if (route === 'GET /api/extension-logs/receipt-policy') return reply({ enabled: false, transport: 'receipt-v1' });
      throw new Error('Unexpected local provider route ' + route);
    } catch (error) {
      errors.push(error);
      reply({}, 400);
    }
  });
  server.listen(0, '127.0.0.1');
  await once(server, 'listening');
  const base = 'http://127.0.0.1:' + server.address().port;
  return {
    base,
    async configure(browser) {
      const target = await browser.waitForTarget(t => t.type() === 'service_worker' && t.url().endsWith('/extension-worker.js'));
      const page = await browser.newPage();
      try {
        await page.goto(new URL('extension-tiku-settings.html', target.url()).href);
        await page.waitForSelector('.source-key:enabled');
        assert.equal(await page.$eval('.source-base', field => field.value), base);
        assert.deepEqual(calls, [], 'the unconfirmed source must not be contacted');
        await page.type('.source-key', token);
        await page.click('.source-save');
        await page.waitForFunction(() => document.querySelector('.source-status').textContent.includes('已确认'));
        await page.waitForFunction(async () => (await chrome.storage.local.get('agreement.view.v1'))['agreement.view.v1']?.phase === 'accepted');
        assert.ok(calls.includes('GET /api/agreements/status') && calls.includes('GET /api/agreements/current'));
        await page.evaluate(() => chrome.storage.local.set({
          hasPromptedDeepThinking: true, deepThinkingEnabled: false,
          'common.settings.work-options': { searchDelaySeconds: 0, thread: 1, stopSecondWhenFinish: 0, upload: 'save',
            redundanceWordsText: '', answerSeparators: '#,|', answerMatchMode: 'includes', deepThinking: false },
          'cx.new.study.mode': 'manually',
          'cx.new.study.upload': 'save',
          'cx.new.study.enableAnswer': true,
          'cx.new.study.enableChapterTest': true,
          'cx.new.study.enableAIFallbackAnswer': false,
          'cx.new.study.enableLocalQuestionCache': false,
          'cx.new.study.useAsyncTikuSearch': false
        }));
      } finally { await page.close(); }
    },
    // Content-script searches are intercepted in Chromium. They never leave
    // the fixture page or require permission to contact the local network.
    async mockSearch(request) {
      if (request.method() === 'OPTIONS') return request.respond({ status: 204, headers: cors });
      assert.equal(request.method(), 'POST');
      const headers = request.headers();
      assert.ok(admitted, 'search requires prior device admission');
      assert.equal(headers['x-device-id'], admitted);
      assert.equal(headers['x-client-mode'], 'extension');
      assert.match(headers['x-device-instance'], /^[a-f0-9-]{36}$/);
      assert.equal(headers.authorization, 'Bearer ' + token);
      assert.equal(headers['x-agreement-device'], undefined);
      assert.match(JSON.parse(request.postData()).question, /Fixture question/);
      return request.respond({ status: 200, contentType: 'application/json', headers: cors,
        body: JSON.stringify({ question: 'Fixture question', type: 0, answer: { answerKeyText: 'A', answerText: 'Alpha' } })
      });
    },
    async close() {
      server.closeAllConnections();
      await new Promise(resolve => server.close(resolve));
      assert.deepEqual(errors, [], 'unexpected worker requests');
    }
  };
}
