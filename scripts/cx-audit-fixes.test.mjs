import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { resolve } from 'node:path';
import vm from 'node:vm';
import ts from '@typescript/typescript6';
import { loadCompiledTypeScriptModule } from './test-helpers/load-compiled-typescript.mjs';

const cxPath = resolve('src', 'projects', 'cx.ts');
const commonPath = resolve('src', 'projects', 'common.ts');
const statusPanelPath = resolve('src', 'projects', 'status-panel.ts');
const tikuConfigPath = resolve('src', 'projects', 'tiku-adapter-config.ts');
const searchInfosPath = resolve('src', 'elements', 'search.infos.ts');
const agreementPanelPath = resolve('src', 'extension-agreement-panel.js');

function extractDeclarations(source, fileName, names) {
  const ast = ts.createSourceFile(fileName, source, ts.ScriptTarget.Latest, true);
  const found = new Map();
  const visit = (node) => {
    if (ts.isFunctionDeclaration(node) && names.has(node.name?.text)) {
      found.set(node.name.text, node.getText(ast).replace(/^export\s+/u, ''));
    }
    if (ts.isMethodDeclaration(node) && names.has(node.name?.getText(ast))) {
      found.set(node.name.getText(ast), node.getText(ast));
    }
    ts.forEachChild(node, visit);
  };
  visit(ast);
  for (const name of names) {
    assert.ok(found.has(name), `expected declaration ${name} in ${fileName}`);
  }
  return found;
}

function transpile(code) {
  return ts.transpileModule(code, {
    compilerOptions: { target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.None }
  }).outputText;
}

// ---------------------------------------------------------------------------
// P1-25: completion iframe write uses safe null-guarded textContent
// ---------------------------------------------------------------------------

test('P1-25: completion UEditor frame writes use null-guarded textContent instead of innerHTML', async () => {
  const source = await readFile(cxPath, 'utf8');
  assert.equal(source.includes('textareaFrame.contentDocument.body.innerHTML'), false);
  const matches = source.match(/const frameBody = textareaFrame\?\.contentDocument\?\.body;\s*if \(frameBody\) \{\s*frameBody\.textContent = answer;\s*\}/gu);
  assert.equal(matches?.length, 2, 'both chapter and work/exam completion writers must use safe textContent');
});

// ---------------------------------------------------------------------------
// P1-26: mappingRecognize single-pass text-node decode & loadTyprMapping retry
// ---------------------------------------------------------------------------

test('P1-26: mappingRecognize decodes cyclic swaps in a single pass on text nodes without corrupting elements or attributes', async () => {
  const source = await readFile(cxPath, 'utf8');
  const decls = extractDeclarations(source, 'cx.ts', new Set(['mappingRecognize', 'loadTyprMapping']));

  const charA = 19968; // 一
  const charB = 19969; // 丁
  const A = String.fromCharCode(charA);
  const B = String.fromCharCode(charB);

  // Build tiny synthetic DOM supporting Text nodes and child elements.
  const makeText = (data) => ({ nodeType: 3, data });
  const childText = makeText(A + B);
  const childSpan = {
    nodeType: 1,
    tagName: 'SPAN',
    attributes: { 'data-keep': A + B },
    childNodes: [childText]
  };
  const trailingText = makeText(B + A + '正常');
  const removedClasses = [];
  const rootEl = {
    nodeType: 1,
    tagName: 'DIV',
    attributes: { title: A },
    childNodes: [childSpan, trailingText],
    classList: { remove: (name) => removedClasses.push(name) },
    get innerHTML() { throw new Error('mappingRecognize must not read innerHTML'); },
    set innerHTML(_v) { throw new Error('mappingRecognize must not write innerHTML'); }
  };

  function walkTextNodes(root) {
    const out = [];
    const visit = (node) => {
      if (node.nodeType === 3) out.push(node);
      else for (const child of node.childNodes || []) visit(child);
    };
    visit(root);
    return out;
  }

  const doc = {
    head: {
      querySelectorAll: () => [{ textContent: "@font-face{font-family:'font-cxsecret';src:url('data:font/ttf;base64,QUFB') format('ttf');}" }]
    },
    createTreeWalker(root) {
      const nodes = walkTextNodes(root);
      let idx = 0;
      return { nextNode: () => (idx < nodes.length ? nodes[idx++] : null) };
    }
  };

  const md5 = (input) => `000000000000000000000000${input}`;
  class FakeFont {
    codeToGlyph(cp) {
      if (cp === charA) return 'gA';
      if (cp === charB) return 'gB';
      return 0;
    }
    glyphToPath(g) { return g; }
  }

  const topWindow = {};
  let requestCalls = 0;
  const ctx = vm.createContext({
    topWindow,
    typrMappingLoad: undefined,
    window: { atob: (s) => Buffer.from(s, 'base64').toString('binary') },
    document: doc,
    NodeFilter: { SHOW_TEXT: 4 },
    Font: FakeFont,
    md5,
    $console: { log() {}, warn() {}, error() {} },
    CXAnalyses: { getSecretFont: () => [rootEl] },
    collectSecretFontEvidence: () => ({ markedElementCount: 1, fontFaces: [{ family: 'font-cxsecret', base64: 'QUFB' }] }),
    evaluateSecretFontRestorability: (_ev, map) => ({
      reason: Object.keys(map || {}).length > 0 ? 'restorable' : 'no-mapping-table',
      markedElementCount: 1, fontFaceCount: 1, mappingEntryCount: Object.keys(map || {}).length
    }),
    describeSecretFontRestorability: () => undefined,
    usesBrowserAgreementGate: () => false,
    isTikuWorkAllowed: () => true,
    AgreementRequiredError: class AgreementRequiredError extends Error {},
    request: async () => {
      requestCalls++;
      if (requestCalls === 1) throw new Error('transient network failure');
      return { '"gA"': charB, '"gB"': charA };
    }
  });

  vm.runInContext(transpile(`${decls.get('mappingRecognize')}\n${decls.get('loadTyprMapping')}`), ctx);

  // First call fails transiently: must NOT poison topWindow.typrMapping with {}.
  await ctx.mappingRecognize(doc);
  assert.equal(requestCalls, 1);
  assert.equal(topWindow.typrMapping, undefined);
  assert.equal(ctx.typrMappingLoad, undefined, 'failed mapping loads must be retryable');
  assert.equal(childText.data, A + B, 'unmodified when mapping failed');

  // Second call retries request, succeeds, and decodes cyclic swap A<->B in one pass.
  await ctx.mappingRecognize(doc);
  assert.equal(requestCalls, 2);
  assert.ok(topWindow.typrMapping && Object.keys(topWindow.typrMapping).length === 2);
  assert.equal(childText.data, B + A, 'cyclic swap A<->B decodes AB -> BA');
  assert.equal(trailingText.data, A + B + '正常', 'cyclic swap decodes BA -> AB without double-replacing');
  assert.equal(rootEl.childNodes[0], childSpan, 'child element identity is preserved');
  assert.equal(childSpan.attributes['data-keep'], A + B, 'element attributes are not corrupted');
  assert.deepEqual(removedClasses, ['font-cxsecret']);
});

// ---------------------------------------------------------------------------
// P2-33: line/fill/reader question types, safe DOM matching, and type '15'
// ---------------------------------------------------------------------------

test('P2-33: resolveQuestionTypeForWork, resolveChapterQuestionType, and readerAndFillHandle handle line/fill/reader and special characters', async () => {
  const source = await readFile(cxPath, 'utf8');
  assert.equal(source.includes('li[data="${'), false, 'no unescaped CSS attribute selector for line options');
  assert.equal(source.includes('span.saveSingleSelect[data="${'), false, 'no unescaped CSS attribute selector for reader/fill options');

  const names = new Set([
    'getQuestionType', 'normalizeResultQuestionType', 'getQuestionTypeInput',
    'resolveQuestionType', 'resolveAnswerSearchType', 'resolveQuestionTypeForWork',
    'getChapterQuestionOptions', 'isChapterQuestionTypeReady', 'resolveChapterQuestionType',
    'readerAndFillHandle'
  ]);
  const decls = extractDeclarations(source, 'cx.ts', names);
  const ctx = vm.createContext({
    HTMLInputElement: class FakeInput {
      constructor(value) { this.value = value; this.name = 'answertype'; this.id = 'answertype1'; }
      matches() { return true; }
    },
    questionTypeInputSelector: 'input[name^="answertype"]',
    logDebug() {},
    buildChapterCorrelationId: () => 'cid',
    CXAnalyses: { getCurrentChapterStayKey: () => 'stay' },
    inferQuestionTypeFromOptionElements: () => undefined,
    splitAnswer: (value) => value.split('#'),
    sleep: async () => {}
  });
  vm.runInContext(transpile([...decls.values()].join('\n')), ctx);

  const makeRoot = (raw) => {
    const input = new ctx.HTMLInputElement(String(raw));
    return {
      input,
      querySelector: (selector) => selector.includes('answertype') ? input : null,
      querySelectorAll: () => []
    };
  };

  for (const [code, expected] of [[11, 'line'], [14, 'fill'], [15, 'reader']]) {
    const root = makeRoot(code);
    assert.equal(ctx.resolveQuestionTypeForWork(root, undefined, false), expected);
    assert.equal(ctx.resolveChapterQuestionType(root, { type: [root.input], options: [] }), expected);
    assert.equal(ctx.isChapterQuestionTypeReady(root), true);
  }

  // readerAndFillHandle safely matches answers containing quotes/backslashes/brackets without CSS selector errors.
  const tricky = 'A"B\\C]D';
  let clicked = 0;
  const item = {
    querySelectorAll(selector) {
      assert.equal(selector, 'span.saveSingleSelect[data]');
      return [
        { getAttribute: () => 'other', click: () => { throw new Error('wrong option'); } },
        { getAttribute: () => tricky, click: () => { clicked++; } }
      ];
    },
    querySelector() {
      throw new Error('should not interpolate untrusted answer into querySelector');
    }
  };
  const result = await ctx.readerAndFillHandle(
    [{ results: [{ answer: tricky }] }],
    [item]
  );
  assert.deepEqual(JSON.parse(JSON.stringify(result)), { finish: true });
  assert.equal(clicked, 1);
});

test('P2-33: tiku-adapter-config maps type "15" consistently across resolveTikuAdapterQuestionType, staticTikuFields, and data.type.handler', async () => {
  const mod = await loadCompiledTypeScriptModule(tikuConfigPath, ['tiku-adapter-config.js', 'projects/tiku-adapter-config.js']);
  assert.equal(mod.resolveTikuAdapterQuestionType('15'), 15);

  const wrapper = mod.createTikuAdapterAnswererWrapper({ baseurl: 'https://adapter.example', key: 'tk_test' });
  const resolveHandlerType = Function(wrapper.data.type.handler)();
  assert.equal(resolveHandlerType({ type: '15' }), 15);
  assert.equal(resolveHandlerType({ type: 'reader' }), 4);
  assert.equal(resolveHandlerType({ type: 'line' }), 2);
  assert.equal(resolveHandlerType({ type: 'fill' }), 2);

  // Also verify prepareRequestData path (staticTikuFields.type) when browser agreement gate is active.
  const prevFlag = globalThis.__CXPLUS_BROWSER_AGREEMENT_GATE__;
  globalThis.__CXPLUS_BROWSER_AGREEMENT_GATE__ = true;
  try {
    const gatedWrapper = mod.createTikuAdapterAnswererWrapper({ baseurl: 'https://adapter.example', key: 'tk_test' });
    assert.equal(typeof gatedWrapper.prepareRequestData, 'function');
    assert.equal(gatedWrapper.prepareRequestData({ title: '阅读题', options: '', type: '15' }).type, 15);
  } finally {
    if (prevFlag === undefined) delete globalThis.__CXPLUS_BROWSER_AGREEMENT_GATE__;
    else globalThis.__CXPLUS_BROWSER_AGREEMENT_GATE__ = prevFlag;
  }
});

// ---------------------------------------------------------------------------
// P2-34: status-panel keeps keyboard zoom layer open at boundary previous/next
// ---------------------------------------------------------------------------

test('P2-34: stepping to first or last bucket via focused previous/next transfers focus to band before disabling', async () => {
  const mod = await loadCompiledTypeScriptModule(statusPanelPath, ['status-panel.js', 'projects/status-panel.js']);

  // Minimal DOM with focus/focusout/contains tracking.
  let activeElement = null;
  const makeNode = (tag) => {
    const listeners = new Map();
    let isDisabled = false;
    const node = {
      tagName: String(tag).toUpperCase(),
      children: [],
      dataset: {},
      style: {},
      attributes: {},
      textContent: '',
      hidden: false,
      parentNode: null,
      ownerDocument: null,
      get disabled() { return isDisabled; },
      set disabled(val) {
        const next = Boolean(val);
        if (next && !isDisabled && activeElement === node) {
          // Simulate real browser behavior: disabling the active element blurs it to null.
          activeElement = null;
          dispatchBubble(node, 'focusout', { relatedTarget: null });
        }
        isDisabled = next;
      },
      get lastElementChild() { return this.children[this.children.length - 1] ?? null; },
      append(...items) {
        for (const item of items) {
          if (!item) continue;
          item.parentNode = this;
          this.children.push(item);
        }
      },
      setAttribute(name, value) { this.attributes[name] = String(value); },
      getAttribute(name) { return this.attributes[name] ?? null; },
      addEventListener(type, fn) {
        if (!listeners.has(type)) listeners.set(type, new Set());
        listeners.get(type).add(fn);
      },
      _dispatch(type, event) {
        for (const fn of listeners.get(type) || []) fn(event);
      },
      contains(target) {
        let cur = target;
        while (cur) {
          if (cur === this) return true;
          cur = cur.parentNode;
        }
        return false;
      },
      matches: () => true,
      focus() {
        const prev = activeElement;
        if (prev === node) return;
        activeElement = node;
        if (prev) dispatchBubble(prev, 'focusout', { relatedTarget: node });
        node.onfocus?.({ target: node });
      },
      remove() {
        if (this.parentNode) {
          const i = this.parentNode.children.indexOf(this);
          if (i >= 0) this.parentNode.children.splice(i, 1);
          this.parentNode = null;
        }
      }
    };
    node.ownerDocument = fakeDocument;
    return node;
  };
  function dispatchBubble(start, type, event) {
    let cur = start;
    while (cur) {
      cur._dispatch(type, event);
      cur = cur.parentNode;
    }
  }
  const fakeDocument = {
    get activeElement() { return activeElement; },
    createElement: makeNode
  };

  const prevDoc = globalThis.document;
  globalThis.document = fakeDocument;
  try {
    const theme = new Proxy({}, { get: () => '#111111' });
    const now = Date.UTC(2026, 11, 27, 4, 0, 0);
    const section = mod.createStatusPanelSection({
      theme,
      now,
      snapshot: {
        kind: 'ok',
        updatedAt: now,
        search: { totalRequests: 10, successRequests: 10, successRate: 1, avgLatencyMs: 50 },
        searchHistory: { available: true, asOfMs: now, latestMs: now, restartMs: null, serverClock: true, points: [] }
      }
    });

    const flatten = (n) => [n, ...n.children.flatMap(flatten)];
    const all = flatten(section);
    const band = all.find((n) => n.dataset.cxStatusBand === 'search');
    const prevBtn = all.find((n) => n.tagName === 'BUTTON' && n.textContent === '上一时段');
    const nextBtn = all.find((n) => n.tagName === 'BUTTON' && n.textContent === '下一时段');
    assert.ok(band && prevBtn && nextBtn);

    // Keyboard focus opens the zoom layer.
    band.focus();
    assert.equal(band.getAttribute('aria-expanded'), 'true');

    // Jump to slot 1 via Home + ArrowRight, focus previous, and click it to hit boundary 0.
    band.onkeydown({ key: 'Home', preventDefault() {} });
    band.onkeydown({ key: 'ArrowRight', preventDefault() {} });
    assert.equal(prevBtn.disabled, false);
    prevBtn.focus();
    assert.equal(fakeDocument.activeElement, prevBtn);
    prevBtn.onclick();
    assert.equal(prevBtn.disabled, true);
    assert.equal(fakeDocument.activeElement, band, 'focus must move to band before previous disables');
    assert.equal(band.getAttribute('aria-expanded'), 'true', 'keyboard-opened zoom layer must stay open at slot 0');

    // Jump to last-1 via End + ArrowLeft, focus next, and click it to hit boundary last.
    band.onkeydown({ key: 'End', preventDefault() {} });
    band.onkeydown({ key: 'ArrowLeft', preventDefault() {} });
    assert.equal(nextBtn.disabled, false);
    nextBtn.focus();
    assert.equal(fakeDocument.activeElement, nextBtn);
    nextBtn.onclick();
    assert.equal(nextBtn.disabled, true);
    assert.equal(fakeDocument.activeElement, band, 'focus must move to band before next disables');
    assert.equal(band.getAttribute('aria-expanded'), 'true', 'keyboard-opened zoom layer must stay open at last slot');
  } finally {
    if (prevDoc === undefined) delete globalThis.document;
    else globalThis.document = prevDoc;
  }
});

// ---------------------------------------------------------------------------
// P2-35: renderWorkResultsPanel retains mounted status tab & updates in place
// ---------------------------------------------------------------------------

test('P2-35: renderWorkResultsPanel retains mounted status tab DOM and updates it in place across refreshes', async () => {
  const source = await readFile(commonPath, 'utf8');
  const decls = extractDeclarations(source, 'common.ts', new Set(['renderWorkResultsPanel']));

  const makeEl = (tag, attrs = {}) => {
    const el = {
      tagName: tag.toUpperCase(),
      children: [],
      dataset: { ...(attrs.dataset || {}) },
      style: { display: attrs.display ?? '' },
      scrollTop: 0,
      scrollLeft: 0,
      scrollWidth: 0,
      clientWidth: 0,
      parentElement: null,
      append(...nodes) {
        for (const n of nodes) {
          if (n.parentElement) {
            const idx = n.parentElement.children.indexOf(n);
            if (idx >= 0) n.parentElement.children.splice(idx, 1);
          }
          n.parentElement = this;
          this.children.push(n);
        }
      },
      replaceChildren(...nodes) {
        for (const c of this.children) c.parentElement = null;
        this.children = [];
        this.append(...nodes);
      },
      before(...nodes) {
        const parent = this.parentElement;
        if (!parent) return;
        const idx = parent.children.indexOf(this);
        for (const n of nodes) {
          if (n.parentElement) {
            const old = n.parentElement.children.indexOf(n);
            if (old >= 0) n.parentElement.children.splice(old, 1);
          }
          n.parentElement = parent;
        }
        parent.children.splice(idx, 0, ...nodes);
      },
      remove() {
        if (!this.parentElement) return;
        const idx = this.parentElement.children.indexOf(this);
        if (idx >= 0) this.parentElement.children.splice(idx, 1);
        this.parentElement = null;
      },
      get firstElementChild() { return this.children[0] ?? null; },
      querySelector(selector) {
        const match = (node) => {
          if (selector.startsWith('[data-cx-panel-tab-panel="')) {
            const tab = selector.slice('[data-cx-panel-tab-panel="'.length, -2);
            return node.dataset.cxPanelTabPanel === tab;
          }
          if (selector === '[data-cx-status-panel="true"]') return node.dataset.cxStatusPanel === 'true';
          return false;
        };
        const queue = [...this.children];
        while (queue.length) {
          const cur = queue.shift();
          if (match(cur)) return cur;
          queue.push(...cur.children);
        }
        return null;
      },
      getClientRects: () => []
    };
    return el;
  };

  let locked = false;
  let snapshot = { kind: 'ok', seq: 1 };
  const updates = [];

  const buildRendered = () => {
    const root = makeEl('div');
    const overview = makeEl('div', { dataset: { cxPanelTabPanel: 'overview' }, display: 'none' });
    const statusTab = makeEl('div', { dataset: { cxPanelTabPanel: 'status' }, display: locked ? 'none' : '' });
    if (!locked) {
      statusTab.append(makeEl('div', { dataset: { cxStatusPanel: 'true' } }));
    }
    root.append(overview, statusTab);
    return root;
  };

  const panel = { root: makeEl('div'), body: makeEl('div') };
  const state = { panels: { workResults: panel }, workResults: { results: [], ui: { pendingTabScrollReset: false } } };

  const fn = Function(
    'state', 'mountWindowsHostLogPanel', 'isWindowsHostRuntime', 'canShowFloatingPanel',
    'createWorkResultsPanel', 'createPanelRenderFailureView', 'runtimeStore', 'WORK_RESULTS_KEY',
    'updateStatusPanelSection', 'readCachedServiceStatusSnapshot',
    `${transpile(decls.get('renderWorkResultsPanel'))}\nreturn renderWorkResultsPanel;`
  )(
    state, () => null, () => false, () => true,
    buildRendered, () => makeEl('div'), { set() {} }, 'work-results',
    (sec, snap) => updates.push({ sec, snap }), () => snapshot
  );

  // Initial render mounts status tab & section.
  fn();
  const mountedStatusTab = panel.body.firstElementChild.querySelector('[data-cx-panel-tab-panel="status"]');
  const mountedStatusSection = mountedStatusTab.querySelector('[data-cx-status-panel="true"]');
  assert.ok(mountedStatusTab && mountedStatusSection);

  // Refresh while unlocked: MUST retain the exact same status tab & section and call updateStatusPanelSection.
  snapshot = { kind: 'ok', seq: 2 };
  fn();
  const afterRefreshTab = panel.body.firstElementChild.querySelector('[data-cx-panel-tab-panel="status"]');
  assert.equal(afterRefreshTab, mountedStatusTab, 'mounted status tab node must be retained');
  assert.equal(afterRefreshTab.querySelector('[data-cx-status-panel="true"]'), mountedStatusSection);
  assert.equal(updates.length, 1);
  assert.equal(updates[0].sec, mountedStatusSection);
  assert.deepEqual(updates[0].snap, { kind: 'ok', seq: 2 });

  // Transition to locked: new status tab has no [data-cx-status-panel="true"], so old tab must be replaced.
  locked = true;
  fn();
  const lockedTab = panel.body.firstElementChild.querySelector('[data-cx-panel-tab-panel="status"]');
  assert.notEqual(lockedTab, mountedStatusTab, 'locked transition must replace mounted status panel');
  assert.equal(lockedTab.querySelector('[data-cx-status-panel="true"]'), null);
});

// ---------------------------------------------------------------------------
// P2-36: local cache toggle enforcement & server+token isolation
// ---------------------------------------------------------------------------

test('P2-36: disabling enableLocalQuestionCache blocks both answerCache and storage writes; server+token changes isolate caches without leaking raw tokens', async () => {
  const source = await readFile(commonPath, 'utf8');
  const names = new Set([
    'applyQuestionCaches', 'saveQuestionCaches', 'isLocalQuestionCacheEnabled',
    'questionCacheMode', 'normalizeCacheText', 'normalizeQuestionCacheIdentity',
    'questionCacheIdentityKey', 'hashQuestionCacheScope', 'getQuestionCacheProviderScope',
    'answerCacheKey', 'addQuestionCaches', 'questionCachesToSearchInfos',
    'normalizeWorkResultsPayload', 'resultToQuestionCaches',
    'searchAnswerInCaches', 'addQuestionCacheFromWorkResult'
  ]);
  const decls = extractDeclarations(source, 'common.ts', names);

  const methodNames = new Set(['searchAnswerInCaches', 'addQuestionCacheFromWorkResult']);
  const fnCode = [...decls.entries()].filter(([k]) => !methodNames.has(k)).map(([, v]) => v).join('\n');
  const methodCode = [...methodNames].map((k) => decls.get(k)).join(',\n');

  let cacheEnabled = false;
  let currentConfig = { baseurl: 'https://server-a.example/', key: 'tk_secret_alpha_123' };
  let providerRevision = 1;
  const state = { apps: { localQuestionCaches: [] } };
  const answerCache = new Map();
  let saved;
  const runtimeStore = {
    set: (_k, v) => { saved = structuredClone(v); },
    getProviderConfigRevision: () => providerRevision
  };

  const harness = Function(
    'state', 'answerCache', 'runtimeStore', 'QUESTION_CACHE_KEY', 'DEFAULT_TIKU_BASE_URL',
    'getStudySettingValue', 'getStoredTikuAdapterConfig', 'resolveTikuAdapterBaseUrl',
    'renderAppsPanel', 'renderWorkResultsPanel', 'shouldCacheSearchInfos', 'isWindowsNoDiskWrite',
    transpile(`${fnCode}\nconst methods = { ${methodCode} };\nreturn { ...methods, applyQuestionCaches, getQuestionCacheProviderScope };`)
  )(
    state, answerCache, runtimeStore, 'common.apps.question-caches', 'https://default.example',
    () => cacheEnabled, () => currentConfig, (u, fb) => String(u || fb).trim().replace(/\/+$/u, ''),
    () => {}, () => {}, () => true, () => false
  );

  let providerCalls = 0;
  const makeProvider = (ans) => async () => {
    providerCalls++;
    return [{ name: '题库', results: [{ question: 'Q1', answer: ans }] }];
  };

  // 1. Toggle OFF: searchAnswerInCaches neither reads nor populates answerCache; addQuestionCacheFromWorkResult does not persist.
  await harness.searchAnswerInCaches('Q1', makeProvider('A1'));
  await harness.searchAnswerInCaches('Q1', makeProvider('A2'));
  assert.equal(providerCalls, 2);
  assert.equal(answerCache.size, 0, 'answerCache must not be written when cache is disabled');
  harness.addQuestionCacheFromWorkResult([{ question: 'Q1', searchInfos: [{ name: '题库', results: [['Q1', 'A1', {}]] }] }]);
  assert.equal(saved, undefined, 'storage must not be written when cache is disabled');
  assert.equal(state.apps.localQuestionCaches.length, 0);

  // 2. Toggle ON under Server A / Token Alpha.
  cacheEnabled = true;
  harness.addQuestionCacheFromWorkResult([{ question: 'Q1', searchInfos: [{ name: '题库', results: [['Q1', 'Answer-A', {}]] }] }]);
  assert.equal(saved.length, 1);
  assert.ok(saved[0].providerScope?.startsWith('v1:'), 'scoped cache entry carries hashed providerScope');
  assert.equal(JSON.stringify(saved).includes('tk_secret_alpha_123'), false, 'raw API token must never be persisted');

  const hitA = await harness.searchAnswerInCaches('Q1', makeProvider('Fallback'));
  assert.equal(hitA[0].results[0].answer, 'Answer-A');
  assert.equal(providerCalls, 2);

  // 3. Switch token on same server: MUST miss both answerCache and persisted localQuestionCaches.
  currentConfig = { baseurl: 'https://server-a.example/', key: 'tk_secret_beta_456' };
  providerRevision = 2;
  const hitBeta = await harness.searchAnswerInCaches('Q1', makeProvider('Answer-Beta'));
  assert.equal(hitBeta[0].results[0].answer, 'Answer-Beta');
  assert.equal(providerCalls, 3);

  // 4. Switch server with original token: MUST miss.
  currentConfig = { baseurl: 'https://server-b.example/', key: 'tk_secret_alpha_123' };
  providerRevision = 3;
  const hitServerB = await harness.searchAnswerInCaches('Q1', makeProvider('Answer-ServerB'));
  assert.equal(hitServerB[0].results[0].answer, 'Answer-ServerB');
  assert.equal(providerCalls, 4);

  // 5. Switch back to Server A / Token Alpha: persisted cache hits again.
  currentConfig = { baseurl: 'https://server-a.example/', key: 'tk_secret_alpha_123' };
  providerRevision = 4;
  const hitAAgain = await harness.searchAnswerInCaches('Q1', makeProvider('ShouldNotCall'));
  assert.equal(hitAAgain[0].results[0].answer, 'Answer-A');
  assert.equal(providerCalls, 4);

  // 6. Verify revision change & lock change handlers clear answerCache.
  assert.match(source, /if \(statusProviderRevision !== lastStatusProviderRevision\) \{\s*lastStatusProviderRevision = statusProviderRevision;\s*answerCache\.clear\(\);/u);
  assert.match(source, /onBrowserSettingsLockChanged\(\(\) => \{\s*invalidateServiceStatusSnapshot\(\);\s*answerCache\.clear\(\);/u);
});

// ---------------------------------------------------------------------------
// P2-37: bindPanelDrag cleans up window listeners on pointercancel and blur
// ---------------------------------------------------------------------------

test('P2-37: bindPanelDrag removes window listeners on pointercancel and blur without toggling visibility', async () => {
  const source = await readFile(commonPath, 'utf8');
  const decls = extractDeclarations(source, 'common.ts', new Set(['bindPanelDrag']));

  const winListeners = new Map();
  const fakeWindow = {
    innerWidth: 1200,
    addEventListener(type, fn) {
      if (!winListeners.has(type)) winListeners.set(type, new Set());
      winListeners.get(type).add(fn);
    },
    removeEventListener(type, fn) {
      winListeners.get(type)?.delete(fn);
    },
    dispatch(type, evt = {}) {
      for (const fn of [...(winListeners.get(type) || [])]) fn(evt);
    }
  };
  const listenerCount = () => [...winListeners.values()].reduce((sum, set) => sum + set.size, 0);

  let pointerDownHandler;
  let captured = [];
  let released = [];
  const makeEl = () => ({ style: {}, dataset: {}, append() {}, replaceChildren() {}, setAttribute() {} });
  const handle = {
    dataset: {},
    style: {},
    setAttribute() {},
    replaceChildren() {},
    addEventListener(type, fn) { if (type === 'pointerdown') pointerDownHandler = fn; },
    setPointerCapture(id) { captured.push(id); },
    releasePointerCapture(id) { released.push(id); }
  };
  const panel = {
    root: { getBoundingClientRect: () => ({ top: 20, right: 1180, width: 360 }) },
    lockWrapper: handle
  };
  let toggleCalls = 0;

  const bindPanelDrag = Function(
    'window', 'state', 'panelPinkTheme', 'createElement', 'currentBrowserUuid',
    'syncWorkResultsPanelVisibility', 'clampPanelPosition', 'saveWorkResultsPanelPosition',
    'applyPanelVisual', 'toggleWorkResultsPanelVisibility', 'isWindowsHostRuntime',
    `${transpile(decls.get('bindPanelDrag'))}\nreturn bindPanelDrag;`
  )(
    fakeWindow, { panels: { workResults: panel } }, new Proxy({}, { get: () => '#eee' }), makeEl,
    () => '', () => {}, (p) => p, () => {}, () => {}, () => { toggleCalls++; }, () => false
  );

  bindPanelDrag(panel, 'workResults');
  assert.equal(typeof pointerDownHandler, 'function');

  // pointercancel cleans up all 4 listeners and does NOT toggle visibility.
  pointerDownHandler({ button: 0, pointerId: 7, clientX: 100, clientY: 100, target: { closest: () => null }, preventDefault() {} });
  assert.equal(listenerCount(), 4);
  assert.deepEqual(captured, [7]);
  fakeWindow.dispatch('pointercancel');
  assert.equal(listenerCount(), 0);
  assert.deepEqual(released, [7]);
  assert.equal(toggleCalls, 0);

  // blur cleans up all 4 listeners and does NOT toggle visibility.
  pointerDownHandler({ button: 0, pointerId: 8, clientX: 100, clientY: 100, target: { closest: () => null }, preventDefault() {} });
  assert.equal(listenerCount(), 4);
  fakeWindow.dispatch('blur');
  assert.equal(listenerCount(), 0);
  assert.equal(toggleCalls, 0);

  // pointerup without drag cleans up all 4 listeners and toggles visibility once.
  pointerDownHandler({ button: 0, pointerId: 9, clientX: 100, clientY: 100, target: { closest: () => null }, preventDefault() {} });
  assert.equal(listenerCount(), 4);
  fakeWindow.dispatch('pointerup');
  assert.equal(listenerCount(), 0);
  assert.equal(toggleCalls, 1);
});

// ---------------------------------------------------------------------------
// P2-38: SearchInfosElement safe DOM rendering & http(s) homepage validation
// ---------------------------------------------------------------------------

test('P2-38: SearchInfosElement avoids innerHTML and blocks non-http(s) homepage URLs', async () => {
  const raw = await readFile(searchInfosPath, 'utf8');
  assert.equal(raw.includes('innerHTML'), false, 'SearchInfosElement must not use innerHTML');

  const makeEl = (tag) => ({
    tagName: tag.toUpperCase(),
    children: [],
    className: '',
    textContent: '',
    href: '',
    target: '',
    rel: '',
    open: false,
    append(...nodes) { this.children.push(...nodes); },
    replaceChildren(...nodes) { this.children = [...nodes]; }
  });
  const doc = { createElement: makeEl };
  const prevHTMLElement = globalThis.HTMLElement;
  globalThis.HTMLElement = class FakeHTMLElement {
    constructor() { this.ownerDocument = doc; this.children = []; }
    replaceChildren(...nodes) { this.children = [...nodes]; }
  };
  try {
    const mod = await loadCompiledTypeScriptModule(searchInfosPath, ['search.infos.js', 'elements/search.infos.js']);
    const el = new mod.SearchInfosElement();
    el.question = '<img src=x onerror=alert(1)>';
    el.infos = [
      { name: '<b>Bad</b>', homepage: 'javascript:alert(1)', error: '<script>x</script>', results: [['q', '<i>ans</i>', {}]] },
      { name: 'Good', homepage: 'https://tiku.example/api', results: [['q', 'ok', {}]] }
    ];
    el.connectedCallback();

    const flatten = (n) => [n, ...(n.children || []).flatMap(flatten)];
    const nodes = flatten(el);
    assert.equal(nodes.some((n) => n.tagName === 'IMG' || n.tagName === 'SCRIPT'), false);
    assert.equal(el.children[0].textContent, '<img src=x onerror=alert(1)>');
    const links = nodes.filter((n) => n.tagName === 'A');
    assert.equal(links.length, 1, 'only http(s) homepage renders as anchor');
    assert.equal(links[0].href, 'https://tiku.example/api');
    assert.equal(links[0].rel, 'noopener noreferrer');
    assert.equal(nodes.some((n) => n.tagName === 'SPAN' && n.textContent === '<b>Bad</b>'), true);
  } finally {
    if (prevHTMLElement === undefined) delete globalThis.HTMLElement;
    else globalThis.HTMLElement = prevHTMLElement;
  }
});

test('P2-38: common.ts createWorkResultsDetail and createAppsPanel only render http(s) links for homepage', async () => {
  const source = await readFile(commonPath, 'utf8');
  const decls = extractDeclarations(source, 'common.ts', new Set(['createElement', 'createWorkResultsDetail', 'createAppsPanel']));

  const makeEl = (tag) => ({
    tagName: tag.toUpperCase(),
    children: [],
    style: {},
    dataset: {},
    textContent: '',
    href: '',
    target: '',
    rel: '',
    append(...nodes) { this.children.push(...nodes); }
  });
  const doc = { createElement: makeEl };
  const theme = new Proxy({}, { get: () => '#111' });
  const noop = () => {};

  const { createWorkResultsDetail, createAppsPanel } = Function(
    'document', 'panelPinkTheme', 'panelShadowColor', 'state',
    'applySectionCardStyle', 'applySectionTitleStyle', 'applyHintTextStyle',
    'applyQuestionTextWrapStyle', 'applyActionButtonStyle', 'applyScrollPaneStyle',
    'formatQuestionTypeLabel', 'formatWorkResultStatus', 'resolveWorkResultTone',
    'createStatusBadge', 'createErrorSummaryBlock', 'saveQuestionCaches', 'answerCache', 'renderAppsPanel', 'renderWorkResultsPanel',
    `${transpile([...decls.values()].join('\n'))}\nreturn { createWorkResultsDetail, createAppsPanel };`
  )(
    doc, theme, () => 'rgba(0,0,0,0)',
    {
      workResults: { currentResultIndex: 0, runtimeControls: undefined },
      apps: {
        localQuestionCaches: [
          { title: 'T1', answer: 'A1', homepage: 'javascript:alert(1)' },
          { title: 'T2', answer: 'A2', homepage: 'https://tiku.example/cache' }
        ]
      }
    },
    noop, noop, noop, noop, noop, noop,
    (t) => t, () => '完成', () => 'success',
    () => makeEl('span'), () => makeEl('div'), noop, { clear() {} }, noop, noop
  );

  const flatten = (n) => [n, ...(n.children || []).flatMap(flatten)];

  const detail = createWorkResultsDetail({
    question: 'Q',
    searchInfos: [
      { name: 'Evil', homepage: 'javascript:alert(1)', results: [] },
      { name: 'Safe', homepage: 'https://tiku.example/detail', results: [] }
    ]
  });
  const detailLinks = flatten(detail).filter((n) => n.tagName === 'A');
  assert.equal(detailLinks.length, 1);
  assert.equal(detailLinks[0].href, 'https://tiku.example/detail');
  assert.equal(detailLinks[0].rel, 'noopener noreferrer');

  const apps = createAppsPanel();
  const appLinks = flatten(apps).filter((n) => n.tagName === 'A');
  assert.equal(appLinks.length, 1);
  assert.equal(appLinks[0].href, 'https://tiku.example/cache');
  assert.equal(appLinks[0].rel, 'noopener noreferrer');
});

// ---------------------------------------------------------------------------
// P2-39: createWorkResultsPanel does not append duplicate un-tabbed tiku config
// ---------------------------------------------------------------------------

test('P2-39: createWorkResultsPanel creates tiku settings once inside tiku tab only', async () => {
  const source = await readFile(commonPath, 'utf8');
  const decls = extractDeclarations(source, 'common.ts', new Set([
    'createElement', 'createPanelTabBar', 'createPanelTabPanel', 'createWorkResultsPanel'
  ]));

  const makeEl = (tag) => ({
    tagName: tag.toUpperCase(),
    children: [],
    dataset: {},
    style: {},
    attributes: {},
    textContent: '',
    append(...nodes) { for (const n of nodes) if (n) this.children.push(n); },
    setAttribute(k, v) { this.attributes[k] = String(v); }
  });

  let tikuSectionCalls = 0;
  const noop = () => {};
  const root = Function(
    'document', 'PANEL_TOUCH_TARGET_MIN_HEIGHT', 'panelPinkTheme', 'panelShadowColor',
    'isWindowsHostRuntime', '__CXPLUS_ORDINARY_NATIVE__', 'getWorkResultStats', 'getStudySettingValue',
    'createConfigField', 'createMetricChip', 'createTikuAdapterConfigSection', 'createStudySettingsPanel',
    'applySectionCardStyle', 'applySectionTitleStyle', 'applyHintTextStyle', 'applyQuestionTextWrapStyle',
    'applyActionButtonStyle', 'applyScrollPaneStyle', 'applyThinScrollbar', 'ensurePanelStyleSheet', 'applyControlChrome',
    'formatQuestionTypeLabel', 'formatWorkResultStatus',
    'resolveWorkResultTone', 'syncWorkResultsControlDocument', 'setWorkResultsView', 'clearAndRetryWorkResults',
    'createPanelStatusStrip', 'createWorkResultsDetail', 'saveQuestionCaches',
    'createStatusPanelSection', 'readCachedServiceStatusSnapshot', 'refreshServiceStatusSnapshot',
    'answerCache', 'tabAnswerPause', 'state',
    `${transpile([...decls.values()].join('\n'))}\nreturn createWorkResultsPanel();`
  )(
    { createElement: makeEl }, '32px', new Proxy({}, { get: () => '#eee' }), () => 'transparent',
    () => false, true, () => ({ totalQuestionCount: 0, requestedCount: 0, resolvedCount: 0 }), (_k, fb) => fb,
    () => makeEl('label'), () => makeEl('span'),
    () => { tikuSectionCalls++; const sec = makeEl('section'); sec.dataset.testTikuSection = 'true'; return sec; },
    () => makeEl('section'),
    noop, noop, noop, noop, noop, noop, noop, noop, noop, (t) => t, () => '完成', () => 'success',
    noop, noop, noop,
    () => makeEl('div'), () => makeEl('div'), noop, () => makeEl('div'), () => null, async () => null,
    { clear() {} }, { isPaused: () => false, setPaused() {} },
    { workResults: { results: [], type: 'numbers', currentResultIndex: 0, ui: { activeTab: 'overview', collapsed: false } }, apps: { localQuestionCaches: [] } }
  );

  assert.equal(tikuSectionCalls, 1, 'createTikuAdapterConfigSection must be called only once');
  const directTikuSections = root.children.filter((child) => child.dataset?.testTikuSection === 'true');
  assert.equal(directTikuSections.length, 0, 'no duplicate tiku section directly on root container');
  const tikuTab = root.children.find((child) => child.dataset?.cxPanelTabPanel === 'tiku');
  assert.equal(tikuTab.children.filter((c) => c.dataset?.testTikuSection === 'true').length, 1);
});

// ---------------------------------------------------------------------------
// P3-18: extension-agreement-panel preserves withdrawn states while offline
// ---------------------------------------------------------------------------

test('P3-18: extension-agreement-panel preserves withdrawn and withdrawal-unconfirmed phases while offline', async () => {
  const source = await readFile(agreementPanelPath, 'utf8');
  const bodyCode = source.replace(/^import\s+\{[^}]+\}\s+from\s+'[^']+';\s*/u, '');

  const runPanelWithView = async (view, onLine) => {
    const status = { textContent: '' };
    const summary = { textContent: '', hidden: false };
    const body = { textContent: '', hidden: false, scrollTop: 0 };
    const receipt = { textContent: '', hidden: false, replaceChildren(...args) { this._children = args; } };
    const retry = { hidden: false, disabled: false, addEventListener() {} };
    const main = {
      hidden: true,
      querySelector(sel) {
        return { '.status': status, '.summary': summary, '.body': body, '.acceptance-time': receipt, '.retry': retry }[sel];
      }
    };
    const url = 'chrome-extension://test-id/extension-agreement-panel.html';
    const topObj = {};
    const ctx = vm.createContext({
      AGREEMENT_CONFIG_KEYS: ['k'],
      AGREEMENT_KIND: 'agreement',
      AGREEMENT_VIEW_KEY: 'view',
      CSSStyleSheet: class { replaceSync() {} },
      Intl,
      navigator: { onLine },
      location: { href: url },
      window: { parent: topObj, top: topObj, addEventListener() {} },
      document: {
        adoptedStyleSheets: [],
        querySelector: (s) => (s === 'main' ? main : null),
        createElement: (tag) => ({ tagName: tag, dateTime: '', textContent: '' })
      },
      chrome: {
        runtime: {
          getURL: () => url,
          sendMessage: async () => view
        },
        storage: {
          onChanged: { addListener() {}, removeListener() {} }
        }
      }
    });
    vm.runInContext(bodyCode, ctx);
    await new Promise((r) => setImmediate(r));
    return { status: status.textContent, retryHidden: retry.hidden, receiptHidden: receipt.hidden };
  };

  const withdrawnOffline = await runPanelWithView({ phase: 'withdrawn' }, false);
  assert.equal(withdrawnOffline.status, '已撤回同意，扩展已停止连接题库服务。请打开协议页重新签署。');
  assert.equal(withdrawnOffline.retryHidden, true);

  const unconfirmedOffline = await runPanelWithView({ phase: 'withdrawal-unconfirmed' }, false);
  assert.equal(unconfirmedOffline.status, '未能确认服务端撤回结果，扩展已停止连接题库服务。请打开协议页核对。');
  assert.equal(unconfirmedOffline.retryHidden, true);

  const acceptedOffline = await runPanelWithView({
    phase: 'accepted',
    acceptedVersion: '1.0',
    acceptedAt: '2026-12-01T00:00:00Z',
    document: { version: '1.0', summary: '摘要', body: '协议正文' }
  }, false);
  assert.match(acceptedOffline.status, /暂时无法复核协议/);
  assert.equal(acceptedOffline.retryHidden, false);
});
