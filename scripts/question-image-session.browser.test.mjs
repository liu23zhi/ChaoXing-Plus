// Exercise both production serializers and the real DOM capture/session with
// an isolated, local-only provider. No extension account or remote calls.
import test from 'node:test';
import assert from 'node:assert/strict';
import puppeteer from 'puppeteer';
import { build } from 'vite';
import { resolve } from 'node:path';
import { readFile } from 'node:fs/promises';

for (const mode of ['extension', 'native_browser', 'script']) {
  const browserMode = mode !== 'script';
  test('image transport and screenshot timing in ' + mode, async () => {
    const result = await build({
      configFile: false, logLevel: 'silent',
      define: { __CXPLUS_BROWSER_AGREEMENT_GATE__: String(browserMode), __CXPLUS_ORDINARY_NATIVE__: String(mode === 'native_browser') },
      resolve: { extensions: ['.ts', '.mts', '.js', '.mjs', '.json'] },
      plugins: [{
        name: 'image-session-fixture',
        resolveId(id) { if (id === 'fixture' || resolve(id) === resolve('fixture')) return '\0fixture'; },
        load(id) {
          if (id === '\0fixture') return ['projects/question-image-session.ts', 'projects/tiku-adapter-config.ts',
            'core/answer-wrapper/answer.wrapper.handler.ts'].map(path => 'export * from ' + JSON.stringify(resolve('src', path))).join(';');
        }
      }],
      build: { write: false, target: 'es2020', lib: { entry: 'fixture', name: 'App', formats: ['iife'] } }
    });
    const b = await puppeteer.launch({ headless: true, executablePath: process.env.CX_BROWSER_EXECUTABLE });
    try {
      const page = await b.newPage();
      await page.setRequestInterception(true);
      page.on('request', r => r.isNavigationRequest() ? r.respond({ contentType:'text/html',body:'<!doctype html><main></main>' }) : r.abort());
      await page.goto('https://fixture.chaoxing.com/');
      await page.evaluate(native => {
        if (native) window.__CXPLUS_PRIVATE_SETTINGS__ = {
          has: key => key.startsWith("common.settings.tiku-adapter."), revision: () => 1, set() {},
          get: key => key.endsWith('.baseurl') ? 'https://fixture.chaoxing.com' : 'example',
          locked: () => false, onLockChange: () => {}
        };
        window.chrome.runtime = { id: 'test', sendMessage: async ({ operation }) => operation === 'admit-device'
          ? { deviceId: 'fixture', clientInstance: crypto.randomUUID() } : { allowed: true } };
      }, mode === 'native_browser');
      await page.addScriptTag({ content: result[0].output.find(n => n.isEntry).code });
      const check = await page.evaluate(async script => {
        const root = document.querySelector('main');
        root.innerHTML = '<h3 class="mark_name">设 F(x) = <canvas width="40" height="25"></canvas></h3>' +
          [...'ABCD'].map(a => '<div class="answerBg"><span class="num_option">' + a +
            '.</span><div class="answer_p"><canvas width="40" height="25"></canvas></div></div>').join('');
        root.querySelectorAll('canvas').forEach((el, i) => el.getContext('2d').fillRect(2, 2, i+5, 8));
        const opts = [...root.querySelectorAll('.answer_p')];
        const config = { baseurl: 'https://fixture.chaoxing.com', key: script ? 'sr_' + 'a'.repeat(43) : 'example', asyncSearch: false,
          ...(script ? {scriptIdentity: 'b'.repeat(64)} : {}) };
        let generation = 0, v2 = true;
        const posts = [];
        const realFetch = window.fetch;
        window.fetch = async (url, init) => {
          if (String(url).startsWith('data:')) return realFetch(url, init);
          if (url.endsWith('/health')) return Response.json({imageEvidenceVersion:v2 ? 2 : undefined, imageAgreementHash:'87971b0901e36873c4fff36cfa8df2fa04c3104554562a3752a4c2274385c2f1'});
          const payload = JSON.parse(init.body);
          const e = payload.questionEvidence;
          posts.push([new URL(url).pathname, e.stemImages.filter(i => i.base64).length,
            e.optionImages.filter(i => i.base64).length, !!e.questionScreenshot?.base64]);
          return Response.json({success:true, question:'题', answer:{bestAnswer:[]}, result:{ answer:'[选项B图]', answers:['[选项B图]'] }});
        };
        const session = App.createQuestionImageSession(() => config, () => generation);
        const run = (force = false) => session.prepare(root, [root.querySelector('h3')], opts,
          '题','A.\nB.\nC.\nD.', {stemImages:[],optionImages:[]}, force);
        const send = async images => App.defaultAnswerWrapperHandler([App.createTikuAdapterAnswererWrapper(config)],
          {title:'题', type:'single',options:App.imageOptionTexts(['A.','B.','C.','D.'],images.evidence).join('\n'),questionEvidence:images.evidence});
        const first = await run();
        const res = await send(first);
        first.observe(res);
        const slots = App.imageOptionTexts(['A.','B.','C.','D.'],first.evidence);
        const fb = await App.requestTikuAdapterAIFallback(config, { title:'题',type:'single',options:slots.join('\n'),
          questionEvidence:await first.fallback() },{retryAttempts:1});
        const retry = await run();
        await send(retry);
        generation++;
        const reset = await run();
        reset.observe([{results:[],error:'timeout'}]);
        const afterTimeout = await run();
        afterTimeout.observe([{results:[{answer:'A'}],response:{answer:{bestAnswer:['A']}}}]);
        const success = await run();
        const forced = await run(true);
        const changed = root.querySelector('canvas');
        changed.getContext('2d').fillRect(0,0,30,20);
        const different = await run();
        different.observe([{results:[], response:{answer:{bestAnswer:[]}}}]);
        const noFallbackRetry = await run();
        v2 = false;
        const old = await run(true);
        session.expire();
        return { posts, answer:fb[0].results[0]?.answer, persisted:JSON.stringify([res,fb,retry.identity]).includes('base64'),
          states:[reset,afterTimeout,success,forced,different,noFallbackRetry,old].map(it => !!it.evidence.questionScreenshot),
          changed:first.identity.stemImages[0]?.sha256 !== different.identity.stemImages[0]?.sha256,
          old: old.evidence.version || 1 };
      }, !browserMode);
      assert.deepEqual(check.posts, [['/api/search',1,4,false],['/api/ai-fallback/tasks',1,4,true],['/api/search',1,4,true]]);
      assert.equal(check.answer,'B');
      assert.equal(check.persisted, false);
      assert.equal(check.changed, true);
      assert.deepEqual(check.states, [false,false,false,true,false,true,false]);
      assert.equal(check.old,1);
    } finally { await b.close(); }
  });
}

test('Windows host exam native keeps optional question images off the answer path', async () => {
  const result = await build({
    configFile: false, logLevel: 'silent',
    define: { __CXPLUS_BROWSER_AGREEMENT_GATE__: 'false', __CXPLUS_ORDINARY_NATIVE__: 'false' },
    resolve: { extensions: ['.ts', '.mts', '.js', '.mjs', '.json'] },
    plugins: [{
      name: 'image-session-safe-mode-fixture',
      resolveId(id) { if (id === resolve('fixture')) return '\0fixture'; },
      load(id) {
        if (id === '\0fixture') return 'export * from ' + JSON.stringify(resolve('src/projects/question-image-session.ts')) + ';';
      }
    }],
    build: { write: false, target: 'chrome75', lib: { entry: 'fixture', name: 'App', formats: ['iife'] } }
  });
  const b = await puppeteer.launch({ headless: true, executablePath: process.env.CX_BROWSER_EXECUTABLE });
  try {
    const page = await b.newPage();
    await page.setRequestInterception(true);
    page.on('request', r => r.isNavigationRequest() ? r.respond({ contentType: 'text/html', body: '<!doctype html><main></main>' }) : r.abort());
    await page.goto('https://fixture.chaoxing.com/');
    await page.addScriptTag({ content: result[0].output.find(n => n.isEntry).code });
    const state = await page.evaluate(async () => {
      let fetches = 0;
      window.fetch = async () => { fetches++; throw new Error('optional image work must not reach the network'); };
      const legacy = { stemImages: [{ url: 'https://fixture.chaoxing.com/q.png', alt: '题图', index: 0 }], optionImages: [] };
      const session = App.createQuestionImageSession(() => ({
        baseurl: 'https://fixture.chaoxing.com', key: 'sr_' + 'a'.repeat(43), scriptIdentity: 'b'.repeat(64)
      }), () => 1, { disableOptionalImages: true });
      const prepared = await session.prepare(document.querySelector('main'), [], [], '题', 'A. B.', legacy, true);
      prepared.check();
      prepared.observe([{ results: [], response: { answer: { bestAnswer: [] } } }]);
      const fallback = await prepared.fallback();
      session.expire();
      return { fetches, evidenceExact: prepared.evidence === legacy, fallbackExact: fallback === legacy,
        identityHasBytes: JSON.stringify(prepared.identity).includes('base64') };
    });
    assert.deepEqual(state, { fetches: 0, evidenceExact: true, fallbackExact: true, identityHasBytes: false });
  } finally { await b.close(); }
});

test('Windows exam workers explicitly select the optional-image safe mode', async () => {
  const source = await readFile(resolve('src/projects/cx.ts'), 'utf8');
  const calls = source.match(/createQuestionImageSession\(getStoredTikuAdapterConfig,\s*answerRun\.capture,\s*\{ disableOptionalImages: isWindowsHostRuntime\(\) \}\)/g) || [];
  assert.equal(calls.length, 2);
});
