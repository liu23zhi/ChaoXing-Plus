import test from 'node:test';
import assert from 'node:assert/strict';
import { resolve } from 'node:path';
import { loadCompiledTypeScriptModule } from './test-helpers/load-compiled-typescript.mjs';

const helperSourcePath = resolve(process.cwd(), 'src', 'projects', 'work-results-status.ts');

async function loadHelperModule() {
  return loadCompiledTypeScriptModule(helperSourcePath, ['projects/work-results-status.js', 'work-results-status.js']);
}

function createResult(overrides = {}) {
  return {
    question: '示例题目',
    type: 'single',
    requested: false,
    resolved: false,
    finish: false,
    manual: false,
    retrying: false,
    searchInfos: [],
    ...overrides
  };
}

test('marks answered results as success tone when usable answers exist', async () => {
  const mod = await loadHelperModule();
  const result = createResult({
    requested: true,
    resolved: true,
    finish: true,
    searchInfos: [{ name: 'tikuAdapter', results: [['题目', '答案', {}]] }]
  });

  assert.equal(typeof mod.resolveWorkResultStatusSource, 'function');
  assert.equal(typeof mod.resolveWorkResultTone, 'function');
  assert.equal(mod.resolveWorkResultStatusSource(result), 'answered');
  assert.equal(mod.resolveWorkResultTone(result, false), 'success');
});

test('marks unresolved results as danger tone when no answers were found', async () => {
  const mod = await loadHelperModule();
  const result = createResult({
    requested: true,
    resolved: false,
    searchInfos: []
  });

  assert.equal(mod.resolveWorkResultStatusSource(result), 'unresolved');
  assert.equal(mod.resolveWorkResultTone(result, false), 'danger');
});

test('marks manual results as yellow before success or failure tones', async () => {
  const mod = await loadHelperModule();
  const result = createResult({
    requested: true,
    resolved: true,
    finish: true,
    manual: true,
    searchInfos: [{ name: 'tikuAdapter', results: [['题目', '答案', {}]] }]
  });

  assert.equal(mod.resolveWorkResultStatusSource(result), 'manual');
  assert.equal(mod.resolveWorkResultTone(result, false), 'manual');
});

test('selected tone overrides every other status', async () => {
  const mod = await loadHelperModule();
  const result = createResult({
    requested: true,
    resolved: true,
    finish: true,
    manual: true,
    searchInfos: [{ name: 'tikuAdapter', results: [['题目', '答案', {}]] }]
  });

  assert.equal(mod.resolveWorkResultTone(result, true), 'selected');
});

test('formats manual and retrying labels explicitly', async () => {
  const mod = await loadHelperModule();

  assert.equal(typeof mod.formatWorkResultStatus, 'function');
  assert.equal(mod.formatWorkResultStatus(createResult()), '等待搜索中');
  assert.equal(mod.formatWorkResultStatus(createResult({ manual: true })), '已人工答题');
  assert.equal(mod.formatWorkResultStatus(createResult({ retrying: true })), '正在重答...');
  assert.equal(mod.formatWorkResultStatus(createResult({ searching: true })), '搜题中');
  assert.equal(
    mod.formatWorkResultStatus(createResult({ requested: true, searchInfos: [] })),
    '未搜索到答案'
  );
});

test('search-in-progress is separate from the completed search requested flag', async () => {
  const mod = await loadHelperModule();
  const result = createResult({ searching: true });

  assert.equal(result.requested, false);
  assert.equal(mod.formatWorkResultStatus(result), '搜题中');
  assert.equal(mod.resolveWorkResultStatusSource(result), 'active');
  assert.equal(mod.resolveWorkResultTone(result, false), 'active');
});

test('retrying and waiting-to-answer questions resolve to active tone rather than answered or idle', async () => {
  const mod = await loadHelperModule();

  const retrying = createResult({
    requested: true,
    resolved: true,
    finish: true,
    retrying: true,
    searchInfos: [{ name: 'tikuAdapter', results: [['题目', '旧答案', {}]] }]
  });
  assert.equal(mod.resolveWorkResultStatusSource(retrying), 'active');
  assert.equal(mod.resolveWorkResultTone(retrying, false), 'active');
  assert.equal(mod.formatWorkResultStatus(retrying), '正在重答...');

  const waitingToFill = createResult({
    requested: true,
    resolved: false,
    finish: false,
    searchInfos: [{ name: 'tikuAdapter', results: [['题目', '答案', {}]] }]
  });
  assert.equal(mod.resolveWorkResultStatusSource(waitingToFill), 'active');
  assert.equal(mod.resolveWorkResultTone(waitingToFill, false), 'active');
  assert.equal(mod.formatWorkResultStatus(waitingToFill), '等待答题中');

  const searchingOverridesManual = createResult({
    searching: true,
    manual: true
  });
  assert.equal(mod.resolveWorkResultStatusSource(searchingOverridesManual), 'active');
  assert.equal(mod.formatWorkResultStatus(searchingOverridesManual), '搜题中');
});

test('empty searchInfo results, nested searchInfo errors, and unresolved fill failures resolve to danger', async () => {
  const mod = await loadHelperModule();

  const emptyEntries = createResult({
    requested: true,
    resolved: true,
    finish: false,
    searchInfos: [{ name: 'tikuAdapter', results: [] }]
  });
  assert.equal(mod.resolveWorkResultStatusSource(emptyEntries), 'unresolved');
  assert.equal(mod.resolveWorkResultTone(emptyEntries, false), 'danger');
  assert.equal(mod.formatWorkResultStatus(emptyEntries), '未搜索到答案');

  const nestedError = createResult({
    requested: true,
    resolved: false,
    finish: false,
    searchInfos: [{ name: 'tikuAdapter', error: '{"errCode":402,"message":"当前 Key 额度已用尽"}', results: [] }]
  });
  assert.equal(mod.resolveWorkResultStatusSource(nestedError), 'unresolved');
  assert.equal(mod.resolveWorkResultTone(nestedError, false), 'danger');
  assert.equal(mod.formatWorkResultStatus(nestedError), '失败：当前 Key 额度已用尽');

  const unmatchedApply = createResult({
    requested: true,
    resolved: true,
    finish: false,
    searchInfos: [{ name: 'tikuAdapter', results: [['题目', '未知选项', {}]] }]
  });
  assert.equal(mod.resolveWorkResultStatusSource(unmatchedApply), 'unresolved');
  assert.equal(mod.resolveWorkResultTone(unmatchedApply, false), 'danger');
  assert.equal(mod.formatWorkResultStatus(unmatchedApply), '已搜索但未完成');

  assert.equal(mod.resolvePanelActivityState({ results: [emptyEntries] }).state, 'error');
  assert.equal(mod.resolvePanelActivityState({ results: [unmatchedApply] }).state, 'error');
  assert.equal(
    mod.resolvePanelActivityState({
      results: [createResult({ requested: true, resolved: true, finish: true, manual: true })]
    }).state,
    'completed'
  );
});

test('summarizes structured tiku errors while preserving a plain-text fallback', async () => {
  const mod = await loadHelperModule();
  const raw = JSON.stringify({
    errCode: 401,
    message: '访问令牌鉴权失败',
    detail: '访问令牌不存在',
    request: {
      method: 'POST',
      path: '/api/search',
      authorization: 'Bearer tk_2...ec71'
    }
  });

  assert.equal(typeof mod.summarizeSearchInfoError, 'function');
  assert.deepEqual(mod.summarizeSearchInfoError(raw), {
    title: '访问令牌鉴权失败',
    details: [
      '状态码：401',
      '请求：POST /api/search',
      '详情：访问令牌不存在'
    ]
  });
  assert.deepEqual(mod.summarizeSearchInfoError('network failed\nmore detail'), {
    title: 'network failed',
    details: []
  });
});
