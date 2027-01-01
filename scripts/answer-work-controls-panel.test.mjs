import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { resolve, dirname } from 'node:path';
import { fileURLToPath } from 'node:url';

const scriptsDir = dirname(fileURLToPath(import.meta.url));
const commonPath = resolve(scriptsDir, '..', 'src', 'projects', 'common.ts');

// 源码检出可能是 CRLF，断言只关心代码结构，先统一换行再比较。
async function readCommonSource() {
  return (await readFile(commonPath, 'utf8')).replace(/\r\n/g, '\n');
}

test('common work results panel renders pause continue and retry controls', async () => {
  const source = await readCommonSource();

  assert.equal(source.includes("const pauseButton = createElement('button', { text: isPaused ? '继续答题' : '暂停答题' });"), true);
  assert.equal(source.includes("const retryButton = createElement('button', { text: result.retrying ? '正在重答...' : '重答本题' });"), true);
  assert.equal(source.includes('const previousResult = { ...result };'), true);
  assert.equal(source.includes('patchWorkResult(selectedIndex, { ...previousResult, retrying: false });'), true);
  assert.equal(source.includes('setRuntimeControls(controls: WorkResultsRuntimeControls)'), true);
  assert.equal(source.includes('clearRuntimeControls()'), true);
  assert.equal(source.includes('patchResult(index: number, patch: Partial<SimplifyWorkResult>)'), true);
  assert.equal(source.includes('refresh() {'), true);
});

test('common work results panel uses the shared tone helper for number and question views', async () => {
  const source = await readCommonSource();

  assert.equal(source.includes("const tone = resolveWorkResultTone(result, false);"), true);
  assert.equal(source.includes("if (tone === 'active')"), true);
  assert.equal(source.includes("if (tone === 'manual')"), true);
  assert.equal(source.includes("if (tone === 'danger')"), true);
  assert.equal(source.includes("legend.dataset.cxResultLegend = 'true';"), true);
  assert.equal(source.includes("button.dataset.cxResultTile = 'true';"), true);
  assert.equal(source.includes("button.dataset.cxResultStatus = tone;"), true);
  assert.equal(source.includes("button.dataset.cxResultSelected = isSelected ? 'true' : 'false';"), true);
  assert.equal(source.includes("item.style.borderLeft = index === state.workResults.currentResultIndex ? `4px solid ${panelPinkTheme.primary}` : '4px solid transparent';"), true);
  assert.equal(source.includes('formatWorkResultStatus(result)'), true);
});

test('common preserves work result scroll and retrying state across result refreshes', async () => {
  const source = await readCommonSource();

  assert.equal(source.includes("retrying: item.retrying ?? existing?.retrying ?? false"), true);
  assert.equal(source.includes('retrying: item.retrying ?? false'), false);
  assert.equal(source.includes("list.dataset.workResultsList = 'true';"), true);
  assert.equal(source.includes("const workResultsListScrollTop = panel.body.querySelector<HTMLElement>('[data-work-results-list=\"true\"]')?.scrollTop ?? 0;"), true);
  // 渲染结果仍然要求「整块替换」，但现在是 try/catch 包起来的：
  // 坏数据（旧格式本地存储）曾让 replaceChildren 完全不执行 → 面板永久空白，
  // 所以这里断言的是「有 replaceChildren(render) 或走失败兜底视图」，
  // 而不是固定那一行的字样。
  const replaceIndex = source.indexOf('panel.body.replaceChildren(rendered);');
  assert.notEqual(replaceIndex, -1, '必须整块替换面板内容');
  assert.equal(source.includes('rendered = createWorkResultsPanel();'), true);
  assert.equal(source.includes('panel.body.replaceChildren(createPanelRenderFailureView(renderError));'), true,
    '渲染失败必须有可恢复的兜底视图，不能让面板空白');
  assert.equal(source.includes('panel.root.scrollTop = rootScrollTop;'), true);
  assert.equal(source.includes('panel.body.scrollTop = bodyScrollTop;'), true);
  assert.equal(source.includes('nextWorkResultsList.scrollTop = workResultsListScrollTop;'), true);
});

test('common preserves newer finished retry answers when stale result refreshes arrive', async () => {
  const source = await readCommonSource();

  assert.equal(source.includes('function hasUsableWorkResultAnswer(result: SimplifyWorkResult | undefined)'), true);
  assert.equal(source.includes('function shouldPreserveExistingWorkResult(existing: SimplifyWorkResult | undefined, incoming: SimplifyWorkResult)'), true);
  assert.equal(source.includes('if (existing && shouldPreserveExistingWorkResult(existing, item)) {'), true);
  assert.equal(source.includes('return {'), true);
  assert.equal(source.includes('...existing,'), true);
  assert.equal(source.includes('retrying: item.retrying ?? existing.retrying ?? false'), true);
  assert.equal(source.includes('manual: item.manual ?? existing.manual ?? false'), true);
  assert.equal(source.includes('const existing = state.workResults.results[index];'), true);
});

test('common work options default to submit and expose upload mode toggle in the study panel', async () => {
  const source = await readCommonSource();

  assert.equal(source.includes("upload: 'submit'"), true);
  assert.equal(source.includes('enableExamAutoSubmit: boolean;'), true);
  assert.equal(source.includes('enableDebugLogPanel: boolean;'), true);
  assert.equal(source.includes('enableLocalQuestionCache: boolean;'), true);
  assert.equal(source.includes('enableExamAutoSubmit: false'), true);
  assert.equal(source.includes('enableDebugLogPanel: false'), true);
  assert.equal(source.includes('enableLocalQuestionCache: true'), true);
  assert.equal(source.includes("upload: getStudySettingValue('upload', 'submit')"), true);
  assert.equal(source.includes("enableExamAutoSubmit: getStudySettingValue('enableExamAutoSubmit', stored.enableExamAutoSubmit ?? false)"), true);
  assert.equal(source.includes("enableDebugLogPanel: getStudySettingValue('enableDebugLogPanel', stored.enableDebugLogPanel ?? false)"), true);
  assert.equal(source.includes("enableLocalQuestionCache: getStudySettingValue('enableLocalQuestionCache', stored.enableLocalQuestionCache ?? true)"), true);
  assert.equal(source.includes("const uploadModeField = createConfigField(studyScript, 'upload', {"), true);
  assert.equal(source.includes("label: '完成后动作'"), true);
  assert.equal(source.includes("['submit', '自动提交']"), true);
  assert.equal(source.includes("['save', '自动保存']"), true);
  assert.equal(source.includes("const isCompactChoiceField = key === 'aiFallbackFailureAction' || key === 'upload';"), true);
  assert.equal(source.includes("optionGrid.style.gridTemplateColumns = '1fr';"), true);
  assert.equal(source.includes("const uploadModeField = createElement('label');"), false);
  assert.equal(source.includes("const uploadModeLabel = createElement('span', { text: '完成后动作' });"), false);
  assert.equal(source.includes("const actionModeRow = createElement('div');"), true);
  assert.equal(source.includes("actionModeRow.style.gridTemplateColumns = 'repeat(2, minmax(0, 1fr))';"), true);
  assert.equal(source.includes("actionModeRow.append(aiFallbackFailureActionField, uploadModeField);"), true);
});

test('common exposes exam auto-submit and debug log switches in the panel', async () => {
  const source = await readCommonSource();

  assert.equal(source.includes("label: '考试自动交卷'"), true);
  assert.equal(source.includes("title: '开启后，考试答题完成且完成率满足提交条件时才会自动交卷。默认关闭。'"), true);
  assert.equal(source.includes("enableExamAutoSubmit: {\n      label: '考试自动交卷',\n      attrs: { type: 'checkbox', title: '开启后，考试答题完成且完成率满足提交条件时才会自动交卷。默认关闭。' },\n      defaultValue: false\n    }"), true);
  assert.equal(source.includes("label: '日志窗口'"), true);
  assert.equal(source.includes("title: '开启后在页面右下角显示调试日志窗口。默认关闭。'"), true);
  assert.equal(source.includes("const examAndDebugKeys = ['enableExamAutoSubmit', 'enableDebugLogPanel'];"), true);
  assert.equal(source.includes("createSettingsGroup('考试与诊断', '控制考试自动交卷权限和页面日志窗口。', examAndDebugKeys)"), true);
  assert.equal(source.includes("enableExamAutoSubmit: getStudySettingValue('enableExamAutoSubmit', false)"), true);
  assert.equal(source.includes("enableDebugLogPanel: getStudySettingValue('enableDebugLogPanel', false)"), true);
  assert.equal(source.includes("const examAutoSubmitToggleField = createConfigField(studyScript, 'enableExamAutoSubmit', {"), true);
  assert.equal(source.includes("const debugLogPanelToggleField = createConfigField(studyScript, 'enableDebugLogPanel', {"), true);
  assert.equal(source.includes("const examAndDebugRow = createElement('div');"), true);
  assert.equal(source.includes('examAndDebugRow.append(examAutoSubmitToggleField, debugLogPanelToggleField, localQuestionCacheToggleField);'), true);
  assert.equal(source.includes('answerSettings.append(aiAnswerRow, actionModeRow, examAndDebugRow);'), true);
});

test('common exposes a default-enabled local question cache switch and gates cache reads', async () => {
  const source = await readCommonSource();

  assert.equal(source.includes("label: '本地题库缓存'"), true);
  assert.equal(source.includes("title: '开启后优先使用本地已缓存题目答案。默认开启。'"), true);
  assert.equal(source.includes("const cacheKeys = ['enableLocalQuestionCache'];"), true);
  assert.equal(source.includes("createSettingsGroup('题库缓存', '控制是否优先使用本地缓存命中题目答案。', cacheKeys)"), true);
  assert.equal(source.includes("enableLocalQuestionCache: getStudySettingValue('enableLocalQuestionCache', true)"), true);
  assert.equal(source.includes("const localQuestionCacheToggleField = createConfigField(studyScript, 'enableLocalQuestionCache', {"), true);
  assert.equal(source.includes('examAndDebugRow.append(examAutoSubmitToggleField, debugLogPanelToggleField, localQuestionCacheToggleField);'), true);
  assert.equal(source.includes("function isLocalQuestionCacheEnabled()"), true);
  assert.equal(source.includes("return getStudySettingValue('enableLocalQuestionCache', true);"), true);
  assert.equal(source.includes('if (!isLocalQuestionCacheEnabled()) {'), true);
  assert.equal(source.includes('return provider().then((result) => {'), true);
  assert.equal(source.includes('if (Array.isArray(result)) {'), true);
});

test('common hydrates question caches from another page and invalidates stale in-memory hits', async () => {
  const source = await readCommonSource();

  assert.equal(source.includes('function applyQuestionCaches(value: unknown)'), true);
  assert.equal(source.includes("const sharedQuestionCaches = detail?.[QUESTION_CACHE_KEY];"), true);
  assert.equal(source.includes('if (!nativeCacheMode && applyQuestionCaches(sharedQuestionCaches)) {'), true);
  assert.equal(source.includes('state.apps.localQuestionCaches = value as QuestionCache[];'), true);
  assert.equal(source.includes('answerCache.clear();'), true);
  assert.equal(source.includes('renderAppsPanel();'), true);
  assert.equal(source.includes('renderWorkResultsPanel();'), true);
});

test('common keeps the AI fallback controls in the answer settings group', async () => {
  const source = await readCommonSource();

  assert.equal(source.includes("const aiFallbackToggleField = createConfigField(studyScript, 'enableAIFallbackAnswer', {"), true);
  assert.equal(source.includes("const aiAnswerRow = createElement('div');"), true);
  assert.equal(source.includes("aiAnswerRow.style.gridTemplateColumns = 'repeat(2, minmax(0, 1fr))';"), true);
  assert.equal(source.includes('aiAnswerRow.append(answerToggleField, aiFallbackToggleField);'), true);
  assert.equal(source.includes("const aiFallbackFailureActionField = createConfigField(studyScript, 'aiFallbackFailureAction', {"), true);
  assert.equal(source.includes("label: 'AI 兜底失败后行为'"), true);
  assert.equal(source.includes("['pause', '停留当前页']"), true);
  assert.equal(source.includes("['skip', '继续后续流程']"), true);
  assert.equal(source.includes("const isCompactChoiceField = key === 'aiFallbackFailureAction' || key === 'upload';"), true);
  assert.equal(source.includes("optionGrid.style.gridTemplateColumns = '1fr';"), true);
  assert.equal(source.includes('answerSettings.append(aiAnswerRow, actionModeRow, examAndDebugRow);'), true);
  assert.equal(source.includes("const taskKeys = [\n    'enableMedia',\n    'enablePPT',\n    'enableChapterTest',\n    'enableRandomFallbackAnswer',\n    'enableAIFallbackAnswer'"), false);
  assert.equal(source.includes("const taskKeys = [\n    'enableMedia',\n    'enablePPT',\n    'enableChapterTest',\n    'enableRandomFallbackAnswer',\n    'aiFallbackFailureAction'"), false);
});

test('common study panel exposes random fallback and ai fallback controls', async () => {
  const source = await readCommonSource();

  assert.equal(source.includes('enableRandomFallbackAnswer'), true);
  assert.equal(source.includes("label: '无答案时随机作答'"), true);
  assert.equal(source.includes("defaultValue: false"), true);
  assert.equal(source.includes('enableAIFallbackAnswer'), true);
  assert.equal(source.includes("label: 'AI 兜底搜题'"), true);
  assert.equal(source.includes('aiFallbackFailureAction'), true);
  assert.equal(source.includes("label: 'AI 兜底失败后行为'"), true);
});

test('AI fallback defaults on while the new study setting remains authoritative', async () => {
  const source = await readCommonSource();
  assert.match(source, /enableAIFallbackAnswer: getStudySettingValue\('enableAIFallbackAnswer', true\)/);
  assert.doesNotMatch(source, /enableAIFallbackAnswer: getStudySettingValue\('enableAIFallbackAnswer', stored\.enableAIFallbackAnswer/);
  assert.match(source, /enableAIFallbackAnswer: \{[\s\S]*?defaultValue: true/);
});

test('common watches shared config attributes so the floating panel updates live across pages', async () => {
  const source = await readCommonSource();

  assert.equal(source.includes("const SHARED_STORE_ATTRIBUTE_PREFIX = 'data-chaoxing-plus-shared-';"), true);
  assert.equal(source.includes('const lastSharedAttributeValues = new Map<string, string | null>();'), true);
  assert.equal(source.includes('function getSharedStoreAttributeName(key: string)'), true);
  assert.equal(source.includes('new MutationObserver((mutations) => {'), true);
  assert.equal(source.includes('for (const { attributeName, target } of mutations) {'), true);
  assert.equal(source.includes('target instanceof Element ? target.getAttribute(attributeName) : null;'), true);
  assert.equal(source.includes('if (lastSharedAttributeValues.get(attributeName) === currentValue) {'), true);
  assert.equal(source.includes('lastSharedAttributeValues.set(attributeName, currentValue);'), true);
  assert.equal(source.includes('if (shouldRefreshPanel) {'), true);
  assert.equal(source.includes('renderWorkResultsPanel();'), true);
});

test('common ignores panel-authored shared config mutations so focused inputs are not rebuilt', async () => {
  const source = await readCommonSource();

  assert.equal(source.includes('function setRuntimeStoreValueFromPanel<T>(key: string, value: T)'), true);
  assert.equal(source.includes('function serializeSharedStoreValue(value: unknown): string | undefined'), true);
  assert.equal(source.includes('function shouldRefreshPanelForSharedValues(values: Record<string, unknown>)'), true);
  assert.equal(source.includes('lastSharedAttributeValues.set(getSharedStoreAttributeName(key), serialized);'), true);
  assert.equal(source.includes('setRuntimeStoreValueFromPanel(TIKU_ADAPTER_BASEURL_KEY, config.baseurl);'), true);
  assert.equal(source.includes('setRuntimeStoreValueFromPanel(TIKU_ADAPTER_KEY_KEY, config.key);'), true);
  // Editing invalidates an inline test result; it must not save or rebuild the panel.
  assert.match(source, /keyInput\.oninput = clearTestResult;/);
  const clearTestResult = source.match(/const clearTestResult = \(\) => \{([\s\S]*?)\n  \};/);
  assert.ok(clearTestResult);
  assert.doesNotMatch(clearTestResult[1], /setRuntimeStoreValueFromPanel|runtimeStore\.|renderWorkResultsPanel/);
  assert.equal(source.includes("keyInput.addEventListener('input'"), false);
  assert.equal(source.includes('setStudySettingValue(script, key, value, { render: false });'), true);
  assert.equal(source.includes('syncVolumeUi?.(Math.round(Number(value) * 100));'), true);
  assert.equal(source.includes('let shouldRefreshWorkResultsPanel = !detail || shouldRefreshPanelForSharedValues(detail);'), true);
});

test('common shares all study settings across domains and warns for playback rate at or above 2x', async () => {
  const source = await readCommonSource();

  assert.equal(source.includes("const SHARED_STUDY_SETTINGS_PREFIX = 'cx.new.study.';"), true);
  assert.equal(source.includes('function isSharedStudySettingKey(key: string) {'), true);
  assert.equal(source.includes('return key.startsWith(SHARED_STUDY_SETTINGS_PREFIX);'), true);
  assert.equal(source.includes('function syncStudySettingCrossDomain(key: string, value: unknown) {'), true);
  assert.equal(source.includes('if (isSharedStudySettingKey(storageKey)) {'), true);
  assert.equal(source.includes('syncStudySettingCrossDomain(storageKey, nextValue);'), true);
  assert.match(source, /if \(key === 'playbackRate' && options\.warn !== false\) \{\s+void maybeWarnHighPlaybackRate\(script, value\);\s+\}/);
  assert.equal(source.includes('const highPlaybackRateWarningState = createHighPlaybackRateWarningState();'), true);
  assert.equal(source.includes('void warnOnHighPlaybackRate(highPlaybackRateWarningState, value, {'), true);
  assert.equal(source.includes('confirm: (prompt) => $modal.confirm(prompt),'), true);
  assert.equal(source.includes("restorePlaybackRate: (rate) => setStudySettingValueInternal(script, 'playbackRate', rate, { warn: false })"), true);
  assert.equal(source.includes('hasWarnedHighPlaybackRateInCurrentPage'), false);
});

