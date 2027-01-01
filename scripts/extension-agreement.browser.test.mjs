import test from 'node:test';
import assert from 'node:assert/strict';
import { createServer } from 'node:https';
import { execFileSync } from 'node:child_process';
import { once } from 'node:events';
import { createHash } from 'node:crypto';
import { cpSync, existsSync, readFileSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';
import puppeteer from 'puppeteer';
import { createTestDirectory } from './test-helpers/temp-directory.mjs';

const access = 'local-integration-fixture';
const secondAccess = 'second-owned-fixture';
const deviceId = '7075530c-7398-40eb-b5b1-9f1ce331f762';
const credential = 'agd_' + 'a'.repeat(43);
const acceptedAt = '2026-11-01T00:00:00Z';
const statusWithAcceptance = 'application/vnd.tikuhelper.agreement-status+json';
const windowsGit = join(process.env.ProgramFiles || 'C:\\Program Files', 'Git', 'usr', 'bin', 'openssl.exe');
const openssl = process.platform === 'win32' && existsSync(windowsGit) ? windowsGit : 'openssl';
const sha = value => createHash('sha256').update(value).digest('hex');
const body = version => ('测试专用，非正式发布 <img src="/danger"> ' + version + '\n').repeat(150);
const sha256Spki = certPath => {
  const pem = execFileSync(openssl, ['x509', '-in', certPath, '-noout', '-pubkey']);
  const der = execFileSync(openssl, ['pkey', '-pubin', '-outform', 'DER'], { input: pem });
  return createHash('sha256').update(der).digest('base64');
};
const waitUi = (page, text) => page.waitForFunction(values => {
  const status = document.getElementById('cx-plus-agreement')?.shadowRoot.querySelector('.status').textContent;
  return values.some(value => status?.includes(value));
}, { timeout: 12000, polling: 75 }, Array.isArray(text) ? text : [text]);
const visibleReader = page => page.waitForFunction(() => {
  const host = document.getElementById('cx-plus-agreement');
  return !!host && !host.hidden && !host.shadowRoot.querySelector('.card').hidden;
});
const hiddenReader = page => page.waitForFunction(() => {
  const host = document.getElementById('cx-plus-agreement');
  return !!host && host.hidden && host.getClientRects().length === 0;
}, { timeout: 12000 });
const click = (page, cls) => page.click('pierce/.' + cls);
const bottom = page => page.evaluate(() => {
  const node = document.getElementById('cx-plus-agreement').shadowRoot.querySelector('.body');
  node.scrollTop = node.scrollHeight;
});
const enabled = page => page.waitForFunction(() =>
  document.getElementById('cx-plus-agreement')?.shadowRoot.querySelector('.accept').disabled === false);
const deniedButton = page => page.evaluate(() => document.getElementById('cx-plus-agreement').shadowRoot.querySelector('.accept').disabled);

test('built MV3: owned HTTPS agreement, consent lifecycle, ordinary metadata, exam and off switch', { timeout: 150000 }, async t => {
  const output = createTestDirectory('agreement-chrome');
  const profile = join(output, 'profile');
  const extensionPath = join(output, 'extension');
  cpSync(resolve('dist'), extensionPath, { recursive: true });
  const keyPath = join(output, 'tls.key'), certPath = join(output, 'tls.crt');
  execFileSync(openssl, ['req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '1',
    '-subj', '/CN=localhost', '-addext', 'subjectAltName=DNS:localhost,DNS:owned.chaoxing.com,IP:127.0.0.1',
    '-keyout', keyPath, '-out', certPath], { stdio: 'ignore' });

  const fixtureSpki = sha256Spki(certPath);
  let version = 'v1', signed = '', reads = 0, publicReads = 0, enrollments = 0, consents = 0;
  let searches = 0, broken = false, unavailable = true, healthHits = 0, holdLookup = false, agreementStatusHits = 0;
  let previewCalls = 0;
  const examSearches = [];
  let denyAgreementStatus = false, outageHits = 0, acceptanceMetadataHits = 0;
  const statusHits = [];
  let delayedStatus;
  const course = '<!doctype html><title>Owned course</title><input id="curCourseId" value="course">' +
    '<input id="curClazzId" value="class"><input id="curChapterId" value="chapter">' +
    '<div class="posCatalog_select posCatalog_active" id="chapter"><input class="jobUnfinishCount" value="1"></div>' +
    '<iframe id="iframe" src="/knowledge/cards?courseId=course&clazzid=class&chapterId=chapter" style="width:600px;height:400px"></iframe>';
  const card = '<!doctype html><title>Owned card</title>' +
    '<script>window.attachments=[{jobid:"owned-audio",job:true,isPassed:false,property:{_jobid:"owned-audio",name:"Owned passive attachment"}}]</script>' +
    '<div class="ans-attach-ct"><iframe jobid="owned-audio" src="/fixture/audio" style="width:400px;height:200px"></iframe></div>';
  const simpleWorkPage = '<!doctype html><title>Owned ordinary work fixture</title>' +
    '<main><form><div class="singleQuesId"><div class="TiMu"><input type="hidden" name="answertype1" value="0">' +
    '<div class="Zy_TItle"><div class="clearfix">Owned ordinary fixture question</div></div>' +
    '<div class="answerBg"><label class="answer_p"><input type="radio" name="answer1" value="A">A. First</label>' +
    '<label class="answer_p"><input type="radio" name="answer1" value="B">B. Second</label></div>' +
    '</div></div></form></main>';
  const answeringPath = '/exam-ans/exam/test/reVersionTestStartNew';
  const previewPath = '/exam-ans/mooc2/exam/preview';
  const legacyPreviewPath = '/mooc2/exam/preview';
  const answeringRoute = answeringPath + '?tId=exam-1&id=paper-1';
  const previewRoute = previewPath + '?examRelationId=exam-1&examRelationAnswerId=paper-1';
  const examQuestion = name => {
    return `<div class="singleQuesId"><div class="splitS-left"><h3 class="mark_name">1. <span>多选题</span><div>${name}</div></h3></div>
      <form><input type="hidden" name="type1" value="1"><input type="hidden" id="answer1">
        <div class="answerBg" onclick="selectChoice(this)"><span class="num_option_dx" data="x">A</span><div class="answer_p">First</div></div>
        <div class="answerBg" onclick="selectChoice(this)"><span class="num_option_dx" data="y">B</span><div class="answer_p">Second</div></div>
      </form></div>
      <script>function selectChoice(row) {
        row.firstElementChild.classList.toggle('check_answer_dx');
        document.querySelector('#answer1').value = Array.from(document.querySelectorAll('.check_answer_dx'),
          choice => choice.getAttribute('data')).join('');
      }</script>`;
  };
  const examAnswering = `<!doctype html><meta charset="utf-8"><title>Owned exam</title>
    <div class="mark_info">题量: 1</div><button onclick="topreview();">整卷预览</button>
    ${examQuestion('Owned exam current question')}
    <script>function topreview() {
      fetch('/fixture/preview-attempt', { method: 'POST' }).then(response => {
        if (response.ok) location.href = '${previewRoute}';
      });
    }</script>`;
  const examStepwise = `<!doctype html><meta charset="utf-8"><title>Owned stepwise exam</title>
    <div class="mark_info">不允许整卷预览</div><button onclick="topreview();">整卷预览</button>
    ${examQuestion('Owned exam stepwise question')}
    <script>function topreview() { fetch('/fixture/preview-attempt', { method: 'POST' }); }</script>`;
  const previewOptions = ['A. First', 'B. Second', 'C. Third', 'D. Fourth'];
  const previewQuestions = ['Owned exam preview question one', 'Owned exam preview question two'];
  const examPreviewQuestion = (question, index) => {
    const id = String(index + 1);
    return `<div class="questionLi scroll_${id} singleQuesId" data="${id}">
      <h3 class="mark_name colorDeep"><div class="qnoRow"><span class="qnoText">${id}. <span class="colorShallow">多选题</span></span></div>
        <div style="overflow:hidden">${question}</div>
      </h3>
      <input type="hidden" name="type${id}" value="1"><input type="hidden" name="typeName${id}" value="多选题">
      <input type="hidden" name="answers${id}" id="answer${id}">
      <div class="stem_answer">${previewOptions.map((option, i) => `<div class="clearfix answerBg" role="checkbox" tabindex="0"
        onclick="clickSaveMultiSelect(this,'${id}');"><span class="saveMultiSelect choice${id} num_option_dx fl"
        data="${'xyzw'[i]}" qid="${id}">${option[0]}</span><div class="fl answer_p">${option.slice(3)}</div></div>`).join('')}</div>
    </div>`;
  };
  const examPreview = `<!doctype html><meta charset="utf-8"><title>Owned preview</title>
    <form id="submitTest" method="post">${previewQuestions.map(examPreviewQuestion).join('')}</form>
    <button onclick="saveQuestion()" id="save-exam">保存</button><button onclick="submitExam()" id="submit-exam">交卷</button>
    <script>
      window.examWriteCalls = 0;
      function clickSaveMultiSelect(row, id) {
        row.firstElementChild.classList.toggle('check_answer_dx');
        document.querySelector('#answer' + id).value = Array.from(document.querySelectorAll('.choice' + id + '.check_answer_dx'),
          choice => choice.getAttribute('data')).join('');
      }
      function saveQuestion() { window.examWriteCalls++; }
      function submitExam() { window.examWriteCalls++; }
    </script>`;
  const websiteRequests = [];
  const service = createServer({ key: readFileSync(keyPath), cert: readFileSync(certPath) }, async (req, res) => {
    const url = new URL(req.url, 'https://localhost');
    const path = url.pathname;
    if (path === '/') websiteRequests.push({ target: req.url, auth: req.headers.authorization, proof: req.headers['x-agreement-device'] });
    if (!path.startsWith('/api/')) {
      if (path === '/fixture/preview-attempt' && req.method === 'POST') {
        previewCalls++;
        return res.writeHead(204).end();
      }
      const routes = { '/mooc2/work/dowork': simpleWorkPage, '/mycourse/studentstudy': course, '/knowledge/cards': card,
        [answeringPath]: url.searchParams.has('stepwise') ? examStepwise : examAnswering,
        [previewPath]: examPreview, [legacyPreviewPath]: examPreview,
        '/fixture/audio': '<!doctype html><title>Inert local audio</title><audio id="audio" preload="none"></audio>' };
      res.writeHead(200, { 'Content-Type': 'text/html; charset=utf-8' }).end(routes[path]
        ?? '<!doctype html><title>Owned local fixture</title><main>Owned local fixture</main>');
      return;
    }
    res.setHeader('Access-Control-Allow-Origin', '*');
    res.setHeader('Access-Control-Allow-Headers', 'Authorization, Content-Type, X-Client-Mode, X-Agreement-Device, X-Device-Id, X-Device-Instance, Idempotency-Key');
    res.setHeader('Access-Control-Allow-Methods', 'GET, POST, OPTIONS');
    if (req.method === 'OPTIONS') return res.writeHead(204).end();
    if (unavailable && path.startsWith('/api/agreements/')) {
      outageHits++;
      return res.destroy();
    }
    const reply = (data, status = 200) => res.writeHead(status, { 'Content-Type': 'application/json' }).end(JSON.stringify(data));
    const second = req.headers.host.startsWith('127.0.0.1:');
    const authorized = req.headers.authorization === 'Bearer ' + (second ? secondAccess : access);
    if (path.startsWith('/api/service-status/')) {
      statusHits.push({ second, authorized, hasAuthorization: Boolean(req.headers.authorization) });
      if (delayedStatus && path.endsWith('/summary')) {
        delayedStatus.started();
        await delayedStatus.wait;
        if (res.destroyed) return;
      }
      return reply({ schemaVersion: 1, status: 'healthy', retained: 0 });
    }
    if (path === '/api/search/health') {
      healthHits++;
      return authorized ? reply({ success: true, status: 'succeeded', taskId: 'owned-diagnostic',
        statusUrl: '/api/search/status?taskId=owned-diagnostic',
        deviceAccess: { allowed: true, reason: 'already-registered', limit: 2, used: 3 } }) : reply({}, 401);
    }
    if (path === '/api/user/device-admission' && req.method === 'POST') {
      // The current T07 client must receive a matching admission receipt before search.
      // The owned fixture cannot admit without the current synthetic agreement and token.
      if (!authorized || signed !== version) return reply({}, 403);
      let raw = '';
      for await (const chunk of req) raw += chunk;
      const candidate = JSON.parse(raw);
      assert.deepEqual(Object.keys(candidate), ['deviceId', 'clientInstance']);
      assert.equal(candidate.deviceId, 'owned-ordinary-late-id');
      assert.match(candidate.clientInstance, /^[a-f0-9-]{36}$/i);
      return reply({ admitted: true, deviceId: candidate.deviceId });
    }
    if (path === '/api/search' && req.method === 'POST') {
      let raw = '';
      for await (const chunk of req) raw += chunk;
      const request = JSON.parse(raw);
      if (request.question?.startsWith('Owned exam ')) {
        assert.ok(authorized && signed === version, 'exam lookup requires the current owned agreement');
        examSearches.push({ question: request.question, type: request.type, options: request.options });
        return reply({ question: request.question, type: 1, answer: { answerKeyText: 'AB' } });
      }
      searches++;
      if (holdLookup) return; // Keep the original ordinary run and its controls mounted.
      // No admitted mutation or external answer: only a local count and an empty result.
      return reply({ question: 'Owned ordinary fixture question', type: 0, answer: {} });
    }
    if (path === '/api/agreements/devices' && req.method === 'POST') {
      enrollments++;
      return reply({ deviceId, deviceCredential: credential }, 201);
    }
    if (path === '/api/agreements/current' && !url.searchParams.has('version')) {
      assert.equal(req.headers.authorization, undefined);
      assert.equal(req.headers['x-agreement-device'], undefined);
      assert.equal(req.headers.cookie, undefined);
      publicReads++;
      return reply({ version, content_hash: sha(body(version)), type: 'user_agreement', summary: '测试专用正文',
        body: body(version), publishedAt: '2026-11-01T00:00:00Z' });
    }
    if (!path.startsWith('/api/agreements/') || req.headers['x-agreement-device'] !== credential
      || (req.headers.authorization && !authorized)) return reply({ code: 'proof_required' }, 401);
    const state = { version, content_hash: sha(body(version)), needsAcceptance: signed !== version };
    if (path === '/api/agreements/status') {
      agreementStatusHits++;
      if (denyAgreementStatus) return reply({ operation: 'status', code: 'proof_required' }, 401);
      const includeAcceptedAt = req.headers.accept === statusWithAcceptance && signed === version;
      if (includeAcceptedAt) acceptanceMetadataHits++;
      return reply({ ...state, deviceId, ...(includeAcceptedAt ? { acceptedAt } : {}) });
    }
    if (path === '/api/agreements/current') {
      reads++;
      if (url.searchParams.get('version') !== version) return reply({ code: 'version_conflict' }, 409);
      return reply({ ...state, type: 'user_agreement', summary: '测试专用正文', body: broken ? body('broken') : body(version), publishedAt: '2026-11-01T00:00:00Z' });
    }
    if (path === '/api/agreements/consents' && req.method === 'POST') {
      let raw = '';
      for await (const chunk of req) raw += chunk;
      const data = JSON.parse(raw);
      if (data.version !== version) return reply({ code: 'version_conflict' }, 409);
      assert.deepEqual(Object.keys(data), ['version']);
      consents++;
      signed = data.version;
      return reply({ accepted: true, version, deviceId, acceptedAt });
    }
    return reply({ code: 'not_found' }, 404);
  });
  service.listen(0, '127.0.0.1');
  await once(service, 'listening');
  t.after(async () => { service.closeAllConnections(); await new Promise(resolve => service.close(resolve)); });
  const port = service.address().port;
  const base = 'https://localhost:' + port;
  writeFileSync(join(extensionPath, 'extension-agreement-config.js'), 'export const defaultBase = ' + JSON.stringify(base));
  const browser = await puppeteer.launch({
    headless: true, defaultViewport: { width: 1200, height: 900 },
    userDataDir: profile, executablePath: process.env.CX_BROWSER_EXECUTABLE,
    pipe: true, enableExtensions: true,
    args: ['--load-extension=' + extensionPath, '--no-sandbox', '--ignore-certificate-errors-spki-list=' + fixtureSpki, '--disable-background-networking', '--no-proxy-server',
      '--host-resolver-rules=MAP owned.chaoxing.com 127.0.0.1, MAP * ~NOTFOUND, EXCLUDE localhost, EXCLUDE 127.0.0.1']
  });
  t.after(() => browser.close());
  const startupWorker = await browser.waitForTarget(target => target.type() === 'service_worker'
    && target.url().endsWith('/extension-worker.js'), { timeout: 12000 });
  const readerURL = new URL('extension-agreement.html', startupWorker.url()).href;
  const panelURL = new URL('extension-agreement-panel.html', startupWorker.url()).href;
  const ownedPage = 'https://owned.chaoxing.com:' + port + '/';
  const automaticallyOpened = new Set();
  const recordAutomaticReader = target => {
    if (target.type() === 'page' && target.url() === readerURL) automaticallyOpened.add(target);
  };
  browser.on('targetcreated', recordAutomaticReader);
  browser.on('targetchanged', recordAutomaticReader);
  browser.targets().forEach(recordAutomaticReader);
  const agreementViewKey = 'agreement.view.v1';
  const recheckAlarm = 'agreement.offline-recheck';
  const setup = await browser.newPage();
  await setup.goto(new URL('popup.html', readerURL).href);
  async function agreementPane(site) {
    const panel = '#panel-common-work-results';
    await site.bringToFront();
    const pagesBefore = (await browser.pages()).length;
    await site.waitForSelector(panel + ' [data-cx-panel-tab="agreement"]', { visible: true, timeout: 12000 });
    await site.click(panel + ' [data-cx-panel-tab="agreement"]');
    const section = panel + ' [data-cx-panel-tab-panel="agreement"]';
    await site.waitForSelector(section + ' iframe', { visible: true, timeout: 12000 });
    const frame = await site.waitForFrame(candidate => candidate.url() === panelURL, { timeout: 12000 });
    assert.equal(frame.parentFrame(), site.mainFrame(), 'the current page owns the embedded reader');
    assert.equal((await browser.pages()).length, pagesBefore, 'selecting the agreement pane does not open a tab');
    assert.equal(await site.$eval(section + ' iframe', element => element.contentDocument), null,
      'the site cannot read the extension-origin document');
    return frame;
  }
  async function assertReadOnlyPane(frame) {
    assert.equal(await frame.$('pierce/.accept'), null, 'the embedded reader has no signing control');
    assert.equal(await frame.$('pierce/.withdraw-start'), null, 'the embedded reader has no withdrawal control');
  }
  const cold = await browser.newPage();
  await cold.goto(ownedPage);
  await setup.waitForFunction(async (key, alarm) => (await chrome.storage.local.get(key))[key]?.phase === 'unavailable'
    && (await chrome.alarms.get(alarm))?.periodInMinutes === 5, { timeout: 12000, polling: 75 }, agreementViewKey, recheckAlarm);
  assert.ok(outageHits > 0, 'fresh install actually checked the unavailable provider');
  await hiddenReader(cold);
  const coldPane = await agreementPane(cold);
  await coldPane.waitForSelector('pierce/a[href$="extension-agreement.html"]', { visible: true, timeout: 12000 });
  await assertReadOnlyPane(coldPane);
  assert.equal(await coldPane.$eval('pierce/a[href$="extension-agreement.html"]', link => link.href), readerURL,
    'manual review is available through the official private reader');
  assert.equal(await coldPane.$('pierce/.acceptance-time time'), null, 'no recorded acceptance on first-run outage');
  const coldBody = await coldPane.$('pierce/.body');
  assert.equal(coldBody ? (await coldBody.evaluate(node => node.textContent.trim())) : '', '',
    'a cold offline pane has no bundled agreement');
  browser.targets().forEach(recordAutomaticReader);
  assert.equal(automaticallyOpened.size, 0, 'a first-install outage must not open the private reader automatically');
  browser.off('targetcreated', recordAutomaticReader);
  browser.off('targetchanged', recordAutomaticReader);
  await cold.close();

  async function openPrivateReader() {
    await setup.bringToFront();
    const existing = new Set(browser.targets());
    const opening = browser.waitForTarget(target => !existing.has(target)
      && target.type() === 'page' && target.url() === readerURL, { timeout: 12000 });
    const toolbar = await setup.waitForSelector('#open-agreement', { visible: true });
    const [target] = await Promise.all([opening, toolbar.press('Enter')]);
    return target.page();
  }
  // The toolbar link, not the site, opens the private reader during an outage.
  const page = await openPrivateReader();
  await visibleReader(page);
  await waitUi(page, '请检查网络、题库服务及 HTTPS 证书。');
  const firstOffline = await page.evaluate(async key => {
    const current = (await chrome.storage.local.get(key))[key];
    const card = document.getElementById('cx-plus-agreement').shadowRoot;
    return { document: current.document, pendingVersion: current.pendingVersion, canSign: current.canSign,
      hasBodyText: Boolean(card.querySelector('.body').textContent), acceptHidden: card.querySelector('.accept').hidden };
  }, agreementViewKey);
  assert.deepEqual(firstOffline, { document: null, pendingVersion: null, canSign: false,
    hasBodyText: false, acceptHidden: true }, 'first launch without a live provider has no readable or signable agreement');
  assert.deepEqual({ reads, enrollments, consents, searches }, { reads: 0, enrollments: 0, consents: 0, searches: 0 });
  await page.waitForFunction(async () => Object.entries(await chrome.storage.local.get(null))
    .some(([key, state]) => key.startsWith('agreement.retry.') && Date.now() < state.until),
    { timeout: 12000, polling: 75 });
  // Manual retry bypasses passive status backoff, not the separate enrollment rate guard.
  // Chrome observes the failure after the fixture closes its socket.
  // Start the wait from the worker's recorded failure, not the server timestamp.
  await new Promise(resolve => setTimeout(resolve, 5100));
  denyAgreementStatus = true;
  unavailable = false;
  await page.bringToFront();
  await click(page, 'retry');
  await waitUi(page, '已获取当前协议正文');
  assert.equal(await deniedButton(page), true);
  assert.match(await page.$eval('pierce/.body', node => node.textContent), /测试专用.*v1/);
  assert.equal(publicReads, 1, 'tokenless public fallback reads the body without signing');
  assert.equal(await page.$('pierce/.source-base'), null, 'protocol page has no address input');
  assert.equal(await page.$('pierce/.source-key'), null, 'protocol page has no access-token input');
  assert.deepEqual({ agreementStatusHits, reads, enrollments, consents }, { agreementStatusHits: 1, reads: 0, enrollments: 1, consents: 0 });
  denyAgreementStatus = false;
  // The one explicit click must refetch even while the automatic retry remains in backoff.
  assert.equal(await page.evaluate(async () => Object.entries(await chrome.storage.local.get(null))
    .some(([key, state]) => key.startsWith('agreement.retry.') && Date.now() < state.until)), true);
  await click(page, 'retry');
  await page.waitForFunction(() => document.getElementById('cx-plus-agreement')?.shadowRoot
    .querySelector('.status').textContent.includes('完整阅读并同意'), { timeout: 5000 }).catch(() => {
    assert.fail('manual retry in local backoff did not refresh the recovered provider: ' +
      JSON.stringify({ agreementStatusHits, reads, enrollments, consents }));
  });
  assert.deepEqual({ reads, enrollments, consents }, { reads: 1, enrollments: 1, consents: 0 });
  t.diagnostic('manual retry: configuration → pending; fetched verified agreement without re-enrollment or consent');
  assert.equal(await deniedButton(page), true, 'internal page neither auto-signs nor starts unscrolled');
  assert.equal(consents, 0);
  assert.equal(enrollments, 1);
  const deviceKeys = ['common.settings.device-id', 'agreement.local-device.v1', 'agreement.view.v1'];
  const initialDevice = await page.evaluate(keys => chrome.storage.local.get(keys), deviceKeys);
  assert.equal(initialDevice[deviceKeys[0]], undefined, 'ordinary agreement startup cannot write shared device identity');
  assert.match(initialDevice[deviceKeys[1]].id, /^[a-f0-9-]{36}$/);
  assert.equal(initialDevice[deviceKeys[1]].firstDevice, null);
  assert.equal(await page.evaluate(() => document.getElementById('cx-plus-agreement').shadowRoot.querySelector('.body img')), null, 'rendered text, never remote HTML');
  await page.evaluate(({ base, access }) => chrome.storage.local.set({
    'common.settings.tiku-adapter.baseurl': base, 'common.settings.tiku-adapter.key': access,
    'common.settings.work-options': { searchDelaySeconds: 0, thread: 1, stopSecondWhenFinish: 0, upload: 'save',
      redundanceWordsText: '', answerSeparators: '#,|', answerMatchMode: 'includes', deepThinking: false },
    // This fixture is about the agreement gate; the separate deep-thinking browser test starts unprompted.
    deepThinkingEnabled: false, hasPromptedDeepThinking: true, 'cx.new.study.deepThinking': false,
    'cx.new.study.useAsyncTikuSearch': false, 'cx.new.study.enableAIFallbackAnswer': false,
    'cx.new.study.enableMedia': false, 'cx.new.study.mode': 'manually'
  }), { base, access });
  await page.close();
  const first = await browser.newPage(), second = await browser.newPage();
  await first.goto(ownedPage); await second.goto(ownedPage);
  await visibleReader(first); await visibleReader(second);
  await waitUi(second, '完整阅读并同意');
  const workUrl = ownedPage + 'mooc2/work/dowork';
  async function protectedOrdinaryEntry(expectSearch, keepOpen = false) {
    const work = await browser.newPage();
    const errors = [];
    work.on('console', msg => { if (msg.type() === 'error') errors.push(msg.text()); });
    work.on('pageerror', error => errors.push(error.stack));
    try {
      const priorSearches = searches;
      await work.goto(workUrl);
      await work.waitForSelector('#panel-common-work-results', { timeout: 12000 });
      const leaked = await work.evaluate(() => ({
        stored: localStorage.getItem('common.settings.tiku-adapter.key'),
        attr: document.documentElement.getAttribute('data-chaoxing-plus-shared-common-settings-tiku-adapter-key'),
        privilegedBootstrap: typeof globalThis.__CXPLUS_EXTENSION_BOOT__
      }));
      assert.deepEqual(leaked, { stored: null, attr: null, privilegedBootstrap: 'undefined' });
      if (!expectSearch) {
        // CDP's shared-origin offline state can apply to the newly-opened
        // tab as well. Either offline or unreachable must remain fail-closed.
        if (unavailable) {
          await hiddenReader(work);
          assert.equal(searches, priorSearches, 'an unreachable provider cannot release an ordinary lookup');
        } else if (signed && signed !== version && broken) {
          await waitUi(work, '摘要未通过校验');
          await hiddenReader(work);
          assert.equal(searches, priorSearches, 'a broken document cannot release an ordinary lookup');
        } else {
          await visibleReader(work);
          await waitUi(work, signed && signed !== version ? '协议已更新' : '完整阅读并同意');
        }
        assert.equal(await work.$('.swal2-confirm'), null);
      } else {
        await work.waitForSelector('.swal2-popup .swal2-confirm');
        await work.click('.swal2-popup .swal2-confirm');
        for (let n = 0; n < 80 && searches === 0; n++) await new Promise(resolve => setTimeout(resolve, 75));
      }
      assert.equal(await work.$('input[type=radio]:checked'), null);
    } catch (error) {
      console.error('owned ordinary fixture', { searches, expectSearch, errors }, await work.evaluate(() => ({
        marker: document.documentElement.dataset.cxPlusInjected,
        status: document.getElementById('cx-plus-agreement')?.shadowRoot.querySelector('.status').textContent
      })));
      throw error;
    } finally { if (!keepOpen) await work.close(); }
    return work;
  }
  await protectedOrdinaryEntry(false);
  for (const path of [answeringPath, previewPath, legacyPreviewPath]) {
    const exam = await browser.newPage();
    try {
      await exam.goto(new URL(path, ownedPage).href);
      await exam.waitForSelector('#panel-common-work-results');
      await waitUi(exam, '完整阅读并同意');
      assert.equal(await exam.$('.swal2-confirm'), null);
      assert.equal(previewCalls, 0);
      assert.deepEqual(examSearches, []);
    } finally { await exam.close(); }
  }
  assert.equal(searches, 0);
  await first.bringToFront(); await click(first, 'dismiss');
  assert.equal(searches, 0, 'dismiss is not consent');
  const pendingPane = await agreementPane(first);
  await pendingPane.waitForSelector('pierce/.body', { visible: true, timeout: 12000 });
  assert.equal(await pendingPane.$eval('pierce/.body', node => node.textContent), body('v1'));
  await assertReadOnlyPane(pendingPane);
  assert.equal(await pendingPane.$('pierce/.acceptance-time time'), null, 'pending agreement has no acceptance time');
  assert.deepEqual({ consents, searches }, { consents: 0, searches: 0 });
  await first.click('#panel-common-work-results [data-cx-panel-tab="overview"]');
  await click(first, 'reopen');
  await bottom(first);
  assert.equal(await deniedButton(first), true, 'bottom alone is insufficient');
  await enabled(first);
  await first.evaluate(() => document.getElementById('cx-plus-agreement').shadowRoot.querySelector('.accept').click());
  assert.equal(consents, 0, 'script-generated click ignored');
  await first.reload(); await waitUi(first, '完整阅读并同意');
  assert.equal(await deniedButton(first), true, 'refresh requires rereading');
  await bottom(first); await enabled(first);
  const workerTarget = await browser.waitForTarget(target => target.type() === 'service_worker'
    && target.url().endsWith('/extension-worker.js'));
  const worker = await workerTarget.worker();
  await worker.close(); // Reading evidence from the old MV3 worker is not replayable.
  await click(first, 'accept');
  await first.waitForFunction(() => document.getElementById('cx-plus-agreement').shadowRoot
    .querySelector('.timing').textContent.includes('阅读计时已失效'));
  assert.equal(await deniedButton(first), true);
  assert.equal(consents, 0);
  await bottom(first); await enabled(first); await click(first, 'accept');
  await waitUi(first, '已确认同意'); await waitUi(second, '已确认同意');
  const signedDevice = await setup.evaluate(keys => chrome.storage.local.get(keys), deviceKeys);
  assert.equal(signedDevice[deviceKeys[0]], undefined, 'fixture has not initialized its business device yet');
  const businessDevice = 'owned-ordinary-late-id';
  await setup.evaluate(({ name, value }) => chrome.storage.local.set({ [name]: value }), { name: deviceKeys[0], value: businessDevice });
  await setup.waitForFunction(async ({ keys, scope, value }) => {
    const stored = await chrome.storage.local.get(keys);
    return stored[keys[1]]?.firstDevice === value && stored[keys[2]]?.phase === 'accepted'
      && stored[keys[2]]?.scope === scope;
  }, { timeout: 12000, polling: 75 }, { keys: deviceKeys, scope: signedDevice[deviceKeys[2]].scope, value: businessDevice });
  assert.equal(enrollments, 1, 'a late first business ID preserves the server-confirmed subject');
  assert.equal((await setup.evaluate(keys => chrome.storage.local.get(keys), deviceKeys))[deviceKeys[0]], businessDevice);
  await waitUi(first, '已确认同意'); await waitUi(second, '已确认同意');
  assert.equal(await second.evaluate(() => document.getElementById('cx-plus-agreement').hidden), true);
  await t.test('the agreement pane displays the verified document and the server-confirmed acceptance time', async () => {
    const frame = await agreementPane(first);
    await frame.waitForSelector('pierce/.acceptance-time time[datetime="' + acceptedAt + '"]', { visible: true, timeout: 12000 });
    await assertReadOnlyPane(frame);
    assert.match(await frame.$eval('pierce/.acceptance-time', node => node.textContent), /同意时间/);
    assert.equal(await frame.$eval('pierce/.body', node => node.textContent), body('v1'));
    assert.equal(await frame.$('pierce/.body img'), null, 'trusted text must not execute provider markup');
    assert.ok(acceptanceMetadataHits > 0, 'the extension opted into authoritative acceptance metadata');
    assert.equal(consents, 1, 'opening a read-only panel cannot sign a second time');
    await first.click('#panel-common-work-results [data-cx-panel-tab="overview"]');
  });
  await t.test('the ordinary panel opens answer settings in the same tab row and preserves the setting', async () => {
    const root = '#panel-common-work-results';
    const bar = root + ' [data-cx-panel-tab-bar][role="tablist"]';
    const answerPanel = root + ' [data-cx-panel-tab-panel="answer"]';
    const preference = 'cx.new.study.upload';
    const before = await setup.evaluate(key => chrome.storage.local.get(key), preference);
    const searchCount = searches;
    await first.bringToFront();
    await first.waitForSelector(bar, { visible: true, timeout: 6000 });
    assert.deepEqual(await first.$$eval(bar + ' [role="tab"]', tabs => tabs.map(tab => tab.textContent.trim())),
      ['结果', '题库配置', '题库状态', '缓存', '学习设置', '答题设置', '用户协议']);
    assert.equal(await first.$(root + ' details[data-cx-panel-settings]'), null,
      'the ordinary extension has no separate collapsible answer settings entry');

    const chooseTab = async id => {
      await first.click(bar + ' [data-cx-panel-tab="' + id + '"]');
      await first.waitForSelector(root + ' [data-cx-panel-tab-panel="' + id + '"]', { visible: true, timeout: 6000 });
      assert.deepEqual(await first.$$eval(bar + ' [aria-selected="true"]', tabs => tabs.map(tab => tab.dataset.cxPanelTab)), [id]);
      assert.deepEqual(await first.$$eval(root + ' [role="tabpanel"]', panels =>
        panels.filter(panel => panel.getClientRects().length > 0).map(panel => panel.dataset.cxPanelTabPanel)), [id]);
      assert.equal(await first.$eval(root, panel => Array.from(panel.querySelectorAll('button')).some(button =>
        ['暂停答题', '继续答题'].includes(button.textContent.trim()) && button.getClientRects().length > 0
        && !button.closest('[role="tabpanel"]'))), true, 'the primary answer control remains visible outside the tabs');
    };
    const chooseAction = async label => {
      const option = await first.evaluateHandle((selector, text) => Array.from(document.querySelectorAll(selector))
        .find(button => button.textContent.trim() === text), answerPanel + ' button[aria-pressed]', label);
      try {
        assert.ok(option.asElement(), 'answer setting option: ' + label);
        await option.asElement().click();
      } finally { await option.dispose(); }
    };
    const viewport = first.viewport();
    try {
      await first.setViewport({ ...viewport, width: 320 });
      await chooseTab('answer');
      assert.equal(await first.$eval(bar, element => {
        const selected = element.querySelector('[aria-selected="true"]').getBoundingClientRect();
        const bounds = element.getBoundingClientRect();
        const wraps = element.lastElementChild.offsetTop > element.firstElementChild.offsetTop;
        return (wraps || element.scrollWidth > element.clientWidth)
          && selected.left >= bounds.left - 1 && selected.right <= bounds.right + 1
          && selected.top >= bounds.top - 1 && selected.bottom <= bounds.bottom + 1;
      }), true, 'the selected answer tab remains fully visible when the narrow strip wraps or scrolls');
    } finally {
      await first.setViewport(viewport);
    }
    const labels = await first.$$eval(answerPanel + ' label', entries => entries.map(entry => entry.textContent.trim()));
    for (const label of ['自动答题', 'AI 兜底搜题', 'AI 兜底失败后行为', '完成后动作', '考试自动交卷', '日志窗口', '本地题库缓存']) {
      assert.ok(labels.includes(label), 'answer settings still expose ' + label);
    }
    try {
      await chooseAction('自动保存');
      await setup.waitForFunction(async key => (await chrome.storage.local.get(key))[key] === 'save', { timeout: 6000, polling: 75 }, preference);
      await chooseTab('overview');
      await chooseTab('answer');
      assert.equal(await first.$$eval(answerPanel + ' button[aria-pressed="true"]', buttons =>
        buttons.some(button => button.textContent.trim() === '自动保存')), true);
    } finally {
      await chooseTab('answer');
      await chooseAction(before[preference] === 'save' ? '自动保存' : '自动提交');
      if (!Object.hasOwn(before, preference)) {
        await setup.waitForFunction(async key => (await chrome.storage.local.get(key))[key] === 'submit', { timeout: 6000, polling: 75 }, preference);
        await setup.evaluate(key => chrome.storage.local.remove(key), preference);
      }
      await chooseTab('overview');
    }
    assert.equal(searches, searchCount, 'settings changes do not start a search on a passive page');
  });
  await t.test('the private withdrawal lock retires an in-flight status read and open answer controls across tabs', async () => {
    // Drive the same two storage markers as the worker without changing
    // this fixture's server consent. The withdrawal suite covers the full
    // two-step user action, lost acknowledgement and fresh confirmation.
    const markers = ['agreement.withdrawal-hold.v1', 'agreement.settings-locked.v1'];
    const preference = 'cx.new.study.upload';
    const before = await setup.evaluate(key => chrome.storage.local.get(key), preference);
    const status = await browser.newPage(), answer = await browser.newPage();
    const choose = async (page, name) => {
      await page.bringToFront();
      const tab = '[data-cx-panel-tab="' + name + '"]';
      await page.waitForSelector(tab + ':enabled:not([aria-disabled="true"])', { timeout: 6000 });
      // A background agreement refresh can rebuild the tab strip between
      // Puppeteer's scroll and click. Resolve and dispatch in one turn.
      await page.evaluate(selector => document.querySelector(selector).click(), tab);
    };
    const frozen = page => page.waitForFunction(() =>
      document.querySelector('[data-cx-panel-tab="tiku"]:enabled:not([aria-disabled="true"])') &&
      document.querySelector('iframe[data-cx-tiku-settings-frame]') &&
      ['status', 'answer'].every(name => {
        const tab = document.querySelector('[data-cx-panel-tab="' + name + '"]');
        return tab && !tab.disabled && tab.getAttribute('aria-disabled') === 'true';
      }) && !document.querySelector('[data-cx-status-kind], [data-cx-panel-tab-panel="answer"] button'),
    { timeout: 6000, polling: 75 });
    const requests = statusHits.length;
    let started, resume;
    const sent = new Promise(resolve => { started = resolve; });
    delayedStatus = { started, wait: new Promise(resolve => { resume = resolve; }) };
    try {
      await Promise.all([status.goto(ownedPage + 'fixture/inflight'), answer.goto(ownedPage + 'fixture/settings')]);
      await choose(answer, 'answer');
      const oldAction = await answer.evaluateHandle(() =>
        Array.from(document.querySelectorAll('[data-cx-panel-tab-panel="answer"] button'))
          .find(button => button.textContent.trim() === '自动保存'));
      assert.ok(oldAction.asElement());
      await choose(status, 'status');
      await Promise.race([sent, new Promise((_, reject) => {
        setTimeout(() => reject(new Error('no authorized status request to suspend')), 5000).unref();
      })]);
      await setup.evaluate(([hold, lock]) => chrome.storage.local.set({ [hold]: 'withdrawal-unconfirmed', [lock]: true }), markers);
      await Promise.all([frozen(status), frozen(answer)]);
      for (const page of [status, answer]) {
        assert.equal(await page.$eval('[data-cx-panel-tab][aria-selected="true"]', el => el.dataset.cxPanelTab), 'agreement');
      }
      resume();
      await answer.evaluate((button, key) => {
        button.click();
        document.dispatchEvent(new CustomEvent('chaoxing-plus:shared-store-sync', { detail: { [key]: 'save' } }));
        document.querySelector('[data-cx-panel-tab="status"]').click();
      }, oldAction, preference);
      await answer.bringToFront();
      await answer.keyboard.press('Enter');
      await frozen(answer);
      await choose(answer, 'study');
      await answer.waitForSelector('[data-cx-deep-thinking-toggle]:disabled');
      assert.ok(await answer.$('[data-cx-panel-tab-panel="study"] button:enabled'));
      await choose(answer, 'cache');
      await status.reload();
      await frozen(status);
      assert.equal(statusHits.length, requests + 1, 'no follow-up series or stale status refresh');
      assert.deepEqual(await setup.evaluate(key => chrome.storage.local.get(key), preference), before);
      await setup.evaluate(keys => chrome.storage.local.remove(keys), markers);
      // Removing the synthetic markers alone is not a receipt. Re-read
      // the unchanged server consent just as a real re-sign does.
      const confirmed = await openPrivateReader();
      try { await waitUi(confirmed, '服务端已确认同意当前版本'); }
      finally { await confirmed.close(); }
      await answer.waitForSelector('[data-cx-panel-tab="answer"]:enabled:not([aria-disabled="true"])');
      await answer.evaluate(button => button.click(), oldAction);
      assert.deepEqual(await setup.evaluate(key => chrome.storage.local.get(key), preference), before);
      await oldAction.dispose();
      delayedStatus = undefined;
      await choose(status, 'status');
      await status.waitForSelector('[data-cx-status-kind="empty"]', { timeout: 8000 });
      assert.equal(statusHits.length, requests + 3, 'a fresh status read can run independently');
    } finally {
      resume();
      delayedStatus = undefined;
      await setup.evaluate(keys => chrome.storage.local.remove(keys), markers);
      await Promise.all([status.close(), answer.close()]);
      await first.bringToFront();
      await waitUi(first, '已确认同意');
    }
  });
  await t.test('a signed provider outage keeps the panel open without extra requests from other tabs', async () => {
    const work = await browser.newPage(), other = await browser.newPage(), review = await browser.newPage();
    const before = { reads, consents, searches };
    try {
      unavailable = true;
      await work.bringToFront();
      await work.goto(workUrl);
      await hiddenReader(work);
      await setup.waitForFunction(async key => (await chrome.storage.local.get(key))[key]?.phase === 'accepted-offline'
        && (await chrome.alarms.get('agreement.offline-recheck'))?.periodInMinutes === 5,
      { timeout: 6000, polling: 75 }, agreementViewKey);
      const panel = '#panel-common-work-results';
      await work.waitForSelector(panel, { timeout: 6000 });
      assert.ok(await work.$eval(panel, node => node.getClientRects().length > 0));
      await work.click(panel + ' [data-cx-panel-tab="tiku"]');
      await work.waitForSelector(panel + ' [data-cx-panel-tab-panel="tiku"]', { visible: true, timeout: 6000 });
      assert.equal(await work.$eval('#cx-plus-agreement', host => host.hidden), true);
      assert.equal(await work.$('.swal2-confirm'), null);
      const failed = outageHits;
      await other.goto(ownedPage);
      await hiddenReader(other);
      await work.bringToFront();
      await work.setOfflineMode(true);
      await work.waitForFunction(() => !navigator.onLine && document.getElementById('cx-plus-agreement').hidden);
      assert.equal(outageHits, failed, 'mounting and switching tabs share the failed-provider backoff');
      assert.deepEqual({ reads, consents, searches }, before);
      unavailable = false;
      await work.setOfflineMode(false);
      await work.waitForFunction(() => navigator.onLine);
      await waitUi(work, '已确认同意');
      await setup.waitForFunction(async () => !await chrome.alarms.get('agreement.offline-recheck'), { timeout: 6000, polling: 75 });
      assert.deepEqual({ reads, consents, searches }, before, 'same version does not re-download the body or re-consent');
    } finally {
      unavailable = false;
      await work.setOfflineMode(false).catch(() => {});
      // A diagnostic assertion should not leave later cases in outage backoff.
      await review.goto(new URL('extension-agreement.html', setup.url()).href).catch(() => {});
      await review.evaluate(() => chrome.runtime.sendMessage({
        kind: 'chaoxing-plus:agreement', operation: 'refresh', online: true
      })).catch(() => {});
      await Promise.all([work.close(), other.close(), review.close()]);
    }
  });
  await t.test('authorized exam confirms once across navigation and prompts again on direct entry or refresh', async () => {
    const exam = await browser.newPage();
    try {
      await exam.goto(new URL(answeringRoute, ownedPage).href);
      await exam.waitForSelector('.swal2-popup .swal2-cancel', { timeout: 8000 });
      await exam.click('.swal2-popup .swal2-cancel');
      await exam.waitForSelector('.swal2-popup', { hidden: true });
      assert.equal(previewCalls, 0);
      assert.deepEqual(examSearches, []);
      assert.equal(new URL(exam.url()).pathname, answeringPath);
    } finally { await exam.close(); }

    const acceptedExam = await browser.newPage();
    const countdowns = [];
    acceptedExam.on('console', message => {
      const marker = '[chaoxing-plus][exam] ';
      const line = message.text();
      if (!line.startsWith(marker)) return;
      const record = JSON.parse(line.slice(marker.length));
      if (record.event === 'countdown-started') countdowns.push(record.entry);
    });
    try {
      await acceptedExam.goto(new URL(answeringRoute, ownedPage).href);
      await acceptedExam.waitForSelector('.swal2-popup .swal2-confirm', { timeout: 8000 });
      assert.equal(previewCalls, 0, 'preview waits for the choice');
      await Promise.all([acceptedExam.waitForNavigation(), acceptedExam.click('.swal2-popup .swal2-confirm')]);
      assert.equal(acceptedExam.url(), new URL(previewRoute, ownedPage).href);
      await acceptedExam.waitForFunction(() => document.querySelector('#answer1')?.value === 'xy'
        && document.querySelector('#answer2')?.value === 'xy');
      await acceptedExam.waitForFunction(() => document.body.textContent.includes('请核对后手动保存或交卷'));
      assert.deepEqual(countdowns, ['answering'], 'native preview navigation must reuse the first confirmation exactly once');
      assert.equal(previewCalls, 1);
      assert.equal(await acceptedExam.evaluate(() => window.examWriteCalls), 0);
      assert.deepEqual(examSearches, previewQuestions.map(question => ({ question, type: 1, options: previewOptions })));

      const assertManualPreview = async (page, cause) => {
        await page.waitForSelector('.swal2-popup .swal2-cancel', { timeout: 8000 });
        assert.equal(await page.$eval('#answer1', element => element.value), '', cause);
        assert.equal(examSearches.length, previewQuestions.length, cause);
        await page.click('.swal2-popup .swal2-cancel');
        await page.waitForSelector('.swal2-popup', { hidden: true });
      };
      const directExam = await browser.newPage();
      try {
        await directExam.goto(new URL(previewRoute, ownedPage).href);
        await assertManualPreview(directExam, 'a tab that opens preview directly must still confirm');
      } finally { await directExam.close(); }

      await acceptedExam.reload();
      await assertManualPreview(acceptedExam, 'reload cannot reuse an already consumed confirmation');
      assert.deepEqual(countdowns, ['answering', 'preview']);
    } finally { await acceptedExam.close(); }
  });
  await t.test('authorized stepwise exam honors the page-wide preview prohibition', async () => {
    const exam = await browser.newPage();
    try {
      await exam.goto(new URL(answeringPath + '?stepwise=1', ownedPage).href);
      await exam.waitForSelector('.swal2-popup .swal2-confirm', { timeout: 8000 });
      await exam.click('.swal2-popup .swal2-confirm');
      await exam.waitForFunction(() => document.querySelector('#answer1')?.value === 'xy');
      assert.equal(new URL(exam.url()).pathname, answeringPath);
      assert.equal(previewCalls, 1);
      assert.deepEqual(examSearches.at(-1), { question: 'Owned exam stepwise question', type: 1, options: ['A. First', 'B. Second'] });
    } finally { await exam.close(); }
  });
  holdLookup = true;
  const previousWorkPage = await protectedOrdinaryEntry(true, true);
  await previousWorkPage.$eval('input[type=radio]', input => { input.checked = true; });
  assert.notEqual(await previousWorkPage.$('input[type=radio]:checked'), null);
  assert.ok(searches > 0, 'the actual packaged, accepted ordinary runtime performed an owned fixture request');
  assert.equal(consents, 1);
  assert.equal(enrollments, 1);
  assert.equal(await setup.evaluate(async () => (await chrome.storage.local.get('agreement.install.v1'))['agreement.install.v1']), 'complete');

  const ownedCourse = await browser.newPage();
  const courseReports = [];
  ownedCourse.on('console', message => courseReports.push(message.text()));
  await ownedCourse.goto(ownedPage + 'mycourse/studentstudy?courseId=course&clazzid=class&chapterId=chapter&mooc2=1');
  for (let n = 0; n < 180 && !courseReports.some(line => line.includes('Owned passive attachment')); n++) {
    await new Promise(resolve => setTimeout(resolve, 100));
  }
  assert.ok(courseReports.some(line => line.includes('Owned passive attachment')),
    'the actual ordinary disabled-media scan names the valid MAIN attachment: ' + courseReports.slice(-12).join('; '));
  assert.equal(await ownedCourse.frames().find(frame => frame.url().includes('/fixture/audio')).$eval('audio', node => node.paused), true);
  await ownedCourse.close();
  const searchesBeforeVersion = searches;

  version = 'v2'; broken = true;
  await protectedOrdinaryEntry(false);
  assert.equal(searches, searchesBeforeVersion, 'invalid document blocks the actual runtime');
  await hiddenReader(first);
  const invalidReader = await openPrivateReader();
  try {
    await visibleReader(invalidReader);
    await waitUi(invalidReader, '摘要未通过校验');
    assert.match(await invalidReader.$eval('pierce/.body', node => node.textContent), / v1/,
      'the private reader alone can show the previously verified document');
    assert.equal(await deniedButton(invalidReader), true);
  } finally { await invalidReader.close(); }
  broken = false;
  await first.bringToFront();
  await first.setOfflineMode(true);
  await first.waitForFunction(() => !navigator.onLine);
  await hiddenReader(first);
  await first.setOfflineMode(false);
  await waitUi(first, '协议已更新'); await waitUi(second, '协议已更新');
  assert.equal(await deniedButton(first), true);
  const byText = async (tab, text) => {
    const handle = await tab.evaluateHandle(value => Array.from(document.querySelectorAll('#panel-common-work-results button'))
      .find(node => node.textContent === value && node.getClientRects().length > 0), text);
    assert.ok(handle.asElement(), 'visible control: ' + text);
    await handle.evaluate(element => element.click()); // Exercise the mounted panel handler independent of overlay geometry.
  };
  await previousWorkPage.bringToFront();
  await waitUi(previousWorkPage, '协议已更新');
  await click(previousWorkPage, 'dismiss');
  const beforeReset = agreementStatusHits;
  const clearedControls = await previousWorkPage.evaluate(() => {
    const button = Array.from(document.querySelectorAll('#panel-common-work-results button'))
      .find(node => node.textContent === '清空结果' && node.getClientRects().length > 0);
    if (!button || button.disabled) return false;
    button.click(); // Exercise the existing control; authority still comes only from the worker.
    return true;
  });
  assert.equal(clearedControls, true);
  for (let n = 0; n < 100 && agreementStatusHits === beforeReset; n++) await new Promise(resolve => setTimeout(resolve, 50));
  assert.ok(agreementStatusHits > beforeReset, 'clearing consulted live service authority');

  assert.notEqual(await previousWorkPage.$('input[type=radio]:checked'), null, 'revocation preserves owned form input');
  assert.equal(searches, searchesBeforeVersion);
  await previousWorkPage.close();
  holdLookup = false;
  await first.bringToFront();
  unavailable = true;
  await first.setOfflineMode(true);
  await first.waitForFunction(() => !navigator.onLine);
  await hiddenReader(first);
  await protectedOrdinaryEntry(false);
  assert.equal(searches, searchesBeforeVersion, 'unreachable authority cannot release a new ordinary lookup');
  assert.equal(consents, 1);
  unavailable = false;
  await first.bringToFront();
  await first.setOfflineMode(false);
  await first.waitForFunction(() => navigator.onLine);
  try {
    await waitUi(first, '协议已更新');
  } catch {
    // Per-tab DevTools network emulation need not deliver both events to a backgrounded window.
    // Passive pages no longer offer a network-error popup; retry in the private reader.
    const review = await openPrivateReader();
    try {
      await click(review, 'retry');
      await waitUi(review, '协议已更新');
    } finally { await review.close(); }
    await waitUi(first, '协议已更新');
  }
  await second.close();
  await first.reload(); await waitUi(first, '协议已更新');
  assert.equal(await deniedButton(first), true);
  assert.ok(reads >= 3);
  // Restore from a lifecycle suspension without duplicate panels/listeners.
  await first.evaluate(() => window.dispatchEvent(new PageTransitionEvent('pagehide', { persisted: true })));
  assert.equal(await first.$('#cx-plus-agreement'), null);
  await first.evaluate(() => window.dispatchEvent(new PageTransitionEvent('pageshow', { persisted: true })));
  await waitUi(first, '协议已更新');
  assert.equal((await first.$$('#cx-plus-agreement')).length, 1);

  const beforeStatus = statusHits.length;
  await first.bringToFront();
  await byText(first, '题库状态');
  await first.waitForSelector('[data-cx-panel-tab="agreement"][aria-selected="true"]', { timeout: 8000 });
  assert.equal(await first.$('[data-cx-status-kind]'), null);
  assert.equal(statusHits.length, beforeStatus, 'the updated agreement must be signed before either status read');
  await click(first, 'dismiss');
  await byText(first, '题库配置');
  const iframe = await first.waitForSelector('iframe[data-cx-tiku-settings-frame]', { visible: true });
  const settings = await iframe.contentFrame();
  assert.equal(settings.url(), new URL('extension-tiku-settings.html', setup.url()).href);
  assert.equal(await iframe.evaluate(frame => frame.contentDocument), null, 'website cannot read the extension-origin form');
  assert.equal(await first.$('pierce/.source-base'), null, 'website DOM has no credential inputs');
  const clickSetting = async (name, keyboard = false) => {
    const button = await settings.waitForSelector('.' + name + ':enabled', { visible: true, timeout: 12000 });
    await button.scrollIntoView();
    // OOPIF click hit testing can lag one compositor frame after scrolling the parent panel.
    await first.evaluate(() => new Promise(resolve => requestAnimationFrame(() => requestAnimationFrame(resolve))));
    if (keyboard) await button.press('Space');
    else await button.click();
  };
  await settings.waitForSelector('.source-save:enabled');
  assert.equal(await settings.$eval('.source-key', input => input.value), '', 'stored token is never pre-filled');
  assert.equal(await settings.$eval('#token-hint', hint => hint.textContent), '留空则继续使用原令牌。如需更新，请输入新令牌。');
  await settings.type('.source-key', 'unsubmitted-draft');
  await byText(first, '结果');
  await byText(first, '题库配置');
  assert.equal(await settings.$eval('.source-key', input => input.value), 'unsubmitted-draft', 'unrelated panel re-render retains the iframe');
  assert.deepEqual(await settings.$$eval('.actions button', buttons => buttons.map(b => b.textContent)),
    ['保存', '取消', '删除已保存的令牌', '跳转到网站']);
  const activeSource = await settings.$eval('.source-base', el => el.value);
  const editBase = value => settings.$eval('.source-base', (el, value) => {
    el.value = value;
    el.dispatchEvent(new Event('input', { bubbles: true }));
  }, value);
  await editBase(activeSource + '/');
  assert.match(await settings.$eval('#token-hint', el => el.innerText), /留空则继续使用原令牌/u);
  await editBase('https://draft.invalid/ignored');
  assert.match(await settings.$eval('#token-hint', el => el.innerText), /不适用于此服务.*清除原令牌/u);
  assert.equal(await settings.$eval('.source-key', input => input.placeholder), '可留空');
  await clickSetting('source-website', true);
  assert.match(await settings.$eval('.source-status', el => el.textContent), /先保存或取消/);
  await clickSetting('source-cancel', true);
  assert.deepEqual(await settings.evaluate(() => [document.querySelector('.source-base').value, document.querySelector('.source-key').value]),
    [activeSource, ''], 'cancel resets the form without writing the draft');
  assert.equal(await settings.$eval('.source-key', input => input.placeholder), '已保存');
  const beforeDiagnosis = healthHits;
  await clickSetting('source-probe');
  const sourceMessage = (tab, text) => tab.waitForFunction(value =>
    document.querySelector('.source-status')?.textContent.includes(value), { timeout: 12000 }, text)
    .catch(async cause => {
      const observed = await tab.$eval('.source-status', node => node.textContent);
      throw new Error('题库配置状态：期望 ' + text + '，实际 ' + JSON.stringify(observed), { cause });
    });
  await sourceMessage(settings, '同意当前用户协议');
  assert.equal(await settings.$eval('.source-status', el => el.dataset.tone), 'warning');
  assert.equal(await settings.$eval('.source-agreement', el => !el.hidden && el.href), readerURL);
  assert.equal(healthHits, beforeDiagnosis, 'diagnosing an approved provider still requires current consent');
  const updated = await openPrivateReader();
  try {
    await visibleReader(updated);
    await updated.$eval('pierce/.body', el => { el.scrollTop = el.scrollHeight; });
    await enabled(updated);
    await click(updated, 'accept');
    await waitUi(updated, '服务端已确认同意当前版本');
  } finally { await updated.close(); }
  await first.bringToFront();
  await byText(first, '题库状态');
  for (let n = 0; n < 60 && statusHits.length < beforeStatus + 2; n++) await new Promise(resolve => setTimeout(resolve, 75));
  assert.deepEqual(statusHits.slice(beforeStatus), Array(2).fill({ second: false, authorized: true, hasAuthorization: true }));
  await first.waitForSelector('[data-cx-status-kind="empty"]', { visible: true, timeout: 8000 });
  await byText(first, '题库配置');
  await clickSetting('source-probe', true);
  await sourceMessage(settings, '已用 3/2 台');
  assert.equal(await settings.$eval('.source-status', el => el.dataset.tone), 'success');
  assert.equal(await settings.$eval('.source-agreement', el => el.hidden), true);
  assert.equal(healthHits, beforeDiagnosis + 1);
  const beforeSwitch = statusHits.length;
  await settings.$eval('.source-base', (el, value) => { el.value = value; }, 'https://127.0.0.1:' + port + '/');
  await clickSetting('source-probe');
  await sourceMessage(settings, '请先确认并保存当前输入');
  assert.equal(healthHits, beforeDiagnosis + 1, 'unsaved address does not test the old address');
  await settings.$eval('.source-base', (el, value) => { el.value = value; }, base);
  await settings.$eval('.source-key', (el, value) => { el.value = value; }, secondAccess);
  await clickSetting('source-probe');
  await sourceMessage(settings, '请先确认并保存当前输入');
  assert.equal(healthHits, beforeDiagnosis + 1, 'unsaved token does not test the old token');
  await settings.$eval('.source-base', (el, value) => { el.value = value; }, 'https://127.0.0.1:' + port + '/');
  await clickSetting('source-save');
  await sourceMessage(settings, '题库地址已确认');
  await first.bringToFront();
  await byText(first, '题库状态'); // Keep the already-mounted status consumer.

  for (let n = 0; n < 60 && statusHits.length < beforeSwitch + 2; n++) await new Promise(resolve => setTimeout(resolve, 75));
  assert.deepEqual(statusHits.slice(beforeSwitch), Array(2).fill({ second: true, authorized: true, hasAuthorization: true }));
  await byText(first, '题库配置');
  const website = 'https://127.0.0.1:' + port + '/';
  const beforeHome = websiteRequests.length;
  await settings.$eval('.source-website', button => button.click());
  assert.equal(websiteRequests.length, beforeHome);
  const openHome = browser.waitForTarget(target => target.type() === 'page' && target.url() === website, { timeout: 8000 });
  await clickSetting('source-website', true);
  const homeTab = await (await openHome).page();
  await sourceMessage(settings, '已打开网站首页');
  assert.deepEqual(websiteRequests.slice(beforeHome), [{target: '/', auth: undefined, proof: undefined}]);
  await homeTab.close();
  await first.bringToFront();
  await clickSetting('source-clear', true);
  await sourceMessage(settings, '再次确认');
  await clickSetting('source-cancel', true);
  assert.equal(await settings.$eval('.source-clear', button => button.textContent), '删除已保存的令牌');
  await clickSetting('source-clear', true);
  await sourceMessage(settings, '再次确认');
  await settings.$eval('.source-clear', button => button.click());
  assert.equal((await setup.evaluate(async () => (await chrome.storage.local.get('common.settings.tiku-adapter.key'))['common.settings.tiku-adapter.key'])), secondAccess,
    'synthetic confirmation does not clear a local token');
  await clickSetting('source-clear', true);
  await sourceMessage(settings, '已移除本地令牌');
  assert.equal(await settings.$eval('.source-clear', button => button.disabled), true);
  assert.match(await settings.$eval('#token-hint', el => el.innerText), /尚未保存访问令牌/u);
  await clickSetting('source-probe', true);
  await sourceMessage(settings, '请先配置访问令牌');
  assert.equal(healthHits, beforeDiagnosis + 1, 'revoked key does not create a new health request');
  const beforeClearRefresh = statusHits.length;
  await first.bringToFront();
  await byText(first, '题库状态');
  await first.waitForFunction(() => document.body.textContent.includes('状态数据需要通过访问令牌读取。请在「题库配置」里填写访问令牌后刷新。'));
  assert.equal(statusHits.length, beforeClearRefresh);

  await setup.evaluate(() => chrome.storage.local.set({ 'common.settings.extension-enabled': false }));
  const off = await browser.newPage();
  await off.goto(ownedPage + 'fixture/off');
  await waitUi(off, '扩展已停用');
  assert.equal(await off.$('#panel-common-work-results'), null);
  assert.equal(await off.$('.swal2-container'), null);
});
