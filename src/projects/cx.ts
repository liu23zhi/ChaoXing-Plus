import md5 from 'md5';
import { Font } from '@fredli74/typr';
import {
  createDefaultQuestionResolver,
  DEFAULT_WORKER_THREAD_COUNT,
  AnswerWrapperHandlerConfig,
  defaultAnswerWrapperHandler,
  domSearch,
  domSearchAll,
  OCSWorker,
  request,
  type QuestionTypes,
  type RawElements,
  type SearchInformation,
  type QuestionEvidence,
  type SimplifyWorkResult
} from '../core/index.js';
import { Project, $gm, runtimeStore } from '../runtime/index.js';
import { $message, $modal } from '../runtime/message.js';
import { sleep } from '../runtime/dom.js';
import { readOrdinaryCourseAttachments } from '../runtime/ordinary-course-attachments.js';
import { AGREEMENT_REQUIRED_MESSAGE, AgreementRequiredError, hasTikuAgreement, usesBrowserAgreementGate } from '../runtime/agreement-gate.js';
import { isBrowserExamPreviewPath } from '../extension-exam-preview.js';
import {
  classifySearchFailureReason,
  isWinHostDebugMode,
  reportBrowserExamDiagnostic,
  reportSearchDiagnostic
} from '../runtime/browser-exam-diagnostics.js';
import { requestExamPreviewConfirmation } from '../runtime/browser-exam-preview.js';
import { usesOrdinaryDeviceAdmission } from '../runtime/device-identity.js';
import { commonWork, enableCopy, playMedia } from '../utils/index.js';
import { playbackRate, volume } from '../utils/configs.js';
import { waitForElement, waitForMedia } from '../utils/study.js';
import {
  answerWrapperEmptyWarning,
  extractExplicitCorrectAnswerEvidence,
  extractQuestionImageEvidence,
  extractQuestionOptionTexts,
  inferQuestionTypeFromOptionElements,
  optimizationElementWithImage,
  removeRedundantWords,
  simplifyWorkResult,
  splitAnswer
} from '../utils/work.js';
import { $console } from './background.js';
import {
  collectSecretFontEvidence,
  describeSecretFontRestorability,
  evaluateSecretFontRestorability
} from './cx-secret-font.js';
import {
  collectTikuAdapterWarnings,
  resetTikuAdapterBalanceGuard,
  requestTikuAdapterAIFallback,
  requestTikuAdapterAnswerEvidence,
  resolveTikuAdapterQuestionType,
  resolveTikuAdapterBaseUrl,
  TIKU_ADAPTER_AI_FALLBACK_WORKER_TIMEOUT_SECONDS
} from './tiku-adapter-config.js';
import {
  CommonProject,
  getStoredTikuAdapterConfig,
  maybeShowIncidentAnnouncements,
  type CommonWorkOptions
} from './common.js';
import { resolveStudyAutomationFlags } from './study-panel-state.js';
import { resolveManualAnswerState } from './cx-manual-state.js';
import {
  clearManualEditedRoot,
  clearManualEditedRoots,
  observeManualAnswerChanges
} from './cx-manual-state.js';
import { resetCxQuestionAnswers } from './cx-answer-reset.js';
import { createQuestionImageSession, imageOptionTexts } from './question-image-session.js';
import { createCxAnswerRunScope } from './cx-answer-run-scope.js';
import { observeChapterSubmission } from './cx-chapter-submission.js';
import { dismissChapterSubmissionDialog, submitChapterSubmissionConfirmation } from './cx-chapter-dialog.js';
import { createChapterConfirmationSession } from './cx-chapter-confirmation.js';
import { attemptVisibleLateSubmission } from './cx-late-review-ui.js';
import { initializeCourseSession, type CourseSession } from './cx-course-session.js';
import { getTabAnswerPauseController } from './tab-answer-pause.js';
import {
  readChapterDeferredState,
  recordChapterDeferral,
  recordExpiredChapterTask,
  recordLateChapterTask,
  reserveLateChapterSubmission,
  markLateChapterSubmissionResult,
  markLateChapterSubmissionUnavailable,
  markChapterTabInspected,
  getNextUninspectedChapterTab,
  chooseNextDeferredChapterTask,
  markDeferredChapterAttempt,
  markDeferredChapterResult,
  markDeferredChapterMissing,
  type ChapterDeferredState,
  type DeferredChapterTask
} from './cx-deferred-chapters.js';
import {
  readCourseDeferredState,
  markCourseChapterInspected,
  chooseCourseDeferredAction,
  markCourseExpiredTaskReviewed,
  type CourseDeferredAction,
  type CourseDeferredState,
  type CourseChapterMetadata
} from './cx-deferred-course.js';
import { retryUnfinishedResultsInOrder } from '../core/worker/unfinished-retry.js';
import { createSearchRequestDeduplicator, hasInsufficientBalanceError, hasAccessTokenQuotaError, shouldSkipCacheForAutomaticRetry, shouldSkipCacheForManualRetry, type RetryFailureSnapshot } from './cx-retry-cache.js';
import {
  handleVisibleContentRecovery,
  inspectVideoLoadState,
  isVideoLoadFailure,
  resumeVisibleContentRecovery,
  shouldWaitAfterVideoRouteSwitch,
  trySwitchVideoRoute,
  VISIBLE_CONTENT_RECOVERY_STORAGE_KEY,
  VIDEO_ROUTE_SWITCH_GRACE_MS
} from './cx-recovery.js';

let topWindow: Window = window.top ?? window;

function isWindowsHostRuntime() {
  try {
    return Boolean((window as unknown as { __CX_WIN_HOST__?: unknown }).__CX_WIN_HOST__);
  } catch {
    return false;
  }
}

function getWindowsRuntimeSetting<T>(name: string, fallback: T): T {
  return isWindowsHostRuntime()
    ? runtimeStore.get(`common.settings.windows-${name}`, fallback)
    : fallback;
}

type WindowsAnswerShortcut = {
  key: string;
  ctrl: boolean;
  alt: boolean;
  shift: boolean;
  meta: boolean;
};

function normalizeWindowsAnswerKey(value: unknown): WindowsAnswerShortcut {
  const parts = String(value || 'F8')
    .split('+')
    .map((part) => part.trim().toLowerCase())
    .filter(Boolean);
  const aliases: Record<string, keyof Pick<WindowsAnswerShortcut, 'ctrl' | 'alt' | 'shift' | 'meta'>> = {
    ctrl: 'ctrl',
    control: 'ctrl',
    alt: 'alt',
    shift: 'shift',
    meta: 'meta',
    win: 'meta',
    windows: 'meta',
    command: 'meta'
  };
  const shortcut: WindowsAnswerShortcut = {
    key: 'F8',
    ctrl: false,
    alt: false,
    shift: false,
    meta: false
  };
  const keyAliases: Record<string, string> = {
    space: ' ',
    esc: 'escape',
    up: 'arrowup',
    down: 'arrowdown',
    left: 'arrowleft',
    right: 'arrowright'
  };
  parts.forEach((part) => {
    const modifier = aliases[part];
    if (modifier) {
      shortcut[modifier] = true;
      return;
    }
    shortcut.key = keyAliases[part] || part;
  });
  return shortcut;
}

function matchesWindowsAnswerKey(event: KeyboardEvent, configuredKey: unknown) {
  if (event.repeat) return false;
  const shortcut = normalizeWindowsAnswerKey(configuredKey);
  const digit = /^Digit([0-9])$/.exec(event.code || '');
  const eventKey = digit ? digit[1] : String(event.key || '').toLowerCase();
  return eventKey === shortcut.key
    && event.ctrlKey === shortcut.ctrl
    && event.altKey === shortcut.alt
    && event.shiftKey === shortcut.shift
    && event.metaKey === shortcut.meta;
}

function formatWindowsAnswerKey(value: unknown) {
  return String(value || 'F8').split('+').map((part) => part.trim()).filter(Boolean).join('+');
}

function isWindowsManualAnswerMode() {
  return isWindowsHostRuntime() && getWindowsRuntimeSetting<'manual' | 'auto'>('answer-mode', 'auto') === 'manual';
}

// 键盘事件不跨文档冒泡：焦点可能在顶层文档，而答题流程挂在 iframe（或相反）。
// 把同源可访问的顶层/父级/子 frame 文档一起纳入监听，按一次键在任何一处都能放行。
function collectWindowsAnswerDocuments(seeds: Document[]) {
  const documents: Document[] = [];
  const queue: Document[] = [];
  const add = (target: Document | null | undefined) => {
    if (!target || documents.includes(target)) return;
    documents.push(target);
    queue.push(target);
  };
  seeds.forEach(add);
  while (queue.length) {
    const target = queue.shift() as Document;
    try { add(target.defaultView?.top?.document); } catch { /* cross-origin */ }
    try { add(target.defaultView?.parent?.document); } catch { /* cross-origin */ }
    let frames: HTMLIFrameElement[] = [];
    try {
      frames = Array.from(target.querySelectorAll('iframe, frame')) as HTMLIFrameElement[];
    } catch {
      frames = [];
    }
    frames.forEach((frame) => {
      try { add(frame.contentDocument); } catch { /* cross-origin */ }
    });
  }
  return documents;
}

function configuredWindowsManualAnswerCount() {
  const value: unknown = getWindowsRuntimeSetting('manual-answer-count', undefined);
  return typeof value === 'number' && Number.isSafeInteger(value) && value >= 1 ? value : undefined;
}

function createWindowsManualAnswerGate(targetDocuments: Document[], hasActiveAnswers = () => false) {
  if (!isWindowsManualAnswerMode()) return undefined;

  const configuredKey = getWindowsRuntimeSetting('answer-key', 'F8');
  const keyLabel = formatWindowsAnswerKey(configuredKey);
  const rawThreadCount = Number.parseInt(String(getWindowsRuntimeSetting('answer-threads', 4)), 10);
  const triggerCount = configuredWindowsManualAnswerCount() ?? (Number.isFinite(rawThreadCount)
    ? Math.max(1, Math.min(DEFAULT_WORKER_THREAD_COUNT, rawThreadCount))
    : DEFAULT_WORKER_THREAD_COUNT);
  const waiters: Array<{ owner?: object; permit: () => void; cancel: () => void }> = [];
  let pendingTokens = 0;
  let pendingOwner: object | undefined;
  let closed = false;
  const documents = collectWindowsAnswerDocuments(targetDocuments);
  const handledKeydowns = new WeakSet<KeyboardEvent>();
  const onKeyDown = (event: KeyboardEvent) => {
    if (!matchesWindowsAnswerKey(event, configuredKey)) return;
    // The same keydown can reach us directly and as relays to a parent or top frame.
    const original = (event as KeyboardEvent & { __cxWinOriginalKeydown?: KeyboardEvent }).__cxWinOriginalKeydown ?? event;
    if (handledKeydowns.has(original)) return;
    handledKeydowns.add(original);
    event.preventDefault();
    event.stopPropagation();
    // An accepted key is one batch. Ignore taps until its last question
    // has been applied, rather than accumulating permits for future work.
    if (hasActiveAnswers() || pendingTokens > 0 || waiters.length === 0) return;
    const count = Math.min(triggerCount, waiters.length);
    pendingOwner = waiters[0].owner;
    pendingTokens = triggerCount - count;
    for (let index = 0; index < count; index += 1) {
      waiters.shift()?.permit();
    }
    showTopCenterNotice(`已触发 ${count} 道题；完成后按 ${keyLabel} 可再次答题。`, { duration: 1800 });
  };

  documents.forEach((targetDocument) => targetDocument.addEventListener('keydown', onKeyDown, true));
  showTopCenterNotice(`手动答题已就绪，按 ${keyLabel} 触发 ${triggerCount} 道题。`, { duration: 0 });

  return {
    takePendingTokens(owner: object) {
      if (pendingOwner !== owner) return 0;
      const tokens = pendingTokens;
      pendingTokens = 0;
      pendingOwner = undefined;
      return tokens;
    },
    cancelOwner(owner: object) {
      for (const waiter of waiters.slice()) {
        if (waiter.owner === owner) waiter.cancel();
      }
    },
    wait(signal?: AbortSignal, permit?: { owner: object; start: () => void }) {
      return new Promise<void>((resolve, reject) => {
        if (closed || signal?.aborted) {
          reject(new Error('手动答题等待已取消。'));
          return;
        }
        if (pendingTokens > 0 && pendingOwner === permit?.owner) {
          pendingTokens -= 1;
          permit?.start();
          resolve();
          return;
        }
        const remove = () => {
          const index = waiters.indexOf(waiter);
          if (index !== -1) waiters.splice(index, 1);
          signal?.removeEventListener('abort', waiter.cancel);
        };
        const waiter = {
          owner: permit?.owner,
          permit() { remove(); permit?.start(); resolve(); },
          cancel() { remove(); reject(new Error('手动答题等待已取消。')); }
        };
        waiters.push(waiter);
        signal?.addEventListener('abort', waiter.cancel, { once: true });
      });
    },
    close() {
      closed = true;
      pendingTokens = 0;
      pendingOwner = undefined;
      while (waiters.length) waiters[0].cancel();
      documents.forEach((targetDocument) => targetDocument.removeEventListener('keydown', onKeyDown, true));
      clearTopCenterNotice();
    }
  };
}

function createWindowsManualAnswerGateController(targetDocuments: Document[]) {
  let gate: ReturnType<typeof createWindowsManualAnswerGate>;
  const owners = new Set<object>();
  const activeAnswers = new Map<object, object>();
  return <E extends RawElements>(worker: OCSWorker<E>) => {
    if (!isWindowsManualAnswerMode()) return worker;
    const groupSize = configuredWindowsManualAnswerCount();
    if (groupSize !== undefined) {
      worker.opts.thread = Math.min(DEFAULT_WORKER_THREAD_COUNT, groupSize);
      worker.opts.requestGroupSize = groupSize;
    }
    const owner = {};
    let carriedTokens = 0;
    const release = (reason: 'done' | 'settled' | 'close') => {
      if (reason === 'close') carriedTokens = 0;
      if (!owners.delete(owner)) return;
      for (const [ctx, ownerOfAnswer] of activeAnswers) {
        if (ownerOfAnswer === owner) activeAnswers.delete(ctx);
      }
      const remaining = gate?.takePendingTokens(owner) ?? 0;
      // Only a successful page of the same worker carries its unused batch.
      carriedTokens = reason === 'done' && !worker.isClose ? carriedTokens + remaining : 0;
      gate?.cancelOwner(owner);
      if (owners.size === 0) {
        gate?.close();
        gate = undefined;
      }
    };
    worker.on('start', () => {
      if (!worker.isClose) owners.add(owner);
    });
    worker.on('done', () => release('done'));
    worker.on('settled', () => release('settled'));
    worker.on('close', () => release('close'));
    const publishResult = worker.opts.onResultsUpdate;
    worker.opts.onResultsUpdate = async (result, index, results) => {
      // The object is also reused for search progress, so snapshot whether
      // this callback is the one that follows application of the answer.
      const resolvedContext = result.resolved ? result.ctx : undefined;
      try {
        await publishResult?.call(worker.opts, result, index, results);
      } finally {
        if (resolvedContext && activeAnswers.get(resolvedContext) === owner) activeAnswers.delete(resolvedContext);
      }
    };
    worker.opts.beforeSearch = (ctx, signal) => {
      if (!owners.has(owner) || worker.isClose || signal.aborted) {
        throw new Error('手动答题等待已取消。');
      }
      const start = () => { activeAnswers.set(ctx, owner); };
      if (carriedTokens > 0) {
        carriedTokens -= 1;
        start();
        return;
      }
      // Concurrent workers share one listener, but leftover permits belong
      // to the owner of the batch and cannot be preloaded into another retry.
      if (!gate) gate = createWindowsManualAnswerGate(targetDocuments, () => activeAnswers.size > 0);
      return gate?.wait(signal, { owner, start });
    };
    return worker;
  };
}

try {
  const unsafeTop = topWindow as Window & Record<string, any>;
  unsafeTop.typrMapping = unsafeTop.typrMapping || undefined;
  unsafeTop.jobs = unsafeTop.jobs || [];
  unsafeTop.currentMedia = unsafeTop.currentMedia || undefined;
} catch {
  // ignore cross-origin init failures
}

const state = {
  study: {
    videojs: undefined as HTMLElement | undefined,
    hacked: false,
    answererWrapperUnsetMessage: undefined as unknown,
    playbackRateWarningListenerId: 0
  }
};

const TOP_CENTER_NOTICE_ID = 'cx-plus-top-center-notice';

function getVisibleContentRecoveryStorage(): Storage | undefined {
  if (getWindowsRuntimeSetting<boolean>('no-disk-write', false)) return undefined;
  try {
    return topWindow.sessionStorage;
  } catch {
    try {
      return topWindow.localStorage;
    } catch {
      return undefined;
    }
  }
}

async function waitForTopWindowLoad() {
  try {
    if (topWindow.document.readyState === 'complete') {
      return;
    }
    await new Promise<void>((resolve) => {
      topWindow.addEventListener('load', () => resolve(), { once: true });
    });
  } catch {
    // Continue in restricted frames where the top window cannot be inspected.
  }
}
AnswerWrapperHandlerConfig.timeout_seconds = Math.max(
  AnswerWrapperHandlerConfig.timeout_seconds ?? 60,
  TIKU_ADAPTER_AI_FALLBACK_WORKER_TIMEOUT_SECONDS
);

function topCenterNoticeDocument() {
  try { return (window.top ?? window).document; } catch { /* Try the local course frame. */ }
  try { return topWindow.document; } catch { return document; }
}

function clearTopCenterNotice() {
  topCenterNoticeDocument().getElementById(TOP_CENTER_NOTICE_ID)?.remove();
}

function showTopCenterNotice(
  content: string,
  options: { duration?: number; tone?: 'info' | 'success' | 'warning' | 'error' } = {}
) {
  const duration = options.duration ?? 5000;
  const tone = options.tone ?? 'info';

  const targetDocument = topCenterNoticeDocument();
  targetDocument.getElementById(TOP_CENTER_NOTICE_ID)?.remove();
  if (getWindowsRuntimeSetting<boolean>('panel-enabled', true) === false) return;

  const overlay = targetDocument.createElement('div');
  overlay.id = TOP_CENTER_NOTICE_ID;
  overlay.style.position = 'fixed';
  overlay.style.left = '0';
  overlay.style.top = '0';
  overlay.style.width = '100vw';
  overlay.style.height = '100vh';
  // 顶部提示也要低于弹窗，避免盖住「当前倍速…」「题库配置已保存。」等弹窗。
  overlay.style.zIndex = '2147483646';
  overlay.style.display = 'flex';
  overlay.style.alignItems = 'center';
  overlay.style.justifyContent = 'center';
  overlay.style.pointerEvents = 'none';
  overlay.style.padding = '24px';
  overlay.style.boxSizing = 'border-box';

  const card = targetDocument.createElement('div');
  card.textContent = content;
  card.style.maxWidth = 'min(560px, calc(100vw - 48px))';
  card.style.padding = '18px 24px';
  card.style.borderRadius = '14px';
  card.style.background = 'rgba(255,255,255,0.98)';
  card.style.boxShadow = '0 8px 24px rgba(0,0,0,0.12)';
  card.style.border = '1px solid rgba(0,0,0,0.08)';
  card.style.fontSize = '18px';
  card.style.lineHeight = '1.6';
  card.style.fontWeight = '600';
  card.style.textAlign = 'center';
  card.style.wordBreak = 'break-word';
  card.style.color =
    tone === 'success' ? '#135200' : tone === 'warning' ? '#8a5a00' : tone === 'error' ? '#a61d24' : '#1f1f1f';

  overlay.append(card);
  (targetDocument.body || targetDocument.documentElement).appendChild(overlay);

  if (duration > 0) {
    targetDocument.defaultView?.setTimeout(() => {
      overlay.remove();
    }, duration);
  }
}

function scrollToLearningTask(taskFrame: HTMLIFrameElement) {
  try {
    const iframe = topWindow.document.querySelector<HTMLIFrameElement>('#iframe');
    const taskCard = taskFrame.closest<HTMLElement>('.ans-attach-ct');
    taskCard?.scrollIntoView({ behavior: 'smooth', block: 'center' });
    iframe?.scrollIntoView({ behavior: 'smooth', block: 'start' });
  } catch {
    taskFrame.scrollIntoView({ behavior: 'smooth', block: 'center' });
  }
}

function triggerSyntheticClick(element: HTMLElement | null | undefined): boolean {
  if (!element) {
    return false;
  }

  const sharedEventInit = {
    bubbles: true,
    cancelable: true,
    view: element.ownerDocument?.defaultView ?? window
  };

  element.dispatchEvent(new MouseEvent('mousedown', sharedEventInit));
  element.dispatchEvent(new MouseEvent('mouseup', sharedEventInit));
  element.dispatchEvent(new MouseEvent('click', sharedEventInit));
  element.click();
  return true;
}

function getCxChoiceStateElements(option: HTMLElement) {
  const inputSelector = 'input[type="radio"], input[type="checkbox"]';
  const parent = option.parentElement;
  // One template places several answer labels in a shared .answerBg; a
  // sibling label's checked input must not make this option look selected.
  const control = option.closest('label')?.control;
  const question = option.closest('.TiMu, .singleQuesId, .questionLi') ?? parent;
  const linkedInput = control?.matches(inputSelector) && question?.contains(control)
    ? control as HTMLInputElement : undefined;
  const hasOwnInput = linkedInput || option.matches(inputSelector) || option.querySelector(inputSelector);
  const sharedParent = (parent?.querySelectorAll('.answer_p, .after').length ?? 0) > 1;
  const scope = hasOwnInput || sharedParent ? option : parent ?? option;
  const inputs = Array.from(scope.querySelectorAll<HTMLInputElement>(inputSelector));
  if (scope.matches(inputSelector)) inputs.unshift(scope as HTMLInputElement);
  if (linkedInput && !inputs.includes(linkedInput)) inputs.push(linkedInput);
  const markerScope = sharedParent ? option : parent ?? option;
  const markers = [markerScope, ...Array.from(markerScope.querySelectorAll<HTMLElement>('[aria-checked], .check_answer, .check_answer_dx'))];
  return { inputs, markers };
}

function isCxChoiceChecked(option: HTMLElement): boolean {
  const { inputs, markers } = getCxChoiceStateElements(option);
  return inputs.some((input) => input.checked) ||
    markers.some((node) => node.getAttribute('aria-checked') === 'true' ||
      node.classList.contains('check_answer') || node.classList.contains('check_answer_dx'));
}

function isChapterChoiceChecked(option: HTMLElement): boolean {
  return isCxChoiceChecked(option);
}

function isWorkOrExamChoiceChecked(option: HTMLElement): boolean {
  return isCxChoiceChecked(option);
}

async function clearCxChoiceOptions(
  options: HTMLElement[],
  multiple: boolean,
  waitForAuthorizedWrite: () => Promise<void>
): Promise<boolean> {
  for (const option of options) {
    await waitForAuthorizedWrite();
    if (!option.isConnected) return false;
    if (!isCxChoiceChecked(option)) continue;
    const { inputs, markers } = getCxChoiceStateElements(option);
    if (multiple) {
      // The page's toggle also updates the answer value stored in its form.
      option.click();
      if (!isCxChoiceChecked(option)) continue;
      const input = inputs.find((el) => el.type === 'checkbox' && el.checked);
      if (input && !option.contains(input)) input.click();
      if (!isCxChoiceChecked(option)) continue;
      if (!inputs.some((el) => el.type === 'checkbox')) return false;
    }

    // Radios cannot toggle themselves off. Clear the old radio/marker
    // before applying a new choice through the page's normal click handler.
    const changed = inputs.filter((input) => input.checked);
    for (const input of inputs) {
      input.checked = false;
      input.removeAttribute('checked');
    }
    for (const node of markers) {
      if (node.getAttribute('aria-checked') === 'true') node.setAttribute('aria-checked', 'false');
      node.classList.remove('check_answer', 'check_answer_dx');
    }
    for (const input of changed) {
      const EventType = input.ownerDocument.defaultView?.Event ?? Event;
      input.dispatchEvent(new EventType('input', { bubbles: true }));
      input.dispatchEvent(new EventType('change', { bubbles: true }));
    }
    if (isCxChoiceChecked(option)) return false;
  }
  return true;
}

async function replaceCxChoiceAnswers({
  root, targets, options, multiple, waitForAuthorizedWrite, applyChoice
}: {
  root: HTMLElement;
  targets: HTMLElement[];
  options: HTMLElement[];
  multiple: boolean;
  waitForAuthorizedWrite: () => Promise<void>;
  applyChoice: (option: HTMLElement) => Promise<void>;
}): Promise<boolean> {
  const desired = new Set(targets);
  if (!desired.size || (!multiple && desired.size !== 1) ||
      desired.size !== targets.length || targets.some((option) => !options.includes(option))) return false;

  await waitForAuthorizedWrite();
  const isLive = (option: HTMLElement) => option.isConnected && root.contains(option);
  if (!options.every(isLive)) return false;
  const matches = () => options.every((option) => isLive(option) && isCxChoiceChecked(option) === desired.has(option));
  if (matches()) return true;

  const selected = options.filter(isCxChoiceChecked);
  const isWritable = (option: HTMLElement) => !option.closest('[inert], [aria-disabled="true"]') &&
    !getCxChoiceStateElements(option).inputs.some((input) => input.matches(':disabled'));
  if (![...selected, ...targets].every(isWritable)) return false;

  const previous = new Set(selected);
  const restore = async () => {
    // Do not write to another page or bypass a revoked/paused session to
    // recover a failed native click. Restore only the original live question.
    await waitForAuthorizedWrite();
    if (!options.every(isLive)) return;
    const added = options.filter((option) => !previous.has(option) && isCxChoiceChecked(option));
    if (!(await clearCxChoiceOptions(added, multiple, waitForAuthorizedWrite))) return;
    for (const option of selected) {
      if (!isLive(option)) return;
      if (!isCxChoiceChecked(option)) await applyChoice(option);
    }
  };
  try {
    if (await clearCxChoiceOptions(selected, multiple, waitForAuthorizedWrite) &&
        options.every((option) => isLive(option) && !isCxChoiceChecked(option))) {
      for (const option of targets) {
        if (!isLive(option)) break;
        await applyChoice(option);
      }
      if (matches()) return true;
    }
  } catch (error) {
    await restore().catch(() => {});
    throw error;
  }
  await restore();
  return false;
}

export type VideoQuizStrategy = 'random' | 'ignore';
export type StudyMode = 'next' | 'job' | 'manually';
type VisibleContentState = 'standard-job' | 'finished-job' | 'visible-nonjob' | 'visible-unmapped' | 'empty';

export type StudyOptions = {
  playbackRate: number;
  volume: number;
  muteMedia: boolean;
  videoQuizStrategy: VideoQuizStrategy;
  mode: StudyMode;
  restudy: boolean;
  forceLearn: boolean;
  backToFirstWhenFinish: boolean;
  enableMedia: boolean;
  enablePPT: boolean;
  enableAnswer: boolean;
  enableChapterTest: boolean;
  enableVisibleQuestionFallback: boolean;
  enableHyperlink: boolean;
  notifyWhenHasFaceRecognition: boolean;
  workOptions: CommonWorkOptions;
};

export type Attachment = {
  isPassed: boolean | undefined;
  job: boolean | undefined;
  jobid?: string;
  property: {
    mid: string;
    _jobid: string;
    module?: 'insertbook' | 'insertdoc' | 'insertflash' | 'work' | 'insertaudio' | 'insertvideo';
    name?: string;
    author?: string;
    bookname?: string;
    publisher?: string;
    title?: string;
  };
};

export type Job = {
  mid: string;
  jobId?: string;
  chapterTest?: boolean;
  attachment: Attachment;
  func: ((finalAttempt?: boolean) => Promise<JobExecutionResult | void>) | undefined;
  expired?: boolean;
  terminalExpired?: boolean;
  executionState?: 'queued' | 'running' | 'returned' | 'threw';
  executionStartedAt?: number;
  executionEndedAt?: number;
  executionErrorName?: string;
  mediaExecution?: MediaExecutionDiagnostics;
};

type MediaExecutionDiagnostics = ReturnType<typeof getStudyAttachmentDiagnostics> & ReturnType<typeof getStudyMediaDiagnostics> & {
  outcome: 'ended' | 'media-not-found' | 'media-wait-failed' | 'load-failed';
  attachmentWaitResult: boolean | null;
  chapterWaitResult: boolean | null;
  completionConfirmed: boolean;
  completionSource: 'attachment-passed' | 'attachment-no-longer-job' | 'chapter-icon' | 'none';
  completionWaitTimedOut: boolean;
  completionWaitDurationMs: number;
  executionDurationMs: number;
  attemptedRouteCount: number;
};

function getStudyAttachmentDiagnostics(attachment: Attachment | undefined) {
  return {
    attachmentJob: typeof attachment?.job === 'boolean' ? attachment.job : null,
    attachmentPassed: typeof attachment?.isPassed === 'boolean' ? attachment.isPassed : null,
    attachmentCompletionConfirmed: attachment?.isPassed === true || attachment?.job === false
  };
}

function getStudyMediaDiagnostics(doc: Document) {
  const media = doc.querySelector<HTMLMediaElement>('video, audio');
  const finite = (value: number | undefined) => typeof value === 'number' && Number.isFinite(value) ? value : null;
  return {
    mediaPresent: Boolean(media),
    mediaCurrentTime: finite(media?.currentTime),
    mediaDuration: finite(media?.duration),
    mediaEnded: typeof media?.ended === 'boolean' ? media.ended : null,
    mediaPaused: typeof media?.paused === 'boolean' ? media.paused : null,
    mediaReadyState: finite(media?.readyState),
    mediaNetworkState: finite(media?.networkState),
    mediaErrorCode: finite(media?.error?.code)
  };
}

function getStudyJobDiagnostics(attachment: Attachment | undefined, job?: Job) {
  return {
    ...getStudyAttachmentDiagnostics(attachment),
    executionState: job?.executionState ?? (job ? 'queued' : 'not-enqueued'),
    executionStartedAt: job?.executionStartedAt ?? null,
    executionEndedAt: job?.executionEndedAt ?? null,
    executionDurationMs: job?.executionStartedAt === undefined ? null
      : Math.max(0, (job.executionEndedAt ?? Date.now()) - job.executionStartedAt),
    mediaExecution: job?.mediaExecution ?? null,
    errorName: job?.executionErrorName ?? null
  };
}

type ChapterDisposition = 'completed' | 'saved' | 'deferred' | 'manual' | 'disabled' | 'not-ready' | 'missing' | 'retryable-failure' | 'terminal-expired';

type JobExecutionResult = {
  disposition?: ChapterDisposition;
  finished?: boolean;
  expired?: boolean;
  staticExpired?: boolean;
  terminalExpired?: boolean;
  manual?: boolean;
};

type ChapterTaskResult = {
  disposition?: ChapterDisposition;
  finished: boolean;
  finishedRate?: number;
  uploadable?: boolean;
  expired?: boolean;
  staticExpired?: boolean;
  terminalExpired?: boolean;
  manual?: boolean;
};

type SearchJobResult = {
  job?: Job;
  confirmedExpiredJobIds?: string[];
  lateAllowedJobIds?: string[];
  unmappedContent?: boolean;
  blocked?: { jobId: string; reason: 'disabled' | 'not-ready' | 'missing' };
  visibleContentState: VisibleContentState;
};

function mergeVisibleContentState(current: VisibleContentState, next: VisibleContentState): VisibleContentState {
  if (next === 'standard-job' || next === 'finished-job') {
    return next;
  }
  if (current === 'standard-job' || current === 'finished-job') {
    return current;
  }
  if (current === 'visible-nonjob' || next === 'visible-nonjob') {
    return 'visible-nonjob';
  }
  if (current === 'visible-unmapped' || next === 'visible-unmapped') {
    return 'visible-unmapped';
  }
  return 'empty';
}

function isExpiredChapterText(message: unknown): boolean {
  const text = String(message ?? '').replace(/[\s\u3000]+/gu, '');
  const expiredTaskNames = ['作业已过期', '此作业已过期', '任务已过期', '章节测试已过期', '测验已过期', '考试已过期'];
  return expiredTaskNames.some((marker) => text.includes(marker))
    || text.includes('已截止，不能作答');
}

function isExpiredChapterResponse(value: unknown, seen = new Set<unknown>(), depth = 0): boolean {
  if (value === null || value === undefined || depth > 6) return false;
  if (typeof value === 'string') {
    const trimmed = value.trim();
    if (trimmed[0] === '{' || trimmed[0] === '[' || trimmed[0] === '"') {
      try {
        return isExpiredChapterResponse(JSON.parse(trimmed), seen, depth + 1);
      } catch {
        return false;
      }
    }
    return isExpiredChapterText(trimmed);
  }
  if (typeof value !== 'object') return false;
  if (seen.has(value)) return false;
  seen.add(value);
  if (Array.isArray(value)) return value.some((item) => isExpiredChapterResponse(item, seen, depth + 1));

  const record = value as Record<string, unknown>;
  const status = record.status ?? record.success ?? record.ok;
  const normalizedStatus = typeof status === 'string' ? status.trim().toLowerCase() : status;
  if (normalizedStatus === true || normalizedStatus === 1 || ['1', 'true', 'success', 'ok'].includes(String(normalizedStatus))) return false;
  const statusIsFailure = status === false || status === 0 || status === '0'
    || ['0', 'false', 'fail', 'failed', 'failure', 'error'].includes(String(normalizedStatus));
  const messages = [record.msg, record.message, record.errMsg, record.errmsg, record.error_msg, record.errorMessage, record.error];
  if (messages.some((message) => typeof message === 'string' && isExpiredChapterText(message))
    && (statusIsFailure || status === undefined)) return true;

  const nestedKeys = ['data', 'result', 'payload', 'body', 'response', 'responseText', 'responseJSON', 'content', 'error', 'err', 'details'];
  return nestedKeys.some((key) => isExpiredChapterResponse(record[key], seen, depth + 1));
}

function isChapterSubmissionFailure(value: unknown, seen = new Set<unknown>(), depth = 0): boolean {
  if (value === null || value === undefined || depth > 6) return false;
  if (typeof value === 'string') {
    try {
      return isChapterSubmissionFailure(JSON.parse(value), seen, depth + 1);
    } catch {
      return false;
    }
  }
  if (typeof value !== 'object' || seen.has(value)) return false;
  seen.add(value);
  if (Array.isArray(value)) return value.some((item) => isChapterSubmissionFailure(item, seen, depth + 1));
  const record = value as Record<string, unknown>;
  const status = record.status ?? record.success ?? record.ok;
  const normalized = typeof status === 'string' ? status.trim().toLowerCase() : status;
  if (normalized === true || normalized === 1 || ['1', 'true', 'success', 'ok'].includes(String(normalized))) return false;
  if (normalized === false || normalized === 0 || ['0', 'false', 'fail', 'failed', 'failure', 'error'].includes(String(normalized))) {
    return true;
  }
  return ['data', 'result', 'payload', 'body', 'response', 'responseText', 'responseJSON', 'error', 'details']
    .some((key) => isChapterSubmissionFailure(record[key], seen, depth + 1));
}

function isExpiredChapterMessage(message: unknown): boolean {
  return isExpiredChapterResponse(message);
}

function isChapterTestExpired(root: ParentNode): boolean {
  const isExactExpiredStatus = (element: HTMLElement) => {
    if (element.closest?.('.TiMu, .singleQuesId, script, style')) return false;
    const text = (element.innerText || element.textContent || '').replace(/\s+/gu, '');
    return text === '已截止，不能作答' || text === '（已截止，不能作答）';
  };
  const isDeadlineText = (element: HTMLElement) => {
    const text = (element.innerText || element.textContent || '').replace(/\s+/gu, '');
    return text.startsWith('截止时间:') || text.startsWith('截止时间：');
  };

  const ceyanNames = Array.from(root.querySelectorAll<HTMLElement>('.CeYan .ceyan_name'));
  for (const ceyanName of ceyanNames) {
    const statusBlocks = Array.from(ceyanName.querySelectorAll<HTMLElement>('p'));
    const blocks = statusBlocks.length > 0 ? statusBlocks : [ceyanName];
    for (const block of blocks) {
      const hasDeadline = Array.from(block.querySelectorAll<HTMLElement>('span'))
        .some((element) => isDeadlineText(element));
      const hasExpiredStatus = Array.from(
        block.querySelectorAll<HTMLElement>('.orangeColor, .testTit_status')
      ).some((element) => isExactExpiredStatus(element));
      if (hasDeadline && hasExpiredStatus) return true;
    }
  }

  return Array.from(root.querySelectorAll<HTMLElement>('.newTestCon .testTit_status, .CeYan .testTit_status'))
    .some((element) => isExactExpiredStatus(element));
}

async function invokeChapterActionWithExpiryCapture(
  frameWindow: Window & Record<string, any>,
  _frameDocument: Document,
  action: () => unknown,
  waitMs = 0,
  options: {
    phase?: 'open-confirmation' | 'submit';
    jobId?: string;
    identity?: { courseId?: string; classId?: string; chapterId?: string; tabKey?: string; jobId: string; attemptId: string };
    timeoutMs?: number;
    isCompleted?: () => boolean;
    isConfirmationReady?: () => boolean;
    confirmationDocument?: Document;
    getConfirmation?: () => { document: Document; popup: HTMLElement } | undefined;
    onConfirmationDismissed?: () => void;
    onProgress?: (stage: string, detail?: Record<string, unknown>) => void;
    onSubmitted?: () => void;
  } = {}
) {
  let nativeExpired = false;
  let parameterFailure: Error | undefined;
  let actionFailed = false;
  let executing = false;
  const startedAt = Date.now();
  const timeoutMs = options.timeoutMs ?? 30000;
  const captureMessage = (message: unknown) => {
    const text = String(message ?? '').replace(/[\s\u3000]+/gu, '');
    if (/^无效的参数[:：]code-1[!！。.]?$/iu.test(text)) {
      parameterFailure = new Error('提交参数校验失败（code-1），已取消本次提交，将按正常次数重试。');
      return false;
    }
    if (!isExpiredChapterMessage(message)) return undefined;
    nativeExpired = true;
    return false;
  };
  const actionWindows: Array<Window & Record<string, any>> = [];
  const addActionWindow = (candidate: unknown) => {
    if (!candidate || (typeof candidate !== 'object' && typeof candidate !== 'function')) return;
    const actionWindow = candidate as Window & Record<string, any>;
    if (!actionWindows.includes(actionWindow)) actionWindows.push(actionWindow);
  };

  addActionWindow(frameWindow);
  let ancestor = frameWindow;
  for (let depth = 0; depth < 10; depth++) {
    try {
      if (ancestor.parent === ancestor) break;
      ancestor = ancestor.parent as Window & Record<string, any>;
      addActionWindow(ancestor);
    } catch { break; }
  }
  try {
    addActionWindow(topWindow);
  } catch {
    // Ignore top-window access failures in restricted frames.
  }

  const releaseHandlers: Array<() => void> = [];
  let submissionFailed = false;
  let submissionSucceeded = false;
  const hasSuccess = (value: unknown, seen = new Set<unknown>(), depth = 0): boolean => {
    if (!value || depth > 6 || seen.has(value)) return false;
    if (typeof value === 'string') {
      try { return hasSuccess(JSON.parse(value), seen, depth + 1); } catch { return false; }
    }
    if (typeof value !== 'object') return false;
    seen.add(value);
    if (Array.isArray(value)) return value.some((item) => hasSuccess(item, seen, depth + 1));
    const record = value as Record<string, unknown>;
    const status = record.status ?? record.success ?? record.ok;
    if (status !== undefined) return status === true || status === 1 || ['1', 'true', 'success', 'ok'].includes(String(status).trim().toLowerCase());
    return ['data', 'result', 'payload', 'body', 'response', 'responseText', 'responseJSON'].some((key) => hasSuccess(record[key], seen, depth + 1));
  };
  const captureResponse = (response: unknown, wireEvidence = false) => {
    if (isExpiredChapterResponse(response)) nativeExpired = true;
    if (isChapterSubmissionFailure(response)) submissionFailed = true;
    if (wireEvidence && hasSuccess(response)) submissionSucceeded = true;
    if (wireEvidence) options.onProgress?.('submission-response', {
      expired: nativeExpired, failed: submissionFailed, succeeded: submissionSucceeded
    });
  };
  const observer = observeChapterSubmission(actionWindows, (response) => captureResponse(response, true), {
    jobId: options.jobId, identity: options.identity, ownerWindow: frameWindow, timeoutMs
  });
  const dismissOwnedConfirmation = () => {
    const confirmation = options.getConfirmation?.();
    if (options.getConfirmation && !confirmation) return;
    dismissChapterSubmissionDialog(actionWindows, {
      jobId: options.identity?.jobId ?? options.jobId,
      ownerDocument: confirmation?.document ?? options.confirmationDocument,
      popup: confirmation?.popup
    });
  };

  try {
    for (const actionWindow of actionWindows) {
      try {
        const key = '__chaoxingPlusChapterNativeRegistryV2';
        type NativeSubscriber = { capture: typeof captureMessage; owns: () => boolean };
        let registry = actionWindow[key] as { subscribers: Set<NativeSubscriber>; alert: Window['alert']; confirm: Window['confirm']; wrappedAlert: Window['alert']; wrappedConfirm: Window['confirm'] } | undefined;
        if (!registry) {
          const subscribers = new Set<NativeSubscriber>();
          const alert = actionWindow.alert;
          const confirm = actionWindow.confirm;
          const captured = (message: unknown) => {
            const owners = Array.from(subscribers).filter((subscriber) => subscriber.owns());
            // Ambiguous shared-window messages cannot terminate an unrelated task.
            if (owners.length !== 1) return undefined;
            return owners[0].capture(message);
          };
          const wrappedAlert = (message?: unknown) => {
            if (captured(message) !== undefined) return;
            return alert?.call(actionWindow, message as string | undefined);
          };
          const wrappedConfirm = (message?: unknown) => {
            const result = captured(message);
            return result !== undefined ? result : confirm?.call(actionWindow, message as string | undefined) ?? true;
          };
          registry = { subscribers, alert, confirm, wrappedAlert, wrappedConfirm };
          actionWindow[key] = registry;
          actionWindow.alert = wrappedAlert;
          actionWindow.confirm = wrappedConfirm;
        }
        const current = registry;
        const subscriber: NativeSubscriber = {
          capture: captureMessage,
          owns: () => {
            if (observer.isHandlingOtherResponse?.(actionWindow)) return false;
            if (!(options.jobId || options.identity?.jobId) || executing || observer.isHandlingResponse?.(actionWindow)) return true;
            if (options.phase !== 'open-confirmation') return false;
            try {
              const jobId = options.identity?.jobId ?? options.jobId;
              const currentJobId = actionWindow.document.querySelector<HTMLInputElement>('form #jobid,form input[name="jobid"]')?.value;
              return currentJobId === jobId && (actionWindow !== frameWindow || actionWindow.document === _frameDocument);
            } catch { return false; }
          }
        };
        current.subscribers.add(subscriber);
        releaseHandlers.push(() => {
          current.subscribers.delete(subscriber);
          if (current.subscribers.size) return;
          if (actionWindow.alert === current.wrappedAlert) actionWindow.alert = current.alert;
          if (actionWindow.confirm === current.wrappedConfirm) actionWindow.confirm = current.confirm;
          if (actionWindow[key] === current) delete actionWindow[key];
        });
      } catch { /* A cross-origin WindowProxy cannot host hooks. */ }
    }
    let actionResult: unknown;
    if (options.phase === 'open-confirmation' && options.isConfirmationReady?.()) {
      if (options.getConfirmation) dismissOwnedConfirmation();
      else dismissChapterSubmissionDialog(actionWindows, {
        jobId: options.identity?.jobId ?? options.jobId,
        ownerDocument: options.confirmationDocument ?? _frameDocument
      });
      options.onConfirmationDismissed?.();
      if (options.isConfirmationReady()) throw new Error('上次提交确认尚未关闭，已取消本次提交，请先关闭旧确认窗口。');
    }
    executing = true;
    options.onProgress?.('action-start');
    try { actionResult = observer.runAction ? observer.runAction(action) : action(); } finally { executing = false; }
    if (actionResult && typeof (actionResult as PromiseLike<unknown>).then === 'function') {
      let actionTimeout: ReturnType<typeof setTimeout> | undefined;
      try {
        const resolved = await Promise.race([
          actionResult,
          new Promise<never>((_resolve, reject) => {
            actionTimeout = setTimeout(() => reject(new Error('章节测试提交响应超时，将按正常次数重试。')), Math.max(0, timeoutMs - (Date.now() - startedAt)));
          })
        ]);
        captureResponse(resolved);
      } catch (error) {
        if (isExpiredChapterResponse(error)) {
          nativeExpired = true;
        } else {
          throw error;
        }
      } finally {
        if (actionTimeout !== undefined) clearTimeout(actionTimeout);
      }
    } else {
      captureResponse(actionResult);
    }
    if (options.phase === 'open-confirmation' && actionResult === false && !nativeExpired && !parameterFailure) {
      throw new Error('页面拒绝本次提交预检查，将按正常次数重试。');
    }
    if (options.phase === 'open-confirmation' && options.isConfirmationReady) {
      while (!nativeExpired && !parameterFailure && !submissionFailed && !submissionSucceeded
        && !options.isCompleted?.() && !options.isConfirmationReady()) {
        const remaining = timeoutMs - (Date.now() - startedAt);
        if (remaining <= 0) throw new Error('提交确认尚未就绪，已取消本次提交，将按正常次数重试。');
        await sleep(Math.min(50, remaining));
      }
    } else if (waitMs > 0) await sleep(Math.min(waitMs, Math.max(0, timeoutMs - (Date.now() - startedAt))));
    if (parameterFailure) throw parameterFailure;
    try {
      const requireSubmission = options.phase === 'submit' && !nativeExpired && !options.isCompleted?.();
      const observed = await observer.wait(requireSubmission);
      options.onProgress?.('action-complete', observed);
    } catch (error) {
      if (!nativeExpired) throw error;
    }
    if (parameterFailure) throw parameterFailure;
    if (submissionFailed && !nativeExpired) throw new Error('章节测试提交失败，将按正常次数重试。');
    if (options.phase === 'submit' && !nativeExpired && !submissionSucceeded && !options.isCompleted?.()) {
      throw new Error('尚未确认章节测试已成功提交，将按正常次数重试。');
    }
    if (submissionSucceeded && !nativeExpired) options.onSubmitted?.();
  } catch (error) {
    actionFailed = true;
    options.onProgress?.('action-failed', { error: error instanceof Error ? error.message : String(error) });
    if (!nativeExpired && !isExpiredChapterResponse(error)) throw error;
    nativeExpired = true;
  } finally {
    observer.restore();
    releaseHandlers.forEach((release) => { try { release(); } catch { /* Navigated frame. */ } });
    if (nativeExpired || parameterFailure || (options.getConfirmation
      && (actionFailed || submissionSucceeded))) dismissOwnedConfirmation();
  }

  return nativeExpired;
}

function isVisibleQuestionFallbackState(visibleContentState: VisibleContentState): boolean {
  return visibleContentState === 'visible-nonjob' || visibleContentState === 'visible-unmapped';
}

function shouldCheckSiblingSubTasksForState(visibleContentState: VisibleContentState): boolean {
  return visibleContentState === 'finished-job' || visibleContentState === 'empty';
}

function getSiblingSubTaskTabs() {
  const tabRoot = topWindow.document.querySelector<HTMLElement>('#prev_tab');
  return Array.from<HTMLElement>(tabRoot?.querySelectorAll('.prev_ul li') || []);
}

function getSiblingSubTaskDiagnostics() {
  const tabRoot = topWindow.document.querySelector<HTMLElement>('#prev_tab');
  const tabs = getSiblingSubTaskTabs();
  const activeSubTaskIndex = tabs.findIndex((tab) => tab.classList.contains('active'));
  const activeTab = activeSubTaskIndex >= 0 ? tabs[activeSubTaskIndex] : undefined;
  return {
    hasSiblingSubTasks: tabs.length > 1,
    siblingSubTaskCount: tabs.length,
    activeSubTaskIndex,
    activeSubTaskKey: activeTab?.getAttribute('id') || activeTab?.getAttribute('cardid') || '',
    tabRootExists: Boolean(tabRoot)
  };
}

function getCurrentChapterCompletionDiagnostics() {
  const job = topWindow.document.querySelector<HTMLElement>('.posCatalog_active');
  const completedIcon = job?.querySelector('.icon_Completed');
  return {
    currentChapterFinished: Boolean(job && completedIcon !== null),
    activeChapterId: job?.getAttribute('id') ?? '',
    activeChapterClassName: job?.className ?? '',
    completedIconExists: completedIcon !== null
  };
}

const defaultWorkOptions: CommonWorkOptions = {
  // 历史遗留，从未接线：真实答题路径（OCSWorker）不读此值，详见接口注释。
  period: 3,
  // 搜题请求发出前的等待（秒），保持既有 3 秒节奏不变。
  searchDelaySeconds: 3,
  thread: DEFAULT_WORKER_THREAD_COUNT,
  upload: 'submit',
  enableExamAutoSubmit: false,
  enableDebugLogPanel: false,
  enableLocalQuestionCache: true,
  answererWrappers: [],
  stopSecondWhenFinish: 3,
  redundanceWordsText: '',
  answerSeparators: '#,|,;,；',
  answerMatchMode: 'includes',
  enableRandomFallbackAnswer: false,
  enableAIFallbackAnswer: true,
  useAsyncTikuSearch: true,
  deepThinking: false,
  aiFallbackFailureAction: 'pause'
};

const questionTypeInputSelector = 'input[id^="answertype"],input[name^="answertype"],input[name^="type"],input[id^="type"]';

// Current work/exam pages use singleQuesId while older pages use questionLi.
// Prefer the current template so nested legacy wrappers cannot duplicate a question.
function queryWorkOrExamQuestionRoots(doc: ParentNode = document): HTMLElement[] {
  const currentRoots = Array.from(doc.querySelectorAll<HTMLElement>('.singleQuesId'));
  return currentRoots.length > 0 ? currentRoots : Array.from(doc.querySelectorAll<HTMLElement>('.questionLi'));
}

function getWorkOrExamQuestionSelector(doc: ParentNode = document): '.singleQuesId' | '.questionLi' {
  return doc.querySelector('.singleQuesId') ? '.singleQuesId' : '.questionLi';
}

const uploadedCorrectAnswerRoots = new WeakSet<HTMLElement>();

function uploadVisibleCorrectAnswerEvidence(
  roots: HTMLElement[],
  options: { source: 'chaoxing-chapter-result' | 'chaoxing-homework-result'; courseName: string; titleSelector: string; optionSelector: string; titleTransform?: (title: string) => string }
) {
  for (const root of roots) {
    if (uploadedCorrectAnswerRoots.has(root)) continue;
    const answerEvidence = extractExplicitCorrectAnswerEvidence(root);
    if (!answerEvidence) continue;

    const structuredTitles = Array.from(root.querySelectorAll<HTMLElement>('.qtContent'));
    const titleElements = structuredTitles.length > 0 ? structuredTitles : Array.from(root.querySelectorAll<HTMLElement>(options.titleSelector));
    const rawTitle = titleElements.map((element) => optimizationElementWithImage(element, true).innerText.trim()).filter(Boolean).join('\n');
    const question = String(options.titleTransform?.(rawTitle) ?? rawTitle).trim();
    if (!question) continue;

    const optionElements = Array.from(root.querySelectorAll<HTMLElement>(options.optionSelector));
    const optionTexts = extractQuestionOptionTexts(optionElements).filter(Boolean);
    const type = resolveAnswerSearchType(root) ?? inferQuestionTypeFromOptionElements(optionElements);
    const idRoot = root.closest<HTMLElement>('.singleQuesId[data],.questionLi[data],[data-qid],[data-questionid]')
      ?? root.querySelector<HTMLElement>('.singleQuesId[data],.questionLi[data],[data-qid],[data-questionid]');
    const qid = String(idRoot?.getAttribute('data-qid') ?? idRoot?.getAttribute('data-questionid') ?? idRoot?.getAttribute('data') ?? root.id ?? '');
    const questionEvidence = extractQuestionImageEvidence(titleElements, optionElements);

    uploadedCorrectAnswerRoots.add(root);
    void requestTikuAdapterAnswerEvidence(getStoredTikuAdapterConfig(), {
      qid,
      question,
      options: optionTexts,
      type: resolveTikuAdapterQuestionType(type),
      courseName: options.courseName,
      answer: answerEvidence.answer,
      source: options.source,
      evidence: { ...answerEvidence, ...questionEvidence }
    }).catch((error) => {
      uploadedCorrectAnswerRoots.delete(root);
      logDebug('warn', '学习通批改答案证据回传失败', {
        source: options.source,
        qid,
        message: error instanceof Error ? error.message : String(error)
      });
    });
  }
}

const siblingSubTaskRefreshDelayMs = 10000;
let debugSequence = 0;
const debugLogThrottleKey = '__chaoxing_plus_debug_log_throttle__';
type DebugLogLevel = 'debug' | 'info' | 'warn' | 'error';
const debugLogPanelSettingKey = 'cx.new.study.enableDebugLogPanel';
const sharedDebugLogPanelAttribute = getSharedRuntimeStoreAttributeName(debugLogPanelSettingKey);
const debugLogPanelDefaultEnabled = false;
let debugLogPanelEnabledState: boolean | undefined;
const debugLogPanelLevel: DebugLogLevel = 'debug';
const debugLogPanelMaxEntries = 200;
const debugLogPanelRenderBatchSize = 20;
const debugLogPanelMaxEntryTextLength = 4000;
const debugLogPanelId = 'chaoxing-plus-debug-log-panel';
const debugLogPanelRenderStateKey = '__chaoxing_plus_debug_log_render_state__';
const debugLogPanelEntryEvent = 'chaoxing-plus:debug-log-panel-entry';
const debugLogPanelSyncEvent = 'chaoxing-plus:debug-log-panel-sync';
const debugLogPanelControllerKey = '__chaoxing_plus_debug_log_panel_controller__';
const debugLogPanelMessageNamespace = 'chaoxing-plus:debug-log-panel';
const debugLogPanelOwnerTokenKey = '__chaoxing_plus_debug_log_panel_owner_token__';
const debugLogPanelSeenMessageIdsKey = '__chaoxing_plus_debug_log_panel_seen_message_ids__';
const debugLogPanelZIndex = 2147483643;
const defaultUnfinishedQuestionRetryAttempts = 3;

function getUnfinishedQuestionRetryAttempts() {
  const configured = Number(getWindowsRuntimeSetting('answer-retry', defaultUnfinishedQuestionRetryAttempts));
  if (!Number.isInteger(configured)) return defaultUnfinishedQuestionRetryAttempts;
  return Math.max(0, Math.min(20, configured));
}

function isWindowsAutoSubmitEnabled() {
  return !isWindowsHostRuntime() || getWindowsRuntimeSetting<boolean>('auto-submit', true) !== false;
}
const debugLogPanelLevelRank: Record<DebugLogLevel, number> = {
  debug: 0,
  info: 1,
  warn: 2,
  error: 3
};
type DebugConsoleLogLevel = Exclude<DebugLogLevel, 'debug'>;
const rateHackPluginGuardKey = '__chaoxing_plus_rate_hack_plugin__';
type DebugLogThrottleStoreOwner = Window & Record<string, unknown>;

function nextDebugSequence() {
  try {
    const owner = (window.top ?? window) as Window & Record<string, unknown>;
    const previous = owner.__chaoxing_plus_debug_sequence__;
    debugSequence = (typeof previous === 'number' && Number.isSafeInteger(previous) ? previous : 0) + 1;
    owner.__chaoxing_plus_debug_sequence__ = debugSequence;
  } catch {
    debugSequence += 1;
  }
  return String(debugSequence).padStart(4, '0');
}

function getDebugLogThrottleStore() {
  const ownerWindow = (window.top ?? window) as DebugLogThrottleStoreOwner;
  const existingStore = ownerWindow[debugLogThrottleKey];
  if (existingStore && typeof existingStore === 'object') {
    return existingStore as Map<string, number>;
  }

  const nextStore = new Map<string, number>();
  ownerWindow[debugLogThrottleKey] = nextStore;
  return nextStore;
}

function shouldSkipThrottledDebugLog(throttleKey: string, throttleMs = 1500) {
  const store = getDebugLogThrottleStore();
  const now = Date.now();
  const lastTriggeredAt = store.get(throttleKey);
  if (typeof lastTriggeredAt === 'number' && now - lastTriggeredAt < throttleMs) {
    return true;
  }
  store.set(throttleKey, now);
  return false;
}

type DebugLogPanelWindowState = Window & Record<string, unknown>;
type DebugLogPanelMessage = {
  namespace: string;
  kind: 'hello' | 'init' | 'entry' | 'sync';
  token?: string;
  id?: string;
  entry?: {
    level: DebugLogLevel;
    prefix: string;
    detail?: Record<string, unknown>;
    textDetail?: string;
    meta?: DebugMeta;
  };
};

let debugLogPanelTransportToken: string | undefined;
const pendingDebugLogPanelEntries: DebugLogPanelMessage[] = [];
const pendingDebugLogPanelChildWindows = new Set<Window>();

function getDebugLogPanelDocument(): Document | undefined {
  try {
    return (window.top ?? window).document;
  } catch {
    return undefined;
  }
}

function getDebugLogPanelSyncDocuments() {
  return [document];
}

function getSharedRuntimeStoreAttributeName(key: string) {
  return `data-chaoxing-plus-shared-${key.replace(/[^a-z0-9_-]/gi, '-')}`;
}

function isDebugLogPanelOwnerWindow() {
  return getDebugLogPanelDocument() === document;
}

function isDirectDebugLogPanelChild(source: MessageEventSource | null) {
  if (!source || source === window) {
    return false;
  }

  try {
    return Array.from(window.frames).some((frame) => frame === source);
  } catch {
    return false;
  }
}

function createDebugLogPanelToken() {
  try {
    if (typeof crypto?.randomUUID === 'function') {
      return crypto.randomUUID();
    }
  } catch {
    // Fall through to the local entropy fallback.
  }

  return `${Date.now()}-${Math.random().toString(36).slice(2)}`;
}

function getDebugLogPanelOwnerToken() {
  if (!isDebugLogPanelOwnerWindow()) {
    return undefined;
  }

  const ownerWindow = window as unknown as DebugLogPanelWindowState;
  const existingToken = ownerWindow[debugLogPanelOwnerTokenKey];
  if (typeof existingToken === 'string' && existingToken.length > 0) {
    return existingToken;
  }

  const token = createDebugLogPanelToken();
  ownerWindow[debugLogPanelOwnerTokenKey] = token;
  return token;
}

function getDebugLogPanelSeenMessageIds() {
  if (!isDebugLogPanelOwnerWindow()) {
    return undefined;
  }

  const ownerWindow = window as unknown as DebugLogPanelWindowState;
  const existingIds = ownerWindow[debugLogPanelSeenMessageIdsKey];
  if (existingIds instanceof Set) {
    return existingIds as Set<string>;
  }

  const nextIds = new Set<string>();
  ownerWindow[debugLogPanelSeenMessageIdsKey] = nextIds;
  return nextIds;
}

function markDebugLogPanelMessageSeen(id: string) {
  const seenIds = getDebugLogPanelSeenMessageIds();
  if (!seenIds) {
    return true;
  }

  if (seenIds.has(id)) {
    return false;
  }

  seenIds.add(id);
  while (seenIds.size > debugLogPanelMaxEntries * 4) {
    const first = seenIds.values().next().value;
    if (typeof first !== 'string') {
      break;
    }
    seenIds.delete(first);
  }
  return true;
}

function postDebugLogPanelMessage(message: DebugLogPanelMessage, targetWindow: Window = window.parent) {
  try {
    targetWindow.postMessage(message, '*');
    return true;
  } catch {
    return false;
  }
}

function flushPendingDebugLogPanelChildWindows() {
  const token = debugLogPanelTransportToken;
  if (!token) {
    return;
  }

  for (const childWindow of pendingDebugLogPanelChildWindows) {
    postDebugLogPanelMessage({
      namespace: debugLogPanelMessageNamespace,
      kind: 'init',
      token
    }, childWindow);
  }
  pendingDebugLogPanelChildWindows.clear();
}

function flushPendingDebugLogPanelEntries() {
  const token = debugLogPanelTransportToken;
  if (!token || window.parent === window) {
    return;
  }

  while (pendingDebugLogPanelEntries.length > 0) {
    const message = pendingDebugLogPanelEntries.shift();
    if (!message) {
      continue;
    }
    message.token = token;
    postDebugLogPanelMessage(message);
  }
}

function sendDebugLogPanelHello() {
  if (window.parent === window) {
    return;
  }

  postDebugLogPanelMessage({
    namespace: debugLogPanelMessageNamespace,
    kind: 'hello'
  });
}

function queueOrSendDebugLogPanelEntry(entry: DebugLogPanelMessage['entry']) {
  if (!entry || window.parent === window) {
    return;
  }

  const message: DebugLogPanelMessage = {
    namespace: debugLogPanelMessageNamespace,
    kind: 'entry',
    id: `${Date.now()}-${debugSequence}-${Math.random().toString(36).slice(2)}`,
    token: debugLogPanelTransportToken,
    entry
  };
  if (!debugLogPanelTransportToken) {
    pendingDebugLogPanelEntries.push(message);
    sendDebugLogPanelHello();
    return;
  }
  postDebugLogPanelMessage(message);
}

function forwardDebugLogPanelSync() {
  if (window.parent === window) {
    return;
  }

  if (!debugLogPanelTransportToken) {
    sendDebugLogPanelHello();
    return;
  }

  postDebugLogPanelMessage({
    namespace: debugLogPanelMessageNamespace,
    kind: 'sync',
    token: debugLogPanelTransportToken
  });
}

function handleDebugLogPanelMessage(event: MessageEvent<DebugLogPanelMessage>) {
  const message = event.data;
  if (!message || message.namespace !== debugLogPanelMessageNamespace || !message.kind) {
    return;
  }

  if (message.kind === 'hello') {
    if (!isDirectDebugLogPanelChild(event.source)) {
      return;
    }

    const token = isDebugLogPanelOwnerWindow() ? getDebugLogPanelOwnerToken() : debugLogPanelTransportToken;
    if (token) {
      postDebugLogPanelMessage({
        namespace: debugLogPanelMessageNamespace,
        kind: 'init',
        token
      }, event.source as Window);
    } else {
      pendingDebugLogPanelChildWindows.add(event.source as Window);
    }
    return;
  }

  if (message.kind === 'init') {
    if (event.source !== window.parent || typeof message.token !== 'string' || message.token.length === 0) {
      return;
    }
    debugLogPanelTransportToken = message.token;
    flushPendingDebugLogPanelEntries();
    flushPendingDebugLogPanelChildWindows();
    return;
  }

  if (!isDirectDebugLogPanelChild(event.source)) {
    return;
  }

  const expectedToken = isDebugLogPanelOwnerWindow() ? getDebugLogPanelOwnerToken() : debugLogPanelTransportToken;
  if (!expectedToken || message.token !== expectedToken) {
    return;
  }

  if (message.kind === 'entry') {
    if (!message.id || !message.entry || !markDebugLogPanelMessageSeen(message.id)) {
      return;
    }

    if (isDebugLogPanelOwnerWindow()) {
      getDebugLogPanelController()?.append(
        message.entry.level,
        message.entry.prefix,
        message.entry.detail,
        message.entry.textDetail,
        message.entry.meta
      );
    } else {
      postDebugLogPanelMessage(message);
    }
    return;
  }

  if (message.kind === 'sync') {
    if (isDebugLogPanelOwnerWindow()) {
      getDebugLogPanelController()?.sync();
    } else {
      postDebugLogPanelMessage(message);
    }
  }
}

function isDebugLogPanelEnabled() {
  if (typeof debugLogPanelEnabledState !== 'boolean') {
    debugLogPanelEnabledState = runtimeStore.get(debugLogPanelSettingKey, debugLogPanelDefaultEnabled);
  }
  return debugLogPanelEnabledState;
}

function refreshDebugLogPanelEnabledState() {
  debugLogPanelEnabledState = runtimeStore.get(debugLogPanelSettingKey, debugLogPanelDefaultEnabled);
  return debugLogPanelEnabledState;
}

function dispatchDebugLogPanelOwnerEvent(type: string, detail?: unknown) {
  const targetDocument = getDebugLogPanelDocument();
  if (!targetDocument || targetDocument === document) {
    return false;
  }

  try {
    targetDocument.dispatchEvent(new CustomEvent(type, { detail }));
    return true;
  } catch {
    return false;
  }
}

function getDebugLogPanelController() {
  const targetDocument = getDebugLogPanelDocument();
  if (!targetDocument) {
    return undefined;
  }
  const root = targetDocument.documentElement as (HTMLElement & Record<string, unknown>) | null;
  const existingController = root?.[debugLogPanelControllerKey];
  if (existingController && typeof existingController === 'object') {
    return existingController as DebugLogPanelController;
  }

  if (targetDocument !== document) {
    return undefined;
  }

  const controller = createDebugLogPanelController(targetDocument);
  if (root) {
    root[debugLogPanelControllerKey] = controller;
  }
  return controller;
}

function removeDebugLogPanel() {
  const controller = getDebugLogPanelController();
  if (controller) {
    controller.remove();
    return;
  }

  dispatchDebugLogPanelOwnerEvent(debugLogPanelSyncEvent, { enabled: false });
}

function syncDebugLogPanelVisibility() {
  refreshDebugLogPanelEnabledState();
  const controller = getDebugLogPanelController();
  if (controller) {
    controller.sync();
    return;
  }

  if (!dispatchDebugLogPanelOwnerEvent(debugLogPanelSyncEvent)) {
    forwardDebugLogPanelSync();
  }
}

try {
  window.addEventListener('message', handleDebugLogPanelMessage);
  sendDebugLogPanelHello();
} catch {
  // Cross-frame diagnostics must never block the automation flow.
}

try {
  const debugLogPanelObserver = new MutationObserver((mutations) => {
    const shouldSyncDebugLogPanel = mutations.some(({ attributeName }) => {
      return attributeName === sharedDebugLogPanelAttribute;
    });

    if (shouldSyncDebugLogPanel) {
      syncDebugLogPanelVisibility();
    }
  });

  for (const syncDocument of getDebugLogPanelSyncDocuments()) {
    if (syncDocument.documentElement) {
      debugLogPanelObserver.observe(syncDocument.documentElement, { attributes: true });
    }
    const onSharedStoreChanged = (event: Event) => {
      const detail = (event as CustomEvent<Record<string, unknown>>).detail;
      if (detail && Object.prototype.hasOwnProperty.call(detail, debugLogPanelSettingKey)) {
        syncDebugLogPanelVisibility();
      }
    };
    syncDocument.addEventListener('chaoxing-plus:shared-store-sync', onSharedStoreChanged);
    syncDocument.addEventListener('chaoxing-plus:shared-store-hydrate', onSharedStoreChanged);
  }

  document.addEventListener('DOMContentLoaded', syncDebugLogPanelVisibility, { once: true });

  window.addEventListener('storage', (event) => {
    if (event.key === debugLogPanelSettingKey) {
      syncDebugLogPanelVisibility();
    }
  });
} catch {
  // ignore debug log panel observer failures
}

try {
  syncDebugLogPanelVisibility();
} catch {
  // Debug UI must never block script startup.
}

function shouldAppendDebugLogPanelEntry(level: DebugLogLevel) {
  return isDebugLogPanelEnabled() && debugLogPanelLevelRank[level] >= debugLogPanelLevelRank[debugLogPanelLevel];
}

function formatDebugLogPanelValue(value: unknown) {
  if (value === undefined || value === null) {
    return '';
  }

  if (typeof value === 'string') {
    return value.slice(0, debugLogPanelMaxEntryTextLength);
  }

  try {
    let remainingNodes = 80;
    let remainingTextLength = debugLogPanelMaxEntryTextLength;
    const seen = new WeakSet<object>();
    const projectValue = (item: unknown, depth: number): unknown => {
      if (--remainingNodes < 0 || depth > 4 || remainingTextLength <= 0) {
        return '[内容已截断]';
      }
      if (typeof item === 'string') {
        const text = item.slice(0, remainingTextLength);
        remainingTextLength -= text.length;
        return text;
      }
      if (!item || typeof item !== 'object') {
        return typeof item === 'function' || typeof item === 'bigint' ? String(item) : item;
      }
      if (seen.has(item)) {
        return '[循环引用]';
      }
      seen.add(item);
      if (Array.isArray(item)) {
        const items = [];
        for (let index = 0; index < Math.min(item.length, 20) && remainingNodes > 0 && remainingTextLength > 0; index++) {
          const descriptor = Object.getOwnPropertyDescriptor(item, String(index));
          items.push(descriptor && 'value' in descriptor ? projectValue(descriptor.value, depth + 1) : '[访问器]');
        }
        return items;
      }
      const result: Record<string, unknown> = Object.create(null);
      let propertyCount = 0;
      for (const key in item) {
        if (propertyCount >= 20 || remainingNodes <= 0 || remainingTextLength <= 0) break;
        const descriptor = Object.getOwnPropertyDescriptor(item, key);
        if (!descriptor) continue;
        propertyCount++;
        const boundedKey = key.slice(0, Math.min(remainingTextLength, 120));
        remainingTextLength -= boundedKey.length;
        result[boundedKey] = 'value' in descriptor ? projectValue(descriptor.value, depth + 1) : '[访问器]';
      }
      return result;
    };
    return JSON.stringify(projectValue(value, 0), null, 2).slice(0, debugLogPanelMaxEntryTextLength);
  } catch {
    return '[无法序列化日志内容]';
  }
}

function collectDebugLogPanelText(debugLogPanelBody: HTMLElement) {
  return Array.from(debugLogPanelBody.children)
    .reverse()
    .map((entry) => entry.textContent?.trim() ?? '')
    .filter((line) => Boolean(line))
    .join('\n\n');
}

type PendingDebugLogPanelEntry = {
  level: DebugLogLevel;
  prefix: string;
  content: string;
  timestamp: number;
};

type DebugLogPanelController = {
  append: (level: DebugLogLevel, prefix: string, detail?: Record<string, unknown>, textDetail?: string, meta?: DebugMeta) => void;
  sync: () => void;
  remove: () => void;
};

type DebugLogPanelRenderState = {
  pending: PendingDebugLogPanelEntry[];
  scheduled: boolean;
};

type DebugLogPanelBody = HTMLElement & Record<string, unknown>;

function getDebugLogPanelRenderState(debugLogPanelBody: HTMLElement) {
  const body = debugLogPanelBody as DebugLogPanelBody;
  const existingState = body[debugLogPanelRenderStateKey];
  if (existingState && typeof existingState === 'object') {
    return existingState as DebugLogPanelRenderState;
  }

  const state: DebugLogPanelRenderState = { pending: [], scheduled: false };
  body[debugLogPanelRenderStateKey] = state;
  return state;
}

function createDebugLogPanelEntryElement(
  targetDocument: Document,
  { level, prefix, content: entryText, timestamp }: PendingDebugLogPanelEntry
) {
  const row = targetDocument.createElement('div');
  row.style.borderLeft = `3px solid ${level === 'error' ? '#ff7b72' : level === 'warn' ? '#d29922' : level === 'info' ? '#d4d4d4' : '#858585'}`;
  row.style.padding = '6px 8px';
  row.style.background = 'rgba(255,255,255,0.05)';
  row.style.borderRadius = '8px';
  row.style.wordBreak = 'break-word';
  row.style.flexShrink = '0';

  const title = targetDocument.createElement('div');
  title.textContent = `${new Date(timestamp).toLocaleTimeString()} ${prefix}`;
  title.style.color = level === 'error' ? '#ffb4ad' : level === 'warn' ? '#f2cc60' : '#dadada';
  title.style.fontWeight = '700';
  row.append(title);

  if (entryText) {
    const content = targetDocument.createElement('pre');
    const text = entryText;
    const boundedText = text.slice(0, debugLogPanelMaxEntryTextLength);
    content.textContent = boundedText.length < text.length ? `${boundedText}\n...[内容已截断]` : boundedText;
    content.style.margin = '4px 0 0';
    content.style.whiteSpace = 'pre-wrap';
    content.style.color = '#c6c6c6';
    content.style.fontFamily = 'inherit';
    content.style.fontSize = '11px';
    row.append(content);
  }

  return row;
}

function flushDebugLogPanelEntries(debugLogPanelBody: HTMLElement, targetDocument: Document) {
  const state = getDebugLogPanelRenderState(debugLogPanelBody);
  state.scheduled = false;
  if (!debugLogPanelBody.isConnected) {
    state.pending.length = 0;
    return;
  }
  if (state.pending.length === 0) {
    return;
  }

  const fragment = targetDocument.createDocumentFragment();
  const entries = state.pending.splice(0, debugLogPanelRenderBatchSize);
  for (const entry of entries.reverse()) {
    fragment.append(createDebugLogPanelEntryElement(targetDocument, entry));
  }

  debugLogPanelBody.prepend(fragment);
  while (debugLogPanelBody.children.length > debugLogPanelMaxEntries) {
    debugLogPanelBody.lastElementChild?.remove();
  }

  if (state.pending.length > 0) {
    scheduleDebugLogPanelFlush(debugLogPanelBody, targetDocument);
  }
}

function scheduleDebugLogPanelFlush(debugLogPanelBody: HTMLElement, targetDocument: Document) {
  const state = getDebugLogPanelRenderState(debugLogPanelBody);
  if (state.scheduled) {
    return;
  }

  state.scheduled = true;
  const viewport = targetDocument.defaultView ?? window;
  if (viewport?.requestAnimationFrame) {
    viewport.requestAnimationFrame(() => flushDebugLogPanelEntries(debugLogPanelBody, targetDocument));
  } else {
    viewport?.setTimeout(() => flushDebugLogPanelEntries(debugLogPanelBody, targetDocument), 0);
  }
}

function enqueueDebugLogPanelEntry(debugLogPanelBody: HTMLElement, targetDocument: Document, entry: PendingDebugLogPanelEntry) {
  const state = getDebugLogPanelRenderState(debugLogPanelBody);
  state.pending.push(entry);
  if (state.pending.length > debugLogPanelMaxEntries) {
    state.pending.splice(0, state.pending.length - debugLogPanelMaxEntries);
  }
  scheduleDebugLogPanelFlush(debugLogPanelBody, targetDocument);
}

function clearPendingDebugLogPanelEntries(debugLogPanelBody: HTMLElement) {
  const state = getDebugLogPanelRenderState(debugLogPanelBody);
  state.pending.length = 0;
}

function createDebugLogPanelController(targetDocument: Document): DebugLogPanelController {
  // Only this document's realm owns its DOM, listeners and scheduled rendering.
  targetDocument.getElementById(debugLogPanelId)?.remove();
  let body: HTMLElement | undefined;
  const ensureBody = () => {
    if (!body?.isConnected) body = ensureDebugLogPanel();
    return body;
  };
  const controller: DebugLogPanelController = {
    append(level, prefix, detail, textDetail, meta) {
      if (!shouldAppendDebugLogPanelEntry(level)) return;
      const panelBody = ensureBody();
      if (!panelBody) return;
      const lines = [
        formatDebugLogPanelValue(detail),
        textDetail?.slice(0, debugLogPanelMaxEntryTextLength),
        meta?.correlationId ? `correlationId=${meta.correlationId.slice(0, debugLogPanelMaxEntryTextLength)}` : ''
      ].filter(Boolean);
      enqueueDebugLogPanelEntry(panelBody, targetDocument, {
        level,
        prefix: prefix.slice(0, 500),
        content: lines.join('\n').slice(0, debugLogPanelMaxEntryTextLength + 1),
        timestamp: Date.now()
      });
    },
    sync() {
      if (refreshDebugLogPanelEnabledState()) {
        ensureBody();
      } else {
        controller.remove();
      }
    },
    remove() {
      if (body) clearPendingDebugLogPanelEntries(body);
      targetDocument.getElementById(debugLogPanelId)?.remove();
      body = undefined;
    }
  };
  targetDocument.addEventListener(debugLogPanelEntryEvent, (event) => {
    try {
      const entry = (event as CustomEvent).detail;
      if (entry && entry.level in debugLogPanelLevelRank && typeof entry.prefix === 'string') {
        controller.append(entry.level, entry.prefix, entry.detail, entry.textDetail, entry.meta);
      }
    } catch {
      // Ignore malformed diagnostic events.
    }
  });
  targetDocument.addEventListener(debugLogPanelSyncEvent, () => controller.sync());
  return controller;
}

async function copyDebugLogPanelText(text: string, targetDocument: Document) {
  if (!text) {
    return false;
  }

  try {
    await navigator.clipboard.writeText(text);
    return true;
  } catch {
    const textarea = targetDocument.createElement('textarea');
    textarea.value = text;
    textarea.setAttribute('readonly', 'true');
    textarea.style.position = 'fixed';
    textarea.style.left = '-9999px';
    textarea.style.top = '0';
    (targetDocument.body || targetDocument.documentElement).appendChild(textarea);
    textarea.select();

    try {
      return targetDocument.execCommand('copy');
    } finally {
      textarea.remove();
    }
  }
}

function bindDebugLogPanelDrag(panel: HTMLElement, header: HTMLElement, targetDocument: Document) {
  if ((panel as HTMLElement & { __cxDebugLogPanelDragBound?: boolean }).__cxDebugLogPanelDragBound) {
    return;
  }

  (panel as HTMLElement & { __cxDebugLogPanelDragBound?: boolean }).__cxDebugLogPanelDragBound = true;
  header.addEventListener('pointerdown', (event) => {
    if (event.button !== 0 || (event.target as HTMLElement | null)?.closest('button')) {
      return;
    }

    const rect = panel.getBoundingClientRect();
    const startX = event.clientX;
    const startY = event.clientY;
    const startLeft = rect.left;
    const startTop = rect.top;
    const viewport = targetDocument.defaultView ?? window;

    const onMove = (moveEvent: PointerEvent) => {
      const maxLeft = Math.max(viewport.innerWidth - rect.width - 8, 8);
      const maxTop = Math.max(viewport.innerHeight - rect.height - 8, 8);
      const nextLeft = Math.min(Math.max(startLeft + moveEvent.clientX - startX, 8), maxLeft);
      const nextTop = Math.min(Math.max(startTop + moveEvent.clientY - startY, 8), maxTop);
      panel.style.left = `${nextLeft}px`;
      panel.style.top = `${nextTop}px`;
      panel.style.right = 'auto';
      panel.style.bottom = 'auto';
    };

    const onUp = () => {
      viewport.removeEventListener('pointermove', onMove);
      viewport.removeEventListener('pointerup', onUp);
      viewport.removeEventListener('pointercancel', onUp);
    };

    event.preventDefault();
    try {
      header.setPointerCapture?.(event.pointerId);
    } catch {
      // Window listeners can still handle a pointer without capture.
    }
    viewport.addEventListener('pointermove', onMove);
    viewport.addEventListener('pointerup', onUp);
    viewport.addEventListener('pointercancel', onUp);
  });
}

function ensureDebugLogPanel() {
  if (!isDebugLogPanelOwnerWindow()) {
    return undefined;
  }

  if (!isDebugLogPanelEnabled()) {
    removeDebugLogPanel();
    return undefined;
  }

  const targetDocument = getDebugLogPanelDocument();
  if (!targetDocument) {
    return undefined;
  }
  const existingPanel = targetDocument.getElementById(debugLogPanelId);
  const existingBody = existingPanel?.querySelector<HTMLElement>('[data-cx-debug-log-panel-body="true"]');
  if (existingBody) {
    return existingBody;
  }

  const panel = targetDocument.createElement('div');
  panel.id = debugLogPanelId;
  panel.style.position = 'fixed';
  panel.style.right = '16px';
  panel.style.bottom = '16px';
  panel.style.width = 'min(560px, calc(100vw - 32px))';
  panel.style.maxHeight = '48vh';
  panel.style.zIndex = String(debugLogPanelZIndex);
  panel.style.display = 'flex';
  panel.style.flexDirection = 'column';
  panel.style.borderRadius = '12px';
  panel.style.overflow = 'hidden';
  panel.style.background = '#1c1c1c';
  panel.style.color = '#f2f2f2';
  panel.style.boxShadow = '0 8px 24px rgba(0,0,0,0.22)';
  panel.style.border = '1px solid rgba(255,255,255,0.16)';
  panel.style.fontFamily = 'Consolas, "SFMono-Regular", Menlo, monospace';
  panel.style.fontSize = '12px';
  panel.style.lineHeight = '1.45';

  const header = targetDocument.createElement('div');
  header.style.display = 'flex';
  header.style.alignItems = 'center';
  header.style.justifyContent = 'space-between';
  header.style.gap = '8px';
  header.style.padding = '8px 10px';
  header.style.background = '#292929';
  header.style.borderBottom = '1px solid rgba(255,255,255,0.12)';
  header.style.cursor = 'move';
  header.style.userSelect = 'none';
  header.style.touchAction = 'none';
  header.style.flexShrink = '0';
  header.dataset.cxDebugLogPanelDragHandle = 'true';

  const title = targetDocument.createElement('div');
  title.textContent = '超星学习助手';
  title.style.fontWeight = '700';
  title.style.letterSpacing = '0.02em';

  const controls = targetDocument.createElement('div');
  controls.style.display = 'flex';
  controls.style.gap = '6px';

  const clearButton = targetDocument.createElement('button');
  clearButton.type = 'button';
  clearButton.textContent = '清空';
  clearButton.style.border = '1px solid rgba(255,255,255,0.22)';
  clearButton.style.borderRadius = '6px';
  clearButton.style.background = 'rgba(255,255,255,0.08)';
  clearButton.style.color = '#f2f2f2';
  clearButton.style.cursor = 'pointer';
  clearButton.style.padding = '5px 10px';
  clearButton.style.minHeight = '32px';

  const copyButton = targetDocument.createElement('button');
  copyButton.type = 'button';
  copyButton.textContent = '复制';
  copyButton.style.border = clearButton.style.border;
  copyButton.style.borderRadius = clearButton.style.borderRadius;
  copyButton.style.background = clearButton.style.background;
  copyButton.style.color = clearButton.style.color;
  copyButton.style.cursor = clearButton.style.cursor;
  copyButton.style.padding = clearButton.style.padding;
  copyButton.style.minHeight = clearButton.style.minHeight;

  const hideButton = targetDocument.createElement('button');
  hideButton.type = 'button';
  hideButton.textContent = '隐藏';
  hideButton.style.border = clearButton.style.border;
  hideButton.style.borderRadius = clearButton.style.borderRadius;
  hideButton.style.background = clearButton.style.background;
  hideButton.style.color = clearButton.style.color;
  hideButton.style.cursor = clearButton.style.cursor;
  hideButton.style.padding = clearButton.style.padding;
  hideButton.style.minHeight = clearButton.style.minHeight;

  const debugLogPanelBody = targetDocument.createElement('div');
  debugLogPanelBody.dataset.cxDebugLogPanelBody = 'true';
  debugLogPanelBody.style.overflowY = 'auto';
  debugLogPanelBody.style.minHeight = '0';
  debugLogPanelBody.style.padding = '8px 10px';
  debugLogPanelBody.style.display = 'flex';
  debugLogPanelBody.style.flexDirection = 'column';
  debugLogPanelBody.style.gap = '8px';

  clearButton.addEventListener('click', () => {
    clearPendingDebugLogPanelEntries(debugLogPanelBody);
    debugLogPanelBody.replaceChildren();
  });
  copyButton.addEventListener('click', async () => {
    const copied = await copyDebugLogPanelText(collectDebugLogPanelText(debugLogPanelBody), targetDocument);
    copyButton.textContent = copied ? '已复制' : '无日志';
    window.setTimeout(() => {
      copyButton.textContent = '复制';
    }, 1500);
  });
  hideButton.addEventListener('click', () => {
    panel.style.display = 'none';
  });

  controls.append(copyButton, clearButton, hideButton);
  header.append(title, controls);
  bindDebugLogPanelDrag(panel, header, targetDocument);
  panel.append(header, debugLogPanelBody);
  (targetDocument.body || targetDocument.documentElement).appendChild(panel);

  return debugLogPanelBody;
}

function appendDebugLogPanelEntry(
  level: DebugLogLevel,
  prefix: string,
  detail?: Record<string, unknown>,
  textDetail?: string,
  meta?: DebugMeta
) {
  try {
    const controller = getDebugLogPanelController();
    if (controller) {
      controller.append(level, prefix, detail, textDetail, meta);
      return;
    }

    const entry = {
      level,
      prefix,
      detail,
      textDetail,
      meta
    };
    if (dispatchDebugLogPanelOwnerEvent(debugLogPanelEntryEvent, entry)) {
      return;
    }
    queueOrSendDebugLogPanelEntry(entry);
  } catch {
    // Debug UI must never break the automation flow.
  }
}

type DebugMeta = {
  correlationId?: string;
  throttleKey?: string;
  throttleMs?: number;
};

function logDebug(
  level: DebugConsoleLogLevel,
  label: string,
  detail?: Record<string, unknown>,
  textDetail?: string,
  meta?: DebugMeta
) {
  if (level === 'info' && meta?.throttleKey && shouldSkipThrottledDebugLog(meta.throttleKey, meta.throttleMs)) {
    return;
  }

  const prefix = `[Chaoxing Plus][${nextDebugSequence()}] ${label}`;
  const enrichedDetail = meta?.correlationId ? { correlationId: meta.correlationId, ...(detail ?? {}) } : (detail ?? {});
  $console[level](prefix, enrichedDetail);
  appendDebugLogPanelEntry(level, prefix, enrichedDetail, textDetail, meta);
  if (textDetail) {
    const withCorrelation = meta?.correlationId ? `${textDetail} correlationId=${meta.correlationId}` : textDetail;
    $console[level](`${prefix} ${withCorrelation}`);
  }
}

function buildChapterCorrelationId(chapterStayKey: string, extra?: Record<string, string | undefined>) {
  const normalizedChapterStayKey = chapterStayKey || 'unknown-chapter';
  const targetJobId = extra?.targetJobId || 'unknown-job';
  const jobName = extra?.jobName || 'unknown-name';
  return `chapterStayKey=${normalizedChapterStayKey}|targetJobId=${targetJobId}|jobName=${jobName}`;
}

function settingsMethods() {
  return (CommonProject.scripts.settings.methods?.call({} as any) ?? {}) as {
    getWorkOptions?: () => CommonWorkOptions;
    notificationBySetting?: (content: string) => void;
  };
}

function renderMethods() {
  return (CommonProject.scripts.render.methods?.call({} as any) ?? {}) as {
    pin?: (script?: unknown) => void;
    normal?: () => void;
    minimize?: () => void;
  };
}

function appsMethods() {
  return (CommonProject.scripts.apps.methods?.call({} as any) ?? {}) as {
    searchAnswerInCaches?: <T>(
      title: string,
      provider: () => Promise<T>,
      mode?: 'normal' | 'deep',
      identity?: { type?: string; options?: string[] | string }
    ) => Promise<T>;
    addQuestionCacheFromWorkResult?: (
      result: unknown,
      mode?: 'normal' | 'deep',
      identity?: { type?: string; options?: string[] | string }
    ) => void;
  };
}

function workResultsMethods() {
  return (CommonProject.scripts.workResults.methods?.call({} as any) ?? {}) as {
    init?: (opts?: { questionPositionSyncHandlerType?: 'cx' }) => void;
    setResults?: (results: unknown) => void;
    appendResults?: (results: unknown) => void;
    updateWorkStateByResults?: (results: unknown) => void;
    patchResult?: (index: number, patch: Partial<SimplifyWorkResult>) => void;
    getResults?: () => SimplifyWorkResult[];
    refresh?: () => void;
    setRuntimeControls?: (controls: {
      ownerDocument?: Document;
      isRunning: () => boolean;
      isStopped: () => boolean;
      stop: () => void;
      continuate: () => void;
      retryQuestion: (index: number, resetAnswer?: boolean) => Promise<SimplifyWorkResult | undefined>;
      canRetryQuestion?: (index: number) => boolean;
      clearAnswers?: () => void | Promise<void>;
      authorizeReset?: () => Promise<void>;
      prepareReset?: () => void | Promise<void>;
      getQuestions?: () => SimplifyWorkResult[];
    }) => void;
    clearRuntimeControls?: () => void;
    createWorkResultsPanel?: () => HTMLElement;
  };
}

function clearWorkResultsOnPageLoad() {
  workResultsMethods().clearRuntimeControls?.();
  workResultsMethods().setResults?.([]);
}

function replaceCurrentWorkResults(results: SimplifyWorkResult[]) {
  const currentResults = workResultsMethods().getResults?.() ?? [];
  const currentBatchStart = Math.max(0, currentResults.length - results.length);
  workResultsMethods().setResults?.([...currentResults.slice(0, currentBatchStart), ...results]);
}

function isTikuWorkAllowed() {
  const { baseurl, key } = getStoredTikuAdapterConfig();
  return hasTikuAgreement(resolveTikuAdapterBaseUrl(baseurl), key.trim());
}

async function requireTikuWorkAgreement() {
  if (!(await isTikuWorkAllowed())) throw new Error(AGREEMENT_REQUIRED_MESSAGE);
}

async function allowTikuWork() {
  if (await isTikuWorkAllowed()) return true;
  $message.warn(AGREEMENT_REQUIRED_MESSAGE);
  return false;
}

function getWorkOptions(): CommonWorkOptions {
  return settingsMethods().getWorkOptions?.() ?? defaultWorkOptions;
}

function reportExamStartupFailure(error: unknown) {
  logDebug('warn', '考试页面初始化失败', { message: error instanceof Error ? error.message : String(error) });
  showTopCenterNotice('考试答题未能启动，请刷新页面后重试。', { duration: 5000, tone: 'warning' });
}

async function startBrowserExam(entry: 'answering' | 'preview') {
  const startDocument = document;
  const initialUrl = location.href;
  const isCurrent = () => window.document === startDocument && location.href === initialUrl;
  const inherited = entry === 'preview' && await requestExamPreviewConfirmation('consume');
  if (!isCurrent()) return;
  const logDenied = () => {
    reportBrowserExamDiagnostic({ event: 'entry-skipped', entry, reason: 'agreement-required' });
    if (isCurrent()) showTopCenterNotice('请先配置题库并同意当前用户协议，再刷新考试页。', { duration: 5000, tone: 'warning' });
  };
  if (runtimeStore.get<boolean>('cx.new.study.enableAnswer', true) === false
    || !getStoredTikuAdapterConfig().key.trim()) {
    reportBrowserExamDiagnostic({ event: 'entry-skipped', entry, reason: 'auto-answer-disabled' });
    return;
  }
  if (!(await allowTikuWork())) return logDenied();
  if (!isCurrent()) return;
  const question = await waitForElement(() => isCurrent() ? queryWorkOrExamQuestionRoots()[0] : undefined, {
    timeout_seconds: 5, check_period_ms: 100
  });
  if (!isCurrent()) return;
  if (!question) {
    reportBrowserExamDiagnostic({ event: 'entry-skipped', entry, reason: 'no-questions' });
    return;
  }

  if (getTabAnswerPauseController().isPaused()) reportBrowserExamDiagnostic({ event: 'countdown-paused' });
  await waitForTabAnswerContinue(startDocument);
  if (!isCurrent()) return;
  clearWorkResultsOnPageLoad();
  if (inherited) {
    reportBrowserExamDiagnostic({ event: 'countdown-inherited' });
  } else {
    reportBrowserExamDiagnostic({ event: 'countdown-started' });
    const accepted = await showAutoAnswerCountdown();
    if (!isCurrent()) return;
    reportBrowserExamDiagnostic({ event: 'countdown-ended', accepted });
    if (!accepted) {
      getTabAnswerPauseController().setPaused(true);
      return;
    }
  }
  await waitForTabAnswerContinue(startDocument);
  if (!(await allowTikuWork())) return logDenied();
  if (!isCurrent() || getTabAnswerPauseController().isPaused()) return;
  if (entry === 'answering') {
    await openExamPreviewOrStartStepwise(true);
  } else {
    const workOptions = getWorkOptions();
    commonWork(CXProject.scripts.work, {
      workerProvider: (opts) => workOrExam('exam', { ...opts, preview_mode: true, examConfirmed: true })
    }, workOptions);
  }
}

function findExamPreviewControl() {
  return Array.from(document.querySelectorAll<HTMLElement>('[onclick]')).find((element) =>
    /^\s*topreview\s*\(\s*\)\s*;?\s*$/.test(element.getAttribute('onclick') ?? '')
    && !element.matches(':disabled,[disabled],[aria-disabled="true"]')
    && element.getClientRects().length > 0
    && getComputedStyle(element).visibility === 'visible'
  );
}

async function openExamPreviewOrStartStepwise(browserExam = false) {
  const pageWindow = $gm.unsafeWindow as Window & { topreview?: () => unknown };
  const initialUrl = location.href;
  let leaving = false;
  const onLeave = () => { leaving = true; };
  const stillOnExamPage = () => !leaving && location.href === initialUrl;
  const previewForbidden = () => document.querySelector('.mark_info')?.textContent?.includes('不允许整卷预览');
  window.addEventListener('pagehide', onLeave, { once: true });

  try {
    const readyBy = Date.now() + 5000;
    while (stillOnExamPage() && !previewForbidden()
      && !(browserExam ? findExamPreviewControl() : typeof pageWindow.topreview === 'function')
      && Date.now() < readyBy) {
      await sleep(100);
    }
    if (!stillOnExamPage()) return;

    if (!previewForbidden()) {
      if (browserExam) {
        await waitForTabAnswerContinue();
        if (!stillOnExamPage() || getTabAnswerPauseController().isPaused()) return;
      }
      const previewControl = previewForbidden() ? undefined : findExamPreviewControl();
      const hasPageFunction = !browserExam && !previewForbidden() && typeof pageWindow.topreview === 'function';
      if (hasPageFunction || previewControl) {
        const remembered = browserExam && await requestExamPreviewConfirmation('remember');
        if (browserExam) {
          if (!(await allowTikuWork())) {
            if (remembered) await requestExamPreviewConfirmation('discard');
            reportBrowserExamDiagnostic({ event: 'entry-skipped', entry: 'answering', reason: 'agreement-required' });
            return;
          }
          if (!stillOnExamPage() || getTabAnswerPauseController().isPaused() || previewForbidden()
            || findExamPreviewControl() !== previewControl) {
            if (remembered) await requestExamPreviewConfirmation('discard');
            return;
          }
          reportBrowserExamDiagnostic({ event: 'preview-requested' });
        }
        $message.info('正在打开整卷预览。');
        let previewFailed = false;
        try {
          if (hasPageFunction && typeof pageWindow.topreview === 'function') {
            void Promise.resolve(pageWindow.topreview()).catch(() => { previewFailed = true; });
          } else {
            previewControl?.click();
          }
        } catch {
          previewFailed = true;
        }

        // The native handler saves the current question before navigating.
        const navigationDeadline = Date.now() + 8000;
        while (stillOnExamPage() && !previewFailed && Date.now() < navigationDeadline) {
          await sleep(100);
        }
        if (remembered && stillOnExamPage()) await requestExamPreviewConfirmation('discard');
      }
    }
    if (!stillOnExamPage()) return;

    if (queryWorkOrExamQuestionRoots().length === 0) {
      if (browserExam) reportBrowserExamDiagnostic({ event: 'entry-skipped', entry: 'answering', reason: 'no-questions' });
      $message.warn('整卷预览未打开，当前页面也没有可识别的题目。');
      return;
    }
    if (browserExam && !(await allowTikuWork())) {
      reportBrowserExamDiagnostic({ event: 'entry-skipped', entry: 'answering', reason: 'agreement-required' });
      return;
    }
    $message.warn(previewForbidden() ? '当前考试禁止整卷预览，将按逐题模式运行。' : '整卷预览未打开，将按逐题模式运行。');
    const workOptions = getWorkOptions();
    commonWork(CXProject.scripts.work, {
      start_delay_seconds: browserExam ? 0 : workOptions.searchDelaySeconds,
      enable_control_panel: true,
      workerProvider: (opts) => {
        if (stillOnExamPage()) workOrExam('exam', { ...opts, preview_mode: false, examConfirmed: browserExam });
      }
    }, workOptions);
  } finally {
    window.removeEventListener('pagehide', onLeave);
  }
}

function hasAnyResolvedSearchResults(searchInfos: SearchInformation[]) {
  return searchInfos.some((info) => info.results.length > 0);
}

type TikuAdapterBalanceTrackedWorker = {
  emit: (event: 'stop' | 'continuate') => unknown;
  once: (event: 'done' | 'close', listener: () => void) => unknown;
  on?: (event: 'start' | 'settled' | 'close', listener: () => void) => unknown;
  off?: (event: 'start' | 'settled' | 'close', listener: () => void) => unknown;
  opts?: { beforeSearch?: (ctx: any, signal: AbortSignal) => unknown };
  isStop?: boolean;
  isClose?: boolean;
  __chaoxingPlusTabPauseRelease?: () => void;
};

const tikuAdapterBalanceRecoveryState = {
  workers: new Set<TikuAdapterBalanceTrackedWorker>(),
  promise: undefined as Promise<boolean> | undefined,
  paused: false,
  reason: 'balance' as 'balance' | 'quota',
  config: undefined as ReturnType<typeof getStoredTikuAdapterConfig> | undefined
};

function trackTikuAdapterWorker<T extends TikuAdapterBalanceTrackedWorker>(worker: T, retainUntilReleased = false): T {
  tikuAdapterBalanceRecoveryState.workers.add(worker);
  const cleanup = () => tikuAdapterBalanceRecoveryState.workers.delete(worker);
  if (!retainUntilReleased) {
    worker.once('done', cleanup);
  }
  worker.once('close', cleanup);
  if (worker.opts && worker.on && !worker.__chaoxingPlusTabPauseRelease
    && typeof getTabAnswerPauseController === 'function') {
    const controller = getTabAnswerPauseController();
    const options = worker.opts;
    const beforeSearch = options.beforeSearch;
    let unsubscribe: (() => void) | undefined;
    let stoppedByTab = false;
    let released = false;
    const synchronize = () => {
      if (worker.isClose || released) return;
      if (controller.isPaused()) {
        stoppedByTab = true;
        worker.isStop = true;
        worker.emit('stop');
      } else if (tikuAdapterBalanceRecoveryState.paused) {
        worker.isStop = true;
        worker.emit('stop');
      } else if (stoppedByTab) {
        stoppedByTab = false;
        if (tikuAdapterBalanceRecoveryState.paused) worker.isStop = true;
        else { worker.isStop = false; worker.emit('continuate'); }
      }
    };
    const start = () => {
      if (released || worker.isClose) return;
      tikuAdapterBalanceRecoveryState.workers.add(worker);
      if (!unsubscribe) unsubscribe = controller.subscribe(synchronize);
      synchronize();
    };
    const settled = () => {
      unsubscribe?.();
      unsubscribe = undefined;
      if (!retainUntilReleased) cleanup();
    };
    const gatedBeforeSearch = async function (this: unknown, ctx: any, signal: AbortSignal) {
      const ownerDocument = ctx.root?.ownerDocument ?? document;
      await waitForTabAnswerContinue(ownerDocument, signal);
      await beforeSearch?.call(this, ctx, signal);
      await waitForTabAnswerContinue(ownerDocument, signal);
    };
    const release = () => {
      released = true;
      settled();
      worker.off?.('start', start);
      worker.off?.('settled', settled);
      worker.off?.('close', release);
      if (options.beforeSearch === gatedBeforeSearch) options.beforeSearch = beforeSearch;
      delete worker.__chaoxingPlusTabPauseRelease;
    };
    options.beforeSearch = gatedBeforeSearch;
    worker.__chaoxingPlusTabPauseRelease = release;
    worker.on('start', start);
    worker.on('settled', settled);
    worker.on('close', release);
    start();
  }
  return worker;
}

function untrackTikuAdapterWorker(worker: TikuAdapterBalanceTrackedWorker) {
  worker.__chaoxingPlusTabPauseRelease?.();
  tikuAdapterBalanceRecoveryState.workers.delete(worker);
}

function stopTikuAdapterWorkers() {
  tikuAdapterBalanceRecoveryState.workers.forEach((worker) => {
    if (worker.opts) worker.isStop = true;
    worker.emit('stop');
  });
  workResultsMethods().refresh?.();
}

function continueTikuAdapterWorkers() {
  const tabPaused = typeof getTabAnswerPauseController === 'function' && getTabAnswerPauseController().isPaused();
  if (!tabPaused && !tikuAdapterBalanceRecoveryState.paused) tikuAdapterBalanceRecoveryState.workers.forEach((worker) => {
    if (worker.opts) worker.isStop = false;
    worker.emit('continuate');
  });
  workResultsMethods().refresh?.();
}

async function requestTikuAdapterBalanceRecovery(
  config = tikuAdapterBalanceRecoveryState.config ?? getStoredTikuAdapterConfig()
) {
  if (!tikuAdapterBalanceRecoveryState.paused) {
    return true;
  }

  if (!tikuAdapterBalanceRecoveryState.promise) {
    tikuAdapterBalanceRecoveryState.promise = (async () => {
      const confirmed = await $modal.confirm({
        content: tikuAdapterBalanceRecoveryState.reason === 'quota'
          ? '当前 Key 额度已用尽或本次请求将超额，当前页面答题已暂停。请调整额度或更换 Key 后，再确认继续。'
          : '当前账号余额不足，当前页面答题已暂停。充值完成后，请点击“已充值，继续答题”。',
        confirmButtonText: tikuAdapterBalanceRecoveryState.reason === 'quota' ? '已调整额度或更换 Key，继续答题' : '已充值，继续答题',
        cancelButtonText: '继续暂停'
      });
      if (!confirmed) {
        workResultsMethods().refresh?.();
        return false;
      }

      resetTikuAdapterBalanceGuard(config);
      tikuAdapterBalanceRecoveryState.paused = false;
      tikuAdapterBalanceRecoveryState.reason = 'balance';
      tikuAdapterBalanceRecoveryState.config = undefined;
      continueTikuAdapterWorkers();
      return true;
    })().finally(() => {
      tikuAdapterBalanceRecoveryState.promise = undefined;
    });
  }

  return tikuAdapterBalanceRecoveryState.promise;
}

async function allowTikuAdapterRetryAfterBalanceRecovery() {
  return !tikuAdapterBalanceRecoveryState.paused || requestTikuAdapterBalanceRecovery();
}

async function waitForTikuAdapterBalanceRecovery() {
  if (!tikuAdapterBalanceRecoveryState.paused) {
    return;
  }

  await new Promise<void>((resolve) => {
    const interval = setInterval(() => {
      if (!tikuAdapterBalanceRecoveryState.paused) {
        clearInterval(interval);
        resolve();
      }
    }, 200);
  });
}

const manualAnswerDeclinedKey = '__chaoxing_plus_manual_answer_declined__';
const manualAnswerDeclinedAttribute = 'data-chaoxing-plus-manual-answer-declined';
const manualAnswerDecisionAttribute = 'data-chaoxing-plus-manual-answer-decision';
const manualAnswerDecisionEvent = 'chaoxing-plus:manual-answer-decision';
const manualAnswerDecisionWaitMs = 60 * 60 * 1000;
let manualAnswerDeclinedInMemory = false;
let manualAnswerDecisionPromise: Promise<boolean> | undefined;
let courseSession: CourseSession | undefined;
let lastStudyOptions: StudyOptions | undefined;
let activeStudyRuns = 0;
let resumingStudy = false;

async function waitForTabAnswerContinue(ownerDocument: Document = document, signal?: AbortSignal) {
  const controller = getTabAnswerPauseController();
  const checkCurrentDocument = () => {
    if (ownerDocument.defaultView?.document !== ownerDocument) throw new Error('答题页面已切换。');
    if (signal?.aborted) throw new Error('答题等待已取消。');
  };
  checkCurrentDocument();
  while (controller.isPaused()) {
    checkCurrentDocument();
    await sleep(100);
  }
  checkCurrentDocument();
}

function trackStudyTurn(opts: StudyOptions) {
  lastStudyOptions = opts;
  activeStudyRuns++;
  return () => { activeStudyRuns = Math.max(0, activeStudyRuns - 1); };
}

async function resumeCurrentStudy() {
  if (resumingStudy) return;
  resumingStudy = true;
  try {
    if (courseSession && !await courseSession.resumeManualDecision()) return;
    manualAnswerDeclinedInMemory = false;
    try {
      const root = topWindow.document.documentElement;
      delete (topWindow as unknown as Record<string, unknown>)[manualAnswerDeclinedKey];
      root.removeAttribute(manualAnswerDeclinedAttribute);
      root.setAttribute(manualAnswerDecisionAttribute, 'accepted');
      const context = getDeferredChapterContext();
      for (const task of Object.values(context.state.tasks)) {
        if (task.tabKey === context.tabKey && task.state === 'deferred'
          && (task.pauseReason === 'saved' || task.pauseReason === 'manual')) delete task.pauseReason;
      }
      saveDeferredChapterContext(context);
      courseSession?.persist();
    } catch { /* Cross-origin decisions are coordinated by the course owner. */ }
    if (lastStudyOptions && activeStudyRuns === 0) void study(lastStudyOptions).catch((error) => $console.error(error));
  } finally { resumingStudy = false; }
}

function showAutoAnswerCountdown() {
  const raw = Number(getWindowsRuntimeSetting('answer-countdown', 5));
  const seconds = Number.isFinite(raw) ? Math.max(0, Math.min(3600, raw)) : 5;
  return $modal.confirm({
    content: `${seconds === 0 ? '点击“立即自动答题”后' : `${seconds} 秒后`}开始自动答题。你可以立即进入自动答题，或取消后暂停程序改为手动答题。`,
    confirmButtonText: '立即自动答题', cancelButtonText: '手动答题',
    timer: seconds > 0 ? seconds * 1000 : undefined, timerProgressBar: seconds > 0, defaultConfirmed: seconds > 0,
    allowOutsideClick: false, allowEscapeKey: false
  });
}

function initializeAnswerSession() {
  const initialDocument = document;
  courseSession = initializeCourseSession(window, {
    ownerWindow: topWindow,
    noDiskWrite: () => getWindowsRuntimeSetting<boolean>('no-disk-write', false),
    confirm: showAutoAnswerCountdown
  });
  const controller = getTabAnswerPauseController();
  const unsubscribe = controller.subscribe(() => {
    if (window.document === initialDocument && !controller.isPaused()) void resumeCurrentStudy().catch((error) => $console.error(error));
  });
  const onContinue = () => {
    if (window.document === initialDocument) void resumeCurrentStudy().catch((error) => $console.error(error));
  };
  document.addEventListener('chaoxing-plus:answer-continuate', onContinue);
  window.addEventListener('pagehide', () => {
    unsubscribe();
    initialDocument.removeEventListener('chaoxing-plus:answer-continuate', onContinue);
    lastStudyOptions = undefined;
  }, { once: true });
}

type ManualAnswerDecision = 'pending' | 'accepted' | 'declined';

function readManualAnswerDecision(): ManualAnswerDecision | undefined {
  try {
    const value = topWindow.document.documentElement?.getAttribute(manualAnswerDecisionAttribute);
    return value === 'pending' || value === 'accepted' || value === 'declined' ? value : undefined;
  } catch {
    return undefined;
  }
}

function publishManualAnswerDecision(decision: ManualAnswerDecision | undefined) {
  try {
    const root = topWindow.document.documentElement;
    if (!root) return;
    if (decision) {
      root.setAttribute(manualAnswerDecisionAttribute, decision);
    } else {
      root.removeAttribute(manualAnswerDecisionAttribute);
    }
    root.dispatchEvent(new Event(manualAnswerDecisionEvent));
  } catch {
    // Ignore restricted or not-yet-created top documents.
  }
}

function waitForManualAnswerDecision(): Promise<boolean> {
  const current = readManualAnswerDecision();
  if (current !== 'pending') return Promise.resolve(current === 'accepted');

  return new Promise((resolve) => {
    let settled = false;
    let interval: ReturnType<typeof setInterval> | undefined;
    let timeout: ReturnType<typeof setTimeout> | undefined;
    let root: HTMLElement | undefined;
    const finish = (decision: ManualAnswerDecision) => {
      if (settled) return;
      settled = true;
      if (interval) clearInterval(interval);
      if (timeout) clearTimeout(timeout);
      root?.removeEventListener(manualAnswerDecisionEvent, check);
      resolve(decision === 'accepted');
    };
    const check = () => {
      const decision = readManualAnswerDecision();
      if (decision === 'accepted' || decision === 'declined') finish(decision);
    };

    try {
      root = topWindow.document.documentElement ?? undefined;
      root?.addEventListener(manualAnswerDecisionEvent, check);
    } catch {
      root = undefined;
    }
    interval = setInterval(check, 100);
    timeout = setTimeout(() => finish('declined'), manualAnswerDecisionWaitMs);
    check();
  });
}

function hasManualAnswerDeclined() {
  if (manualAnswerDeclinedInMemory) return true;
  try {
    if ((topWindow as unknown as Record<string, unknown>)[manualAnswerDeclinedKey] === true) {
      return true;
    }
    return topWindow.document.documentElement?.hasAttribute(manualAnswerDeclinedAttribute) === true;
  } catch {
    return false;
  }
}

function rememberManualAnswerDeclined() {
  manualAnswerDeclinedInMemory = true;
  if (typeof getTabAnswerPauseController === 'function') getTabAnswerPauseController().setPaused(true);
  try {
    (topWindow as unknown as Record<string, unknown>)[manualAnswerDeclinedKey] = true;
    topWindow.document.documentElement?.setAttribute(manualAnswerDeclinedAttribute, 'true');
  } catch {
    // Keep the in-memory decision for restricted documents.
  }
  publishManualAnswerDecision('declined');
}

async function confirmBeforeAutoAnswer(
  worker: { emit: (event: 'stop' | 'continuate') => void },
  decisionScope?: { scope: { courseId: string; classId: string }; key: string }
) {
  if (isWindowsManualAnswerMode()) return true;
  if (getWindowsRuntimeSetting<boolean>('show-answer-dialog', true) === false) {
    return true;
  }
  if (typeof courseSession !== 'undefined' && courseSession) {
    const accepted = await courseSession.requestManualDecision(decisionScope?.scope, decisionScope?.key);
    if (!accepted) {
      worker.emit('stop');
      if (typeof getTabAnswerPauseController === 'function') getTabAnswerPauseController().setPaused(true);
      $message.warn({ content: '已暂停自动答题，请手动作答。', duration: 0 });
    }
    return accepted;
  }
  if (hasManualAnswerDeclined()) {
    worker.emit('stop');
    return false;
  }

  if (manualAnswerDecisionPromise) {
    const result = await manualAnswerDecisionPromise;
    if (!result) worker.emit('stop');
    return result;
  }

  const sharedDecision = readManualAnswerDecision();
  if (sharedDecision === 'declined') {
    rememberManualAnswerDeclined();
    worker.emit('stop');
    return false;
  }
  if (sharedDecision === 'pending') {
    const result = await waitForManualAnswerDecision();
    if (!result) {
      rememberManualAnswerDeclined();
      worker.emit('stop');
    }
    return result;
  }

  publishManualAnswerDecision('pending');

  const rawCountdown = Number(getWindowsRuntimeSetting('answer-countdown', 5));
  const countdown = Number.isFinite(rawCountdown) ? Math.max(0, Math.min(3600, rawCountdown)) : 5;
  const countdownLabel = countdown === 0 ? '点击“立即自动答题”后' : `${countdown} 秒后`;

  const decisionPromise = (async () => {
    const result = await $modal.confirm({
      content: `${countdownLabel}开始自动答题。你可以立即进入自动答题，或取消后暂停程序改为手动答题。`,
      confirmButtonText: '立即自动答题',
      cancelButtonText: '手动答题',
      timer: countdown > 0 ? countdown * 1000 : undefined,
      timerProgressBar: countdown > 0,
      defaultConfirmed: countdown > 0,
      allowOutsideClick: false,
      allowEscapeKey: false
    });

    if (!result) {
      rememberManualAnswerDeclined();
      $message.warn({ content: '已暂停自动答题，请手动作答。', duration: 0 });
      publishManualAnswerDecision('declined');
    } else {
      publishManualAnswerDecision('accepted');
      setTimeout(() => {
        if (readManualAnswerDecision() === 'accepted') publishManualAnswerDecision(undefined);
      }, 1000);
    }
    return result;
  })();
  manualAnswerDecisionPromise = decisionPromise;

  try {
    const result = await decisionPromise;
    if (!result) worker.emit('stop');
    return result;
  } finally {
    if (manualAnswerDecisionPromise === decisionPromise) {
      manualAnswerDecisionPromise = undefined;
    }
  }
}

const manualAnswerRequiredMessage = '检测到题目但当前无法安全自动作答，请手动处理。';
const aiFallbackNoAnswerMessage = 'AI 兜底未返回可用答案。';

/**
 * 记录 tikuAdapter 返回的管理员提示（例如「AI 模型未配置价格」）。
 *
 * 这些提示必须**只对管理员可见**：这里统一写入调试日志面板，
 * 而调试日志面板默认关闭、只有部署方管理员会打开，
 * 普通用户既看不到面板，也不会收到任何弹窗/提示/错题信息。
 */
function logTikuAdapterWarnings(warnings: string[], source: string) {
  warnings.forEach((warning) => {
    // logDebug 仅在调试日志面板开启时才会真正落到面板里。
    logDebug('warn', '题库管理提示', { source, warning }, warning);
  });
}

/**
 * 把查题结果的转发 + 管理提示记录包在一起，供各条搜题链路复用。
 *
 * 这里刻意保持「只记录日志」：返回值原样透传，绝不修改答案、错误或结果条数，
 * 因此普通用户拿到的内容与改动前完全一致。
 *
 * 除日志外还顺手处理搜题响应里的故障公告（`announcements`，仅 `kind=incident`）。
 *
 * ⚠️ `maybeShowIncidentAnnouncements` **必须是同步函数**（内部用 `void $modal.alert`
 * 把弹窗挂到后台）。这里的 `await` 只多一个 microtask；它存在的意义是把「被改成
 * 阻塞弹窗」变成可测的：一旦实现里把 `void` 换成 `await`，函数就返回 pending
 * promise，这里的 await 会立刻卡住，搜题结果再也填不出去。
 */
async function withTikuAdapterAdminWarnings(
  searchInfos: SearchInformation[] | Promise<SearchInformation[]>
): Promise<SearchInformation[]> {
  const resolvedInfos = await searchInfos;
  logTikuAdapterWarnings(collectTikuAdapterWarnings(resolvedInfos), 'search');
  await maybeShowIncidentAnnouncements(resolvedInfos);
  return resolvedInfos;
}

async function notifyTikuAdapterInsufficientBalance(searchInfos: SearchInformation[]) {
  const insufficientBalance = hasInsufficientBalanceError(searchInfos);
  if (!insufficientBalance && !hasAccessTokenQuotaError(searchInfos)) return false;
  tikuAdapterBalanceRecoveryState.reason = insufficientBalance ? 'balance' : 'quota';
  const config = getStoredTikuAdapterConfig();
  tikuAdapterBalanceRecoveryState.paused = true;
  tikuAdapterBalanceRecoveryState.config = config;
  stopTikuAdapterWorkers();
  await requestTikuAdapterBalanceRecovery(config);
  return true;
}

function notifyManualAnswerRequired(results: RetryFailureSnapshot[]) {
  const requiresManualAnswer = results.some((result) =>
    !result.result?.finish && [result.error, ...(result.ctx?.searchInfos ?? []).map((info) => info.error)]
      .some((error) => error?.includes(aiFallbackNoAnswerMessage))
  );
  if (!requiresManualAnswer) {
    return;
  }

  showTopCenterNotice(manualAnswerRequiredMessage, { duration: 0, tone: 'warning' });
  $message.warn({ content: manualAnswerRequiredMessage, duration: 0 });
  $console.warn(manualAnswerRequiredMessage);
}

function serializeSearchDebugDetail(infos: SearchInformation[]): string {
  try {
    return JSON.stringify(
      infos.map((info) => ({
        name: info.name,
        error: info.error,
        response: info.response,
        resultCount: Array.isArray(info.results) ? info.results.length : 0
      }))
    );
  } catch {
    return infos.map((info) => String(info.error || '')).filter(Boolean).join('; ');
  }
}

function reportSearchOutcome(
  kind: 'search' | 'ai-fallback',
  infos: SearchInformation[],
  startedAt: number
) {
  const durationMs = Math.max(0, Date.now() - startedAt);
  const debugMode = isWinHostDebugMode();
  const rawDetail = debugMode ? serializeSearchDebugDetail(infos) : undefined;
  const answerCount = infos.reduce(
    (sum, info) => sum + (Array.isArray(info.results) ? info.results.filter((item) => Boolean(item && item.answer)).length : 0),
    0
  );
  if (answerCount > 0) {
    reportSearchDiagnostic({ kind, status: 'ok', durationMs, count: answerCount, rawDetail });
    return;
  }
  const hasFailure = infos.some((info) => Boolean(info.error || info.response?.error));
  if (hasFailure) {
    reportSearchDiagnostic({
      kind,
      status: 'error',
      reason: classifySearchFailureReason(infos),
      durationMs,
      count: 0,
      rawDetail
    });
    return;
  }
  reportSearchDiagnostic({ kind, status: 'empty', reason: 'no-answer', durationMs, count: 0, rawDetail });
}

async function appendAIFallbackSearchInfos(
  searchInfos: SearchInformation[],
  workOptions: Pick<CommonWorkOptions, 'enableAIFallbackAnswer' | 'deepThinking' | 'aiFallbackFailureAction'>,
  payload: {
    title: string;
    type: string;
    optionsText: string;
    questionEvidence?: QuestionEvidence;
    fallbackEvidence?: () => Promise<QuestionEvidence>;
  }
) {
  if (await notifyTikuAdapterInsufficientBalance(searchInfos) || !workOptions.enableAIFallbackAnswer || hasAnyResolvedSearchResults(searchInfos)) {
    return searchInfos;
  }

  const aiStartedAt = Date.now();
  const fallbackEvidence = await payload.fallbackEvidence?.() ?? payload.questionEvidence;
  const fallbackInfos = await requestTikuAdapterAIFallback(getStoredTikuAdapterConfig(), {
    title: payload.title,
    type: payload.type,
    options: fallbackEvidence?.questionScreenshot
      ? imageOptionTexts(payload.optionsText.split('\n'), fallbackEvidence).join('\n')
      : payload.optionsText,
    questionEvidence: fallbackEvidence,
    deepThinking: workOptions.deepThinking === true
  });
  reportSearchOutcome('ai-fallback', fallbackInfos, aiStartedAt);
  const fallbackError = fallbackInfos[0]?.response?.error;
  await notifyTikuAdapterInsufficientBalance(fallbackInfos);

  if (fallbackError?.code === 'AI_UNAVAILABLE') {
    $console.warn('AI 兜底未配置，已跳过 AI 搜题');
    return searchInfos.concat(fallbackInfos);
  }

  if (hasAnyResolvedSearchResults(fallbackInfos)) {
    return searchInfos.concat(fallbackInfos);
  }

  if (fallbackError?.code === 'INSUFFICIENT_BALANCE' || fallbackError?.code === 'ACCESS_TOKEN_QUOTA_EXCEEDED') {
    if (workOptions.aiFallbackFailureAction === 'skip') {
      return searchInfos.concat(fallbackInfos);
    }
    throw new Error(fallbackInfos[0]?.error || fallbackError.message || 'AI 兜底请求已被账户预算限制，请处理提示后重试。');
  }

  return searchInfos.concat(fallbackInfos.map((info) => ({
    ...info,
    error: [info.error, aiFallbackNoAnswerMessage].filter(Boolean).join(' ')
  })));
}

function detectChapterRetakePrompt() {
  try {
    const popup = topWindow.document.querySelector<HTMLElement>('#workpop');
    if (!popup || popup.style.display === 'none') {
      return false;
    }

    const popupContent = topWindow.document.querySelector<HTMLElement>('#popcontent')?.textContent?.trim() ?? '';
    return popupContent.includes('未达到及格线') && popupContent.includes('请重做');
  } catch {
    return false;
  }
}

function clearChapterRetakePrompt() {
  try {
    const ok = topWindow.document.querySelector<HTMLElement>('#popok');
    if (ok) {
      triggerSyntheticClick(ok);
      ok.click();
    }
    (topWindow as Record<string, any>).$?.('#workpop')?.hide?.();
  } catch {
    // ignore retake popup close errors
  }
}

async function runRandomChoiceFallback(
  questionType: ReturnType<typeof getQuestionType>,
  options: HTMLElement[],
  workOptions: Pick<CommonWorkOptions, 'enableRandomFallbackAnswer'>,
  handler: (questionType: 'judgement' | 'single' | 'multiple', answer: string, option: HTMLElement | undefined) => Promise<void>
) {
  if (!workOptions.enableRandomFallbackAnswer) {
    return undefined;
  }

  if (questionType !== 'single' && questionType !== 'multiple' && questionType !== 'judgement') {
    return undefined;
  }

  if (options.length === 0) {
    return undefined;
  }

  const randomIndex = Math.floor(Math.random() * options.length);
  const option = options[randomIndex];
  await handler(questionType, option.innerText, option);
  $console.warn('未命中可用答案，已随机作答。');
  return { finish: true, randomFallback: true, randomIndex };
}

function toNumber(value: unknown, fallback: number): number {
  if (typeof value === 'number' && Number.isFinite(value)) return value;
  if (typeof value === 'string') {
    const parsed = parseFloat(value);
    if (Number.isFinite(parsed)) return parsed;
  }
  return fallback;
}

function toBoolean(value: unknown, fallback: boolean): boolean {
  return typeof value === 'boolean' ? value : fallback;
}

function toMode(value: unknown, fallback: StudyMode): StudyMode {
  return value === 'next' || value === 'job' || value === 'manually' ? value : fallback;
}

function buildStudyOptions(raw: Record<string, unknown>): StudyOptions {
  const automationFlags = resolveStudyAutomationFlags(raw);
  const answerTokenConfigured = Boolean(getStoredTikuAdapterConfig().key.trim());

  return {
    playbackRate: toNumber(raw.playbackRate, 1),
    volume: toNumber(raw.volume, 0),
    muteMedia: toBoolean(raw.muteMedia, true),
    videoQuizStrategy: raw.videoQuizStrategy === 'ignore' ? 'ignore' : 'random',
    mode: toMode(raw.mode, 'next'),
    restudy: toBoolean(raw.restudy, false),
    forceLearn: toBoolean(raw.forceLearn, false),
    backToFirstWhenFinish: toBoolean(raw.backToFirstWhenFinish, false),
    enableMedia: toBoolean(raw.enableMedia, true),
    enablePPT: toBoolean(raw.enablePPT, true),
    enableAnswer: answerTokenConfigured && automationFlags.enableAnswer,
    enableChapterTest: answerTokenConfigured && automationFlags.enableChapterTest,
    enableVisibleQuestionFallback: toBoolean(raw.enableVisibleQuestionFallback, true),
    enableHyperlink: toBoolean(raw.enableHyperlink, true),
    notifyWhenHasFaceRecognition: toBoolean(raw.notifyWhenHasFaceRecognition, true),
    workOptions: getWorkOptions()
  };
}

async function runDirectReadPageTask(): Promise<void> {
  const timing = parseInt(new URL(location.href).searchParams.get('timing')?.toString() || '60');

  if (document.querySelector('#reader')) {
    await waitForElement('.readerPager', { timeout_seconds: 20, check_period_ms: 500 });
    const jumper = document.querySelector<HTMLSelectElement>('#pagejump');
    if (!jumper) {
      $console.warn('未找到阅读翻页控件，无法自动完成长时阅读任务。');
      return;
    }

    const stepSeconds = timing + 3;
    $message.info({
      content: `正在学习长时阅读任务，请稍等，不要切换..（预计${stepSeconds * 3}秒）`,
      duration: stepSeconds * 3000
    });

    await sleep(stepSeconds * 1000);
    jumper.value = '5';
    jumper.dispatchEvent(new Event('change'));
    $console.log('已跳转正文页');

    await sleep(stepSeconds * 1000);
    jumper.value = '7';
    jumper.dispatchEvent(new Event('change'));
    $console.log('已跳转封底页');

    await sleep(stepSeconds * 1000);
    const pager = Array.from(document.querySelectorAll<HTMLElement>('.readerPager')).find((el) => el.style.zIndex === '101');
    pager?.click();
    $console.log('阅读完成');
    return;
  }

  $console.log('正在完成书籍/PPT...');
  await sleep(5000);
  const readweb = (window as Record<string, any>).readweb;
  const epage = (window as Record<string, any>).epage;
  if (readweb?.goto && epage !== undefined) {
    readweb.goto(epage);
  }
}

function isAttachmentFinished(attachment: Attachment | undefined) {
  if (!attachment) return false;
  return attachment.job !== true || attachment.isPassed === true;
}

function readAttachmentCompletionObservation(attachment: Attachment, ordinary: boolean): Attachment | undefined {
  if (!ordinary) return attachment; // The frozen hosts already hold the site's live object.
  const id = attachment.jobid || attachment.property._jobid;
  if (!id) return undefined;
  return readCurrentCourseAttachments().find(item => (item.jobid || item.property._jobid) === id);
}

async function waitForAttachmentComplete(
  attachment: Attachment | undefined,
  timeoutMs = 30000,
  intervalMs = 1000,
  onComplete?: (observation: Attachment) => void
): Promise<boolean> {
  if (!attachment) {
    await sleep(3000);
    return false;
  }

  const ordinary = usesBrowserAgreementGate();
  const confirmed = () => {
    const observation = readAttachmentCompletionObservation(attachment, ordinary);
    // A missing hint or field is not a positive completion in the read-only projection.
    if (!observation || (ordinary
      ? observation.job !== false && observation.isPassed !== true
      : !isAttachmentFinished(observation))) return false;
    onComplete?.(observation);
    return true;
  };
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    if (confirmed()) return true;
    await sleep(intervalMs);
  }
  return confirmed();
}

async function waitForCurrentChapterFinished(timeoutMs = 15000, intervalMs = 1000): Promise<boolean> {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    if (CXAnalyses.isCurrentChapterFinished()) {
      return true;
    }
    await sleep(intervalMs);
  }
  return CXAnalyses.isCurrentChapterFinished();
}

export const CXProject = Project.create({
  name: '超星学习通',
  domains: [
    'chaoxing.com'
  ],
  scripts: {
    env: {
      name: '环境准备脚本',
      matches: [['所有页面', /.*/]],
      hideInPanel: true,
      onstart() {
        try {
          let current: Window = window;
          let tryCount = 10;
          while (current.parent !== undefined && tryCount > 0) {
            if (current.location.href.includes('/mycourse/studentstudy')) {
              topWindow = current;
              console.log('[chaoxing-plus] top change to ' + topWindow.location.href);
              break;
            }
            tryCount--;
            current = current.parent;
          }
        } catch (e) {
          console.warn('[chaoxing-plus] fail of find top');
          console.warn(e);
          topWindow = window.top ?? window;
        }
        initializeAnswerSession();
      }
    },
    guide: {
      name: '💡 使用提示',
      hideInPanel: true,
      matches: [
        ['首页', 'https://www.chaoxing.com'],
        ['旧版个人首页', 'chaoxing.com/space/index'],
        ['新版个人首页', 'chaoxing.com/base'],
        ['学习页面', 'chaoxing.com/mycourse'],
        ['新版学习页面', 'chaoxing.com/mooc2-ans/mycourse']
      ],
      namespace: 'cx.guide',
      configs: {
        notes: {
          defaultValue: '请手动进入视频、作业、考试页面，脚本会自动运行。'
        }
      },
      oncomplete() {
        if (location.href.includes('mycourse/studentstudy')) {
          $message.success('已进入学习页面，请等待自动运行...');
          return;
        }
        $message.info('请手动进入视频、作业、考试页面，脚本会自动运行。');
      }
    },
    study: {
      name: '🖥️ 课程学习',
      namespace: 'cx.new.study',
      hideInPanel: true,
      matches: [
        ['任务点页面', '/knowledge/cards'],
        ['阅读任务点', '/readsvr/book/mooc']
      ],
      configs: {
        notes: {
          defaultValue: [
            '任务点不是顺序执行，如果某一个任务没有动，请查看是否有其他任务正在学习。',
            '闯关模式请注意题库如果没完成，需要自己完成才能解锁章节。',
            '请勿凌晨刷课，部分学校课程可能会清空进度。',
            '⚠️目前超星倍速风控严重，如果高倍速完成后被清空还原，请调到1-2倍速学习！'
          ].join('\n')
        },
        playbackRate: {
          ...playbackRate,
          label: '视频倍速',
          options: playbackRate.options,
          defaultValue: playbackRate.defaultValue
        },
        volume: {
          ...volume,
          label: '视频音量',
          defaultValue: volume.defaultValue,
          attrs: { type: 'range', step: '0.05', min: '0', max: '1' }
        },
        muteMedia: {
          label: '视频静音',
          attrs: { type: 'checkbox', title: '开启后会将视频和音频静音播放。' },
          defaultValue: true
        },
        videoQuizStrategy: {
          label: '视频内题目',
          options: [
            ['random', '随机答题'],
            ['ignore', '忽略']
          ],
          defaultValue: 'random' as VideoQuizStrategy,
          attrs: {
            title: '视频播放过程中若弹出题目，可随机作答或直接忽略。'
          }
        },
        mode: {
          label: '跳转模式',
          options: [
            ['next', '完成后跳转下一节'],
            ['job', '完成后跳转未完成任务点'],
            ['manually', '完成后暂停，等待手动跳转']
          ],
          defaultValue: 'next' as StudyMode
        },
        restudy: {
          label: '复习模式',
          attrs: { title: '已经完成的视频继续学习，并从当前章节往下开始学习', type: 'checkbox' },
          defaultValue: false
        },
        forceLearn: {
          label: '强制学习',
          attrs: {
            title: '当遇到非任务点媒体时，开启后也会尝试学习。',
            type: 'checkbox'
          },
          defaultValue: false
        },
        backToFirstWhenFinish: {
          label: '完成全部后重新学习',
          attrs: {
            type: 'checkbox',
            title: '学习到最后一章后，自动返回第一章重新开始。'
          },
          defaultValue: false
        },
        enableMedia: {
          label: '视频/音频自动播放',
          attrs: { type: 'checkbox', title: '开启后自动播放视频和音频任务点。' },
          defaultValue: true
        },
        enablePPT: {
          label: 'PPT/书籍自动完成',
          attrs: { type: 'checkbox', title: '开启后自动完成 PPT、书籍、文档类任务。' },
          defaultValue: true
        },
        enableAnswer: {
          label: '自动答题',
          attrs: { type: 'checkbox', title: '关闭后将跳过章节测试自动答题，并忽略视频内题目的自动作答。' },
          defaultValue: true
        },
        enableChapterTest: {
          label: '章节测试自动答题',
          attrs: { type: 'checkbox', title: '开启后自动搜索并填写章节测试答案。' },
          defaultValue: true
        },
        enableVisibleQuestionFallback: {
          label: '可见题目兜底答题',
          attrs: { type: 'checkbox', title: '当页面中存在题目但未识别成标准任务点时，仍尝试进入章节测试答题。' },
          defaultValue: true
        },
        enableHyperlink: {
          label: '链接任务自动完成',
          attrs: { type: 'checkbox', title: '开启后自动完成链接型任务点。' },
          defaultValue: true
        },
        notifyWhenHasFaceRecognition: {
          label: '出现人脸识别时提醒我',
          attrs: { type: 'checkbox' },
          defaultValue: true
        }
      },
      onrender() {
        const selectedRate = toNumber(this.cfg.playbackRate, 1);
        if (selectedRate > 2) {
          $console.warn('当前倍速大于 2 倍，超星可能出现进度清空或回退，请谨慎使用。');
        }
      },
      async onactive() {
        if (/\/readsvr\/book\/mooc/.test(location.href)) {
          await runDirectReadPageTask();
          return;
        }

        if (/\/knowledge\/cards/.test(location.href)) {
          const options = buildStudyOptions(this.cfg);
          await study(options);
        }
      }
    },
    work: {
      name: '✍️ 作业考试脚本',
      matches: [
        ['作业页面', '/mooc2/work/dowork'],
        ['考试整卷预览页面', '/mooc2/exam/preview']
      ],
      namespace: 'cx.new.work',
      hideInPanel: true,
      configs: {
        notes: {
          defaultValue: '已接入作业/考试答题主链路。'
        }
      },
      oncomplete() {
        const isExam = /\/exam\/preview/.test(location.href);
        if (usesBrowserAgreementGate() && isExam) {
          if (!isBrowserExamPreviewPath(location.pathname)) {
            reportBrowserExamDiagnostic({ event: 'entry-skipped', entry: 'preview', reason: 'unsupported-preview-path' });
          } else if (usesOrdinaryDeviceAdmission()) void startBrowserExam('preview').catch(reportExamStartupFailure);
          else reportBrowserExamDiagnostic({ event: 'entry-skipped', entry: 'preview', reason: 'unsupported-browser-mode' });
          return;
        }
        clearWorkResultsOnPageLoad();
        commonWork(
          this,
          {
            workerProvider: async (opts) => {
              if (!isExam && !(await allowTikuWork())) return;
              return workOrExam(isExam ? 'exam' : 'work', { ...opts, preview_mode: true });
            },
            enable_control_panel: true
          },
          getWorkOptions()
        );
      }
    },
    workReview: {
      name: '作业批阅答案取证',
      matches: [['作业批阅页面', '/work/selectWorkQuestionYiPiYue']],
      namespace: 'cx.new.work-review',
      hideInPanel: true,
      oncomplete() {
        const workRoots = queryWorkOrExamQuestionRoots(document);
        uploadVisibleCorrectAnswerEvidence(workRoots.length > 0 ? workRoots : Array.from(document.querySelectorAll<HTMLElement>('.TiMu')), {
          source: 'chaoxing-homework-result',
          courseName: topWindow.document.querySelector<HTMLElement>('.course-title, .courseName, #courseName')?.innerText?.trim() ?? '',
          titleSelector: '.mark_name, .Zy_TItle .clearfix',
          optionSelector: '.mark_letter li, .answerBg .answer_p, .textDIV, .eidtDiv'
        });
      }
    },
    autoRead: {
      name: '🖥️ 自动阅读',
      matches: [
        ['阅读页面', '/ztnodedetailcontroller/visitnodedetail'],
        ['课程目录', /chaoxing.com\/course\/\d+\.html/],
        ['课程目录', /chaoxing.com\/mooc-ans\/course\/\d+\.html/],
        ['积分课阅读课程目录', '/mooc-ans/zt/portal']
      ],
      namespace: 'cx.new.auto-read',
      configs: {
        notes: {
          defaultValue: '自动阅读链路将在后续任务中迁入。'
        }
      }
    },
    pageRedirect: {
      name: '章节页面自动切换脚本',
      matches: [['课程任务页面', 'pageHeader=0']],
      hideInPanel: true,
      async oncomplete() {
        if (topWindow === window) {
          const a = document.querySelector<HTMLElement>('a[title="章节"]');
          if (a) {
            await sleep(1000);
            a.click();
            $message.info('已经为您自动切换到章节列表页面，手动进入任意章节即可开始自动学习！');
          }
        }
      }
    },
    versionRedirect: {
      name: '版本切换脚本',
      matches: [
        ['', 'mooc2=0'],
        ['', 'mycourse/studentcourse'],
        ['', 'work/getAllWork'],
        ['', 'work/doHomeWorkNew'],
        ['', 'exam/test\\?'],
        ['', 'mooc-ans/mycourse/studentstudy']
      ],
      hideInPanel: true,
      async oncomplete() {
        if (topWindow === window) {
          $message.warn('当前页面像是旧版超星页面，即将尝试自动切换到新版。');
          await sleep(2000);
          await waitForFaceRecognition();

          const experience = document.querySelector('.experience') as HTMLElement | null;
          if (experience) {
            experience.click();
          } else {
            const newUrl = new URL(window.location.href);
            if (window.location.href.includes('mooc-ans/mycourse/studentstudy')) {
              newUrl.pathname = '/mycourse/studentstudy';
            }
            const params = newUrl.searchParams;
            let changed = false;
            if (params.get('mooc2') !== '1') {
              params.set('mooc2', '1');
              changed = true;
            }
            if (params.get('newMooc') !== 'true') {
              params.set('newMooc', 'true');
              changed = true;
            }
            if (changed) {
              window.location.replace(newUrl.toString());
            }
          }
        }
      }
    },
    examRedirect: {
      name: '考试整卷预览脚本',
      matches: [['新版考试页面', /^https?:\/\/[^/]+\/(?:exam-ans\/|mooc-ans\/)?exam\/test\/reVersionTestStartNew(?:[?#]|$)/i]],
      hideInPanel: true,
      oncomplete() {
        if (usesBrowserAgreementGate()) {
          if (usesOrdinaryDeviceAdmission()) void startBrowserExam('answering').catch(reportExamStartupFailure);
          else reportBrowserExamDiagnostic({ event: 'entry-skipped', entry: 'answering', reason: 'unsupported-browser-mode' });
          return;
        }
        void openExamPreviewOrStartStepwise().catch(reportExamStartupFailure);
      }
    },
    rateHack: {
      name: '屏蔽倍速限制',
      hideInPanel: true,
      matches: [['', '/ananas/modules/video/']],
      onstart() {
        rateHack();
      }
    },
    copyHack: {
      name: '屏蔽复制粘贴限制',
      hideInPanel: true,
      matches: [['所有页面', /.*/]],
      oncomplete() {
        enableCopy([document, document.body]);
        const interval = window.setInterval(() => {
          enableCopy(Array.from(document.querySelectorAll<HTMLElement>('textarea,input,[contenteditable="true"]')));
        }, 1000);
        window.setTimeout(() => {
          window.clearInterval(interval);
        }, 15000);
      }
    },
    studyDispatcher: {
      name: '课程学习调度器',
      matches: [['课程学习页面', '/mycourse/studentstudy']],
      namespace: 'cx.new.study-dispatcher',
      hideInPanel: true,
      async oncomplete() {
        const restudy = toBoolean(this.cfg.restudy, false);
        renderMethods().pin?.(CXProject.scripts.study);

        let chapters = await CXAnalyses.waitForChapterInfos();

        if (!restudy) {
          const url = new URL(window.location.href);
          if (url.searchParams.get('mooc2') === null) {
            url.searchParams.set('mooc2', '1');
            window.location.replace(url.toString());
            return;
          }

          chapters = chapters.filter((chapter) => chapter.unFinishCount !== 0);

          if (chapters.length === 0) {
            $message.warn('页面任务点数量为空! 请刷新重试!');
          } else {
            const courseId = url.searchParams.get('courseId');
            const classId = url.searchParams.get('clazzid');
            setTimeout(() => {
              const activeId = `cur${chapters[0].chapterId}`;
              if (courseId && classId && chapters[0].chapterId && topWindow.document.querySelector(`.posCatalog_active[id="${activeId}"]`) === null) {
                const getTeacherAjax = (topWindow as Record<string, any>).getTeacherAjax;
                if (typeof getTeacherAjax === 'function') {
                  getTeacherAjax(courseId, classId, chapters[0].chapterId);
                  setTimeout(() => {
                    CXAnalyses.scrollToActiveChapter();
                  }, 1000);
                }
              }
            }, 1000);
          }
        } else {
          setTimeout(() => {
            CXAnalyses.scrollToActiveChapter();
          }, 1000);
        }
      }
    },
    cxSecretFontRecognize: {
      name: '繁体字识别',
      hideInPanel: true,
      matches: [
        ['题目页面', 'work/doHomeWorkNew'],
        ['考试整卷预览', '/mooc2/exam/preview'],
        ['作业', '/mooc2/work/dowork']
      ],
      async oncomplete() {
        // Optional encrypted-font restoration may wait for a remote mapping.
        // Run it in the background so its network budget cannot delay later
        // scripts or panel rendering. The answer path may still await the same
        // shared in-flight lookup before it actually searches this document.
        void mappingRecognize(document).catch((error) => {
          console.error('[chaoxing-plus] script 超星学习通.cxSecretFontRecognize failed:', error);
        });
      }
    },
    jfkGuide: {
      name: '💡 积分课使用提示',
      matches: [['积分课页面', '/plaza']],
      namespace: 'cx.jfk.guide',
      configs: {
        notes: {
          defaultValue: '积分课请进入课程后开启复习模式，并谨慎使用自动跳转。'
        }
      },
      oncomplete() {
        $message.info('积分课页面已匹配，可继续手动进入具体课程。');
      }
    }
  }
});

const chapterCounter = new Map<string, number>();
const chapterStayCounter = new Map<string, number>();
const CHAPTER_SUBTASK_PROGRESS_PREFIX = 'cx.new.study.subtask-progress.';

interface ChapterSubTaskProgress {
  attempts: number;
  lastActiveTabKey: string;
}

let lastChapterStayKey = '';

export const CXAnalyses = {
  isInSpecialMode() {
    return Array.from(topWindow.document.querySelectorAll('.catalog_points_sa,.catalog_points_er') || []).length !== 0;
  },
  async isStuckInBreakingMode() {
    if (this.isInSpecialMode()) {
      const chapter = topWindow.document.querySelector<HTMLElement>('.posCatalog_active');
      if (chapter) {
        const id = chapter.getAttribute('id');
        if (id) {
          const count = (chapterCounter.get(id) ?? 0) + 1;
          chapterCounter.set(id, count >= 3 ? 1 : count);
          return count >= 3;
        }
      }
    }
    return false;
  },
  getCurrentChapterStayKey() {
    let owner = document;
    try { owner = topWindow.document; } catch { /* The exam may be embedded across origins. */ }
    const chapter = owner.querySelector<HTMLElement>('.posCatalog_active');
    const chapterId = chapter?.getAttribute('id') || '';
    const frameCard = owner.querySelector<HTMLInputElement>('#iframe')?.value || location.href;
    return `${chapterId}::${frameCard}`;
  },
  getCurrentChapterKey() {
    const chapter = topWindow.document.querySelector<HTMLElement>('.posCatalog_active');
    return chapter?.getAttribute('id') || topWindow.document.querySelector<HTMLInputElement>('#curChapterId')?.value || '';
  },
  getChapterSubTaskProgressKey() {
    const chapterKey = this.getCurrentChapterKey();
    return chapterKey ? `${CHAPTER_SUBTASK_PROGRESS_PREFIX}${chapterKey}` : '';
  },
  getChapterSubTaskProgress(): ChapterSubTaskProgress {
    const key = this.getChapterSubTaskProgressKey();
    if (!key) {
      return { attempts: 0, lastActiveTabKey: '' };
    }
    return runtimeStore.get<ChapterSubTaskProgress>(key, { attempts: 0, lastActiveTabKey: '' });
  },
  setChapterSubTaskProgress(progress: ChapterSubTaskProgress) {
    const key = this.getChapterSubTaskProgressKey();
    if (!key) {
      return;
    }
    runtimeStore.set(key, progress);
  },
  clearChapterSubTaskProgress() {
    const key = this.getChapterSubTaskProgressKey();
    if (!key) {
      return;
    }
    runtimeStore.remove(key);
  },
  hasSiblingSubTasks() {
    const tabs = getSiblingSubTaskTabs();
    return tabs.length > 1;
  },
  trySwitchToNextUnvisitedSubTask() {
    const chapterKey = this.getCurrentChapterKey();
    const tabs = getSiblingSubTaskTabs();
    const activeIndex = tabs.findIndex((tab) => tab.classList.contains('active'));
    const activeTabKey = activeIndex < 0 ? null
      : tabs[activeIndex].getAttribute('id') || tabs[activeIndex].getAttribute('cardid') || String(activeIndex + 1);
    const navigationId = `navigation-${Date.now().toString(36)}-${Math.random().toString(36).slice(2, 8)}`;
    let attempt = 0;
    let targetTabKey: string | null = null;
    const report = (phase: string, reason: string, detail: Record<string, unknown> = {}) => {
      logDebug('info', '课程任务跳转诊断', {
        navigationId, entryPoint: 'sibling-subtask', sourceChapterId: chapterKey || null, sourceTabKey: activeTabKey,
        targetChapterId: chapterKey || null, targetTabKey, mode: 'sibling-scan',
        phase, reason, attempt, clicked: false, reached: null, ...detail
      });
    };
    if (!chapterKey) {
      report('guard', 'missing-chapter');
      return { switched: false, paused: false };
    }

    if (tabs.length <= 1) {
      report('guard', 'no-sibling-tabs');
      return { switched: false, paused: false };
    }

    if (activeIndex === -1) {
      report('guard', 'active-tab-not-found');
      return { switched: false, paused: false };
    }

    const progress = this.getChapterSubTaskProgress();
    // Count every inspection so a refresh that restores an earlier tab cannot reset the sibling loop.
    const attempts = progress.attempts + 1;
    attempt = attempts;
    const maxAttempts = tabs.length * 3;

    if (attempts >= maxAttempts) {
      this.setChapterSubTaskProgress({ attempts, lastActiveTabKey: activeTabKey || '' });
      report('guard', 'retry-limit', { maxAttempts });
      return { switched: false, paused: true };
    }

    for (let offset = 1; offset < tabs.length; offset += 1) {
      const nextIndex = (activeIndex + offset) % tabs.length;
      const nextTab = tabs[nextIndex];
      if (!nextTab) {
        continue;
      }

      const nextTabKey = nextTab.getAttribute('id') || nextTab.getAttribute('cardid') || String(nextIndex + 1);
      if (nextTabKey === activeTabKey) {
        continue;
      }

      targetTabKey = nextTabKey;
      this.setChapterSubTaskProgress({ attempts, lastActiveTabKey: nextTabKey });
      report('before-click', 'click-ready');
      const switched = triggerSyntheticClick(nextTab);
      if (!switched) {
        nextTab.click();
      }
      const reached = nextTab.classList.contains('active') && this.getCurrentChapterKey() === chapterKey;
      report('after-click', reached ? 'target-reached' : 'target-not-reached', {
        clicked: true, reached, clickMethod: switched ? 'synthetic' : 'native-fallback'
      });

      return { switched: true, paused: false };
    }

    report('guard', 'no-distinct-target');
    return { switched: false, paused: false };
  },
  trackChapterStayState() {
    const chapterStayKey = this.getCurrentChapterStayKey();

    const returnedToSameChapter = Boolean(chapterStayKey && chapterStayKey === lastChapterStayKey);
    const repeatCount = returnedToSameChapter ? (chapterStayCounter.get(chapterStayKey) ?? 1) + 1 : 1;

    chapterStayCounter.clear();
    if (chapterStayKey) {
      chapterStayCounter.set(chapterStayKey, repeatCount);
      lastChapterStayKey = chapterStayKey;
    } else {
      lastChapterStayKey = '';
    }

    return {
      chapterStayKey,
      returnedToSameChapter,
      repeatCount
    };
  },
  getChapterStayState() {
    const chapterStayState = this.trackChapterStayState();
    return {
      ...chapterStayState,
      shouldWarn: chapterStayState.returnedToSameChapter && chapterStayState.repeatCount >= 3
    };
  },
  isInFinalTab() {
    const tabs = Array.from<HTMLElement>(topWindow.document.querySelectorAll('.prev_ul li') || []);
    if (tabs.length === 0) {
      return true;
    }
    return tabs[tabs.length - 1].classList.contains('active');
  },
  isInFinalChapter() {
    return Array.from(topWindow.document.querySelectorAll('.posCatalog_select') || [])
      .pop()
      ?.classList.contains('posCatalog_active');
  },
  isFinishedAllChapters() {
    return this.getChapterInfos().every((chapter) => chapter.unFinishCount === 0);
  },
  getChapterInfos() {
    return Array.from(topWindow.document.querySelectorAll('[onclick^="getTeacherAjax"]') || []).map((el) => ({
      element: el as HTMLElement,
      chapterId: el.getAttribute('onclick')?.match(/\('(.*)','(.*)','(.*)'\)/)?.[3],
      unFinishCount: parseInt((el.parentElement?.querySelector('.jobUnfinishCount') as HTMLInputElement | null)?.value || '0')
    }));
  },
  scrollToActiveChapter() {
    const activeChapter = topWindow.document.querySelector<HTMLElement>('.posCatalog_active');
    if (activeChapter) {
      activeChapter.scrollIntoView({ behavior: 'smooth', block: 'center' });
    }
  },
  waitForChapterInfos(timeout = 10) {
    return new Promise<Array<{ element: HTMLElement; chapterId?: string; unFinishCount: number }>>((resolve) => {
      const interval = setInterval(() => {
        const res = this.getChapterInfos();
        if (res.length > 0) {
          clearInterval(interval);
          clearTimeout(to);
          resolve(res);
        }
      }, 1000);

      const to = setTimeout(() => {
        clearInterval(interval);
        resolve([]);
      }, timeout * 1000);
    });
  },
  getSecretFont(doc: Document = document) {
    return Array.from(doc.querySelectorAll('.font-cxsecret')).map((font) => {
      const after = font.querySelector('.after');
      return after === null ? (font as HTMLElement) : (after as HTMLElement);
    }) as HTMLElement[];
  },
  isCurrentChapterFinished() {
    return getCurrentChapterCompletionDiagnostics().currentChapterFinished;
  }
};

function rateHack() {
  state.study.hacked = false;
  let dragCount = 0;

  const hack = () => {
    const unsafeWindow = $gm.unsafeWindow as Record<string, any>;
    const videojs = unsafeWindow.videojs;
    const Ext = unsafeWindow.Ext;

    if (typeof videojs === 'undefined' || typeof Ext === 'undefined' || state.study.hacked) {
      return;
    }

    state.study.hacked = true;

    try {
      const origin = videojs.getPlugin?.('seekBarControl');
      const pluginOwner = topWindow as Window & Record<string, unknown>;
      if (!pluginOwner[rateHackPluginGuardKey] && origin && videojs.extend && videojs.registerPlugin) {
        pluginOwner[rateHackPluginGuardKey] = true;
        const plugin = videojs.extend(videojs.getPlugin('plugin'), {
          constructor: function (videoExt: any, data: any) {
            const sendLog = data.sendLog;
            data.sendLog = (...args: any[]) => {
              if (args[1] === 'drag') {
                dragCount++;
                if (dragCount > 100) {
                  dragCount = 0;
                  document.querySelector<HTMLVideoElement>('video')?.pause();
                }
              } else {
                sendLog?.apply(data, args);
              }
            };

            origin.apply(origin.prototype, [videoExt, data]);
          }
        });

        videojs.registerPlugin('seekBarControl', plugin);
      }

      if (typeof Ext.define === 'function') {
        Ext.define('ans.VideoJs', {
          override: 'ans.VideoJs',
          constructor: function (data: any) {
            this.addEvents?.(['seekstart']);
            this.mixins?.observable?.constructor?.call(this, data);
            const vjs = videojs(data.videojs, this.params2VideoOpt(data.params), function () {});
            Ext.fly(data.videojs).on('contextmenu', function (f: any) {
              f.preventDefault();
            });
            Ext.fly(data.videojs).on('keydown', function (f: any) {
              if (f.keyCode === 32 || f.keyCode === 37 || f.keyCode === 39 || f.keyCode === 107) {
                f.preventDefault();
              }
            });

            if (vjs.videoJsResolutionSwitcher) {
              vjs.on('resolutionchange', function () {
                const cr = vjs.currentResolution();
                const re = cr.sources ? cr.sources[0].res : false;
                Ext.setCookie('resolution', re);
              });
            }

            if (vjs.videoJsPlayLine) {
              vjs.on('playlinechange', function () {
                const cp = vjs.currentPlayline();
                Ext.setCookie('net', cp.net);
              });
            }
          }
        });
      }
    } catch (error) {
      console.error('[chaoxing-plus] rateHack failed', error);
    }
  };

  try {
    hack();
    window.document.addEventListener('readystatechange', hack);
    window.addEventListener('load', hack);
  } catch (error) {
    console.error(error);
  }
}

function readCurrentCourseAttachments(): Attachment[] {
  if (usesBrowserAgreementGate()) return readOrdinaryCourseAttachments();
  return (($gm.unsafeWindow as any).attachments as Attachment[] | undefined) ?? [];
}

function hasPendingCurrentPageJobAttachments() {
  const attachments = readCurrentCourseAttachments();
  const context = getDeferredChapterContext();
  return attachments.some((attachment) => {
    const jobId = String(attachment.jobid || attachment.property._jobid || '');
    const deferred = Object.values(context.state.tasks)
      .some((task) => task.tabKey === context.tabKey && task.jobId === jobId);
    return attachment.job === true && attachment.isPassed !== true && !deferred;
  });
}

const deferredChaptersAttribute = 'data-chaoxing-plus-deferred-chapters';
type DeferredChapterContext = {
  scope: string;
  tabKey: string;
  tabKeys: string[];
  state: ChapterDeferredState;
};

function getDeferredChapterContext(previous?: DeferredChapterContext): DeferredChapterContext {
  const doc = topWindow.document;
  const courseId = doc.querySelector<HTMLInputElement>('#curCourseId')?.value || '';
  const classId = doc.querySelector<HTMLInputElement>('#curClazzId')?.value || '';
  const chapterId = CXAnalyses.getCurrentChapterKey() || topWindow.location.pathname;
  const scope = previous?.scope || JSON.stringify([courseId, classId, chapterId]);
  const tabs = getSiblingSubTaskTabs();
  const tabKeys = tabs.map((tab, index) => tab.getAttribute('id') || tab.getAttribute('cardid') || `tab:${index}`);
  const activeIndex = tabs.findIndex((tab) => tab.classList.contains('active'));
  const tabKey = previous?.tabKey || tabKeys[Math.max(0, activeIndex)] || 'default';
  let saved: Record<string, unknown> = {};
  try {
    saved = JSON.parse(doc.documentElement?.getAttribute(deferredChaptersAttribute) || '{}');
  } catch {
    // Invalid page-local state starts a fresh chapter queue.
  }
  const state = readChapterDeferredState(saved?.[scope], scope);
  const chapterTabs = previous?.tabKeys ?? (tabKeys.length ? tabKeys : [tabKey]);
  if (previous || tabKeys.length) state.tabOrder = chapterTabs;
  return { scope, tabKey, tabKeys: chapterTabs, state };
}

function saveDeferredChapterContext(context: DeferredChapterContext) {
  try {
    const root = topWindow.document.documentElement;
    let saved: Record<string, unknown> = {};
    try {
      const parsed = JSON.parse(root.getAttribute(deferredChaptersAttribute) || '{}');
      if (parsed && typeof parsed === 'object' && !Array.isArray(parsed)) saved = parsed;
    } catch { /* Preserve other valid chapter scopes when possible. */ }
    saved[context.scope] = context.state;
    root.setAttribute(deferredChaptersAttribute, JSON.stringify(saved));
  } catch {
    // Top-document access can disappear when a user leaves the course.
  }
}

function isDeferredChapterContextCurrent(context: DeferredChapterContext) {
  const current = getDeferredChapterContext();
  return current.scope === context.scope && current.tabKey === context.tabKey;
}

function switchDeferredChapterTab(context: DeferredChapterContext, targetKey: string): boolean {
  if (!isDeferredChapterContextCurrent(context)) return false;
  const tabs = getSiblingSubTaskTabs();
  const target = tabs.find((tab, index) => (tab.getAttribute('id') || tab.getAttribute('cardid') || `tab:${index}`) === targetKey);
  if (!target) return false;
  if (!triggerSyntheticClick(target)) target.click();
  return true;
}

const deferredCoursesAttribute = 'data-chaoxing-plus-deferred-courses';
type DeferredCourseContext = {
  scope: string;
  chapterId: string;
  chapters: Array<CourseChapterMetadata & { element?: HTMLElement }>;
  chapterStates: Record<string, ChapterDeferredState>;
  state: CourseDeferredState;
};

function getDeferredCourseContext(chapterContext: DeferredChapterContext): DeferredCourseContext {
  const [courseId, classId, chapterId] = JSON.parse(chapterContext.scope) as string[];
  const scope = JSON.stringify([courseId, classId]);
  const chapters: DeferredCourseContext['chapters'] = CXAnalyses.getChapterInfos().flatMap((chapter) => {
    const container = chapter.element.closest?.('.posCatalog_select') || chapter.element.parentElement;
    const id = container?.getAttribute?.('id') || chapter.chapterId;
    const normalSignature = JSON.stringify(Array.from(container?.querySelectorAll?.('[cardid], [jobid]') || [])
      .map((element) => `${element.getAttribute('cardid') || ''}:${element.getAttribute('jobid') || ''}`));
    return id ? [{ id, element: chapter.element, unFinishCount: chapter.unFinishCount, normalSignature,
      active: container?.classList.contains('posCatalog_active') }] : [];
  });
  const chapterStates: Record<string, ChapterDeferredState> = {};
  let saved: Record<string, unknown> = {};
  try {
    const ledgers = JSON.parse(topWindow.document.documentElement.getAttribute(deferredChaptersAttribute) || '{}');
    for (const [key, value] of Object.entries(ledgers || {})) {
      try {
        const [savedCourse, savedClass, savedChapter] = JSON.parse(key) as string[];
        if (savedCourse === courseId && savedClass === classId && typeof savedChapter === 'string') {
          chapterStates[savedChapter] = readChapterDeferredState(value, key);
        }
      } catch { /* Ignore a malformed chapter scope. */ }
    }
    saved = JSON.parse(topWindow.document.documentElement.getAttribute(deferredCoursesAttribute) || '{}');
  } catch { /* Invalid page-local state starts a fresh course queue. */ }
  chapterStates[chapterId] = chapterContext.state;
  return { scope, chapterId, chapters, chapterStates, state: readCourseDeferredState(saved?.[scope], scope) };
}

function saveDeferredCourseContext(context: DeferredCourseContext) {
  try {
    const root = topWindow.document.documentElement;
    let saved: Record<string, unknown> = {};
    try {
      const parsed = JSON.parse(root.getAttribute(deferredCoursesAttribute) || '{}');
      if (parsed && typeof parsed === 'object' && !Array.isArray(parsed)) saved = parsed;
    } catch { /* Preserve other course scopes when possible. */ }
    const previous = readCourseDeferredState(saved[context.scope], context.scope);
    if (previous.reviewedExpiredTask && !context.state.reviewedExpiredTask) {
      context.state.reviewedExpiredTask = previous.reviewedExpiredTask;
    }
    saved[context.scope] = context.state;
    root.setAttribute(deferredCoursesAttribute, JSON.stringify(saved));
  } catch { /* A user can leave the course while its task is completing. */ }
}

function switchDeferredCourseChapter(context: DeferredChapterContext, chapterId: string): boolean {
  if (!isDeferredChapterContextCurrent(context)) return false;
  const target = getDeferredCourseContext(context).chapters.find((chapter) => chapter.id === chapterId)?.element;
  if (!target) return false;
  if (!triggerSyntheticClick(target)) target.click();
  return true;
}

async function navigateStudyTarget(
  context: DeferredChapterContext,
  target: { chapterId: string } | { tabKey: string },
  opts: StudyOptions,
  delayMs = 5000,
  navigationReason = 'deferred-task-routing'
): Promise<'navigated' | 'paused' | 'stale'> {
  const sourceChapterId = (JSON.parse(context.scope) as string[])[2];
  const navigationId = `navigation-${Date.now().toString(36)}-${Math.random().toString(36).slice(2, 8)}`;
  let attempt = 0;
  const report = (phase: string, reason: string, detail: Record<string, unknown> = {}) => {
    logDebug('info', '课程任务跳转诊断', {
      navigationId, entryPoint: 'navigate-study-target', sourceChapterId, sourceTabKey: context.tabKey,
      targetChapterId: 'chapterId' in target ? target.chapterId : sourceChapterId,
      targetTabKey: 'tabKey' in target ? target.tabKey : null,
      mode: opts.mode, navigationReason, phase, reason, attempt, clicked: false, reached: null, ...detail
    });
  };
  if (opts.mode === 'manually') {
    $message.info('当前页面已处理，请手动切换至待处理任务。');
    report('guard', 'manual-mode', { outcome: 'paused' });
    return 'paused';
  }
  if (!isDeferredChapterContextCurrent(context)) {
    report('guard', 'stale-context', { outcome: 'stale' });
    return 'stale';
  }
  const ownerDocument = topWindow.document;
  const stay = CXAnalyses.getChapterStayState();
  const breakingBlocked = 'chapterId' in target && await CXAnalyses.isStuckInBreakingMode();
  if (breakingBlocked || (stay.returnedToSameChapter && stay.repeatCount >= 3)) {
    $console.warn('连续跳转未能离开当前页面，已暂停，请手动检查课程任务。');
    report('guard', breakingBlocked ? 'breaking-mode' : 'repeated-stay', { outcome: 'paused', repeatCount: stay.repeatCount });
    return 'paused';
  }
  if (!isDeferredChapterContextCurrent(context) || topWindow.document !== ownerDocument) {
    report('guard', 'context-changed-during-guard', { outcome: 'stale' });
    return 'stale';
  }
  const root = ownerDocument.documentElement;
  const key = JSON.stringify([context.scope, context.tabKey, target]);
  let attempts: Record<string, number> = {};
  try {
    const stored = JSON.parse(root.getAttribute('data-chaoxing-plus-navigation-attempts') || '{}');
    if (stored && typeof stored === 'object' && !Array.isArray(stored)) attempts = stored;
  } catch { /* Ignore malformed navigation state. */ }
  attempt = attempts[key] || 0;
  if (attempt >= 3) {
    report('guard', 'retry-limit', { outcome: 'paused' });
    return 'paused';
  }
  attempt += 1;
  report('before-wait', 'navigation-requested', { delayMs });
  showTopCenterNotice('页面任务点已处理，即将跳转。', { duration: delayMs, tone: 'info' });
  await sleep(delayMs);
  if (typeof waitForTabAnswerContinue === 'function') await waitForTabAnswerContinue(ownerDocument);
  if (!isDeferredChapterContextCurrent(context) || topWindow.document !== ownerDocument) {
    $console.warn('检测到你已手动切换任务点，本次自动跳转已取消。');
    report('after-wait', 'context-changed-during-wait', { outcome: 'stale' });
    return 'stale';
  }
  attempts[key] = (attempts[key] || 0) + 1;
  root.setAttribute('data-chaoxing-plus-navigation-attempts', JSON.stringify(attempts));
  report('before-click', 'click-ready');
  if (navigationReason === 'submit-late' || navigationReason === 'review-expired') {
    // Deadline review uses the normal directory/tab control, once. Do not
    // mistake a click or an unrelated iframe change for reaching the target.
    const control = 'chapterId' in target
      ? getDeferredCourseContext(context).chapters.find(chapter => chapter.id === target.chapterId)?.element
      : getSiblingSubTaskTabs().find((tab, index) =>
        (tab.getAttribute('id') || tab.getAttribute('cardid') || `tab:${index}`) === target.tabKey);
    const style = control && ownerDocument.defaultView?.getComputedStyle(control);
    if (!control || control.isConnected === false ||
        control.closest?.('[disabled], [aria-disabled="true"], [inert], [hidden], .disabled, .posCatalog_disabled') ||
        control.getClientRects?.().length === 0 || (style && (style.visibility !== 'visible' || style.pointerEvents === 'none'))) {
      report('after-click', 'target-unavailable', { outcome: 'paused' });
      return 'paused';
    }
    control.click();
    for (let check = 0; check <= 20; check++) {
      if (topWindow.document !== ownerDocument) {
        report('after-click', 'document-changed-after-click', { clicked: true, outcome: 'stale' });
        return 'stale';
      }
      const latest = getDeferredChapterContext();
      const reached = 'chapterId' in target
        ? JSON.parse(latest.scope)[2] === target.chapterId
        : latest.scope === context.scope && latest.tabKey === target.tabKey;
      if (reached) {
        delete attempts[key];
        root.setAttribute('data-chaoxing-plus-navigation-attempts', JSON.stringify(attempts));
        report('after-click', 'target-reached', { clicked: true, reached, outcome: 'navigated' });
        return 'navigated';
      }
      if (!isDeferredChapterContextCurrent(context)) {
        report('after-click', 'context-changed-after-click', { clicked: true, reached: false, outcome: 'stale' });
        return 'stale';
      }
      if (check < 20) await sleep(250);
    }
    report('after-click', 'target-not-reached', { clicked: true, reached: false, outcome: 'paused' });
    return 'paused';
  }
  const clicked = 'chapterId' in target
    ? switchDeferredCourseChapter(context, target.chapterId)
    : switchDeferredChapterTab(context, target.tabKey);
  await sleep(200);
  if (topWindow.document !== ownerDocument) {
    report('after-click', 'document-changed-after-click', { clicked, outcome: 'navigated' });
    return 'navigated';
  }
  const latest = getDeferredChapterContext();
  const reached = 'chapterId' in target
    ? JSON.parse(latest.scope)[2] === target.chapterId
    : latest.scope === context.scope && latest.tabKey === target.tabKey;
  if (!clicked || !reached) {
    if (attempts[key] === 3) $console.warn('连续 3 次跳转后仍停留在同一页面，已暂停自动跳转。');
    report('after-click', clicked ? 'target-not-reached' : 'click-not-triggered', { clicked, reached, outcome: 'paused' });
    return 'paused';
  }
  delete attempts[key];
  root.setAttribute('data-chaoxing-plus-navigation-attempts', JSON.stringify(attempts));
  report('after-click', 'target-reached', { clicked, reached, outcome: 'navigated' });
  return 'navigated';
}

// The deadline phase opens only current, matching work frames. A closed
// task is a location for a reminder, never an authorized submission.
async function handleCourseDeadlineAction(
  context: DeferredChapterContext,
  opts: StudyOptions,
  course: DeferredCourseContext,
  action: Extract<CourseDeferredAction, { type: 'submit-late' | 'review-expired' }>
): Promise<'scan' | 'paused' | 'settled' | 'continue'> {
  const announce = (message: string) => {
    showTopCenterNotice(message, { duration: 0, tone: 'warning' });
    $console.warn(message);
  };
  if (action.type === 'submit-late' && opts.mode === 'manually') {
    announce('其它任务已处理。存在允许补交的截止任务，请手动提交；手动模式不会替你操作。');
    return 'paused';
  }
  const target = action.chapterId !== course.chapterId ? { chapterId: action.chapterId }
    : action.tabKey !== context.tabKey ? { tabKey: action.tabKey } : undefined;
  if (target) {
    const moved = await navigateStudyTarget(context, target, opts, 5000, action.type);
    if (moved === 'navigated') return 'scan';
    if (moved !== 'stale') announce('未能定位截止任务所在页面，已暂停，请检查课程目录并手动查看。');
    return 'paused';
  }

  const ownerDocument = topWindow.document;
  const current = () => {
    try {
      return topWindow.document === ownerDocument && isDeferredChapterContextCurrent(context);
    } catch {
      return false;
    }
  };
  const workFrame = () => {
    try {
      return findCourseWorkFrame($gm.unsafeWindow.document, action.jobId);
    } catch {
      return undefined;
    }
  };
  let frame = workFrame();
  for (let check = 0; !frame && check < 20 && current(); check++) {
    await sleep(250);
    if (current()) frame = workFrame();
  }
  if (!current()) return 'paused';
  const matchingDoc = frame?.contentDocument;
  const isCurrent = () => current() && Boolean(frame && matchingDoc && workFrame() === frame && frame.contentDocument === matchingDoc);
  const isComplete = () => {
    if (!current()) return false;
    const attachments = readCurrentCourseAttachments().filter(attachment =>
      String(attachment.jobid || attachment.property._jobid || '') === action.jobId);
    return (attachments.length === 1 && attachments[0].isPassed === true) ||
      (isCurrent() && Array.from(matchingDoc?.querySelectorAll<HTMLElement>(
        '.newTestCon .testTit_status.testTit_status_complete, .CeYan .testTit_status.testTit_status_complete') ?? [])
        .some(courseStatusIsVisible));
  };
  const sameTask = (task: DeferredChapterTask) => task.tabKey === action.tabKey && task.jobId === action.jobId;
  const recordCompletion = (): 'continue' | 'paused' => {
    const latest = getDeferredChapterContext();
    const task = Object.values(latest.state.tasks).find(sameTask);
    if (!task || !current()) return 'paused';
    task.state = 'complete';
    task.terminalExpired = false;
    task.missingVisits = 0;
    if (task.lateSubmission === 'pending') delete task.lateSubmission;
    delete task.pauseReason;
    saveDeferredChapterContext(latest);
    return Object.values(getDeferredChapterContext().state.tasks).find(sameTask)?.state === 'complete' ? 'continue' : 'paused';
  };
  if (isComplete()) return recordCompletion();

  if (action.type === 'review-expired') {
    const latest = getDeferredCourseContext(getDeferredChapterContext());
    if (latest.state.reviewedExpiredTask) return 'settled';
    if (frame) scrollToLearningTask(frame);
    markCourseExpiredTaskReviewed(latest.state, action);
    saveDeferredCourseContext(latest);
    announce(frame ? '其它任务已处理，已回到第一项已截止且仍未完成的任务，请手动检查。'
      : '其它任务已处理，已回到第一项已截止且仍未完成的任务所在页；暂未定位任务点，请手动检查。');
    return 'settled';
  }

  const canAutoSubmit = () => opts.enableAnswer && opts.enableChapterTest && opts.workOptions?.upload === 'submit'
    && runtimeStore.get('cx.new.study.enableAnswer', opts.enableAnswer) === true
    && runtimeStore.get('cx.new.study.enableChapterTest', opts.enableChapterTest) === true
    && runtimeStore.get('cx.new.study.upload', opts.workOptions.upload) === 'submit'
    && runtimeStore.get('cx.new.study.mode', opts.mode) !== 'manually'
    && !isWindowsManualAnswerMode() && isWindowsAutoSubmitEnabled();
  let reserved = false;
  const reserve = () => {
    if (!isCurrent() || !canAutoSubmit()) return false;
    const latest = getDeferredChapterContext();
    if (!reserveLateChapterSubmission(latest.state, action.tabKey, action.jobId)) return false;
    saveDeferredChapterContext(latest);
    reserved = Object.values(getDeferredChapterContext().state.tasks).find(sameTask)?.lateSubmission === 'attempted';
    return reserved;
  };

  if (matchingDoc && canAutoSubmit() && isCurrent() && isChapterTestLateSubmissionAllowed(matchingDoc)
      && await allowTikuWork() && isCurrent() && canAutoSubmit()) {
    if (typeof waitForTabAnswerContinue === 'function') {
      try { await waitForTabAnswerContinue(ownerDocument); } catch {
        if (!current()) return 'paused';
        throw new Error('补交等待已中止。');
      }
    }
    if (isCurrent() && !isComplete()) {
      // Bring the work frame into view by normal scrolling; the submission
      // helper independently hit-tests the actual control in that viewport.
      frame?.scrollIntoView?.({ block: 'nearest', inline: 'nearest', behavior: 'auto' });
      await sleep(250);
    }
    if (isComplete()) return recordCompletion();
    if (isCurrent() && canAutoSubmit()) {
      const confirmed = await attemptVisibleLateSubmission(matchingDoc, action.jobId, {
        isCurrent, isComplete, reserve, wait: sleep,
        isAllowed: () => canAutoSubmit() && isChapterTestLateSubmissionAllowed(matchingDoc)
      });
      if (reserved && confirmed && isCurrent()) {
        const latest = getDeferredChapterContext(context);
        markLateChapterSubmissionResult(latest.state, action.tabKey, action.jobId, true);
        saveDeferredChapterContext(latest);
      }
    }
  }

  if (!current()) return 'paused';
  if (!reserved) {
    const latest = getDeferredChapterContext();
    if (matchingDoc && isCurrent() && isChapterTestExpired(matchingDoc)) {
      recordExpiredChapterTask(latest.state, action.tabKey, action.jobId);
    } else if (!markLateChapterSubmissionUnavailable(latest.state, action.tabKey, action.jobId)) {
      return 'paused';
    }
    saveDeferredChapterContext(latest);
    const stillPending = Object.values(getDeferredChapterContext().state.tasks).find(sameTask)?.lateSubmission === 'pending';
    if (stillPending) return 'paused';
  }
  return 'continue';
}

async function routeDeferredCourse(context: DeferredChapterContext, opts: StudyOptions, deadlineOnly = false): Promise<'scan' | 'retry' | 'settled' | 'none' | 'paused'> {
  while (isDeferredChapterContextCurrent(context)) {
    const course = getDeferredCourseContext(context);
    if (!deadlineOnly && !getNextUninspectedChapterTab(context.state, context.tabKeys)) {
      const metadata = course.chapters.find((chapter) => chapter.id === course.chapterId);
      markCourseChapterInspected(course.state, course.chapterId, metadata?.normalSignature, metadata?.unFinishCount);
      const tasks = Object.values(context.state.tasks);
      if (tasks.length > 0 && tasks.every((task) => task.state !== 'deferred' || task.terminalExpired)) {
        context.state.phase = 'settled';
        saveDeferredChapterContext(context);
      }
    }
    const hasDeferredTasks = Object.values(course.chapterStates).some((chapter) => Object.keys(chapter.tasks).length > 0);
    if (!hasDeferredTasks) {
      saveDeferredCourseContext(course);
      return 'none';
    }
    const wasSettled = course.state.phase === 'settled';
    const action = chooseCourseDeferredAction(course.state, course.chapterId, course.chapters, course.chapterStates, opts.mode);
    if (deadlineOnly && action.type !== 'submit-late' && action.type !== 'review-expired'
        && action.type !== 'settled') return 'none';
    saveDeferredCourseContext(course);
    if (action.type === 'submit-late' || action.type === 'review-expired') {
      const outcome = await handleCourseDeadlineAction(context, opts, course, action);
      if (outcome !== 'continue') return outcome;
      context = getDeferredChapterContext();
      deadlineOnly = true;
      continue;
    }
    if (action.type === 'blocked' || action.type === 'paused') {
      $console.warn(action.type === 'paused' ? '仍有等待手动处理或设置恢复的任务，已暂停。'
        : action.reason === 'directory-not-ready' ? '课程目录尚未就绪，已暂停截止任务回访。'
          : '前面仍有未检查的普通任务，请手动检查后继续；下一节模式不会回跳。');
      return 'paused';
    }
    if (action.type === 'settled') {
      if (!wasSettled) {
        const abandoned = Object.values(course.chapterStates).some((chapter) => Object.values(chapter.tasks).some((task) => task.state === 'abandoned'));
        if (CXAnalyses.isFinishedAllChapters()) {
          void $modal.alert({ content: '全部任务点已完成！', icon: 'success', allowOutsideClick: false, allowEscapeKey: false });
        } else if (abandoned) $message.warn('其它任务已处理，无法提交的章节测试已放弃。');
        else $message.success('延期的章节测试已处理完成。');
        if (opts.backToFirstWhenFinish && course.chapters[0] && course.chapters[0].id !== course.chapterId) {
          await navigateStudyTarget(context, { chapterId: course.chapters[0].id }, opts, 10000, 'return-first-chapter');
        }
      }
      return 'settled';
    }
    if (action.chapterId !== course.chapterId) {
      const navigation = await navigateStudyTarget(context, { chapterId: action.chapterId }, opts, 5000, `course-${action.type}`);
      return navigation === 'navigated' ? 'scan' : 'paused';
    }
    return action.type;
  }
  return 'paused';
}

function resolveForwardStudyChapter(owner: Document, sourceChapterId: string) {
  if (!sourceChapterId) return;
  const directory = Array.from(owner.querySelectorAll<HTMLElement>('.posCatalog_select'));
  const activeIndex = directory.findIndex(row =>
    row.classList.contains('posCatalog_active') && row.getAttribute('id') === sourceChapterId);
  if (activeIndex < 0) return;

  // Find the adjacent row before checking clickability; never skip a locked
  // chapter to reach a later one. Both inline and delegated page handlers work.
  const row = directory[activeIndex + 1];
  const chapterId = row?.getAttribute('id');
  const control = row?.querySelector<HTMLElement>('.posCatalog_name') ??
    row?.querySelector<HTMLElement>('[onclick^="getTeacherAjax"]');
  if (!chapterId || chapterId === sourceChapterId || !control || !control.isConnected ||
      control.closest('[disabled], [aria-disabled="true"], [inert], [hidden], .disabled, .posCatalog_disabled') ||
      control.getClientRects().length === 0) return;
  const style = owner.defaultView?.getComputedStyle(control);
  if (style && (style.visibility !== 'visible' || style.pointerEvents === 'none')) return;
  return { chapterId, control };
}

async function navigateForwardStudyChapter(
  owner: Document,
  context: DeferredChapterContext,
  sourceChapterId: string,
  targetChapterId: string,
  sourceStayKey: string,
  checkBreakingMode: boolean,
  studyRunId: string
) {
  const cause = buildChapterCorrelationId(sourceStayKey);
  const sourceIsCurrent = () => {
    try {
      return topWindow.document === owner && CXAnalyses.getCurrentChapterStayKey() === sourceStayKey &&
        isDeferredChapterContextCurrent(context);
    } catch {
      return false;
    }
  };
  if (!sourceIsCurrent()) return 'navigation-cancelled-page-changed';
  const breakingBlocked = checkBreakingMode && await CXAnalyses.isStuckInBreakingMode();
  if (!sourceIsCurrent()) return 'navigation-cancelled-page-changed';
  if (breakingBlocked) return 'navigation-blocked-breaking-mode';
  if (typeof waitForTabAnswerContinue === 'function') {
    try {
      await waitForTabAnswerContinue(owner);
    } catch (error) {
      if (sourceIsCurrent()) throw error;
      return 'navigation-cancelled-page-changed';
    }
  }
  if (!sourceIsCurrent()) return 'navigation-cancelled-page-changed';
  if (!getCurrentChapterCompletionDiagnostics().currentChapterFinished && hasPendingCurrentPageJobAttachments()) {
    return 'navigation-blocked-current-page';
  }
  const target = resolveForwardStudyChapter(owner, sourceChapterId);
  if (!target || target.chapterId !== targetChapterId) return 'navigation-target-unavailable';
  const detail = { studyRunId, mode: 'next', sourceChapterId, targetChapterId };
  logDebug('info', '动作节点诊断：执行下一章跳转', detail, undefined, { correlationId: cause });
  try {
    target.control.click(); // only the site's normal directory action, exactly once
  } catch {
    return 'navigation-dispatch-failed';
  }
  logDebug('info', '动作节点诊断：下一章跳转已调用', detail, undefined, { correlationId: cause });

  // Directory activation can follow the click asynchronously. A click, a
  // card URL change, or an unrelated document replacement is not arrival.
  for (let check = 0; check <= 20; check++) {
    try {
      const latest = topWindow.document;
      const activeId = latest.querySelector('.posCatalog_active')?.getAttribute('id');
      if (activeId === targetChapterId) return 'automatic-navigation';
      if (activeId && activeId !== sourceChapterId) return 'navigation-cancelled-page-changed';
    } catch {
      return 'navigation-cancelled-page-changed';
    }
    if (check < 20) await sleep(250);
  }
  return 'navigation-target-not-reached';
}

function buildVisibleContentRecoverySignature() {
  const chapterKey = CXAnalyses.getCurrentChapterKey() || 'unknown-chapter';
  return `${chapterKey}::url=${topWindow.location.href}`;
}

export async function study(opts: StudyOptions) {
  const finishStudyTurn = typeof trackStudyTurn === 'function' ? trackStudyTurn(opts) : () => {};
  const studyStartedAt = Date.now();
  const studyRunId = `study-${studyStartedAt}-${Math.random().toString(36).slice(2, 8)}`;
  let exitReason = 'flow-returned';
  const getPagePosition = () => ({
    chapterId: CXAnalyses.getCurrentChapterKey(),
    tabKey: getDeferredChapterContext().tabKey,
    cardIndex: CXAnalyses.getCurrentChapterStayKey().match(/[?&]num=(\d+)/)?.[1] ?? null
  });
  let sourcePosition: ReturnType<typeof getPagePosition> | undefined;
  try {
  if (typeof courseSession !== 'undefined' && courseSession && !await courseSession.ready()) {
    exitReason = 'session-not-ready';
    $message.warn('课程会话尚未就绪，已暂停自动处理。');
    return;
  }
  if (typeof waitForTabAnswerContinue === 'function') await waitForTabAnswerContinue();
  clearWorkResultsOnPageLoad();
  await waitForTopWindowLoad();
  const recoveryStorage = getVisibleContentRecoveryStorage();
  const recoverySignature = buildVisibleContentRecoverySignature();
  const resumedAfterRecovery = await resumeVisibleContentRecovery({
    storage: recoveryStorage,
    storageKey: VISIBLE_CONTENT_RECOVERY_STORAGE_KEY,
    signature: recoverySignature,
    wait: sleep
  });
  if (!resumedAfterRecovery) {
    await sleep(3000);
  }

  const searchedJobs: Job[] = [];
  const completedOrdinaryJobIds = new Set<string>();
  const studyContext = getDeferredChapterContext();
  const initialCourseContext = getDeferredCourseContext(studyContext);
  sourcePosition = getPagePosition();
  logDebug('info', '学习页面进入诊断', {
    studyRunId,
    mode: opts.mode,
    sourcePosition,
    deferredTaskCount: Object.keys(studyContext.state.tasks).length,
    attachmentCount: readCurrentCourseAttachments().length
  }, undefined, { correlationId: buildChapterCorrelationId(CXAnalyses.getCurrentChapterStayKey()) });
  const initialMetadata = initialCourseContext.chapters.find((chapter) => chapter.id === initialCourseContext.chapterId);
  const inspectedSnapshot = initialCourseContext.state.inspectedSnapshots?.[initialCourseContext.chapterId];
  if (initialMetadata && inspectedSnapshot && (initialMetadata.normalSignature !== inspectedSnapshot.signature
    || (inspectedSnapshot.unFinishCount !== undefined && initialMetadata.unFinishCount > inspectedSnapshot.unFinishCount))) {
    studyContext.state.inspectedTabs = [];
    studyContext.state.phase = 'scan';
  }
  for (const task of Object.values(studyContext.state.tasks)) {
    if (task.pauseReason === 'disabled' && opts.enableAnswer && opts.enableChapterTest) delete task.pauseReason;
    if (task.pauseReason === 'not-ready' && task.tabKey === studyContext.tabKey
      && searchJob(opts, [], task).job?.func) delete task.pauseReason;
  }
  if (Object.keys(studyContext.state.tasks).length || inspectedSnapshot) saveDeferredChapterContext(studyContext);
  if ((initialCourseContext.state.phase === 'late-submit' || initialCourseContext.state.phase === 'review'
       || initialCourseContext.state.reviewedExpiredTask) && !hasPendingCurrentPageJobAttachments()) {
    const resumed = await routeDeferredCourse(studyContext, opts, true);
    if (resumed !== 'none') {
      exitReason = 'deadline-review';
      return;
    }
  }
  const maxSubmissionAttempts = 1 + getUnfinishedQuestionRetryAttempts();
  let unmappedContent = false;
  let manualAnswerPaused = false;
  let searching = true;
  let attachmentCount: number = readCurrentCourseAttachments().length;
  let visibleContentState: VisibleContentState = 'empty';
  let scanRound = 0;
  const waitTimeout = 3 + attachmentCount * 2;

  setTimeout(() => {
    searching = false;
  }, Math.min(waitTimeout, 10) * 1000);

  const runJobs = async (): Promise<void> => {
    if (typeof waitForTabAnswerContinue === 'function') await waitForTabAnswerContinue();
    if (!isDeferredChapterContextCurrent(studyContext)) return;
    scanRound += 1;
    const result = searchJob(opts, searchedJobs);
    visibleContentState = result.visibleContentState;
    unmappedContent = result.unmappedContent === true;
    const pageAttachments = readCurrentCourseAttachments();
    if (result.confirmedExpiredJobIds?.length || result.lateAllowedJobIds?.length) {
      const context = getDeferredChapterContext(studyContext);
      const closed = new Set(result.confirmedExpiredJobIds);
      const deadlineIds = new Set([...closed, ...(result.lateAllowedJobIds ?? [])]);
      // Keep task-point order within a tab, not separate closed/late groups.
      const ordered = pageAttachments.map(attachment => String(attachment.jobid || attachment.property._jobid || ''))
        .filter(id => deadlineIds.delete(id));
      for (const id of [...ordered, ...deadlineIds]) {
        const record = closed.has(id) ? recordExpiredChapterTask : recordLateChapterTask;
        record(context.state, context.tabKey, id);
      }
      saveDeferredChapterContext(context);
    }
    const scanCorrelationId = buildChapterCorrelationId(CXAnalyses.getCurrentChapterStayKey());
    logDebug('info', '课程学习扫描诊断', {
      studyRunId,
      scanRound,
      visibleContentState,
      resultVisibleContentState: result.visibleContentState,
      attachmentCount,
      searching,
      hasJob: Boolean(result.job),
      searchedJobCount: searchedJobs.length,
      attachmentScanBudgetRemaining: attachmentCount,
      pageAttachmentCount: pageAttachments.length,
      pendingAttachmentCount: pageAttachments.filter((item) => item.job === true && item.isPassed !== true).length,
      confirmedAttachmentCount: pageAttachments.filter((item) => item.isPassed === true || item.job === false).length,
      returnedJobCount: searchedJobs.filter((item) => item.executionState === 'returned').length,
      failedExecutionCount: searchedJobs.filter((item) => item.executionState === 'threw' || item.mediaExecution?.outcome === 'load-failed' || item.mediaExecution?.outcome === 'media-not-found').length
    }, `课程学习扫描诊断详情：visibleContentState=${visibleContentState} resultVisibleContentState=${result.visibleContentState} scanRound=${scanRound} attachmentCount=${attachmentCount} searching=${String(searching)} hasJob=${String(Boolean(result.job))} searchedJobCount=${searchedJobs.length}`, {
      correlationId: scanCorrelationId,
      throttleKey: `study-scan:${scanCorrelationId}:${visibleContentState}:${result.visibleContentState}:${String(Boolean(result.job))}:${String(searching)}`
    });

    const job = result.job;
    if (job && job.func) {
      try {
        getVisibleContentRecoveryStorage()?.removeItem(VISIBLE_CONTENT_RECOVERY_STORAGE_KEY);
      } catch {
        // Ignore storage cleanup failures after a runnable task is found.
      }
      CXAnalyses.clearChapterSubTaskProgress();
      let execution: JobExecutionResult | void = undefined;
      try {
        execution = await job.func();
        if (job.jobId && !execution?.expired && !execution?.manual && execution?.finished === true) {
          completedOrdinaryJobIds.add(job.jobId);
        }
      } catch (e) {
        $console.error('未知错误', e);
        if (job.chapterTest && job.jobId) {
          const context = getDeferredChapterContext(studyContext);
          recordChapterDeferral(context.state, context.tabKey, job.jobId);
          markDeferredChapterAttempt(context.state, context.tabKey, job.jobId, maxSubmissionAttempts);
          markDeferredChapterResult(context.state, context.tabKey, job.jobId, {}, maxSubmissionAttempts);
          saveDeferredChapterContext(context);
        }
      }

      if (job.chapterTest && job.jobId && execution && !execution.manual
        && (execution.expired || !execution.finished)) {
        const context = getDeferredChapterContext(studyContext);
        const task = recordChapterDeferral(context.state, context.tabKey, job.jobId);
        if (execution.expired || execution.terminalExpired) {
          if (execution.terminalExpired && !execution.staticExpired) {
            markDeferredChapterAttempt(context.state, context.tabKey, job.jobId, maxSubmissionAttempts);
          }
          recordExpiredChapterTask(context.state, context.tabKey, job.jobId);
        } else if (execution.disposition === 'saved' || execution.disposition === 'disabled' || execution.disposition === 'not-ready') {
          task.pauseReason = execution.disposition;
        } else if (execution.disposition !== 'deferred') {
          markDeferredChapterAttempt(context.state, context.tabKey, job.jobId, maxSubmissionAttempts);
          markDeferredChapterResult(context.state, context.tabKey, job.jobId, execution, maxSubmissionAttempts);
        }
        saveDeferredChapterContext(context);
      }

      if (execution?.manual) {
        manualAnswerPaused = true;
        return;
      }
      await sleep(1000);
      await runJobs();
    } else if (visibleContentState === 'finished-job' && !hasPendingCurrentPageJobAttachments()) {
      try {
        getVisibleContentRecoveryStorage()?.removeItem(VISIBLE_CONTENT_RECOVERY_STORAGE_KEY);
      } catch {
        // Ignore storage cleanup failures after a completed task is detected.
      }
      attachmentCount = 0;
      searching = false;
    } else if (result.blocked && result.blocked.reason !== 'missing') {
      const context = getDeferredChapterContext(studyContext);
      const task = recordChapterDeferral(context.state, context.tabKey, result.blocked.jobId);
      if (task.state === 'deferred') task.pauseReason = result.blocked.reason;
      saveDeferredChapterContext(context);
      attachmentCount = 0;
      searching = false;
    } else if (attachmentCount > 0) {
      attachmentCount--;
      await sleep(1000);
      await runJobs();
    } else if (searching) {
      await sleep(1000);
      await runJobs();
    }
  };

  await runJobs();
  logDebug('info', '课程学习扫描结束诊断', {
    studyRunId,
    sourcePosition,
    currentPosition: getPagePosition(),
    scanRound,
    searching,
    attachmentScanBudgetRemaining: attachmentCount,
    visibleContentState,
    manualAnswerPaused,
    contextCurrent: isDeferredChapterContextCurrent(studyContext),
    jobExecutions: searchedJobs.slice(0, 5).map((job) => ({
      jobId: job.jobId,
      executionState: job.executionState ?? 'unknown',
      mediaOutcome: job.mediaExecution?.outcome ?? null,
      completionConfirmed: job.mediaExecution?.completionConfirmed ?? null,
      attachmentPassed: job.attachment?.isPassed ?? null
    }))
  }, undefined, { correlationId: buildChapterCorrelationId(CXAnalyses.getCurrentChapterStayKey()) });
  if (manualAnswerPaused || !isDeferredChapterContextCurrent(studyContext)) {
    exitReason = manualAnswerPaused ? 'manual-answer-paused' : 'page-changed';
    return;
  }
  if (typeof waitForTabAnswerContinue === 'function') await waitForTabAnswerContinue();
  if (!isDeferredChapterContextCurrent(studyContext)) {
    exitReason = 'page-changed';
    return;
  }
  let deferredContext = getDeferredChapterContext();
  const hasDeferredChapterTasks = Object.keys(deferredContext.state.tasks).length > 0;
  const hasDeadlineChapterTasks = Object.values(deferredContext.state.tasks).some(task =>
    task.terminalExpired || task.lateSubmission !== undefined);
  const courseContext = getDeferredCourseContext(deferredContext);
  const hasCourseDeferredTasks = Object.values(courseContext.chapterStates).some((chapter) => Object.keys(chapter.tasks).length > 0);
  const chapterFinishedForRouting = getCurrentChapterCompletionDiagnostics().currentChapterFinished;
  if (!chapterFinishedForRouting || hasCourseDeferredTasks) {
    const deferredJobIds = new Set(Object.values(deferredContext.state.tasks)
      .filter((task) => task.tabKey === deferredContext.tabKey).map((task) => task.jobId));
    const unresolvedAttachments = readCurrentCourseAttachments().some((attachment) => {
      const jobId = String(attachment.jobid || attachment.property._jobid || '');
      return attachment.job === true && attachment.isPassed !== true && !deferredJobIds.has(jobId) && !completedOrdinaryJobIds.has(jobId);
    });
    const hasOrdinaryDeferredOnTab = Object.values(deferredContext.state.tasks).some(task =>
      task.tabKey === deferredContext.tabKey && !task.terminalExpired && !task.lateSubmission);
    if (unresolvedAttachments || (!chapterFinishedForRouting && ((hasDeadlineChapterTasks && unmappedContent) ||
        (!shouldCheckSiblingSubTasksForState(visibleContentState) && !hasOrdinaryDeferredOnTab)))) {
      exitReason = 'unresolved-current-page';
      logDebug('warn', '学习跳转阻断诊断', {
        studyRunId,
        reason: exitReason,
        visibleContentState,
        unresolvedAttachments,
        currentChapterFinished: chapterFinishedForRouting,
        sourcePosition,
        pendingJobs: readCurrentCourseAttachments()
          .filter((item) => item.job === true && item.isPassed !== true).slice(0, 5)
          .map((item) => ({ jobId: String(item.jobid || item.property._jobid || ''), attachmentJob: item.job, attachmentPassed: item.isPassed ?? null }))
      }, undefined, { correlationId: buildChapterCorrelationId(CXAnalyses.getCurrentChapterStayKey()) });
      const msg = '当前页面仍有未处理任务，已暂停跳转和截止任务回访，请检查页面加载或学习设置。';
      showTopCenterNotice(msg, { duration: 0, tone: 'warning' });
      $message.warn({ content: msg, duration: 0 });
      $console.warn(msg);
      return;
    }
  }
  markChapterTabInspected(deferredContext.state, deferredContext.tabKey);
  saveDeferredChapterContext(deferredContext);
  if (hasCourseDeferredTasks) {
    const uninspectedTab = getNextUninspectedChapterTab(deferredContext.state, deferredContext.tabKeys,
      opts.mode === 'next' && !hasDeadlineChapterTasks ? deferredContext.tabKey : undefined);
    if (uninspectedTab) {
      if (opts.mode === 'manually') {
        $message.info('当前页面已处理，截止任务已延期，请手动切换子任务。');
        return;
      }
      exitReason = 'inspect-unvisited-tab';
      await navigateStudyTarget(deferredContext, { tabKey: uninspectedTab }, opts, 5000, exitReason);
      return;
    }
  }
  const courseAction = await routeDeferredCourse(deferredContext, opts);
  if (courseAction === 'scan' || courseAction === 'settled' || courseAction === 'paused') return;
  if (hasDeferredChapterTasks && courseAction === 'retry') {
    while (isDeferredChapterContextCurrent(studyContext)) {
      deferredContext = getDeferredChapterContext();
      const target = chooseNextDeferredChapterTask(deferredContext.state, deferredContext.tabKeys, maxSubmissionAttempts);
      saveDeferredChapterContext(deferredContext);
      if (!target) break;
      if (target.tabKey !== deferredContext.tabKey) {
        if (opts.mode === 'manually') {
          $message.info('请手动切换至待回访的子任务。');
          return;
        }
        exitReason = 'revisit-deferred-task';
        await navigateStudyTarget(deferredContext, { tabKey: target.tabKey }, opts, 5000, exitReason);
        return;
      }

      const result = searchJob(opts, [], target);
      if (result.confirmedExpiredJobIds?.includes(target.jobId) || result.lateAllowedJobIds?.includes(target.jobId)) {
        if (result.confirmedExpiredJobIds?.includes(target.jobId)) recordExpiredChapterTask(deferredContext.state, target.tabKey, target.jobId);
        else recordLateChapterTask(deferredContext.state, target.tabKey, target.jobId);
        saveDeferredChapterContext(deferredContext);
        continue;
      }
      const job = result.job;
      if (!job?.func) {
        const attachment = readCurrentCourseAttachments()
          .find((item) => String(item.jobid || item.property._jobid || '') === target.jobId);
        if (attachment?.isPassed) {
          target.state = 'complete';
        } else if (result.blocked && result.blocked.reason !== 'missing') {
          target.pauseReason = result.blocked.reason;
        } else if (!opts.enableAnswer || !opts.enableChapterTest) {
          target.pauseReason = 'disabled';
        } else {
          markDeferredChapterMissing(deferredContext.state, target.tabKey, target.jobId, 3);
        }
        saveDeferredChapterContext(deferredContext);
        await sleep(1000);
        continue;
      }
      if (!markDeferredChapterAttempt(deferredContext.state, target.tabKey, target.jobId, maxSubmissionAttempts)) continue;
      saveDeferredChapterContext(deferredContext);
      let execution: JobExecutionResult | void = undefined;
      try {
        execution = await job.func(true);
      } catch (error) {
        $console.error('章节测试提交失败，将按正常次数重试。', error);
      }
      // Another frame can finish a newer attempt while this request is pending.
      const latestContext = getDeferredChapterContext(deferredContext);
      if (execution?.expired || execution?.terminalExpired) {
        recordExpiredChapterTask(latestContext.state, target.tabKey, target.jobId);
      } else {
        markDeferredChapterResult(latestContext.state, target.tabKey, target.jobId, execution || {}, maxSubmissionAttempts);
      }
      saveDeferredChapterContext(latestContext);
      if (!isDeferredChapterContextCurrent(studyContext)) return;
      if (execution?.manual) return;
      const latestTask = Object.values(latestContext.state.tasks).find((task) => task.tabKey === target.tabKey && task.jobId === target.jobId);
      if (latestTask?.state === 'abandoned') {
        $console.warn(latestTask.terminalExpired ? '此作业已过期，已放弃该任务。' : '章节测试已达到正常重试上限，已放弃该任务。');
      }
      if (latestTask?.state === 'deferred') await sleep(1000);
    }
    if (!isDeferredChapterContextCurrent(studyContext)) return;
    await routeDeferredCourse(getDeferredChapterContext(), opts);
    return;
  }
  if (!isDeferredChapterContextCurrent(studyContext)) return;
  if (opts.mode === 'next') {
    const forwardTab = getNextUninspectedChapterTab(deferredContext.state, deferredContext.tabKeys, deferredContext.tabKey);
    if (forwardTab) {
      exitReason = 'advance-forward-tab';
      await navigateStudyTarget(deferredContext, { tabKey: forwardTab }, opts, 5000, exitReason);
      return;
    }
  }
  (topWindow as Record<string, any>)._preChapterId = '';

  const resetWorkResults = () => {
    workResultsMethods().clearRuntimeControls?.();
    workResultsMethods().setResults?.([]);
  };

  const hasPendingJobAttachments = hasPendingCurrentPageJobAttachments();
  const canCheckSiblingSubTasksAfterProcessedJobs = searchedJobs.length > 0 && !searching && attachmentCount === 0 && !hasPendingJobAttachments;
  const shouldWaitBeforeSiblingSubTaskCheck =
    opts.mode !== 'next' &&
    getSiblingSubTaskTabs().length > 1 &&
    (shouldCheckSiblingSubTasksForState(visibleContentState) || canCheckSiblingSubTasksAfterProcessedJobs);
  if (shouldWaitBeforeSiblingSubTaskCheck) {
    logDebug('info', '同章节子任务刷新等待诊断', {
      studyRunId,
      sourcePosition,
      delayMs: siblingSubTaskRefreshDelayMs,
      visibleContentState,
      hasPendingJobAttachments
    }, undefined, { correlationId: buildChapterCorrelationId(CXAnalyses.getCurrentChapterStayKey()) });
    await sleep(siblingSubTaskRefreshDelayMs);
  }

  const chapterCompletionDiagnostics = getCurrentChapterCompletionDiagnostics();
  const currentChapterFinished = chapterCompletionDiagnostics.currentChapterFinished;
  const chapterStayState = CXAnalyses.getChapterStayState();
  const chapterCorrelationId = buildChapterCorrelationId(chapterStayState.chapterStayKey);
  logDebug('info', '学习页面状态诊断', {
    visibleContentState,
    currentChapterFinished,
    returnedToSameChapter: chapterStayState.returnedToSameChapter,
    repeatCount: chapterStayState.repeatCount,
    activeChapterId: chapterCompletionDiagnostics.activeChapterId,
    activeChapterClassName: chapterCompletionDiagnostics.activeChapterClassName,
    completedIconExists: chapterCompletionDiagnostics.completedIconExists
  }, `学习页面状态诊断详情：visibleContentState=${visibleContentState} currentChapterFinished=${String(currentChapterFinished)} returnedToSameChapter=${String(chapterStayState.returnedToSameChapter)} repeatCount=${chapterStayState.repeatCount} activeChapterId=${chapterCompletionDiagnostics.activeChapterId} activeChapterClassName=${chapterCompletionDiagnostics.activeChapterClassName} completedIconExists=${String(chapterCompletionDiagnostics.completedIconExists)}`, { correlationId: chapterCorrelationId });
  const siblingSubTaskDiagnostics = getSiblingSubTaskDiagnostics();
  const siblingSubTaskProgress = CXAnalyses.getChapterSubTaskProgress();
  const shouldCheckSiblingSubTasks = !hasDeferredChapterTasks && opts.mode !== 'next' && !currentChapterFinished && siblingSubTaskDiagnostics.hasSiblingSubTasks && (shouldCheckSiblingSubTasksForState(visibleContentState) || canCheckSiblingSubTasksAfterProcessedJobs || (siblingSubTaskProgress.attempts > 0 && isVisibleQuestionFallbackState(visibleContentState)));
  logDebug('info', '同章节子任务诊断', {
    visibleContentState,
    currentChapterFinished,
    searchedJobCount: searchedJobs.length,
    siblingSubTaskAttempts: siblingSubTaskProgress.attempts,
    shouldCheckSiblingSubTasks,
    canCheckSiblingSubTasksAfterProcessedJobs,
    hasPendingJobAttachments,
    attachmentCount,
    searching,
    ...siblingSubTaskDiagnostics
  }, `同章节子任务诊断详情：hasSiblingSubTasks=${String(siblingSubTaskDiagnostics.hasSiblingSubTasks)} siblingSubTaskCount=${siblingSubTaskDiagnostics.siblingSubTaskCount} activeSubTaskIndex=${siblingSubTaskDiagnostics.activeSubTaskIndex} activeSubTaskKey=${siblingSubTaskDiagnostics.activeSubTaskKey} siblingSubTaskAttempts=${siblingSubTaskProgress.attempts} tabRootExists=${String(siblingSubTaskDiagnostics.tabRootExists)} shouldCheckSiblingSubTasks=${String(shouldCheckSiblingSubTasks)} canCheckSiblingSubTasksAfterProcessedJobs=${String(canCheckSiblingSubTasksAfterProcessedJobs)} hasPendingJobAttachments=${String(hasPendingJobAttachments)} attachmentCount=${attachmentCount} searching=${String(searching)} currentChapterFinished=${String(currentChapterFinished)} visibleContentState=${visibleContentState} searchedJobCount=${searchedJobs.length}`, { correlationId: chapterCorrelationId });

  const scheduleChapterClick = (targetOrResolver: HTMLElement | null | undefined | (() => HTMLElement | null | undefined), reason: string, delayMs: number) => {
    const resolveTarget = () => typeof targetOrResolver === 'function' ? targetOrResolver() : targetOrResolver;
    const guardKey = CXAnalyses.getCurrentChapterStayKey();
    const sourcePosition = getPagePosition();
    const targetChapterId = resolveTarget()?.parentElement?.getAttribute('id') || null;
    const report = (phase: string) => {
      try {
        logDebug('info', '课程目录跳转诊断', {
          studyRunId, reason, phase, delayMs, sourcePosition, targetChapterId, currentPosition: getPagePosition()
        }, undefined, { correlationId: buildChapterCorrelationId(guardKey) });
      } catch {
        // A click can replace the document before its diagnostic snapshot is read.
      }
    };
    report('scheduled');
    setTimeout(() => {
      if (guardKey !== CXAnalyses.getCurrentChapterStayKey()) {
        report('cancelled-page-changed');
        return;
      }
      const target = resolveTarget();
      if (!target || target.isConnected === false) {
        report('target-unavailable');
        return;
      }
      report('before-click');
      target.click();
      report('click-dispatched');
    }, delayMs);
  };

  const next = async () => {
    resetWorkResults();
    const allSubTasksInspected = CXAnalyses.isInFinalTab() || hasDeferredChapterTasks;
    if (allSubTasksInspected && (await CXAnalyses.isStuckInBreakingMode())) {
      $message.warn('检测到当前课程可能处于闯关模式且重复进入多次，请先手动完成未完成的章节测试。');
      return;
    }

    if (CXAnalyses.isInFinalChapter() && !shouldCheckSiblingSubTasks) {
      let content = '';
      const elements = CXAnalyses.getChapterInfos()
        .filter((el) => el.unFinishCount > 0 || el.element.parentElement?.classList.contains('posCatalog_active'))
        .map((el) => el.element.parentElement as HTMLElement);
      const firstUnfinishedChapter = elements.find((el) => !el.classList.contains('posCatalog_active'));

      if (opts.backToFirstWhenFinish) {
        content = '已经抵达最后一个章节，10秒后返回第一个章节重新开始。';
        showTopCenterNotice(content, { duration: 10000, tone: 'info' });
        scheduleChapterClick(() => topWindow.document.querySelector<HTMLElement>('.posCatalog_name'), 'return-first-chapter', 10000);
        $message.info({ content, duration: 30000 });
      } else if (opts.mode === 'job' && !CXAnalyses.isFinishedAllChapters() && firstUnfinishedChapter) {
        content = '当前章节已完成，正在返回前面的未完成章节继续学习。';
        showTopCenterNotice(content, { duration: 5000, tone: 'info' });
        $message.info(content);
        settingsMethods().notificationBySetting?.(content);
        CXAnalyses.scrollToActiveChapter();
        scheduleChapterClick(firstUnfinishedChapter?.querySelector<HTMLElement>('.posCatalog_name'), 'return-unfinished-chapter', 1000);
        return;
      } else {
        content = CXAnalyses.isFinishedAllChapters()
          ? '全部任务点已完成！'
          : '已经抵达最后一个章节！但仍然有任务点未完成，请手动切换至未完成的章节。';
        if (CXAnalyses.isFinishedAllChapters()) {
          await $modal.alert({
            content,
            icon: 'success',
            allowOutsideClick: false,
            allowEscapeKey: false
          });
        } else {
          showTopCenterNotice(content, { duration: 0, tone: 'warning' });
          $message.warn(content);
        }
      }

      settingsMethods().notificationBySetting?.(content);
      return;
    }

    if (opts.mode === 'job') {
      if (allSubTasksInspected) {
        const elements = CXAnalyses.getChapterInfos()
          .filter((el) => el.unFinishCount > 0 || el.element.parentElement?.classList.contains('posCatalog_active'))
          .map((el) => el.element.parentElement as HTMLElement);

        if (elements.length === 0) {
          const content = '全部任务点已完成！';
          await $modal.alert({
            content,
            icon: 'success',
            allowOutsideClick: false,
            allowEscapeKey: false
          });
          settingsMethods().notificationBySetting?.(content);
          return;
        }

        let nextChapter = elements[0];
        const currentIndex = elements.findIndex((el) => el.classList.contains('posCatalog_active'));
        if (currentIndex !== -1 && currentIndex + 1 < elements.length) {
          nextChapter = elements[currentIndex + 1];
          CXAnalyses.scrollToActiveChapter();
          scheduleChapterClick(nextChapter.querySelector<HTMLElement>('.posCatalog_name'), 'advance-unfinished-chapter', 1000);
        }
      }
    } else if (opts.mode !== 'next') {
      $console.warn('未知的跳转模式，请联系作者反馈');
    }
  };

  if (shouldCheckSiblingSubTasks) {
    exitReason = 'inspect-sibling-subtask';
    const switchedSubTask = CXAnalyses.trySwitchToNextUnvisitedSubTask();
    if (switchedSubTask.switched) {
      const msg = '当前章节仍未完成，正在尝试切换到同章节的其他子任务继续检查。';
      showTopCenterNotice(msg, { duration: 5000, tone: 'info' });
      $message.info(msg);
      $console.info(msg);
      return;
    }

    if (switchedSubTask.paused) {
      const msg = '当前章节的所有子任务已连续检查 3 轮，仍未找到可执行任务，脚本已暂停自动切换。';
      showTopCenterNotice(msg, { duration: 0, tone: 'warning' });
      $message.warn({ content: msg, duration: 0 });
      $console.warn(msg);
      return;
    }

    const msg = '当前章节仍未完成，但未识别到可执行任务，已取消自动跳转。';
    logDebug('warn', '同章节子任务未切换诊断', {
      visibleContentState,
      currentChapterFinished,
      searchedJobCount: searchedJobs.length,
      ...siblingSubTaskDiagnostics,
      switched: switchedSubTask.switched,
      paused: switchedSubTask.paused
    }, undefined, { correlationId: chapterCorrelationId });
    showTopCenterNotice(msg, { duration: 0, tone: 'warning' });
    $message.warn({ content: msg, duration: 0 });
    $console.warn(msg);
    return;
  }

  if (visibleContentState !== 'empty' && visibleContentState !== 'finished-job' && !currentChapterFinished) {
    const msg = '检测到页面存在可处理内容，但当前未识别为标准任务点。';
    const recoveryStorage = getVisibleContentRecoveryStorage();
    if ((typeof courseSession !== 'undefined' && courseSession && !courseSession.canReload())
      || (typeof getTabAnswerPauseController === 'function' && !getTabAnswerPauseController().canReload())) {
      $message.warn('当前运行状态仅保存在内存中，已暂停自动刷新，请手动检查页面。');
      return;
    }
    const recoveryResult = handleVisibleContentRecovery({
      storage: recoveryStorage,
      storageKey: VISIBLE_CONTENT_RECOVERY_STORAGE_KEY,
      signature: buildVisibleContentRecoverySignature(),
      reload: () => {
        topWindow.location['reload']();
      },
      notifyFinalFailure: () => {
        logDebug('warn', '未识别标准任务点刷新兜底耗尽诊断', {
          visibleContentState,
          currentChapterFinished,
          searchedJobCount: searchedJobs.length,
          maxReloads: 3,
          ...siblingSubTaskDiagnostics,
          activeChapterId: chapterCompletionDiagnostics.activeChapterId,
          completedIconExists: chapterCompletionDiagnostics.completedIconExists
        }, undefined, { correlationId: chapterCorrelationId });
      }
    });

    if (recoveryResult === 'reloading') {
      logDebug('info', '未识别标准任务点自动刷新诊断', {
        visibleContentState,
        currentChapterFinished,
        searchedJobCount: searchedJobs.length,
        maxReloads: 3,
        ...siblingSubTaskDiagnostics
      }, undefined, { correlationId: chapterCorrelationId });
      return;
    }

    logDebug('warn', '未识别标准任务点诊断', {
      visibleContentState,
      currentChapterFinished,
      searchedJobCount: searchedJobs.length,
      shouldCheckSiblingSubTasks,
      ...siblingSubTaskDiagnostics,
      activeChapterId: chapterCompletionDiagnostics.activeChapterId,
      completedIconExists: chapterCompletionDiagnostics.completedIconExists
    }, undefined, { correlationId: chapterCorrelationId });
    showTopCenterNotice(msg, { duration: 0, tone: 'warning' });
    $message.warn({ content: msg, duration: 0 });
    $console.warn(msg);
    return;
  }

  if (chapterStayState.returnedToSameChapter && chapterStayState.repeatCount >= 3) {
    await $modal.notice({
      content: '连续 3 次跳转后仍停留在同一页面，自动跳转可能失效，请手动检查课程目录或任务点状态。',
      duration: 0,
      icon: 'warning'
    });
    return;
  }

  if (opts.mode !== 'manually') {
    const msg = '页面任务点已完成，即将跳转。';
    const jumpGuardKey = CXAnalyses.getCurrentChapterStayKey();
    const jumpCorrelationId = buildChapterCorrelationId(jumpGuardKey || chapterStayState.chapterStayKey);
    const owner = topWindow.document;
    const sourceChapterId = CXAnalyses.getCurrentChapterKey();
    const forward = opts.mode === 'next' && !CXAnalyses.isInFinalChapter();
    const target = forward ? resolveForwardStudyChapter(owner, sourceChapterId) : undefined;
    const reportForwardFailure = (reason: string) => {
      exitReason = reason;
      const warning = reason === 'navigation-target-unavailable'
        ? '未找到可进入的下一章，已暂停自动跳转，请手动检查课程目录。'
        : reason === 'navigation-cancelled-page-changed'
          ? '检测到页面已切换，本次自动跳转已取消。'
          : reason === 'navigation-blocked-breaking-mode'
            ? '检测到课程可能处于闯关模式，已暂停跳转，请先手动检查当前章节。'
            : reason === 'navigation-blocked-current-page'
              ? '当前页面仍有未处理任务，已暂停跳转，请手动检查。'
              : '未能进入下一章，已停止自动跳转，请手动切换。';
      logDebug('warn', '课程目录跳转诊断', {
        studyRunId, sourceChapterId, targetChapterId: target?.chapterId ?? null, reason
      }, undefined, { correlationId: jumpCorrelationId });
      showTopCenterNotice(warning, { duration: 0, tone: 'warning' });
      $console.warn(warning);
    };
    if (forward && !target) {
      reportForwardFailure('navigation-target-unavailable');
      return;
    }
    exitReason = forward ? 'navigation-pending' : 'automatic-navigation';
    logDebug('info', '自动跳转守卫诊断', {
      jumpGuardKey,
      visibleContentState,
      currentChapterFinished,
      mode: opts.mode,
      returnedToSameChapter: chapterStayState.returnedToSameChapter,
      repeatCount: chapterStayState.repeatCount
    }, undefined, { correlationId: jumpCorrelationId });
    logDebug('info', '动作节点诊断：准备自动跳转', {
      jumpGuardKey,
      visibleContentState,
      currentChapterFinished,
      mode: opts.mode
    }, undefined, { correlationId: jumpCorrelationId });

    showTopCenterNotice(msg, { duration: 5000, tone: 'success' });
    $message.success(msg);
    $console.info(msg);
    await sleep(5000);
    if (jumpGuardKey && CXAnalyses.getCurrentChapterStayKey() !== jumpGuardKey) {
      exitReason = 'navigation-cancelled-page-changed';
      const cancelMsg = '检测到你已手动切换任务点，本次自动跳转已取消。';
      logDebug('warn', '自动跳转取消诊断', {
        jumpGuardKey,
        latestChapterStayKey: CXAnalyses.getCurrentChapterStayKey(),
        visibleContentState,
        currentChapterFinished
      }, undefined, { correlationId: jumpCorrelationId });

      showTopCenterNotice(cancelMsg, { duration: 5000, tone: 'warning' });
      $message.warn(cancelMsg);
      $console.warn(cancelMsg);
      return;
    }
    if (target) {
      exitReason = await navigateForwardStudyChapter(owner, deferredContext, sourceChapterId, target.chapterId,
        jumpGuardKey, CXAnalyses.isInFinalTab() || hasDeferredChapterTasks, studyRunId);
      if (exitReason !== 'automatic-navigation') reportForwardFailure(exitReason);
      return;
    }
    if (opts.mode === 'next' && !CXAnalyses.isInFinalChapter()) {
      reportForwardFailure('navigation-target-unavailable');
      return;
    }
    await next();
  } else {
    exitReason = 'manual-navigation';
    const msg = '页面任务点已完成，自动跳转已关闭，请手动跳转。';
    showTopCenterNotice(msg, { duration: 0, tone: 'warning' });
    $message.warn({ content: msg, duration: 0 });
    $console.warn(msg);
  }
  } catch (error) {
    exitReason = 'execution-threw';
    throw error;
  } finally {
    try {
      if (sourcePosition) logDebug('info', '学习流程退出诊断', {
        studyRunId,
        reason: exitReason,
        durationMs: Math.max(0, Date.now() - studyStartedAt),
        sourcePosition,
        currentPosition: getPagePosition()
      }, undefined, { correlationId: buildChapterCorrelationId(CXAnalyses.getCurrentChapterStayKey()) });
    } catch {
      // Navigation may destroy access to the document; diagnostics must not mask task results.
    } finally {
      finishStudyTurn();
    }
  }
}

function searchIFrame(root: Document) {
  let list = Array.from(root.querySelectorAll('iframe'));
  const result: HTMLIFrameElement[] = [];
  while (list.length) {
    const frame = list.shift();

    try {
      if (frame?.contentWindow?.document) {
        result.push(frame);
        const frames = frame.contentWindow.document.querySelectorAll('iframe');
        list = list.concat(Array.from(frames || []));
      }
    } catch (e) {
      console.log((e as Error).message);
    }
  }
  return result;
}

function courseWorkFrameIsVisible(frame: HTMLIFrameElement, owner: Document): boolean {
  try {
    let current = frame;
    for (;;) {
      if (current.getClientRects?.().length === 0 || current.closest?.('[hidden], [aria-hidden="true"]')) return false;
      const doc = current.ownerDocument;
      const style = doc?.defaultView?.getComputedStyle(current);
      if (style?.visibility === 'hidden' || style?.visibility === 'collapse') return false;
      if (!doc || doc === owner) return true;
      const parent = doc.defaultView?.frameElement;
      if (parent?.tagName !== 'IFRAME') return false;
      current = parent as HTMLIFrameElement;
    }
  } catch {
    return false;
  }
}

function readCourseWorkFrameIdentity(frame: HTMLIFrameElement, owner: Document): { jobId: string; doc: Document } | undefined {
  const isWorkPath = (path: string) => path === '/ananas/modules/work/index.html' || path === '/mooc-ans/api/work';
  try {
    const doc = frame.contentWindow?.document;
    if (!doc || doc.readyState === 'loading' || !courseWorkFrameIsVisible(frame, owner)) return undefined;
    // A declared src can outlive a frame navigation: use the loaded, same-origin work document.
    const loaded = new URL(doc.URL);
    if (!['http:', 'https:'].includes(loaded.protocol) || loaded.origin !== new URL(owner.URL).origin ||
      !isWorkPath(loaded.pathname)) return undefined;
    const data = frame.getAttribute('data');
    const metadata = data ? JSON.parse(data) : {};
    if (!metadata || typeof metadata !== 'object' || Array.isArray(metadata)) return undefined;
    const hints: unknown[] = [frame.getAttribute('jobid'), frame.getAttribute('_jobid'),
      metadata.jobid, metadata._jobid, ...loaded.searchParams.getAll('jobid')];
    const src = frame.getAttribute('src');
    if (src) {
      const declared = new URL(src, frame.ownerDocument.baseURI);
      if (declared.origin !== loaded.origin) return undefined;
      if (isWorkPath(declared.pathname)) hints.push(...declared.searchParams.getAll('jobid'));
    }
    for (const input of doc.querySelectorAll<HTMLInputElement>('form input[name="jobid"], form input#jobid')) {
      hints.push(input.value);
    }
    const ids = new Set<string>();
    for (const hint of hints) {
      if (hint === undefined || hint === null || hint === '') continue;
      const id = typeof hint === 'string' ? hint : typeof hint === 'number' && Number.isSafeInteger(hint) ? String(hint) : '';
      if (!/^[a-zA-Z0-9._-]{1,96}$/.test(id)) return undefined;
      ids.add(id);
    }
    const jobId = ids.values().next().value;
    return ids.size === 1 && jobId ? { jobId, doc } : undefined;
  } catch {
    return undefined;
  }
}

function findCourseWorkFrame(owner: Document, jobId: string): HTMLIFrameElement | undefined {
  const matches = searchIFrame(owner).filter(frame => readCourseWorkFrameIdentity(frame, owner)?.jobId === jobId);
  return matches.length === 1 ? matches[0] : undefined;
}

function courseStatusIsVisible(element: HTMLElement): boolean {
  const view = element.ownerDocument.defaultView;
  if (!view || !element.getClientRects().length ||
    element.closest('.TiMu, .singleQuesId, script, style, [hidden], [aria-hidden="true"]')) return false;
  if (view.getComputedStyle(element).visibility !== 'visible') return false;
  for (let current: HTMLElement | null = element; current; current = current.parentElement) {
    const style = view.getComputedStyle(current);
    if (style.display === 'none' || Number(style.opacity) === 0 || style.contentVisibility === 'hidden') return false;
  }
  return true;
}

function isChapterTestLateSubmissionAllowed(doc: ParentNode): boolean {
  // Never interpret a conflicting closed status as permission.
  if (isChapterTestExpired(doc)) return false;
  const allowed = (element: HTMLElement) => {
    if (!courseStatusIsVisible(element)) return false;
    const text = (element.innerText || element.textContent || '').replace(/\s+/gu, '');
    return text === '已截止，但允许补交' || text === '（已截止，但允许补交）';
  };
  if (Array.from(doc.querySelectorAll<HTMLElement>('.newTestCon .testTit_status, .CeYan .testTit_status')).some(allowed)) {
    return true;
  }
  return Array.from(doc.querySelectorAll<HTMLElement>('.CeYan .ceyan_name')).some(name => {
    const paragraphs = Array.from(name.querySelectorAll<HTMLElement>('p'));
    return (paragraphs.length ? paragraphs : [name]).some(block =>
      Array.from(block.querySelectorAll<HTMLElement>('span')).some(span =>
        /^截止时间[:：]/u.test((span.innerText || span.textContent || '').replace(/\s+/gu, ''))) &&
      Array.from(block.querySelectorAll<HTMLElement>('.orangeColor, .testTit_status')).some(allowed));
  });
}

function searchJob(opts: StudyOptions, searchedJobs: Job[], retryTarget?: DeferredChapterTask): SearchJobResult {
  const knowCardWin = $gm.unsafeWindow as Window & Record<string, any>;
  const attachments = readCurrentCourseAttachments();
  const deferredContext = getDeferredChapterContext();
  const frames = searchIFrame(knowCardWin.document);
  const workFramesByJob = new Map<string, { frame: HTMLIFrameElement; deadline?: 'closed' | 'late' } | null>();
  const deadlineObservedJobIds = new Set<string>();
  for (const frame of frames) {
    const identity = readCourseWorkFrameIdentity(frame, knowCardWin.document);
    if (identity) {
      const deadline = isChapterTestExpired(identity.doc) ? 'closed'
        : isChapterTestLateSubmissionAllowed(identity.doc) ? 'late' : undefined;
      if (deadline) deadlineObservedJobIds.add(identity.jobId);
      workFramesByJob.set(identity.jobId, workFramesByJob.has(identity.jobId) ? null : { frame, deadline });
    }
  }
  const closedFrames = new Map<HTMLIFrameElement, string>();
  const lateAllowedFrames = new Map<HTMLIFrameElement, string>();
  for (const [jobId, work] of workFramesByJob) {
    if (!work) continue;
    const matching = attachments.filter(item => [item.jobid, item.property._jobid].some(id => id && String(id) === jobId));
    const attachment = matching[0];
    if (matching.length !== 1 || attachment.job !== true || attachment.isPassed === true ||
      (attachment.jobid && attachment.property._jobid && String(attachment.jobid) !== String(attachment.property._jobid))) continue;
    if (work.deadline === 'closed') closedFrames.set(work.frame, jobId);
    else if (work.deadline === 'late') lateAllowedFrames.set(work.frame, jobId);
  }

  const searchJobElement = (root: HTMLIFrameElement) => {
    return domSearch(
      {
        videojs: '#video,#audio',
        chapterTest: '.TiMu',
        read: '#img.imglook',
        pptWithAudio: '.swiper-container',
        hyperlink: '#hyperlink',
        timereader: 'iframe[name="bookifame"][src*="timing"]'
      },
      root.contentWindow!.document
    );
  };

  const search = (root: HTMLIFrameElement, inspectOnly: boolean): SearchJobResult => {
    const win = root.contentWindow;
    const { videojs, read, chapterTest, hyperlink, pptWithAudio, timereader } = searchJobElement(root);
    const workIframeSrc = root.getAttribute('src') || root.getAttribute('_src') || '';
    const knownWorkFrame = workIframeSrc.includes('/ananas/modules/work/index.html') ||
      workIframeSrc.includes('/mooc-ans/api/work');
    const hasVisibleWorkFrame = knownWorkFrame || Boolean(root.getAttribute('jobid') || root.getAttribute('_jobid'));

    if (win && (videojs || read || chapterTest || hyperlink || pptWithAudio || timereader || hasVisibleWorkFrame)) {
      // An ambiguous identity must not let a visibly closed or late-only frame
      // fall back into the normal or retry execution path.
      if ((chapterTest || knownWorkFrame) && (isChapterTestExpired(win.document) ||
        isChapterTestLateSubmissionAllowed(win.document))) {
        return { visibleContentState: 'visible-unmapped' };
      }
      const frameDataStr =
        win.frameElement?.getAttribute('data') ||
        (win.frameElement as HTMLIFrameElement | null)?.contentWindow?.parent.frameElement?.getAttribute('data') ||
        '{}';
      let frameData: Record<string, any> = {};
      let frameDataIssue: 'invalid-json' | 'non-object' | undefined;
      try {
        const parsed = JSON.parse(frameDataStr);
        if (parsed && typeof parsed === 'object' && !Array.isArray(parsed)) frameData = parsed;
        else frameDataIssue = 'non-object';
      } catch {
        frameDataIssue = 'invalid-json';
      }
      const targetJobId = frameData.jobid || frameData._jobid || root.getAttribute('jobid') || root.getAttribute('_jobid')
        || win.document.querySelector<HTMLInputElement>('form #jobid')?.value;
      const searchCorrelationId = buildChapterCorrelationId(CXAnalyses.getCurrentChapterStayKey(), {
        targetJobId: targetJobId ? String(targetJobId) : undefined
      });
      const logSearchSkip = (reason: string, visibleContentState: VisibleContentState, detail: Record<string, unknown> = {}) => {
        logDebug('info', '任务点搜索跳过诊断', {
          reason,
          visibleContentState,
          targetJobId: targetJobId ? String(targetJobId) : null,
          frameSrc: workIframeSrc,
          ...detail
        }, undefined, {
          correlationId: searchCorrelationId,
          throttleKey: `job-search-skip:${searchCorrelationId}:${reason}:${JSON.stringify(detail)}`
        });
      };
      if (frameDataIssue) {
        logDebug('warn', '任务点映射诊断', {
          reason: 'invalid-frame-data',
          frameDataIssue,
          targetJobId: targetJobId ? String(targetJobId) : null,
          frameSrc: workIframeSrc
        }, undefined, { correlationId: searchCorrelationId });
      }
      if (!targetJobId) {
        logSearchSkip('missing-job-id', 'visible-unmapped', {
          frameDataIssue: frameDataIssue ?? null,
          hasVisibleWorkFrame,
          hasVideojs: Boolean(videojs),
          hasChapterTest: Boolean(chapterTest)
        });
        return { visibleContentState: 'visible-unmapped' };
      }
      // The confirmed frames were excluded from the ordinary search loop.
      // A leftover view of the same ID is ambiguous, not another runnable job.
      if (deadlineObservedJobIds.has(String(targetJobId))) {
        logSearchSkip('deadline-identity-conflict', 'visible-unmapped');
        return { visibleContentState: 'visible-unmapped' };
      }
      if (retryTarget && (retryTarget.tabKey !== deferredContext.tabKey || retryTarget.jobId !== String(targetJobId))) {
        logSearchSkip('retry-target-mismatch', 'finished-job', {
          currentTabKey: deferredContext.tabKey,
          retryTabKey: retryTarget.tabKey,
          retryJobId: retryTarget.jobId
        });
        return { visibleContentState: 'finished-job' };
      }
      const deferredTask = Object.values(deferredContext.state.tasks)
        .find((task) => task.tabKey === deferredContext.tabKey && task.jobId === String(targetJobId));
      if (deferredTask && (!retryTarget || deferredTask.state !== 'deferred')) {
        logSearchSkip('deferred-task', 'finished-job', {
          deferredState: deferredTask.state,
          pauseReason: deferredTask.pauseReason ?? null,
          isRetry: Boolean(retryTarget)
        });
        return { visibleContentState: 'finished-job' };
      }

      const attachment: Attachment | undefined = attachments.find((item) => {
        const attachmentJobId = item.jobid || item.property._jobid;
        if (!attachmentJobId) {
          return false;
        }
        return String(attachmentJobId) === String(targetJobId);
      });

      if (!attachment) {
        logSearchSkip('missing-attachment', 'visible-unmapped', {
          attachmentCount: attachments.length
        });
        return { visibleContentState: 'visible-unmapped' };
      }

      const alreadySearchedJob = searchedJobs.find((job) => job.jobId === String(targetJobId));
      if (alreadySearchedJob?.expired) {
        logSearchSkip('expired-job', 'finished-job', {
          taskDiagnostics: getStudyJobDiagnostics(attachment, alreadySearchedJob),
          terminalExpired: alreadySearchedJob.terminalExpired === true
        });
        return { visibleContentState: 'finished-job' };
      }

      const workType = attachment.job ? 'job' : attachment.isPassed ? 'finished' : 'not-job';
      const status = chapterTest ? win.document.querySelector<HTMLElement>('.testTit_status') : undefined;
      const chapterStatusComplete = status?.classList.contains('testTit_status_complete') === true;
      if (chapterTest && chapterStatusComplete && !inspectOnly) {
        uploadVisibleCorrectAnswerEvidence(Array.from(win.document.querySelectorAll<HTMLElement>('.TiMu')), {
          source: 'chaoxing-chapter-result',
          courseName: topWindow.document.querySelector<HTMLElement>('.course-title, .courseName, #courseName')?.innerText?.trim() ?? '',
          titleSelector: '.Zy_TItle .clearfix',
          optionSelector: 'ul li .after,ul li textarea,ul textarea,ul li label:not(.before)',
          titleTransform: (value) => value.replace(/^\d+[。、.]/u, '').replace(/（\d+\.\d+分）/u, '').trim()
        });
      }
      const alreadySearched = alreadySearchedJob !== undefined;
      const isMediaLikeJob = Boolean(videojs || read || hyperlink || pptWithAudio || timereader);
      const alreadyProcessedMediaJob = alreadySearched && workType === 'job' && isMediaLikeJob && !chapterTest;
      const { name, title, bookname, author } = attachment.property;
      const jobName = name || title || (bookname ? `${bookname}${author ?? ''}` : undefined) || '未知任务';
      const frameSrc = root.getAttribute('src') || root.getAttribute('_src') || '';
      const chapterStayKey = CXAnalyses.getCurrentChapterStayKey();
      const jobCorrelationId = buildChapterCorrelationId(chapterStayKey, {
        targetJobId: String(targetJobId),
        jobName
      });

      if (chapterTest) {
        const chapterCandidateDebug = {
          src: root.getAttribute('src') ?? '',
          _src: root.getAttribute('_src') ?? '',
          jobid: root.getAttribute('jobid') ?? '',
          frameDataJobid: frameData.jobid,
          frameData_jobid: frameData._jobid,
          directChapterTest: !!chapterTest,
          nestedIframeCount: win.document.querySelectorAll('iframe').length
        };
        logDebug('info', '章节测试候选 iframe 诊断', chapterCandidateDebug, `章节测试候选 iframe 诊断详情：src=${chapterCandidateDebug.src} _src=${chapterCandidateDebug._src} jobid=${chapterCandidateDebug.jobid} frameDataJobid=${String(chapterCandidateDebug.frameDataJobid ?? '')} frameData_jobid=${String(chapterCandidateDebug.frameData_jobid ?? '')} directChapterTest=${String(chapterCandidateDebug.directChapterTest)} nestedIframeCount=${chapterCandidateDebug.nestedIframeCount}`, {
          correlationId: jobCorrelationId,
          throttleKey: `chapter-candidate:${jobCorrelationId}`
        });

      }

      if (chapterTest) {
        const chapterStatusDebug = {
          jobName,
          attachmentJob: attachment.job,
          attachmentPassed: attachment.isPassed,
          workType,
          alreadySearched,
          chapterStatusComplete,
          statusClass: status?.className ?? '',
          directTiMuCount: win.document.querySelectorAll('.TiMu').length
        };
        logDebug('info', '章节测试状态诊断', chapterStatusDebug, `章节测试状态诊断详情：jobName=${jobName} attachmentJob=${String(chapterStatusDebug.attachmentJob)} attachmentPassed=${String(chapterStatusDebug.attachmentPassed)} workType=${chapterStatusDebug.workType} alreadySearched=${String(chapterStatusDebug.alreadySearched)} chapterStatusComplete=${String(chapterStatusDebug.chapterStatusComplete)} statusClass=${chapterStatusDebug.statusClass} directTiMuCount=${chapterStatusDebug.directTiMuCount}`, {
          correlationId: jobCorrelationId,
          throttleKey: `chapter-status:${jobCorrelationId}:${workType}:${String(chapterStatusComplete)}:${String(alreadySearched)}`
        });

      }

      const visibleContentState: VisibleContentState =
        chapterStatusComplete || alreadyProcessedMediaJob
          ? 'finished-job'
          : workType === 'job'
            ? 'standard-job'
            : workType === 'finished'
              ? 'finished-job'
              : 'visible-nonjob';
      if (inspectOnly) return { visibleContentState };
      const visibleContentStateReason = chapterStatusComplete ? 'chapter-test-complete'
        : alreadyProcessedMediaJob ? 'already-searched-media'
          : workType === 'job' ? 'attachment-job'
            : workType === 'finished' ? 'attachment-passed' : 'non-job';
      const taskDiagnostics = {
        ...getStudyJobDiagnostics(attachment, alreadySearchedJob),
        ...getStudyMediaDiagnostics(win.document),
        visibleContentStateReason,
        chapterStatusApplicable: Boolean(chapterTest),
        currentChapterFinished: CXAnalyses.isCurrentChapterFinished()
      };
      const executionDiagnosticKey = JSON.stringify([
        taskDiagnostics.executionState,
        taskDiagnostics.errorName,
        taskDiagnostics.mediaExecution?.outcome,
        taskDiagnostics.mediaExecution?.completionConfirmed,
        taskDiagnostics.mediaExecution?.completionWaitTimedOut,
        taskDiagnostics.attachmentJob,
        taskDiagnostics.attachmentPassed,
        taskDiagnostics.mediaErrorCode
      ]);

      logDebug('info', '任务点搜索诊断', {
        taskDiagnostics,
        frameSrc,
        targetJobId,
        jobName,
        workType,
        chapterStatusComplete,
        alreadySearched,
        visibleContentState,
        hasVideojs: Boolean(videojs),
        hasChapterTest: Boolean(chapterTest),
        hasRead: Boolean(read),
        hasHyperlink: Boolean(hyperlink),
        hasPptWithAudio: Boolean(pptWithAudio),
        hasTimereader: Boolean(timereader),
        hasVisibleWorkFrame
      }, `任务点搜索诊断详情：frameSrc=${frameSrc} targetJobId=${String(targetJobId)} jobName=${jobName} workType=${workType} chapterStatusComplete=${String(chapterStatusComplete)} alreadySearched=${String(alreadySearched)} visibleContentState=${visibleContentState} hasVideojs=${String(Boolean(videojs))} hasChapterTest=${String(Boolean(chapterTest))} hasRead=${String(Boolean(read))} hasHyperlink=${String(Boolean(hyperlink))} hasPptWithAudio=${String(Boolean(pptWithAudio))} hasTimereader=${String(Boolean(timereader))} hasVisibleWorkFrame=${String(hasVisibleWorkFrame)}`, {
        correlationId: jobCorrelationId,
        throttleKey: `job-search:${jobCorrelationId}:${visibleContentState}:${workType}:${String(alreadySearched)}:${executionDiagnosticKey}`
      });


      if (alreadySearched) {
        logDebug('info', '任务点已处理跳过诊断', {
          taskDiagnostics,
          frameSrc,
          targetJobId,
          jobName,
          visibleContentState,
          hasFunc: false,
          hasPreviousHandler: Boolean(alreadySearchedJob.func),
          handlerScheduled: false,
          reason: 'already-searched'
        }, undefined, {
          correlationId: jobCorrelationId,
          throttleKey: `job-skip:${jobCorrelationId}:already-searched:${executionDiagnosticKey}`
        });

        return { visibleContentState };
      }

      let func: Job['func'];

      if (videojs) {
        if (!opts.enableMedia) {
          const msg = `音视频自动学习功能已被关闭。${jobName} 即将跳过`;
          $message.warn({ content: msg, duration: 10000 });
          $console.warn(msg);
        } else if (workType === 'job' || (workType === 'finished' && opts.restudy) || (workType === 'not-job' && opts.forceLearn)) {
          func = async () => {
            clearTopCenterNotice();
            scrollToLearningTask(root);
            logDebug('info', '动作节点诊断：开始媒体任务', {
              frameSrc,
              targetJobId,
              jobName,
              workType,
              visibleContentState
            }, undefined, { correlationId: jobCorrelationId });
            const msg = `即将${workType === 'finished' && opts.restudy ? '重新' : workType === 'not-job' && opts.forceLearn ? '强制' : ''}播放 : ${jobName}`;
            $message.info(msg);
            $console.log(msg);
            job.mediaExecution = await JobRunner.media(opts, win.document, attachment);
          };
        }
      } else if (chapterTest) {
        if (!opts.enableAnswer) {
          const msg = `自动答题总开关已关闭。${jobName} 即将跳过`;
          $message.warn({ content: msg, duration: 10000 });
          $console.warn(msg);
          return { visibleContentState, blocked: { jobId: String(targetJobId), reason: 'disabled' } };
        } else if (!opts.enableChapterTest) {
          const msg = `章节测试自动答题功能已被关闭。${jobName} 即将跳过`;
          $message.warn({ content: msg, duration: 10000 });
          $console.warn(msg);
          return { visibleContentState, blocked: { jobId: String(targetJobId), reason: 'disabled' } };
        } else {
          if (chapterStatusComplete) {
            const msg = `章节测试已完成 : ${jobName}`;
            $message.success(msg);
            $console.log(msg);
            return { visibleContentState: 'finished-job' };
          } else if (workType === 'job') {
            func = async (finalAttempt = false) => {
              clearTopCenterNotice();
              scrollToLearningTask(root);
              logDebug('info', '动作节点诊断：开始章节答题', {
                frameSrc,
                targetJobId,
                jobName,
                workType,
                visibleContentState,
                fallback: false
              }, undefined, { correlationId: jobCorrelationId });
              const msg = `正在处理章节测试 : ${jobName}`;
              $message.info(msg);
              $console.log(msg);
              job.expired = false;
              const chapterResult = await JobRunner.chapter(root, opts.workOptions, {
                retry: finalAttempt
              });
              if (chapterResult.expired) {
                job.expired = true;
                job.terminalExpired = chapterResult.terminalExpired === true;
                logDebug('info', '章节测试已截止，跳过答题提交', {
                  frameSrc,
                  targetJobId,
                  jobName,
                  fallback: false
                }, undefined, { correlationId: jobCorrelationId });
                return {
                  expired: true,
                  staticExpired: chapterResult.staticExpired,
                  terminalExpired: chapterResult.terminalExpired
                };
              }
              if (chapterResult.manual) {
                return { manual: true };
              }
              if (!finalAttempt && !chapterResult.finished && !CXAnalyses.isCurrentChapterFinished()) {
                logDebug('warn', '章节测试未完成重试诊断', {
                  frameSrc,
                  targetJobId,
                  jobName,
                  finishedRate: chapterResult.finishedRate,
                  uploadable: chapterResult.uploadable
                }, undefined, { correlationId: jobCorrelationId });
              }
              return chapterResult;
            };
          } else if (opts.enableVisibleQuestionFallback && isVisibleQuestionFallbackState(visibleContentState)) {
            func = async (finalAttempt = false) => {
              clearTopCenterNotice();
              scrollToLearningTask(root);
              logDebug('info', '动作节点诊断：开始章节答题', {
                frameSrc,
                targetJobId,
                jobName,
                workType,
                visibleContentState,
                fallback: true
              }, undefined, { correlationId: jobCorrelationId });
              const msg = '正在尝试兜底处理当前可见题目';
              $message.info(msg);
              $console.log(msg);
              job.expired = false;
              const chapterResult = await JobRunner.chapter(root, opts.workOptions, {
                retry: finalAttempt
              });
              if (chapterResult.expired) {
                job.expired = true;
                job.terminalExpired = chapterResult.terminalExpired === true;
                logDebug('info', '章节测试已截止，跳过答题提交', {
                  frameSrc,
                  targetJobId,
                  jobName,
                  fallback: true
                }, undefined, { correlationId: jobCorrelationId });
                return {
                  expired: true,
                  staticExpired: chapterResult.staticExpired,
                  terminalExpired: chapterResult.terminalExpired
                };
              }
              if (chapterResult.manual) {
                return { manual: true };
              }
              if (!finalAttempt && !chapterResult.finished && !CXAnalyses.isCurrentChapterFinished()) {
                logDebug('warn', '章节测试未完成重试诊断', {
                  frameSrc,
                  targetJobId,
                  jobName,
                  finishedRate: chapterResult.finishedRate,
                  uploadable: chapterResult.uploadable
                }, undefined, { correlationId: jobCorrelationId });
              }
              return chapterResult;
            };
          }
        }
      } else if (read || pptWithAudio || timereader) {
        if (!opts.enablePPT) {
          const msg = `PPT/书籍阅读功能已被关闭。${jobName} 即将跳过`;
          $message.warn({ content: msg, duration: 10000 });
          $console.warn(msg);
        } else if (attachment.job) {
          func = async () => {
            clearTopCenterNotice();
            scrollToLearningTask(root);
            const msg = `正在学习 : ${jobName}`;
            $message.info(msg);
            $console.log(msg);
            if (read) {
              await JobRunner.read(win as Window & { finishJob?: () => void }, attachment);
            } else if (timereader) {
              await JobRunner.timereader(timereader as HTMLIFrameElement, attachment);
            } else {
              await JobRunner.readPPTWithAudio(win as Window & { swiperNext?: () => void }, attachment);
            }
          };
        }
      } else if (hyperlink) {
        if (!opts.enableHyperlink) {
          const msg = `链接任务点已被关闭。${jobName} 即将跳过`;
          $message.warn({ content: msg, duration: 10000 });
          $console.warn(msg);
        } else if (attachment.job) {
          func = async () => {
            clearTopCenterNotice();
            scrollToLearningTask(root);
            const msg = `正在完成链接阅读任务 : ${jobName}`;
            $message.info(msg);
            $console.log(msg);
            await JobRunner.hyperlink(hyperlink as HTMLElement);
          };
        }
      }

      if (!func) {
        logDebug('info', '任务点已处理跳过诊断', {
          taskDiagnostics,
          frameSrc,
          targetJobId,
          jobName,
          visibleContentState,
          hasFunc: false,
          reason: 'no-runnable-handler'
        }, undefined, {
          correlationId: jobCorrelationId,
          throttleKey: `job-skip:${jobCorrelationId}:no-runnable-handler`
        });

        return { visibleContentState, ...(hasVisibleWorkFrame ? {
          blocked: { jobId: String(targetJobId), reason: 'not-ready' as const }
        } : {}) };
      }

      const job: Job = {
        mid: attachment.property.mid,
        jobId: String(targetJobId),
        chapterTest: Boolean(chapterTest),
        attachment,
        executionState: 'queued',
        func: async (finalAttempt = false) => {
          job.executionState = 'running';
          job.executionStartedAt = Date.now();
          job.executionEndedAt = undefined;
          job.executionErrorName = undefined;
          job.mediaExecution = undefined;
          try {
            const result = await func(finalAttempt);
            job.executionState = 'returned';
            return result;
          } catch (error) {
            job.executionState = 'threw';
            const name = error && typeof error === 'object' && 'name' in error ? error.name : undefined;
            job.executionErrorName = typeof name === 'string'
              && ['Error', 'TypeError', 'RangeError', 'ReferenceError', 'SyntaxError', 'URIError', 'EvalError', 'DOMException', 'AbortError'].includes(name)
              ? name : 'UnknownError';
            throw error;
          } finally {
            job.executionEndedAt = Date.now();
            try {
              logDebug(job.executionState === 'threw' ? 'error' : 'info', '任务执行结果诊断', {
                targetJobId,
                jobName,
                finalAttempt,
                taskDiagnostics: {
                  ...getStudyJobDiagnostics(attachment, job),
                  ...getStudyMediaDiagnostics(win.document)
                },
                currentChapterFinished: CXAnalyses.isCurrentChapterFinished()
              }, undefined, { correlationId: jobCorrelationId });
            } catch {
              // Frame navigation and diagnostics must not replace the task result.
            }
          }
        }
      };

      logDebug('info', '任务点入队诊断', {
        taskDiagnostics: {
          ...taskDiagnostics,
          ...getStudyJobDiagnostics(attachment, job)
        },
        frameSrc,
        targetJobId,
        jobName,
        visibleContentState,
        hasFunc: true,
        reason: 'job-enqueued'
      }, undefined, { correlationId: jobCorrelationId });


      searchedJobs.push(job);
      return { job, visibleContentState };
    }

    return { visibleContentState: 'empty' };
  };

  let visibleContentState: VisibleContentState = 'empty';
  let blocked: SearchJobResult['blocked'];
  let ordinary: SearchJobResult | undefined;
  let unmappedContent = false;
  for (const iframe of frames) {
    // Even a legacy ordinary retry becomes a typed deadline result; the
    // course's deferred stage owns any subsequent allowed submission.
    if (closedFrames.has(iframe) || lateAllowedFrames.has(iframe)) continue;
    const result = search(iframe, ordinary !== undefined);
    if (result.job && !ordinary) ordinary = result;
    if ((result.visibleContentState === 'visible-unmapped' || result.visibleContentState === 'visible-nonjob') &&
      courseWorkFrameIsVisible(iframe, knowCardWin.document)) unmappedContent = true;
    visibleContentState = mergeVisibleContentState(visibleContentState, result.visibleContentState);
    blocked ??= result.blocked;
  }

  return {
    ...(ordinary ?? { visibleContentState, ...(blocked ? { blocked } : {}) }),
    ...(closedFrames.size ? { confirmedExpiredJobIds: [...closedFrames.values()] } : {}),
    ...(lateAllowedFrames.size ? { lateAllowedJobIds: [...lateAllowedFrames.values()] } : {}),
    ...(unmappedContent ? { unmappedContent } : {})
  };
}

export function fixedVideoProgress() {
  const bar = state.study.videojs?.querySelector<HTMLElement>('.vjs-control-bar');
  if (bar) {
    bar.style.opacity = '1';
  }
}

const JobRunner = {
  async media(setting: Pick<StudyOptions, 'playbackRate' | 'volume' | 'muteMedia' | 'videoQuizStrategy' | 'enableAnswer'>, doc: Document, attachment?: Attachment): Promise<MediaExecutionDiagnostics> {
    const { playbackRate = 1, volume = 0, muteMedia = true } = setting;
    const startedAt = Date.now();
    const ownerChapterStayKey = CXAnalyses.getCurrentChapterStayKey();
    const mediaCorrelationId = buildChapterCorrelationId(ownerChapterStayKey, {
      targetJobId: attachment?.jobid || attachment?.property?._jobid,
      jobName: attachment?.property?.name || attachment?.property?.title
    });
    const logMediaPhase = (phase: string, detail: Record<string, unknown> = {}, level: 'info' | 'warn' | 'error' = 'info') => {
      logDebug(level, '媒体任务阶段诊断', {
        targetJobId: attachment?.jobid || attachment?.property?._jobid || '',
        phase,
        ...detail,
        media: getStudyMediaDiagnostics(doc),
        attachment: getStudyAttachmentDiagnostics(attachment),
        elapsedMs: Math.max(0, Date.now() - startedAt)
      }, undefined, { correlationId: mediaCorrelationId });
    };
    let completedAttachment = attachment;
    const reportResult = (
      outcome: MediaExecutionDiagnostics['outcome'],
      attachmentWaitResult: boolean | null = null,
      chapterWaitResult: boolean | null = null,
      attemptedRouteCount = 0,
      completionWaitDurationMs = 0,
      errorName?: string
    ): MediaExecutionDiagnostics => {
      const attachmentDiagnostics = getStudyAttachmentDiagnostics(completedAttachment);
      const completionSource = attachmentDiagnostics.attachmentPassed === true ? 'attachment-passed'
        : attachmentDiagnostics.attachmentJob === false ? 'attachment-no-longer-job'
          : chapterWaitResult === true ? 'chapter-icon' : 'none';
      const mediaDiagnostics = getStudyMediaDiagnostics(doc);
      const result: MediaExecutionDiagnostics = {
        outcome,
        completionConfirmed: completionSource !== 'none',
        completionSource,
        completionWaitTimedOut: attachmentWaitResult === false && chapterWaitResult === false,
        completionWaitDurationMs,
        executionDurationMs: Math.max(0, Date.now() - startedAt),
        attemptedRouteCount,
        attachmentWaitResult,
        chapterWaitResult,
        ...attachmentDiagnostics,
        ...mediaDiagnostics
      };
      const level = outcome !== 'ended' ? 'error' : result.completionConfirmed ? 'info' : 'warn';
      logDebug(level, '媒体任务执行结果诊断', {
        targetJobId: attachment?.jobid || attachment?.property?._jobid || '',
        jobName: attachment?.property?.name || attachment?.property?.title || '',
        outcome,
        completionConfirmed: result.completionConfirmed,
        completionSource,
        mediaExecution: {
          outcome,
          completionConfirmed: result.completionConfirmed,
          completionSource,
          completionWaitTimedOut: result.completionWaitTimedOut,
          completionWaitDurationMs,
          executionDurationMs: result.executionDurationMs,
          attemptedRouteCount,
          attachmentWaitResult,
          chapterWaitResult,
          attachment: attachmentDiagnostics,
          media: mediaDiagnostics
        },
        ...(errorName ? { errorName } : {})
      }, `媒体执行结果：outcome=${outcome} completionConfirmed=${String(result.completionConfirmed)} source=${completionSource} waitTimedOut=${String(result.completionWaitTimedOut)}`, {
        correlationId: mediaCorrelationId
      });
      return result;
    };

    logMediaPhase('media-wait-start');
    let media: HTMLVideoElement | HTMLAudioElement | undefined;
    try {
      media = await waitForMedia({ root: doc });
    } catch (error) {
      const name = error && typeof error === 'object' && 'name' in error ? error.name : undefined;
      const errorName = typeof name === 'string'
        && ['Error', 'TypeError', 'RangeError', 'ReferenceError', 'SyntaxError', 'URIError', 'EvalError', 'DOMException', 'AbortError'].includes(name)
        ? name : 'UnknownError';
      try {
        reportResult('media-wait-failed', null, null, 0, 0, errorName);
      } catch {
        // A diagnostic failure must not replace the original media wait error.
      }
      throw error;
    }
    const { videojs } = domSearch({ videojs: '#video,#audio' }, doc);
    logMediaPhase('player-detected', { playerPresent: Boolean(videojs) });
    if (!videojs || !media) {
      $console.error('视频检测不到，请尝试刷新或者手动切换下一章。');
      return reportResult('media-not-found');
    }

    state.study.videojs = videojs as HTMLElement;
    (topWindow as Record<string, any>).currentMedia = media;
    fixedVideoProgress();

    return new Promise<MediaExecutionDiagnostics>((resolve) => {
      const attemptedVideoRoutes = new Set<unknown>();
      let settled = false;
      let ending = false;
      let reloadInterval: ReturnType<typeof setInterval> | undefined;
      let heartbeatInterval: ReturnType<typeof setInterval> | undefined;
      let startTimeout: ReturnType<typeof setTimeout> | undefined;
      let failureTimeout: ReturnType<typeof setTimeout> | undefined;
      const listeners = new Map<string, EventListener>();
      const cleanup = () => {
        clearInterval(reloadInterval);
        clearInterval(heartbeatInterval);
        clearTimeout(startTimeout);
        clearTimeout(failureTimeout);
        listeners.forEach((listener, event) => media.removeEventListener(event, listener));
        listeners.clear();
        if ((topWindow as Record<string, any>).currentMedia === media) {
          (topWindow as Record<string, any>).currentMedia = undefined;
          if (state.study.videojs === videojs) state.study.videojs = undefined;
        }
      };
      const finishMedia = (
        outcome: MediaExecutionDiagnostics['outcome'],
        attachmentWaitResult: boolean | null = null,
        chapterWaitResult: boolean | null = null,
        completionWaitDurationMs = 0
      ) => {
        if (settled) return;
        settled = true;
        cleanup();
        resolve(reportResult(outcome, attachmentWaitResult, chapterWaitResult, attemptedVideoRoutes.size, completionWaitDurationMs));
      };
      if (setting.enableAnswer && setting.videoQuizStrategy === 'random') {
        const loop = async (): Promise<void> => {
          while (!settled && !ending) {
            const submitBtn = () => doc.querySelector<HTMLElement>('#videoquiz-submit');
            if (submitBtn()) {
              const list = Array.from(doc.querySelectorAll<HTMLElement>('.ans-videoquiz-opt label'));
              list[Math.floor(Math.random() * list.length)]?.click();
              submitBtn()?.click();
              await sleep(3000);
              if (settled || ending) return;
              doc.querySelector<HTMLElement>('#video .ans-videoquiz')?.remove();
              Array.from(doc.querySelectorAll<HTMLElement>('.x-component-default')).forEach((com) => {
                com.style.display = 'none';
              });
            }
            await sleep(3000);
          }
        };
        void loop().catch(() => logMediaPhase('quiz-loop-failed', {}, 'warn'));
      }
      let lastVideoRouteSwitchAt: number | undefined;
      let lastVideoRouteWaitLoggedAt: number | undefined;
      let lastVideoRouteStateKey: string | undefined;
      reloadInterval = setInterval(() => {
        if (settled || ending) return;
        const videoDiagnostics = inspectVideoLoadState(doc);
        const videoRouteStateKey = JSON.stringify({
          failureTextDetected: videoDiagnostics.failureTextDetected,
          errorElementVisible: videoDiagnostics.errorElementVisible,
          loadFailureReason: videoDiagnostics.loadFailureReason,
          mediaLoaded: videoDiagnostics.mediaLoaded,
          mediaPaused: videoDiagnostics.mediaPaused,
          mediaErrorCode: videoDiagnostics.mediaErrorCode,
          routeControls: videoDiagnostics.routeControls
        });
        if (
          videoRouteStateKey !== lastVideoRouteStateKey &&
          (videoDiagnostics.failureTextDetected || videoDiagnostics.loadFailureDetected || lastVideoRouteSwitchAt !== undefined)
        ) {
          lastVideoRouteStateKey = videoRouteStateKey;
          logDebug('info', '视频线路状态诊断', {
            ...videoDiagnostics,
            attemptedRouteCount: attemptedVideoRoutes.size
          }, `视频状态：loadFailure=${String(videoDiagnostics.loadFailureDetected)} reason=${videoDiagnostics.loadFailureReason} failureText=${String(videoDiagnostics.failureTextDetected)} errorVisible=${String(videoDiagnostics.errorElementVisible)} mediaLoaded=${String(videoDiagnostics.mediaLoaded)} playbackHealthy=${String(videoDiagnostics.playbackHealthy)} paused=${String(videoDiagnostics.mediaPaused)} readyState=${String(videoDiagnostics.mediaReadyState)} currentTime=${String(videoDiagnostics.mediaCurrentTime)}`, { correlationId: mediaCorrelationId });
        }

        if (videoDiagnostics.loadFailureDetected && shouldWaitAfterVideoRouteSwitch(lastVideoRouteSwitchAt)) {
          if (lastVideoRouteWaitLoggedAt !== lastVideoRouteSwitchAt) {
            lastVideoRouteWaitLoggedAt = lastVideoRouteSwitchAt;
            logDebug('info', '视频线路切换等待诊断', {
              attemptedRouteCount: attemptedVideoRoutes.size,
              ...videoDiagnostics,
              graceMs: VIDEO_ROUTE_SWITCH_GRACE_MS,
              jobName: attachment?.property?.name || attachment?.property?.title || '',
              targetJobId: attachment?.jobid || attachment?.property?._jobid || ''
            }, '备用线路已切换，等待播放器完成线路加载。', { correlationId: mediaCorrelationId });
          }
          return;
        }

        if (trySwitchVideoRoute(doc, attemptedVideoRoutes)) {
          lastVideoRouteSwitchAt = Date.now();
          logDebug('warn', '视频线路切换诊断', {
            attemptedRouteCount: attemptedVideoRoutes.size,
            ...videoDiagnostics,
            jobName: attachment?.property?.name || attachment?.property?.title || '',
            targetJobId: attachment?.jobid || attachment?.property?._jobid || ''
          }, `检测到视频加载失败，正在尝试切换备用线路（已尝试 ${attemptedVideoRoutes.size} 条线路，含初始线路）。`, { correlationId: mediaCorrelationId });
          $console.warn('检测到视频加载失败，正在尝试切换备用线路。');
          $message.warn('检测到视频加载失败，正在尝试切换备用线路。');
          return;
        }

        if (isVideoLoadFailure(doc)) {
          logDebug('error', '视频线路切换失败诊断', {
            attemptedRouteCount: attemptedVideoRoutes.size,
            ...videoDiagnostics,
            jobName: attachment?.property?.name || attachment?.property?.title || '',
            targetJobId: attachment?.jobid || attachment?.property?._jobid || ''
          }, '视频加载失败且没有可用备用线路，即将跳过视频。', { correlationId: mediaCorrelationId });
          $console.error('检测到视频加载失败，即将跳过视频。');
          $message.error('检测到视频加载失败，即将跳过视频。');
          clearInterval(reloadInterval);
          failureTimeout = setTimeout(() => finishMedia('load-failed'), 3000);
        }

        if (!shouldWaitAfterVideoRouteSwitch(lastVideoRouteSwitchAt)) {
          lastVideoRouteSwitchAt = undefined;
        }
      }, 3000);

      const requestPlay = async (reason: 'startup' | 'pause') => {
        if (settled || ending || media.ended) return;
        logMediaPhase('play-request', { reason });
        const played = await playMedia(() => {
          if (settled || ending || media.ended) return;
          return media.play();
        });
        if (settled || ending) return;
        if (played) media.playbackRate = playbackRate;
        logMediaPhase('play-result', { reason, played }, played ? 'info' : 'warn');
      };
      let recoveringPause = false;
      const playFunction = async () => {
        if (settled || ending || recoveringPause) return;
        recoveringPause = true;
        try {
          if (hasFaceRecognition()) await waitForFaceRecognition();
          if (settled || ending) return;
          if (hasNewFaceRecognition()) await waitForNewFaceRecognition();
          if (settled || ending || media.ended) return;
          await sleep(1000);
          await requestPlay('pause');
        } finally {
          recoveringPause = false;
        }
      };
      let lastEventState = '';
      const logEvent = (event: string) => {
        const { mediaCurrentTime: _time, mediaDuration: _duration, ...snapshot } = getStudyMediaDiagnostics(doc);
        const key = JSON.stringify({ event, ...snapshot });
        if (key === lastEventState) return;
        lastEventState = key;
        logMediaPhase('media-event', { event }, event === 'error' ? 'warn' : 'info');
      };
      const listen = (event: string, listener: EventListener) => {
        listeners.set(event, listener);
        media.addEventListener(event, listener);
      };
      const onPause = () => {
        if (settled || ending) return;
        logEvent('pause');
        void playFunction().catch(() => logMediaPhase('pause-recovery-failed', {}, 'warn'));
      };

      listen('pause', onPause);
      for (const event of ['playing', 'waiting', 'error']) listen(event, () => {
        if (!settled && !ending) logEvent(event);
      });
      listen('ended', async () => {
        if (settled || ending) return;
        ending = true;
        logEvent('ended');
        media.removeEventListener('pause', onPause);
        $console.log('视频播放完毕');
        clearInterval(reloadInterval);
        clearTimeout(startTimeout);
        const completionWaitStartedAt = Date.now();
        logMediaPhase('attachment-wait-start', { timeoutMs: 15000 });
        const finished = await waitForAttachmentComplete(attachment, 15000, undefined, observation => {
          completedAttachment = observation;
        });
        if (settled) return;
        logMediaPhase('attachment-wait-result', { waitResult: finished });
        let chapterFinished: boolean | null = null;
        const isOwnerChapterCurrent = () => Boolean(ownerChapterStayKey && CXAnalyses.getCurrentChapterStayKey() === ownerChapterStayKey);
        if (!finished && isOwnerChapterCurrent()) {
          logMediaPhase('chapter-wait-start', { timeoutMs: 10000 });
          chapterFinished = await waitForCurrentChapterFinished(10000);
          if (settled) return;
          const ownerChapterCurrent = isOwnerChapterCurrent();
          if (!ownerChapterCurrent) chapterFinished = null;
          logMediaPhase('chapter-wait-result', { confirmed: chapterFinished, ownerChapterCurrent });
        } else if (!finished) {
          logMediaPhase('chapter-wait-skipped', { reason: 'owner-chapter-changed-or-unknown' }, 'warn');
        }
        finishMedia('ended', finished, chapterFinished, Math.max(0, Date.now() - completionWaitStartedAt));
      });
      heartbeatInterval = setInterval(() => {
        if (!settled) logMediaPhase('heartbeat', { awaitingCompletion: ending });
      }, 30000);

      $console.log('视频开始播放');
      media.muted = muteMedia;
      media.volume = volume;
      media.currentTime = 0;

      startTimeout = setTimeout(() => requestPlay('startup'), 200);
    });
  },
  async read(win: Window & { finishJob?: () => void }, attachment?: Attachment) {
    await waitForElement(() => (win.document.readyState === 'complete' ? win.document.body ?? undefined : undefined), {
      timeout_seconds: 10,
      check_period_ms: 500
    });

    win.finishJob?.();
    await sleep(3000);

    const finished = await waitForAttachmentComplete(attachment, 15000);
    if (!finished) {
      await waitForCurrentChapterFinished(10000);
    }
  },
  async timereader(iframe: HTMLIFrameElement, attachment?: Attachment) {
    const src = iframe.getAttribute('src')?.toString() || '';
    const timing = src ? parseInt(new URL(src).searchParams.get('timing')?.toString() || '60') : 60;
    $message.info({
      content: `正在学习长时阅读任务，请稍等，不要切换..（预计${(timing + 3) * 3}秒）`,
      duration: (timing + 3) * 3000
    });
    await sleep((timing + 3) * 3 * 1000);
    const finished = await waitForAttachmentComplete(attachment, 15000);
    if (!finished) {
      await waitForCurrentChapterFinished(10000);
    }
    $message.success('长时阅读任务完成！');
    await sleep(5000);
  },
  async chapter(
    frame: HTMLIFrameElement,
    options: CommonWorkOptions,
    runOptions: { retry?: boolean } = {}
  ): Promise<ChapterTaskResult> {
    const {
      answererWrappers,
      searchDelaySeconds,
      upload,
      thread,
      stopSecondWhenFinish,
      redundanceWordsText,
      answerSeparators,
      answerMatchMode,
      enableRandomFallbackAnswer,
      enableAIFallbackAnswer,
      deepThinking,
      aiFallbackFailureAction
    } = options;

    $console.info('开始章节测试');
    const frameWindow = frame.contentWindow;
    const frameDocument = frameWindow?.document;
    if (!frameWindow || !frameDocument) {
      $console.warn('章节测试窗口不可访问，已跳过。');
      return { finished: false, disposition: 'not-ready' };
    }
    const chapterTaskContext = getDeferredChapterContext();
    const chapterTaskJobId = frameDocument.querySelector<HTMLInputElement>('form #jobid,form input[name="jobid"]')?.value
      || frame.getAttribute('jobid') || (() => {
        try { const data = JSON.parse(frame.getAttribute('data') || '{}'); return String(data.jobid || data._jobid || ''); }
        catch { return ''; }
      })();

    const { TiMu } = domSearchAll({ TiMu: '.TiMu' }, frameDocument);
    const roots = TiMu;
    const nestedWorkIframes = Array.from(frameDocument.querySelectorAll<HTMLIFrameElement>('iframe')).filter((item) => {
      const name = item.getAttribute('name') ?? '';
      const id = item.getAttribute('id') ?? '';
      const src = item.getAttribute('src') ?? item.getAttribute('_src') ?? '';
      return name === 'frame_content' || id === 'frame_content' || /work/i.test(src);
    });
    const expired = isChapterTestExpired(frameDocument);
    if (expired) {
      $console.warn('章节测试已截止，不能作答，已跳过答题和提交。');
      $message.warn('章节测试已截止，不能作答，已跳过答题和提交。');
      return { finished: true, expired: true, staticExpired: true };
    }
    if (answererWrappers === undefined || answererWrappers.length === 0) {
      if (getStoredTikuAdapterConfig().key.trim()) answerWrapperEmptyWarning(0);
      return { finished: false, disposition: 'disabled' };
    }
    if (!(await allowTikuWork())) return { finished: false, disposition: 'disabled' };
    await mappingRecognize(frameDocument);
    const chapterFrameDebug = {
      src: frame.getAttribute('src') ?? '',
      _src: frame.getAttribute('_src') ?? '',
      jobid: frame.getAttribute('jobid') ?? '',
      directTiMuCount: roots.length,
      nestedWorkIframeCount: nestedWorkIframes.length
    };
    logDebug('info', '章节测试框架诊断', chapterFrameDebug, `章节测试框架诊断详情：src=${chapterFrameDebug.src} _src=${chapterFrameDebug._src} jobid=${chapterFrameDebug.jobid} directTiMuCount=${chapterFrameDebug.directTiMuCount} nestedWorkIframeCount=${chapterFrameDebug.nestedWorkIframeCount}`, { correlationId: buildChapterCorrelationId(CXAnalyses.getCurrentChapterStayKey()) });

    if (roots.length === 0) {
      const innerFrame = nestedWorkIframes[0];
      const innerDocument = innerFrame?.contentWindow?.document;
      const innerTiMuCount = innerDocument ? innerDocument.querySelectorAll('.TiMu').length : 0;
      $console.warn('未找到章节测试题目，已跳过。', {
        innerFrameExists: !!innerFrame,
        innerTiMuCount
      });
      $console.warn(`章节测试未命中题目详情：innerFrameExists=${String(!!innerFrame)} innerTiMuCount=${innerTiMuCount}`);
      return { finished: false, disposition: 'not-ready' };
    }

    const chapterActionCorrelationId = buildChapterCorrelationId(CXAnalyses.getCurrentChapterStayKey(), {
      targetJobId: frame.getAttribute('jobid') ?? frame.getAttribute('data') ?? '',
      jobName: 'chapter-test'
    });
    await waitForChapterQuestionTypeReadiness(roots, {
      correlationId: chapterActionCorrelationId
    });

    renderMethods().normal?.();
    workResultsMethods().init?.({ questionPositionSyncHandlerType: 'cx' });
    renderMethods().pin?.(CommonProject.scripts.workResults);

    const chapterTestTaskQuestionTitleTransform = (titles: (HTMLElement | undefined)[]) => {
      const removed = removeRedundantWords(
        titles.map((t) => (t ? optimizationElementWithImage(t, true).innerText : '')).join(','),
        redundanceWordsText.split('\n')
      );

      return removed
        .trim()
        .replace(/^\d+[。、.]/, '')
        .replace(/（\d+\.\d+分）/, '')
        .replace(/\(..题, \d+?分\)/, '')
        .replace(/\(..题, \d+\.\d+分\)/, '')
        .replace(/[[(【（](..题|名词解释|完形填空|阅读理解)[\])】）]/, '')
        .trim();
    };

    const authorizeManualAnswer = createWindowsManualAnswerGateController([frameDocument, document]);
    const answerRun = createCxAnswerRunScope();
    const initialAnswerRun = answerRun.capture();
    const assertInitialAnswerRun = () => {
      if (!answerRun.isCurrent(initialAnswerRun)) throw new Error('本轮答题已清空。');
    };
    const waitForInitialAnswerRun = async <T>(task: Promise<T>): Promise<T> => {
      assertInitialAnswerRun();
      const result = await answerRun.wait(task);
      assertInitialAnswerRun();
      return result;
    };

    const imageSession = createQuestionImageSession(getStoredTikuAdapterConfig, answerRun.capture, { disableOptionalImages: isWindowsHostRuntime() });
    const deduplicateSearchRequest = createSearchRequestDeduplicator<SearchInformation[]>();
    const createChapterWorker = (
      questionRoots: HTMLElement[],
      workerOptions: {
        forceAIFallbackOnly?: boolean;
        skipCache?: boolean;
        onCacheableResult?: (result: SimplifyWorkResult) => void;
        suppressWorkResultsPanelUpdate?: boolean;
      } = {}
    ) =>
      answerRun.track(trackTikuAdapterWorker(authorizeManualAnswer(new OCSWorker({
        root: questionRoots,
        elements: {
          title: '.Zy_TItle .clearfix',
          options: 'ul li .after,ul li textarea,ul textarea,ul li label:not(.before)',
          type: 'input[id^="answertype"],input[name^="answertype"]',
          lineAnswerInput: '.line_answer input[name^=answer]',
          lineSelectBox: '.line_answer_ct .selectBox '
        },
        thread: thread ?? DEFAULT_WORKER_THREAD_COUNT,
        answerSeparators: answerSeparators.split(',').map((s) => s.trim()),
        answerMatchMode: answerMatchMode === 'includes' ? 'similar' : answerMatchMode,
        answerer: async (elements, ctx) => {
          const title = chapterTestTaskQuestionTitleTransform(elements.title) || (elements.title?.some(node =>
            node?.querySelector?.('img,svg,canvas,math,mjx-container,.katex,.MathJax')) ? '[题干附图]' : '');
          if (!title) {
            throw new Error('题目为空，请查看题目是否为空，或者忽略此题');
          }

          const questionType = resolveChapterQuestionType(ctx.root, elements);
          const legacyEvidence = extractQuestionImageEvidence(elements.title ?? [], ctx.elements.options);
          const optionTexts = questionType === 'completion' ? [] : extractQuestionOptionTexts(ctx.elements.options);
          const images = await imageSession.prepare(ctx.root, elements.title ?? [], ctx.elements.options,
            title, optionTexts.join('\n'), legacyEvidence, Boolean(workerOptions.forceAIFallbackOnly));
          const questionEvidence = images.evidence;
          const optionsText = imageOptionTexts(optionTexts, questionEvidence).join('\n');
          const cacheIdentity = { type: questionType ?? 'unknown', options: optionTexts, questionEvidence: images.identity };
          ctx.searchIdentity = cacheIdentity;

          const provider = async () => {
            const request = async () => {
              await sleep((searchDelaySeconds ?? 3) * 1000);
              images.check();
              const searchStartedAt = Date.now();
              const baseInfos = workerOptions.forceAIFallbackOnly
                ? []
                : await defaultAnswerWrapperHandler(answererWrappers, {
                    type: questionType,
                    title,
                    options: optionsText,
                    questionEvidence,
                    deepThinking,
                    skipCache: Boolean(workerOptions.skipCache)
                  });
              if (!workerOptions.forceAIFallbackOnly) {
                reportSearchOutcome('search', baseInfos, searchStartedAt);
              }
              images.observe(baseInfos);
              return withTikuAdapterAdminWarnings(
                appendAIFallbackSearchInfos(
                  baseInfos,
                  { enableAIFallbackAnswer: enableAIFallbackAnswer || Boolean(workerOptions.forceAIFallbackOnly), deepThinking, aiFallbackFailureAction },
                  {
                    title,
                    type: questionType ?? 'unknown',
                    optionsText,
                    questionEvidence,
                    fallbackEvidence: images.fallback
                  }
                )
              );
            };
            const requestKey = JSON.stringify([
              title, questionType ?? 'unknown', optionsText, images.identity,
              Boolean(workerOptions.forceAIFallbackOnly), enableAIFallbackAnswer, deepThinking, aiFallbackFailureAction
            ]);
            return workerOptions.skipCache === true ? request() : deduplicateSearchRequest(requestKey, request);
          };

          const searchInCaches = appsMethods().searchAnswerInCaches;
          return searchInCaches && !workerOptions.skipCache
            ? searchInCaches(title, provider, deepThinking ? 'deep' : 'normal', cacheIdentity)
            : provider();
        },
        work: async (ctx) => {
          await requireTikuWorkAgreement();
            const waitForAuthorizedWrite = async () => {
              await ctx.waitForContinue?.();
              if (usesBrowserAgreementGate()) await requireTikuWorkAgreement();
            };
          const { elements, searchInfos } = ctx;
          const type = resolveChapterQuestionType(ctx.root, elements);

          if (type === 'completion' || type === 'multiple' || type === 'judgement' || type === 'single') {
            const resolver = createDefaultQuestionResolver(ctx)[type];
            const resolvedOptions = elements.options.map((option) => optimizationElementWithImage(option));

            const handler = async (questionType: typeof type, answer: string, option: HTMLElement | undefined) => {
              await waitForAuthorizedWrite();
              if ((questionType === 'judgement' || questionType === 'single' || questionType === 'multiple') && option) {
                const checkedBeforeClick = isChapterChoiceChecked(option);
                let appliedBy = checkedBeforeClick ? 'already-checked' : 'none';
                let checkedAfterNativeClick = checkedBeforeClick;

                if (!checkedBeforeClick) {
                  option.click();
                  await sleep(100);
                  await waitForAuthorizedWrite();
                  checkedAfterNativeClick = isChapterChoiceChecked(option);
                  if (checkedAfterNativeClick) {
                    appliedBy = 'native-click';
                  } else {
                    triggerSyntheticClick(option);
                    await sleep(100);
                    await waitForAuthorizedWrite();
                    appliedBy = isChapterChoiceChecked(option) ? 'synthetic-click' : 'unapplied';
                  }
                }

                logDebug('info', '章节测试选项应用诊断', {
                  type: questionType,
                  answer,
                  checkedBeforeClick,
                  checkedAfterNativeClick,
                  checkedAfterFinalAttempt: isChapterChoiceChecked(option),
                  appliedBy,
                  optionText: option.innerText?.trim() ?? ''
                }, undefined, { correlationId: buildChapterCorrelationId(CXAnalyses.getCurrentChapterStayKey()) });
              } else if (questionType === 'completion' && option && answer.trim()) {
                const text = option.parentElement?.querySelector('textarea');
                const textareaFrame = option.parentElement?.querySelector('iframe');
                if (text) {
                  text.value = answer;
                }
                const frameBody = textareaFrame?.contentDocument?.body;
                if (frameBody) {
                  frameBody.textContent = answer;
                }
                const saveButton = option.parentElement?.parentElement?.querySelector<HTMLElement>('[onclick*=saveQuestion]');
                saveButton?.click();
              }
            };

            const targets: HTMLElement[] = [];
            const result = await resolver(searchInfos, resolvedOptions, async (_type, answer, option) => {
              if (type === 'completion') await handler(type, answer, option);
              else if (option) targets.push(option);
            });
            if (result.finish && type !== 'completion') {
              if (!(await replaceCxChoiceAnswers({
                root: ctx.root, targets, options: resolvedOptions, multiple: type === 'multiple', waitForAuthorizedWrite,
                applyChoice: (option) => handler(type, option.innerText, option)
              }))) return { finish: false, reason: 'ANSWER_NOT_APPLIED' };
            }
            logDebug('info', '章节测试单题结果诊断', {
              type,
              finish: result.finish,
              optionCount: resolvedOptions.length,
              requestedAnswerCount: searchInfos.reduce((sum, info) => sum + info.results.length, 0)
            }, undefined, { correlationId: buildChapterCorrelationId(CXAnalyses.getCurrentChapterStayKey()) });
            if (result.finish || type === 'completion' || resolvedOptions.some(isCxChoiceChecked)) return result;
            return (await runRandomChoiceFallback(type, resolvedOptions, { enableRandomFallbackAnswer }, handler)) ?? result;
          } else if (type === 'line') {
            for (const answers of searchInfos.map((info) => info.results.map((res) => res.answer))) {
              let ans = answers;
              if (ans.length === 1) {
                ans = splitAnswer(ans[0]);
              }
              if (ans.filter(Boolean).length !== 0 && elements.lineAnswerInput) {
                for (let index = 0; index < elements.lineSelectBox.length; index++) {
                  const box = elements.lineSelectBox[index];
                  const targetAnswer = ans[index];
                  if (targetAnswer) {
                    await waitForAuthorizedWrite();
                    let matchedLink: HTMLElement | null = null;
                    for (const li of Array.from(box.querySelectorAll<HTMLElement>('li[data]'))) {
                      if (li.getAttribute('data') === targetAnswer) {
                        matchedLink = li.querySelector<HTMLElement>('a');
                        if (matchedLink) break;
                      }
                    }
                    matchedLink?.click();
                    await sleep(200);
                  }
                }
                return { finish: true };
              }
            }

            return { finish: false };
          }

          return { finish: false };
        },
        async onResultsUpdate(curr, currentIndex, res) {
          if (workerOptions.suppressWorkResultsPanelUpdate) return;

          const simplified = simplifyCxWorkResults(res, chapterTestTaskQuestionTitleTransform);
          workResultsMethods().setResults?.(simplified);
          workResultsMethods().updateWorkStateByResults?.(res);
          const currentSimplified = simplified[currentIndex];
          if (curr.result?.finish && currentSimplified) {
            workerOptions.onCacheableResult?.(currentSimplified);
          }
        },
        async onResultsInitialized(res) {
          if (workerOptions.suppressWorkResultsPanelUpdate) return;
          workResultsMethods().setResults?.(simplifyCxWorkResults(res, chapterTestTaskQuestionTitleTransform));
          workResultsMethods().updateWorkStateByResults?.(res);
          bindChapterManualObserver(res);
        },
        async onElementSearched(elements) {
          const type = resolveQuestionType(elements.type[0] ?? elements.options[0]?.closest('.TiMu') ?? frameDocument);
          if (type === 'judgement') {
            if (usesBrowserAgreementGate()) await requireTikuWorkAgreement();
            elements.options.forEach((option) => {
              const opt = option?.textContent?.trim() || '';
              if (opt.includes('对') || opt.includes('错')) {
                return;
              }
              if (opt === 'True' || opt === '對') {
                option.textContent = '√';
              } else if (opt === 'False' || opt === '錯') {
                option.textContent = 'x';
              } else {
                const ri = option.querySelector('.ri');
                const span = document.createElement('span');
                span.innerText = ri ? '√' : '×';
                option.appendChild(span);
              }
            });
          }
        }
      }))));

    let stopChapterManualObserver: (() => void) | undefined;
    const clearChapterManualObserver = () => {
      stopChapterManualObserver?.();
      stopChapterManualObserver = undefined;
    };
    const bindChapterManualObserver = (res: Array<{ ctx?: { root?: HTMLElement; elements?: { options?: HTMLElement[] } } }>) => {
      clearChapterManualObserver();
      if (typeof observeManualAnswerChanges !== 'function') return;
      const targets = res.flatMap((item, index) => {
        const root = item.ctx?.root;
        if (!root) return [];
        const type = resolveQuestionTypeForWork(root, item.ctx, false) ?? resolveAnswerSearchType(root, false);
        return [{ root, index, type }];
      });
      stopChapterManualObserver = observeManualAnswerChanges({
        targets,
        getResult: (index) => workResultsMethods().getResults?.()?.[index],
        onSync: (index, patch) => workResultsMethods().patchResult?.(index, patch)
      });
    };

    const cacheableResults: SimplifyWorkResult[] = [];
    const worker = createChapterWorker(roots, {
      onCacheableResult(result) {
        cacheableResults.push(result);
      }
    });
    const clearRuntimeControls = () => {
      clearChapterManualObserver();
      if (answerRun.isCurrent(initialAnswerRun)) workResultsMethods().clearRuntimeControls?.();
    };
    let taskBusy = true;
    let uploadInProgress = false;

    workResultsMethods().setRuntimeControls?.({
      ownerDocument: frameDocument,
      prepareReset: () => { clearChapterManualObserver(); imageSession.expire(); answerRun.cancel(); taskBusy = false; uploadInProgress = false; },
      getQuestions: () => roots.map((root) => ({ question: chapterTestTaskQuestionTitleTransform(Array.from(root.querySelectorAll<HTMLElement>('.Zy_TItle .clearfix'))),
        type: normalizeResultQuestionType(resolveAnswerSearchType(root)), requested: false, resolved: false, searchInfos: [] })),
      authorizeReset: requireTikuWorkAgreement,
      clearAnswers: async () => {
        if (usesBrowserAgreementGate()) await waitForTabAnswerContinue(frameDocument);
        await requireTikuWorkAgreement();
        if (typeof clearManualEditedRoots === 'function') clearManualEditedRoots(roots);
        resetCxQuestionAnswers(roots);
      },
      isRunning: () => worker.isRunning || taskBusy || uploadInProgress || tikuAdapterBalanceRecoveryState.paused,
      isStopped: () => worker.isStop || tikuAdapterBalanceRecoveryState.paused,
      stop: () => { worker.isStop = true; worker.emit('stop'); },
      continuate: () => {
        if (tikuAdapterBalanceRecoveryState.paused) {
          void requestTikuAdapterBalanceRecovery();
          return;
        }
        worker.isStop = false;
        worker.emit('continuate');
      },
      canRetryQuestion: (index) => Boolean(roots[index]) && !taskBusy && !uploadInProgress && !tikuAdapterBalanceRecoveryState.paused,
      retryQuestion: async (index, resetAnswer) => {
        const retryRun = answerRun.capture();
        const root = roots[index];
        if (!root) {
          return undefined;
        }

        if (!(await allowTikuAdapterRetryAfterBalanceRecovery())) {
          return undefined;
        }
        if (usesBrowserAgreementGate()) await waitForTabAnswerContinue(frameDocument);
        await requireTikuWorkAgreement();
        if (!answerRun.isCurrent(retryRun)) return undefined;
        if (resetAnswer) resetCxQuestionAnswers([root]);

        if (typeof clearManualEditedRoot === 'function') clearManualEditedRoot(root);
        resetTikuAdapterBalanceGuard(getStoredTikuAdapterConfig());
        workResultsMethods().patchResult?.(index, { retrying: true, searching: false, error: undefined, manual: false });

        const chapterRetryCorrelationId = buildChapterCorrelationId(CXAnalyses.getCurrentChapterStayKey(), {
          targetJobId: frame.getAttribute('jobid') ?? frame.getAttribute('data') ?? '',
          jobName: `chapter-retry-${index + 1}`
        });
        logDebug('info', '动作节点诊断：开始单题重答', {
          index,
          total: roots.length,
          mode: 'chapter'
        }, undefined, { correlationId: chapterRetryCorrelationId });
        const retryWorker = createChapterWorker([root], {
          suppressWorkResultsPanelUpdate: true,
          skipCache: shouldSkipCacheForManualRetry(workResultsMethods().getResults?.()?.[index])
        });
        const retriedResults = await answerRun.wait(retryWorker.doWork());
        if (!answerRun.isCurrent(retryRun)) return undefined;
        notifyManualAnswerRequired(retriedResults);
        logDebug('info', '动作节点诊断：单题重答完成', {
          index,
          total: roots.length,
          resultCount: retriedResults.length,
          mode: 'chapter'
        }, undefined, { correlationId: chapterRetryCorrelationId });
        return {
          ...simplifyWorkResult(retriedResults, chapterTestTaskQuestionTitleTransform)[0],
          manual: false,
          retrying: false
        };
      }
    });

    async function retryUnfinishedChapterQuestionAtIndex(
      index: number,
      initialResult: Awaited<ReturnType<typeof worker.doWork>>[number]
    ) {
      assertInitialAnswerRun();
      const root = roots[index];
      if (!root) {
        return initialResult;
      }

      let latestResult = initialResult;
      const maxAttempts = getUnfinishedQuestionRetryAttempts();
      for (let attempt = 1; attempt <= maxAttempts; attempt++) {
        await waitForInitialAnswerRun(waitForTikuAdapterBalanceRecovery());
        if (tikuAdapterBalanceRecoveryState.paused) break;
        logDebug('info', '动作节点诊断：未完成单题自动重试', {
          index,
          total: roots.length,
          mode: 'chapter',
          attempt,
          maxAttempts,
          error: latestResult.error ?? ''
        }, undefined, { correlationId: chapterActionCorrelationId });
        if (typeof clearManualEditedRoot === 'function') clearManualEditedRoot(root);
        workResultsMethods().patchResult?.(index, { retrying: true, searching: false, error: undefined, manual: false });

        try {
          const retryWorker = createChapterWorker([root], {
            suppressWorkResultsPanelUpdate: true,
            skipCache: shouldSkipCacheForAutomaticRetry(latestResult)
          });
          const retriedResults = await waitForInitialAnswerRun(retryWorker.doWork());
          const retried = retriedResults[0];
          if (retried) {
            latestResult = retried;
          }

          if (retried?.result?.finish) {
            const simplified = simplifyWorkResult([retried], chapterTestTaskQuestionTitleTransform)[0];
            if (simplified) {
              cacheableResults.push(simplified);
              workResultsMethods().patchResult?.(index, {
                ...simplified,
                searching: false,
                retrying: false,
                manual: false
              });
            }
            break;
          }
        } catch (err) {
          assertInitialAnswerRun();
          latestResult.error = (err as Error).message || String(err);
        }
      }

      if (!latestResult.result?.finish) {
        const finalSimplified = simplifyWorkResult([latestResult], chapterTestTaskQuestionTitleTransform)[0];
        workResultsMethods().patchResult?.(index, {
          ...(finalSimplified ?? {}),
          searching: false,
          retrying: false,
          manual: false,
          error: latestResult.error
        });
      }
      return latestResult;
    }

    async function retryUnfinishedChapterQuestions(results: Awaited<ReturnType<typeof worker.doWork>>) {
      if (typeof isWindowsManualAnswerMode === 'function' && isWindowsManualAnswerMode()) return results;
      const retryableResults = results.slice();
      for (let index = 0; index < retryableResults.length; index++) {
        await waitForInitialAnswerRun(waitForTikuAdapterBalanceRecovery());
        const result = retryableResults[index];
        if (result.result?.finish) {
          continue;
        }

        retryableResults[index] = await retryUnfinishedChapterQuestionAtIndex(index, result);
      }
      return retryableResults;
    }

    worker.on('close', clearRuntimeControls);

    const [decisionCourseId, decisionClassId] = JSON.parse(chapterTaskContext.scope) as string[];
    const decisionKey = runOptions.retry
      ? JSON.stringify([chapterTaskContext.scope, chapterTaskContext.tabKey, chapterTaskJobId])
      : undefined;
    const confirmed = await waitForInitialAnswerRun(confirmBeforeAutoAnswer(worker, decisionKey ? {
      scope: { courseId: decisionCourseId, classId: decisionClassId },
      key: decisionKey
    } : undefined)).catch((error) => {
      if (!answerRun.isCurrent(initialAnswerRun)) return false;
      throw error;
    });
    if (!confirmed) {
      clearRuntimeControls();
      return { finished: false, manual: true };
    }

    try {
      const results = await waitForInitialAnswerRun(worker.doWork());
        const retryableResults = await retryUnfinishedChapterQuestions(results);
        await waitForInitialAnswerRun(waitForTikuAdapterBalanceRecovery());
        notifyManualAnswerRequired(retryableResults);
        workResultsMethods().refresh?.();
        if (isWindowsManualAnswerMode()) {
          $message.info({ content: '手动答题已完成；为避免误操作，本次不会自动保存或提交。', duration: 5000 });
          worker.emit('done');
          return { finished: false, manual: true };
        }
        logDebug('info', '动作节点诊断：答题结果已生成', {
          resultCount: retryableResults.length,
          uploadMode: upload,
          stopSecondWhenFinish
        }, undefined, { correlationId: chapterActionCorrelationId });
        const msg = `答题完成，将等待 ${stopSecondWhenFinish} 秒后进行保存或提交。`;
        uploadInProgress = true;
        $console.info(msg);
        $message.info({ content: msg, duration: stopSecondWhenFinish * 1000 });
        await waitForInitialAnswerRun(sleep(stopSecondWhenFinish * 1000));
        await waitForInitialAnswerRun(waitForTikuAdapterBalanceRecovery());

        if (isChapterTestExpired(frameDocument)) {
          $console.warn('章节测试已截止，不能作答，已跳过答题和提交。');
          $message.warn('章节测试已截止，不能作答，已跳过答题和提交。');
          return { finished: true, expired: true, staticExpired: true };
        }

        logDebug('info', '动作节点诊断：准备提交或保存', {
          resultCount: retryableResults.length,
          uploadMode: upload,
          stopSecondWhenFinish
        }, undefined, { correlationId: chapterActionCorrelationId });
        let chapterFinished = false;
        let chapterExpired = false;
        let chapterStaticExpired = false;
        let chapterTerminalExpired = false;
        let chapterSaved = false;
        let latestFinishedRate: number | undefined;
        let latestUploadable: boolean | undefined;
        const autoSubmitEnabled = isWindowsAutoSubmitEnabled();
        const effectiveUpload = !autoSubmitEnabled && upload === 'submit' ? 'save' : upload;
        const submissionContext = chapterTaskContext;
        const [submissionCourseId, submissionClassId, submissionChapterId] = JSON.parse(submissionContext.scope) as string[];
        const formValue = (selector: string) => frameDocument.querySelector<HTMLInputElement>(selector)?.value;
        const submissionJobId = chapterTaskJobId;
        const submissionIdentity = {
          courseId: formValue('form input[name="courseid"],form input[name="courseId"]') || submissionCourseId,
          classId: formValue('form input[name="clazzid"],form input[name="classId"],form input[name="_classId"]') || submissionClassId,
          chapterId: formValue('form input[name="knowledgeid"],form #knowledgeid,form input[name="chapterId"]')
            || topWindow.document.querySelector<HTMLInputElement>('#curChapterId')?.value
            || submissionChapterId.replace(/^cur(?=\d)/, ''),
          tabKey: submissionContext.tabKey, jobId: submissionJobId,
          attemptId: `${Date.now()}-${Math.random().toString(36).slice(2)}`
        };
        let confirmedSubmission = false;
        let confirmationSession: ReturnType<typeof createChapterConfirmationSession> | undefined;
        const isSubmissionComplete = () => confirmedSubmission || frameDocument.querySelector('.testTit_status_complete') !== null;
        const checkChapterTask = () => {
          assertInitialAnswerRun();
          const currentJobId = formValue('form #jobid,form input[name="jobid"]')
            || frame.getAttribute('jobid') || (() => {
              try { const data = JSON.parse(frame.getAttribute('data') || '{}'); return String(data.jobid || data._jobid || ''); }
              catch { return ''; }
            })();
          if (!isDeferredChapterContextCurrent(chapterTaskContext)
            || (submissionJobId && currentJobId && submissionJobId !== currentJobId)) {
            throw new Error('答题任务已切换，已取消旧任务提交。');
          }
        };
        const resolveChapterAction = (name: 'btnBlueSubmit' | 'submitCheckTimes' | 'noSubmit') => {
          checkChapterTask();
          let owner = frameWindow as Window & Record<string, any>;
          for (let depth = 0; depth < 10; depth++) {
            try {
              const ownerJobId = owner.document.querySelector<HTMLInputElement>('form #jobid,form input[name="jobid"]')?.value;
              if (typeof owner[name] === 'function' && (!ownerJobId || !submissionJobId || ownerJobId === submissionJobId)) {
                return Object.assign(() => owner[name](), { ownerWindow: owner });
              }
              if (owner.parent === owner) break;
              owner = owner.parent as Window & Record<string, any>;
            } catch { break; }
          }
          throw new Error(`章节测试${name === 'noSubmit' ? '保存' : '提交'}入口尚未就绪。`);
        };
        const performChapterAction = async (phase: 'open-confirmation' | 'submit', deadline: { expiresAt: number }) => {
          if (phase === 'open-confirmation') confirmedSubmission = false;
          const pausedAt = Date.now();
          if (typeof waitForTabAnswerContinue === 'function') await waitForTabAnswerContinue(frameDocument);
          await requireTikuWorkAgreement();
          deadline.expiresAt += Date.now() - pausedAt;
          checkChapterTask();
          if (isChapterTestExpired(frameDocument)) return true;
          if (phase === 'submit' && isSubmissionComplete()) return false;
          const progress = (stage: string, detail: Record<string, unknown> = {}) => logDebug('info', '章节提交阶段诊断', {
            phase, stage, targetJobId: submissionJobId, ...detail
          }, undefined, { correlationId: chapterActionCorrelationId });
          progress('phase-start');
          let action: (() => unknown) & { ownerWindow: Window & Record<string, any> };
          if (phase === 'open-confirmation') {
            confirmationSession?.release();
            confirmationSession = undefined;
            action = resolveChapterAction('btnBlueSubmit');
            confirmationSession = createChapterConfirmationSession(frameWindow as Window & Record<string, any>, action.ownerWindow, {
              jobId: submissionJobId,
              isCurrent: () => { try { checkChapterTask(); return true; } catch { return false; } }
            });
          } else {
            const confirmation = confirmationSession?.current();
            if (!confirmation) throw new Error('本次提交确认已失效或无法确定所属任务，已取消提交。');
            action = Object.assign(() => {
              checkChapterTask();
              if (confirmationSession?.current()?.popup !== confirmation.popup
                || !submitChapterSubmissionConfirmation(confirmation.document)) {
                throw new Error('本次提交确认已失效或按钮不可用，已取消提交。');
              }
            }, { ownerWindow: confirmation.ownerWindow });
          }
          return invokeChapterActionWithExpiryCapture(frameWindow as Window & Record<string, any>, frameDocument,
            action, phase === 'open-confirmation' ? 3000 : 0, {
              phase, jobId: submissionJobId, identity: submissionIdentity,
              timeoutMs: Math.max(1, deadline.expiresAt - Date.now()), isCompleted: isSubmissionComplete,
              onSubmitted: () => { confirmedSubmission = true; },
              getConfirmation: () => {
                try { return confirmationSession?.current() ?? confirmationSession?.find(); }
                catch { return undefined; }
              },
              onConfirmationDismissed: () => confirmationSession?.clear(),
              onProgress: progress,
              isConfirmationReady: phase === 'open-confirmation' ? () => {
                checkChapterTask();
                const previous = confirmationSession?.current();
                const confirmation = confirmationSession?.find();
                if (confirmation && !previous) progress('confirmation-ready', {
                  ownerIsFrame: confirmation.document === frameDocument,
                  popupId: confirmation.popup.id
                });
                return Boolean(confirmation);
              } : undefined
            });
        };
        const saveChapter = async () => {
          if (typeof waitForTabAnswerContinue === 'function') await waitForTabAnswerContinue(frameDocument);
          await requireTikuWorkAgreement();
          if (isChapterTestExpired(frameDocument)) {
            chapterExpired = true;
            chapterStaticExpired = true;
            return;
          }
          const action = resolveChapterAction('noSubmit');
          const expiredOnSave = await invokeChapterActionWithExpiryCapture(
            frameWindow as Window & Record<string, any>, frameDocument, action, 0,
            { jobId: submissionJobId, identity: submissionIdentity });
          if (expiredOnSave) {
            chapterExpired = true;
            chapterTerminalExpired = true;
          } else chapterSaved = true;
        };
        try {
          await worker.uploadHandler({
        type: effectiveUpload === 'submit' ? 100 : effectiveUpload,
        results: retryableResults,
        async callback(finishedRate, uploadable) {
          await waitForTikuAdapterBalanceRecovery();
          latestFinishedRate = finishedRate;
          latestUploadable = uploadable;
          const shouldSubmit = autoSubmitEnabled && upload === 'submit' && uploadable;
          const uploadMsg = `完成率 ${finishedRate.toFixed(2)}% : 3秒后将自动${shouldSubmit ? '提交' : '保存'}`;
          $console.info(uploadMsg);
          $message.success({ content: uploadMsg, duration: 3000 });
          await sleep(3000);
          await waitForTikuAdapterBalanceRecovery();

          if (shouldSubmit) {
            if (isChapterTestExpired(frameDocument)) {
              chapterExpired = true;
              chapterStaticExpired = true;
              $console.warn('章节测试已截止，不能作答，已跳过提交。');
              $message.warn('章节测试已截止，不能作答，已跳过提交。');
              return;
            }
            logDebug('info', '动作节点诊断：执行提交', {
              finishedRate,
              uploadMode: upload,
              shouldSubmit,
              uploadable
            }, undefined, { correlationId: chapterActionCorrelationId });
            const submissionDeadline = { expiresAt: Date.now() + 30000 };
            const expiredAfterSubmit = await performChapterAction('open-confirmation', submissionDeadline);
            assertInitialAnswerRun();
            if (expiredAfterSubmit) {
              chapterExpired = true;
              chapterTerminalExpired = true;
              $console.warn('章节测试已截止，不能作答，已跳过确认提交。');
              $message.warn('章节测试已截止，不能作答，已跳过确认提交。');
              return;
            }
            const expiredAfterConfirm = await performChapterAction('submit', submissionDeadline);
            assertInitialAnswerRun();
            if (expiredAfterConfirm) {
              chapterExpired = true;
              chapterTerminalExpired = true;
              $console.warn('章节测试已截止，不能作答，已跳过确认提交。');
              $message.warn('章节测试已截止，不能作答，已跳过确认提交。');
              return;
            }
            const retakeRequired = detectChapterRetakePrompt();
            if (retakeRequired) {
              const msg = '章节测试提交后提示未达到及格线，正在使用 AI 兜底答案尝试二次改答。';
              showTopCenterNotice(msg, { duration: 0, tone: 'warning' });
              $message.warn({ content: msg, duration: 0 });
              $console.warn(msg);
              clearChapterRetakePrompt();
              assertInitialAnswerRun();
              const aiRetryWorker = createChapterWorker(roots, { forceAIFallbackOnly: true, skipCache: true });
              if (typeof waitForTabAnswerContinue === 'function') await waitForTabAnswerContinue(frameDocument);
              assertInitialAnswerRun();
              const retryResults = await waitForInitialAnswerRun(aiRetryWorker.doWork());
              await waitForTikuAdapterBalanceRecovery();
              notifyManualAnswerRequired(retryResults);
              logDebug('info', '动作节点诊断：AI 二次改答完成', {
                resultCount: retryResults.length,
                uploadMode: upload,
                retakeRequired
              }, undefined, { correlationId: chapterActionCorrelationId });
              await worker.uploadHandler({
                type: 'force',
                results: retryResults,
                async callback(retryFinishedRate) {
                  await waitForTikuAdapterBalanceRecovery();
                  const retryUploadMsg = `AI 二次改答完成率 ${retryFinishedRate.toFixed(2)}% : 3秒后将再次尝试提交`;
                  $console.info(retryUploadMsg);
                  $message.success({ content: retryUploadMsg, duration: 3000 });
                  await sleep(3000);
                  await waitForTikuAdapterBalanceRecovery();
                  if (autoSubmitEnabled) {
                    if (isChapterTestExpired(frameDocument)) {
                      chapterExpired = true;
                      chapterStaticExpired = true;
                      $console.warn('章节测试已截止，不能作答，已跳过二次提交。');
                      $message.warn('章节测试已截止，不能作答，已跳过二次提交。');
                      return;
                    }
                    const retrySubmissionDeadline = { expiresAt: Date.now() + 30000 };
                    const expiredAfterSubmit = await performChapterAction('open-confirmation', retrySubmissionDeadline);
                    assertInitialAnswerRun();
                    if (expiredAfterSubmit) {
                      chapterExpired = true;
                      chapterTerminalExpired = true;
                      $console.warn('章节测试已截止，不能作答，已跳过二次确认提交。');
                      $message.warn('章节测试已截止，不能作答，已跳过二次确认提交。');
                      return;
                    }
                    const expiredAfterConfirm = await performChapterAction('submit', retrySubmissionDeadline);
                    assertInitialAnswerRun();
                    if (expiredAfterConfirm) {
                      chapterExpired = true;
                      chapterTerminalExpired = true;
                      $console.warn('章节测试已截止，不能作答，已跳过二次确认提交。');
                      $message.warn('章节测试已截止，不能作答，已跳过二次确认提交。');
                      return;
                    }
                    if (detectChapterRetakePrompt()) {
                      $console.warn('章节测试二次提交后仍未达到及格线，将按正常重试次数处理。');
                      chapterFinished = false;
                      return;
                    }
                    chapterFinished = true;
                  } else {
                    await saveChapter();
                    chapterFinished = false;
                  }
                }
              });
            } else {
              chapterFinished = true;
              appsMethods().addQuestionCacheFromWorkResult?.(cacheableResults, deepThinking ? 'deep' : 'normal');
            }
          } else {
            logDebug('info', '动作节点诊断：执行保存', {
              finishedRate,
              uploadMode: upload,
              shouldSubmit,
              uploadable
            }, undefined, { correlationId: chapterActionCorrelationId });
            await saveChapter();
            chapterFinished = false;
          }
        }
          });
        } finally {
          confirmationSession?.release();
          uploadInProgress = false;
        }

        worker.emit('done');
        return {
          disposition: chapterExpired ? (chapterTerminalExpired ? 'terminal-expired' : 'deferred')
            : chapterFinished ? 'completed' : chapterSaved ? 'saved' : 'retryable-failure',
          finished: chapterFinished || chapterExpired,
          finishedRate: latestFinishedRate,
          uploadable: latestUploadable,
          expired: chapterExpired,
          staticExpired: chapterStaticExpired,
          terminalExpired: chapterTerminalExpired
        };
    } catch (error) {
      if (answerRun.isCurrent(initialAnswerRun)) throw error;
      return { finished: false, manual: true };
    } finally {
      uploadInProgress = false;
      taskBusy = false;
      workResultsMethods().refresh?.();
    }
  },
  async readPPTWithAudio(win: Window & { swiperNext?: () => void }, attachment?: Attachment) {
    win.document.querySelectorAll('audio').forEach((audio) => {
      audio.addEventListener('play', () => {
        audio.muted = true;
      });
    });

    const slides = Array.from(win.document.querySelectorAll<HTMLElement>('.swiper-container .swiper-slide'));
    const len = slides.length;
    for (let index = 0; index < len; index++) {
      win.swiperNext?.();
      await sleep(1000);
    }

    await sleep(3000);
    const finished = await waitForAttachmentComplete(attachment, 15000);
    if (!finished) {
      await waitForCurrentChapterFinished(10000);
    }
  },
  async hyperlink(a: HTMLElement) {
    const originalClick = a.onclick;
    a.onclick = () => false;
    a.click();
    a.onclick = originalClick;
    await sleep(3000);
  }
};

function getWorkOrExamTitleSelector(previewMode: boolean) {
  return previewMode
    ? [
        ':scope > h3',
        ':scope > h4',
        ':scope > div:not(.stem_answer)',
        ':scope > p',
        '.line_wid_half.fl,.line_wid_half.fr'
      ].join(',')
    : [
        '.splitS-left .mark_name',
        ':scope > h3.mark_name',
        ':scope > h4',
        '.line_wid_half.fl,.line_wid_half.fr'
      ].join(',');
}

function transformWorkOrExamQuestionTitle(
  titles: (HTMLElement | undefined)[],
  redundanceWordsText: string
) {
  const isMultipleQuestion = titles.length > 1;
  const optimizationTitle = titles
    .map((titleElement, index) => {
      if (titleElement) {
        const titleCloneEl = titleElement.cloneNode(true) as HTMLElement;
        if (index === 0 && titleElement.matches('h3, .mark_name')) {
          titleCloneEl.childNodes[0]?.remove();
          titleCloneEl.childNodes[0]?.remove();
        }
        return optimizationElementWithImage(titleCloneEl, true).innerText;
      }
      return '';
    })
    .join('\n');

  return removeRedundantWords(
    optimizationTitle.replace(/\n/g, isMultipleQuestion ? '\n' : ' ').replace(/ +/g, ' ').trim(),
    redundanceWordsText.split('\n')
  );
}

function workOrExam(
  type: 'work' | 'exam' = 'work',
  {
    answererWrappers,
    searchDelaySeconds,
    thread,
    upload,
    enableExamAutoSubmit,
    stopSecondWhenFinish,
    redundanceWordsText,
    answerSeparators,
    answerMatchMode,
    enableRandomFallbackAnswer,
    enableAIFallbackAnswer,
    deepThinking,
    aiFallbackFailureAction,
    preview_mode,
    examConfirmed
  }: CommonWorkOptions & {
    preview_mode: boolean;
    examConfirmed?: boolean;
  }
) {
  const browserExam = type === 'exam' && usesBrowserAgreementGate();
  if (browserExam && !examConfirmed) return;
  const workExamCorrelationId = buildChapterCorrelationId(CXAnalyses.getCurrentChapterStayKey(), {
    targetJobId: type,
    jobName: preview_mode ? `${type}-preview` : `${type}-step-by-step`
  });
  const authorizeManualAnswer = createWindowsManualAnswerGateController([document]);
  const answerRun = createCxAnswerRunScope();
  if (browserExam) window.addEventListener('pagehide', () => answerRun.cancel(), { once: true });
  const initialAnswerRun = answerRun.capture();
  const assertInitialAnswerRun = () => {
    if (!answerRun.isCurrent(initialAnswerRun)) throw new Error('本轮答题已清空。');
  };
  const waitForInitialAnswerRun = async <T>(task: Promise<T>): Promise<T> => {
    assertInitialAnswerRun();
    const result = await answerRun.wait(task);
    assertInitialAnswerRun();
    return result;
  };
  $message.info(`开始${type === 'work' ? '作业' : '考试'}`);

  if (preview_mode) {
    workResultsMethods().init?.();
  }

  const workOrExamTitleSelector = getWorkOrExamTitleSelector(preview_mode);
  const workOrExamQuestionSelector = getWorkOrExamQuestionSelector(document);
  const workOrExamQuestionTitleTransform = (titles: (HTMLElement | undefined)[]) =>
    transformWorkOrExamQuestionTitle(titles, redundanceWordsText);

  function resolveWorkOrExamQuestionTypeRoot(elements: { type: HTMLElement[]; options: HTMLElement[] }) {
    return elements.type.find((element) => element.getAttribute('name')?.match(/type\d+/)) ?? elements.type[0];
  }

  function getWorkOrExamRuntimeWindow() {
    return (($gm.unsafeWindow ?? window) as Window & Record<string, any>);
  }

  type WorkOrExamRuntimeWindowCandidate = {
    window: Window & Record<string, any>;
    source: string;
  };

  function candidateWindowHasFunction(candidateWindow: Window & Record<string, any>, name: string) {
    try {
      return typeof candidateWindow[name] === 'function';
    } catch {
      return false;
    }
  }

  function pushWorkOrExamRuntimeWindowCandidate(
    candidates: WorkOrExamRuntimeWindowCandidate[],
    seen: Set<Window>,
    candidateWindow: Window | null | undefined,
    source: string
  ) {
    if (!candidateWindow || seen.has(candidateWindow)) {
      return;
    }

    seen.add(candidateWindow);
    candidates.push({
      window: candidateWindow as Window & Record<string, any>,
      source
    });
  }

  function getWorkOrExamRuntimeWindowCandidates() {
    const candidates: WorkOrExamRuntimeWindowCandidate[] = [];
    const seen = new Set<Window>();

    pushWorkOrExamRuntimeWindowCandidate(candidates, seen, $gm.unsafeWindow, 'unsafeWindow');
    pushWorkOrExamRuntimeWindowCandidate(candidates, seen, window, 'window');
    pushWorkOrExamRuntimeWindowCandidate(candidates, seen, document.defaultView, 'document.defaultView');
    pushWorkOrExamRuntimeWindowCandidate(candidates, seen, topWindow, 'topWindow');

    try {
      pushWorkOrExamRuntimeWindowCandidate(candidates, seen, window.parent, 'window.parent');
    } catch {
      // ignore cross-origin parent access
    }

    try {
      pushWorkOrExamRuntimeWindowCandidate(candidates, seen, window.top, 'window.top');
    } catch {
      // ignore cross-origin top access
    }

    for (let index = 0; index < candidates.length && index < 50; index++) {
      const candidate = candidates[index];

      try {
        pushWorkOrExamRuntimeWindowCandidate(candidates, seen, candidate.window.parent, `${candidate.source}.parent`);
      } catch {
        // ignore cross-origin parent access
      }

      try {
        pushWorkOrExamRuntimeWindowCandidate(candidates, seen, candidate.window.top, `${candidate.source}.top`);
      } catch {
        // ignore cross-origin top access
      }

      try {
        for (let frameIndex = 0; frameIndex < candidate.window.frames.length; frameIndex++) {
          pushWorkOrExamRuntimeWindowCandidate(
            candidates,
            seen,
            candidate.window.frames[frameIndex],
            `${candidate.source}.frames[${frameIndex}]`
          );
        }
      } catch {
        // ignore cross-origin frame access
      }

      try {
        const frames = Array.from(candidate.window.document.querySelectorAll<HTMLIFrameElement | HTMLFrameElement>('iframe,frame'));
        frames.forEach((frame, frameIndex) => {
          pushWorkOrExamRuntimeWindowCandidate(
            candidates,
            seen,
            frame.contentWindow,
            `${candidate.source}.documentFrame[${frameIndex}]`
          );
        });
      } catch {
        // ignore cross-origin document access
      }
    }

    return candidates;
  }

  function findWorkOrExamRuntimeWindow(functionNames: string[]) {
    const candidates = getWorkOrExamRuntimeWindowCandidates();
    return candidates.find((candidate) => functionNames.every((name) => candidateWindowHasFunction(candidate.window, name)))
      ?? candidates.find((candidate) => functionNames.some((name) => candidateWindowHasFunction(candidate.window, name)))
      ?? {
        window: getWorkOrExamRuntimeWindow(),
        source: 'unsafeWindow'
      };
  }

  function getWorkOrExamQuestionButton(direction: -1 | 1) {
    const onclick = `getTheNextQuestion(${direction})`;
    for (const doc of browserExam ? [document] : getWorkOrExamActionDocuments()) {
      const button = doc.querySelector<HTMLElement>(`[onclick="${onclick}"]`)
        ?? Array.from(doc.querySelectorAll<HTMLElement>('[onclick]')).find((element) =>
          (element.getAttribute('onclick') ?? '').replace(/\s+/g, '').replace(/;$/, '') === onclick
        );
      if (button && (!browserExam || isWorkOrExamClickableElement(button))) return button;
    }
    return null;
  }

  function navigateWorkOrExamQuestion(direction: -1 | 1) {
    if (!browserExam) {
      const runtimeWindow = findWorkOrExamRuntimeWindow(['getTheNextQuestion']).window;
      if (typeof runtimeWindow.getTheNextQuestion === 'function') {
        runtimeWindow.getTheNextQuestion(direction);
        return true;
      }
    }
    const button = getWorkOrExamQuestionButton(direction);
    if (button) {
      button.click();
      return true;
    }
    return false;
  }

  async function collectStepwiseWorkResults<T, TButton>(options: {
    runCurrentPage: () => Promise<T[]>;
    hasCurrentPage: () => boolean;
    getNextButton: () => TButton | null;
    waitAfterPage: () => Promise<void>;
    advancePage: (button: TButton) => Promise<void>;
    shouldContinue?: () => boolean;
    waitForContinue?: () => Promise<void>;
    onNextButton?: (hasNext: boolean) => void;
  }): Promise<T[]> {
    const results: T[] = [];
    while (true) {
      await options.waitForContinue?.();
      if (options.shouldContinue?.() === false || !options.hasCurrentPage()) {
        break;
      }
      results.push(...await options.runCurrentPage());
      await options.waitForContinue?.();
      if (options.shouldContinue?.() === false) {
        break;
      }
      await options.waitAfterPage();
      await options.waitForContinue?.();
      if (options.shouldContinue?.() === false) {
        break;
      }
      const nextButton = options.getNextButton();
      options.onNextButton?.(Boolean(nextButton));
      if (!nextButton) {
        break;
      }
      await options.advancePage(nextButton);
      await options.waitForContinue?.();
    }
    return results;
  }

  function getWorkOrExamActionDocuments() {
    const documents: Document[] = [document];
    try {
      if (topWindow.document && topWindow.document !== document) {
        documents.push(topWindow.document);
      }
    } catch {
      // ignore cross-origin top-window access
    }
    return documents;
  }

  function isElementVisible(element: HTMLElement) {
    let current: HTMLElement | null = element;
    const view = element.ownerDocument.defaultView;

    while (current) {
      const style = view?.getComputedStyle(current);
      if (current.hidden || style?.display === 'none' || style?.visibility === 'hidden' || style?.visibility === 'collapse' || style?.opacity === '0') {
        return false;
      }
      current = current.parentElement;
    }

    return true;
  }

  const workOrExamClickableSelector = 'button,a,input[type="button"],input[type="submit"],[role="button"],[onclick]';

  function isWorkOrExamClickableElement(element: HTMLElement) {
    return isElementVisible(element) && element.matches(workOrExamClickableSelector) && !element.matches(':disabled,[disabled],[aria-disabled="true"]');
  }

  function describeWorkOrExamClickTarget(element: HTMLElement, source: string) {
    return {
      source,
      tagName: element.tagName.toLowerCase(),
      id: element.id || undefined,
      className: typeof element.className === 'string' ? element.className : undefined,
      text: `${element.innerText || ''} ${(element as HTMLInputElement).value || ''}`.replace(/\s+/g, ' ').trim().slice(0, 120) || undefined,
      onclick: element.getAttribute('onclick') || undefined
    };
  }

  function isWorkOrExamConfirmRejectElement(element: HTMLElement) {
    const text = `${element.innerText || ''} ${(element as HTMLInputElement).value || ''}`.replace(/\s+/g, ' ').trim();
    const onclick = element.getAttribute('onclick') || '';
    const className = typeof element.className === 'string' ? element.className : '';
    const id = element.id || '';

    return /(取消|关闭|返回|稍后|暂不)/.test(text)
      || /fullFadeOut|hide|close|cancel/i.test(onclick)
      || /close|cancel/i.test(className)
      || /close|cancel/i.test(id);
  }

  type WorkOrExamClickResult = {
    clicked: boolean;
    target?: ReturnType<typeof describeWorkOrExamClickTarget>;
  };

  function clickWorkOrExamElement(element: HTMLElement, source: string): WorkOrExamClickResult {
    element.click();
    return {
      clicked: true,
      target: describeWorkOrExamClickTarget(element, source)
    };
  }

  function clickWorkOrExamSubmitConfirmButton() {
    const confirmTextMatcher = /(确定|确认|确认提交|提交|交卷)/;
    const popupSelectors = [
      '#submitConfirmPop',
      '#workpop',
      '.layui-layer',
      '.ui-dialog',
      '.el-dialog',
      '.ant-modal',
      '[role="dialog"]'
    ];

    for (const doc of getWorkOrExamActionDocuments()) {
      const popOk = doc.querySelector<HTMLElement>('#popok');
      if (popOk && isWorkOrExamClickableElement(popOk)) {
        return clickWorkOrExamElement(popOk, '#popok');
      }

      const workPop = doc.querySelector<HTMLElement>('#workpop');
      const popupRoots = [
        workPop,
        ...popupSelectors
        .flatMap((selector) => Array.from(doc.querySelectorAll<HTMLElement>(selector)))
      ]
        .filter((element): element is HTMLElement => Boolean(element))
        .filter((element) => isElementVisible(element));

      for (const popupRoot of popupRoots) {
        const buttons = Array.from(
          popupRoot.querySelectorAll<HTMLElement>(workOrExamClickableSelector)
        );
        const matched = buttons.find((element) => {
          const text = `${element.innerText || ''} ${(element as HTMLInputElement).value || ''}`.trim();
          const onclick = element.getAttribute('onclick') || '';
          return isWorkOrExamClickableElement(element)
            && !isWorkOrExamConfirmRejectElement(element)
            && (confirmTextMatcher.test(text) || /submitCheckTimes|finalSubmit|submit/i.test(onclick));
        });

        if (matched) {
          return clickWorkOrExamElement(matched, 'confirm-popup');
        }
      }
    }

    return { clicked: false };
  }

  function clickWorkOrExamActionButton(action: 'submit' | 'save') {
    const selectors = action === 'submit'
      ? [
          '[onclick*="btnBlueSubmit"]',
          '[onclick*="submitCheckTimes"]',
          '[onclick*="submit"]',
          '[id*="submit" i]',
          '[class*="submit" i]',
          '[id*="commit" i]',
          '[class*="commit" i]'
        ]
      : [
          '[onclick*="noSubmit"]',
          '[onclick*="saveQuestion"]',
          '[onclick*="save"]',
          '[id*="save" i]',
          '[class*="save" i]'
        ];
    const textMatcher = action === 'submit' ? /(交卷|提交|提交试卷|提交考试|提交作业|确认提交)/ : /(保存|暂存|暂时保存)/;
    const excludedTextMatcher = action === 'submit' ? /(下一题|上一题|保存|暂存)/ : /(下一题|上一题|提交|交卷)/;

    for (const doc of getWorkOrExamActionDocuments()) {
      for (const selector of selectors) {
        const matched = Array.from(doc.querySelectorAll<HTMLElement>(selector)).find((element) => {
          const text = `${element.innerText || ''} ${(element as HTMLInputElement).value || ''}`.trim();
          return isWorkOrExamClickableElement(element) && !excludedTextMatcher.test(text);
        });
        if (matched) {
          return clickWorkOrExamElement(matched, selector);
        }
      }

      const candidates = Array.from(doc.querySelectorAll<HTMLElement>(workOrExamClickableSelector));
      const matched = candidates.find((element) => {
        const text = `${element.innerText || ''} ${(element as HTMLInputElement).value || ''}`.trim();
        return isWorkOrExamClickableElement(element) && textMatcher.test(text) && !excludedTextMatcher.test(text);
      });
      if (matched) {
        return clickWorkOrExamElement(matched, 'text-match');
      }
    }

    return { clicked: false };
  }

  async function submitWorkOrExamPage(pageType: typeof type) {
    if (typeof assertInitialAnswerRun === 'function') assertInitialAnswerRun();
    const runtimeCandidate = findWorkOrExamRuntimeWindow(['btnBlueSubmit', 'submitCheckTimes']);
    const runtimeWindow = runtimeCandidate.window;
    const runtimeWindowSource = runtimeCandidate.source;
    const hasBtnBlueSubmit = typeof runtimeWindow.btnBlueSubmit === 'function';
    const hasSubmitCheckTimes = typeof runtimeWindow.submitCheckTimes === 'function';
    let invoked = false;
    let directSubmitInvoked = false;
    let confirmSubmitInvoked = false;
    let fallbackSubmitClicked = false;
    let fallbackConfirmClicked = false;
    let firstFallbackSubmitTarget: WorkOrExamClickResult['target'];
    let confirmationFallbackTarget: WorkOrExamClickResult['target'];
    let confirmedSubmission = false;
    const isCompleted = () => runtimeWindow.document.querySelector('.testTit_status_complete') !== null;
    const isConfirmationReady = () => getWorkOrExamActionDocuments().some((doc) => {
      const popOk = doc.querySelector<HTMLElement>('#popok');
      if (popOk && isWorkOrExamClickableElement(popOk) && !isWorkOrExamConfirmRejectElement(popOk)) return true;
      const roots = doc.querySelectorAll<HTMLElement>('#submitConfirmPop,#workpop,#confirmSubWin,.layui-layer,.ui-dialog,.el-dialog,.ant-modal,[role="dialog"],[role="alertdialog"]');
      return Array.from(roots).some((root) => isElementVisible(root)
        && Array.from(root.querySelectorAll<HTMLElement>(workOrExamClickableSelector)).some((element) => {
          const text = `${element.innerText || ''} ${(element as HTMLInputElement).value || ''}`.trim();
          return isWorkOrExamClickableElement(element) && !isWorkOrExamConfirmRejectElement(element)
            && (/(确定|确认|提交|交卷)/.test(text) || /submitCheckTimes|finalSubmit|submit/i.test(element.getAttribute('onclick') || ''));
        }));
    });

    if (hasBtnBlueSubmit) {
      const expired = await invokeChapterActionWithExpiryCapture(runtimeWindow, runtimeWindow.document,
        () => { if (typeof assertInitialAnswerRun === 'function') assertInitialAnswerRun(); return runtimeWindow.btnBlueSubmit(); }, 3000, {
          phase: 'open-confirmation', isConfirmationReady, isCompleted,
          onSubmitted: () => { confirmedSubmission = true; }
        });
      if (expired) return;
      directSubmitInvoked = true;
      invoked = true;
    } else {
      const expired = await invokeChapterActionWithExpiryCapture(runtimeWindow, runtimeWindow.document, () => {
        if (typeof assertInitialAnswerRun === 'function') assertInitialAnswerRun();
        const firstFallbackSubmit = clickWorkOrExamActionButton('submit');
        fallbackSubmitClicked = firstFallbackSubmit.clicked;
        firstFallbackSubmitTarget = firstFallbackSubmit.target;
        invoked = fallbackSubmitClicked;
        return firstFallbackSubmit.clicked ? undefined : false;
      }, 3000, {
        phase: 'open-confirmation', isConfirmationReady, isCompleted,
        onSubmitted: () => { confirmedSubmission = true; }
      });
      if (expired) return;
    }

    if (!confirmedSubmission && !isCompleted()) {
      if (usesBrowserAgreementGate()) await requireTikuWorkAgreement();
      if (typeof assertInitialAnswerRun === 'function') assertInitialAnswerRun();
      if (hasSubmitCheckTimes) {
        if (!isConfirmationReady()) throw new Error('作业/考试提交确认入口尚未就绪，已取消本次提交。');
        const expired = await invokeChapterActionWithExpiryCapture(runtimeWindow, runtimeWindow.document,
          () => { if (typeof assertInitialAnswerRun === 'function') assertInitialAnswerRun(); return runtimeWindow.submitCheckTimes(); }, 3000);
        if (expired) return;
        confirmSubmitInvoked = true;
        invoked = true;
      } else {
        const expired = await invokeChapterActionWithExpiryCapture(runtimeWindow, runtimeWindow.document, () => {
          if (typeof assertInitialAnswerRun === 'function') assertInitialAnswerRun();
          const confirmationFallback = clickWorkOrExamSubmitConfirmButton();
          const confirmationFallbackSubmit = confirmationFallback;
          fallbackConfirmClicked = confirmationFallbackSubmit.clicked;
          confirmationFallbackTarget = confirmationFallbackSubmit.target;
          fallbackSubmitClicked = confirmationFallbackSubmit.clicked || fallbackSubmitClicked;
          invoked = confirmationFallbackSubmit.clicked || invoked;
          if (!confirmationFallbackSubmit.clicked) throw new Error('作业/考试提交确认入口尚未就绪，已取消本次提交。');
        }, 3000);
        if (expired) return;
      }
    }

    (topWindow as Record<string, any>).$?.('#workpop')?.hide?.();
    logDebug('info', '作业/考试提交函数诊断', {
      type: pageType,
      invoked,
      hasBtnBlueSubmit,
      hasSubmitCheckTimes,
      directSubmitInvoked,
      confirmSubmitInvoked,
      fallbackSubmitClicked,
      fallbackConfirmClicked,
      firstFallbackSubmitTarget,
      confirmationFallbackTarget,
      runtimeWindowSource
    }, undefined, { correlationId: workExamCorrelationId });
  }

  async function saveWorkOrExamPage(pageType: typeof type) {
    if (typeof assertInitialAnswerRun === 'function') assertInitialAnswerRun();
    const runtimeCandidate = findWorkOrExamRuntimeWindow(['noSubmit']);
    const runtimeWindow = runtimeCandidate.window;
    const runtimeWindowSource = runtimeCandidate.source;
    runtimeWindow.alert = () => {};
    let invoked = false;
    const hasNoSubmit = typeof runtimeWindow.noSubmit === 'function';

    if (hasNoSubmit) {
      runtimeWindow.noSubmit();
      invoked = true;
    } else {
      invoked = clickWorkOrExamActionButton('save').clicked;
    }

    logDebug('info', '动作节点诊断：作业/考试执行保存', {
      type: pageType,
      invoked,
      hasNoSubmit,
      runtimeWindowSource
    }, undefined, { correlationId: workExamCorrelationId });
  }

  const imageSession = createQuestionImageSession(getStoredTikuAdapterConfig, answerRun.capture, { disableOptionalImages: isWindowsHostRuntime() });
  const deduplicateSearchRequest = createSearchRequestDeduplicator<SearchInformation[]>();
  const createWorkOrExamWorker = (
    questionRoots: string | HTMLElement[],
    workerOptions: {
      skipCache?: boolean;
      suppressWorkResultsPanelUpdate?: boolean;
      retainForBalanceRecovery?: boolean;
    } = {}
  ) =>
    answerRun.track(trackTikuAdapterWorker(authorizeManualAnswer(new OCSWorker({
      root: questionRoots,
      elements: {
        title: (root) => Array.from(root.querySelectorAll<HTMLElement>(workOrExamTitleSelector)).filter((element) => Boolean(element.textContent?.trim() || element.querySelector('img,svg,canvas,math,mjx-container,.katex,.MathJax'))),
        options: '.answerBg .answer_p, .textDIV, .eidtDiv',
        type: questionTypeInputSelector,
        lineAnswerInput: '.line_answer input[name^=answer]',
        lineSelectBox: '.line_answer_ct .selectBox ',
        reading: '.reading_answer',
        filling: '.filling_answer'
      },
      thread: thread ?? DEFAULT_WORKER_THREAD_COUNT,
      answerSeparators: answerSeparators.split(',').map((s) => s.trim()),
      answerMatchMode: answerMatchMode === 'includes' ? 'similar' : answerMatchMode,
      answerer: async (elements, ctx) => {
        if (!elements.title) {
          throw new Error('题目为空，请查看题目是否为空，或者忽略此题');
        }
        const title = workOrExamQuestionTitleTransform(elements.title) || (elements.title?.some(node =>
            node?.querySelector?.('img,svg,canvas,math,mjx-container,.katex,.MathJax')) ? '[题干附图]' : '');
        if (!title) {
          throw new Error('题目为空，请查看题目是否为空，或者忽略此题');
        }

        const typeRoot = resolveWorkOrExamQuestionTypeRoot(elements) ?? elements.options[0]?.closest('.singleQuesId, .questionLi') ?? document;
        const questionType = resolveAnswerSearchType(typeRoot) ?? inferQuestionTypeFromOptionElements(ctx.elements.options);
        const legacyEvidence = extractQuestionImageEvidence(elements.title ?? [], ctx.elements.options);
        const optionTexts = questionType === 'completion' ? [] : extractQuestionOptionTexts(ctx.elements.options);
        const images = await imageSession.prepare(ctx.root, elements.title ?? [], ctx.elements.options,
          title, optionTexts.join('\n'), legacyEvidence, false);
        const questionEvidence = images.evidence;
        const optionsText = imageOptionTexts(optionTexts, questionEvidence).join('\n');
        const cacheIdentity = { type: questionType ?? 'unknown', options: optionTexts, questionEvidence: images.identity };
        ctx.searchIdentity = cacheIdentity;

        const provider = async () => {
          const request = async () => {
            await sleep((searchDelaySeconds ?? 3) * 1000);
            images.check();
            const searchStartedAt = Date.now();
            const baseInfos = await defaultAnswerWrapperHandler(answererWrappers, {
              type: questionType,
              title,
              options: optionsText,
              questionEvidence,
              deepThinking,
              skipCache: Boolean(workerOptions.skipCache)
            });
            reportSearchOutcome('search', baseInfos, searchStartedAt);
            images.observe(baseInfos);
            return withTikuAdapterAdminWarnings(
              appendAIFallbackSearchInfos(
                baseInfos,
                { enableAIFallbackAnswer, deepThinking, aiFallbackFailureAction },
                {
                  title,
                  type: questionType ?? 'unknown',
                  optionsText,
                  questionEvidence,
                  fallbackEvidence: images.fallback
                }
              )
            );
          };
          const requestKey = JSON.stringify([
            title, questionType ?? 'unknown', optionsText, images.identity,
            false, enableAIFallbackAnswer, deepThinking, aiFallbackFailureAction
          ]);
          return workerOptions.skipCache === true ? request() : deduplicateSearchRequest(requestKey, request);
        };

        const searchInCaches = appsMethods().searchAnswerInCaches;
        return searchInCaches && !workerOptions.skipCache
          ? searchInCaches(title, provider, deepThinking ? 'deep' : 'normal', cacheIdentity)
          : provider();
      },
      work: async (ctx) => {
        await requireTikuWorkAgreement();
          const waitForAuthorizedWrite = async () => {
            await ctx.waitForContinue?.();
            if (usesBrowserAgreementGate()) await requireTikuWorkAgreement();
          };
        const { elements, searchInfos } = ctx;
        const questionType = resolveQuestionTypeForWork(resolveWorkOrExamQuestionTypeRoot(elements) ?? elements.options[0]?.closest('.singleQuesId, .questionLi') ?? document, {
          elements: { options: elements.options as HTMLElement[] }
        });

        if (
          questionType === 'completion' ||
          questionType === 'multiple' ||
          questionType === 'judgement' ||
          questionType === 'single'
        ) {
          const resolver = createDefaultQuestionResolver(ctx)[questionType];
          const resolvedOptions = elements.options.map((option) => optimizationElementWithImage(option));
          const handler = async (resolvedType: QuestionTypes, answer: string, option: HTMLElement | undefined) => {
            await waitForAuthorizedWrite();
            if ((resolvedType === 'judgement' || resolvedType === 'single' || resolvedType === 'multiple') && option) {
              const checkedBeforeClick = isWorkOrExamChoiceChecked(option);
              let appliedBy = checkedBeforeClick ? 'already-checked' : 'none';
              let checkedAfterNativeClick = checkedBeforeClick;

              if (!checkedBeforeClick) {
                option.click();
                await sleep(100);
                await waitForAuthorizedWrite();
                checkedAfterNativeClick = isWorkOrExamChoiceChecked(option);
                if (checkedAfterNativeClick) {
                  appliedBy = 'native-click';
                } else {
                  triggerSyntheticClick(option);
                  await sleep(400);
                  await waitForAuthorizedWrite();
                  appliedBy = isWorkOrExamChoiceChecked(option) ? 'synthetic-click' : 'unapplied';
                }
              }

              logDebug('info', '作业/考试选项应用诊断', {
                type: resolvedType,
                answer,
                checkedBeforeClick,
                checkedAfterNativeClick,
                checkedAfterFinalAttempt: isWorkOrExamChoiceChecked(option),
                appliedBy,
                optionText: option.innerText?.trim() ?? ''
              }, undefined, { correlationId: workExamCorrelationId });
            } else if (resolvedType === 'completion' && option && answer.trim()) {
              const text = option.querySelector('textarea');
              const textareaFrame = option.querySelector('iframe');
              if (text) {
                text.value = answer;
              }
              const frameBody = textareaFrame?.contentDocument?.body;
              if (frameBody) {
                frameBody.textContent = answer;
              }
              const saveButton = option.parentElement?.parentElement?.querySelector('[onclick*=saveQuestion]');
              if (saveButton instanceof HTMLElement) {
                triggerSyntheticClick(saveButton);
              }
              await sleep(500);
            }
          };
          const targets: HTMLElement[] = [];
          const result = await resolver(searchInfos, resolvedOptions, async (_type, answer, option) => {
            if (questionType === 'completion') await handler(questionType, answer, option);
            else if (option) targets.push(option);
          });
          if (result.finish && questionType !== 'completion') {
            if (!(await replaceCxChoiceAnswers({
              root: ctx.root, targets, options: resolvedOptions, multiple: questionType === 'multiple', waitForAuthorizedWrite,
              applyChoice: (option) => handler(questionType, option.innerText, option)
            }))) return { finish: false, reason: 'ANSWER_NOT_APPLIED' };
          }
          if (result.finish || questionType === 'completion' || resolvedOptions.some(isCxChoiceChecked)) return result;
          return (await runRandomChoiceFallback(questionType, resolvedOptions, { enableRandomFallbackAnswer }, handler)) ?? result;
        }

        if (questionType === 'line') {
          for (const answers of searchInfos.map((info) => info.results.map((res) => res.answer))) {
            let ans = answers;
            if (ans.length === 1) {
              ans = splitAnswer(ans[0]);
            }
            if (ans.filter(Boolean).length !== 0 && elements.lineAnswerInput) {
              for (let index = 0; index < elements.lineSelectBox.length; index++) {
                const box = elements.lineSelectBox[index];
                const targetAnswer = ans[index];
                if (targetAnswer) {
                  await waitForAuthorizedWrite();
                  let matchedLink: HTMLElement | null = null;
                  for (const li of Array.from(box.querySelectorAll<HTMLElement>('li[data]'))) {
                    if (li.getAttribute('data') === targetAnswer) {
                      matchedLink = li.querySelector<HTMLElement>('a');
                      if (matchedLink) break;
                    }
                  }
                  matchedLink?.click();
                  await sleep(200);
                }
              }
              return { finish: true };
            }
          }
          return { finish: false };
        }

        if (questionType === 'fill') {
          return readerAndFillHandle(searchInfos, elements.filling as HTMLElement[], waitForAuthorizedWrite);
        }

        if (questionType === 'reader') {
          return readerAndFillHandle(searchInfos, elements.reading as HTMLElement[], waitForAuthorizedWrite);
        }

        return { finish: false };
      },
      async onResultsUpdate(current, _currentIndex, res) {
        if (!workerOptions.suppressWorkResultsPanelUpdate) {
          const simplified = simplifyCxWorkResults(res, workOrExamQuestionTitleTransform);
          if (preview_mode) {
            workResultsMethods().setResults?.(simplified);
            workResultsMethods().updateWorkStateByResults?.(res);
          } else {
            replaceCurrentWorkResults(simplified);
          }
        }
        if (current.result?.finish) {
          appsMethods().addQuestionCacheFromWorkResult?.(simplifyWorkResult([current], workOrExamQuestionTitleTransform), deepThinking ? 'deep' : 'normal');
        }
      },
      async onResultsInitialized(res) {
        if (workerOptions.suppressWorkResultsPanelUpdate) return;
        const simplified = simplifyCxWorkResults(res, workOrExamQuestionTitleTransform);
        if (preview_mode) {
          workResultsMethods().setResults?.(simplified);
          workResultsMethods().updateWorkStateByResults?.(res);
          bindWorkOrExamManualObserver(res, 0);
        } else {
          workResultsMethods().appendResults?.(simplified);
          const totalAfterAppend = workResultsMethods().getResults?.()?.length ?? simplified.length;
          bindWorkOrExamManualObserver(res, Math.max(0, totalAfterAppend - simplified.length));
        }
      }
    })), workerOptions.retainForBalanceRecovery === true));

  let stopWorkOrExamManualObserver: (() => void) | undefined;
  const clearWorkOrExamManualObserver = () => {
    stopWorkOrExamManualObserver?.();
    stopWorkOrExamManualObserver = undefined;
  };
  const bindWorkOrExamManualObserver = (
    res: Array<{ ctx?: { root?: HTMLElement; elements?: { options?: HTMLElement[] } } }>,
    baseIndex: number
  ) => {
    clearWorkOrExamManualObserver();
    if (typeof observeManualAnswerChanges !== 'function') return;
    const targets = res.flatMap((item, offset) => {
      const root = item.ctx?.root;
      if (!root) return [];
      const questionType = resolveQuestionTypeForWork(root, item.ctx, false) ?? resolveAnswerSearchType(root, false);
      return [{ root, index: baseIndex + offset, type: questionType }];
    });
    stopWorkOrExamManualObserver = observeManualAnswerChanges({
      targets,
      getResult: (index) => workResultsMethods().getResults?.()?.[index],
      onSync: (index, patch) => workResultsMethods().patchResult?.(index, patch)
    });
  };

  const worker = createWorkOrExamWorker(workOrExamQuestionSelector, { retainForBalanceRecovery: !preview_mode });

  async function retryUnfinishedWorkOrExamQuestionAtIndex(
    index: number,
    root: HTMLElement,
    total: number,
    initialResult: Awaited<ReturnType<typeof worker.doWork>>[number]
  ) {
    assertInitialAnswerRun();
    let latestResult = initialResult;
    const maxAttempts = getUnfinishedQuestionRetryAttempts();
    for (let attempt = 1; attempt <= maxAttempts; attempt++) {
      await waitForInitialAnswerRun(waitForTikuAdapterBalanceRecovery());
      if (tikuAdapterBalanceRecoveryState.paused) break;
      logDebug('info', '动作节点诊断：未完成单题自动重试', {
        index,
        total,
        mode: type,
        attempt,
        maxAttempts,
        error: latestResult.error ?? ''
      }, undefined, { correlationId: workExamCorrelationId });
      if (typeof clearManualEditedRoot === 'function') clearManualEditedRoot(root);
      workResultsMethods().patchResult?.(index, { retrying: true, searching: false, error: undefined, manual: false });

      try {
        const retryWorker = createWorkOrExamWorker([root], {
          suppressWorkResultsPanelUpdate: true,
          skipCache: shouldSkipCacheForAutomaticRetry(latestResult)
        });
        const retriedResults = await waitForInitialAnswerRun(retryWorker.doWork());
        const retried = retriedResults[0];
        if (retried) {
          latestResult = retried;
        }

        if (retried?.result?.finish) {
          const simplified = simplifyWorkResult([retried], workOrExamQuestionTitleTransform)[0];
          if (simplified) {
            workResultsMethods().patchResult?.(index, {
              ...simplified,
              searching: false,
              retrying: false,
              manual: false
            });
          }
          break;
        }
      } catch (err) {
        assertInitialAnswerRun();
        latestResult.error = (err as Error).message || String(err);
      }
    }

    if (!latestResult.result?.finish) {
      const finalSimplified = simplifyWorkResult([latestResult], workOrExamQuestionTitleTransform)[0];
      workResultsMethods().patchResult?.(index, {
        ...(finalSimplified ?? {}),
        searching: false,
        retrying: false,
        manual: false,
        error: latestResult.error
      });
    }
    return latestResult;
  }

  async function retryUnfinishedWorkOrExamQuestions(results: Awaited<ReturnType<typeof worker.doWork>>) {
    assertInitialAnswerRun();
    if (typeof isWindowsManualAnswerMode === 'function' && isWindowsManualAnswerMode()) return results;
    const liveRoots = queryWorkOrExamQuestionRoots();
    const retryableResults = results.slice();
    for (let index = 0; index < retryableResults.length; index++) {
      await waitForInitialAnswerRun(waitForTikuAdapterBalanceRecovery());
      const result = retryableResults[index];
      if (result.result?.finish) {
        continue;
      }

      const root = liveRoots[index];
      if (!root) {
        continue;
      }

      retryableResults[index] = await retryUnfinishedWorkOrExamQuestionAtIndex(index, root, liveRoots.length, result);
    }
    return retryableResults;
  }

  async function uploadWorkOrExamResults(results: Awaited<ReturnType<typeof worker.doWork>>) {
    assertInitialAnswerRun();
    if (browserExam) {
      showTopCenterNotice('本轮答题已结束，请核对后手动保存或交卷。', { duration: 5000, tone: 'info' });
      return;
    }
    await waitForInitialAnswerRun(waitForTikuAdapterBalanceRecovery());
    if (typeof waitForTabAnswerContinue === 'function') await waitForTabAnswerContinue();
    const autoSubmitEnabled = isWindowsAutoSubmitEnabled();
    const shouldAllowSubmitForPage = upload === 'submit'
      && autoSubmitEnabled
      && (type !== 'exam' || enableExamAutoSubmit);
    const uploadHandlerType = shouldAllowSubmitForPage ? 100 : upload === 'submit' ? 'save' : upload;
    const examAutoSubmitBlocked = upload === 'submit' && type === 'exam' && !enableExamAutoSubmit;
    const msg = `答题完成，将等待 ${stopSecondWhenFinish} 秒后进行保存或提交。`;
    $console.info(msg);
    $message.info({ content: msg, duration: stopSecondWhenFinish * 1000 });
    await waitForInitialAnswerRun(sleep(stopSecondWhenFinish * 1000));
    await waitForInitialAnswerRun(waitForTikuAdapterBalanceRecovery());
    if (typeof waitForTabAnswerContinue === 'function') await waitForTabAnswerContinue();

    logDebug('info', '动作节点诊断：作业/考试准备提交或保存', {
      type,
      preview_mode,
      resultCount: results.length,
      uploadMode: upload,
      autoSubmitEnabled,
      uploadHandlerType,
      enableExamAutoSubmit,
      examAutoSubmitBlocked,
      stopSecondWhenFinish
    }, undefined, { correlationId: workExamCorrelationId });

    await worker.uploadHandler({
      type: uploadHandlerType,
      results,
      async callback(finishedRate, uploadable) {
        await waitForTikuAdapterBalanceRecovery();
        const shouldSubmit = shouldAllowSubmitForPage && uploadable;
        const uploadMsg = `完成率 ${finishedRate.toFixed(2)}% : 3秒后将自动${shouldSubmit ? '提交' : '保存'}`;
        $console.info(uploadMsg);
        $message.success({ content: uploadMsg, duration: 3000 });
        logDebug('info', '作业/考试提交判定诊断', {
          type,
          preview_mode,
          uploadMode: upload,
          autoSubmitEnabled,
          uploadHandlerType,
          enableExamAutoSubmit,
          examAutoSubmitBlocked,
          finishedRate,
          uploadable,
          shouldSubmit
        }, undefined, { correlationId: workExamCorrelationId });
        await waitForInitialAnswerRun(sleep(3000));
        await waitForInitialAnswerRun(waitForTikuAdapterBalanceRecovery());

        if (typeof waitForTabAnswerContinue === 'function') await waitForTabAnswerContinue();
        await requireTikuWorkAgreement();
        if (shouldSubmit) await submitWorkOrExamPage(type);
        else await saveWorkOrExamPage(type);
      }
    });
  }

  if (preview_mode) {
    const liveRoots = () => queryWorkOrExamQuestionRoots();
    const clearRuntimeControls = () => {
      clearWorkOrExamManualObserver();
      if (answerRun.isCurrent(initialAnswerRun)) workResultsMethods().clearRuntimeControls?.();
    };
    let taskBusy = true;
    let uploadInProgress = false;
    let retryInFlight = false;

    workResultsMethods().setRuntimeControls?.({
      ownerDocument: document,
      prepareReset: () => { clearWorkOrExamManualObserver(); imageSession.expire(); answerRun.cancel(); taskBusy = false; uploadInProgress = false; retryInFlight = false; },
      getQuestions: () => liveRoots().map((root) => ({ question: workOrExamQuestionTitleTransform(Array.from(root.querySelectorAll<HTMLElement>(workOrExamTitleSelector))),
        type: normalizeResultQuestionType(resolveAnswerSearchType(root)), requested: false, resolved: false, searchInfos: [] })),
      authorizeReset: requireTikuWorkAgreement,
      clearAnswers: async () => {
        if (usesBrowserAgreementGate()) await waitForTabAnswerContinue();
        await requireTikuWorkAgreement();
        const rootsToReset = liveRoots();
        if (typeof clearManualEditedRoots === 'function') clearManualEditedRoots(rootsToReset);
        resetCxQuestionAnswers(rootsToReset);
      },
      isRunning: () => worker.isRunning || taskBusy || uploadInProgress || tikuAdapterBalanceRecoveryState.paused,
      isStopped: () => worker.isStop || tikuAdapterBalanceRecoveryState.paused,
      stop: () => { worker.isStop = true; worker.emit('stop'); },
      continuate: () => {
        if (tikuAdapterBalanceRecoveryState.paused) {
          void requestTikuAdapterBalanceRecovery();
          return;
        }
        worker.isStop = false;
        worker.emit('continuate');
      },
      canRetryQuestion: (index) => Boolean(liveRoots()[index]) && !taskBusy && !uploadInProgress && !retryInFlight && !tikuAdapterBalanceRecoveryState.paused,
      retryQuestion: async (index, resetAnswer) => {
        const retryRun = answerRun.capture();
        if (retryInFlight) {
          return undefined;
        }
        const root = liveRoots()[index];
        if (!root) {
          return undefined;
        }

        retryInFlight = true;
        try {
          if (!(await allowTikuAdapterRetryAfterBalanceRecovery())) {
            return undefined;
          }
          if (usesBrowserAgreementGate()) await waitForTabAnswerContinue();
          await requireTikuWorkAgreement();
          if (!answerRun.isCurrent(retryRun) || liveRoots()[index] !== root) return undefined;
          if (resetAnswer) resetCxQuestionAnswers([root]);

          if (typeof clearManualEditedRoot === 'function') clearManualEditedRoot(root);
          resetTikuAdapterBalanceGuard(getStoredTikuAdapterConfig());
          workResultsMethods().patchResult?.(index, { retrying: true, searching: false, error: undefined, manual: false });

          logDebug('info', '动作节点诊断：开始单题重答', {
            index,
            total: liveRoots().length,
            mode: type
          }, undefined, { correlationId: workExamCorrelationId });
          const retryWorker = createWorkOrExamWorker([root], {
            suppressWorkResultsPanelUpdate: true,
            skipCache: shouldSkipCacheForManualRetry(workResultsMethods().getResults?.()?.[index])
          });
          const retriedResults = await answerRun.wait(retryWorker.doWork());
          if (!answerRun.isCurrent(retryRun)) return undefined;
          notifyManualAnswerRequired(retriedResults);
          logDebug('info', '动作节点诊断：单题重答完成', {
            index,
            total: liveRoots().length,
            resultCount: retriedResults.length,
            mode: type
          }, undefined, { correlationId: workExamCorrelationId });
          return {
            ...simplifyWorkResult(retriedResults, workOrExamQuestionTitleTransform)[0],
            manual: false,
            retrying: false
          };
        } finally {
          if (answerRun.isCurrent(retryRun)) retryInFlight = false;
        }
      }
    });

    worker.on('close', clearRuntimeControls);
    void (async () => {
      const confirmed = browserExam || await waitForInitialAnswerRun(confirmBeforeAutoAnswer(worker));
      if (!confirmed) {
        clearRuntimeControls();
        return;
      }

      logDebug('info', '动作节点诊断：开始作业/考试答题', {
        type,
        preview_mode,
        questionCount: liveRoots().length
      }, undefined, { correlationId: workExamCorrelationId });
      if (browserExam) reportBrowserExamDiagnostic({ event: 'answer-started', strategy: 'preview' });
      try {
        const results = await waitForInitialAnswerRun(worker.doWork());
        const retryableResults = await retryUnfinishedWorkOrExamQuestions(results);
        await waitForInitialAnswerRun(waitForTikuAdapterBalanceRecovery());
        notifyManualAnswerRequired(retryableResults);
        workResultsMethods().refresh?.();
        if (isWindowsManualAnswerMode()) {
          $message.info({ content: '手动答题已完成；为避免误操作，本次不会自动保存或提交。', duration: 5000 });
          worker.emit('done');
          return;
        }
        logDebug('info', '动作节点诊断：作业/考试答题完成', {
          type,
          preview_mode,
          questionCount: liveRoots().length
        }, undefined, { correlationId: workExamCorrelationId });
        uploadInProgress = true;
        try {
          await uploadWorkOrExamResults(retryableResults);
        } finally {
          uploadInProgress = false;
        }
        worker.emit('done');
      } catch (err) {
        if (!answerRun.isCurrent(initialAnswerRun)) return;
        console.error(err);
        $message.error('答题程序发生错误 : ' + ((err as Error).message || String(err)));
      }
    })().catch((error) => {
      if (answerRun.isCurrent(initialAnswerRun)) $message.error('答题程序发生错误 : ' + ((error as Error).message || String(error)));
    }).finally(() => {
      taskBusy = false;
      workResultsMethods().refresh?.();
    });
  } else {
    const getNextBtn = () => getWorkOrExamQuestionButton(1);
    const authorizeStepwiseAction = async () => {
      await waitForTabAnswerContinue();
      await requireTikuWorkAgreement();
      if (document.defaultView?.document !== document || getTabAnswerPauseController().isPaused()) {
        throw new Error('考试页面已切换或答题已暂停。');
      }
    };
    const clearRuntimeControls = () => {
      clearWorkOrExamManualObserver();
      if (answerRun.isCurrent(initialAnswerRun)) workResultsMethods().clearRuntimeControls?.();
    };
    let stepwiseCurrentIndex = 0;
    let stepwiseTaskActive = true;
    let stepwiseUploadInProgress = false;
    let stepwiseRetryInFlight = false;
    let stepwiseNavigationLost = false;
    let bulkResetQuestions: SimplifyWorkResult[] | undefined;

    const getStepwiseResults = () => workResultsMethods().getResults?.() ?? [];
    const getStepwiseQuestionTitle = (root: HTMLElement | null) => root
      ? workOrExamQuestionTitleTransform(Array.from(root.querySelectorAll<HTMLElement>(workOrExamTitleSelector)))
      : '';
    const resolveStepwiseCurrentIndex = (results: SimplifyWorkResult[]) => {
      const boundedIndex = Math.min(Math.max(stepwiseCurrentIndex, 0), Math.max(results.length - 1, 0));
      const currentTitle = getStepwiseQuestionTitle(queryWorkOrExamQuestionRoots()[0] ?? null);
      if (!currentTitle || results[boundedIndex]?.question === currentTitle) {
        stepwiseCurrentIndex = boundedIndex;
        return stepwiseCurrentIndex;
      }

      const matchingIndexes = results.reduce<number[]>((matches, result, index) => {
        if (result.question === currentTitle) {
          matches.push(index);
        }
        return matches;
      }, []);
      if (matchingIndexes.length === 1) {
        stepwiseCurrentIndex = matchingIndexes[0];
      } else {
        stepwiseNavigationLost = true;
      }
      return stepwiseCurrentIndex;
    };

    const validateStepwisePage = (results: SimplifyWorkResult[], index: number) => {
      const expectedTitle = results[index]?.question;
      const actualTitle = getStepwiseQuestionTitle(queryWorkOrExamQuestionRoots()[0] ?? null);
      if (expectedTitle && actualTitle && expectedTitle !== actualTitle) {
        stepwiseNavigationLost = true;
        return false;
      }
      return true;
    };

    const retryStepwiseQuestion = async (index: number, clearOnly = false, resetAnswer = false) => {
      const retryRun = answerRun.capture();
      const assertRetryRun = () => { if (!answerRun.isCurrent(retryRun)) throw new Error('本次重答已清空。'); };
      if (stepwiseRetryInFlight || stepwiseNavigationLost) {
        return undefined;
      }

      const results = getStepwiseResults();
      const initialResult = results[index];
      if (!initialResult) {
        return undefined;
      }

      stepwiseRetryInFlight = true;
      const originalIndex = resolveStepwiseCurrentIndex(results);
      const direction: -1 | 1 = index >= originalIndex ? 1 : -1;
      let moved = 0;

      try {
        while (stepwiseCurrentIndex !== index) {
          assertRetryRun();
          if (typeof waitForTabAnswerContinue === 'function') await answerRun.wait(waitForTabAnswerContinue());
          if (browserExam) await answerRun.wait(authorizeStepwiseAction());
          assertRetryRun();
          if (!navigateWorkOrExamQuestion(direction)) {
            throw new Error('未找到作业/考试题目切换控件，无法定位待重答题目。');
          }
          stepwiseCurrentIndex += direction;
          moved++;
          await answerRun.wait(sleep(1000));
          assertRetryRun();
          if (!validateStepwisePage(results, stepwiseCurrentIndex)) {
            throw new Error('切换后题目与重答结果不匹配，已取消本次重答。');
          }
        }

        const root = queryWorkOrExamQuestionRoots()[0] ?? null;
        const currentTitle = getStepwiseQuestionTitle(root);
        if (!root || (currentTitle && initialResult.question && currentTitle !== initialResult.question)) {
          throw new Error('切换后题目与重答结果不匹配，已取消本次重答。');
        }

        if (clearOnly) {
          await resetCxQuestionAnswers([root]);
          return undefined;
        }

        if (!(await allowTikuAdapterRetryAfterBalanceRecovery())) {
          return undefined;
        }
        if (browserExam) await answerRun.wait(authorizeStepwiseAction());
        assertRetryRun();
        if (resetAnswer) resetCxQuestionAnswers([root]);

        if (typeof clearManualEditedRoot === 'function') clearManualEditedRoot(root);
        resetTikuAdapterBalanceGuard(getStoredTikuAdapterConfig());
        workResultsMethods().patchResult?.(index, { retrying: true, searching: false, error: undefined, manual: false });
        const retryWorker = createWorkOrExamWorker([root], {
          suppressWorkResultsPanelUpdate: true,
          skipCache: shouldSkipCacheForManualRetry(initialResult)
        });
        const retriedResults = await answerRun.wait(retryWorker.doWork());
        assertRetryRun();
        notifyManualAnswerRequired(retriedResults);
        const retried = simplifyWorkResult(retriedResults, workOrExamQuestionTitleTransform)[0];
        if (!retried) {
          workResultsMethods().patchResult?.(index, { retrying: false });
          return undefined;
        }

        const result = {
          ...retried,
          manual: false,
          retrying: false
        };
        return result;
      } finally {
        if (!answerRun.isCurrent(retryRun)) return undefined;
        let restored = true;
        while (moved > 0) {
          assertRetryRun();
          if (typeof waitForTabAnswerContinue === 'function') {
            await answerRun.wait(waitForTabAnswerContinue());
            assertRetryRun();
          }
          const restoreDirection: -1 | 1 = direction === 1 ? -1 : 1;
          if (browserExam) {
            try {
              await answerRun.wait(authorizeStepwiseAction());
            } catch {
              restored = false;
              break;
            }
            assertRetryRun();
          }
          if (!navigateWorkOrExamQuestion(restoreDirection)) {
            restored = false;
            break;
          }
          stepwiseCurrentIndex += restoreDirection;
          moved--;
          await answerRun.wait(sleep(1000));
          assertRetryRun();
          if (!validateStepwisePage(results, stepwiseCurrentIndex)) {
            restored = false;
            break;
          }
        }
        if (restored) {
          stepwiseCurrentIndex = originalIndex;
          stepwiseNavigationLost = false;
        } else {
          stepwiseNavigationLost = true;
          stepwiseCurrentIndex = resolveStepwiseCurrentIndex(results);
        }
        stepwiseRetryInFlight = false;
      }
    };

    workResultsMethods().setRuntimeControls?.({
      ownerDocument: document,
      prepareReset: () => { clearWorkOrExamManualObserver(); imageSession.expire(); answerRun.cancel(); stepwiseTaskActive = false; stepwiseUploadInProgress = false; stepwiseRetryInFlight = false; },
      getQuestions: () => bulkResetQuestions ?? getStepwiseResults().map(({ question, type, searchIdentity }) => ({
        question, type, searchIdentity, requested: false, resolved: false, searchInfos: []
      })),
      ...(browserExam ? { authorizeReset: authorizeStepwiseAction } : {}),
      clearAnswers: async () => {
        const resetRun = answerRun.capture();
        const assertResetRun = () => { if (!answerRun.isCurrent(resetRun)) throw new Error('清空作答已取消。'); };
        const visited = [] as SimplifyWorkResult[];
        stepwiseNavigationLost = false;
        while (stepwiseCurrentIndex > 0) {
          if (browserExam) await answerRun.wait(authorizeStepwiseAction());
          assertResetRun();
          if (!navigateWorkOrExamQuestion(-1)) throw new Error('无法返回第一题，已停止清空重答。');
          stepwiseCurrentIndex--;
          await answerRun.wait(sleep(1000));
          assertResetRun();
        }
        while (true) {
          if (browserExam) await answerRun.wait(authorizeStepwiseAction());
          assertResetRun();
          const root = queryWorkOrExamQuestionRoots()[0] ?? null;
          if (!root) break;
          if (typeof clearManualEditedRoot === 'function') clearManualEditedRoot(root);
          resetCxQuestionAnswers([root]);
          visited.push({
            question: getStepwiseQuestionTitle(root), type: normalizeResultQuestionType(resolveAnswerSearchType(root)),
            requested: false, resolved: false, searchInfos: []
          });
          const next = getNextBtn();
          if (!next) break;
          next.click();
          stepwiseCurrentIndex++;
          await answerRun.wait(sleep(1000));
          assertResetRun();
        }
        while (stepwiseCurrentIndex > 0) {
          if (browserExam) await answerRun.wait(authorizeStepwiseAction());
          assertResetRun();
          if (!navigateWorkOrExamQuestion(-1)) throw new Error('无法恢复第一题，已停止清空重答。');
          stepwiseCurrentIndex--;
          await answerRun.wait(sleep(1000));
          assertResetRun();
        }
        bulkResetQuestions = visited;
        stepwiseNavigationLost = false;
      },
      isRunning: () => worker.isRunning || stepwiseTaskActive || stepwiseUploadInProgress || tikuAdapterBalanceRecoveryState.paused,
      isStopped: () => worker.isStop || tikuAdapterBalanceRecoveryState.paused,
      stop: () => { worker.isStop = true; worker.emit('stop'); },
      continuate: () => {
        if (tikuAdapterBalanceRecoveryState.paused) {
          void requestTikuAdapterBalanceRecovery();
          return;
        }
        worker.isStop = false;
        worker.emit('continuate');
      },
      canRetryQuestion: (index) => Boolean(workResultsMethods().getResults?.()?.[index]) && !stepwiseTaskActive && !stepwiseUploadInProgress && !stepwiseRetryInFlight && !stepwiseNavigationLost && !tikuAdapterBalanceRecoveryState.paused,
      retryQuestion: (index, resetAnswer) => retryStepwiseQuestion(index, false, resetAnswer)
    });
    worker.on('close', clearRuntimeControls);

    void (async () => {
      const confirmed = browserExam || await waitForInitialAnswerRun(confirmBeforeAutoAnswer(worker));
      if (!confirmed) return;

      logDebug('info', '动作节点诊断：开始逐题切换答题', {
        type,
        preview_mode,
        questionCount: queryWorkOrExamQuestionRoots().length
      }, undefined, { correlationId: workExamCorrelationId });
      if (browserExam) reportBrowserExamDiagnostic({ event: 'answer-started', strategy: 'stepwise' });
      const accumulatedResults = await collectStepwiseWorkResults({
        runCurrentPage: () => waitForInitialAnswerRun(worker.doWork({ enable_debug: false })),
        hasCurrentPage: () => queryWorkOrExamQuestionRoots().length > 0 && worker.isClose === false,
        shouldContinue: () => answerRun.isCurrent(initialAnswerRun) && !tikuAdapterBalanceRecoveryState.paused,
        waitForContinue: () => waitForInitialAnswerRun(waitForTikuAdapterBalanceRecovery()),
        getNextButton: getNextBtn,
        waitAfterPage: () => sleep(1000),
        onNextButton: (hasNext) => logDebug('info', '动作节点诊断：执行下一题切换', {
          type,
          preview_mode,
          hasNext
        }, undefined, { correlationId: workExamCorrelationId }),
        advancePage: async (next) => {
          if (browserExam) {
            await waitForInitialAnswerRun(authorizeStepwiseAction());
            if (getNextBtn() !== next) throw new Error('考试下一题控件已变化。');
          }
          assertInitialAnswerRun();
          const currentQuestion = queryWorkOrExamQuestionRoots()[0];
          const currentTitle = getStepwiseQuestionTitle(currentQuestion ?? null);
          next.click();
          stepwiseCurrentIndex++;
          await waitForInitialAnswerRun(sleep(1000));
          const deadline = Date.now() + 9000;
          while (Date.now() < deadline) {
            const nextQuestion = queryWorkOrExamQuestionRoots()[0];
            if (nextQuestion && (nextQuestion !== currentQuestion || getStepwiseQuestionTitle(nextQuestion) !== currentTitle)) return;
            await waitForInitialAnswerRun(sleep(100));
          }
          throw new Error('未确认已切换到下一题，请检查考试页面后重试。');
        }
      });

      const retryCount = accumulatedResults.length;
      stepwiseCurrentIndex = Math.max(retryCount - 1, 0);
      if (retryCount > 0 && (!browserExam || accumulatedResults.some((result) => !result.result?.finish))) {
        await waitForInitialAnswerRun(waitForTikuAdapterBalanceRecovery());
        let canRetryFromFirstPage = !tikuAdapterBalanceRecoveryState.paused;
        for (let index = retryCount - 1; index > 0; index--) {
          await waitForInitialAnswerRun(waitForTikuAdapterBalanceRecovery());
          if (browserExam) await waitForInitialAnswerRun(authorizeStepwiseAction());
          if (tikuAdapterBalanceRecoveryState.paused || !navigateWorkOrExamQuestion(-1)) {
            canRetryFromFirstPage = false;
            break;
          }
          stepwiseCurrentIndex--;
          await waitForInitialAnswerRun(sleep(1000));
        }
        if (canRetryFromFirstPage) {
          try {
            const retriedResults = await retryUnfinishedResultsInOrder(
              accumulatedResults,
              async (index, initialResult) => {
                const root = queryWorkOrExamQuestionRoots()[0] ?? null;
                return root
                  ? retryUnfinishedWorkOrExamQuestionAtIndex(index, root, retryCount, initialResult)
                  : initialResult;
              },
              async () => {
                if (browserExam) await waitForInitialAnswerRun(authorizeStepwiseAction());
                assertInitialAnswerRun();
                if (!navigateWorkOrExamQuestion(1)) {
                  throw new Error('未找到作业/考试下一题控件，无法继续未完成题重答。');
                }
                stepwiseCurrentIndex++;
                await waitForInitialAnswerRun(sleep(1000));
              },
              (result) => Boolean(result.result?.finish),
              () => answerRun.isCurrent(initialAnswerRun) && !tikuAdapterBalanceRecoveryState.paused,
              () => waitForInitialAnswerRun(waitForTikuAdapterBalanceRecovery())
            );
            accumulatedResults.splice(0, accumulatedResults.length, ...retriedResults);
          } catch (error) {
            assertInitialAnswerRun();
            logDebug('warn', '动作节点诊断：分页未完成题重答中断', {
              error: error instanceof Error ? error.message : String(error),
              retryCount
            }, undefined, { correlationId: workExamCorrelationId });
          }
        } else {
          logDebug('warn', '动作节点诊断：无法定位首题，已跳过分页未完成题重答', {
            retryCount
          }, undefined, { correlationId: workExamCorrelationId });
        }
      }

      await waitForInitialAnswerRun(waitForTikuAdapterBalanceRecovery());
      notifyManualAnswerRequired(accumulatedResults);
      workResultsMethods().refresh?.();
      if (isWindowsManualAnswerMode()) {
        $message.info({ content: '手动答题已完成；为避免误操作，本次不会自动保存或提交。', duration: 5000 });
        worker.emit('done');
        return;
      }
      stepwiseUploadInProgress = true;
      try {
        await uploadWorkOrExamResults(accumulatedResults);
      } finally {
        stepwiseUploadInProgress = false;
      }
      worker.emit('done');
    })().catch((error) => {
      if (answerRun.isCurrent(initialAnswerRun)) $message.error('答题程序发生错误 : ' + ((error as Error).message || String(error)));
    }).finally(() => {
      stepwiseTaskActive = false;
      untrackTikuAdapterWorker(worker);
      workResultsMethods().refresh?.();
    });
  }

  return worker;
}

function simplifyCxWorkResults(
  results: Parameters<typeof simplifyWorkResult>[0],
  titleTransform: NonNullable<Parameters<typeof simplifyWorkResult>[1]>
): SimplifyWorkResult[] {
  return simplifyWorkResult(results, titleTransform).map((item, index) => {
    const ctx = results[index]?.ctx;
    const root: HTMLElement | undefined = ctx?.root;
    if (!root) return item;
    const type = resolveQuestionTypeForWork(root, ctx, false) ?? resolveAnswerSearchType(root, false);
    const simplified: SimplifyWorkResult = {
      ...item,
      type: normalizeResultQuestionType(type) ?? item.type,
      manual: resolveManualAnswerState({ root, type, result: item })
    };
    if (simplified.manual && simplified.requested) {
      simplified.finish = true;
      simplified.resolved = true;
      simplified.error = undefined;
    }
    return simplified;
  });
}

function getQuestionType(
  val: number
): 'single' | 'multiple' | 'judgement' | 'completion' | 'line' | 'fill' | 'reader' | undefined {
  return val === 0
    ? 'single'
    : val === 1
      ? 'multiple'
      : val === 3
        ? 'judgement'
        : [2, 4, 5, 6, 7, 8, 9, 10].some((t) => t === val)
          ? 'completion'
          : val === 11
            ? 'line'
            : val === 14
              ? 'fill'
              : val === 15
                ? 'reader'
                : undefined;
}

function normalizeResultQuestionType(type: ReturnType<typeof getQuestionType> | QuestionTypes): QuestionTypes {
  return type === 'single' || type === 'multiple' || type === 'judgement' || type === 'completion' ? type : undefined;
}

function getQuestionTypeInput(root: ParentNode): HTMLInputElement | undefined {
  const prioritizedSelectors = ['input[id^="answertype"]', 'input[name^="answertype"]', 'input[name^="type"]', 'input[id^="type"]'];

  if (root instanceof HTMLInputElement && root.matches(questionTypeInputSelector)) {
    const currentValue = root.value?.trim() ?? '';
    const isPrioritizedTypeInput = root.matches('input[id^="answertype"],input[name^="answertype"]');
    if (isPrioritizedTypeInput || currentValue) {
      return root;
    }

    const scopedRoot = root.closest('.TiMu, .singleQuesId, .questionLi') ?? root.parentElement ?? root.form ?? root.ownerDocument;
    for (const selector of prioritizedSelectors) {
      const prioritizedMatch = scopedRoot.querySelector<HTMLInputElement>(selector);
      if (prioritizedMatch?.value?.trim()) {
        return prioritizedMatch;
      }
    }
  }

  for (const selector of prioritizedSelectors) {
    const match = root.querySelector<HTMLInputElement>(selector);
    if (match) {
      return match;
    }
  }

  return undefined;
}

function resolveQuestionType(root: ParentNode, logType = true): ReturnType<typeof getQuestionType> | 'unknown' {
  const typeInput = getQuestionTypeInput(root);
  const rawValue = typeInput?.value?.trim() ?? '';
  const parsedValue = /^-?\d+$/u.test(rawValue) ? Number(rawValue) : Number.NaN;
  const questionType = Number.isFinite(parsedValue) ? getQuestionType(parsedValue) : undefined;
  if (!logType) return questionType ?? 'unknown';

  if (!questionType) {
    logDebug('warn', '题目类型诊断', {
      selector: questionTypeInputSelector,
      rawValue,
      parsedValue: Number.isFinite(parsedValue) ? parsedValue : 'NaN',
      inputName: typeInput?.name ?? '',
      inputId: typeInput?.id ?? '',
      resolvedType: 'unknown'
    }, `题目类型诊断详情：selector=${questionTypeInputSelector} rawValue=${rawValue} parsedValue=${String(Number.isFinite(parsedValue) ? parsedValue : 'NaN')} inputName=${typeInput?.name ?? ''} inputId=${typeInput?.id ?? ''} resolvedType=unknown`, { correlationId: buildChapterCorrelationId(CXAnalyses.getCurrentChapterStayKey()) });

    return 'unknown';
  }

  logDebug('info', '题目类型诊断', {
    selector: questionTypeInputSelector,
    rawValue,
    parsedValue,
    inputName: typeInput?.name ?? '',
    inputId: typeInput?.id ?? '',
    resolvedType: questionType
  }, undefined, { correlationId: buildChapterCorrelationId(CXAnalyses.getCurrentChapterStayKey()) });

  return questionType;
}

function resolveAnswerSearchType(root: ParentNode, logType = true): ReturnType<typeof getQuestionType> | undefined {
  const type = resolveQuestionType(root, logType);
  return type === 'unknown' ? undefined : type;
}

function resolveQuestionTypeForWork(
  root: ParentNode,
  ctx?: { elements?: { options?: HTMLElement[] } },
  logType = true
): ReturnType<typeof getQuestionType> {
  const directType = resolveAnswerSearchType(root, logType);
  if (directType) {
    return directType;
  }

  if (ctx?.elements?.options?.length) return inferQuestionTypeFromOptionElements(ctx.elements.options) as ReturnType<typeof getQuestionType>;

  return undefined;
}

function getChapterQuestionOptions(root: ParentNode) {
  return Array.from(root.querySelectorAll<HTMLElement>('ul li .after,ul li textarea,ul textarea,ul li label:not(.before)'));
}

function isChapterQuestionTypeReady(root: HTMLElement) {
  return Boolean(resolveQuestionTypeForWork(root, {
    elements: { options: getChapterQuestionOptions(root) }
  }));
}

function resolveChapterQuestionType(
  root: HTMLElement,
  elements: { type?: HTMLElement[]; options?: HTMLElement[] }
): ReturnType<typeof getQuestionType> {
  const typeInput = elements.type?.[0] as HTMLInputElement | undefined;
  const rawType = typeInput?.value?.trim() ?? '';
  const inputType = /^-?\d+$/u.test(rawType) ? getQuestionType(Number(rawType)) : undefined;
  return inputType ?? inferQuestionTypeFromOptionElements(elements.options ?? getChapterQuestionOptions(root)) as ReturnType<typeof getQuestionType>;
}

async function waitForChapterQuestionTypeReadiness(
  roots: HTMLElement[],
  options: {
    timeoutMs?: number;
    intervalMs?: number;
    correlationId?: string;
  } = {}
) {
  const timeoutMs = options.timeoutMs ?? 45000;
  const intervalMs = options.intervalMs ?? 1000;
  const deadline = Date.now() + timeoutMs;

  while (Date.now() < deadline) {
    if (roots.every((root) => isChapterQuestionTypeReady(root))) {
      return true;
    }
    await sleep(intervalMs);
  }

  const readyQuestionCount = roots.filter((root) => isChapterQuestionTypeReady(root)).length;
  logDebug('info', '章节测试题型等待诊断', {
    totalQuestionCount: roots.length,
    readyQuestionCount,
    timeoutMs,
    intervalMs
  }, undefined, { correlationId: options.correlationId ?? buildChapterCorrelationId(CXAnalyses.getCurrentChapterStayKey()) });

  return roots.every((root) => isChapterQuestionTypeReady(root));
}

async function readerAndFillHandle(searchInfos: SearchInformation[], list: HTMLElement[], waitForContinue?: () => Promise<void>) {
  for (const answers of searchInfos.map((info) => info.results.map((res) => res.answer))) {
    let ans = answers;

    if (ans.length === 1) {
      ans = splitAnswer(ans[0]);
    }

    if (ans.filter(Boolean).length !== 0 && list.length !== 0) {
      for (let index = 0; index < ans.length; index++) {
        const item = list[index];
        const targetAnswer = ans[index];
        if (item && targetAnswer) {
          await waitForContinue?.();
          const matchedOption = Array.from(item.querySelectorAll<HTMLElement>('span.saveSingleSelect[data]'))
            .find((span) => span.getAttribute('data') === targetAnswer);
          matchedOption?.click();
          await sleep(200);
        }
      }

      return { finish: true };
    }
  }

  return { finish: false };
}

async function mappingRecognize(doc: Document = document) {
  // The overwhelming majority of pages have no font-cxsecret markers at all.
  // Do not perform any remote lookup in that case.
  const evidence = collectSecretFontEvidence(doc);
  if (evidence.markedElementCount === 0) return;
  let typrMapping: Record<string, number> = Object.create({});
  try {
    const unsafeTop = topWindow as Window & Record<string, any>;
    const existing = unsafeTop.typrMapping && typeof unsafeTop.typrMapping === 'object'
      && Object.keys(unsafeTop.typrMapping).length > 0
      ? (unsafeTop.typrMapping as Record<string, number>)
      : undefined;
    const loaded = existing ?? (await loadTyprMapping());
    if (loaded && Object.keys(loaded).length > 0) {
      unsafeTop.typrMapping = loaded;
      typrMapping = loaded;
    } else {
      typrMapping = Object.create({});
    }
  } catch {
    typrMapping = (await loadTyprMapping()) || Object.create({});
  }

  const fontFaceEl = Array.from(doc.head.querySelectorAll('style')).find((style) =>
    style.textContent?.includes('font-cxsecret')
  );

  const base64ToUint8Array = (base64: string) => {
    const data = window.atob(base64);
    const buffer = new Uint8Array(data.length);
    for (let i = 0; i < data.length; ++i) {
      buffer[i] = data.charCodeAt(i);
    }
    return buffer;
  };

  // 以前这里是一道静默闸门：fontFaceEl 或映射表任一为假就整块跳过、**一个日志都不打**，
  // 页面继续留着 .font-cxsecret 的错位字形送去题库搜索，表现为「答案明明对却填错」，
  // 用户和日志都无从发现。现在把两种失败分开报出来。
  const restorability = evaluateSecretFontRestorability(evidence, typrMapping);
  const restorabilityWarning = describeSecretFontRestorability(restorability);
  if (restorabilityWarning) {
    $console.warn(`[chaoxing-plus] ${restorabilityWarning}`, {
      reason: restorability.reason,
      markedElementCount: restorability.markedElementCount,
      fontFaceCount: restorability.fontFaceCount,
      mappingEntryCount: restorability.mappingEntryCount
    });
  }

  if (fontFaceEl && Object.keys(typrMapping).length > 0) {
    const font = fontFaceEl.textContent?.match(/base64,([\w\W]+?)'/)?.[1];
    if (font) {
      $console.log('正在识别繁体字');
      const bytes = base64ToUint8Array(font);
      const code = new Font(bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength) as ArrayBuffer);
      const match = new Map<number, string>();
      for (let i = 19968; i < 40870; i++) {
        const glyph = code.codeToGlyph(i);
        if (!glyph) continue;
        const path = code.glyphToPath(glyph);
        const hex = md5(JSON.stringify(path)).slice(24);
        const mappedCode = typrMapping[hex];
        if (typeof mappedCode === 'number' && Number.isFinite(mappedCode) && mappedCode > 0 && mappedCode !== i) {
          match.set(i, String.fromCharCode(mappedCode));
        }
      }

      const decodeTextNode = (textNode: Text) => {
        const raw = textNode.data;
        if (!raw) return;
        let changed = false;
        let next = '';
        for (let idx = 0; idx < raw.length; idx++) {
          const replacement = match.get(raw.charCodeAt(idx));
          if (replacement !== undefined) {
            next += replacement;
            changed = true;
          } else {
            next += raw[idx];
          }
        }
        if (changed) {
          textNode.data = next;
        }
      };

      const fonts = CXAnalyses.getSecretFont(doc);
      const showTextFilter = typeof NodeFilter !== 'undefined' ? NodeFilter.SHOW_TEXT : 4;
      fonts.forEach((el) => {
        if (match.size > 0) {
          if (typeof doc.createTreeWalker === 'function') {
            const walker = doc.createTreeWalker(el, showTextFilter);
            let current = walker.nextNode();
            while (current) {
              decodeTextNode(current as Text);
              current = walker.nextNode();
            }
          } else {
            const stack: Node[] = Array.from(el.childNodes ?? []);
            while (stack.length > 0) {
              const node = stack.pop()!;
              if (node.nodeType === 3) {
                decodeTextNode(node as Text);
              } else if (node.childNodes?.length) {
                for (let idx = node.childNodes.length - 1; idx >= 0; idx--) {
                  stack.push(node.childNodes[idx]);
                }
              }
            }
          }
        }
        el.classList.remove('font-cxsecret');
      });
      $console.log('识别繁体字完成。');
    }
  }
}

let typrMappingLoad: Promise<Record<string, number> | undefined> | undefined;

async function loadTyprMapping(): Promise<Record<string, number> | undefined> {
  if (typrMappingLoad) return typrMappingLoad;
  const pending = (async () => {
    try {
      $console.log('正在加载繁体字库。');
      const result = await request('https://cdn.ocsjs.com/resources/font/table.json', {
        authorize: usesBrowserAgreementGate() ? isTikuWorkAllowed : undefined,
        type: 'fetch',
        method: 'get',
        responseType: 'json',
        timeoutMs: 15000,
        retry: { maxAttempts: 3, delayMs: 500 }
      });
      return result && typeof result === 'object' && Object.keys(result).length > 0
        ? (result as Record<string, number>)
        : undefined;
    } catch (err) {
      // A denied or transiently failed lookup must not cache an empty mapping.
      if (err instanceof AgreementRequiredError) return undefined;
      $console.error('繁体字库加载失败，请刷新页面重试：', String(err));
      return undefined;
    }
  })();
  typrMappingLoad = pending;
  const result = await pending;
  // Successful non-empty mappings stay shared for this document. Empty or
  // failed attempts are cleared so a later explicit retry can fetch again.
  if (!result || Object.keys(result).length === 0) typrMappingLoad = undefined;
  return result;
}

export function hasFaceRecognition(root: Document | HTMLElement = topWindow.document): boolean {
  const faces = Array.from(root.querySelectorAll<HTMLImageElement>('#fcqrimg'));
  return faces.some((face) => Boolean(face.getAttribute('src')));
}

export function hasNewFaceRecognition(root: Document | HTMLElement = topWindow.document): boolean {
  const faces = Array.from(root.querySelectorAll<HTMLElement>('.chapterVideoFaceMaskDiv'));
  return faces.some((face) => face.style.display !== 'none');
}

export async function waitForNewFaceRecognition(): Promise<void> {
  let notified = false;
  await new Promise<void>((resolve) => {
    const interval = window.setInterval(() => {
      const active = hasNewFaceRecognition();
      if (active) {
        if (!notified) {
          notified = true;
          const msg = '检测到人脸识别，请手动进行识别后脚本才会继续运行。';
          if (buildStudyOptions({}).notifyWhenHasFaceRecognition) {
            settingsMethods().notificationBySetting?.(msg);
          }
          $message.warn({ content: msg, duration: 0 });
          $console.warn(msg);
        }
      } else {
        window.clearInterval(interval);
        resolve();
      }
    }, 3000);
  });
}

export async function waitForFaceRecognition(): Promise<void> {
  let notified = false;
  await new Promise<void>((resolve) => {
    const interval = window.setInterval(() => {
      const active = hasFaceRecognition();
      if (active) {
        if (!notified) {
          notified = true;
          const msg = '检测到人脸识别，请手动进行识别后脚本才会继续运行。';
          if (buildStudyOptions({}).notifyWhenHasFaceRecognition) {
            settingsMethods().notificationBySetting?.(msg);
          }
          $message.warn({ content: msg, duration: 0 });
          $console.warn(msg);
        }
      } else {
        window.clearInterval(interval);
        resolve();
      }
    }, 3000);
  });
}
