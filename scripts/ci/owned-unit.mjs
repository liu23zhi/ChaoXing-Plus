// Explicit first-party tests: adding a new test that controls an external program must
// never opt it into hosted CI merely by matching a wildcard.
import {spawnSync} from 'node:child_process';
const files = [
  'answer-judgement-synonyms', 'answer-text-matching', 'check-coverage', 'coverage-ts-scope',
  'question-resolver', 'tiku-adapter-config',
  'device-identity', 'device-identity-conflict', 'device-identity-headers', 'device-quota', 'extension-agreement', 'extension-agreement-gate-wiring', 'extension-agreement-content-refresh', 'extension-agreement-device-init', 'extension-agreement-trust', 'extension-deep-thinking', 'extension-onboarding', 'd04-build-origin', 'extension-d04-admission', 'extension-diagnostic-status', 'extension-switch-state', 'd04-native-transport', 'diagnostic-outbox', 'extension-diagnostic-receipt',
  'cx-incident-announcement', 'extension-diagnostics', 'extension-exam-preview', 'ime-spoofing-freeze', 'manifest-permissions', 'motion-preference', 'ordinary-device-admission-request', 'ordinary-native-activation', 'ordinary-native-authority', 'ordinary-question-cache', 'cx-cache-mode',
  'panel-glass-dry', 'panel-runtime', 'pink-panel-ui', 'panel-status-tab', 'panel-status-visibility', 'panel-ui-contrast', 'panel-visibility',
  'runtime-request-error-classification', 'runtime-request-retry', 'runtime-store',
  'status-panel', 'status-panel-http', 'test-temp-directories',
  'tiku-adapter-error-classification', 'tiku-adapter-errors', 'tiku-adapter-health', 'tiku-adapter-quota',
  'tiku-config-section', 'windows-bootstrap', 'windows-wsl-assets',
].map(name => 'scripts/' + name + '.test.mjs');
files.push('scripts/ci/shared-syntax-contract.test.mjs');
// Explicitly name the surfaces that this Node/V8 run can measure: it cannot observe
// Chromium-rendered UI, a Win32 executable or an external client. Keep the existing
// src / diagnostics / share-file thresholds; real browser/Win32 behavior has its own gates.
const measured = [
  'src/extension-diagnostics.js',
  'src/core/utils/request.ts', 'src/core/utils/string.ts', 'src/core/utils/tiku-adapter-error.ts',
  'src/extension-log-core.mjs',
  'windows/share-file/chrome75-syntax.mjs',
];
const result = spawnSync(process.execPath, [
  '--import', './scripts/ci/coverage-register.mjs', '--test', '--test-reporter=tap',
  '--test-concurrency=2', '--test-timeout=120000', '--experimental-test-coverage',
  ...measured.map(file => '--test-coverage-include=' + file), ...files,
], {stdio: 'inherit'});
if (result.error) throw result.error;
process.exitCode = result.status ?? 1;
