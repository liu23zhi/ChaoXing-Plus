import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { tmpdir } from 'node:os';
import test from 'node:test';
import { failureContext, verifyJob, verifyRun } from './run-suite.mjs';

const counts = { tests: 1, passed: 1, failed: 0, skipped: 0, todo: 0, cancelled: 0 };
const records = ['one', 'two', null].map(file => ({file, counts: file ? counts : {...counts, tests:2, passed:2}, success:true}));
const tap = 'TAP version 13\nok 1\nok 2\n1..2\n# tests 2\n# pass 2\n# fail 0\n# cancelled 0\n# skipped 0\n# todo 0\n';

test('every expected test file must report exactly once, including files before the last summary', () => {
  const files = ['one', 'two'];
  assert.equal(verifyRun(files, records, tap), 2);
  assert.throws(() => verifyRun([], records, tap), /Empty/);
  assert.throws(() => verifyRun(files, records.slice(1), tap), /Missing/);
  assert.throws(() => verifyRun(files, [records[0], ...records], tap), /repeated/);
  assert.throws(() => verifyRun(files, records.slice(0,-1), tap), /final/);
  assert.throws(() => verifyRun(files, records, tap.repeat(2)), /inconsistent/);
  assert.throws(() => verifyRun(files, records, tap.split('1..2')[0]), /TAP/);
  for (const field of ['skipped','todo','cancelled','failed']) {
    const changed = structuredClone(records);
    changed[0].counts[field] = 1;
    assert.throws(() => verifyRun(files, changed, tap), /one/);
  }
});

test('Node can return zero with empty or skipped files; the CI reporter refuses them', t => {
  const dir = mkdtempSync(join(tmpdir(), 'cx-runner-'));
  t.after(() => rmSync(dir, {recursive:true, force:true}));
  const reporter = new URL('./summary-reporter.mjs', import.meta.url).href;
  const entry = 'case.test.mjs';
  const { NODE_TEST_CONTEXT, ...env } = process.env;
  for (const [body, expected] of [['',false],['test.skip("skip",()=>{})',false],['test.todo("todo")',false],
    ['test("nested",async t=>t.test("child",()=>{}))', true]]) {
    writeFileSync(join(dir,entry), "import test from 'node:test';\n" + body);
    const r = spawnSync(process.execPath, ['--test','--test-reporter=tap','--test-reporter-destination=stdout',
      '--test-reporter='+reporter,'--test-reporter-destination=events',entry], { cwd:dir, encoding:'utf8', env });
    assert.equal(r.status, 0, r.stderr);
    const events = readFileSync(join(dir,'events'), 'utf8').trim().split(/\r?\n/).map(line=>JSON.parse(line));
    const verify = () => verifyRun([entry], events, r.stdout);
    if (expected) assert.equal(verify(),2);
    else assert.throws(verify);
  }
});

test('job verification rejects an omitted earlier run, short counts or incomplete reports', t => {
  const dir = mkdtempSync(join(tmpdir(), 'cx-job-'));
  t.after(() => rmSync(dir, {recursive:true, force:true}));
  const write = (suite, file, count) => writeFileSync(join(dir, suite + '.tap'), [
    'TAP version 13', 'ok 1 - scripts/ci/' + file + '.test.mjs (' + count + ' passed)',
    'ok 2 - ' + suite + ' verification', '1..2', ''
  ].join('\n'));
  write('current-service', 'current-service', '1/1');
  assert.throws(() => verifyJob('service-contract', dir), /legacy-service/);
  write('legacy-service', 'three-mode-contract', '1/2');
  assert.throws(() => verifyJob('service-contract', dir), /No passing result/);
  write('legacy-service', 'three-mode-contract', '2/2');
  verifyJob('service-contract', dir);
  writeFileSync(join(dir, 'current-service.tap'), 'TAP version 13\n');
  assert.throws(() => verifyJob('service-contract', dir), /Unverified invocation/);
});

test('job reports end at the plan except for one source coverage block', t => {
  const dir = mkdtempSync(join(tmpdir(), 'cx report '));
  t.after(() => rmSync(dir, { recursive: true, force: true }));
  const plan = JSON.parse(readFileSync(new URL('./test-manifest.json', import.meta.url), 'utf8'));
  const coverage = [
    '# start of coverage report',
    '# ----------------------------',
    '# all files | 100.00 | 100.00 | 100.00 | ',
    '# end of coverage report',
  ].join('\r\n');
  const report = suite => {
    const files = plan.suites[suite];
    return [
      'TAP version 13',
      ...files.map((file, i) => `ok ${i + 1} - ${file} (1/1 passed)`),
      `ok ${files.length + 1} - ${suite} verification`, `1..${files.length + 1}`, ''
    ].join('\r\n');
  };
  for (const suite of plan.jobs['windows-native'].filter(id => id !== 'shortcuts')) {
    writeFileSync(join(dir, suite + '.tap'), report(suite));
  }
  const native = () => verifyJob('windows-native', dir);
  assert.throws(native, /shortcuts\.tap/);
  const shortcuts = join(dir, 'shortcuts.tap');
  writeFileSync(shortcuts, report('shortcuts'));
  native();
  for (const extra of ['not ok 3 - late failure\n', report('shortcuts'), coverage]) {
    writeFileSync(shortcuts, report('shortcuts') + extra);
    assert.throws(native, /Unexpected report content: shortcuts/);
  }

  const source = () => verifyJob('source-checks', dir);
  const writeSource = tail => writeFileSync(join(dir, 'source.tap'), report('source') + tail);
  writeSource(coverage + '\r\n');
  source();
  for (const extra of [coverage + '\n' + coverage, coverage + '\nnot ok 1 - failed',
    coverage.replace('# end', 'not ok 1 - failed\n# end'), '# start of coverage report\n']) {
    writeSource(extra);
    assert.throws(source, /Unexpected report content: source/);
  }
});

test('hosted diagnostics show test source coordinates but omit raw provider errors', () => {
  assert.equal(failureContext("  error: 'OWNED_SESSION_WINDOW_NOT_FOUND'"), 'OWNED_SESSION_WINDOW_NOT_FOUND');
  assert.equal(failureContext('    at test (file:///temp/private/scripts/ci/example.test.mjs:7:9)'), 'scripts/ci/example.test.mjs:7:9');
  assert.equal(failureContext("  location: 'D:\\a\\repo\\scripts\\unit.test.mjs:2:4'"), 'scripts/unit.test.mjs:2:4');
  assert.equal(failureContext("  error: 'provider data'"), undefined);
  assert.equal(failureContext('    Authorization: sample'), undefined);
  assert.equal(failureContext('# Owned T04 candidate-accepted-probe: hidden detail'), 'T04 fixture stage candidate-accepted-probe');
  for (const stage of ['worker-seed', 'worker-display', 'worker-negative-view', 'worker-storage']) {
    assert.equal(failureContext('# Owned T04 candidate-browser-' + stage + ': hidden detail'),
      'T04 fixture stage candidate-browser-' + stage);
  }
  assert.equal(failureContext('# Owned T04 unknown-value: hidden detail'), undefined);
  const summary = 'Fixture summary exit=1 cases=98 failed=2,15';
  assert.equal(failureContext('# ' + summary), summary);
  assert.equal(failureContext('# ' + summary + ' extra text'), undefined);
});
