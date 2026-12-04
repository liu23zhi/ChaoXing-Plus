// 打包决策类断言只针对仓库内实际存在的文件；
// 打包行为由 windows/native-source/build-windows.sh 的首个用例与
// windows-release-package.test.mjs 的实际产物断言覆盖。
import test from 'node:test';
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { existsSync } from 'node:fs';
import { copyFile, mkdir, mkdtemp, readdir, readFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import path from 'node:path';

const root = path.resolve('.');

function findGitBash() {
  if (process.platform !== 'win32') return '';
  const located = spawnSync('where.exe', ['git.exe'], { encoding: 'utf8', windowsHide: true });
  const candidates = (located.stdout || '').trim().split(/\r?\n/u).filter(Boolean).flatMap((git) => [
    path.resolve(path.dirname(git), '..', 'bin', 'bash.exe'),
    path.resolve(path.dirname(git), '..', 'usr', 'bin', 'bash.exe')
  ]);
  return candidates.find((candidate) => existsSync(candidate)) || '';
}

test('build-windows.sh 使用 Git Bash 构建 GUI 双变体及 Console 辅助入口', async () => {
  const script = await readFile(path.join(root, 'windows/native-source/build-windows.sh'), 'utf8');
  assert.match(script, /^#!\/usr\/bin\/env bash\n/u);
  assert.doesNotMatch(script, /\r\n/u, 'shell 脚本必须使用 LF 换行');
  for (const expected of [
    'npm run build:windows -- --release',
    'windows/native-source/build-windows.ps1',
    'windows/native-build',
    'npm run release:windows',
    'verify-release.mjs',
    'chaoxing_plus.exe',
    'chaoxing_plus.com',
    'multi-file/package-to-single/chaoxing_plus.exe',
    '-BuildConsole'
  ]) {
    assert.equal(script.includes(expected), true, `缺少构建步骤：${expected}`);
  }
  // 明确记录当前发布决策：x86 单文件 + CDP 注入，不内置 x64 可执行注入器。
  assert.match(script, /x86 无 CRT/u);
  assert.match(script, /CDP 页面注入/u);
  assert.match(script, /不从 x86 进程内存执行 x64 PE/u);
});

test('原生 PowerShell、CMD、Bash 与 npm 构建入口统一使用 build-windows.ps1', async () => {
  const nativeSource = path.join(root, 'windows', 'native-source');
  const psPath = path.join(nativeSource, 'build-windows.ps1');
  assert.equal(existsSync(psPath), true, '原生 PowerShell 构建入口必须使用统一文件名');
  assert.equal(existsSync(path.join(nativeSource, 'build.ps1')), false, '旧构建脚本名不得保留');

  const ps = await readFile(psPath, 'utf8');
  const cmd = await readFile(path.join(nativeSource, 'build-windows.cmd'), 'utf8');
  const bash = await readFile(path.join(nativeSource, 'build-windows.sh'), 'utf8');
  const packageJson = JSON.parse(await readFile(path.join(root, 'package.json'), 'utf8'));
  for (const [name, source] of [['CMD', cmd], ['Bash', bash]]) {
    assert.match(source, /native-source[\\/]build-windows\.ps1/u, `${name} 必须调用统一的 PowerShell 构建脚本`);
    assert.match(source, /BuildConsole/u, `${name} 必须构建多文件 GUI 和 Console 辅助入口`);
    assert.match(source, /PACKAGE_DIR[="]+windows[\\/]native-build[\\/]release/u, `${name} 必须校验原生发布目录`);
    assert.doesNotMatch(source, /PACKAGE_DIR[="]+release[\\/]/u, `${name} 不得重新向仓库根 release 输出`);
  }
  assert.match(ps, /\[switch\]\$BuildConsole/u);
  assert.match(ps, /Join-Path \$release 'single-file'/u);
  assert.match(ps, /Join-Path \$release 'multi-file'/u);
  assert.match(ps, /singleFileExe/u);
  assert.match(ps, /multiHostExe/u);
  assert.match(ps, /\/ENTRY:ConsoleLauncherMain \/SUBSYSTEM:CONSOLE/u);
  assert.match(ps, /package-multi-payload\.mjs/u);
  assert.match(packageJson.scripts['build:native'], /windows\/native-source\/build-windows\.ps1/u);

  const launchers = await Promise.all(['start-windows.cmd', 'start-windows-debug.cmd', 'start-windows-silent.cmd', 'start-windows-silent-debug.cmd', 'start-windows-silent-no-full-scan-debug.cmd']
    .map((name) => readFile(path.join(root, 'windows', 'native-scripts', name), 'utf8')));
  for (const source of launchers) assert.match(source, /native-source\\build-windows\.ps1/u);
});

test('build-windows-node.sh 只构建备用 Node 包，并声明 Node 已弃用', async () => {
  const script = await readFile(path.join(root, 'windows/node-source/build-windows-node.sh'), 'utf8');
  assert.match(script, /^#!\/usr\/bin\/env bash\n/u);
  assert.doesNotMatch(script, /\r\n/u, 'shell 脚本必须使用 LF 换行');
  for (const expected of [
    'npm run build:windows -- --release',
    'npm run release:windows -- --skip-native',
    'windows/node-build',
    '--out',
    'verify-release.mjs',
    'start-windows-node-silent.cmd'
  ]) {
    assert.equal(script.includes(expected), true, `备用构建缺少：${expected}`);
  }
  // 备用入口不得再构建原生 EXE。
  assert.equal(script.includes('native/build-windows.ps1'), false, '备用脚本不得调用原生构建');
  assert.match(script, /已弃用/u);
});

test('Node 宿主弃用已在 README 声明', async () => {
  // 弃用声明只断言仓库内仅存的 README.md。
  const readme = await readFile(path.join(root, 'README.md'), 'utf8');
  assert.match(readme, /build-windows-node\.sh/u);
});
test('build-windows.cmd / build-windows-node.cmd 是不依赖 Git Bash 的 CMD 入口', async () => {
  const cases = [
    ['build-windows.cmd', ['npm run build:windows -- --release', 'windows\\native-source\\build-windows.ps1', 'windows\\native-build', 'native-build\\release\\single-file', 'native-build\\release\\multi-file', 'npm run release:windows', 'verify-release.mjs', 'chaoxing_plus.exe', 'chaoxing_plus.com', 'package-to-single\\chaoxing_plus.exe', '-BuildConsole', 'multi-file']],
    ['build-windows-node.cmd', ['npm run build:windows -- --release', '--skip-native', 'windows\\node-build', '--out', 'start-windows-node.cmd', 'verify-release.mjs']]
  ];
  for (const [name, expected] of cases) {
    const sourceDirectory = name.includes('-node') ? 'node-source' : 'native-source';
    const bytes = await readFile(path.join(root, 'windows', sourceDirectory, name));
    assert.equal(bytes.includes(13), false, `${name} 必须使用 LF 换行`);
    assert.equal(bytes.filter((value) => value > 127).length, 0, `${name} 必须保持纯 ASCII`);
    const text = bytes.toString('utf8');
    for (const token of expected) assert.equal(text.includes(token), true, `${name} 缺少步骤：${token}`);
    assert.doesNotMatch(text, /bash build-windows/u, `${name} 不得依赖 Git Bash`);
    assert.match(text, /--skip-tests/u, `${name} 必须支持 --skip-tests`);
  }
});

test('非交互调用构建入口不得停在提示上（否则成功编译会被判成失败）', async () => {
  const nativeSource = path.join(root, 'windows', 'native-source');
  const ps = await readFile(path.join(nativeSource, 'build-windows.ps1'), 'utf8');
  const cmd = await readFile(path.join(nativeSource, 'build-windows.cmd'), 'utf8');
  const bash = await readFile(path.join(nativeSource, 'build-windows.sh'), 'utf8');

  // 实测缺陷：build-windows.cmd 用 -NonInteractive 调 ps1，而 ps1 末尾调用 pause。
  // PowerShell 在该宿主下抛 Read-Host 异常并以 1 退出，于是「编译成功」被包装脚本
  // 当成失败，3/4 与 4/4 两步永远不执行。提示因此必须自己判断能否交互。
  assert.doesNotMatch(ps, /(^|\n)\s*pause\b/u, 'ps1 不得裸调用 pause');
  assert.match(ps, /\[Console\]::IsInputRedirected/u, 'ps1 的提示必须检查 stdin 是否被重定向');
  assert.match(ps, /\[Environment\]::UserInteractive/u, 'ps1 的提示必须检查宿主是否可交互');
  assert.match(ps, /CX_CI_SKIP_BUILD_PAUSE/u, 'ps1 的提示必须接受显式跳过开关');

  // 两个包装入口都必须显式声明子进程非交互，不能依赖使用者手动设环境变量。
  assert.match(cmd, /set "CX_CI_SKIP_BUILD_PAUSE=1"/u, 'cmd 调 ps1 前必须置 CX_CI_SKIP_BUILD_PAUSE=1');
  assert.match(bash, /CX_CI_SKIP_BUILD_PAUSE=1 powershell\.exe/u, 'sh 调 ps1 时必须带 CX_CI_SKIP_BUILD_PAUSE=1');

  // cmd 自己的收尾 pause 也必须受同一开关控制：管道/CI 调用不得挂住。
  assert.match(cmd, /if not "%CX_CI_SKIP_BUILD_PAUSE%"=="1" pause/u, 'cmd 收尾 pause 必须受开关保护');
  assert.doesNotMatch(cmd, /(^|\n)pause(\r?\n|$)/u, 'cmd 不得存在无保护的 pause');
});

test('发布自检直接调用入口而不是 Start-Process -Wait（后者实测挂死）', async () => {
  const nativeSource = path.join(root, 'windows', 'native-source');
  const cmd = await readFile(path.join(nativeSource, 'build-windows.cmd'), 'utf8');
  const bash = await readFile(path.join(nativeSource, 'build-windows.sh'), 'utf8');

  // 实测缺陷：对 GUI 子系统 EXE 用 `Start-Process -Wait` 会连启动器留下的进程树一起等，
  // 10 分钟都不返回。两个入口都必须直接调用，让退出码直接可判。
  // 只检查可执行行：注释里说明「为什么不用 Start-Process」不该被判违规。
  const executableLines = (text, commentPrefixes) => text.split(/\r?\n/u)
    .filter((line) => !commentPrefixes.some((prefix) => line.trimStart().startsWith(prefix)))
    .join('\n');
  assert.doesNotMatch(executableLines(cmd, ['rem']), /Start-Process/u, 'build-windows.cmd 不得用 Start-Process 跑自检');
  assert.doesNotMatch(executableLines(bash, ['#']), /Start-Process/u, 'build-windows.sh 不得用 Start-Process 跑自检');

  for (const token of ['"%SINGLE_EXE%" --self-check', '"%MULTI_CLI%" --self-check', '"%PACKED_EXE%" --self-check']) {
    assert.equal(cmd.includes(token), true, `build-windows.cmd 必须直接调用：${token}`);
  }
  for (const token of ['"${SINGLE_EXE}" --self-check', '"${MULTI_CLI}" --self-check', '"${PACKED_EXE}" --self-check']) {
    assert.equal(bash.includes(token), true, `build-windows.sh 必须直接调用：${token}`);
  }

  // 自检失败必须让构建失败：cmd 用 errorlevel，sh 用 $?。
  assert.match(cmd, /if errorlevel 1 exit \/b 1/u);
  assert.match(bash, /if \[ \$\? -ne 0 \]; then/u, 'sh 必须显式判定自检退出码');
});

test('迁移后的两个 CMD 构建入口从项目外执行 --help 只显示帮助', { skip: process.platform !== 'win32' }, () => {
  for (const [directory, name] of [
    ['native-source', 'build-windows.cmd'],
    ['node-source', 'build-windows-node.cmd']
  ]) {
    const launcher = path.join(root, 'windows', directory, name);
    const result = spawnSync(process.env.ComSpec || 'cmd.exe', ['/d', '/s', '/c', `"${launcher}" --help`], {
      encoding: 'utf8', timeout: 15000, windowsHide: true, windowsVerbatimArguments: true,
      cwd: tmpdir(),
      // 帮助无需工具链；解析回归也不能意外触发真正的构建。
      env: { ...process.env, PATH: path.join(process.env.SystemRoot || 'C:\\Windows', 'System32') }
    });
    assert.equal(result.status, 0, `${name}: ${result.stdout}\n${result.stderr}`);
    const lines = result.stdout.trim().split(/\r?\n/u);
    assert.equal(lines.length, 2, `${name} 只能输出用法和描述`);
    assert.equal(lines[0], `Usage: ${name} [--skip-tests]`);
    assert.match(lines[1], /^\s*Builds /u);
    assert.doesNotMatch(result.stdout, /\bbuilding\b|npm run|vite/iu);
    assert.equal(result.stderr, '');
  }
});

test('原生 Bash 构建入口从源码目录按 basename 执行 --help', (t) => {
  const bash = findGitBash();
  if (!bash) { t.skip('Git Bash 不可用'); return; }
  const result = spawnSync(bash, ['build-windows.sh', '--help'], {
    encoding: 'utf8', timeout: 15000, windowsHide: true,
    cwd: path.join(root, 'windows', 'native-source')
  });
  assert.equal(result.status, 0, `${result.stdout}\n${result.stderr}`);
  assert.match(result.stdout, /^#!\/usr\/bin\/env bash\r?\n/u);
  assert.match(result.stdout, /bash windows\/native-source\/build-windows\.sh --skip-tests/u);
  assert.doesNotMatch(result.stdout, /\[build-windows\].*(?:构建|building)/iu);
  assert.equal(result.stderr, '');
});

test('缺失宿主的发布入口不会回退调用仓库开发文件', { skip: process.platform !== 'win32' }, async (t) => {
  const releaseDirectory = path.join(root, 'release');
  await mkdir(releaseDirectory, { recursive: true });
  const directory = await mkdtemp(path.join(releaseDirectory, 'launcher-missing-host-'));
  t.after(() => rm(directory, { recursive: true, force: true, maxRetries: 10, retryDelay: 100 }));
  for (const [sourceDirectory, name] of [
    ['node-scripts', 'start-windows-node-debug.cmd'],
    ['native-scripts', 'start-windows-debug.cmd']
  ]) {
    const launcher = path.join(directory, name);
    await copyFile(path.join(root, 'windows', sourceDirectory, name), launcher);
    // --help 即使在旧回退行为重新出现时也只做只读检查，绝不启动客户端。
    const result = spawnSync(process.env.ComSpec || 'cmd.exe', ['/d', '/s', '/c', `"${launcher}" --help`], {
      encoding: 'utf8', timeout: 15000, windowsHide: true, windowsVerbatimArguments: true,
      cwd: tmpdir(), env: { ...process.env, CXPLUS_NO_LOG_FILE: '1' }
    });
    assert.equal(result.status, 9009, `${name}: ${result.stdout}\n${result.stderr}`);
    assert.doesNotMatch(result.stdout, /--capabilities/u, '缺失包文件时不得输出开发宿主的帮助');
    assert.deepEqual((await readdir(directory)).filter((entry) => entry !== 'start-windows-node-debug.cmd' && entry !== 'start-windows-debug.cmd'), []);
  }
});

test('浏览器扩展入口按本机平台构建，保持和原生宿主入口独立', async () => {
  const browser = await readFile(path.join(root, 'build-browser.sh'), 'utf8');
  const browserCmd = await readFile(path.join(root, 'build-browser.cmd'), 'utf8');
  const browserPs = await readFile(path.join(root, 'build-browser.ps1'), 'utf8');
  assert.match(browser, /^#!\/usr\/bin\/env bash\n/u);
  assert.match(browser, /npm run build/u);
  assert.match(browser, /dist/u);
  assert.match(browser, /22\.12/u);
  assert.match(browser, /WSL\/Linux Node\.js/u);
  assert.match(browser, /NPM_PATH=/u);
  assert.match(browserCmd, /powershell\.exe.*"%~dp0build-browser\.ps1"/iu);
  assert.match(browserPs, /process\.platform.*win32/su);
  assert.match(browserPs, /npm\.cmd/u);
  assert.match(browserPs, /dist\/manifest\.json/u);
  assert.doesNotMatch(browserCmd + browserPs, /\bwsl\.exe\b|\bbash\.exe\b/u);
  const entries = await readdir(root);
  assert.equal(entries.includes('build.sh'), false, 'build.sh 应改名为 build-browser.sh');
  assert.equal(entries.includes('build-browser.sh'), true);
  for (const name of [
    'windows/native-source/build-windows.cmd',
    'windows/node-source/build-windows-node.cmd',
    'windows/share-file/README.md'
  ]) {
    assert.equal((await readFile(path.join(root, name))).length > 0, true, `缺少 ${name}`);
  }
});

test('Windows 专用文件归入三目录，插件构建继续使用原位共享源码与 dist', async () => {
  const entries = await readdir(root);
  assert.equal(entries.some((name) => /^(?:build|start)-windows.*\.(?:cmd|sh)$/u.test(name)), false,
    'Windows 专用启动和构建脚本必须迁入 windows');
  assert.equal(entries.includes('build.windows.mjs'), false);
  const windowsEntries = await readdir(path.join(root, 'windows'));
  assert.equal(windowsEntries.includes('host'), false);
  assert.equal(windowsEntries.includes('native'), false);
  for (const directory of ['node-source', 'native-source', 'native-scripts', 'node-scripts', 'share-file']) {
    assert.equal(windowsEntries.includes(directory), true, `缺少 ${directory}`);
  }
  const browserBuild = await readFile(path.join(root, 'build.mjs'), 'utf8');
  assert.match(browserBuild, /src\/index\.ts/u);
  assert.match(browserBuild, /const outDir\s*=\s*ordinaryNative\s*\?\s*'dist-native-ordinary'\s*:\s*'dist'/u);
  assert.doesNotMatch(browserBuild, /windows\/(?:node-source|native-source|share-file)/u);
  assert.equal((await readFile(path.join(root, 'src/index.ts'))).length > 0, true);
  const packageJson = JSON.parse(await readFile(path.join(root, 'package.json'), 'utf8'));
  assert.equal(packageJson.scripts.build, 'node build.mjs');
});
test('windows 脚本保持纯 ASCII，避免控制台/PS 5.1 解码乱码', async () => {
  const directories = ['windows/native-source', 'windows/native-scripts', 'windows/node-source', 'windows/node-scripts', 'windows/share-file'];
  const extensions = ['.cmd', '.ps1', '.vbs'];
  for (const directory of directories) {
    let entries;
    try {
      entries = await readdir(path.join(root, directory), { withFileTypes: true });
    } catch {
      continue;
    }
    for (const entry of entries) {
      if (!entry.isFile()) continue;
      const extension = extensions.find((ext) => entry.name.endsWith(ext));
      if (!extension) continue;
      const bytes = await readFile(path.join(root, directory, entry.name));
      assert.equal(bytes.filter((value) => value > 127).length, 0,
        `${directory}/${entry.name} 必须保持纯 ASCII（中文会按 ANSI 解码成乱码）`);
      if (extension === '.cmd') {
        assert.equal(bytes.includes(13), false, `${directory}/${entry.name} 必须使用 LF 换行`);
      }
    }
  }
});

