import { EXAM_PREVIEW_CONFIRMATION_KIND } from '../extension-exam-preview.js';
import { browserExtensionRuntime } from './agreement-gate.js';

export async function requestExamPreviewConfirmation(operation: 'remember' | 'consume' | 'discard'): Promise<boolean> {
  try {
    const result = await browserExtensionRuntime()?.sendMessage?.({ kind: EXAM_PREVIEW_CONFIRMATION_KIND, operation });
    return result?.allowed === true;
  } catch {
    return false;
  }
}
