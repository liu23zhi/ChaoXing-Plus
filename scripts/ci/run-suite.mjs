import { spawnSync } from 'node:child_process';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const root = fileURLToPath(new URL('../../', import.meta.url));
const reportDir = process.env.CX_CI_REPORT_DIR ||
  (process.env.GITHUB_ACTIONS === 'true' && process.env.RUNNER_TEMP ? join(process.env.RUNNER_TEMP, 'cx-ci') : '');
const plan = JSON.parse(readFileSync(new URL('./test-manifest.json', import.meta.url), 'utf8'));

// Limit hosted failure context to source coordinates and known categories.
// Do not include assertion values, arbitrary error bodies, URLs or request logs.
export function failureContext(line) {
  const text = line.trim();
  // Keep only the known test stage. Never relay the underlying error or its arguments.
  const stage = text.match(/^# Owned T04 ((?:candidate-browser|(?:stock-baseline|stock-restored|wrong-origin|missing-host)-profile)-(?:launch|worker-target|worker-seed|worker-display|worker-negative-view|worker-storage|probe|close)|candidate-(?:pending|accepted|rotated|reaccepted)-probe|provider-(?:start|accept|rotate|reaccept)|registry-(?:register|unregister)|(?:extension|broker)-package|candidate-(?:restore|close)|wrong-page-probe|verify-stock-build|owned-page-start|scratch-prepare):/);
  if (stage) return 'T04 fixture stage ' + stage[1];
  const fixture = text.match(/^# (Fixture summary exit=(?:null|-?\d{1,10}) cases=\d{1,4} failed=(?:none|\d{1,4}(?:,\d{1,4}){0,39}))$/);
  if (fixture) return fixture[1];
  const frame = text.match(/(?:^location: |\bfile:|\bat ).*?[/\\]scripts[/\\]([a-zA-Z0-9_./\\-]+\.mjs:\d+:\d+)/);
  if (frame) return 'scripts/' + frame[1].replaceAll('\\', '/');
  if (/^(failureType: '[A-Za-z]+'|code: 'ERR_[A-Z_]+')$/.test(text)) return text;
  const code = text.match(/^(?:error: ['"]?)?(OWNED_SESSION_[A-Z_]+|Timed out after waiting \d+ms|Navigation timeout of \d+ ms|test timed out after \d+ms)/);
  if (code) return code[1];
  if (/^not ok \d+ - /.test(text)) return text.slice(0, 160);
  if (/^(error: |\[).*?(?:Could not resolve|Could not load|Failed to resolve|UNRESOLVED_IMPORT)/i.test(text)) {
    return 'Module or test fixture resolution failed';
  }
}

export function verifyRun(files, records, tap) {
  const remaining = new Set(files);
  if (!remaining.size || remaining.size !== files.length) throw Error('Empty or duplicate test selection');
  const aggregate = records.at(-1);
  if (aggregate?.file !== null) throw Error('Missing final Node summary');
  const clean = ({ success, counts }) => success === true &&
    Number.isInteger(counts?.tests) && counts.tests > 0 && counts.tests === counts.passed &&
    ['failed', 'cancelled', 'skipped', 'todo'].every(k => counts[k] === 0);
  let total = 0;
  for (const result of records.slice(0, -1)) {
    if (!remaining.delete(result.file)) throw Error('Unexpected or repeated test file: ' + result.file);
    if (!clean(result)) throw Error(result.file + ': ' + JSON.stringify(result.counts));
    total += result.counts.tests;
  }
  if (remaining.size) throw Error('Missing or empty test files: ' + [...remaining].join(', '));
  if (!clean(aggregate) || total !== aggregate.counts.tests) throw Error('Inconsistent test totals');
  if (!tap.startsWith('TAP version 13') || !/^1\.\.[1-9]\d*\s*$/m.test(tap)) throw Error('Missing TAP plan');
  for (const key of ['tests', 'pass', 'fail', 'cancelled', 'skipped', 'todo']) {
    const hits = [...tap.matchAll(new RegExp('^# ' + key + ' (\\d+)\\r?$', 'gm'))];
    if (hits.length !== 1 || Number(hits[0][1]) !== (['tests', 'pass'].includes(key) ? total : 0)) {
      throw Error('Incomplete or inconsistent TAP: ' + key);
    }
  }
  return total;
}

// Only file names, counters and coverage may leave the disposable runner.
// Store a file-level TAP report even on a failing run, never raw diagnostics.
function report(id, records, tap, ok) {
  const dir = reportDir;
  if (!dir) return;
  mkdirSync(dir, { recursive: true });
  const rows = ['TAP version 13'];
  for (const file of plan.suites[id]) {
    const r = records.find(item => item.file === file);
    const counts = r?.counts;
    const pass = r?.success && counts?.tests > 0 && counts.tests === counts.passed;
    const detail = counts ? counts.passed + '/' + counts.tests + ' passed' : 'no result';
    rows.push((pass ? 'ok ' : 'not ok ') + rows.length + ' - ' + file + ' (' + detail + ')');
  }
  rows.push((ok ? 'ok ' : 'not ok ') + rows.length + ' - ' + id + ' verification');
  rows.push('1..' + (rows.length - 1));
  if (id === 'source') {
    const coverage = tap.match(/^# start of coverage report\r?$[\s\S]*?^# end of coverage report\r?$/m);
    if (coverage) rows.push(coverage[0]);
  }
  writeFileSync(join(dir, id + '.tap'), rows.join('\n') + '\n');
}

export function runSuite(id, extra = []) {
  if (!Object.hasOwn(plan.suites, id)) throw Error('Unknown test suite: ' + id);
  const files = plan.suites[id];
  if (!files.length || !files.every(p => /^scripts\/[\w./-]+\.mjs$/.test(p) &&
      !p.includes('..') && existsSync(join(root, p)))) throw Error('Missing or invalid files in ' + id);
  const work = mkdtempSync(join(tmpdir(), 'cx-test-'));
  const evidence = join(work, 'events.jsonl');
  let records = [], tap = '', verified = false;
  try {
    const timeoutMs = id.endsWith('-service') ? 1_000_000 : (id === 'full-host-browser' ? 600_000 : 300_000);
    const argv = [...extra, '--test', '--test-timeout=' + timeoutMs,
      '--test-concurrency=' + (id === 'source' ? '2' : '1'),
      '--test-reporter=tap', '--test-reporter-destination=stdout',
      '--test-reporter=./scripts/ci/summary-reporter.mjs', '--test-reporter-destination=' + evidence, ...files];
    console.log('CI suite ' + id + ': ' + files.length + ' files');
    const result = spawnSync(process.execPath, argv, { cwd: root, stdio: ['ignore', 'pipe', 'inherit'], encoding: 'utf8', maxBuffer: 64 * 1024 * 1024, windowsHide: true });
    tap = result.stdout || '';
    if (process.env.GITHUB_ACTIONS !== 'true') process.stdout.write(tap);
    if (result.error) throw result.error;
    if (existsSync(evidence)) {
      records = readFileSync(evidence, 'utf8').trim().split(/\r?\n/).filter(Boolean).map(line => JSON.parse(line));
    }
    if (result.status !== 0) {
      // Failure logs may contain request payloads. Keep only TAP locations and diagnostic codes.
      if (process.env.GITHUB_ACTIONS === 'true') {
        const context = new Set(tap.split(/\r?\n/).map(failureContext).filter(Boolean));
        for (const line of [...context].slice(0, 80)) console.error(line);
      }
      throw Error(id + ': Node failed (' + (result.signal || result.status) + ')');
    }
    const total = verifyRun(files, records, tap);
    verified = true;
    console.log('CI verified ' + id + ': ' + total + ' tests, 0 skipped');
  } finally {
    try { report(id, records, tap, verified); }
    finally { rmSync(work, { recursive: true, force: true }); }
  }
}

// A successful last command must not cover up a missing earlier invocation.
export function verifyJob(job, dir = reportDir) {
  if (!Object.hasOwn(plan.jobs, job) || !dir) throw Error('Unknown CI job or missing report directory');
  const expected = plan.jobs[job];
  let n = 0;
  for (const suite of expected) {
    const lines = readFileSync(join(dir, suite + '.tap'), 'utf8').split(/\r?\n/);
    const files = plan.suites[suite];
    if (lines[0] !== 'TAP version 13' ||
        lines[files.length + 1] !== 'ok ' + (files.length + 1) + ' - ' + suite + ' verification' ||
        lines[files.length + 2] !== '1..' + (files.length + 1)) throw Error('Unverified invocation: ' + suite);
    // report() writes a single TAP plan. Only source can append a Node coverage table.
    const tail = lines.slice(files.length + 3);
    if (tail.at(-1) === '') tail.pop();
    const isCoverage = suite === 'source' && tail.length >= 3 &&
      tail[0] === '# start of coverage report' && tail.at(-1) === '# end of coverage report' &&
      tail.slice(1, -1).every(row => row.startsWith('# ') && row !== tail[0] && row !== tail.at(-1));
    if (tail.length && !isCoverage) throw Error('Unexpected report content: ' + suite);
    files.forEach((file, i) => {
      const prefix = 'ok ' + (i + 1) + ' - ' + file + ' ';
      const record = lines[i + 1];
      if (!record.startsWith(prefix) || !/^\(([1-9]\d*)\/\1 passed\)$/.test(record.slice(prefix.length))) {
        throw Error('No passing result for ' + file);
      }
      n++;
    });
  }
  console.log(job + ': ' + expected.length + ' verified suites, ' + n + ' files');
}

if (process.argv[1] && resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  if (process.argv[2] === '--verify') verifyJob(process.argv[3]);
  else {
    const id = process.argv[2];
    if (['extension', 'panels', 'content', 'preferences', 'identity', 'full-host-browser'].includes(id)) {
      const chrome = process.env.CX_BROWSER_EXECUTABLE || await (await import('puppeteer')).default.executablePath();
      if (!chrome || !existsSync(chrome)) throw Error('Missing test Chrome executable');
      process.env.CX_BROWSER_EXECUTABLE = chrome;
      if (!existsSync(join(root, 'dist/manifest.json'))) throw Error('Build the browser extension first');
    }
    if (['panels', 'content', 'artifact', 'full-host-browser'].includes(id) &&
        !existsSync(join(root, 'dist-windows/chaoxing-plus.windows.js'))) throw Error('Build Windows web assets first');
    runSuite(id);
  }
}
