export type CXManualStateQuestionType =
  | 'single'
  | 'multiple'
  | 'judgement'
  | 'completion'
  | 'line'
  | 'fill'
  | 'reader'
  | undefined;

export type CXManualStateResult = {
  searching?: boolean;
  requested?: boolean;
  retrying?: boolean;
  resolved?: boolean;
  finish?: boolean;
  manual?: boolean;
  error?: string;
  result?: {
    finish?: boolean;
  };
};

const manualEditedRoots = new WeakSet<HTMLElement>();

export function markManualEditedRoot(root: HTMLElement | undefined | null) {
  if (root) {
    manualEditedRoots.add(root);
  }
}

export function clearManualEditedRoot(root: HTMLElement | undefined | null) {
  if (root) {
    manualEditedRoots.delete(root);
  }
}

export function clearManualEditedRoots(roots: Iterable<HTMLElement>) {
  for (const root of roots) {
    if (root) {
      manualEditedRoots.delete(root);
    }
  }
}

export function detectAnsweredDomState(root: HTMLElement, type: CXManualStateQuestionType) {
  if (type === 'single' || type === 'multiple' || type === 'judgement') {
    return (
      Array.from(root.querySelectorAll<HTMLInputElement>('input[type="radio"], input[type="checkbox"], label input'))
        .some((input) => input.checked) ||
      root.querySelector('[aria-checked="true"]') !== null ||
      root.querySelector('.check_answer, .check_answer_dx') !== null
    );
  }

  if (type === 'completion' || type === 'fill' || type === 'reader') {
    return (
      Array.from(root.querySelectorAll('textarea')).some((input) => (input as HTMLTextAreaElement).value.trim()) ||
      Array.from(root.querySelectorAll('iframe')).some((frame) => frame.contentDocument?.body?.innerText?.trim()) ||
      Array.from(root.querySelectorAll('.filling_answer, .reading_answer')).some((el) => el.textContent?.trim())
    );
  }

  if (type === 'line') {
    return root.querySelector('.line_answer_ct .selectBox [class*="active"]') !== null;
  }

  return false;
}

export function resolveManualAnswerState(options: {
  root: HTMLElement;
  type: CXManualStateQuestionType;
  previousManual?: boolean;
  result?: CXManualStateResult;
}) {
  const { root, type, previousManual = false, result } = options;

  // Starting a search or retry transfers ownership back to the automatic pipeline.
  if (result?.searching || result?.retrying) {
    manualEditedRoots.delete(root);
    return false;
  }

  // From the first search onward, the result owns the status unless the user
  // explicitly edited the question DOM after that search completed.
  if (result?.requested) {
    if (manualEditedRoots.has(root)) {
      if (detectAnsweredDomState(root, type)) {
        return true;
      }
      manualEditedRoots.delete(root);
    }
    return false;
  }

  return previousManual || detectAnsweredDomState(root, type);
}

export function observeManualAnswerChanges(options: {
  targets: Array<{ root: HTMLElement; index: number; type: CXManualStateQuestionType }>;
  getResult: (index: number) => CXManualStateResult | undefined;
  onSync: (index: number, patch: Partial<CXManualStateResult>) => void;
}): () => void {
  const cleanups: Array<() => void> = [];
  const pendingTimers = new Set<ReturnType<typeof setTimeout>>();
  let disposed = false;

  const scheduleSync = (root: HTMLElement, index: number, type: CXManualStateQuestionType) => {
    if (disposed) return;
    const timer = setTimeout(() => {
      pendingTimers.delete(timer);
      if (disposed) return;
      const current = options.getResult(index);
      if (!current || current.searching || current.retrying) return;
      const answered = detectAnsweredDomState(root, type);
      if (answered) {
        manualEditedRoots.add(root);
        const patch: Partial<CXManualStateResult> = current.requested
          ? { manual: true, finish: true, resolved: true, error: undefined }
          : { manual: true };
        if (
          current.manual !== patch.manual ||
          (patch.finish !== undefined && current.finish !== patch.finish) ||
          (patch.resolved !== undefined && current.resolved !== patch.resolved) ||
          (current.requested && current.error !== undefined)
        ) {
          options.onSync(index, patch);
        }
      } else {
        manualEditedRoots.delete(root);
        if (current.manual || current.finish) {
          options.onSync(index, {
            manual: false,
            finish: false
          });
        }
      }
    }, 0);
    pendingTimers.add(timer);
  };

  for (const { root, index, type } of options.targets) {
    if (!root || typeof root.addEventListener !== 'function') continue;
    const onTrustedInteraction = (event: Event) => {
      if (!event?.isTrusted) return;
      scheduleSync(root, index, type);
    };
    const eventNames = ['click', 'change', 'input'] as const;
    for (const eventName of eventNames) {
      root.addEventListener(eventName, onTrustedInteraction, false);
    }
    cleanups.push(() => {
      for (const eventName of eventNames) {
        root.removeEventListener(eventName, onTrustedInteraction, false);
      }
    });

    if (typeof root.querySelectorAll === 'function') {
      for (const frame of Array.from(root.querySelectorAll('iframe'))) {
        try {
          const frameBody = (frame as HTMLIFrameElement).contentDocument?.body;
          if (!frameBody || typeof frameBody.addEventListener !== 'function') continue;
          const frameEvents = ['input', 'keyup', 'paste', 'cut'] as const;
          for (const eventName of frameEvents) {
            frameBody.addEventListener(eventName, onTrustedInteraction, false);
          }
          cleanups.push(() => {
            for (const eventName of frameEvents) {
              frameBody.removeEventListener(eventName, onTrustedInteraction, false);
            }
          });
        } catch {
          // Ignore cross-origin iframes.
        }
      }
    }
  }

  return () => {
    disposed = true;
    for (const timer of pendingTimers) {
      clearTimeout(timer);
    }
    pendingTimers.clear();
    for (const cleanup of cleanups) {
      try {
        cleanup();
      } catch {
        // Ignore teardown errors on detached documents.
      }
    }
    cleanups.length = 0;
  };
}
