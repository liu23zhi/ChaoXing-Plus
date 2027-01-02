import test, { before, after } from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { createRequire } from 'node:module';
import { resolve } from 'node:path';
import ts from '@typescript/typescript6';

const browserRequire = createRequire(resolve(process.env.CX_BROWSER_DEPENDENCIES ?? '.', 'package.json'));
const puppeteer = browserRequire('puppeteer');
const require = createRequire(import.meta.url);
let browser;
let runtime;
let nativeBootstrap, messageRuntime, warningRuntime, sweetAlert;

before(async () => {
  const source = await readFile('src/projects/cx.ts', 'utf8');
  const parsed = ts.createSourceFile('cx.ts', source, ts.ScriptTarget.Latest, true);
  const names = [
    'isWindowsHostRuntime', 'getWindowsRuntimeSetting', 'normalizeWindowsAnswerKey',
    'matchesWindowsAnswerKey', 'formatWindowsAnswerKey', 'isWindowsManualAnswerMode',
    'collectWindowsAnswerDocuments', 'configuredWindowsManualAnswerCount',
    'createWindowsManualAnswerGate', 'topCenterNoticeDocument', 'clearTopCenterNotice', 'showTopCenterNotice'
  ];
  const functions = names.map((name) => {
    const statement = parsed.statements.find((node) => ts.isFunctionDeclaration(node) && node.name?.text === name);
    assert.ok(statement, `Missing runtime function: ${name}`);
    return statement.getText(parsed);
  });
  const noticeId = parsed.statements.find((node) => ts.isVariableStatement(node)
    && node.declarationList.declarations.some((declaration) => declaration.name.getText(parsed) === 'TOP_CENTER_NOTICE_ID'));
  assert.ok(noticeId, 'Missing notice element identifier');
  const compiled = ts.transpileModule([...functions, noticeId.getText(parsed)].join('\n'), {
    compilerOptions: { module: ts.ModuleKind.CommonJS, target: ts.ScriptTarget.ES2019 }
  }).outputText;
  runtime = `(() => {
    let topWindow = window.top;
    const DEFAULT_WORKER_THREAD_COUNT = 4;
    const settings = {};
    const runtimeStore = { get(key, fallback) { return Object.hasOwn(settings, key) ? settings[key] : fallback; } };
    ${compiled}
    window.__noticeTest = {
      id: TOP_CENTER_NOTICE_ID,
      configure(windows, panel, answerKey) {
        if (windows) window.__CX_WIN_HOST__ = {};
        else delete window.__CX_WIN_HOST__;
        if (panel === undefined) delete settings['common.settings.windows-panel-enabled'];
        else settings['common.settings.windows-panel-enabled'] = panel;
        settings['common.settings.windows-answer-mode'] = 'manual';
        settings['common.settings.windows-answer-key'] = answerKey || 'Ctrl+Alt+Shift+S';
        settings['common.settings.windows-answer-threads'] = 2;
      },
      show: showTopCenterNotice,
      clear: clearTopCenterNotice,
      gate: createWindowsManualAnswerGate
    };
  })();`;
  nativeBootstrap = await readFile('windows/share-file/windows-bootstrap.js', 'utf8');
  sweetAlert = await readFile(require.resolve('sweetalert2/dist/sweetalert2.all.min.js'), 'utf8');
  const messageSource = await readFile('src/runtime/message.ts', 'utf8');
  const cjs = ts.transpileModule(messageSource, {
    compilerOptions: { module: ts.ModuleKind.CommonJS, target: ts.ScriptTarget.ES2019 }
  }).outputText;
  messageRuntime = `(() => {
    const exports = {};
    const require = () => window.Swal;
    ${cjs}
    window.__heldNoticeModal = exports.$modal;
  })();`;
  const workSource = await readFile('src/utils/work.ts', 'utf8');
  const workParsed = ts.createSourceFile('work.ts', workSource, ts.ScriptTarget.Latest, true);
  const warningFunctions = ['getTikuAdapterWarningState', 'answerWrapperEmptyWarning'].map(name => {
    const node = workParsed.statements.find(item => ts.isFunctionDeclaration(item) && item.name?.text === name);
    assert.ok(node, name);
    return node.getText(workParsed).replace(/^export /, '');
  });
  const warningJS = ts.transpileModule(warningFunctions.join('\n'), {
    compilerOptions: { target: ts.ScriptTarget.ES2019 }
  }).outputText;
  warningRuntime = `(() => {
    const $modal = window.__heldNoticeModal;
    const DEFAULT_TIKU_BASE_URL = 'https://fixture.invalid';
    const TIKU_ADAPTER_BASEURL_KEY = 'url', TIKU_ADAPTER_KEY_KEY = 'key';
    const runtimeStore = { get: (key, fallback) => fallback };
    const resolveTikuAdapterBaseUrl = (url, fallback) => url || fallback;
    const getTikuAdapterConfigProblem = ({ key }) => key ? undefined : 'missing-key';
    ${warningJS}
    window.__showMissingKey = answerWrapperEmptyWarning;
  })();`;
  browser = await puppeteer.launch({
    headless: true,
    executablePath: process.env.CX_BROWSER_EXECUTABLE,
    args: ['--no-first-run', '--no-default-browser-check', '--no-proxy-server']
  });
});

after(async () => { await browser?.close(); });

async function pageFor(t) {
  const page = await browser.newPage();
  page.setDefaultTimeout(8000);
  t.after(() => page.close());
  await page.setContent('<!doctype html><html><body><main>Notice regression</main></body></html>');
  await page.addScriptTag({ content: runtime });
  return page;
}

test('Windows no-panel suppresses notices and removes a notice created before the panel was disabled', async (t) => {
  const page = await pageFor(t);
  const state = await page.evaluate(() => {
    const api = window.__noticeTest;
    api.configure(true, true);
    api.show('visible first', { duration: 0 });
    const initiallyVisible = Boolean(document.getElementById(api.id));
    api.configure(true, false);
    api.show('must stay hidden', { duration: 0 });
    return { initiallyVisible, noticeCount: document.querySelectorAll('#' + api.id).length };
  });
  assert.deepEqual(state, { initiallyVisible: true, noticeCount: 0 });
});

test('Windows panel-enabled and default settings preserve notice content and explicit cleanup', async (t) => {
  const page = await pageFor(t);
  for (const panel of [true, undefined]) {
    const state = await page.evaluate((enabled) => {
      const api = window.__noticeTest;
      api.configure(true, enabled);
      api.show('visible notice', { duration: 0 });
      const element = document.getElementById(api.id);
      const visible = { text: element?.textContent, position: element?.style.position };
      api.clear();
      return { ...visible, remaining: Boolean(document.getElementById(api.id)) };
    }, panel);
    assert.deepEqual(state, { text: 'visible notice', position: 'fixed', remaining: false });
  }
});

test('extension notices ignore a stale Windows panel setting and keep timed cleanup', async (t) => {
  const page = await pageFor(t);
  const text = await page.evaluate(() => {
    const api = window.__noticeTest;
    api.configure(false, false);
    api.show('extension notice', { duration: 80 });
    return document.getElementById(api.id)?.textContent;
  });
  assert.equal(text, 'extension notice');
  await page.waitForFunction(() => !document.getElementById(window.__noticeTest.id));
});

test('manual no-panel answer gate grants permits without notices and close still clears notices and listeners', async (t) => {
  const page = await pageFor(t);
  const state = await page.evaluate(async () => {
    const api = window.__noticeTest;
    api.configure(true, false);
    const gate = api.gate([document]);
    const readyNotice = Boolean(document.getElementById(api.id));
    const permits = Promise.all([gate.wait(), gate.wait()]);
    const event = new KeyboardEvent('keydown', { key: 'S', ctrlKey: true, altKey: true, shiftKey: true, cancelable: true });
    document.dispatchEvent(event);
    await permits;
    const triggeredNotice = Boolean(document.getElementById(api.id));
    api.clear();
    const stale = document.createElement('div');
    stale.id = api.id;
    document.body.append(stale);
    gate.close();
    const afterClose = new KeyboardEvent('keydown', { key: 'S', ctrlKey: true, altKey: true, shiftKey: true, cancelable: true });
    document.dispatchEvent(afterClose);
    return { readyNotice, triggeredNotice, keyHandled: event.defaultPrevented, closedNotice: Boolean(document.getElementById(api.id)), closedKeyHandled: afterClose.defaultPrevented };
  });
  assert.deepEqual(state, { readyNotice: false, triggeredNotice: false, keyHandled: true, closedNotice: false, closedKeyHandled: false });
});

test('manual answer gate accepts legacy and canonical direction names with actual browser key events', async (t) => {
  const page = await pageFor(t);
  for (const direction of ['Up', 'Down', 'Left', 'Right']) {
    for (const name of [direction, `Arrow${direction}`]) {
      const shortcut = `Ctrl+${name}`;
      await page.evaluate((key) => {
        const api = window.__noticeTest;
        api.configure(true, false, key);
        window.__directionReleased = false;
        window.__directionGate = api.gate([document]);
        void window.__directionGate.wait().then(() => { window.__directionReleased = true; });
      }, shortcut);
      await page.keyboard.press(`Arrow${direction}`);
      assert.equal(await page.evaluate(() => window.__directionReleased), false, `${shortcut} requires Ctrl`);
      await page.keyboard.down('Control');
      try { await page.keyboard.press(`Arrow${direction}`); }
      finally { await page.keyboard.up('Control'); }
      await page.waitForFunction(() => window.__directionReleased, { timeout: 1000 });
      const closedState = await page.evaluate(() => {
        window.__directionGate.close();
        return { released: window.__directionReleased, notice: Boolean(document.getElementById(window.__noticeTest.id)) };
      });
      assert.deepEqual(closedState, { released: true, notice: false }, shortcut);
    }
  }
});


async function nativeNoticePage(t, mode = 'hold', shortcut = 'F6') {
  const page = await pageFor(t);
  await page.evaluate(({ mode, shortcut }) => {
    document.body.insertAdjacentHTML('beforeend', '<input id="page-input" aria-label="fixture input">');
    window.__CX_WIN_CONFIG_JSON__ = {
      'script.ui.panelMode': mode,
      'script.ui.panelShortcut': shortcut,
      'common.settings.windows-panel-enabled': true
    };
    window.__jumped = [];
    window.open = (url) => { window.__jumped.push(url); return null; };
  }, { mode, shortcut });
  await page.addScriptTag({ content: nativeBootstrap });
  await page.addScriptTag({ content: sweetAlert });
  await page.addScriptTag({ content: messageRuntime });
  await page.addScriptTag({ content: warningRuntime });
  return page;
}

const heldNotice = '#chaoxing-plus-windows-held-notice';
const topNotice = '#cx-plus-top-center-notice';
const swalPopup = '#chaoxing-plus-swal-target .swal2-popup';

async function visibleNotice(page, selector) {
  return page.$eval('html', (root, match) => {
    const el = root.querySelector(match);
    return Boolean(el && el.getClientRects().length > 0);
  }, selector);
}

test('Windows panel toggle keeps missing-key notices hidden until a short press, then toggles and long-press hides', { timeout: 15000 }, async (t) => {
  const page = await nativeNoticePage(t);
  await page.focus('#page-input');
  await page.evaluate(() => {
    window.__showMissingKey(0);
    window.__noticeTest.show('顶部状态提醒', { duration: 0 });
  });
  assert.equal(await visibleNotice(page, topNotice), false, 'top notice must be hidden before the key');
  assert.equal(await visibleNotice(page, swalPopup), false, 'a hidden warning must not use a real modal');
  assert.equal(await visibleNotice(page, heldNotice), false);
  assert.equal(await page.$eval('body', body => body.classList.contains('swal2-shown')), false);
  assert.equal(await page.$eval('main', el => el.getAttribute('aria-hidden')), null);
  await page.keyboard.type('still usable');
  assert.equal(await page.$eval('#page-input', el => el.value), 'still usable');

  await page.keyboard.press('F7');
  assert.equal(await visibleNotice(page, heldNotice), false);
  await page.keyboard.down('F6');
  assert.equal(await visibleNotice(page, topNotice), false, 'pressing down alone must not flash the panel');
  assert.equal(await visibleNotice(page, heldNotice), false);
  await page.keyboard.up('F6');
  assert.equal(await visibleNotice(page, topNotice), true);
  assert.equal(await visibleNotice(page, heldNotice), true);
  assert.match(await page.$eval(heldNotice, el => el.textContent), /请先填写题库 key/);
  assert.deepEqual(await page.evaluate(() => window.__jumped), []);
  await page.keyboard.down('F6');
  await page.keyboard.up('F6');
  assert.equal(await visibleNotice(page, heldNotice), false);
  assert.equal(await visibleNotice(page, topNotice), false);

  await page.keyboard.down('F6');
  await page.keyboard.up('F6');
  assert.equal(await visibleNotice(page, heldNotice), true, 'a short press toggles the panel back on');
  await page.keyboard.down('F6');
  await new Promise((resolve) => setTimeout(resolve, 750));
  assert.equal(await visibleNotice(page, heldNotice), false, 'holding past the threshold hides immediately');
  await page.keyboard.up('F6');
  assert.equal(await visibleNotice(page, heldNotice), false, 'release after a long press must not toggle it back on');

  // The warning persists so it is still available on the next short press.
  await page.keyboard.down('F6');
  await page.keyboard.up('F6');
  const jump = await page.$eval(heldNotice, el => {
    const action = Array.from(el.querySelectorAll('button')).find(button => button.textContent === '跳转');
    action?.click();
    return Boolean(action);
  });
  assert.equal(jump, true);
  assert.deepEqual(await page.evaluate(() => window.__jumped), ['https://fixture.invalid']);
  assert.equal(await visibleNotice(page, heldNotice), false);
  await page.keyboard.down('F6');
  await page.keyboard.up('F6');
  await page.evaluate(() => window.dispatchEvent(new Event('blur')));
  assert.equal(await visibleNotice(page, topNotice), false, 'blur dismisses the toggled view');
});

test('Windows hold hides automatically created notifications but leaves explicit confirmations modal', { timeout: 15000 }, async (t) => {
  const page = await nativeNoticePage(t, 'hold', '');
  await page.evaluate(() => { void window.__heldNoticeModal.notice({ content: '自动状态提示', duration: 0 }); });
  assert.equal(await visibleNotice(page, heldNotice), false);
  assert.equal(await visibleNotice(page, swalPopup), false);
  await page.keyboard.press('F6');
  assert.equal(await visibleNotice(page, heldNotice), false, 'without a configured key the notice must remain hidden');
  await page.evaluate(() => {
    window.__heldConfirmation = window.__heldNoticeModal.confirm('确认手动操作？');
  });
  await page.waitForSelector(swalPopup, { visible: true });
  await page.$eval(swalPopup + ' .swal2-cancel', button => button.click());
  assert.equal(await page.evaluate(() => window.__heldConfirmation), false);
});

test('Windows always mode keeps the original missing-key alert and its action', { timeout: 15000 }, async (t) => {
  const page = await nativeNoticePage(t, 'always');
  await page.evaluate(() => window.__showMissingKey(0));
  await page.waitForSelector(swalPopup, { visible: true });
  assert.match(await page.$eval(swalPopup, el => el.textContent), /请先填写题库 key/);
  await page.$eval(swalPopup + ' .swal2-deny', button => button.click());
  assert.deepEqual(await page.evaluate(() => window.__jumped), ['https://fixture.invalid']);
  assert.equal(await visibleNotice(page, heldNotice), false);
});


test('Windows full native config reload keeps hold gating and retires old notices when switching away', { timeout: 15000 }, async (t) => {
  const page = await nativeNoticePage(t);
  await page.evaluate(() => {
    window.__showMissingKey(0);
    window.__CX_WIN_ON_CONFIG__({ kind: 'config', replace: true, values: {
      'script.ui.panelMode': 'hold',
      'script.ui.panelShortcut': 'F7',
      'common.settings.windows-panel-enabled': true
    } });
  });
  await page.keyboard.press('F6');
  assert.equal(await visibleNotice(page, heldNotice), false);
  await page.keyboard.down('F7');
  assert.equal(await visibleNotice(page, heldNotice), false);
  await page.keyboard.up('F7');
  assert.equal(await visibleNotice(page, heldNotice), true);
  await page.keyboard.down('F7');
  await page.keyboard.up('F7');
  assert.equal(await visibleNotice(page, heldNotice), false);

  await page.evaluate(() => window.__CX_WIN_ON_CONFIG__({ kind: 'config', replace: true, values: {
    'script.ui.panelMode': 'always', 'common.settings.windows-panel-enabled': true
  } }));
  assert.equal(await page.$(heldNotice), null, 'no stale notice appears after leaving hold');
  await page.evaluate(() => window.__showMissingKey(0));
  await page.waitForSelector(swalPopup, { visible: true });
  await page.$eval(swalPopup + ' .swal2-confirm', button => button.click());
});


test('entering Windows hold closes an already open informational modal without closing real confirmations', { timeout: 15000 }, async (t) => {
  const page = await nativeNoticePage(t, 'always');
  const mode = async panelMode => page.evaluate(value => window.__CX_WIN_ON_CONFIG__({
    kind: 'config', replace: true, values: {
      'script.ui.panelMode': value, 'script.ui.panelShortcut': 'F6',
      'common.settings.windows-panel-enabled': true
    }
  }), panelMode);
  await page.evaluate(() => window.__showMissingKey(0));
  await page.waitForSelector(swalPopup, { visible: true });
  await mode('hold');
  await page.waitForSelector(swalPopup, { hidden: true, timeout: 1200 });
  assert.equal(await page.$eval('main', el => el.getAttribute('aria-hidden')), null);
  assert.equal(await page.$eval('body', body => body.classList.contains('swal2-shown')), false);

  await mode('always');
  await page.evaluate(() => { window.__heldConfirmation = window.__heldNoticeModal.confirm('保持待确认'); });
  await page.waitForSelector(swalPopup, { visible: true });
  await mode('hold');
  assert.equal(await visibleNotice(page, swalPopup), true);
  await page.$eval(swalPopup + ' .swal2-cancel', button => button.click());
  assert.equal(await page.evaluate(() => window.__heldConfirmation), false);
});
