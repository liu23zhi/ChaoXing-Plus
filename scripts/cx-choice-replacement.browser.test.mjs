import test, { before, after } from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import puppeteer from 'puppeteer';
import ts from '@typescript/typescript6';
import { build } from 'vite';

let browser;
let runtime;
let resolverBundle;

// Extract the actual worker configuration, not a replica of its write path. The
// same fixture also accepts an original cx.ts file to reproduce the regression.
function findNode(node, predicate) {
  if (predicate(node)) return node;
  return ts.forEachChild(node, (child) => findNode(child, predicate));
}

function compileWorkerConfig(ast, factoryName) {
  const factory = findNode(ast, (node) => ts.isVariableDeclaration(node) && node.name.getText(ast) === factoryName);
  assert.ok(factory, factoryName);
  const worker = findNode(factory.initializer, (node) => ts.isNewExpression(node) && node.expression.getText(ast) === 'OCSWorker');
  assert.ok(worker && ts.isObjectLiteralExpression(worker.arguments[0]), `${factoryName} OCSWorker configuration`);
  const config = worker.arguments[0];
  const property = (object, name) => {
    const matching = object.properties.find((node) => ts.isPropertyAssignment(node) && node.name.getText(ast) === name);
    assert.ok(matching, `${factoryName}.${name}`);
    return matching.initializer;
  };
  const elements = property(config, 'elements');
  assert.ok(ts.isObjectLiteralExpression(elements));
  return `{ options: ${property(elements, 'options').getText(ast)}, type: ${property(elements, 'type').getText(ast)},
    work: ${property(config, 'work').getText(ast)} }`;
}

function productionDeclarations(ast, names) {
  return ast.statements.flatMap((node) => {
    if (ts.isFunctionDeclaration(node) && names.has(node.name?.text)
      || ts.isVariableStatement(node) && node.declarationList.declarations.some((item) => names.has(item.name.getText(ast)))) {
      return [node.getText(ast).replace(/^export\s+/u, '')];
    }
    return [];
  }).join('\n');
}

before(async () => {
  const cx = ts.createSourceFile('cx.ts', await readFile(process.env.CX_CHOICE_TEST_SOURCE ?? 'src/projects/cx.ts', 'utf8'), ts.ScriptTarget.Latest, true);
  const util = ts.createSourceFile('work.ts', await readFile('src/utils/work.ts', 'utf8'), ts.ScriptTarget.Latest, true);
  const typeRoot = findNode(cx, (node) => ts.isFunctionDeclaration(node) && node.name?.text === 'resolveWorkOrExamQuestionTypeRoot');
  assert.ok(typeRoot, 'work/exam type selection');
  runtime = ts.transpileModule(`(() => {
    const { createDefaultQuestionResolver } = ChoiceResolverFixture;
    const sleep = async () => {};
    const requireTikuWorkAgreement = async () => {};
    const usesBrowserAgreementGate = () => false;
    const logDebug = () => {};
    const buildChapterCorrelationId = () => 'fixture';
    const CXAnalyses = { getCurrentChapterStayKey: () => 'fixture' };
    const workExamCorrelationId = 'fixture';
    const $console = { warn() {} };
    let enableRandomFallbackAnswer = false;
    window.setChoiceFixtureFallback = (enabled) => { enableRandomFallbackAnswer = enabled; };
    ${productionDeclarations(util, new Set(['JUDGEMENT_PAIRS', 'stripOptionLabelPrefix', 'inferQuestionTypeFromOptionElements', 'optimizationElementWithImage']))}
    ${productionDeclarations(cx, new Set([
      'questionTypeInputSelector', 'getQuestionType', 'getQuestionTypeInput', 'resolveQuestionType',
      'resolveAnswerSearchType', 'resolveQuestionTypeForWork', 'normalizeResultQuestionType',
      'getChapterQuestionOptions', 'resolveChapterQuestionType', 'triggerSyntheticClick',
      'isChapterChoiceChecked', 'isWorkOrExamChoiceChecked', 'runRandomChoiceFallback',
      'getCxChoiceStateElements', 'isCxChoiceChecked', 'clearCxChoiceOptions', 'replaceCxChoiceAnswers'
    ]))}
    ${typeRoot.getText(cx)}
    window.choiceWorkers = {
      chapter: ${compileWorkerConfig(cx, 'createChapterWorker')},
      work: ${compileWorkerConfig(cx, 'createWorkOrExamWorker')}
    };
  })();`, { compilerOptions: { target: ts.ScriptTarget.ES2020 } }).outputText;
  const built = await build({
    configFile: false, logLevel: 'silent',
    resolve: { extensions: ['.ts', '.mts', '.js', '.mjs', '.json'] },
    build: {
      write: false, target: 'es2020',
      lib: { entry: 'src/core/index.ts', name: 'ChoiceResolverFixture', formats: ['iife'] }
    }
  });
  resolverBundle = (Array.isArray(built) ? built[0] : built).output.find((item) => item.type === 'chunk' && item.isEntry).code;
  browser = await puppeteer.launch({
    headless: true, executablePath: process.env.CX_BROWSER_EXECUTABLE,
    args: ['--no-first-run', '--no-default-browser-check', '--disable-background-networking']
  });
});

after(async () => { await browser?.close(); });

const labels = { A: 'Alpha', B: 'Beta', C: 'Gamma' };

function questionHTML(template, type, initial) {
  const kind = type === 1 ? 'checkbox' : 'radio';
  const optionTexts = type === 3 ? { A: '正确', B: '错误' } : labels;
  const options = Object.entries(optionTexts).map(([label, text]) => {
    const checked = initial.includes(label);
    const control = `<input id="input-${label}" type="${kind}" name="answer1" value="${label}" ${checked ? 'checked="checked"' : ''}>`;
    if (template === 'chapter') return `<li data-choice="${label}"><label class="before">${control}</label>
      <span class="num_option">${label}</span><label class="after fixture-target" for="input-${label}">${text}</label></li>`;
    if (template === 'work-native' || template === 'work-native-aria') {
      const aria = template === 'work-native-aria' ? `aria-checked="${checked}"` : '';
      return `<li class="answerBg" data-choice="${label}" ${aria}>${control}
      <span class="num_option_dx">${label}</span><label class="answer_p fixture-target" for="input-${label}">${text}</label></li>`;
    }
    if (template === 'work-shared-native') return `${control}
      <label class="answer_p fixture-target" data-choice="${label}" for="input-${label}">${text}</label>`;
    return `<li class="answerBg" data-choice="${label}" aria-checked="${checked}">
      <span class="num_option_dx${checked ? ' check_answer_dx' : ''}">${label}</span><div class="answer_p fixture-target">${text}</div></li>`;
  }).join('');
  return `<!doctype html><form id="answer-form">
    <div id="question" class="${template === 'chapter' ? 'TiMu' : 'singleQuesId'}"><input name="answertype1" type="hidden" value="${type}">
    ${template === 'work-shared-native' ? `<div class="answerBg">${options}</div>` : `<ul>${options}</ul>`}</div>
    <div id="neighbor" class="singleQuesId"><input type="checkbox" name="answer2" value="C" checked></div>
    <input id="answer-id" type="hidden" name="answerId" value="fixture-identity">
  </form>`;
}

async function exercise(template, type, initial, rounds, {
  manuallySelect, randomFallback = false, disabledOption, ignoreOptionClick, unselectedHint
} = {}) {
  const page = await browser.newPage();
  try {
    await page.setContent(questionHTML(template, type, initial));
    await page.addScriptTag({ content: resolverBundle });
    await page.addScriptTag({ content: runtime });
    return await page.evaluate(async ({ template, rounds, manuallySelect, randomFallback, disabledOption, ignoreOptionClick, unselectedHint }) => {
      const root = document.querySelector('#question');
      if (manuallySelect) {
        // Native radio clicks change the live property but leave markup defaults intact.
        root.querySelector(`#input-${manuallySelect}`).click();
      }
      if (disabledOption) root.querySelector(`#input-${disabledOption}`).disabled = true;
      if (unselectedHint) root.querySelector(`[data-choice="${unselectedHint}"] .num_option_dx`).classList.add('check_answer_hint');
      window.setChoiceFixtureFallback(randomFallback);
      if (randomFallback) Math.random = () => 0.99;
      const worker = window.choiceWorkers[template === 'chapter' ? 'chapter' : 'work'];
      const rows = [...root.querySelectorAll('[data-choice]')];
      const nativeInput = (row) => row.matches('label') ? root.querySelector(`#${row.htmlFor}`) : row.querySelector('input');
      const checked = (row) => Boolean(nativeInput(row)?.checked || row.querySelector('.check_answer_dx')) || row.getAttribute('aria-checked') === 'true';
      const selected = () => rows.filter(checked).map((row) => row.dataset.choice);
      const clicks = [];
      const changes = [];
      const events = [];
      root.addEventListener('click', (event) => {
        const target = event.target.closest('.fixture-target');
        if (!target) return;
        const row = target.closest('[data-choice]');
        clicks.push({ target: row.dataset.choice, before: selected() });
        events.push(`click:${row.dataset.choice}`);
        if (row.dataset.choice === ignoreOptionClick) {
          event.preventDefault();
          return;
        }
        if (template === 'work-custom') {
          const next = !checked(row);
          row.setAttribute('aria-checked', String(next));
          row.querySelector('.num_option_dx').classList.toggle('check_answer_dx', next);
        }
      }, true);
      root.addEventListener('change', (event) => {
        const { value, checked } = event.target;
        changes.push(`${value}:${checked}`);
        events.push(`change:${value}:${checked}`);
        if (template === 'work-native-aria' && checked) {
          event.target.closest('[data-choice]').setAttribute('aria-checked', 'true');
        }
      });
      const results = [];
      for (const answers of rounds) {
        const from = selected();
        const checkedDefaults = rows.filter((row) => nativeInput(row)?.defaultChecked).map((row) => row.dataset.choice);
        clicks.length = 0;
        changes.length = 0;
        events.length = 0;
        const result = await worker.work({
          root, answerMatchMode: 'exact', waitForContinue: async () => {},
          elements: {
            options: [...root.querySelectorAll(worker.options)],
            type: [...root.querySelectorAll(worker.type)]
          },
          searchInfos: answers.map((answer) => ({ results: [{ answer }] }))
        });
        results.push({
          from, checkedDefaults, selected: selected(), finish: result.finish,
          clicks: [...clicks], changes: [...changes], events: [...events],
          hintOptions: rows.filter((row) => row.querySelector('.check_answer_hint')).map((row) => row.dataset.choice),
          ariaChecked: rows.filter((row) => row.getAttribute('aria-checked') === 'true').map((row) => row.dataset.choice),
          neighbor: document.querySelector('#neighbor input').checked, identity: document.querySelector('#answer-id').value
        });
      }
      return results;
    }, { template, rounds, manuallySelect, randomFallback, disabledOption, ignoreOptionClick, unselectedHint });
  } finally {
    await page.close();
  }
}

test('chapter native single choice clears the old radio before applying the new choice', async () => {
  const [outcome] = await exercise('chapter', 0, ['A'], [['B']]);
  assert.deepEqual(outcome.from, ['A']);
  assert.deepEqual(outcome.clicks, [{ target: 'B', before: [] }]);
  assert.deepEqual(outcome.events, ['change:A:false', 'click:B', 'change:B:true']);
  assert.equal(outcome.finish, true);
  assert.deepEqual(outcome.selected, ['B']);
  assert.equal(outcome.neighbor, true);
  assert.equal(outcome.identity, 'fixture-identity');
});

for (const template of ['chapter', 'work-native', 'work-custom']) {
  test(`${template} multiple choice leaves the exact target set without modifying unchanged or invalid answers`, async () => {
    const [changed, unchanged, invalid, ambiguous] = await exercise(template, 1, ['A', 'B'], [['AC'], ['AC'], ['AZ'], ['AB', 'BC']]);
    assert.deepEqual(changed.from, ['A', 'B']);
    assert.equal(changed.finish, true);
    assert.deepEqual(changed.selected, ['A', 'C']);
    const clickC = changed.clicks.find((click) => click.target === 'C');
    assert.ok(clickC, 'the final new option was applied through the page handler');
    assert.equal(clickC.before.includes('B'), false, 'the obsolete selection was removed before applying the new option');
    if (template !== 'work-custom') {
      const oldChange = changed.events.indexOf('change:B:false');
      assert.notEqual(oldChange, -1, 'native removal notified the page');
      assert.ok(oldChange < changed.events.indexOf('click:C'), 'old change fired before the new option click');
      assert.equal(changed.changes.filter((event) => event === 'B:false').length, 1, 'old change is not duplicated');
    }
    for (const [outcome, finish] of [[unchanged, true], [invalid, false], [ambiguous, false]]) {
      assert.deepEqual(outcome.from, ['A', 'C']);
      assert.deepEqual(outcome.selected, ['A', 'C']);
      assert.equal(outcome.finish, finish);
      assert.deepEqual(outcome.clicks, []);
      assert.deepEqual(outcome.changes, []);
    }
    for (const outcome of [changed, unchanged, invalid, ambiguous]) {
      assert.equal(outcome.neighbor, true);
      assert.equal(outcome.identity, 'fixture-identity');
    }
  });
}

test('a live radio matching the result stays untouched despite a stale checked markup default', async () => {
  const [outcome] = await exercise('chapter', 0, ['A'], [['B']], { manuallySelect: 'B' });
  assert.deepEqual(outcome.from, ['B']);
  assert.deepEqual(outcome.checkedDefaults, ['A']);
  assert.equal(outcome.finish, true);
  assert.deepEqual(outcome.selected, ['B']);
  assert.deepEqual(outcome.clicks, []);
  assert.deepEqual(outcome.changes, []);
});

test('invalid choice results preserve an existing answer even when random fallback is enabled', async () => {
  const [outcome] = await exercise('work-native', 1, ['A'], [['AZ']], { randomFallback: true });
  assert.deepEqual(outcome.from, ['A']);
  assert.equal(outcome.finish, false);
  assert.deepEqual(outcome.selected, ['A']);
  assert.deepEqual(outcome.clicks, []);
  assert.deepEqual(outcome.changes, []);
});

test('work judgement clears old class and ARIA state before applying the opposite answer', async () => {
  const [outcome, conflict] = await exercise('work-custom', 3, ['A'], [['错误'], ['正确', '错误']]);
  assert.deepEqual(outcome.from, ['A']);
  assert.equal(outcome.finish, true);
  assert.deepEqual(outcome.clicks, [{ target: 'B', before: [] }]);
  assert.deepEqual(outcome.selected, ['B']);
  assert.equal(conflict.finish, false);
  assert.deepEqual(conflict.clicks, []);
  assert.deepEqual(conflict.selected, ['B']);
});

test('chapter rejects a known disabled target before clearing the existing answer', async () => {
  const [outcome] = await exercise('chapter', 0, ['A'], [['B']], { disabledOption: 'B' });
  assert.deepEqual(outcome.from, ['A']);
  assert.equal(outcome.finish, false);
  assert.deepEqual(outcome.selected, ['A']);
  assert.deepEqual(outcome.events, []);
  assert.equal(outcome.neighbor, true);
  assert.equal(outcome.identity, 'fixture-identity');
});

test('work restores the previous answer if the authorized live target refuses to apply', async () => {
  const [outcome] = await exercise('work-native', 0, ['A'], [['B']], { ignoreOptionClick: 'B' });
  assert.deepEqual(outcome.from, ['A']);
  assert.equal(outcome.finish, false);
  const attemptedTarget = outcome.clicks.find((click) => click.target === 'B');
  assert.deepEqual(attemptedTarget, { target: 'B', before: [] });
  assert.deepEqual(outcome.changes, ['A:false', 'A:true']);
  assert.deepEqual(outcome.selected, ['A']);
  assert.equal(outcome.neighbor, true);
  assert.equal(outcome.identity, 'fixture-identity');
});

test('legacy work labels use their sibling native controls in a shared answer container', async () => {
  const [outcome] = await exercise('work-shared-native', 0, ['A'], [['Beta']]);
  assert.deepEqual(outcome.from, ['A']);
  assert.deepEqual(outcome.clicks, [{ target: 'B', before: [] }]);
  assert.deepEqual(outcome.events, ['change:A:false', 'click:B', 'change:B:true']);
  assert.equal(outcome.finish, true);
  assert.deepEqual(outcome.selected, ['B']);
});

test('work leaves a nonselection hint class intact and does not rewrite the checked answer', async () => {
  const [outcome] = await exercise('work-custom', 0, ['A'], [['Alpha']], { unselectedHint: 'B' });
  assert.deepEqual(outcome.from, ['A']);
  assert.equal(outcome.finish, true);
  assert.deepEqual(outcome.selected, ['A']);
  assert.deepEqual(outcome.events, []);
  assert.deepEqual(outcome.hintOptions, ['B']);
});

test('native work choice clears the previous ARIA marker before applying the next radio', async () => {
  const [outcome] = await exercise('work-native-aria', 0, ['A'], [['Beta']]);
  assert.deepEqual(outcome.from, ['A']);
  assert.deepEqual(outcome.clicks, [{ target: 'B', before: [] }]);
  assert.deepEqual(outcome.events, ['change:A:false', 'click:B', 'change:B:true']);
  assert.equal(outcome.finish, true);
  assert.deepEqual(outcome.selected, ['B']);
  assert.deepEqual(outcome.ariaChecked, ['B']);
});
