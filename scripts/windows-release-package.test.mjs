import test from 'node:test';
import assert from 'node:assert/strict';
import { spawn, spawnSync } from 'node:child_process';
import { once } from 'node:events';
import { promises as fs } from 'node:fs';
import os from 'node:os';
import path from 'node:path';

const root = path.resolve('.');
const packageScript = path.join(root, 'windows', 'share-file', 'package-windows.mjs');
const multiShortcuts = [
  ['start-windows', 'choose'],
  ['start-windows-silent', 'auto'],
  ['start-windows-silent-no-full-scan', 'common'],
].flatMap(([stem, mode]) => [[stem + '.cmd', mode], [stem + '-debug.cmd', mode]]);
const multiRuntimeFiles = [
  'chaoxing_plus.exe', 'chaoxing_plus.com',
  'assets/windows-bootstrap.js', 'assets/chaoxing-plus.windows.js', 'assets/trampoline.js',
  'assets/vendor/sweetalert2.min.css',
  'winmm-proxy.dll', 'wininet-proxy.dll', 'crypt32-proxy.dll',
  'iphlpapi-proxy.dll', 'oleacc-proxy.dll', 'package-to-single/chaoxing_plus.exe'
];

function runPackager(args) {
  return spawnSync(process.execPath, [packageScript, ...args], {
    encoding: 'utf8', timeout: 300000, windowsHide: true
  });
}

async function writeFixtureFile(filePath, content) {
  await fs.mkdir(path.dirname(filePath), { recursive: true });
  await fs.writeFile(filePath, content, 'utf8');
}

async function createFixture() {
  const directory = await fs.mkdtemp(path.join(os.tmpdir(), 'cx-release-fixture-'));
  const dist = path.join(directory, 'dist-windows');
  for (const name of ['windows-bootstrap.js', 'chaoxing-plus.windows.js', 'trampoline.js']) {
    await writeFixtureFile(path.join(dist, name), `// ${name}\n`);
  }
  await writeFixtureFile(path.join(dist, 'vendor', 'sweetalert2.min.css'), '/* css */\n');
  await writeFixtureFile(path.join(dist, 'package-manifest.json'), '{"version":"9.9.9"}\n');

  const configExample = path.join(directory, 'config.example.json');
  await writeFixtureFile(configExample, '{"settings":{"common.settings.windows-panel-theme":"pink"}}\n');
  const verifier = path.join(root, 'windows', 'share-file', 'verify-release.mjs');
  const exe = path.join(directory, 'chaoxing_plus.exe');
  await fs.writeFile(exe, Buffer.from('MZ fake native host'));
  const multiDir = path.join(directory, 'multi-build');
  for (const relative of multiRuntimeFiles) {
    await writeFixtureFile(path.join(multiDir, relative), `fixture multi runtime ${relative}\n`);
  }
  await writeFixtureFile(path.join(multiDir, 'debug-test.exe'), 'not a release runtime\n');
  await writeFixtureFile(path.join(multiDir, 'package-to-single', 'stale-wrapper.exe'), 'not a release runtime\n');
  return { directory, dist, configExample, verifier, exe, multiDir };
}

test('已下线的宿主不能通过旧参数打包，缺失原生 EXE 也不回退', async (t) => {
  const fixture = await createFixture();
  t.after(() => fs.rm(fixture.directory, { recursive: true, force: true }));
  const out = path.join(fixture.directory, 'out');
  const args = ['--dist-dir', fixture.dist, '--out', out, '--version', '9.9.9'];
  for (const flag of ['--with-node', '--skip-native', '--runtime-exe', '--host-dir', '--launcher']) {
    const result = runPackager([...args, '--exe', fixture.exe, flag, 'unused']);
    assert.equal(result.status, 2, flag);
    assert.ok(result.stderr.includes('未知参数：' + flag), result.stderr);
  }
  const missing = runPackager([...args, '--exe', path.join(fixture.directory, 'missing.exe')]);
  assert.equal(missing.status, 2);
  assert.match(missing.stderr, /缺少原生 EXE/u);
  await assert.rejects(fs.access(out), {code: 'ENOENT'});
});

test('发布包保留 GUI 主程序、Console 辅助入口和明确列出的多文件运行资源', async (t) => {
  const fixture = await createFixture();
  t.after(() => fs.rm(fixture.directory, { recursive: true, force: true }));
  const out = path.join(fixture.directory, 'out-variants');
  const result = runPackager([
    '--dist-dir', fixture.dist,
    '--config-example', fixture.configExample,
    '--verifier', fixture.verifier,
    '--exe', fixture.exe,
    '--multi-dir', fixture.multiDir,
    '--out', out,
    '--name', 'variant-package',
    '--version', '9.9.9'
  ]);
  assert.equal(result.status, 0, result.stderr || result.stdout);
  const packageRoot = out;
  assert.equal(await fs.readFile(path.join(packageRoot, 'single-file', 'chaoxing_plus.exe'), 'utf8'), 'MZ fake native host');
  for (const relative of multiRuntimeFiles) {
    assert.equal(await fs.readFile(path.join(packageRoot, 'multi-file', relative), 'utf8'), `fixture multi runtime ${relative}\n`);
  }
  await assert.rejects(fs.access(path.join(packageRoot, 'multi-file', 'debug-test.exe')));
  await assert.rejects(fs.access(path.join(packageRoot, 'multi-file', 'package-to-single', 'stale-wrapper.exe')));
  for (const [name, mode] of multiShortcuts) {
    const source = await fs.readFile(path.join(packageRoot, 'multi-file', name), 'utf8');
    const debug = name.includes('debug');
    assert.match(source, debug ? /chaoxing_plus\.com/u : /chaoxing_plus\.exe/u,
      `${name} 必须指向${debug ? ' Console 辅助' : ' GUI'}入口`);
    assert.doesNotMatch(source, debug ? /chaoxing_plus\.exe/u : /chaoxing_plus\.com/u, `${name} 不得混用入口`);
    const command = '"%CXPLUS_EXE%" --open-local-client ' + mode;
    assert.ok(source.split(/\r?\n/u).includes(debug ? command + ' --console' : 'start "" ' + command), name);
    if (!debug) assert.doesNotMatch(source.split(/^:local_client\r?$/mu).at(-1), /\bpause\b/iu, name);
    assert.doesNotMatch(source, /--(?:stage-boot|silent-scenario|self-destruct)/u, name);
    if (mode !== 'choose') assert.doesNotMatch(source, /%\*|CXPLUS_SCRIPT_BOOTSTRAP/u, name);
  }
  const info = JSON.parse(await fs.readFile(path.join(packageRoot, 'release-info.json'), 'utf8'));
  assert.deepEqual(info.variants, {
    'single-file': { directory: 'single-file', executable: 'single-file/chaoxing_plus.exe', subsystem: 'windows' },
    'multi-file': {
      directory: 'multi-file', executable: 'multi-file/chaoxing_plus.exe',
      consoleHelper: 'multi-file/chaoxing_plus.com', packageToSingle: 'multi-file/package-to-single/chaoxing_plus.exe',
      assetsDir: 'multi-file/assets', subsystem: 'windows'
    }
  });
  const multiInfo = JSON.parse(await fs.readFile(path.join(packageRoot, 'multi-file', 'release-info.json'), 'utf8'));
  assert.deepEqual(multiInfo.entrypoints, {
    native: 'chaoxing_plus.exe', consoleHelper: 'chaoxing_plus.com', packageToSingle: 'package-to-single/chaoxing_plus.exe'
  });
  assert.equal(multiInfo.assetsDir, 'assets');
  assert.equal(multiInfo.subsystem, 'windows');
  const verify = spawnSync(process.execPath, [path.join(packageRoot, 'multi-file', 'verify-release.mjs')], {
    encoding: 'utf8', timeout: 60000, windowsHide: true, cwd: path.join(packageRoot, 'multi-file')
  });
  assert.equal(verify.status, 0, `${verify.stdout}\n${verify.stderr}`);
});

test('多文件构建缺少任一运行文件时拒绝打包且保留原输出', async (t) => {
  const fixture = await createFixture();
  t.after(() => fs.rm(fixture.directory, { recursive: true, force: true }));
  const out = path.join(fixture.directory, 'incomplete-package');
  const sentinel = path.join(out, 'keep.txt');
  await writeFixtureFile(sentinel, 'user-owned');
  for (const relative of multiRuntimeFiles) {
    const target = path.join(fixture.multiDir, relative);
    const bytes = await fs.readFile(target);
    await fs.rm(target);
    const result = runPackager([
      '--dist-dir', fixture.dist, '--exe', fixture.exe,
      '--multi-dir', fixture.multiDir, '--out', out, '--version', '9.9.9'
    ]);
    assert.equal(result.status, 2, `${relative}: ${result.stderr || result.stdout}`);
    assert.ok(result.stderr.includes(`多文件构建缺少运行文件：${relative}`), result.stderr);
    assert.equal(await fs.readFile(sentinel, 'utf8'), 'user-owned');
    await fs.writeFile(target, bytes);
  }
});

test('未生成多文件构建时只发布 single-file GUI EXE', async (t) => {
  const fixture = await createFixture();
  t.after(() => fs.rm(fixture.directory, { recursive: true, force: true }));
  const out = path.join(fixture.directory, 'single-package');
  const result = runPackager([
    '--dist-dir', fixture.dist, '--exe', fixture.exe,
    '--multi-dir', path.join(fixture.directory, 'missing-multi'), '--out', out,
    '--version', '9.9.9'
  ]);
  assert.equal(result.status, 0, result.stderr || result.stdout);
  const info = JSON.parse(await fs.readFile(path.join(out, 'release-info.json'), 'utf8'));
  assert.deepEqual(info.entrypoints, { native: 'single-file/chaoxing_plus.exe' });
  assert.deepEqual(Object.keys(info.variants), ['single-file']);
  await assert.rejects(fs.access(path.join(out, 'multi-file')));
});

test('禁用 multi 后保留的用户文件和嵌套空目录不触发多文件发布', async (t) => {
  const fixture = await createFixture();
  t.after(() => fs.rm(fixture.directory, { recursive: true, force: true }));
  for (const relative of multiRuntimeFiles) await fs.rm(path.join(fixture.multiDir, relative));
  const extra = path.join(fixture.multiDir, 'user-notes.txt');
  const empty = path.join(fixture.multiDir, 'user-owned', 'nested-empty');
  await fs.writeFile(extra, 'user-owned content\n');
  await fs.mkdir(empty, { recursive: true });
  const out = path.join(fixture.directory, 'disabled-multi-package');
  const result = runPackager([
    '--dist-dir', fixture.dist, '--exe', fixture.exe,
    '--multi-dir', fixture.multiDir, '--out', out, '--version', '9.9.9'
  ]);
  assert.equal(result.status, 0, result.stderr || result.stdout);
  const info = JSON.parse(await fs.readFile(path.join(out, 'release-info.json'), 'utf8'));
  assert.deepEqual(info.entrypoints, { native: 'single-file/chaoxing_plus.exe' });
  assert.deepEqual(Object.keys(info.variants), ['single-file']);
  await assert.rejects(fs.access(path.join(out, 'multi-file')));
  assert.equal(await fs.readFile(extra, 'utf8'), 'user-owned content\n');
  assert.deepEqual(await fs.readdir(empty), [], 'the retained empty directory is untouched');
  assert.equal(await fs.readFile(path.join(fixture.multiDir, 'debug-test.exe'), 'utf8'), 'not a release runtime\n');
  assert.equal(await fs.readFile(path.join(fixture.multiDir, 'package-to-single', 'stale-wrapper.exe'), 'utf8'), 'not a release runtime\n');
});

test('发布打包拒绝包含本地调试注入日志的构建', async (t) => {
  const fixture = await createFixture();
  t.after(() => fs.rm(fixture.directory, { recursive: true, force: true }));
  await writeFixtureFile(path.join(fixture.dist, 'package-manifest.json'), '{"version":"9.9.9","features":{"injectionLog":true}}\n');
  const result = runPackager([
    '--dist-dir', fixture.dist,
    '--config-example', fixture.configExample,
    '--verifier', fixture.verifier,
    '--exe', fixture.exe,
    '--multi-dir', fixture.multiDir,
    '--out', path.join(fixture.directory, 'out-debug'),
    '--name', 'debug-package',
    '--version', '9.9.9'
  ]);
  assert.equal(result.status, 2, result.stderr || result.stdout);
  assert.match(result.stderr, /injectionLog/u);
  assert.match(result.stderr, /build:windows -- --release/u);
});
test('发布打包拒绝与发布版本不一致的 dist 构建', async (t) => {
  const fixture = await createFixture();
  t.after(() => fs.rm(fixture.directory, { recursive: true, force: true }));
  await writeFixtureFile(path.join(fixture.dist, 'package-manifest.json'), '{"version":"9.9.8"}\n');
  const result = runPackager([
    '--dist-dir', fixture.dist,
    '--config-example', fixture.configExample,
    '--verifier', fixture.verifier,
    '--exe', fixture.exe,
    '--multi-dir', fixture.multiDir,
    '--out', path.join(fixture.directory, 'out-stale'),
    '--name', 'stale-package',
    '--version', '9.9.9'
  ]);
  assert.equal(result.status, 2, result.stderr || result.stdout);
  assert.match(result.stderr, /9\.9\.8/u);
  assert.match(result.stderr, /不一致/u);
  assert.match(result.stderr, /build:windows/u);
});

test('本地打包入口与发布目录仍有明确约定', async () => {
  const packageJson = JSON.parse(await fs.readFile(path.join(root, 'package.json'), 'utf8'));
  assert.equal(packageJson.scripts['release:windows'], 'node windows/share-file/package-windows.mjs');
  assert.equal(packageJson.scripts['build:native'].includes('windows/native-source/build-windows.ps1'), true);
  assert.equal(packageJson.scripts['build:native'].includes('-BuildConsole'), true);

  const gitignore = await fs.readFile(path.join(root, '.gitignore'), 'utf8');
  assert.match(gitignore, /^release\/$/mu);
  assert.match(gitignore, /^\/\.data\/$/mu, '原生宿主默认 .data 目录必须被忽略');
  assert.match(gitignore, /^release-ci\/$/mu, 'CI 冒烟输出目录必须被忽略');
});

test('原生构建脚本保持 ASCII 且不依赖 PowerShell 模块自动加载', async () => {
  const bytes = await fs.readFile(path.join(root, 'windows', 'native-source', 'build-windows.ps1'));
  for (const byte of bytes) {
    assert.equal(byte <= 0x7f, true, 'build-windows.ps1 必须保持纯 ASCII（Windows PowerShell 5.1 按 ANSI 解析无 BOM .ps1）');
  }
  const source = bytes.toString('utf8');
  // 曾出现 Get-FileHash 在部分启动环境下 CommandNotFound 导致构建误报失败；改用系统 certutil 输出摘要。
  assert.match(source, /certutil\.exe -hashfile \$hostExe SHA256/u);
  assert.doesNotMatch(source, /Get-FileHash/u);
  assert.match(source, /if \(\$BuildTests\)/u);
  assert.match(source, /\[switch\]\$BuildConsole/u);
  assert.match(source, /if \(\$BuildConsole\)/u);
  assert.match(source, /SUBSYSTEM:WINDOWS,6\.01/u);
  assert.match(source, /SUBSYSTEM:CONSOLE,6\.01/u);
  assert.match(source, /chaoxing_plus\.com/u);
  assert.match(source, /console-launcher\.c/u);
  assert.match(source, /package-launcher\.c/u);
  assert.match(source, /CX_MULTI_FILE_BUILD/u);
  assert.match(source, /Join-Path \$release 'single-file'/u);
  assert.match(source, /Join-Path \$release 'multi-file'/u);
  assert.match(source, /singleFileExe/u);
  assert.match(source, /package-to-single/u);
  const packageJson = JSON.parse(await fs.readFile(path.join(root, 'package.json'), 'utf8'));
  assert.equal(packageJson.scripts['build:native'], 'powershell -NoProfile -ExecutionPolicy Bypass -File windows/native-source/build-windows.ps1 -BuildTests -BuildConsole');
});

test('原生发布只生成运行目录并清理旧文档和 ZIP，保留其他文件', async (t) => {
  const fixture = await createFixture();
  t.after(() => fs.rm(fixture.directory, { recursive: true, force: true }));
  const out = path.join(fixture.directory, 'native-only');
  await writeFixtureFile(path.join(out, 'multi-file', 'README.md'), 'legacy generated readme');
  await writeFixtureFile(path.join(out, 'multi-file', 'docs', 'windows.md'), 'legacy generated docs');
  const archive = path.join(fixture.directory, 'native-only.zip');
  await writeFixtureFile(archive, 'legacy generated archive');
  const unrelatedArchive = path.join(fixture.directory, 'user-backup.zip');
  await writeFixtureFile(unrelatedArchive, 'preserve unrelated archive');
  const holder = spawn(process.execPath, ['-e', 'process.stdin.resume()'], {
    cwd: path.join(out, 'multi-file'), windowsHide: true, stdio: ['pipe', 'ignore', 'ignore']
  });
  await once(holder, 'spawn');
  let result;
  try { result = spawnSync(process.execPath, [packageScript,
    '--dist-dir', fixture.dist,
    '--config-example', fixture.configExample,
    '--verifier', fixture.verifier,
    '--exe', fixture.exe,
    '--multi-dir', fixture.multiDir,
    '--out', out,
    '--name', 'native-only',
    '--version', '9.9.9'
  ], { encoding: 'utf8', timeout: 300000, windowsHide: true });
  } finally {
    const closed = once(holder, 'close');
    holder.stdin.end();
    await closed;
  }
  assert.equal(result.status, 0, result.stderr || result.stdout);
  const packageRoot = out;
  assert.equal(JSON.parse(result.stdout).packageRoot, out);
  assert.equal(JSON.parse(result.stdout).archive, null);
  await assert.rejects(fs.access(archive), { code: 'ENOENT' });
  await assert.rejects(fs.access(path.join(out, 'multi-file', 'docs')), { code: 'ENOENT' });
  await assert.rejects(fs.access(path.join(out, 'multi-file', 'README.md')), { code: 'ENOENT' });
  assert.equal(await fs.readFile(unrelatedArchive, 'utf8'), 'preserve unrelated archive');
  const files = [];
  async function walk(directory) {
    for (const entry of await fs.readdir(directory, { withFileTypes: true })) {
      const absolute = path.join(directory, entry.name);
      if (entry.isDirectory()) await walk(absolute);
      else files.push(path.relative(packageRoot, absolute).split(path.sep).join('/'));
    }
  }
  await walk(packageRoot);
  assert.equal(files.some((name) => name.endsWith('.md') || name.endsWith('.zip') || name.includes('/docs/')), false);
  for (const expected of ['single-file/chaoxing_plus.exe', ...multiRuntimeFiles.map((relative) => `multi-file/${relative}`), 'verify-release.mjs', 'release-info.json', 'SHA256SUMS.txt', 'multi-file/windows/share-file/config.example.json', 'multi-file/start-windows.cmd', 'multi-file/start-windows-debug.cmd', 'multi-file/verify-release.mjs', 'multi-file/SHA256SUMS.txt']) {
    assert.equal(files.includes(expected), true, `默认包缺少 ${expected}`);
  }
  assert.deepEqual(files.filter((name) => name.startsWith('multi-file/') && name.endsWith('.cmd')).sort(),
    multiShortcuts.map(([name]) => 'multi-file/' + name).sort(), '多文件变体应包含三组本机启动入口');
  assert.deepEqual(await fs.readdir(path.join(packageRoot, 'single-file')), ['chaoxing_plus.exe']);
  assert.equal(files.includes('chaoxing_plus.exe'), false, '原生发布根目录不再放兼容 EXE');
  for (const forbidden of ['start-windows-node.cmd', 'start-windows-node-silent.cmd', 'runtime/node.exe']) {
    assert.equal(files.includes(forbidden), false, `默认包不得包含 ${forbidden}`);
  }
  assert.equal(files.some((name) => name.startsWith('windows/node-source/')), false, '默认包不得包含 Node 宿主闭包');
  assert.equal(files.some((name) => name.startsWith('dist-windows/')), false, '默认包不得包含 Node 注入资源');
  const info = JSON.parse(await fs.readFile(path.join(packageRoot, 'release-info.json'), 'utf8'));
  assert.equal(info.nodeHost, false);
  assert.deepEqual(info.entrypoints, {
    native: 'single-file/chaoxing_plus.exe', nativeMulti: 'multi-file/chaoxing_plus.exe',
    nativeConsole: 'multi-file/chaoxing_plus.com', nativePackage: 'multi-file/package-to-single/chaoxing_plus.exe'
  });
  assert.equal(info.assetsDir, '');
  assert.equal(info.runtime, '');
  assert.equal(files.includes('winmm-proxy.dll'), false, '根目录不应放置多文件变体的代理');
  assert.equal(files.includes('multi-file/winmm-proxy.dll'), true, '多文件变体必须携带代理侧文件');
  assert.equal(files.some((name) => name.startsWith('hook/')), false, '不应出现 hook 代理目录');
  assert.equal(info.proxyDir, undefined, 'release-info 不再声明外部代理目录');
  const verify = spawnSync(process.execPath, [path.join(packageRoot, 'verify-release.mjs')], {
    encoding: 'utf8', timeout: 60000, windowsHide: true, cwd: packageRoot
  });
  assert.equal(verify.status, 0, verify.stderr || verify.stdout);
  await fs.appendFile(path.join(out, 'single-file', 'chaoxing_plus.exe'), 'changed');
  const changed = spawnSync(process.execPath, [path.join(packageRoot, 'verify-release.mjs')], {
    encoding: 'utf8', timeout: 60000, windowsHide: true, cwd: packageRoot
  });
  assert.equal(changed.status, 1, changed.stderr || changed.stdout);
  assert.match(changed.stderr, /chaoxing_plus\.exe/u);
});

test('原生发布拒绝覆盖源码或带无关文件的输出目录', async (t) => {
  const fixture = await createFixture();
  t.after(() => fs.rm(fixture.directory, { recursive: true, force: true }));
  const sentinel = path.join(fixture.directory, 'keep.txt');
  await fs.writeFile(sentinel, 'user-owned');
  const result = runPackager(['--dist-dir', fixture.dist, '--exe', fixture.exe,
    '--multi-dir', fixture.multiDir, '--out', fixture.directory, '--version', '9.9.9']);
  assert.equal(result.status, 2, result.stderr || result.stdout);
  assert.equal(await fs.readFile(sentinel, 'utf8'), 'user-owned');
  assert.equal(await fs.readFile(fixture.exe, 'utf8'), 'MZ fake native host');
  for (const name of ['../user-backup', '..\\user-backup', 'C:backup']) {
    const unsafeName = runPackager(['--dist-dir', fixture.dist, '--exe', fixture.exe,
      '--multi-dir', fixture.multiDir, '--out', path.join(fixture.directory, 'safe-output'), '--version', '9.9.9', '--name', name]);
    assert.equal(unsafeName.status, 2, unsafeName.stderr || unsafeName.stdout);
    assert.match(unsafeName.stderr, /原生发布名称不能包含路径/u);
    assert.equal(await fs.readFile(sentinel, 'utf8'), 'user-owned');
  }
});

test('原生单文件发布保留构建产物与应用图标', async (t) => {
  const native = path.join(root, 'windows/native-build/release/single-file/chaoxing_plus.exe');
  try { await fs.access(native); } catch { return t.skip('Native build is not present'); }
  const image = await fs.readFile(native);
  assert.deepEqual(image, await fs.readFile(path.join(root, 'windows/native-build/bin/chaoxing_plus.exe')));
  const icon = await fs.readFile(path.join(root, 'windows/share-file/assets/app-icon.ico'));
  const count = icon.readUInt16LE(4);
  assert.ok(count > 0);
  for (let i = 0; i < count; i++) {
    const entry = 6 + i * 16;
    const length = icon.readUInt32LE(entry + 8);
    const offset = icon.readUInt32LE(entry + 12);
    assert.ok(length && offset + length <= icon.length);
    assert.ok(image.includes(icon.subarray(offset, offset + length)), 'missing icon image ' + i);
  }
});
