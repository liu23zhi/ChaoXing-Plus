import { registerQuestionImages } from './extension-question-images.js';
import './extension-tab-pause.js';
import { registerOrdinaryQuestionCache } from './ordinary-question-cache.js';
import { registerExtensionSwitchState } from './extension-switch-state.js';
import { registerReceiptDiagnostics } from './extension-diagnostic-receipt.js';
import { registerExtensionRunLog } from './extension-run-log.js';

import { registerAgreement } from './extension-agreement-worker.js';
import { registerDeepThinking } from './extension-deep-thinking-worker.js';
import { registerExamPreviewConfirmation } from './extension-exam-preview.js';
import { registerOnboardingActions } from './extension-onboarding.js';
import * as config from './extension-agreement-config.js';

const { defaultBase, ordinaryNative = false, d04ProviderOrigin = '' } = config;

const authority = registerAgreement(chrome, defaultBase, { ordinaryNative, d04ProviderOrigin });
if (ordinaryNative) {
  registerOrdinaryQuestionCache(chrome);
} else {
  registerReceiptDiagnostics(chrome, authority);
  registerExtensionRunLog(chrome, authority);
  registerExtensionSwitchState(chrome, authority);
  registerExamPreviewConfirmation(chrome);
  registerOnboardingActions(chrome);
}
registerDeepThinking(chrome);
registerQuestionImages(chrome, ordinaryNative);
