import { start } from './runtime/index.js';
import { browserExtensionRuntime, usesBrowserAgreementGate } from './runtime/agreement-gate.js';
import { reportBrowserExamDiagnostic, reportPageRuntimeDiagnostic } from './runtime/browser-exam-diagnostics.js';
import { startBrowserDeepThinking } from './runtime/deep-thinking-guide.js';
import { startBrowserOnboarding } from './runtime/onboarding-guide.js';
import { SearchInfosElement } from './elements/search.infos.js';
import { definedProjects } from './projects/index.js';

async function launch() {
  const startedAt = Date.now();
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
      // 先启动项目与面板挂载，再并发触发首次引导/深度思考提示，
      // 避免后台标签页可见性等待或首次引导弹窗阻塞面板加载。
      await start(definedProjects());
      reportBrowserExamDiagnostic({ event: 'runtime-ready', durationMs: Date.now() - startedAt });
      void startBrowserOnboarding()
        .then(() => startBrowserDeepThinking())
        .catch((error) => {
          console.error('[chaoxing-plus] post-start guide failed', error);
        });
      return;
    } catch (error) {
      reportBrowserExamDiagnostic({ event: 'runtime-error', stage, error });
      throw error;
    }
  } else if (!customElements.get('search-infos')) {
    customElements.define('search-infos', SearchInfosElement);
  }
  reportPageRuntimeDiagnostic({ stage: 'bundle-start' });
  try {
    await start(definedProjects());
    reportPageRuntimeDiagnostic({ stage: 'bundle-ready', durationMs: Date.now() - startedAt });
  } catch (error) {
    reportPageRuntimeDiagnostic({ stage: 'bundle-failed', reason: 'initialize', durationMs: Date.now() - startedAt, error });
    throw error;
  }
}

// Kept out of the disabled extension path; standalone native builds have no content-script bootstrap.
launch().catch((err) => {
  console.error('[chaoxing-plus] startup failed', err);
});
