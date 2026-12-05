export type DeferredChapterTask = {
  tabKey: string;
  jobId: string;
  attempts: number;
  state: 'deferred' | 'complete' | 'abandoned';
  terminalExpired: boolean;
  lateSubmission?: 'pending' | 'attempted' | 'unavailable';
  missingVisits: number;
  pauseReason?: 'saved' | 'disabled' | 'not-ready' | 'manual';
};

export type ChapterDeferredState = {
  scope: string;
  phase: 'scan' | 'retry' | 'settled';
  inspectedTabs: string[];
  tabOrder?: string[];
  tasks: Record<string, DeferredChapterTask>;
};

function taskKey(tabKey: string, jobId: string) {
  return JSON.stringify([tabKey, jobId]);
}

function nonNegativeInteger(value: unknown) {
  const number = Number(value);
  return Number.isFinite(number) ? Math.max(0, Math.floor(number)) : 0;
}

export function createChapterDeferredState(scope: string): ChapterDeferredState {
  return { scope, phase: 'scan', inspectedTabs: [], tasks: {} };
}

export function readChapterDeferredState(value: unknown, scope: string): ChapterDeferredState {
  if (typeof value === 'string') {
    try {
      value = JSON.parse(value);
    } catch {
      return createChapterDeferredState(scope);
    }
  }
  const state = createChapterDeferredState(scope);
  if (!value || typeof value !== 'object') return state;
  const record = value as Record<string, unknown>;
  if (record.scope !== scope) return state;
  if (record.phase === 'retry' || record.phase === 'settled') state.phase = record.phase;
  if (Array.isArray(record.inspectedTabs)) {
    state.inspectedTabs = [...new Set(record.inspectedTabs.filter((tab): tab is string => typeof tab === 'string' && tab.length > 0))];
  }
  if (Array.isArray(record.tabOrder)) {
    state.tabOrder = [...new Set(record.tabOrder.filter((tab): tab is string => typeof tab === 'string' && tab.length > 0))];
  }
  if (!record.tasks || typeof record.tasks !== 'object' || Array.isArray(record.tasks)) return state;
  for (const item of Object.values(record.tasks)) {
    if (!item || typeof item !== 'object') continue;
    const task = item as Record<string, unknown>;
    if (typeof task.tabKey !== 'string' || !task.tabKey || typeof task.jobId !== 'string' || !task.jobId) continue;
    const terminalExpired = task.terminalExpired === true;
    const lateSubmission = task.lateSubmission;
    const normalized: DeferredChapterTask = {
      tabKey: task.tabKey,
      jobId: task.jobId,
      attempts: nonNegativeInteger(task.attempts),
      state: terminalExpired ? 'abandoned' : task.state === 'complete' ? 'complete'
        : lateSubmission === 'attempted' || lateSubmission === 'unavailable' || task.state === 'abandoned' ? 'abandoned' : 'deferred',
      terminalExpired,
      missingVisits: nonNegativeInteger(task.missingVisits)
    };
    if (lateSubmission === 'attempted' || lateSubmission === 'unavailable' || (!terminalExpired && lateSubmission === 'pending')) {
      normalized.lateSubmission = lateSubmission;
    }
    if (!terminalExpired && (task.pauseReason === 'saved' || task.pauseReason === 'disabled' || task.pauseReason === 'not-ready' || task.pauseReason === 'manual')) {
      normalized.pauseReason = task.pauseReason;
    }
    state.tasks[taskKey(task.tabKey, task.jobId)] = normalized;
  }
  return state;
}

export function recordChapterDeferral(state: ChapterDeferredState, tabKey: string, jobId: string): DeferredChapterTask {
  const key = taskKey(tabKey, jobId);
  const existing = state.tasks[key];
  if (existing) return existing;
  const task: DeferredChapterTask = {
    tabKey, jobId, attempts: 0, state: 'deferred', terminalExpired: false, missingVisits: 0
  };
  state.tasks[key] = task;
  state.phase = 'scan';
  return task;
}

// Only callers with positive deadline evidence should use this. It records a
// target for a final reminder, not a queued submission, and consumes no attempt.
export function recordExpiredChapterTask(state: ChapterDeferredState, tabKey: string, jobId: string): DeferredChapterTask {
  const task = recordChapterDeferral(state, tabKey, jobId);
  if (task.state === 'complete') return task;
  task.terminalExpired = true;
  task.state = 'abandoned';
  if (task.lateSubmission === 'pending') delete task.lateSubmission;
  delete task.pauseReason;
  return task;
}

// Record only when the native page explicitly allows late submission. An
// observed terminal refusal or prior attempt cannot be reset by later scans.
export function recordLateChapterTask(state: ChapterDeferredState, tabKey: string, jobId: string): DeferredChapterTask {
  const task = recordChapterDeferral(state, tabKey, jobId);
  if (task.terminalExpired || task.state === 'complete' || task.lateSubmission) return task;
  task.lateSubmission = 'pending';
  task.state = 'deferred';
  return task;
}

// Save the reservation before opening the native submission flow. A work-frame
// reload, a timeout or an ambiguous response must not schedule a duplicate.
export function reserveLateChapterSubmission(state: ChapterDeferredState, tabKey: string, jobId: string): boolean {
  const task = state.tasks[taskKey(tabKey, jobId)];
  if (!task || task.state !== 'deferred' || task.terminalExpired || task.pauseReason || task.lateSubmission !== 'pending') return false;
  task.lateSubmission = 'attempted';
  task.state = 'abandoned';
  return true;
}

// Without a usable native control, retain the task for the final reminder
// without misrepresenting it as a submission attempt.
export function markLateChapterSubmissionUnavailable(state: ChapterDeferredState, tabKey: string, jobId: string): boolean {
  const task = state.tasks[taskKey(tabKey, jobId)];
  if (!task || task.state !== 'deferred' || task.terminalExpired || task.lateSubmission !== 'pending') return false;
  task.lateSubmission = 'unavailable';
  task.state = 'abandoned';
  return true;
}

export function markLateChapterSubmissionResult(
  state: ChapterDeferredState, tabKey: string, jobId: string, confirmed: boolean
): void {
  const task = state.tasks[taskKey(tabKey, jobId)];
  if (confirmed && task?.lateSubmission === 'attempted' && !task.terminalExpired) {
    task.state = 'complete';
    task.missingVisits = 0;
  }
}

export function markChapterTabInspected(state: ChapterDeferredState, tabKey: string): void {
  if (!state.inspectedTabs.includes(tabKey)) state.inspectedTabs.push(tabKey);
}

export function getNextUninspectedChapterTab(state: ChapterDeferredState, tabKeys: readonly string[], currentTabKey?: string): string | undefined {
  if (currentTabKey !== undefined && !tabKeys.includes(currentTabKey)) return undefined;
  const start = currentTabKey === undefined ? 0 : tabKeys.indexOf(currentTabKey) + 1;
  return tabKeys.slice(start).find((tabKey) => !state.inspectedTabs.includes(tabKey));
}

export function chooseNextDeferredChapterTask(
  state: ChapterDeferredState,
  tabKeys: readonly string[],
  maxAttempts: number
): DeferredChapterTask | undefined {
  if (getNextUninspectedChapterTab(state, tabKeys) !== undefined) {
    state.phase = 'scan';
    return undefined;
  }
  const limit = nonNegativeInteger(maxAttempts);
  const tasks = Object.values(state.tasks);
  for (const task of tasks) {
    if (task.state === 'deferred' && !task.lateSubmission && (task.terminalExpired || task.attempts >= limit)) task.state = 'abandoned';
  }
  const ordinary = tasks.filter((task) => task.state === 'deferred' && !task.lateSubmission);
  const pending = ordinary.filter((task) => !task.pauseReason);
  // Keep discovery order inside each tab and use the current page's tab order.
  const next = tabKeys.map((tabKey) => pending.find((task) => task.tabKey === tabKey)).find(Boolean) ?? pending[0];
  state.phase = ordinary.length ? 'retry' : 'settled';
  return next;
}

export function markDeferredChapterAttempt(
  state: ChapterDeferredState,
  tabKey: string,
  jobId: string,
  maxAttempts: number
): boolean {
  const task = state.tasks[taskKey(tabKey, jobId)];
  if (!task || task.state !== 'deferred' || task.lateSubmission || task.pauseReason) return false;
  if (task.terminalExpired || task.attempts >= nonNegativeInteger(maxAttempts)) {
    task.state = 'abandoned';
    return false;
  }
  task.attempts += 1;
  task.missingVisits = 0;
  return true;
}

export function markDeferredChapterResult(
  state: ChapterDeferredState,
  tabKey: string,
  jobId: string,
  result: { finished?: boolean; terminalExpired?: boolean; manual?: boolean; disposition?: string },
  maxAttempts: number
): void {
  const task = state.tasks[taskKey(tabKey, jobId)];
  if (!task || task.state !== 'deferred' || task.lateSubmission) return;
  if (result.terminalExpired) {
    recordExpiredChapterTask(state, tabKey, jobId);
  } else if (result.manual || ['saved', 'manual', 'disabled', 'not-ready'].includes(result.disposition || '')) {
    // Pair this result with a successful attempt reservation before opening the worker.
    task.attempts = Math.max(0, task.attempts - 1);
    task.pauseReason = result.manual ? 'manual' : result.disposition as DeferredChapterTask['pauseReason'];
  } else if (result.finished) {
    task.state = 'complete';
    task.missingVisits = 0;
  } else if (task.attempts >= nonNegativeInteger(maxAttempts)) {
    task.state = 'abandoned';
  }
}

export function markDeferredChapterMissing(
  state: ChapterDeferredState,
  tabKey: string,
  jobId: string,
  maxMissingVisits: number
): boolean {
  const task = state.tasks[taskKey(tabKey, jobId)];
  if (!task || task.lateSubmission) return false;
  if (task.state !== 'deferred') return task.state === 'abandoned';
  task.missingVisits += 1;
  if (task.missingVisits >= nonNegativeInteger(maxMissingVisits)) task.state = 'abandoned';
  return task.state === 'abandoned';
}
