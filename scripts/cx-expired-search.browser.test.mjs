import assert from 'node:assert/strict';
import { createServer } from 'node:http';
import { readFile } from 'node:fs/promises';
import { createRequire } from 'node:module';
import { resolve } from 'node:path';
import test, { after, before } from 'node:test';
import ts from '@typescript/typescript6';

const puppeteer = createRequire(resolve(process.env.CX_BROWSER_DEPENDENCIES ?? '.', 'package.json'))('puppeteer');
const functions = new Set([
  'searchIFrame', 'searchJob', 'mergeVisibleContentState', 'isVisibleQuestionFallbackState',
  'getStudyAttachmentDiagnostics', 'getStudyJobDiagnostics', 'getStudyMediaDiagnostics',
  'isChapterTestExpired', 'isChapterTestLateSubmissionAllowed', 'courseWorkFrameIsVisible',
  'readCourseWorkFrameIdentity', 'findCourseWorkFrame', 'courseStatusIsVisible'
]);
let browser;
let server;
let origin;
let runtime;

const status = (text) => `<div class="newTestCon"><span class="testTit_status">${text}</span></div>`;
const closed = status('已截止，不能作答');
const late = status('已截止，但允许补交');
const question = '<div class="TiMu">synthetic question</div>';

before(async () => {
  const ast = ts.createSourceFile('cx.ts', await readFile('src/projects/cx.ts', 'utf8'), ts.ScriptTarget.Latest, true);
  const declarations = ast.statements
    .filter(node => ts.isFunctionDeclaration(node) && functions.has(node.name?.text))
    .map(node => node.getText(ast)).join('\n');
  runtime = ts.transpileModule(`(() => {
    const $gm = {unsafeWindow: window};
    const readCurrentCourseAttachments = () => window.attachments;
    let tasks = {};
    const getDeferredChapterContext = () => ({tabKey: 'fixture-tab', state: {tasks}});
    const domSearch = (selectors, doc) => Object.fromEntries(Object.entries(selectors).map(([name, selector]) => [name, doc.querySelector(selector)]));
    const logDebug = () => {};
    const CXAnalyses = {getCurrentChapterStayKey: () => 'fixture', isCurrentChapterFinished: () => false};
    const buildChapterCorrelationId = () => 'fixture';
    const $message = {warn() {}};
    const $console = {warn() {}};
    ${declarations}
    window.scan = (retryId) => {
      const target = retryId ? {tabKey: 'fixture-tab', jobId: retryId, state: 'deferred',
        terminalExpired: false, attempts: 0, missingVisits: 0} : undefined;
      tasks = target ? {legacy: target} : {};
      const jobs = [];
      const result = searchJob({ enableMedia: true, enableAnswer: true, enableChapterTest: true }, jobs, target);
      return {
        expired: result.confirmedExpiredJobIds ?? [], late: result.lateAllowedJobIds ?? [],
        unmapped: result.unmappedContent ?? false, job: result.job?.jobId ?? null,
        jobs: jobs.map(job => job.jobId),
        located: typeof findCourseWorkFrame === 'function' ? findCourseWorkFrame(document, 'closed')?.id ?? null : null
      };
    };
  })();`, { compilerOptions: { target: ts.ScriptTarget.ES2020 } }).outputText;
  const bodies = { closed, late: late + question, conflict: late + closed + question, normalWork: question,
    transparentLate: `<div style="opacity:0">${late}</div>${question}`,
    quoted: `<div class="TiMu">${late}</div>`, ordinary: '<video id="video"></video>', unknown: '<p>unknown</p>' };
  server = createServer((req, res) => {
    const url = new URL(req.url, 'http://127.0.0.1');
    res.setHeader('Content-Type', 'text/html; charset=utf-8');
    res.end(`<!doctype html><body>${bodies[url.searchParams.get('kind')] ?? ''}</body>`);
  });
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  origin = `http://127.0.0.1:${server.address().port}`;
  browser = await puppeteer.launch({
    headless: true, executablePath: process.env.CX_BROWSER_EXECUTABLE,
    args: ['--no-first-run', '--no-proxy-server', '--disable-background-networking']
  });
});

after(async () => {
  await browser?.close();
  if (server) await new Promise(resolve => server.close(resolve));
});

const frame = (kind, jobId, { attribute, hidden = false, work = true, id = kind } = {}) => ({
  id, attribute, hidden,
  url: `${work ? '/mooc-ans/api/work' : '/fixture/media'}?kind=${kind}${jobId ? `&jobid=${jobId}` : ''}`
});

async function open(t, frames, attachmentIds, outerMarkup = '') {
  const page = await browser.newPage();
  t.after(() => page.close());
  await page.setRequestInterception(true);
  page.on('request', req => req.url().startsWith(`${origin}/`) ? void req.continue() : void req.abort());
  await page.goto(origin);
  await page.evaluate(async ({ frames, attachmentIds, outerMarkup }) => {
    document.body.innerHTML = outerMarkup;
    window.attachments = attachmentIds.map(jobid => ({jobid, job: true, isPassed: false, property: {_jobid: jobid}}));
    await Promise.all(frames.map(({id, url, attribute, hidden}) => new Promise(resolve => {
      const element = document.createElement('iframe');
      element.id = id;
      element.hidden = hidden;
      if (attribute) element.setAttribute('jobid', attribute);
      element.addEventListener('load', resolve, {once: true});
      element.src = url;
      document.body.appendChild(element);
    })));
  }, {frames, attachmentIds, outerMarkup});
  await page.addScriptTag({content: runtime});
  return page;
}

test('real search queues both typed outcomes and the ordinary job even when the runnable frame appears first', async t => {
  const page = await open(t, [
    frame('ordinary', 'media', { work: false, attribute: 'media' }),
    frame('late', 'late'),
    frame('closed', 'closed'),
    frame('unknown', undefined, { attribute: 'unmapped' })
  ], ['media', 'late', 'closed']);
  assert.deepEqual(await page.evaluate(() => window.scan()), {
    expired: ['closed'], late: ['late'], unmapped: true, job: 'media', jobs: ['media'], located: 'closed'
  });
});

test('a legacy ordinary retry emits strict deadline signals and never invokes the ordinary worker for either outcome', async t => {
  const page = await open(t, [
    frame('late', 'late'),
    frame('closed', 'closed'),
  ], ['late', 'closed']);
  const expected = {
    expired: ['closed'], late: ['late'], unmapped: false, job: null, jobs: [], located: 'closed'
  };
  assert.deepEqual(await page.evaluate(() => window.scan('closed')), expected);
  assert.deepEqual(await page.evaluate(() => window.scan('late')), expected);
});

test('only trusted frame-scoped status and unique matching IDs can permit late submission', async t => {
  const page = await open(t, [
    frame('conflict', 'both'),
    frame('quoted', 'quoted'),
    frame('unknown', 'outer'), // Parent markup cannot authorize the iframe.
    frame('late', 'disagrees', { attribute: 'other' }),
    frame('late', 'hidden', { hidden: true, id: 'hidden' }),
  ], ['both', 'quoted', 'outer', 'disagrees', 'other', 'hidden'], late);
  const result = await page.evaluate(() => window.scan('both'));
  assert.deepEqual(result.expired, ['both']);
  assert.deepEqual(result.late, []);
  assert.equal(result.job, null);
});

test('ambiguous attachment/frame IDs and unknown loaded work identity remain unresolved', async t => {
  const page = await open(t, [
    frame('late', 'duplicated'),
    frame('late', 'duplicated', { id: 'duplicated-clone' }),
    frame('late', 'ambiguous', { id: 'ambiguous' }),
    frame('closed', undefined),
  ], ['duplicated', 'ambiguous', 'ambiguous', 'missing']);
  const result = await page.evaluate(() => window.scan('duplicated'));
  assert.deepEqual(result.late, []);
  assert.deepEqual(result.expired, []);
  assert.equal(result.job, null);
  assert.equal(result.unmapped, true);
  assert.equal(result.located, null);
});

test('a transparent ancestor cannot make old status text authorize a late submission', async t => {
  const page = await open(t, [frame('transparentLate', 'transparent')], ['transparent']);
  const result = await page.evaluate(() => window.scan('transparent'));
  assert.deepEqual(result.late, []);
});

test('a duplicate ordinary view cannot run a job whose same ID also has explicit deadline evidence', async t => {
  const page = await open(t, [
    frame('normalWork', 'echo', { attribute: 'echo' }),
    frame('closed', 'echo'),
  ], ['echo']);
  const result = await page.evaluate(() => window.scan());
  assert.deepEqual(result.expired, []);
  assert.deepEqual(result.late, []);
  assert.equal(result.job, null);
  assert.equal(result.unmapped, true);
});
