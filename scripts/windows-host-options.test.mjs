import test from 'node:test';
import assert from 'node:assert/strict';

test('Windows 业务 runtime 使用宿主下发的面板和答题设置', async () => {
  const { readFile } = await import('node:fs/promises');
  const [commonSource, cxSource] = await Promise.all([
    readFile(new URL('../src/projects/common.ts', import.meta.url), 'utf8'),
    readFile(new URL('../src/projects/cx.ts', import.meta.url), 'utf8')
  ]);

  assert.match(commonSource, /windows-panel-enabled/u);
  assert.match(commonSource, /windows-panel-collapsed/u);
  assert.match(cxSource, /getWindowsRuntimeSetting/u);
  assert.match(cxSource, /'answer-mode'/u);
  assert.match(cxSource, /'show-answer-dialog'/u);
  assert.match(commonSource, /windows-answer-threads/u);
  assert.match(commonSource, /windows-no-disk-write/u);
  assert.match(commonSource, /isWindowsNoDiskWrite/u);
  assert.match(commonSource, /function saveQuestionCaches\(\) \{\s*if \(isWindowsNoDiskWrite\(\)\)/u);
  assert.match(commonSource, /function isLocalQuestionCacheEnabled\(\) \{\s*if \(isWindowsNoDiskWrite\(\)\)/u);
  assert.match(cxSource, /createWindowsManualAnswerGate/u);
  assert.match(cxSource, /matchesWindowsAnswerKey/u);
  assert.match(cxSource, /pendingTokens/u);
  assert.match(cxSource, /common\.settings\.windows-\$\{name\}/u);
  assert.match(cxSource, /'answer-mode'/u);
});
