import { getChapterSubmissionConfirmation } from './cx-chapter-dialog.js';

type LateSubmissionOptions = {
  isAllowed: () => boolean;
  isCurrent: () => boolean;
  isComplete: () => boolean;
  reserve: () => boolean;
  wait: (ms: number) => Promise<void>;
};

const pollIntervalMs = 200;
const pollLimit = 25;
const dialogSelectors = [
  '#workpop', '#confirmSubWin', '#submitConfirmPop', '[role="dialog"]',
  '[role="alertdialog"]', '[aria-modal="true"]', '.swal2-popup', '.layui-layer', '.ui-dialog', '.el-dialog', '.ant-modal'
].join(',');
const jobFieldSelector = 'input[name="jobid"], input[name="jobId"], input#jobid';

function jobForm(doc: Document, jobId: string): HTMLFormElement | undefined {
  const fields = doc.querySelectorAll<HTMLInputElement>(jobFieldSelector);
  if (fields.length !== 1 || fields[0].value !== jobId) return undefined;
  return fields[0].form ?? undefined;
}

function isVisible(element: HTMLElement): boolean {
  const view = element.ownerDocument.defaultView;
  if (!view || !element.isConnected || element.getClientRects().length === 0) return false;
  for (let node: HTMLElement | null = element; node; node = node.parentElement) {
    const style = view.getComputedStyle(node);
    if (node.hidden || style.display === 'none' || style.visibility !== 'visible' || Number(style.opacity) === 0) return false;
  }
  return true;
}

function isExposed(element: HTMLElement): boolean {
  let target = element;
  const firstRect = target.getBoundingClientRect();
  let x = firstRect.left + firstRect.width / 2;
  let y = firstRect.top + firstRect.height / 2;
  // Hit-test each enclosing same-origin viewport rather than treating CSS
  // presence as proof that a human can actually reach the control.
  for (let depth = 0; depth < 16; depth++) {
    if (!isVisible(target) || target.closest(':disabled,[disabled],[inert],[aria-hidden="true"],[aria-disabled="true"],.disabled,.btn-disabled')) {
      return false;
    }
    const doc = target.ownerDocument;
    const view = doc.defaultView;
    const hit = doc.elementFromPoint(x, y);
    if (!view || !hit || !target.contains(hit)) return false;
    if (view.parent === view) return true;
    const frame = view.frameElement as HTMLElement | null;
    if (!frame) return false;
    const rect = frame.getBoundingClientRect();
    const frameView = frame.ownerDocument.defaultView;
    if (!frameView || Math.abs(rect.width - frame.offsetWidth) > 1 || Math.abs(rect.height - frame.offsetHeight) > 1) return false;
    const frameStyle = frameView.getComputedStyle(frame);
    if ([frameStyle.paddingTop, frameStyle.paddingRight, frameStyle.paddingBottom, frameStyle.paddingLeft]
      .some(value => parseFloat(value) !== 0)) return false;
    for (let parent: HTMLElement | null = frame; parent; parent = parent.parentElement) {
      const style = frameView.getComputedStyle(parent);
      if ([style.transform, style.perspective, style.getPropertyValue('translate'), style.getPropertyValue('rotate'), style.getPropertyValue('scale')]
        .some(value => value && value !== 'none')) return false;
    }
    x += rect.left + frame.clientLeft;
    y += rect.top + frame.clientTop;
    target = frame;
  }
  return false;
}

function visibleDialogs(doc: Document) {
  return Array.from(doc.querySelectorAll<HTMLElement>(dialogSelectors)).filter(isVisible);
}

function submissionControl(doc: Document, form: HTMLFormElement): HTMLElement | undefined {
  const view = doc.defaultView;
  if (!view) return undefined;
  const candidates = Array.from(
    doc.querySelectorAll<HTMLElement>('button, input[type="submit"], input[type="button"], a[onclick]')
  ).filter((control) => {
    const label = (control instanceof view.HTMLInputElement ? control.value : control.innerText).replace(/\s+/gu, '');
    if (!/^(提交|提交作业|提交答案|提交测验)$/u.test(label) || control.closest(dialogSelectors)) return false;
    if (control.tagName === 'A') {
      // Only a work-form anchor with the normal submission action is supported.
      // The handler is never invoked directly.
      const action = control.getAttribute('onclick')?.trim();
      const href = control.getAttribute('href')?.trim().toLowerCase() ?? '';
      return form.contains(control) && ['', '#', 'javascript:;'].includes(href) &&
        !!action && /^(?:return\s+)?btnBlueSubmit\s*\(\s*\)\s*;?$/u.test(action);
    }
    return (control as HTMLButtonElement | HTMLInputElement).form === form;
  }).filter(isExposed);
  return candidates.length === 1 ? candidates[0] : undefined;
}

function clickVisibleControl(control: HTMLElement): boolean {
  const view = control.ownerDocument.defaultView;
  if (!view || !isExposed(control)) return false;
  view.HTMLElement.prototype.click.call(control);
  return true;
}

export async function attemptVisibleLateSubmission(doc: Document, jobId: string, options: LateSubmissionOptions): Promise<boolean> {
  try {
    const form = jobId && jobForm(doc, jobId);
    const isCurrent = () => !!form && doc.defaultView?.document === doc && jobForm(doc, jobId) === form && options.isCurrent();
    if (!form || !isCurrent()) return false;
    if (options.isComplete()) return true;
    if (!options.isAllowed() || visibleDialogs(doc).length) return false;

    const control = submissionControl(doc, form);
    if (!control || !options.reserve()) return false;
    const opensConfirmation = control.tagName === 'A' || (control as HTMLButtonElement | HTMLInputElement).type === 'button';
    if (!isCurrent() || options.isComplete() || !options.isAllowed() || visibleDialogs(doc).length
      || submissionControl(doc, form) !== control || !clickVisibleControl(control)) return false;

    for (let poll = 0; poll < pollLimit; poll++) {
      await options.wait(pollIntervalMs);
      if (!isCurrent()) return false;
      if (options.isComplete()) return true;
      if (!options.isAllowed()) return false;
      const confirmation = getChapterSubmissionConfirmation(doc);
      if (!confirmation) continue;

      // A native submit control may already have submitted the form. Only a
      // non-submitting opener and its new, same-job confirmation may proceed.
      if (!opensConfirmation ||
        visibleDialogs(doc).some(dialog => !dialog.contains(confirmation.popup) && !confirmation.popup.contains(dialog))
        || !clickVisibleControl(confirmation.submit)) return false;
      for (let completionPoll = 0; completionPoll < pollLimit; completionPoll++) {
        await options.wait(pollIntervalMs);
        if (!isCurrent()) return false;
        if (options.isComplete()) return true;
      }
      return false;
    }
    return false;
  } catch {
    // Detached/restricted documents or an unavailable callback remain unconfirmed.
    return false;
  }
}
