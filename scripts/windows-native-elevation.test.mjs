import test from 'node:test';
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { mkdtemp, readdir, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';

const executable = process.env.CX_NATIVE_HOST_EXE;

test('compiled native host advertises standard UAC and documents the opt-out', {
  skip: !executable
}, () => {
  const invoke = (...args) => spawnSync(executable, args, {
    encoding: 'utf8', timeout: 10_000, windowsHide: true
  });
  const capabilities = invoke('--capabilities');
  assert.equal(capabilities.status, 0, capabilities.stdout + capabilities.stderr);
  assert.equal(JSON.parse(capabilities.stdout).standardUac, true);
  assert.equal(JSON.parse(capabilities.stdout).elevateOnStart, true);
  const help = invoke('--help');
  assert.equal(help.status, 0, help.stdout + help.stderr);
  assert.match(help.stdout, /--no-elevate/);
  assert.match(help.stdout, /--elevate-on-start/);
});

test('compiled UAC tests exercise quoting, token checks and shell handoff without requesting real UAC', {
  skip: !process.env.CX_NATIVE_ELEVATION_EXE
}, async () => {
  const directory = await mkdtemp(join(tmpdir(), 'cx-native-uac-中文 空格-'));
  try {
    const result = spawnSync(process.env.CX_NATIVE_ELEVATION_EXE, [], {
      cwd: directory, encoding: 'utf8', timeout: 10_000, windowsHide: true
    });
    assert.equal(result.status, 0, result.stdout + result.stderr);
    assert.match(result.stdout, /NATIVE ELEVATION TESTS PASS/);
    assert.match(result.stdout, /early restart argv roundtrip preserves every argument without an elevated-client marker/);
    assert.match(result.stdout, /early runas hands off without preselecting a client/);
    assert.match(result.stdout, /UAC command line carries pipe address and normalized aux-device-sn, never the activation ticket/);
    assert.match(result.stdout, /invalid placeholder aux SN is never forwarded across UAC/);
    assert.match(result.stdout, /fragmented multi-buffer bootstrap without an environment or disk file/);
    assert.deepEqual(await readdir(directory), [], 'shell test must not write files');
  } finally {
    await rm(directory, { recursive: true, force: true });
  }
});

test('native internal resume cannot be used for read-only actions or without its restart marker', {
  skip: !executable
}, () => {
  for (const args of [
    ['--self-check'], ['--version'], ['--help'], ['--capabilities'], ['--print-effective-config'],
    ['--list-clients'], ['--attach', '38100'], [],
    ['--elevated', '--self-check'], ['--elevated', '--help'],
    ['--elevated', '--capabilities'], ['--elevated', '--print-effective-config'],
    ['--elevated', '--list-clients'], ['--elevated', '--attach', '38100']
  ]) {
    const result = spawnSync(executable, [
      ...args, '--elevated-client', 'C:\\fixture\\CXExam.exe', '--no-disk-write'
    ], { encoding: 'utf8', timeout: 10_000, windowsHide: true });
    assert.equal(result.status, 2, result.stdout + result.stderr);
    assert.match(result.stdout, /internal elevated client requires/);
  }
});

test('compiled host transfers a 740 launch after cleanup and keeps the selected client without a second selection', {
  skip: !process.env.CX_NATIVE_ELEVATION_HOST_EXE
}, async () => {
  const directory = await mkdtemp(join(tmpdir(), 'cx-native-uac-home-'));
  try {
    const result = spawnSync(process.env.CX_NATIVE_ELEVATION_HOST_EXE, [], {
      // This fixture runs the full sequence of desktop cases in one process.
      cwd: directory, encoding: 'utf8', timeout: 45_000, windowsHide: true
    });
    if (result.error) throw result.error;
    if (result.status !== 0) {
      // Keep hosted diagnostics limited to numeric positions, never raw output.
      const cases = result.stdout.split(/\r?\n/).filter(line => /^(?:PASS|FAIL) /.test(line));
      const failed = cases.flatMap((line, i) => line.startsWith('FAIL ') ? [i + 1] : []);
      console.error(`Fixture summary exit=${result.status} cases=${cases.length} failed=${failed.join(',') || 'none'}`);
    }
    assert.equal(result.status, 0, result.stdout + result.stderr);
    assert.match(result.stdout, /NATIVE ELEVATION HOST TESTS PASS/);
    assert.match(result.stdout, /PASS no-argument entry opens the homepage before the secondary common scan despite configured client path or CLI mode/);
    assert.match(result.stdout, /PASS closing the homepage without choosing examinations performs no discovery or launch/);
    assert.match(result.stdout, /PASS secondary common scan overrides configured recursive mode and cancellation returns to the homepage/);
    assert.match(result.stdout, /PASS secondary selection cancellation returns to the homepage without launching the configured client/);
    assert.match(result.stdout, /PASS silent debug without a script cannot launch or fall back to a home window/);
    assert.match(result.stdout, /PASS unsigned silent debug refuses even when a client would have been available/);
    assert.match(result.stdout, /PASS unsigned startup fails before any elevation request/);
    assert.match(result.stdout, /PASS an empty deferred session cannot use ordinary credentials/);
    assert.match(result.stdout, /PASS silent URL resolves once before the real exam launch without opening a home window/);
    assert.match(result.stdout, /PASS silent denied URL stops before client discovery and never opens a fallback window/);
    assert.match(result.stdout, /PASS silent authorized UAC failure never replays its one-use script redemption in a new host/);
    assert.match(result.stdout, /PASS a bootstrap without the one-use script ticket and activation endpoint cannot start an exam/);
    assert.match(result.stdout, /PASS secondary 740 immediately hands off its selected path with shared settings and injection mode JSON/);
    assert.match(result.stdout, /PASS secondary UAC cancellation returns to the homepage without a pending restart flag/);
    assert.match(result.stdout, /PASS the same homepage can retry examinations after cancelled UAC without leaking restart state/);
    assert.match(result.stdout, /PASS the same homepage preserves each GUI mode carrier and selected path across cancelled proxy UAC then port UAC/);
    assert.match(result.stdout, /host elevation handoff passes the pending activation ticket through the dedicated transport and clears its copy/);
    assert.match(result.stdout, /marked UAC bootstrap handoff fails closed and displays an error when the pipe has no configuration/);
    assert.match(result.stdout, /PASS cancelled secondary selection clears previous proxy GUI carrier and pipe state before returning/);
    assert.match(result.stdout, /PASS retry after cancelled selection uses the fresh GUI port mode instead of a previous proxy/);
    assert.match(result.stdout, /PASS an explicit injection mode and carrier retain priority over GUI defaults/);
    assert.match(result.stdout, /PASS unset injection mode without GUI hands off actual cdp-port instead of promoting default auto/);
    assert.match(result.stdout, /PASS replaying the default port UAC handoff keeps cdp-port even when an installed proxy is present/);
    assert.match(result.stdout, /PASS secondary administrator handoff preserves every original argument before appending options JSON/);
    assert.match(result.stdout, /PASS GUI full scan requests an uncached recursive scan and reopens refreshed selection before launch/);
    assert.match(result.stdout, /PASS cancelling refreshed full scan selection never launches a client/);
    assert.match(result.stdout, /PASS failed requested full scan stops before any client launch/);
    for (const regression of [
      'early elevation hands off before scanning GUI audit or launch and preserves standalone GUI policy',
      'early UAC cancellation exits three without scanning or writing a parent report',
      'configured early elevation preserves a truly empty argument list and GUI policy',
      'already elevated standalone startup opens the homepage before secondary selection without another UAC',
      'verified early restart opens the homepage instead of silently choosing a client',
      'a forged early restart marker cannot replace the administrator token',
      'unknown early elevation token fails before scanning or launching',
      'conflicting early elevation flags fail before inspecting the token',
      'read-only and explicit attach actions never request early elevation'
    ]) assert.ok(result.stdout.includes(`PASS ${regression}`), regression);
    assert.deepEqual(await readdir(directory), [], 'host handoff test must not write files');
  } finally {
    await rm(directory, { recursive: true, force: true });
  }
});
