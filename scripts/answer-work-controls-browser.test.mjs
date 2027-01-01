import test, { before, after } from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { createRequire } from 'node:module';
import { resolve } from 'node:path';
import ts from '@typescript/typescript6';

const browserRequire = createRequire(resolve(process.env.CX_BROWSER_DEPENDENCIES ?? '.', 'package.json'));
const puppeteer = browserRequire('puppeteer');
let browser;
let runtime;

before(async () => {
  const source = await readFile('src/projects/common.ts', 'utf8');
  const parsed = ts.createSourceFile('common.ts', source, ts.ScriptTarget.Latest, true);
  const names = new Set([
    'createElement', 'createWorkResultsPanel', 'renderWorkResultsPanel', 'getWorkResultStats',
    'applyActionButtonStyle', 'applySectionCardStyle', 'createWorkResultsDetail', 'createStatusBadge',
    // 面板表现层 helper：createWorkResultsPanel 直接调用它们，缺一个就 ReferenceError。
    'applySectionTitleStyle', 'applyHintTextStyle', 'applyControlChrome',
    'applyThinScrollbar', 'applyScrollPaneStyle', 'ensurePanelStyleSheet',
    'createPanelStatusStrip', 'resolvePanelOuterWidth',
    // 面板顶部页签：createWorkResultsPanel 现在用它们把板块收进互斥页签。
    'createPanelTabBar', 'createPanelTabPanel', 'createPanelRenderFailureView',
    // Windows 考试专用展示面板。
    'createExamAnswerAssistantPanel', 'createExamDisplayChip'
  ]);
  const resetNames = new Set(['clearAndRetryWorkResults', 'patchWorkResult', 'mergeIncomingWorkResults',
    'shouldPreserveExistingWorkResult', 'hasUsableWorkResultAnswer']);
  const declarations = parsed.statements.filter((node) => ts.isFunctionDeclaration(node)
    && (names.has(node.name?.text) || resetNames.has(node.name?.text) || node.name?.text === 'syncWorkResultsControlDocument'));
  assert.equal(declarations.filter((node) => names.has(node.name?.text)).length, names.size);
  const methods = [];
  const methodNames = new Set(['setRuntimeControls', 'clearRuntimeControls', 'refresh']);
  function visit(node) {
    if (ts.isMethodDeclaration(node) && methodNames.has(node.name.getText(parsed))) methods.push(node.getText(parsed));
    ts.forEachChild(node, visit);
  }
  visit(parsed);
  assert.equal(methods.length, methodNames.size);
  const pauseRuntime = ts.transpileModule(await readFile('src/projects/tab-answer-pause.ts', 'utf8'), {
    compilerOptions: { target: ts.ScriptTarget.ES2020, module: ts.ModuleKind.ESNext }
  }).outputText.replace(/^export /gm, '');
  const statusRuntime = ts.transpileModule(
    (await readFile('src/projects/work-results-status.ts', 'utf8')).replace(/^import type .*$/gm, ''),
    { compilerOptions: { target: ts.ScriptTarget.ES2020, module: ts.ModuleKind.ESNext } }
  ).outputText.replace(/^export /gm, '');
  const pauseSubscription = parsed.statements.find((node) => ts.isVariableStatement(node)
    && node.declarationList.declarations.some((item) => item.name.getText(parsed) === 'unsubscribeTabAnswerPause'));
  assert.ok(pauseSubscription);
  runtime = ts.transpileModule(`(() => {
    ${pauseRuntime}
    ${statusRuntime}
    // 面板表现层常量：与 common.ts 同名同值（顺带把红线钉死在测试里）。
    const PANEL_TOUCH_TARGET_MIN_HEIGHT = '32px';
    const PANEL_SCROLL_STYLE_ID = 'chaoxing-plus-panel-scroll-style';
    const PANEL_NARROW_VIEWPORT_PX = 400;
    const PANEL_MIN_VIEWPORT_MARGIN = 12;
    const state = {
      panels: { workResults: { root: document.querySelector('#panel'), body: document.querySelector('#body') } },
      workResults: { results: [], type: 'numbers', currentResultIndex: 0, runtimeControls: undefined,
        controlDocument: document, resetGeneration: 0 },
      apps: { localQuestionCaches: [] }
    };
    const panelPinkTheme = new Proxy({
      primary: '#1c1c1c', primaryDeep: '#1c1c1c', primarySoft: '#eeeeee',
      surface: '#f6f6f6', surfaceStrong: '#ffffff', border: '#e3e3e3', borderStrong: '#c6c6c6',
      text: '#1c1c1c', muted: '#525252', subtle: '#646464',
      activeFg: '#0c4a8a', activeBg: '#e0f0ff', activeBorder: '#2563eb',
      successFg: '#165d45', successBg: '#dcf3e6', successBorder: '#2f9e69',
      warningFg: '#80430c', warningBg: '#fdeecd', warningBorder: '#d97706',
      dangerFg: '#9c2943', dangerBg: '#fde2e7', dangerBorder: '#d63653'
    }, { get: (target, prop) => target[prop] ?? '#e5e7eb' });
    const panelShadowColor = () => 'transparent';
    const isWindowsHostRuntime = () => window.windowsExamOnly;
    const canShowFloatingPanel = () => true;
    const mountWindowsHostLogPanel = () => undefined;
    const getStudySettingValue = (_name, fallback) => fallback;
    const createConfigField = () => document.createElement('label');
    const createMetricChip = (label, value) => createElement('span', { text: label + value });
    const createTikuAdapterConfigSection = () => document.createElement('section');
    const createStudySettingsPanel = () => document.createElement('section');
    const applyQuestionTextWrapStyle = () => {};
    const createErrorSummaryBlock = (error) => createElement('div', { text: error });
    const setWorkResultsView = (type) => { state.workResults.type = type; renderWorkResultsPanel(); };
    const setWorkResults = (results, options) => {
      state.workResults.results = options?.preserveExisting === false ? results : mergeIncomingWorkResults(results);
      if (state.workResults.currentResultIndex >= state.workResults.results.length) {
        state.workResults.currentResultIndex = Math.max(state.workResults.results.length - 1, 0);
      }
      renderWorkResultsPanel();
    };
    const $message = { error: (message) => window.panelErrors.push(message) };
    window.panelErrors = [];
    ${declarations.map((node) => node.getText(parsed)).join('\n')}
    const tabAnswerPause = getTabAnswerPauseController();
    ${pauseSubscription.getText(parsed)}
    const methods = { ${methods.join(',\n')} };
    let current;
    const workers = {};
    window.panelHarness = {
      ...methods,
      attach(id, running = true, stopped = false, render = true, page = 'main') {
        current = workers[id] = { running, stopped, stops: 0, continues: 0 };
        const worker = current;
        const controls = {
          ownerDocument: page === 'main' ? document : document.querySelector('#child').contentDocument,
          isRunning: () => worker.running,
          isStopped: () => worker.stopped,
          stop() { worker.stopped = true; worker.stops += 1; },
          continuate() { worker.stopped = false; worker.continues += 1; }
        };
        if (render) methods.setRuntimeControls(controls);
        else state.workResults.runtimeControls = controls;
      },
      update(patch, render = true) { Object.assign(current, patch); if (render) methods.refresh(); },
      results() {
        setWorkResults([{
          question: 'Question', requested: true, resolved: true, finish: true,
          searchInfos: [{ name: 'tiku', results: [['Question', 'Answer', {}]] }]
        }]);
      },
      setCustomResults(items) { setWorkResults(items, { preserveExisting: false }); },
      patchResult(index, patch) { patchWorkResult(index, patch); },
      getResults() { return JSON.parse(JSON.stringify(state.workResults.results)); },
      attachLateRetry() {
        let release;
        const events = [];
        window.lateRetryHarness = { events, release: () => release(), results: () => state.workResults.results };
        setWorkResults([{ question: 'Q', requested: true, resolved: true, finish: true,
          searchInfos: [{ results: [['Q', 'Old answer']] }] }]);
        methods.setRuntimeControls({ ownerDocument: document,
          isRunning: () => false, isStopped: () => false, stop() {}, continuate() {},
          canRetryQuestion: () => true,
          prepareReset() { events.push('cancel'); },
          clearAnswers() { events.push('clear'); },
          async retryQuestion(index, resetAnswer) {
            if (resetAnswer) {
              events.push('new-retry');
              return { question: 'Q', requested: true, resolved: true, finish: true,
                searchInfos: [{ results: [['Q', 'New answer']] }] };
            }
            events.push('old-retry');
            await new Promise((resolve) => { release = resolve; });
            events.push('old-settled');
            return undefined;
          }
        });
      },
      attachResettable(page = 'main') {
        const doc = page === 'main' ? document : document.querySelector('#child').contentDocument;
        const questions = doc.createElement('div');
        questions.id = 'questions';
        questions.innerHTML = '<input type="checkbox" checked><textarea>Old answer</textarea>';
        doc.body.append(questions);
        const events = [];
        let release;
        let releaseReset;
        window.resetHarness = {
          events, release: () => release?.(), results: () => state.workResults.results,
          failReset: false, busy: false, retrySnapshots: [],
          releaseReset: () => releaseReset?.()
        };
        setWorkResults([0, 1].map((index) => ({ question: 'Q' + index, requested: true, resolved: true,
          finish: true, manual: true, error: 'Old error', searching: true, retrying: false,
          searchInfos: [{ results: [['Q', 'Old answer']] }] })));
        methods.setRuntimeControls({ ownerDocument: doc,
          isRunning: () => window.resetHarness.busy,
          isStopped: () => false, stop() {}, continuate() {},
          canRetryQuestion: () => !window.resetHarness.busy,
          async prepareReset() {
            events.push('cancel');
            if (window.resetHarness.busy) await new Promise((resolve) => { releaseReset = resolve; });
            window.resetHarness.busy = false;
          },
          async clearAnswers() {
            events.push('clear');
            if (window.resetHarness.failReset) throw new Error('Reset failed');
            questions.querySelector('input').checked = false;
            questions.querySelector('textarea').value = '';
          },
          async retryQuestion(index) {
            events.push('retry' + index);
            window.resetHarness.retrySnapshots.push(JSON.parse(JSON.stringify(state.workResults.results)));
            if (index === 0) await new Promise((resolve) => { release = resolve; });
            return { question: 'Q' + index, requested: true, resolved: true, finish: true,
              searchInfos: [{ results: [['Q', 'New answer']] }] };
          }
        });
      },
      workers: () => JSON.parse(JSON.stringify(workers))
    };
    renderWorkResultsPanel();
  })();`, { compilerOptions: { target: ts.ScriptTarget.ES2020, module: ts.ModuleKind.None } }).outputText;
  browser = await puppeteer.launch({
    executablePath: process.env.CX_BROWSER_EXECUTABLE,
    headless: true,
    args: ['--no-first-run', '--no-default-browser-check', '--no-proxy-server', '--disable-background-networking']
  });
});

after(async () => { await browser?.close(); });

async function openPanel(t, windowsExamOnly = false) {
  const page = await browser.newPage();
  t.after(() => page.close());
  const errors = [];
  page.on('pageerror', (error) => errors.push(error.message));
  t.after(() => assert.deepEqual(errors, []));
  await page.setContent('<!doctype html><html><body><div id="panel"><div id="body"></div></div><iframe id="child"></iframe></body></html>');
  await page.evaluate((value) => { window.windowsExamOnly = value; }, windowsExamOnly);
  await page.addScriptTag({ content: runtime });
  return page;
}

async function pauseControl(page) {
  return page.evaluate(() => {
    const buttons = Array.from(document.querySelectorAll('#panel button'))
      .filter((button) => button.textContent === '暂停答题' || button.textContent === '继续答题');
    return buttons.map((button) => ({
      text: button.textContent,
      disabled: button.disabled,
      visible: !!button.getClientRects().length && getComputedStyle(button).visibility !== 'hidden'
    }));
  });
}

async function clickPauseControl(page) {
  await page.evaluate(() => Array.from(document.querySelectorAll('#panel button'))
    .find((button) => button.textContent === '暂停答题' || button.textContent === '继续答题')?.click());
}

test('pause control stays visible through the worker lifecycle (extension panel)', async (t) => {
    const page = await openPanel(t, false);
    assert.deepEqual(await pauseControl(page), [{ text: '暂停答题', disabled: false, visible: true }]);
    await page.evaluate(() => window.panelHarness.attach('worker', false));
    assert.deepEqual(await pauseControl(page), [{ text: '暂停答题', disabled: false, visible: true }]);
    await page.evaluate(() => window.panelHarness.update({ running: true }));
    assert.deepEqual(await pauseControl(page), [{ text: '暂停答题', disabled: false, visible: true }]);
    await clickPauseControl(page);
    assert.deepEqual(await pauseControl(page), [{ text: '继续答题', disabled: false, visible: true }]);
    await clickPauseControl(page);
    assert.deepEqual(await pauseControl(page), [{ text: '暂停答题', disabled: false, visible: true }]);
    await page.evaluate(() => window.panelHarness.results());
    await page.evaluate(() => Array.from(document.querySelectorAll('button')).find((button) => button.textContent === '清空结果').click());
    assert.deepEqual(await pauseControl(page), [{ text: '暂停答题', disabled: false, visible: true }]);
    await page.evaluate(() => window.panelHarness.update({ running: false }));
    assert.deepEqual(await pauseControl(page), [{ text: '暂停答题', disabled: false, visible: true }]);
    await clickPauseControl(page);
    await page.evaluate(() => window.panelHarness.clearRuntimeControls());
    assert.deepEqual(await pauseControl(page), [{ text: '继续答题', disabled: false, visible: true }]);
    assert.deepEqual(await page.evaluate(() => window.panelHarness.workers()), {
      worker: { running: false, stopped: false, stops: 1, continues: 1 }
    });
  });

test('Windows 考试助手只展示状态、答题/搜题进度和结果，不渲染操作按钮或配置入口', async (t) => {
  const page = await openPanel(t, true);
  const initial = await page.evaluate(() => {
    const root = document.querySelector('#panel');
    return {
      assistant: Boolean(root.querySelector('[data-cx-exam-assistant]')),
      sections: Array.from(root.querySelectorAll('[data-cx-exam-section]')).map((node) => node.dataset.cxExamSection),
      displays: Array.from(root.querySelectorAll('[data-cx-exam-display]')).map((node) => node.dataset.cxExamDisplay),
      text: root.textContent,
      buttons: Array.from(root.querySelectorAll('button')).map((button) => button.textContent)
    };
  });
  assert.equal(initial.assistant, true);
  assert.deepEqual(initial.sections, ['status', 'displays', 'results']);
  assert.deepEqual(initial.displays, ['答题显示', '搜题显示']);
  assert.deepEqual(initial.buttons, []);
  for (const removed of ['题库配置', '题库状态', '暂停答题', '继续答题', '清空结果', '重答本题', '答题设置', '缓存题目']) {
    assert.equal(initial.text.includes(removed), false, `Windows 考试助手不应显示 ${removed}`);
  }
  await page.evaluate(() => window.panelHarness.results());
  const progress = await page.evaluate(() => ({
    answer: document.querySelector('[data-cx-exam-display="答题显示"]').textContent,
    search: document.querySelector('[data-cx-exam-display="搜题显示"]').textContent,
    results: document.querySelector('[data-cx-exam-section="results"]').textContent
  }));
  assert.match(progress.answer, /答题显示.*1\/1.*已答题/);
  assert.match(progress.search, /搜题显示.*1\/1.*已搜题/);
  assert.match(progress.results, /答题结果/);
  assert.match(progress.results, /Question/);
});

test('pause control reads the current worker and pause state at click time', async (t) => {
  const page = await openPanel(t);
  await page.evaluate(() => window.panelHarness.attach('old'));
  await page.evaluate(() => window.panelHarness.attach('new', true, true, false));
  await clickPauseControl(page);
  assert.deepEqual(await page.evaluate(() => window.panelHarness.workers()), {
    old: { running: true, stopped: false, stops: 0, continues: 0 },
    new: { running: true, stopped: false, stops: 0, continues: 1 }
  });
  await page.evaluate(() => window.panelHarness.update({ stopped: true }, false));
  await clickPauseControl(page);
  assert.equal((await page.evaluate(() => window.panelHarness.workers())).new.continues, 2);
  await page.evaluate(() => window.panelHarness.update({ running: false }, false));
  await clickPauseControl(page);
  assert.equal((await page.evaluate(() => window.panelHarness.workers())).new.stops, 0);
  assert.deepEqual(await pauseControl(page), [{ text: '继续答题', disabled: false, visible: true }]);
});

test('idle pause applies to the next worker throughout the current tab', async (t) => {
  const page = await openPanel(t);
  await clickPauseControl(page);
  assert.deepEqual(await pauseControl(page), [{ text: '继续答题', disabled: false, visible: true }]);
  await page.evaluate(() => window.panelHarness.attach('first', false));
  assert.deepEqual((await page.evaluate(() => window.panelHarness.workers())).first, {
    running: false, stopped: true, stops: 1, continues: 0
  });
  await page.evaluate(() => window.panelHarness.update({ running: true }));
  await clickPauseControl(page);
  assert.deepEqual((await page.evaluate(() => window.panelHarness.workers())).first, {
    running: true, stopped: false, stops: 1, continues: 1
  });
  await clickPauseControl(page);
  await page.evaluate(() => window.panelHarness.clearRuntimeControls());
  assert.deepEqual(await pauseControl(page), [{ text: '继续答题', disabled: false, visible: true }]);
  await page.evaluate(() => window.panelHarness.attach('samePage'));
  assert.equal((await page.evaluate(() => window.panelHarness.workers())).samePage.stopped, true);
  await page.evaluate(() => window.panelHarness.attach('nextPage', true, false, true, 'child'));
  assert.deepEqual(await pauseControl(page), [{ text: '继续答题', disabled: false, visible: true }]);
  assert.equal((await page.evaluate(() => window.panelHarness.workers())).nextPage.stops, 1);
});

test('navigating the task iframe preserves its tab pause intention', async (t) => {
  const page = await openPanel(t);
  await page.evaluate(() => window.panelHarness.attach('beforeNavigation', true, false, true, 'child'));
  await clickPauseControl(page);
  await page.evaluate(() => new Promise((resolve) => {
    const frame = document.querySelector('#child');
    frame.onload = resolve;
    frame.srcdoc = '<p>New task document</p>';
  }));
  await page.evaluate(() => window.panelHarness.attach('afterNavigation', true, false, true, 'child'));
  assert.deepEqual(await pauseControl(page), [{ text: '继续答题', disabled: false, visible: true }]);
  assert.equal((await page.evaluate(() => window.panelHarness.workers())).afterNavigation.stops, 1);
});

for (const owner of ['main', 'child']) {
  test(`clear results clears answers before retrying every question (${owner})`, async (t) => {
    const page = await openPanel(t);
    await page.evaluate((owner) => window.panelHarness.attachResettable(owner), owner);
    await page.evaluate(() => Array.from(document.querySelectorAll('#panel button'))
      .find((button) => button.textContent === '清空结果').click());
    const beforeRetry = await page.evaluate((owner) => {
      const doc = owner === 'main' ? document : document.querySelector('#child').contentDocument;
      return { events: window.resetHarness.events, checked: doc.querySelector('#questions input').checked,
        text: doc.querySelector('#questions textarea').value, snapshots: window.resetHarness.retrySnapshots };
    }, owner);
    assert.deepEqual(beforeRetry.events, ['cancel', 'clear', 'retry0']);
    assert.equal(beforeRetry.checked, false);
    assert.equal(beforeRetry.text, '');
    assert.deepEqual(beforeRetry.snapshots[0].map((item) => ({ requested: item.requested, resolved: item.resolved,
      finish: item.finish, manual: item.manual, searchInfos: item.searchInfos, error: item.error })),
    [0, 1].map(() => ({ requested: false, resolved: false, finish: false, manual: false, searchInfos: [], error: undefined })));
    await page.evaluate(() => {
      Array.from(document.querySelectorAll('#panel button'))
        .find((button) => /清空结果|正在重新作答/.test(button.textContent)).click();
      window.resetHarness.release();
    });
    await page.waitForFunction(() => window.resetHarness.events.includes('retry1'));
    assert.deepEqual(await page.evaluate(() => ({ events: window.resetHarness.events,
      answers: window.resetHarness.results().map((item) => item.searchInfos[0]?.results[0][1]),
      manual: window.resetHarness.results().map((item) => item.manual) })),
    { events: ['cancel', 'clear', 'retry0', 'retry1'], answers: ['New answer', 'New answer'], manual: [false, false] });
    assert.deepEqual(await pauseControl(page), [{ text: '暂停答题', disabled: false, visible: true }]);
  });
}

test('clear results stays clickable during active work and cancels before clearing', async (t) => {
  const page = await openPanel(t);
  await page.evaluate(() => {
    window.panelHarness.attachResettable();
    window.resetHarness.busy = true;
    window.panelHarness.refresh();
  });
  assert.equal(await page.evaluate(() => Array.from(document.querySelectorAll('#panel button'))
    .find((button) => button.textContent === '清空结果').disabled), false);
  await page.evaluate(() => Array.from(document.querySelectorAll('#panel button'))
    .find((button) => button.textContent === '清空结果').click());
  assert.deepEqual(await page.evaluate(() => window.resetHarness.events), ['cancel']);
  await page.evaluate(() => window.resetHarness.releaseReset());
  await page.waitForFunction(() => window.resetHarness.events.includes('retry0'));
  await page.evaluate(() => window.resetHarness.release());
  await page.waitForFunction(() => window.resetHarness.events.includes('retry1'));
});

test('clear results keeps old results on reset failure', async (t) => {
  const page = await openPanel(t);
  await page.evaluate(() => window.panelHarness.attachResettable());
  await page.evaluate(() => {
    window.resetHarness.busy = false;
    window.resetHarness.failReset = true;
    window.panelHarness.refresh();
    Array.from(document.querySelectorAll('#panel button')).find((button) => button.textContent === '清空结果').click();
  });
  assert.deepEqual(await page.evaluate(() => ({ events: window.resetHarness.events,
    finished: window.resetHarness.results().map((item) => item.finish), errors: window.panelErrors })),
  { events: ['cancel', 'clear'], finished: [true, true], errors: ['清空作答失败：Reset failed'] });
});

test('switching tasks while a cleared question retries cannot overwrite the new task', async (t) => {
  const page = await openPanel(t);
  await page.evaluate(() => window.panelHarness.attachResettable());
  await page.evaluate(() => Array.from(document.querySelectorAll('#panel button'))
    .find((button) => button.textContent === '清空结果').click());
  await page.evaluate(() => { window.panelHarness.attach('new', false); window.panelHarness.results(); });
  await page.evaluate(() => window.resetHarness.release());
  assert.deepEqual(await page.evaluate(() => window.resetHarness.results().map((item) => item.question)), ['Question']);
  assert.deepEqual(await page.evaluate(() => window.resetHarness.events), ['cancel', 'clear', 'retry0']);
});

test('a manual retry settling after clear finishes cannot restore the old answer', async (t) => {
  const page = await openPanel(t);
  await page.evaluate(() => window.panelHarness.attachLateRetry());
  await page.evaluate(() => Array.from(document.querySelectorAll('#panel button'))
    .find((button) => button.textContent === '重答本题').click());
  assert.deepEqual(await page.evaluate(() => window.lateRetryHarness.events), ['old-retry']);
  await page.evaluate(() => Array.from(document.querySelectorAll('#panel button'))
    .find((button) => button.textContent === '清空结果').click());
  await page.waitForFunction(() => window.lateRetryHarness.events.includes('new-retry')
    && Array.from(document.querySelectorAll('#panel button')).some((button) => button.textContent === '清空结果'));
  const answer = () => page.evaluate(() => window.lateRetryHarness.results()[0].searchInfos[0]?.results[0][1]);
  assert.equal(await answer(), 'New answer');
  await page.evaluate(async () => {
    window.lateRetryHarness.release();
    await new Promise((resolve) => setTimeout(resolve, 0));
  });
  assert.deepEqual(await page.evaluate(() => window.lateRetryHarness.events), ['old-retry', 'cancel', 'clear', 'new-retry', 'old-settled']);
  assert.equal(await answer(), 'New answer');
});

test('results tab distinguishes all five question statuses, preserves status when selected, and syncs live transitions', async (t) => {
  const page = await openPanel(t, false);
  await page.evaluate(() => {
    window.panelHarness.setCustomResults([
      { question: '已完成题', type: 'single', requested: true, resolved: true, finish: true,
        searchInfos: [{ name: 'tiku', results: [['已完成题', 'A', {}]] }] },
      { question: '搜题中题', type: 'single', requested: false, resolved: false, searching: true, searchInfos: [] },
      { question: '已人工题', type: 'single', requested: false, resolved: false, manual: true, searchInfos: [] },
      { question: '失败题', type: 'single', requested: true, resolved: true, finish: false, error: '未找到答案', searchInfos: [] },
      { question: '未答题', type: 'single', requested: false, resolved: false, searchInfos: [] }
    ]);
  });

  const readState = () => page.evaluate(() => {
    const root = document.querySelector('#panel');
    const legend = Object.fromEntries(Array.from(root.querySelectorAll('[data-cx-result-legend-status]')).map((el) => [
      el.dataset.cxResultLegendStatus,
      Number(el.dataset.cxResultLegendCount)
    ]));
    const tiles = Array.from(root.querySelectorAll('[data-cx-result-tile="true"]')).map((el) => ({
      text: el.textContent,
      status: el.dataset.cxResultStatus,
      selected: el.dataset.cxResultSelected,
      bg: getComputedStyle(el).backgroundColor,
      border: getComputedStyle(el).borderTopColor
    }));
    const text = root.textContent;
    return { legend, tiles, text };
  });

  const initial = await readState();
  assert.deepEqual(initial.legend, { active: 1, success: 1, manual: 1, danger: 1, idle: 1 });
  assert.deepEqual(initial.tiles.map((item) => [item.text, item.status, item.selected]), [
    ['1', 'success', 'true'],
    ['2', 'active', 'false'],
    ['3', 'manual', 'false'],
    ['4', 'danger', 'false'],
    ['5', 'idle', 'false']
  ]);
  // All five statuses must have distinct tile background colors (including selected tile #1 keeping success styling).
  assert.equal(new Set(initial.tiles.map((item) => item.bg)).size, 5, `five statuses must look distinct: ${JSON.stringify(initial.tiles)}`);
  // Stats must count completed + manual (2/5), NOT the failed question.
  assert.match(initial.text, /已答题2\/5/);
  assert.match(initial.text, /当前共 5 题，已完成 2 题。/);

  // Clicking a failed tile selects it WITHOUT erasing its danger status.
  await page.evaluate(() => { document.querySelectorAll('[data-cx-result-tile="true"]')[3].click(); });
  const afterSelectDanger = await readState();
  assert.equal(afterSelectDanger.tiles[3].selected, 'true');
  assert.equal(afterSelectDanger.tiles[3].status, 'danger');

  // Retrying a previously completed question and failing must update status to danger (not revert to old finish: true).
  await page.evaluate(() => {
    window.panelHarness.patchResult(0, { retrying: true, searching: false, error: undefined, manual: false });
  });
  assert.equal((await readState()).tiles[0].status, 'active');

  await page.evaluate(() => {
    window.panelHarness.patchResult(0, {
      question: '已完成题', type: 'single', requested: true, resolved: true, finish: false,
      searching: false, retrying: false, manual: false, error: '余额不足', searchInfos: []
    });
  });
  const afterFailedRetry = await readState();
  assert.equal(afterFailedRetry.tiles[0].status, 'danger');
  assert.deepEqual(afterFailedRetry.legend, { active: 1, success: 0, manual: 1, danger: 2, idle: 1 });

  // Manually answering the failed question updates it to manual and clears error.
  await page.evaluate(() => {
    window.panelHarness.patchResult(3, { manual: true, finish: true, resolved: true, error: undefined });
  });
  const afterManualFix = await readState();
  assert.equal(afterManualFix.tiles[3].status, 'manual');
  assert.deepEqual(afterManualFix.legend, { active: 1, success: 0, manual: 2, danger: 1, idle: 1 });

  // Clearing runtime controls must clear any in-flight searching flag so no tile stays stuck in active.
  await page.evaluate(() => { window.panelHarness.clearRuntimeControls(); });
  const afterClearControls = await readState();
  assert.equal(afterClearControls.tiles[1].status, 'idle');
  assert.equal(afterClearControls.legend.active, 0);

  // Switch to question list view and verify rows keep their status tones alongside the selection marker.
  await page.evaluate(() => {
    Array.from(document.querySelectorAll('#panel button')).find((button) => button.textContent === '切换为题目列表').click();
  });
  const rows = await page.evaluate(() => Array.from(document.querySelectorAll('[data-cx-result-row="true"]')).map((el) => ({
    status: el.dataset.cxResultStatus,
    selected: el.dataset.cxResultSelected,
    text: el.textContent
  })));
  assert.deepEqual(rows.map((row) => [row.status, row.selected]), [
    ['danger', 'false'],
    ['idle', 'false'],
    ['manual', 'false'],
    ['manual', 'true'],
    ['idle', 'false']
  ]);
  assert.match(rows[3].text, /已人工答题/);
  assert.match(rows[3].text, /当前选中/);
});
