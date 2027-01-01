import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import ts from '@typescript/typescript6';

async function loadDiagnosticsModule() {
  const sanitizerSource = await readFile('src/runtime/js-error-sanitizer.ts', 'utf8');
  const diagnosticsSource = await readFile('src/runtime/browser-exam-diagnostics.ts', 'utf8');

  const transpile = (code) => ts.transpileModule(code, {
    compilerOptions: { target: ts.ScriptTarget.ES2020, module: ts.ModuleKind.CommonJS }
  }).outputText;

  const loadCjs = (code, deps) => {
    const mod = { exports: {} };
    const fn = new Function('require', 'module', 'exports', code);
    fn((id) => {
      if (Object.hasOwn(deps, id)) return deps[id];
      throw new Error(`Unexpected require: ${id}`);
    }, mod, mod.exports);
    return mod.exports;
  };

  const sanitizer = loadCjs(transpile(sanitizerSource), {});
  const examPreview = {
    isBrowserExamAnsweringPath: () => false,
    isBrowserExamPreviewPath: () => false
  };
  const diagnostics = loadCjs(transpile(diagnosticsSource), {
    '../extension-exam-preview.js': examPreview,
    './js-error-sanitizer.js': sanitizer
  });
  return diagnostics;
}

test('browser-exam-diagnostics: normal mode sanitizes errors/stacks and drops rawDetail, debug mode uploads full raw details', async () => {
  const diagnostics = await loadDiagnosticsModule();
  const events = [];
  const prevWindow = globalThis.window;
  const prevHost = globalThis.__CX_WIN_HOST__;
  const prevDebugFlag = globalThis.__CX_WIN_DEBUG_MODE__;

  try {
    const fakeWindow = { location: { href: 'https://mooc1.chaoxing.com/exam-ans/test?courseId=42&secret=1' } };
    fakeWindow.top = fakeWindow;
    globalThis.window = fakeWindow;

    const mixedError = new Error('raw-secret-error-message-123');
    mixedError.name = 'CustomDomainError';
    mixedError.stack = [
      'CustomDomainError: raw-secret-error-message-123',
      '    at handler (chaoxing-plus.windows.js:120:15)',
      '    at vendorCrash (https://cdn.thirdparty.test/sdk.js:88:9)',
      '    at boot (windows-bootstrap.js:14:2)'
    ].join('\n');

    // 1. Normal mode: strict whitelist + redaction, no rawDetail / message / third-party frames.
    delete globalThis.__CX_WIN_DEBUG_MODE__;
    globalThis.__CX_WIN_HOST__ = {
      send: (kind, detail) => events.push({ kind, detail }),
      isDebugMode: () => false,
      getConfig: () => ({})
    };
    assert.equal(diagnostics.isWinHostDebugMode(), false);
    diagnostics.reportPageRuntimeDiagnostic({
      stage: 'bundle-failed',
      reason: 'invalid reason with spaces & details!',
      durationMs: 25,
      error: mixedError
    });
    diagnostics.reportSearchDiagnostic({
      kind: 'search',
      status: 'error',
      reason: 'http-error',
      durationMs: 310,
      count: 0,
      rawDetail: '{"status":502,"body":"upstream html trace"}'
    });

    assert.equal(events.length, 2);
    assert.equal(events[0].kind, 'page-runtime');
    assert.equal(events[0].detail.errorType, 'UnknownError');
    assert.equal(events[0].detail.reason, '');
    assert.equal('message' in events[0].detail, false);
    assert.equal('href' in events[0].detail, false);
    assert.equal(events[0].detail.stack, 'handler@chaoxing-plus.windows.js:120:15 <- boot@windows-bootstrap.js:14:2');
    assert.equal(JSON.stringify(events[0]).includes('raw-secret-error-message-123'), false);
    assert.equal(JSON.stringify(events[0]).includes('cdn.thirdparty.test'), false);
    assert.equal(events[1].kind, 'search-status');
    assert.equal('rawDetail' in events[1].detail, false);

    // 2. Debug mode: bypasses whitelist/sanitization and forwards all raw details.
    events.length = 0;
    globalThis.__CX_WIN_DEBUG_MODE__ = true;
    globalThis.__CX_WIN_HOST__ = {
      send: (kind, detail) => events.push({ kind, detail }),
      isDebugMode: () => true,
      getConfig: () => ({})
    };
    assert.equal(diagnostics.isWinHostDebugMode(), true);
    diagnostics.reportPageRuntimeDiagnostic({
      stage: 'bundle-failed',
      reason: 'invalid reason with spaces & details!',
      durationMs: 25,
      error: mixedError
    });
    diagnostics.reportSearchDiagnostic({
      kind: 'search',
      status: 'error',
      reason: 'http-error',
      durationMs: 310,
      count: 0,
      rawDetail: '{"status":502,"body":"upstream html trace"}'
    });

    assert.equal(events.length, 2);
    assert.equal(events[0].kind, 'page-runtime');
    assert.equal(events[0].detail.errorType, 'CustomDomainError');
    assert.equal(events[0].detail.reason, 'invalid reason with spaces & details!');
    assert.equal(events[0].detail.message, 'raw-secret-error-message-123');
    assert.equal(events[0].detail.stack, mixedError.stack);
    assert.equal(events[0].detail.href, fakeWindow.location.href);
    assert.equal(events[1].kind, 'search-status');
    assert.equal(events[1].detail.rawDetail, '{"status":502,"body":"upstream html trace"}');
  } finally {
    if (prevWindow === undefined) delete globalThis.window;
    else globalThis.window = prevWindow;
    if (prevHost === undefined) delete globalThis.__CX_WIN_HOST__;
    else globalThis.__CX_WIN_HOST__ = prevHost;
    if (prevDebugFlag === undefined) delete globalThis.__CX_WIN_DEBUG_MODE__;
    else globalThis.__CX_WIN_DEBUG_MODE__ = prevDebugFlag;
  }
});

test('native C host debugMode contracts: full console, full exception/stack, Log.enable, and policy bypass', async () => {
  const [hostC, hostConfig, hostSession, adapterC, crashUtil] = await Promise.all([
    readFile('windows/native-source/host.c', 'utf8'),
    readFile('windows/native-source/host-config.inc', 'utf8'),
    readFile('windows/native-source/host-session.inc', 'utf8'),
    readFile('windows/native-source/adapter-account.c', 'utf8'),
    readFile('windows/native-source/crash-log-util.h', 'utf8')
  ]);

  assert.match(hostC, /static BOOL h_debug_mode;/);
  assert.match(hostC, /h_debug_mode = options->debugMode;/);
  assert.match(hostC, /cx_adapter_set_script_debug_mode\(options->debugMode\);/);
  assert.match(hostC, /;window\.__CX_WIN_DEBUG_MODE__=true/);
  assert.match(hostC, /h_audit_debug_multiline/);
  assert.match(hostC, /h_extract_cdp_full_stack/);
  assert.match(hostC, /h_format_cdp_console_args/);
  assert.match(hostC, /Log\.entryAdded/);
  assert.match(hostConfig, /;window\.__CX_WIN_DEBUG_MODE__=true/);
  assert.match(hostSession, /if \(options->debugMode\)[\s\S]{0,220}"Log\.enable"/);
  assert.match(adapterC, /cx_adapter_script_debug_mode\(\)/);
  assert.match(adapterC, /if \(inProgress && !cx_adapter_script_debug_mode\(\)\)/);
  assert.match(crashUtil, /cx_log_wide_to_utf8_raw/);
});
