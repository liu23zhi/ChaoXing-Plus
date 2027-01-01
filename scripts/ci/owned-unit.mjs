import { runSuite } from './run-suite.mjs';

// Explicitly name the surfaces that this Node/V8 run can measure: it cannot observe
// Chromium-rendered UI, a Win32 executable or an external client. Keep the existing
// src / diagnostics / share-file thresholds; real browser/Win32 behavior has its own gates.
const measured = [
  'src/extension-diagnostics.js',
  'src/core/utils/request.ts', 'src/core/utils/string.ts', 'src/core/utils/tiku-adapter-error.ts',
  'src/extension-log-core.mjs',
  'windows/share-file/chrome75-syntax.mjs', 'windows/share-file/windows-build-features.mjs',
];
runSuite('source', [
  '--import', './scripts/ci/coverage-register.mjs', '--experimental-test-coverage',
  ...measured.map(file => '--test-coverage-include=' + file),
]);
