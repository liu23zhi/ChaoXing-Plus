import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import vm from 'node:vm';
import ts from '@typescript/typescript6';

const source = await readFile('src/projects/cx.ts', 'utf8');
const parsed = ts.createSourceFile('cx.ts', source, ts.ScriptTarget.Latest, true);
const helperNames = new Set([
  'readCurrentCourseAttachments', 'hasPendingCurrentPageJobAttachments', 'getDeferredChapterContext',
  'saveDeferredChapterContext', 'isDeferredChapterContextCurrent',
  'switchDeferredChapterTab', 'getDeferredCourseContext', 'saveDeferredCourseContext',
  'switchDeferredCourseChapter', 'navigateStudyTarget', 'handleCourseDeadlineAction', 'routeDeferredCourse', 'resolveForwardStudyChapter', 'navigateForwardStudyChapter', 'buildVisibleContentRecoverySignature', 'courseStatusIsVisible', 'study'
]);
const declarations = parsed.statements.filter((node) => ts.isFunctionDeclaration(node) && helperNames.has(node.name?.text));
assert.equal(declarations.length, helperNames.size, 'extract the current study implementation and all queue context helpers');
const studyCode = ts.transpileModule(declarations.map((node) => node.getText(parsed).replace(/^export\s+/, '')).join('\n'), {
  compilerOptions: { target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.None }
}).outputText;
const ledgerSource = await readFile('src/projects/cx-deferred-chapters.ts', 'utf8');
const ledgerCode = ts.transpileModule(ledgerSource, {
  compilerOptions: { target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.ESNext }
}).outputText;
const ledger = await import(`data:text/javascript;base64,${Buffer.from(ledgerCode).toString('base64')}`);
const courseSource = await readFile('src/projects/cx-deferred-course.ts', 'utf8');
const courseCode = ts.transpileModule(courseSource, {
  compilerOptions: { target: ts.ScriptTarget.ES2022, module: ts.ModuleKind.ESNext }
}).outputText;
const courseLedger = await import(`data:text/javascript;base64,${Buffer.from(courseCode).toString('base64')}`);
const attribute = 'data-chaoxing-plus-deferred-chapters';
const courseAttribute = 'data-chaoxing-plus-deferred-courses';

function task(jobId, retryResults = [{ finished: true }], extra = {}) {
  return { jobId, retryResults, deferOnFirstPass: true, ...extra };
}

function fixture(tabTasks, options = {}) {
  const shared = {
    tabTasks, activeTab: 0, chapterId: 'chapter-1', courseId: 'course-1', classId: 'class-1',
    attributes: new Map(), events: [], warnings: [], notices: [], diagnostics: [], retryCount: new Map(), normalCount: new Map(),
    runtimeCount: 0, ...options
  };
  if (options.chapters && !options.chapterId) shared.chapterId = options.chapters[0].id;
  const currentChapter = () => shared.chapters?.find((chapter) => chapter.id === shared.chapterId);
  const currentTabTasks = () => currentChapter()?.tabTasks || shared.tabTasks;
  const tabKeys = () => currentTabTasks().map((_, index) => `tab-${index + 1}`);
  const currentTasks = () => currentTabTasks()[shared.activeTab] || [];
  const tabs = () => tabKeys().map((key, index) => ({
    getAttribute(name) { return name === 'id' ? key : null; },
    classList: { contains(name) { return name === 'active' && shared.activeTab === index; } },
    click() {
      if (shared.blockNavigation) return;
      shared.events.push(`switch:${shared.chapters ? `${shared.chapterId}:` : ''}${key}`);
      shared.activeTab = index;
    }
  }));
  const navigateChapter = (chapterId) => {
    shared.navigationClicks = (shared.navigationClicks || 0) + 1;
    if (shared.blockNavigation) return;
    shared.events.push(`chapter:${chapterId}`);
    shared.chapterId = chapterId;
    shared.activeTab = 0;
  };
  const unfinishedCount = (chapter) => chapter.unFinishCount ?? (chapter.complete ? 0
    : chapter.tabTasks.flat().filter((item) => !item.complete).length);
  const chapterInfos = () => shared.chapters.map((chapter) => {
    const element = {
      isConnected: true,
      getClientRects: () => chapter.hidden ? [] : [{}],
      closest(selector) { return chapter.disabled && selector.includes('aria-disabled') ? parentElement : null; },
      getAttribute(name) {
        if (name === 'chapterid') return chapter.id;
        if (name === 'id') return `catalog-${chapter.id}`;
        if (name === 'onclick') return `getTeacherAjax('${shared.courseId}','${shared.classId}','${chapter.id}')`;
        return null;
      },
      click() { navigateChapter(chapter.id); }
    };
    const parentElement = {
      getAttribute(name) { return name === 'id' || name === 'chapterid' ? chapter.id : null; },
      classList: { contains(name) { return name === 'posCatalog_active' && shared.chapterId === chapter.id; } },
      querySelector(selector) {
        if (selector === '.posCatalog_name') return element;
        if (selector === '.jobUnfinishCount') return { value: String(unfinishedCount(chapter)) };
        if (selector === '.icon_Completed') return unfinishedCount(chapter) === 0 ? {} : null;
        return null;
      }
    };
    element.parentElement = parentElement;
    return { chapterId: chapter.id, unFinishCount: unfinishedCount(chapter), element };
  });
  const document = {
    documentElement: {
      getAttribute(name) { return shared.attributes.get(name) ?? null; },
      setAttribute(name, value) { shared.attributes.set(name, value); }
    },
    querySelector(selector) {
      if (selector === '#curCourseId') return shared.noLegacyNavigation ? null : { value: shared.courseId };
      if (selector === '#curClazzId') return shared.noLegacyNavigation ? null : { value: shared.classId };
      if (selector === '#curChapterId') return shared.noLegacyNavigation ? null : { value: shared.chapterId };
      if (shared.chapters) {
        const entries = chapterInfos();
        if (selector === '.posCatalog_active') return entries.find((entry) => entry.chapterId === shared.chapterId)?.element.parentElement;
        if (selector === '.posCatalog_name') return entries[0]?.element;
      }
      return null;
    },
    querySelectorAll(selector) {
      if (!shared.chapters) return [];
      if (selector === '[onclick^="getTeacherAjax"]') return chapterInfos().map((entry) => entry.element);
      if (selector === '.posCatalog_select') return chapterInfos().map((entry) => entry.element.parentElement);
      if (selector === '#prev_tab .prev_ul li' || selector === '.prev_ul li') return tabs();
      return [];
    }
  };
  const unsafeWindow = {};
  Object.defineProperty(unsafeWindow, 'attachments', { get() {
    return currentTasks().filter((item) => !item.attachmentMissing).map((item) => ({
      jobid: item.jobId, property: { _jobid: item.jobId },
      job: item.attachmentJob ?? !item.complete, isPassed: item.attachmentPassed ?? item.complete
    }));
  } });
  const topWindow = {
    document,
    location: { pathname: '/mycourse/studentstudy', href: 'https://example.test/mycourse/studentstudy', reload() { shared.events.push('reload'); } },
    PCount: shared.noLegacyNavigation ? undefined : { next() {
      if (!shared.chapters) { shared.events.push('next-chapter'); return; }
      const index = shared.chapters.findIndex((chapter) => chapter.id === shared.chapterId);
      const next = shared.chapters[index + 1];
      if (next) navigateChapter(next.id);
    } }
  };

  function createRuntime() {
    shared.runtimeCount += 1;
    let context;
    const noop = () => {};
    const chapterKey = () => shared.chapterId;
    const stayKey = () => `${shared.chapterId}:${tabKeys()[shared.activeTab]}`;
    const log = { error: noop, warn: (message) => shared.warnings.push(message), info: noop, log: noop };
    const sandbox = {
      ...ledger, ...courseLedger, topWindow, $gm: { unsafeWindow }, usesBrowserAgreementGate: () => false,
      deferredChaptersAttribute: attribute,
      deferredCoursesAttribute: courseAttribute,
      siblingSubTaskRefreshDelayMs: 0,
      VISIBLE_CONTENT_RECOVERY_STORAGE_KEY: 'recovery',
      clearWorkResultsOnPageLoad: noop,
      waitForTopWindowLoad: async () => {},
      getVisibleContentRecoveryStorage: () => null,
      resumeVisibleContentRecovery: async () => true,
      handleVisibleContentRecovery: () => 'paused',
      getUnfinishedQuestionRetryAttempts: () => shared.retryAttempts ?? 2,
      setTimeout(callback) { callback(); return 1; },
      async sleep(ms) {
        shared.sleepCount = (shared.sleepCount || 0) + 1;
        assert.ok(shared.sleepCount < (shared.chapters ? 600 : 200), 'study must not loop without a finite retry/missing bound');
        await shared.onSleep?.(ms, shared);
      },
      waitForTabAnswerContinue: async () => { await shared.onWaitForAnswerContinue?.(shared); },
      getSiblingSubTaskTabs: tabs,
      triggerSyntheticClick(element) { element.click(); return true; },
      buildChapterCorrelationId: () => 'correlation',
      logDebug(level, label, detail) { shared.diagnostics.push({ level, label, detail: JSON.parse(JSON.stringify(detail)) }); },
      $console: log, $message: { ...log, success: noop },
      $modal: { alert: async () => {}, notice: async () => {} },
      showTopCenterNotice: (message) => shared.notices.push(message), settingsMethods: () => ({}), workResultsMethods: () => ({}),
      shouldCheckSiblingSubTasksForState: (state) => Boolean(shared.chapters) && (state === 'empty' || state === 'finished-job'),
      isVisibleQuestionFallbackState: () => false,
      getCurrentChapterCompletionDiagnostics: () => ({ currentChapterFinished: !shared.chapters || unfinishedCount(currentChapter()) === 0 }),
      getSiblingSubTaskDiagnostics: () => ({ hasSiblingSubTasks: tabs().length > 1 }),
      CXAnalyses: {
        getCurrentChapterKey: chapterKey, getCurrentChapterStayKey: stayKey,
        clearChapterSubTaskProgress: noop,
        getChapterStayState: () => ({ chapterStayKey: stayKey(), returnedToSameChapter: false, repeatCount: 0 }),
        getChapterSubTaskProgress: () => ({ attempts: 0 }),
        isInFinalTab: () => shared.activeTab === tabs().length - 1,
        isStuckInBreakingMode: async () => { shared.breakingChecks = (shared.breakingChecks || 0) + 1; return shared.breakingBlocked || false; },
        isInFinalChapter: () => Boolean(shared.chapters && shared.chapterId === shared.chapters.at(-1).id),
        isFinishedAllChapters: () => Boolean(shared.chapters && shared.chapters.every((chapter) => unfinishedCount(chapter) === 0)),
        getChapterInfos: () => shared.directoryLoading ? [] : shared.chapters ? chapterInfos() : [{
          chapterId: shared.chapterId,
          unFinishCount: 1,
          element: { parentElement: {
            getAttribute(name) { return name === 'id' ? shared.chapterId : null; },
            classList: { contains(name) { return name === 'posCatalog_active'; } },
            querySelector(selector) {
              return selector === '.posCatalog_name'
                ? { click() { shared.events.push('current-chapter'); } }
                : null;
            }
          } }
        }],
        scrollToActiveChapter: noop,
        trySwitchToNextUnvisitedSubTask() {
          if (shared.chapters && shared.activeTab + 1 < tabs().length) {
            tabs()[shared.activeTab + 1].click();
            return { switched: true };
          }
          shared.events.push('legacy-switch');
          return { switched: false };
        }
      },
      findCourseWorkFrame(_owner, id) {
        const work = currentTasks().find((item) => item.jobId === id && !item.invisible);
        if (!work) return undefined;
        return work.frame ??= { contentDocument: { work, querySelectorAll: () => [] } };
      },
      isChapterTestLateSubmissionAllowed: (doc) => doc.work.deadline === 'late',
      isChapterTestExpired: (doc) => doc.work.deadline === 'closed',
      isWindowsManualAnswerMode: () => false,
      isWindowsAutoSubmitEnabled: () => !shared.disableAutoSubmit,
      runtimeStore: { get: (key, fallback) => shared.liveSettings?.[key] ?? fallback },
      allowTikuWork: async () => true,
      scrollToLearningTask(frame) { shared.events.push(`locate:${shared.chapterId}:${tabKeys()[shared.activeTab]}:${frame.contentDocument.work.jobId}`); },
      async attemptVisibleLateSubmission(doc, id, options) {
        if (doc.work.noSubmitButton || !options.isCurrent() || !options.isAllowed() || !options.reserve()) return false;
        shared.events.push(`late-submit:${shared.chapterId}:${tabKeys()[shared.activeTab]}:${id}`);
        if (doc.work.lateSuccess) doc.work.complete = true;
        return Boolean(doc.work.lateSuccess) && !doc.work.lateUnconfirmed;
      },
      searchJob(opts, searchedJobs, retryTarget) {
        const deferred = Object.values(context.getDeferredChapterContext().state.tasks);
        const onPage = currentTasks().filter(item => !item.complete && !item.invisible &&
          (!retryTarget || item.jobId === retryTarget.jobId));
        const observed = {
          confirmedExpiredJobIds: onPage.filter(item => item.deadline === 'closed').map(item => item.jobId),
          lateAllowedJobIds: onPage.filter(item => item.deadline === 'late').map(item => item.jobId)
        };
        const candidate = retryTarget
          ? currentTasks().find((item) => !item.deadline && item.jobId === retryTarget.jobId && !item.invisible)
          : currentTasks().find((item) => !item.deadline && !item.complete && !item.invisible
            && !searchedJobs.some((job) => job.jobId === item.jobId)
            && !deferred.some((entry) => entry.tabKey === tabKeys()[shared.activeTab] && entry.jobId === item.jobId));
        if (!candidate) return { ...observed, visibleContentState: currentChapter()?.visibleContentState || 'finished-job' };
        const key = `${shared.chapters ? `${shared.chapterId}:` : ''}${tabKeys()[shared.activeTab]}:${candidate.jobId}`;
        if (shared.disableAnswers) return { blocked: { jobId: candidate.jobId, reason: 'disabled' }, visibleContentState: 'standard-job' };
        const job = {
          jobId: candidate.jobId, chapterTest: candidate.chapterTest !== false,
          async func(finalAttempt = false) {
            const counts = finalAttempt ? shared.retryCount : shared.normalCount;
            const count = (counts.get(key) || 0) + 1;
            counts.set(key, count);
            shared.events.push(`${finalAttempt ? 'retry' : 'normal'}:${key}`);
            await candidate.onExecute?.(finalAttempt, count, shared);
            let result;
            if (finalAttempt) {
              result = candidate.retryResults[Math.min(count - 1, candidate.retryResults.length - 1)];
            } else {
              result = Object.hasOwn(candidate, 'normalResult') ? candidate.normalResult
                : candidate.deferOnFirstPass ? { finished: false, disposition: 'deferred' } : { finished: true };
            }
            if (result instanceof Error) throw result;
            if (result?.finished && !result.expired) candidate.complete = true;
            return result;
          }
        };
        searchedJobs.push(job);
        return { ...observed, job, visibleContentState: 'standard-job' };
      }
    };
    context = vm.createContext(sandbox);
    vm.runInContext(studyCode, context, { filename: 'cx-study-extracted.js' });
    return context;
  }
  function state(chapterId = shared.chapterId) {
    const saved = JSON.parse(shared.attributes.get(attribute) || '{}');
    return saved[JSON.stringify([shared.courseId, shared.classId, chapterId])];
  }
  function courseState() {
    const saved = JSON.parse(shared.attributes.get(courseAttribute) || '{}');
    return saved[JSON.stringify([shared.courseId, shared.classId])];
  }
  async function run(mode = 'job') {
    await createRuntime().study({ mode, workOptions: { upload: 'submit' }, enableAnswer: !shared.disableAnswers, enableChapterTest: !shared.disableAnswers, backToFirstWhenFinish: shared.backToFirstWhenFinish || false });
  }
  async function settle(maxRuns = 12) {
    for (let index = 0; index < maxRuns; index += 1) {
      await run();
      if (state()?.phase === 'settled') return;
    }
    assert.fail('chapter queue did not settle in the permitted page rebuilds');
  }
  async function settleCourse(mode = 'job', maxRuns = 40) {
    for (let index = 0; index < maxRuns; index += 1) {
      await run(mode);
      if (courseState()?.phase === 'settled') return;
    }
    assert.fail(`course queue did not settle: ${JSON.stringify(shared.events)}`);
  }
  return { shared, get tabs() { return tabs(); }, createRuntime, state, courseState, run, settle, settleCourse };
}

test('next on the final subtask advances to the following chapter without visiting earlier tabs', async () => {
  const f = fixture([], { activeTab: 1, chapters: [
    { id: 'chapter-1', tabTasks: [[task('earlier', [], { deferOnFirstPass: false })], [task('expired')]] },
    { id: 'chapter-2', tabTasks: [[task('later', [], { deferOnFirstPass: false })]] }
  ] });
  await f.run('next');
  assert.equal(f.shared.chapterId, 'chapter-2');
  assert.equal(f.shared.events.some((event) => event === 'switch:chapter-1:tab-1'), false);
  assert.equal(f.shared.retryCount.size, 0);
});

test('next visits the following same-chapter subtask before the next chapter', async () => {
  const f = fixture([], { chapters: [
    { id: 'chapter-1', tabTasks: [[task('expired')], [task('later', [], { deferOnFirstPass: false })]] },
    { id: 'chapter-2', tabTasks: [[]], complete: true }
  ] });
  await f.run('next');
  assert.equal(f.shared.chapterId, 'chapter-1');
  assert.equal(f.shared.activeTab, 1);
});

test('ordinary page that was not ready before any expiry is never recorded as inspected', async () => {
  const f = fixture([], { chapters: [
    { id: 'chapter-1', visibleContentState: 'visible-unmapped', unFinishCount: 1, tabTasks: [[]] },
    { id: 'chapter-2', tabTasks: [[task('expired')]] }
  ] });
  await f.run('job');
  assert.deepEqual(f.state('chapter-1')?.inspectedTabs || [], []);
  f.shared.chapterId = 'chapter-2';
  await f.run('job');
  assert.equal(f.shared.retryCount.size, 0);
  assert.equal(f.shared.chapterId, 'chapter-1');
});

test('a nonchapter task returning void without attachment completion cannot inspect the page or retry expiry', async () => {
  const f = fixture([], { chapters: [
    { id: 'chapter-1', tabTasks: [[task('expired'), task('media', [], {
      deferOnFirstPass: false, chapterTest: false, normalResult: undefined
    })]] },
    { id: 'chapter-2', tabTasks: [[]], complete: true }
  ] });
  await f.run();
  assert.equal(f.shared.normalCount.get('chapter-1:tab-1:media'), 1);
  assert.equal(f.shared.retryCount.size, 0);
  assert.deepEqual(f.state('chapter-1')?.inspectedTabs || [], []);
  assert.equal(f.courseState()?.inspectedChapters?.includes('chapter-1') || false, false);
  const entry = f.shared.diagnostics.find((log) => log.label === '学习页面进入诊断').detail;
  const scan = f.shared.diagnostics.find((log) => log.label === '课程学习扫描结束诊断').detail;
  const blocked = f.shared.diagnostics.find((log) => log.label === '学习跳转阻断诊断').detail;
  const exit = f.shared.diagnostics.find((log) => log.label === '学习流程退出诊断').detail;
  assert.equal(entry.studyRunId, scan.studyRunId);
  assert.equal(entry.studyRunId, blocked.studyRunId);
  assert.equal(entry.studyRunId, exit.studyRunId);
  assert.equal(blocked.reason, 'unresolved-current-page');
  assert.ok(blocked.pendingJobs.some((job) => job.jobId === 'media' && job.attachmentPassed !== true));
  assert.equal(exit.reason, 'unresolved-current-page');
  assert.deepEqual(exit.sourcePosition, entry.sourcePosition);
});

test('a void nonchapter task remains uninspected even before the first expiry was discovered', async () => {
  const f = fixture([], { chapters: [
    { id: 'chapter-1', tabTasks: [[task('media', [], {
      deferOnFirstPass: false, chapterTest: false, normalResult: undefined
    })]] },
    { id: 'chapter-2', tabTasks: [[task('expired')]] }
  ] });
  await f.run();
  assert.deepEqual(f.state('chapter-1')?.inspectedTabs || [], []);
  f.shared.chapterId = 'chapter-2';
  await f.run();
  assert.equal(f.shared.retryCount.size, 0);
  assert.equal(f.shared.chapterId, 'chapter-1');
});

test('isPassed is authoritative when a completed attachment retains a stale job flag', async () => {
  const f = fixture([[task('media', [], {
    chapterTest: false, deferOnFirstPass: false, normalResult: undefined, attachmentJob: true, attachmentPassed: true
  })]]);
  assert.equal(f.createRuntime().hasPendingCurrentPageJobAttachments(), false);
});

test('an unavailable directory cannot start a deferred submission', async () => {
  const f = fixture([[task('expired')]], { directoryLoading: true });
  await f.run();
  assert.equal(f.shared.retryCount.size, 0);
  assert.equal(Object.values(f.state().tasks)[0].attempts, 0);
});

test('disabled deferred jobs pause with no missing visits and resume when enabled', async () => {
  const f = fixture([[task('expired')]]);
  const scope = JSON.stringify(['course-1', 'class-1', 'chapter-1']);
  const initial = ledger.createChapterDeferredState(scope);
  ledger.recordChapterDeferral(initial, 'tab-1', 'expired');
  ledger.markChapterTabInspected(initial, 'tab-1');
  f.shared.attributes.set(attribute, JSON.stringify({ [scope]: initial }));
  f.shared.disableAnswers = true;
  await f.run();
  const entry = Object.values(f.state().tasks)[0];
  assert.equal(entry.attempts, 0);
  assert.equal(entry.missingVisits, 0);
  assert.equal(entry.state, 'deferred');
  assert.equal(entry.pauseReason, 'disabled');
  assert.notEqual(f.courseState().phase, 'settled');
  f.shared.disableAnswers = false;
  await f.settle();
  assert.equal(Object.values(f.state().tasks)[0].state, 'complete');
});

test('failed deferred navigation is bounded and respects breaking-mode guards', async () => {
  const f = fixture([], { blockNavigation: true, chapters: [
    { id: 'chapter-1', tabTasks: [[task('expired')]] },
    { id: 'chapter-2', tabTasks: [[task('ordinary', [], { deferOnFirstPass: false })]] }
  ] });
  for (let i = 0; i < 5; i++) await f.run();
  assert.equal(f.shared.navigationClicks, 3);
  assert.ok(f.shared.breakingChecks > 0);
  assert.equal(f.shared.retryCount.size, 0);
});

test('next also advances same-chapter ordinary subtasks when no task was deferred', async () => {
  const f = fixture([], { chapters: [
    { id: 'chapter-1', tabTasks: [[task('first', [], { deferOnFirstPass: false })], [task('second', [], { deferOnFirstPass: false })]] },
    { id: 'chapter-2', tabTasks: [[]], complete: true }
  ] });
  await f.run('next');
  assert.equal(f.shared.activeTab, 1);
  assert.equal(f.shared.chapterId, 'chapter-1');
});

test('ordinary next clicks the immediate course-directory chapter without private inputs or PCount', async () => {
  const f = fixture([], { noLegacyNavigation: true, chapters: [
    { id: 'chapter-1', complete: true, visibleContentState: 'empty', tabTasks: [[]] },
    { id: 'chapter-2', complete: true, tabTasks: [[]] },
    { id: 'chapter-3', complete: true, tabTasks: [[]] }
  ] });
  await f.run('next');
  assert.equal(f.shared.chapterId, 'chapter-2');
  assert.equal(f.shared.navigationClicks, 1);
  const exit = f.shared.diagnostics.find((item) => item.label === '学习流程退出诊断').detail;
  assert.equal(exit.reason, 'automatic-navigation');
  assert.equal(exit.sourcePosition.chapterId, 'chapter-1');
  assert.equal(exit.currentPosition.chapterId, 'chapter-2');
});

test('ordinary next waits for delayed arrival without clicking twice, and reports a no-op instead of success', async () => {
  for (const shouldReach of [true, false]) {
    let polls = 0;
    const f = fixture([], { noLegacyNavigation: true, blockNavigation: true, chapters: [
      { id: 'chapter-1', complete: true, visibleContentState: 'empty', tabTasks: [[]] },
      { id: 'chapter-2', complete: true, tabTasks: [[]] }
    ], onSleep(_ms, shared) {
      if (shouldReach && shared.navigationClicks === 1 && ++polls === 3) shared.chapterId = 'chapter-2';
    } });
    await f.run('next');
    assert.equal(f.shared.navigationClicks, 1);
    assert.equal(f.shared.chapterId, shouldReach ? 'chapter-2' : 'chapter-1');
    const exit = f.shared.diagnostics.find((item) => item.label === '学习流程退出诊断').detail;
    assert.equal(exit.reason, shouldReach ? 'automatic-navigation' : 'navigation-target-not-reached');
    if (!shouldReach) assert.match(f.shared.notices.at(-1), /未能进入下一章.*手动/);
  }
});

test('ordinary next does not skip the immediate chapter if its directory entry is disabled or hidden', async () => {
  for (const condition of ['disabled', 'hidden']) {
    const f = fixture([], { chapters: [
      { id: 'chapter-1', complete: true, visibleContentState: 'empty', tabTasks: [[]] },
      { id: 'chapter-2', [condition]: true, complete: true, tabTasks: [[]] },
      { id: 'chapter-3', complete: true, tabTasks: [[]] }
    ] });
    await f.run('next');
    assert.equal(f.shared.chapterId, 'chapter-1');
    assert.equal(f.shared.navigationClicks || 0, 0);
    const exit = f.shared.diagnostics.find((item) => item.label === '学习流程退出诊断').detail;
    assert.equal(exit.reason, 'navigation-target-unavailable');
    assert.match(f.shared.notices.at(-1), /下一章.*手动/);
  }
});

test('ordinary next keeps the manual-switch and breaking-mode guards', async () => {
  for (const guard of ['manual', 'breaking']) {
    const f = fixture([], { noLegacyNavigation: true, breakingBlocked: guard === 'breaking', chapters: [
      { id: 'chapter-1', complete: true, visibleContentState: 'empty', tabTasks: [[]] },
      { id: 'chapter-2', complete: true, tabTasks: [[]] },
      { id: 'chapter-3', complete: true, tabTasks: [[]] }
    ], onSleep(ms, shared) {
      if (guard === 'manual' && ms === 5000) shared.chapterId = 'chapter-3';
    } });
    await f.run('next');
    assert.equal(f.shared.navigationClicks || 0, 0);
    const exit = f.shared.diagnostics.find((item) => item.label === '学习流程退出诊断').detail;
    assert.equal(exit.reason, guard === 'manual' ? 'navigation-cancelled-page-changed' : 'navigation-blocked-breaking-mode');
  }
});

test('a newly added ordinary tab invalidates a previously inspected chapter before retry', async () => {
  const early = { id: 'chapter-2', tabTasks: [[task('ordinary', [], { deferOnFirstPass: false })]] };
  let added = false;
  const f = fixture([], { chapters: [
    { id: 'chapter-1', tabTasks: [[task('expired')]] }, early,
    { id: 'chapter-3', tabTasks: [[task('last-normal', [], { deferOnFirstPass: false })]] }
  ], onSleep(ms, shared) {
    if (!added && shared.chapterId === 'chapter-3') {
      added = true;
      early.tabTasks.push([task('late-normal', [], { deferOnFirstPass: false })]);
    }
  } });
  await f.settleCourse();
  const late = f.shared.events.indexOf('normal:chapter-2:tab-2:late-normal');
  assert.ok(late >= 0);
  assert.ok(late < f.shared.events.findIndex((event) => event.startsWith('retry:')));
});

test('the first unfinished deadline wins over the configured return to first chapter', async () => {
  const f = fixture([], { backToFirstWhenFinish: true, chapters: [
    { id: 'chapter-1', complete: true, tabTasks: [[]] },
    { id: 'chapter-2', tabTasks: [[task('expired', [{ terminalExpired: true, expired: true }])]] }
  ], chapterId: 'chapter-2' });
  await f.run();
  assert.equal(f.shared.chapterId, 'chapter-2');
  assert.equal(f.courseState().reviewedExpiredTask.jobId, 'expired');
  const abandoned = Object.values(f.state('chapter-2').tasks)[0];
  assert.equal(abandoned.state, 'abandoned');
  assert.equal(abandoned.attempts, 1);
});

test('deferred completion without an unfinished deadline preserves the configured return to first chapter', async () => {
  const f = fixture([], { backToFirstWhenFinish: true, chapters: [
    { id: 'chapter-1', complete: true, tabTasks: [[]] },
    { id: 'chapter-2', tabTasks: [[task('retryable')]] }
  ], chapterId: 'chapter-2' });
  await f.run();
  assert.equal(f.shared.chapterId, 'chapter-1');
  assert.equal(f.courseState().reviewedExpiredTask, undefined);
});

test('manual navigation during the deferred countdown cancels the stale target', async () => {
  const f = fixture([], { chapters: [
    { id: 'chapter-1', tabTasks: [[task('expired')], []] },
    { id: 'chapter-2', tabTasks: [[task('ordinary', [], { deferOnFirstPass: false })]] }
  ], onSleep(ms, shared) { if (ms === 5000) shared.activeTab = 1; } });
  await f.run();
  assert.equal(f.shared.chapterId, 'chapter-1');
  assert.equal(f.shared.activeTab, 1);
  assert.equal(f.shared.events.some((event) => event.startsWith('chapter:')), false);
});

test('all ordinary jobs across multiple tabs finish before multiple deferred jobs are revisited', async () => {
  const f = fixture([
    [task('expired-a'), task('normal-a', [], { deferOnFirstPass: false }), task('expired-b')],
    [task('normal-b', [], { deferOnFirstPass: false }), task('expired-c')],
    [task('normal-c', [], { deferOnFirstPass: false })]
  ]);
  await f.settle();
  const firstRetry = f.shared.events.findIndex((event) => event.startsWith('retry:'));
  assert.ok(firstRetry > f.shared.events.indexOf('normal:tab-3:normal-c'));
  assert.deepEqual(f.shared.events.filter((event) => event.startsWith('retry:')), [
    'retry:tab-1:expired-a', 'retry:tab-1:expired-b', 'retry:tab-2:expired-c'
  ]);
  assert.equal(Object.values(f.state().tasks).length, 3);
  assert.ok(Object.values(f.state().tasks).every((entry) => entry.state === 'complete' && entry.attempts === 1));
});

test('identical job ids in different tabs keep independent retry budgets', async () => {
  const f = fixture([[task('same', [{}])], [task('same', [{ finished: true }])]]);
  await f.settle();
  const entries = Object.values(f.state().tasks);
  assert.deepEqual(entries.map((entry) => [entry.tabKey, entry.attempts, entry.state]), [
    ['tab-1', 3, 'abandoned'], ['tab-2', 1, 'complete']
  ]);
});

test('deferred ordinary failures stop at the configured total submission count', async () => {
  const f = fixture([[task('failure', [{ finished: false }])]], { retryAttempts: 1 });
  await f.settle();
  await f.run();
  assert.equal(f.shared.retryCount.get('tab-1:failure'), 2);
  assert.equal(Object.values(f.state().tasks)[0].attempts, 2);
  assert.equal(Object.values(f.state().tasks)[0].state, 'abandoned');
});

test('an ordinary submission exception consumes the initial attempt and later exceptions stay bounded', async () => {
  const f = fixture([[task('throwing', [new Error('retry failed')], {
    normalResult: new Error('initial submission failed')
  })]]);
  await f.settle();
  await f.run();
  assert.equal(f.shared.normalCount.get('tab-1:throwing'), 1);
  assert.equal(f.shared.retryCount.get('tab-1:throwing'), 2);
  assert.equal(Object.values(f.state().tasks)[0].attempts, 3);
  assert.equal(Object.values(f.state().tasks)[0].state, 'abandoned');
});

test('a terminal expiry is attempted once and does not reopen after rebuilding study', async () => {
  const f = fixture([[task('terminal', [{ expired: true, terminalExpired: true }]), task('later')]]);
  await f.settle();
  await f.run();
  await f.run();
  assert.equal(f.shared.retryCount.get('tab-1:terminal'), 1);
  assert.equal(f.shared.retryCount.get('tab-1:later'), 1);
  const terminal = Object.values(f.state().tasks).find((entry) => entry.jobId === 'terminal');
  assert.equal(terminal.terminalExpired, true);
  assert.equal(terminal.state, 'abandoned');
});

test('terminal expiry on the first submission is abandoned while other tasks continue', async () => {
  const f = fixture([[task('terminal', [], {
    normalResult: { expired: true, terminalExpired: true }
  }), task('ordinary', [], { deferOnFirstPass: false })]]);
  await f.settle();
  await f.run();
  assert.deepEqual(f.shared.events, ['normal:tab-1:terminal', 'normal:tab-1:ordinary', 'locate:chapter-1:tab-1:terminal']);
  const terminal = Object.values(f.state().tasks)[0];
  assert.equal(terminal.attempts, 1);
  assert.equal(terminal.terminalExpired, true);
  assert.equal(terminal.state, 'abandoned');
});

test('reserved attempts survive navigation away and a fresh study instance', async () => {
  const expiring = task('rebuild', [{}]);
  const f = fixture([[expiring], []]);
  expiring.onExecute = (finalAttempt, count, shared) => {
    if (finalAttempt && count === 1) shared.activeTab = 1;
  };
  await f.run();
  await f.run();
  await f.run();
  assert.equal(f.shared.retryCount.get('tab-1:rebuild'), 1);
  assert.equal(Object.values(f.state().tasks)[0].attempts, 1);
  await f.settle();
  assert.equal(f.shared.retryCount.get('tab-1:rebuild'), 3);
  assert.equal(Object.values(f.state().tasks)[0].attempts, 3);
  assert.equal(Object.values(f.state().tasks)[0].state, 'abandoned');
  assert.ok(f.shared.runtimeCount >= 4);
});

test('overlapping study instances cannot overwrite newer attempt totals with a stale result', async () => {
  let releaseFirst;
  let enteredFirst;
  const firstStarted = new Promise((resolve) => { enteredFirst = resolve; });
  const firstResult = new Promise((resolve) => { releaseFirst = resolve; });
  const f = fixture([[task('concurrent', [{}], {
    onExecute(finalAttempt, count) {
      if (finalAttempt && count === 1) {
        enteredFirst();
        return firstResult;
      }
    }
  })]]);
  const scope = JSON.stringify(['course-1', 'class-1', 'chapter-1']);
  const state = ledger.createChapterDeferredState(scope);
  ledger.recordChapterDeferral(state, 'tab-1', 'concurrent');
  ledger.markChapterTabInspected(state, 'tab-1');
  f.shared.attributes.set(attribute, JSON.stringify({ [scope]: state }));
  const first = f.run();
  await firstStarted;
  await f.run();
  releaseFirst();
  await first;
  assert.equal(f.shared.retryCount.get('tab-1:concurrent'), 3);
  assert.equal(Object.values(f.state().tasks)[0].attempts, 3);
  assert.equal(Object.values(f.state().tasks)[0].state, 'abandoned');
});

test('a stale overlapping result cannot reopen a task after another instance observes terminal expiry', async () => {
  let releaseFirst;
  let enteredFirst;
  const firstStarted = new Promise((resolve) => { enteredFirst = resolve; });
  const firstResult = new Promise((resolve) => { releaseFirst = resolve; });
  const f = fixture([[task('terminal-race', [{}, { expired: true, terminalExpired: true }], {
    onExecute(finalAttempt, count) {
      if (finalAttempt && count === 1) {
        enteredFirst();
        return firstResult;
      }
    }
  })]]);
  const scope = JSON.stringify(['course-1', 'class-1', 'chapter-1']);
  const state = ledger.createChapterDeferredState(scope);
  ledger.recordChapterDeferral(state, 'tab-1', 'terminal-race');
  ledger.markChapterTabInspected(state, 'tab-1');
  f.shared.attributes.set(attribute, JSON.stringify({ [scope]: state }));
  const first = f.run();
  await firstStarted;
  await f.run();
  releaseFirst();
  await first;
  assert.equal(f.shared.retryCount.get('tab-1:terminal-race'), 2);
  assert.equal(Object.values(f.state().tasks)[0].terminalExpired, true);
  assert.equal(Object.values(f.state().tasks)[0].state, 'abandoned');
});

test('manual choice during the ordinary scan immediately pauses later tasks and tab switching', async () => {
  const f = fixture([[task('manual', [], { normalResult: { manual: true } }), task('later')], [task('other-tab')]]);
  await f.run();
  assert.deepEqual(f.shared.events, ['normal:tab-1:manual']);
  assert.equal(f.state(), undefined);
});

test('manual choice during a deferred revisit pauses and rolls back its attempt reservation', async () => {
  const f = fixture([[task('manual', [{ manual: true }]), task('later')]]);
  await f.run();
  assert.deepEqual(f.shared.events, ['normal:tab-1:manual', 'normal:tab-1:later', 'retry:tab-1:manual']);
  const entries = Object.values(f.state().tasks);
  assert.equal(entries[0].attempts, 0);
  assert.equal(entries[0].state, 'deferred');
  assert.equal(f.shared.retryCount.has('tab-1:later'), false);
});

test('manual tab navigation records only the originating task and cancels later execution and switching', async () => {
  const f = fixture([[task('moving', [], {
    onExecute(finalAttempt, count, shared) { shared.activeTab = 1; }
  })], [task('other')]]);
  await f.run();
  assert.deepEqual(f.shared.events, ['normal:tab-1:moving']);
  assert.deepEqual(f.state().inspectedTabs, []);
  assert.deepEqual(Object.values(f.state().tasks).map((entry) => [entry.tabKey, entry.jobId, entry.attempts]), [
    ['tab-1', 'moving', 0]
  ]);
  assert.equal(f.shared.activeTab, 1);
});

test('manual chapter navigation preserves a terminal retry result in its original scope without touching the new chapter', async () => {
  const f = fixture([[task('moving', [{ expired: true, terminalExpired: true }], {
    onExecute(finalAttempt, count, shared) { if (finalAttempt) shared.chapterId = 'chapter-2'; }
  })]]);
  await f.run();
  const saved = JSON.parse(f.shared.attributes.get(attribute));
  assert.equal(f.state(), undefined);
  const previous = saved[JSON.stringify(['course-1', 'class-1', 'chapter-1'])];
  assert.equal(Object.values(previous.tasks)[0].attempts, 1);
  assert.equal(Object.values(previous.tasks)[0].terminalExpired, true);
  assert.equal(Object.values(previous.tasks)[0].state, 'abandoned');
  assert.deepEqual(f.shared.events, ['normal:tab-1:moving', 'retry:tab-1:moving']);
});

test('terminal expiry received after initial submission navigates away is retained only under the original chapter', async () => {
  const f = fixture([[task('initial-terminal', [], {
    normalResult: { expired: true, terminalExpired: true },
    onExecute(finalAttempt, count, shared) { shared.chapterId = 'chapter-2'; }
  }), task('later')]]);
  await f.run();
  assert.equal(f.state(), undefined);
  const saved = JSON.parse(f.shared.attributes.get(attribute));
  const previous = saved[JSON.stringify(['course-1', 'class-1', 'chapter-1'])];
  assert.deepEqual(Object.values(previous.tasks).map((entry) => [entry.jobId, entry.attempts, entry.state, entry.terminalExpired]), [
    ['initial-terminal', 1, 'abandoned', true]
  ]);
  assert.deepEqual(f.shared.events, ['normal:tab-1:initial-terminal']);
  f.shared.chapterId = 'chapter-1';
  await f.run();
  assert.equal(f.shared.normalCount.get('tab-1:initial-terminal'), 1);
  assert.equal(f.shared.retryCount.has('tab-1:initial-terminal'), false);
});

test('temporarily missing deferred jobs have a finite bound without consuming answer attempts', async () => {
  const missing = task('missing');
  const f = fixture([[missing]], { onSleep() { missing.invisible = true; } });
  await f.settle();
  const entry = Object.values(f.state().tasks)[0];
  assert.equal(entry.missingVisits, 3);
  assert.equal(entry.attempts, 0);
  assert.equal(entry.state, 'abandoned');
  assert.equal(f.shared.retryCount.size, 0);
});

test('auto-next guard cancels chapter navigation if the user changes tabs during the countdown', async () => {
  const f = fixture([[task('ordinary', [], { deferOnFirstPass: false })], []], {
    onSleep(ms, shared) { if (ms === 5000) shared.activeTab = 1; }
  });
  await f.run('next');
  assert.equal(f.shared.events.includes('next-chapter'), false);
  assert.ok(f.shared.warnings.some((message) => String(message).includes('自动跳转已取消')));
});

for (const [description, result, expectedState] of [
  ['completed', { finished: true }, 'complete'],
  ['abandoned', { expired: true, terminalExpired: true }, 'abandoned']
]) {
  test(`single-chapter ${description} revisits ignore unrelated legacy directory entries when ending on an earlier tab`, async () => {
    const f = fixture([
      [task('expired', [result])],
      [task('ordinary-2', [], { deferOnFirstPass: false })],
      [task('ordinary-3', [], { deferOnFirstPass: false })]
    ]);
    for (let run = 0; run < 4; run += 1) await f.run('job');
    assert.equal(f.shared.activeTab, 0, 'the revisit ended on the first tab, rather than the final tab');
    assert.equal(Object.values(f.state().tasks)[0].state, expectedState);
    assert.equal(f.courseState().phase, 'settled');
    assert.equal(f.shared.events.filter((event) => event === 'next-unfinished-chapter').length, 0);
    assert.ok(f.shared.events.indexOf('normal:tab-3:ordinary-3') < f.shared.events.indexOf('retry:tab-1:expired'));
  });
}

test('manual tab navigation during the retry interval stops before another task or chapter navigation', async () => {
  const f = fixture([[task('waiting', [{}]), task('later')], []], {
    onSleep(ms, shared) {
      if (ms === 1000 && shared.retryCount.get('tab-1:waiting') === 1) shared.activeTab = 1;
    }
  });
  const scope = JSON.stringify(['course-1', 'class-1', 'chapter-1']);
  const state = ledger.createChapterDeferredState(scope);
  ledger.recordChapterDeferral(state, 'tab-1', 'waiting');
  ledger.recordChapterDeferral(state, 'tab-1', 'later');
  ledger.markChapterTabInspected(state, 'tab-1');
  ledger.markChapterTabInspected(state, 'tab-2');
  f.shared.attributes.set(attribute, JSON.stringify({ [scope]: state }));
  await f.run('next');
  assert.deepEqual(f.shared.events, ['retry:tab-1:waiting']);
  assert.equal(f.shared.activeTab, 1);
  assert.equal(Object.values(f.state().tasks)[0].attempts, 1);
  assert.equal(f.shared.retryCount.has('tab-1:later'), false);
});

test('a retryable-only chapter waits for the next normal chapter before its deferred submission', async () => {
  const f = fixture([], { chapters: [
    { id: 'chapter-1', tabTasks: [[task('expired')]] },
    { id: 'chapter-2', tabTasks: [[task('ordinary', [], { deferOnFirstPass: false })]] },
    { id: 'chapter-3', tabTasks: [[]], complete: true }
  ] });
  await f.run('job');
  assert.equal(f.shared.chapterId, 'chapter-2', 'the first pass must leave the expired task for a later course revisit');
  assert.equal(f.shared.retryCount.size, 0, 'deferring is not an actual submission attempt');
  assert.equal(Object.values(f.state('chapter-1').tasks)[0].attempts, 0);
  await f.settleCourse();
  const ordinary = f.shared.events.indexOf('normal:chapter-2:tab-1:ordinary');
  const revisit = f.shared.events.indexOf('retry:chapter-1:tab-1:expired');
  assert.ok(ordinary >= 0 && revisit > ordinary);
  assert.equal(f.shared.events.includes('chapter:chapter-3'), false, 'completed chapters need no ordinary scan');
  assert.equal(f.shared.retryCount.get('chapter-1:tab-1:expired'), 1);
  assert.equal(Object.values(f.state('chapter-1').tasks)[0].state, 'complete');
});

test('multiple chapters and tabs keep repeated job ids and submission budgets isolated until all normal work finishes', async () => {
  const f = fixture([], { chapters: [
    { id: 'chapter-1', tabTasks: [
      [task('same', [{ finished: false }, { finished: true }])],
      [task('same', [{ finished: false }, { finished: false }, { finished: true }])]
    ] },
    { id: 'chapter-2', tabTasks: [
      [task('same'), task('normal-a', [], { deferOnFirstPass: false })],
      [task('normal-b', [], { deferOnFirstPass: false }), task('same')]
    ] },
    { id: 'chapter-3', tabTasks: [[task('normal-c', [], { deferOnFirstPass: false })]] }
  ] });
  await f.settleCourse();
  const firstRetry = f.shared.events.findIndex((event) => event.startsWith('retry:'));
  for (const expected of ['normal:chapter-2:tab-1:normal-a', 'normal:chapter-2:tab-2:normal-b', 'normal:chapter-3:tab-1:normal-c']) {
    const normalIndex = f.shared.events.indexOf(expected);
    assert.ok(normalIndex >= 0 && normalIndex < firstRetry, `${expected} must finish before the first deferred submission`);
  }
  assert.deepEqual(Object.values(f.state('chapter-1').tasks).map((entry) => [entry.tabKey, entry.jobId, entry.attempts, entry.state]), [
    ['tab-1', 'same', 2, 'complete'], ['tab-2', 'same', 3, 'complete']
  ]);
  assert.deepEqual(Object.values(f.state('chapter-2').tasks).map((entry) => [entry.tabKey, entry.jobId, entry.attempts, entry.state]), [
    ['tab-1', 'same', 1, 'complete'], ['tab-2', 'same', 1, 'complete']
  ]);
  assert.deepEqual([...f.shared.retryCount.entries()], [
    ['chapter-1:tab-1:same', 2], ['chapter-1:tab-2:same', 3],
    ['chapter-2:tab-1:same', 1], ['chapter-2:tab-2:same', 1]
  ]);
});

test('a terminal chapter stays abandoned while later deferred chapters finish in order despite stale unfinished counts', async () => {
  const f = fixture([], { chapters: [
    { id: 'chapter-1', unFinishCount: 1, tabTasks: [[task('terminal', [{ expired: true, terminalExpired: true }])]] },
    { id: 'chapter-2', tabTasks: [[task('later-a')]] },
    { id: 'chapter-3', tabTasks: [[task('later-b'), task('ordinary', [], { deferOnFirstPass: false })]] }
  ] });
  await f.settleCourse();
  assert.deepEqual(f.shared.events.filter((event) => event.startsWith('retry:')), [
    'retry:chapter-1:tab-1:terminal', 'retry:chapter-2:tab-1:later-a', 'retry:chapter-3:tab-1:later-b'
  ]);
  const abandoned = Object.values(f.state('chapter-1').tasks)[0];
  assert.equal(abandoned.terminalExpired, true);
  assert.equal(abandoned.state, 'abandoned');
  assert.equal(abandoned.attempts, 1);
  assert.equal(Object.values(f.state('chapter-2').tasks)[0].state, 'complete');
  assert.equal(Object.values(f.state('chapter-3').tasks)[0].state, 'complete');
  assert.equal(f.shared.events.at(-1), 'locate:chapter-1:tab-1:terminal');
  const countAfterReview = f.shared.events.length;
  await f.run('job');
  await f.run('next');
  assert.equal(f.shared.events.length, countAfterReview,
    'after the single deadline reminder neither the scan nor submission starts again');
  assert.equal(f.shared.retryCount.get('chapter-1:tab-1:terminal'), 1);
});

test('next mode moves forward and pauses at the end when earlier normal chapters remain', async () => {
  const f = fixture([], { chapterId: 'chapter-2', chapters: [
    { id: 'chapter-1', tabTasks: [[task('before', [], { deferOnFirstPass: false })]] },
    { id: 'chapter-2', tabTasks: [[task('expired')]] },
    { id: 'chapter-3', tabTasks: [[task('after', [], { deferOnFirstPass: false })]] }
  ] });
  await f.run('next');
  await f.run('next');
  await f.run('next');
  const after = f.shared.events.indexOf('normal:chapter-3:tab-1:after');
  const before = f.shared.events.indexOf('normal:chapter-1:tab-1:before');
  const retry = f.shared.events.indexOf('retry:chapter-2:tab-1:expired');
  assert.ok(after >= 0);
  assert.equal(before, -1);
  assert.equal(retry, -1);
  assert.deepEqual(f.shared.events.filter((event) => event.startsWith('chapter:')), [
    'chapter:chapter-3'
  ]);
  assert.equal(f.shared.retryCount.size, 0);
});

test('manual mode leaves a deferred chapter pending without automatically navigating to another chapter', async () => {
  const f = fixture([], { chapters: [
    { id: 'chapter-1', tabTasks: [[task('expired')]] },
    { id: 'chapter-2', tabTasks: [[task('ordinary', [], { deferOnFirstPass: false })]] }
  ] });
  await f.run('manually');
  await f.run('manually');
  assert.equal(f.shared.chapterId, 'chapter-1');
  assert.deepEqual(f.shared.events, ['normal:chapter-1:tab-1:expired']);
  assert.equal(f.shared.retryCount.size, 0);
  const pending = Object.values(f.state('chapter-1').tasks)[0];
  assert.equal(pending.state, 'deferred');
  assert.equal(pending.attempts, 0);
  assert.equal(f.state('chapter-2'), undefined);
});

test('an invisible pending ordinary attachment keeps its chapter uninspected and blocks all deferred submissions until recovery', async () => {
  const ordinary = task('ordinary', [], { deferOnFirstPass: false, invisible: true });
  const f = fixture([], { chapters: [
    { id: 'chapter-1', tabTasks: [[task('expired')]] },
    { id: 'chapter-2', tabTasks: [[ordinary]] }
  ] });
  await f.run('job');
  assert.equal(f.shared.chapterId, 'chapter-2');
  await f.run('job');
  assert.deepEqual(f.state('chapter-2')?.inspectedTabs || [], [], 'a pending attachment cannot count as an inspected ordinary tab');
  assert.equal(f.courseState().inspectedChapters.includes('chapter-2'), false);
  assert.equal(f.courseState().phase, 'scan');
  assert.equal(f.shared.chapterId, 'chapter-2');
  assert.equal(f.shared.retryCount.size, 0);
  assert.equal(Object.values(f.state('chapter-1').tasks)[0].attempts, 0);
  ordinary.invisible = false;
  await f.settleCourse();
  const normalIndex = f.shared.events.indexOf('normal:chapter-2:tab-1:ordinary');
  const retryIndex = f.shared.events.indexOf('retry:chapter-1:tab-1:expired');
  assert.ok(normalIndex >= 0 && retryIndex > normalIndex, 'ordinary work must actually finish before a deferred submission starts');
  assert.equal(f.courseState().phase, 'settled');
  assert.equal(f.shared.retryCount.get('chapter-1:tab-1:expired'), 1);
});

test('unmapped visible content without attachments blocks course inspection until its ordinary task becomes runnable', async () => {
  const normalChapter = { id: 'chapter-2', unFinishCount: 1, visibleContentState: 'visible-unmapped', tabTasks: [[]] };
  const f = fixture([], { chapters: [
    { id: 'chapter-1', tabTasks: [[task('expired')]] }, normalChapter
  ] });
  await f.run('job');
  assert.equal(f.shared.chapterId, 'chapter-2');
  await f.run('job');
  assert.deepEqual(f.state('chapter-2')?.inspectedTabs || [], []);
  assert.equal(f.courseState().inspectedChapters.includes('chapter-2'), false);
  assert.equal(f.courseState().phase, 'scan');
  assert.equal(f.shared.chapterId, 'chapter-2');
  assert.equal(f.shared.retryCount.size, 0);
  normalChapter.visibleContentState = 'finished-job';
  normalChapter.tabTasks[0].push(task('ordinary', [], { deferOnFirstPass: false }));
  await f.settleCourse();
  const normalIndex = f.shared.events.indexOf('normal:chapter-2:tab-1:ordinary');
  const retryIndex = f.shared.events.indexOf('retry:chapter-1:tab-1:expired');
  assert.ok(normalIndex >= 0 && retryIndex > normalIndex);
  assert.equal(f.courseState().phase, 'settled');
});

test('manual mode pauses after the current ordinary tab instead of automatically inspecting another tab', async () => {
  const f = fixture([
    [task('expired')],
    [task('ordinary', [], { deferOnFirstPass: false })]
  ]);
  await f.run('manually');
  await f.run('manually');
  assert.equal(f.shared.activeTab, 0);
  assert.deepEqual(f.shared.events, ['normal:tab-1:expired']);
  assert.deepEqual(f.state().inspectedTabs, ['tab-1']);
  assert.equal(f.shared.normalCount.has('tab-2:ordinary'), false);
  assert.equal(f.shared.retryCount.size, 0);
});

test('manual mode waits for user tab navigation when the next final retry belongs to another tab', async () => {
  const f = fixture([[task('earlier')], [task('current')]], { activeTab: 1 });
  const scope = JSON.stringify(['course-1', 'class-1', 'chapter-1']);
  const state = ledger.createChapterDeferredState(scope);
  ledger.recordChapterDeferral(state, 'tab-1', 'earlier');
  ledger.recordChapterDeferral(state, 'tab-2', 'current');
  ledger.markChapterTabInspected(state, 'tab-1');
  ledger.markChapterTabInspected(state, 'tab-2');
  f.shared.attributes.set(attribute, JSON.stringify({ [scope]: state }));
  await f.run('manually');
  assert.equal(f.shared.activeTab, 1);
  assert.deepEqual(f.shared.events, []);
  assert.ok(Object.values(f.state().tasks).every((entry) => entry.state === 'deferred' && entry.attempts === 0));
  f.shared.activeTab = 0;
  await f.run('manually');
  assert.equal(f.shared.activeTab, 0);
  assert.deepEqual(f.shared.events, ['retry:tab-1:earlier']);
  assert.equal(f.shared.retryCount.has('tab-2:current'), false);
  assert.equal(Object.values(f.state().tasks).find((entry) => entry.jobId === 'earlier').state, 'complete');
  f.shared.activeTab = 1;
  await f.run('manually');
  assert.deepEqual(f.shared.events, ['retry:tab-1:earlier', 'retry:tab-2:current']);
  assert.equal(f.state().phase, 'settled');
});


test('deadline round visits permitted late tasks once after ordinary work, then locates the first still unfinished deadline', async () => {
  const closed = task('closed', [], { deadline: 'closed' });
  const lateOk = task('late-ok', [], { deadline: 'late', lateSuccess: true });
  const lateFailed = task('late-failed', [], { deadline: 'late' });
  const f = fixture([], { chapters: [
    { id: 'chapter-1', tabTasks: [
      [closed, task('same-tab', [], { deferOnFirstPass: false })],
      [lateOk, task('same-chapter', [], { deferOnFirstPass: false })]
    ] },
    { id: 'chapter-2', tabTasks: [[lateFailed, task('next-chapter', [], { deferOnFirstPass: false })]] }
  ] });
  await f.settleCourse('next');
  const work = f.shared.events.filter(event => /^(normal|retry|late-submit|locate):/.test(event));
  assert.deepEqual(work, [
    'normal:chapter-1:tab-1:same-tab',
    'normal:chapter-1:tab-2:same-chapter',
    'normal:chapter-2:tab-1:next-chapter',
    'late-submit:chapter-1:tab-2:late-ok',
    'late-submit:chapter-2:tab-1:late-failed',
    'locate:chapter-1:tab-1:closed'
  ]);
  assert.equal(f.courseState().reviewedExpiredTask.jobId, 'closed');
  assert.match(f.shared.notices.at(-1), /已截止.*未完成/);
  await f.run('next');
  assert.equal(f.shared.events.filter(event => event.startsWith('late-submit:')).length, 2);
  assert.equal(f.shared.events.filter(event => event.startsWith('locate:')).length, 1);
});

test('deadline round never submits a closed task, and a different unmatched ordinary attachment still blocks', async () => {
  const f = fixture([], { chapters: [
    { id: 'chapter-1', tabTasks: [[task('closed', [], { deadline: 'closed' }),
      task('unresolved', [], { deferOnFirstPass: false, invisible: true })]] },
    { id: 'chapter-2', tabTasks: [[task('later', [], { deferOnFirstPass: false })]] }
  ] });
  await f.run('next');
  assert.equal(f.shared.chapterId, 'chapter-1');
  assert.equal(f.shared.retryCount.size, 0);
  assert.equal(f.shared.events.some(event => event.startsWith('late-submit:')), false);
  assert.equal(Object.values(f.state().tasks).find(item => item.jobId === 'closed')?.terminalExpired, true);
  assert.match(f.shared.notices.at(-1), /当前页面仍有未处理任务/);
});

test('deadline round does not count a static expiry detected by the worker as a submission attempt', async () => {
  const f = fixture([[task('static-closed', [{ finished: true }], {
    normalResult: { finished: true, expired: true, staticExpired: true }
  })]]);
  await f.settle();
  const [entry] = Object.values(f.state().tasks);
  assert.equal(entry.terminalExpired, true);
  assert.equal(entry.attempts, 0);
  assert.equal(f.shared.retryCount.size, 0);
});


test('deadline round skips unavailable controls without consuming an attempt and still visits the next late task', async () => {
  const f = fixture([[task('no-control', [], { deadline: 'late', noSubmitButton: true }),
    task('available', [], { deadline: 'late', lateSuccess: true })]]);
  await f.settleCourse();
  assert.deepEqual(f.shared.events, ['late-submit:chapter-1:tab-1:available', 'locate:chapter-1:tab-1:no-control']);
  const entries = Object.values(f.state().tasks);
  assert.deepEqual(entries.map(task => [task.jobId, task.lateSubmission, task.state]), [
    ['no-control', 'unavailable', 'abandoned'], ['available', 'attempted', 'complete']
  ]);
});

test('deadline round respects disabled auto-submit even for a task that the site allows to be submitted late', async () => {
  const f = fixture([[task('late', [], { deadline: 'late' })]], { disableAutoSubmit: true });
  await f.settleCourse();
  assert.deepEqual(f.shared.events, ['locate:chapter-1:tab-1:late']);
  assert.equal(Object.values(f.state().tasks)[0].lateSubmission, 'unavailable');
});


test('deadline round does not click if auto-submit is disabled while waiting to reach the legal submit control', async () => {
  const f = fixture([[task('late', [], { deadline: 'late' })]], {
    onSleep(ms, shared) { if (ms === 250) shared.disableAutoSubmit = true; }
  });
  await f.settleCourse();
  assert.deepEqual(f.shared.events, ['locate:chapter-1:tab-1:late']);
  assert.equal(Object.values(f.state().tasks)[0].lateSubmission, 'unavailable');
});

test('deadline round reads a changed upload setting before clicking the legal submit control', async () => {
  const f = fixture([[task('late', [], { deadline: 'late' })]], {
    onSleep(ms, shared) { if (ms === 250) shared.liveSettings = { 'cx.new.study.upload': 'save' }; }
  });
  await f.settleCourse();
  assert.deepEqual(f.shared.events, ['locate:chapter-1:tab-1:late']);
});

test('deadline review excludes earlier tasks whose completion became visible after the attempt', async () => {
  const f = fixture([[task('previously-unconfirmed', [], { deadline: 'late', lateSuccess: true, lateUnconfirmed: true }),
    task('closed', [], { deadline: 'closed' })]]);
  await f.settleCourse();
  assert.deepEqual(f.shared.events, ['late-submit:chapter-1:tab-1:previously-unconfirmed', 'locate:chapter-1:tab-1:closed']);
  const completed = Object.values(f.state().tasks).find(entry => entry.jobId === 'previously-unconfirmed');
  assert.equal(completed.state, 'complete');
  assert.equal(completed.lateSubmission, 'attempted');
});

test('deadline review uses chapter tab order even if the later tab was inspected first', async () => {
  const f = fixture([[task('earliest', [], { deadline: 'closed' })], [task('visited-first', [], { deadline: 'closed' })]], { activeTab: 1 });
  await f.settleCourse();
  assert.deepEqual(f.shared.events.filter(event => event.startsWith('locate:')), ['locate:chapter-1:tab-1:earliest']);
});

test('resuming a deadline round does not start a late submission before newly loaded ordinary work', async () => {
  const f = fixture([[task('late', [], { deadline: 'late' }),
    task('new-ordinary', [], { invisible: true, deferOnFirstPass: false })]]);
  const chapterScope = JSON.stringify(['course-1', 'class-1', 'chapter-1']);
  const prepared = ledger.createChapterDeferredState(chapterScope);
  ledger.recordLateChapterTask(prepared, 'tab-1', 'late');
  ledger.markChapterTabInspected(prepared, 'tab-1');
  f.shared.attributes.set(attribute, JSON.stringify({ [chapterScope]: prepared }));
  const courseScope = JSON.stringify(['course-1', 'class-1']);
  const course = courseLedger.createCourseDeferredState(courseScope);
  course.phase = 'late-submit';
  courseLedger.markCourseChapterInspected(course, 'chapter-1');
  f.shared.attributes.set(courseAttribute, JSON.stringify({ [courseScope]: course }));
  await f.run('next');
  assert.deepEqual(f.shared.events, []);
  assert.equal(Object.values(f.state().tasks)[0].lateSubmission, 'pending');
  assert.match(f.shared.notices.at(-1), /当前页面仍有未处理任务/);
});


test('switching tabs during the post-scan pause cannot reuse the old tab deadline disposition', async () => {
  let switched = false;
  const f = fixture([
    [task('closed', [], { deadline: 'closed' })],
    [task('different-tab', [], { deferOnFirstPass: false, invisible: true })]
  ], {
    onWaitForAnswerContinue(shared) {
      if (!switched && shared.diagnostics.some(log => log.label === '课程学习扫描结束诊断')) {
        switched = true;
        shared.activeTab = 1;
      }
    }
  });
  await f.run('next');
  assert.equal(f.shared.activeTab, 1);
  assert.deepEqual(f.state().inspectedTabs, []);
  assert.deepEqual(f.shared.events, []);
  assert.equal(f.shared.diagnostics.find(log => log.label === '学习流程退出诊断').detail.reason, 'page-changed');
});
