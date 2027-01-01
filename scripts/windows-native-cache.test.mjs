import test from 'node:test';
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import './ci/owned-windows-cache.mjs';

const hostTests = process.env.CX_NATIVE_CACHE_HOST_EXE;

test('compiled native host wires scan cache flags without launching or scanning a client', { skip: !hostTests }, () => {
  const result = spawnSync(hostTests, [], { encoding: 'utf8', windowsHide: true, timeout: 10000 });
  assert.equal(result.status, 0, result.stdout + result.stderr + String(result.error ?? ''));
  assert.match(result.stdout, /NATIVE CACHE HOST TESTS PASS/);
});

test('compiled native help and capabilities expose bounded scan caching', { skip: !process.env.CX_NATIVE_HOST_EXE }, () => {
  const run = (...args) => spawnSync(process.env.CX_NATIVE_HOST_EXE, args, {
    encoding: 'utf8', windowsHide: true, timeout: 10000
  });
  const help = run('--help'); assert.equal(help.status, 0, help.stdout + help.stderr);
  assert.match(help.stdout, /--rescan/); assert.match(help.stdout, /--no-scan-cache/);
  const capabilities = run('--capabilities'); assert.equal(capabilities.status, 0, capabilities.stdout + capabilities.stderr);
  assert.equal(JSON.parse(capabilities.stdout).scanCache, true);
});
