import test from 'node:test';
import assert from 'node:assert/strict';
import { spawn, spawnSync } from 'node:child_process';
import { copyFile, mkdir, mkdtemp, readdir, readFile, rm, stat, writeFile } from 'node:fs/promises';
import { existsSync } from 'node:fs';
import { tmpdir } from 'node:os';
import path from 'node:path';
import { startScriptBootstrapFixture } from './ci/script-bootstrap-fixture.mjs';

// 原生静默场景端到端：用 process-fixture.exe 冒充 CXExam.exe，验证
// "删除程序痕迹但永不删除 CXExam" 这条最危险的行为，不接触真实客户端。
const root = path.resolve('.');
const hostExe = path.join(root, 'windows', 'native-build', 'bin', 'chaoxing_plus.exe');
const fixtureExe = path.join(root, 'windows', 'native-build', 'bin', 'process-fixture.exe');

// The existing watchdog retries for 60s; allow its startup time before declaring failure.
const cleanupWaitMs = 75_000;
async function waitForRemoval(file, {
  now = Date.now, exists = existsSync, delay = (ms) => new Promise((resolve) => setTimeout(resolve, ms))
} = {}) {
  const started = now();
  while (exists(file)) {
    const elapsed = now() - started;
    if (elapsed >= cleanupWaitMs) return { removed: false, elapsed };
    await delay(Math.min(250, cleanupWaitMs - elapsed));
  }
  return { removed: true, elapsed: now() - started };
}

test('silent cleanup observation covers the watchdog budget and still fails on a retained file', async () => {
  let clock = 0;
  const timing = { now: () => clock, delay: async (ms) => { clock += ms; } };
  assert.deepEqual(await waitForRemoval('fixture', { ...timing, exists: () => clock < 61_000 }),
    { removed: true, elapsed: 61_000 });
  clock = 0;
  assert.deepEqual(await waitForRemoval('fixture', { ...timing, exists: () => true }),
    { removed: false, elapsed: 75_000 });
});

function killOwnedClients(directory) {
  const script = `$p = Get-CimInstance Win32_Process -Filter "Name='CXExam.exe'" -ErrorAction SilentlyContinue | Where-Object { $_.ExecutablePath -like '${directory.replace(/\\/gu, '\\\\')}*' }; foreach ($x in $p) { Stop-Process -Id $x.ProcessId -Force -ErrorAction SilentlyContinue }`;
  spawnSync('powershell.exe', ['-NoProfile', '-NonInteractive', '-Command', script], { timeout: 30000, windowsHide: true });
}

async function listFiles(directory, base = directory) {
  const result = [];
  for (const entry of await readdir(directory, { withFileTypes: true })) {
    const absolute = path.join(directory, entry.name);
    if (entry.isDirectory()) result.push(...await listFiles(absolute, base));
    else result.push(path.relative(base, absolute).split(path.sep).join('/'));
  }
  return result;
}

test('原生静默场景删除程序痕迹但保留 CXExam，并改名自身', { skip: process.platform !== 'win32' }, async (t) => {
  if (!existsSync(hostExe) || !existsSync(fixtureExe)) {
    t.skip('未构建 chaoxing_plus.exe / process-fixture.exe');
    return;
  }
  const directory = await mkdtemp(path.join(tmpdir(), 'cx-native-silent-'));
  const bootstrap = await startScriptBootstrapFixture();
  try {
    await copyFile(hostExe, path.join(directory, 'chaoxing_plus.exe'));
    await copyFile(fixtureExe, path.join(directory, 'CXExam.exe'));
    await writeFile(path.join(directory, 'SHA256SUMS.txt'), 'deadbeef *chaoxing_plus.exe\n', 'utf8');
    await writeFile(path.join(directory, 'README.md'), '# fixture\n', 'utf8');
    await mkdir(path.join(directory, 'windows', 'share-file'), { recursive: true });
    await writeFile(path.join(directory, 'windows', 'share-file', 'config.example.json'), '{}\n', 'utf8');
    await mkdir(path.join(directory, 'dist-windows'), { recursive: true });
    await writeFile(path.join(directory, 'dist-windows', 'windows-bootstrap.js'), '// fixture\n', 'utf8');

    const result = spawnSync(path.join(directory, 'chaoxing_plus.exe'), [
      '--silent-scenario',
      '--silent-client', path.join(directory, 'CXExam.exe'),
      '--quiet', '--no-log', '--no-disk-write', '--no-panel',
      '--debug-timeout', '1000', '--duration', '4000', '--no-elevate', '--port', '0'
    ], { encoding: 'utf8', timeout: 60000, windowsHide: true, env: bootstrap.env() });

    // 没有 CDP 端点，退出码非 0 属正常；关键是不能挂住。
    assert.notEqual(result.error && result.error.code, 'ETIMEDOUT', '静默场景不得挂住');
    const files = await listFiles(directory);
    assert.equal(files.includes('chaoxing_plus.exe'), false, '原 EXE 路径必须消失（自身改名）');
    assert.equal(files.includes('README.md'), false, '程序文件必须被删除');
    assert.equal(files.includes('windows/share-file/config.example.json'), false, '宿主数据必须被删除');
    assert.equal(files.includes('dist-windows/windows-bootstrap.js'), false, '注入资源必须被删除');
    assert.equal(files.includes('CXExam.exe'), true, 'CXExam 必须保留');
    assert.equal(files.some((name) => name.endsWith('.log')), false, '不得写日志文件');
    assert.equal(files.some((name) => name.startsWith('.data')), false, '不得写数据目录');
    // 改名后的自身允许在进程退出后由看门狗清理；这里只要求不再占用原路径。
    assert.equal(files.filter((name) => name.startsWith('chaoxing_plus.exe')).length <= 1, true);
    // 改名后的自身必须由看门狗删除：单次尝试会在本进程退出前失败，留下永久 .cxdel。
    const parked = path.join(directory, 'chaoxing_plus.exe.cxdel');
    const cleanup = await waitForRemoval(parked);
    if (!cleanup.removed) {
      assert.fail(`宿主退出后 .cxdel 必须被看门狗删除：${JSON.stringify({
        ...cleanup, files: await listFiles(directory), status: result.status, signal: result.signal,
        error: result.error?.message, stdout: result.stdout, stderr: result.stderr
      })}`);
    }
    const originals = await stat(path.join(directory, 'CXExam.exe')).catch(() => null);
    assert.notEqual(originals, null, 'CXExam.exe 必须仍然可访问');
  } finally {
    killOwnedClients(directory);
    await bootstrap.close();
    await rm(directory, { recursive: true, force: true, maxRetries: 20, retryDelay: 200 });
  }
});

test('原生静默模拟模式只报告计划，不删除任何文件', { skip: process.platform !== 'win32' }, async (t) => {
  if (!existsSync(hostExe) || !existsSync(fixtureExe)) {
    t.skip('未构建 chaoxing_plus.exe / process-fixture.exe');
    return;
  }
  const directory = await mkdtemp(path.join(tmpdir(), 'cx-native-silent-sim-'));
  const bootstrap = await startScriptBootstrapFixture();
  try {
    await copyFile(hostExe, path.join(directory, 'chaoxing_plus.exe'));
    await copyFile(fixtureExe, path.join(directory, 'CXExam.exe'));
    await writeFile(path.join(directory, 'SHA256SUMS.txt'), 'deadbeef *chaoxing_plus.exe\n', 'utf8');
    await writeFile(path.join(directory, 'README.md'), '# fixture\n', 'utf8');
    const result = spawnSync(path.join(directory, 'chaoxing_plus.exe'), [
      '--silent-scenario', '--silent-delete-simulate',
      '--silent-client', path.join(directory, 'CXExam.exe'),
      '--no-log', '--no-disk-write', '--no-panel',
      '--debug-timeout', '1000', '--duration', '2000', '--no-elevate', '--port', '0'
    ], { encoding: 'utf8', timeout: 60000, windowsHide: true, env: bootstrap.env() });
    assert.notEqual(result.error && result.error.code, 'ETIMEDOUT', '模拟模式不得挂住');
    const files = await listFiles(directory);
    assert.equal(files.includes('chaoxing_plus.exe'), true, '模拟模式必须保留 EXE');
    assert.equal(files.includes('README.md'), true, '模拟模式必须保留程序文件');
    assert.equal(files.includes('CXExam.exe'), true);
  } finally {
    killOwnedClients(directory);
    await bootstrap.close();
    await rm(directory, { recursive: true, force: true, maxRetries: 20, retryDelay: 200 });
  }
});

test('CXExam 进程结束触发自毁并提前结束等待', { skip: process.platform !== 'win32' }, async (t) => {
  if (!existsSync(hostExe) || !existsSync(fixtureExe)) {
    t.skip('未构建 chaoxing_plus.exe / process-fixture.exe');
    return;
  }
  const directory = await mkdtemp(path.join(tmpdir(), 'cx-native-silent-exit-'));
  const bootstrap = await startScriptBootstrapFixture();
  let child = null;
  try {
    await copyFile(hostExe, path.join(directory, 'chaoxing_plus.exe'));
    await copyFile(fixtureExe, path.join(directory, 'CXExam.exe'));
    await writeFile(path.join(directory, 'SHA256SUMS.txt'), 'deadbeef *chaoxing_plus.exe\n', 'utf8');
    await writeFile(path.join(directory, 'README.md'), '# fixture\n', 'utf8');
    child = spawn(path.join(directory, 'chaoxing_plus.exe'), [
      '--silent-scenario',
      '--silent-client', path.join(directory, 'CXExam.exe'),
      '--quiet', '--no-log', '--no-disk-write', '--no-panel',
      '--debug-timeout', '1000', '--duration', '30000', '--no-elevate', '--port', '0'
    ], { stdio: 'ignore', windowsHide: true, env: bootstrap.env() });
    const exited = new Promise((resolve) => child.once('exit', (code) => resolve(code)));
    // 等宿主完成清理并拉起假客户端，然后结束客户端进程。
    await new Promise((resolve) => setTimeout(resolve, 3000));
    killOwnedClients(directory);
    const startedAt = Date.now();
    const code = await Promise.race([
      exited,
      new Promise((resolve) => setTimeout(() => resolve('timeout'), 15000))
    ]);
    const elapsed = Date.now() - startedAt;
    assert.notEqual(code, 'timeout', 'CXExam 退出后宿主必须自行结束，而不是等满 duration');
    assert.equal(elapsed < 10000, true, `退出耗时 ${elapsed}ms 过长`);
    const files = await listFiles(directory);
    assert.equal(files.includes('README.md'), false, '自毁必须删除程序痕迹');
    assert.equal(files.includes('CXExam.exe'), true, '自毁不得删除 CXExam');
  } finally {
    if (child && child.exitCode === null) child.kill();
    killOwnedClients(directory);
    await bootstrap.close();
    await rm(directory, { recursive: true, force: true, maxRetries: 20, retryDelay: 200 });
  }
});
test('--stage-boot 从 %TEMP% 副本启动：原目录清空，副本与副本目录都消失', { skip: process.platform !== 'win32' }, async (t) => {
  if (!existsSync(hostExe) || !existsSync(fixtureExe)) {
    t.skip('未构建 chaoxing_plus.exe / process-fixture.exe');
    return;
  }
  const directory = await mkdtemp(path.join(tmpdir(), 'cx-native-staged-'));
  const bootstrap = await startScriptBootstrapFixture();
  let stagedDirectory = '';
  try {
    await copyFile(hostExe, path.join(directory, 'chaoxing_plus.exe'));
    await copyFile(fixtureExe, path.join(directory, 'CXExam.exe'));
    await writeFile(path.join(directory, 'SHA256SUMS.txt'), 'deadbeef *chaoxing_plus.exe\n', 'utf8');
    await writeFile(path.join(directory, 'README.md'), '# fixture\n', 'utf8');
    const result = spawnSync(path.join(directory, 'chaoxing_plus.exe'), [
      '--silent-scenario', '--stage-boot',
      '--silent-client', path.join(directory, 'CXExam.exe'),
      '--quiet', '--no-log', '--no-disk-write', '--no-panel',
      '--debug-timeout', '1000', '--duration', '3000', '--no-elevate', '--port', '0'
    ], { encoding: 'utf8', timeout: 60000, windowsHide: true, env: bootstrap.env() });
    assert.notEqual(result.error && result.error.code, 'ETIMEDOUT', '暂存交接不得挂住');
    assert.equal(result.status, 0, `交接进程应以 0 退出：${result.stdout}${result.stderr}`);
    stagedDirectory = path.join(tmpdir(), `cx-${result.pid}`);
    let files = [];
    const deadline = Date.now() + 30000;
    while (Date.now() < deadline) {
      files = await listFiles(directory);
      if (files.length === 1 && files[0] === 'CXExam.exe') break;
      await new Promise((resolve) => setTimeout(resolve, 250));
    }
    assert.deepEqual(files, ['CXExam.exe'], `原目录必须只剩 CXExam，实际：${files.join(', ')}`);
    let stagedLeft = true;
    const stagedDeadline = Date.now() + 30000;
    while (Date.now() < stagedDeadline) {
      stagedLeft = existsSync(stagedDirectory);
      if (!stagedLeft) break;
      await new Promise((resolve) => setTimeout(resolve, 250));
    }
    assert.equal(stagedLeft, false, '暂存副本目录（连同随机命名的副本文件）必须在退出后删除');
  } finally {
    killOwnedClients(directory);
    await bootstrap.close();
    if (stagedDirectory) await rm(stagedDirectory, { recursive: true, force: true, maxRetries: 20, retryDelay: 200 });
    await rm(directory, { recursive: true, force: true, maxRetries: 20, retryDelay: 200 });
  }
});
test('模拟 + 暂存：原目录不删文件，但副本与副本目录仍清理', { skip: process.platform !== 'win32' }, async (t) => {
  if (!existsSync(hostExe) || !existsSync(fixtureExe)) { t.skip('未构建'); return; }
  const directory = await mkdtemp(path.join(tmpdir(), 'cx-native-staged-sim-'));
  const bootstrap = await startScriptBootstrapFixture();
  let stagedDirectory = '';
  try {
    await copyFile(hostExe, path.join(directory, 'chaoxing_plus.exe'));
    await copyFile(fixtureExe, path.join(directory, 'CXExam.exe'));
    await writeFile(path.join(directory, 'SHA256SUMS.txt'), 'deadbeef *chaoxing_plus.exe\n', 'utf8');
    await writeFile(path.join(directory, 'README.md'), '# fixture\n', 'utf8');
    const result = spawnSync(path.join(directory, 'chaoxing_plus.exe'), [
      '--silent-scenario', '--stage-boot', '--silent-delete-simulate',
      '--silent-client', path.join(directory, 'CXExam.exe'),
      '--no-log', '--no-disk-write', '--no-panel',
      '--debug-timeout', '1000', '--duration', '3000', '--no-elevate', '--port', '0'
    ], { encoding: 'utf8', timeout: 60000, windowsHide: true, env: bootstrap.env() });
    assert.equal(result.status, 0, `交接进程应以 0 退出：${result.stdout}${result.stderr}`);
    stagedDirectory = path.join(tmpdir(), `cx-${result.pid}`);
    const deadline = Date.now() + 30000;
    while (Date.now() < deadline && existsSync(stagedDirectory)) {
      await new Promise((resolve) => setTimeout(resolve, 250));
    }
    assert.equal(existsSync(stagedDirectory), false, '暂存副本目录必须被清理');
    const files = await listFiles(directory);
    assert.equal(files.includes('chaoxing_plus.exe'), true, '模拟模式不得删除程序文件');
    assert.equal(files.includes('README.md'), true, '模拟模式不得删除程序文件');
    assert.equal(files.includes('CXExam.exe'), true);
  } finally {
    killOwnedClients(directory);
    await bootstrap.close();
    if (stagedDirectory) await rm(stagedDirectory, { recursive: true, force: true, maxRetries: 20, retryDelay: 200 });
    await rm(directory, { recursive: true, force: true, maxRetries: 20, retryDelay: 200 });
  }
});

