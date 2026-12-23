import { start } from './runtime/index.js';
import { browserExtensionRuntime, usesBrowserAgreementGate } from './runtime/agreement-gate.js';
import { reportBrowserExamDiagnostic } from './runtime/browser-exam-diagnostics.js';
import { startBrowserDeepThinking } from './runtime/deep-thinking-guide.js';
import { startBrowserOnboarding } from './runtime/onboarding-guide.js';
import { SearchInfosElement } from './elements/search.infos.js';
import { definedProjects } from './projects/index.js';

async function launch() {
  if (usesBrowserAgreementGate()) {
    const boot = (globalThis as { __CXPLUS_EXTENSION_BOOT__?: Promise<boolean> }).__CXPLUS_EXTENSION_BOOT__;
    const extensionRuntime = browserExtensionRuntime();
    if (!extensionRuntime || !boot) {
      reportBrowserExamDiagnostic({
        event: 'runtime-skipped',
        reason: !extensionRuntime ? 'extension-runtime-unavailable' : 'bootstrap-unavailable'
      });
      return;
    }
    reportBrowserExamDiagnostic({ event: 'runtime-waiting' });
    let stage: 'bootstrap' | 'initialize' = 'bootstrap';
    try {
      if (!(await boot)) {
        reportBrowserExamDiagnostic({ event: 'runtime-skipped', reason: 'bootstrap-declined' });
        return;
      }
      stage = 'initialize';
      await startBrowserOnboarding();
      await startBrowserDeepThinking();
      reportBrowserExamDiagnostic({ event: 'runtime-ready' });
    } catch (error) {
      reportBrowserExamDiagnostic({ event: 'runtime-error', stage });
      throw error;
    }
  } else if (!customElements.get('search-infos')) {
    customElements.define('search-infos', SearchInfosElement);
  }
  await start(definedProjects());
}

// Kept out of the disabled extension path; standalone native builds have no content-script bootstrap.
launch().catch((err) => {
  console.error('[chaoxing-plus] startup failed', err);
});
