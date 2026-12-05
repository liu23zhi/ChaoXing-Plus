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
  result?: {
    finish?: boolean;
  };
};

function detectAnsweredDomState(root: HTMLElement, type: CXManualStateQuestionType) {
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

  // From the first search onward, the result owns the status even if the DOM still has an answer.
  if (result?.searching || result?.requested || result?.retrying) {
    return false;
  }

  return previousManual || detectAnsweredDomState(root, type);
}
