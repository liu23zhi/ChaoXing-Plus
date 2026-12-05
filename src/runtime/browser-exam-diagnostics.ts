type BrowserExamEvent =
  | { event: 'runtime-waiting' | 'runtime-ready' }
  | { event: 'runtime-skipped'; reason: 'extension-runtime-unavailable' | 'bootstrap-unavailable' | 'bootstrap-declined' }
  | { event: 'runtime-error'; stage: 'bootstrap' | 'initialize' }
  | { event: 'entry-skipped'; reason: 'unsupported-browser-mode'; entry: 'answering' | 'preview' };

function classifyExamPage(path: string) {
  if (/^\/(?:exam-ans\/|mooc-ans\/)?exam\/test\/reVersionTestStartNew$/i.test(path)) return 'answering';
  if (/^\/mooc2\/exam\/preview/i.test(path)) return 'preview';
  if (/(?:^|\/)(?:exam-ans|examcode)(?:\/|$)|^\/(?:mooc-ans\/|mooc2\/)?exam(?:\/|$)/i.test(path)) return 'other';
  return undefined;
}

export function reportBrowserExamDiagnostic(detail: BrowserExamEvent): void {
  const entry = classifyExamPage(location.pathname);
  if (!entry) return;
  const record = {
    mode: 'browser-extension',
    frame: window === window.top ? 'top' : 'iframe',
    entry,
    ...detail
  };
  const level = detail.event === 'runtime-error' || detail.event.endsWith('-skipped') ? 'warn' : 'info';
  console[level](`[chaoxing-plus][exam] ${JSON.stringify(record)}`);
}
