import test from 'node:test';
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { copyFile, mkdtemp, readFile, rm } from 'node:fs/promises';
import { existsSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';

const executable = process.env.CX_NATIVE_SILENT_ENTRY_EXE || resolve('windows/native-build/bin/silent-entry-tests.exe');

test('real silent-debug CMD creates no exam-test HWND before or after client-exit, missing client or launch failure', {
  skip: process.platform !== 'win32' || (!process.env.CX_NATIVE_SILENT_ENTRY_EXE && !existsSync(executable)), timeout: 20000
}, async (t) => {
  assert.ok(existsSync(executable), `configured silent-entry fixture is missing: ${executable}`);
  const directory = await mkdtemp(join(tmpdir(), 'cx-silent-entry-'));
  try {
    const launcher = join(directory, 'start-windows-silent-debug.cmd');
    await copyFile(resolve('windows/native-scripts/start-windows-silent-debug.cmd'), launcher);
    await copyFile(executable, join(directory, 'chaoxing_plus.exe'));
    const ticket = Buffer.from(JSON.stringify({ settings: {
      'common.settings.tiku-adapter.baseurl': 'https://fixture.invalid/',
      'common.settings.tiku-adapter.script-activation-token': 'fixture',
      'common.settings.tiku-adapter.script-session-url': 'https://fixture.invalid/api/script-command/fixture/activate',
    } })).toString('base64');
    for (const scenario of ['unsigned', 'busy', 'client-exit', 'no-client', 'launch-failure']) {
      const output = join(directory, `${scenario}.json`);
      // Keep the unsigned denial case on the explicit command path. A bare
      // double-click is now the independent Windows application shortcut.
      const command = `""${launcher}"${scenario === 'unsigned' ? ' --no-disk-write' : ''}"`;
      const result = spawnSync(process.env.ComSpec || 'cmd.exe', ['/d', '/s', '/c', command], {
        cwd: directory, encoding: 'utf8', timeout: 5000, windowsHide: true, windowsVerbatimArguments: true,
        env: { ...process.env, CXPLUS_SCRIPT_BOOTSTRAP_B64: scenario === 'unsigned' ? '' : ticket, CXPLUS_NO_PAUSE: '1', CX_SILENT_ENTRY_RESULT: output, CX_SILENT_ENTRY_SCENARIO: scenario }
      });
      assert.ifError(result.error);
      const logs = await readFile(output + '.log', 'utf8').catch(() => '(no fixture log)');
      assert.equal(result.status, 0, result.stdout + result.stderr + '\n' + logs);
      const observed = JSON.parse(await readFile(output, 'utf8'));
      assert.equal(observed.windowsCreated, 0, `${scenario}: actual native home HWND must never be created: ${JSON.stringify(observed)}`);
      assert.equal(observed.windowShows, 0, `${scenario}: actual native home must never be shown`);
      assert.equal(observed.scans, scenario === 'unsigned' ? 0 : 1, `${scenario}: only one launch flow`);
      assert.equal(observed.unexpectedRequests, 0, `${scenario}: only the test preflight is allowed`);
      assert.equal(observed.preflights, ['unsigned', 'no-client'].includes(scenario) ? 0 : 1, `${scenario}: check once before startup`);
      assert.equal(observed.launches, ['unsigned', 'no-client', 'busy'].includes(scenario) ? 0 : 1, `${scenario}: never retry client startup`);
      if (scenario === 'busy') {
        assert.equal(observed.stopReason, 'script-preflight-failed');
        assert.equal(observed.targetLists, 0, 'a busy script must stop before contacting a client');
      }
      if (scenario === 'client-exit') {
        assert.equal(observed.stopReason, 'client-exit');
        assert.equal(observed.targetLists, 1, 'fixture reaches the real post-endpoint client-exit path');
        assert.match(await readFile(output + '.log', 'utf8'), /\[错误\] \[结束\][^\r\n]*client-exit/u);
      }
      assert.equal(observed.hostExit, 1, `${scenario}: original failed result is preserved`);
      assert.equal(observed.consoleAllocations, 0, `${scenario}: redirected debug launch must not allocate another terminal`);
      t.diagnostic(`${scenario}: ${JSON.stringify(observed)}`);
    }
  } finally {
    await rm(directory, { recursive: true, force: true, maxRetries: 10, retryDelay: 100 });
  }
});
