import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { resolve } from 'node:path';
import vm from 'node:vm';
import ts from '@typescript/typescript6';

async function loadFunction(file, name, context) {
  const path = resolve(file);
  const source = await readFile(path, 'utf8');
  const parsed = ts.createSourceFile(path, source, ts.ScriptTarget.Latest, true);
  const declaration = parsed.statements.find((node) =>
    ts.isFunctionDeclaration(node) && node.name?.text === name);
  assert.ok(declaration, `Expected ${name} in ${file}`);
  const code = ts.transpileModule(declaration.getText(parsed).replace(/^export\s+/, ''), {
    compilerOptions: { target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.None }
  }).outputText;
  vm.runInContext(code, context);
  return context[name];
}

test('commonWork skips a missing-token answer run without a warning modal', async () => {
  let warnings = 0;
  let workers = 0;
  const context = vm.createContext({
    answerWrapperEmptyWarning: () => { warnings += 1; },
    getTikuAdapterWarningState: () => ({ problem: 'missing-key' }),
    window: { setTimeout: (run) => run() }
  });
  const commonWork = await loadFunction('src/utils/work.ts', 'commonWork', context);
  commonWork({}, {
    workerProvider: () => { workers += 1; }
  }, { answererWrappers: [] });
  assert.equal(warnings, 0, 'missing access token must not open a warning modal');
  assert.equal(workers, 0, 'missing access token must not start an answer worker');
});

test('commonWork still reports a non-token provider configuration problem', async () => {
  let warnings = 0;
  const context = vm.createContext({
    answerWrapperEmptyWarning: () => { warnings += 1; },
    getTikuAdapterWarningState: () => ({ problem: 'invalid-baseurl' }),
    window: { setTimeout: (run) => run() }
  });
  const commonWork = await loadFunction('src/utils/work.ts', 'commonWork', context);
  commonWork({}, { workerProvider: () => assert.fail('invalid config must not start') }, { answererWrappers: [] });
  assert.equal(warnings, 1);
});

test('study options disable answer and chapter answering when no access token is configured', async () => {
  let token = '';
  const context = vm.createContext({
    resolveStudyAutomationFlags: () => ({ enableAnswer: true, enableChapterTest: true }),
    toNumber: (value, fallback) => typeof value === 'number' ? value : fallback,
    toBoolean: (value, fallback) => typeof value === 'boolean' ? value : fallback,
    toMode: (value, fallback) => ['next', 'job', 'manually'].includes(value) ? value : fallback,
    getWorkOptions: () => ({ answererWrappers: [] }),
    getStoredTikuAdapterConfig: () => ({ key: token })
  });
  const buildStudyOptions = await loadFunction('src/projects/cx.ts', 'buildStudyOptions', context);

  const tokenless = buildStudyOptions({});
  assert.equal(tokenless.enableAnswer, false);
  assert.equal(tokenless.enableChapterTest, false);
  assert.equal(tokenless.notifyWhenHasFaceRecognition, true, 'non-answer study options stay usable');

  token = 'tk_fixture';
  const configured = buildStudyOptions({});
  assert.equal(configured.enableAnswer, true);
  assert.equal(configured.enableChapterTest, true);
});

test('chapter answering silently skips when no access token is configured', async () => {
  const source = await readFile(resolve('src/projects/cx.ts'), 'utf8');
  const start = source.indexOf('async chapter(');
  const end = source.indexOf('\n    },', start);
  assert.ok(start >= 0 && end > start);
  const chapterSource = source.slice(start, end);
  assert.match(chapterSource,
    /if \(answererWrappers === undefined \|\| answererWrappers\.length === 0\) \{\s*if \(getStoredTikuAdapterConfig\(\)\.key\.trim\(\)\) answerWrapperEmptyWarning\(0\);\s*return \{ finished: false, disposition: 'disabled' \};/);
});

test('browser exam startup silently skips before agreement or countdown when no access token is configured', async () => {
  let agreementChecks = 0;
  const events = [];
  const document = {};
  const location = { href: 'https://chaoxing.com/exam/test' };
  const context = vm.createContext({
    document,
    location,
    window: { document },
    runtimeStore: { get: (key, fallback) => key === 'cx.new.study.enableAnswer' ? true : fallback },
    getStoredTikuAdapterConfig: () => ({ key: '' }),
    requestExamPreviewConfirmation: async () => false,
    reportBrowserExamDiagnostic: (event) => events.push(event),
    allowTikuWork: async () => { agreementChecks += 1; return false; },
    showTopCenterNotice: () => {}
  });
  const startBrowserExam = await loadFunction('src/projects/cx.ts', 'startBrowserExam', context);
  await startBrowserExam('answering');
  assert.equal(agreementChecks, 0, 'missing token must skip before the agreement gate');
  assert.deepEqual(JSON.parse(JSON.stringify(events)),
    [{ event: 'entry-skipped', entry: 'answering', reason: 'auto-answer-disabled' }]);
});
