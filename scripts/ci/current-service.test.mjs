import assert from 'node:assert/strict';
import { execFile } from 'node:child_process';
import { mkdtemp, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import test from 'node:test';
import { promisify } from 'node:util';

const run = promisify(execFile);
const revision = 'a04db1d49b72ecc1c8c53ffe8162c28a99fd395c';
const expected = {
  api: [
    'TestDiagnosticReceiptRoutesKeepThreeModeLaunchScopes',
    'TestDiagnosticReceiptRoutesDoNotTreatOldOrLookalikeAgreementAsConsent',
    'TestDiagnosticReceiptRoutesApprovedAgreementAndReplay',
    'TestDiagnosticReceiptPreflightUsesOnlyScopedAgreementHeaders',
    'TestHostAdmissionRealRouteCreatesOneZeroSessionSlotThenOwnHeartbeatWorks',
    'TestHostAdmissionRealRouteDenialsDoNotPersist',
    'TestOrdinaryHeartbeatDoesNotAcknowledgeAnInterveningRevocation',
    'TestD04StatusPreflightRequiresVerifiedTransport',
  ],
  service: [
    'TestNativeHostReportedSessionsUseThreeThenOneSlot',
    'TestD04DeviceBindingNeedsAtomicProofAndDoesNotClaimLegacy',
    'TestD04DeviceBindingAssociationFailureRollsBackAdmission',
    'TestD04DeviceBindingDoesNotReviveOldEpochOrAdmission',
    'TestD04AdmissionCapacityDenialKeepsExistingBinding',
    'TestD04BindingGenerationIncrementsOnlyOnRestore',
  ]
};

// This group checks the current server's production routes and persistence.
// The actual extension/Gin and native/WinHTTP round trips have their own jobs.
test('current TiKuHelper: three-mode receipts, agreement scopes and device lifecycle', async t => {
  const checkout = process.env.TIKUHELPER_ROOT;
  assert.ok(checkout, 'TIKUHELPER_ROOT must be the isolated provider checkout');
  assert.equal((await run('git', ['rev-parse', 'HEAD'], { cwd: checkout })).stdout.trim(), revision);
  const tmp = await mkdtemp(join(tmpdir(), 'cx-current-'));
  t.after(() => rm(tmp, { recursive: true, force: true }));
  const tar = join(tmp, 'service.tar');
  await run('git', ['archive', '-o', tar, revision, 'go.mod', 'go.sum', 'configs', 'internal', 'pkg'], { cwd: checkout });
  await run('tar', ['-xf', tar, '-C', tmp]);
  const env = Object.fromEntries(['PATH','HOME','TMPDIR','GOCACHE','GOMODCACHE','GOPATH','GOROOT','GOTOOLCHAIN']
    .filter(k => process.env[k]).map(k => [k, process.env[k]]));
  const cases = Object.entries(expected).flatMap(([pkg, names]) => names.map(name => pkg + '/' + name));
  const args = ['test','-json','-count=1','-p','2','-timeout=4m','-mod=readonly',
    '-run', '^(' + Object.values(expected).flat().join('|') + ')$', './internal/api', './internal/service'];
  let stream;
  try {
    stream = (await run('go', args, { cwd: tmp, env: { ...env, GOENV:'off', GOWORK:'off' },
      maxBuffer: 32 << 20, timeout: 900_000 })).stdout;
  } catch (error) {
    const failed = String(error.stdout || '').split('\n').flatMap(line => {
      try {
        const e = JSON.parse(line);
        return e.Action === 'fail' ? [e.Test || e.Package] : [];
      } catch { return []; }
    });
    throw Error('Provider build or contract failed: ' + (failed.join(', ') || error.code || error.signal) +
      '\n' + String(error.stderr || '').slice(-3000));
  }
  const events = stream.trim().split('\n').map(line => JSON.parse(line));
  assert.equal(events.some(e => e.Action === 'skip' || e.Action === 'fail'), false, 'unverified provider case');
  const passed = events.filter(e => e.Action === 'pass' && e.Test && !e.Test.includes('/'))
    .map(e => e.Package.split('/').at(-1) + '/' + e.Test);
  assert.deepEqual(passed.sort(), cases.sort(), 'every selected provider test must pass exactly once');
  t.diagnostic('TiKuHelper ' + revision + ': ' + passed.length + ' named cases passed');
});
