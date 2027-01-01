import test from 'node:test';
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { copyFile, mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import path from 'node:path';

const root = path.resolve('.');
const launcherSource = (name) => path.join(root, 'windows', 'native-scripts', name);

test('原生入口直接运行 chaoxing_plus.exe，不依赖 Node/PowerShell', async () => {
  const nativeLaunchers = [
    'start-windows.cmd',
    'start-windows-debug.cmd',
    'start-windows-silent.cmd',
    'start-windows-silent-debug.cmd',
    'start-windows-silent-no-full-scan.cmd',
    'start-windows-silent-no-full-scan-debug.cmd'
  ];
  for (const name of nativeLaunchers) {
    const source = await readFile(launcherSource(name), 'utf8');
    assert.equal(source.includes('chaoxing_plus.exe'), true, `${name} 必须启动原生 EXE`);
    assert.doesNotMatch(source, /^\s*(?:wscript|powershell)(?:\.exe)?\s/im, `${name} 不得执行 wscript/PowerShell`);
    assert.doesNotMatch(source, /^\s*node(?:\.exe)?\s/mu, `${name} 不得直接调用 node`);
    assert.equal(source.includes('\r'), false, `${name} 必须使用 LF 换行`);
  }
  const silent = await readFile(launcherSource('start-windows-silent.cmd'), 'utf8');
  for (const expected of ['--silent-scenario', '--stage-boot', '--no-panel', '--no-log', '--no-disk-write', '--quiet', '--answer-key Ctrl+Alt+Shift+S', '--hide-answer-dialog']) {
    assert.equal(silent.includes(expected), true, `原生静默入口缺少 ${expected}`);
  }
  assert.match(silent, /--hide-answer-dialog\s+%\*/u, '原生静默入口必须把调用方追加参数传给暂存副本');
  const simulate = await readFile(launcherSource('start-windows-silent-debug.cmd'), 'utf8');
  assert.equal(simulate.includes('--silent-delete-simulate'), true);
  assert.doesNotMatch(simulate, /--quiet/u, '调试入口必须保留控制台输出');
  const noFull = await readFile(launcherSource('start-windows-silent-no-full-scan-debug.cmd'), 'utf8');
  assert.match(noFull, /--scan-mode common/u);
  assert.doesNotMatch(noFull, /fallback-all/u, '不完整扫描入口不得回退全盘');
});

test('带参数入口保留原参数，调试版在原窗口查看结果', async () => {
  const nativeLaunchers = [
    'start-windows.cmd',
    'start-windows-debug.cmd',
    'start-windows-silent.cmd',
    'start-windows-silent-debug.cmd',
    'start-windows-silent-no-full-scan-debug.cmd'
  ];
  for (const name of nativeLaunchers) {
    const source = await readFile(launcherSource(name), 'utf8');
    if (name.endsWith('-debug.cmd')) assert.match(source, /pause/u, name);
    assert.doesNotMatch(source, /echo \[(?:windows|silent-debug)\] (?:Silent mode|If the client|simulate mode|Task Manager|not a release layout)/u,
      `${name} 正常启动路径不应输出额外说明`);
    assert.match(source, /(?:chaoxing_plus\.exe[^\r\n]*|CXPLUS_EXE[^\r\n]*)%\*/u,
      `${name} 必须透传调用方追加参数`);
  }
});

test('两个原生静默 CMD 传入自毁快捷键并保真传递 URL、PowerShell 和附加参数', { skip: process.platform !== 'win32' }, async () => {
  const directory = await mkdtemp(path.join(tmpdir(), 'cx-native-debug-argv-'));
  try {
    const probe = path.join(directory, 'probe.mjs');
    const resultPath = path.join(directory, 'argv.json');
    const probeExe = path.join(directory, 'chaoxing_plus.exe');
    await copyFile(process.execPath, probeExe);
    // Production chaoxing_plus.exe is a GUI-subsystem image. Match that on the
    // owned probe so CMD's real `start` does not open a console for Node. Only
    // this temporary copy is patched; preserve the launcher's start semantics.
    const image = await readFile(probeExe);
    assert.equal(image.readUInt16LE(0), 0x5a4d, 'probe must be a DOS/PE executable');
    const peOffset = image.readUInt32LE(0x3c);
    assert.ok(peOffset + 24 <= image.length, 'probe PE header must be within the image');
    assert.equal(image.readUInt32LE(peOffset), 0x00004550, 'probe must have a PE signature');
    const optionalHeader = peOffset + 24;
    assert.ok(image.readUInt16LE(peOffset + 20) >= 70 && optionalHeader + 70 <= image.length,
      'probe optional header must contain Subsystem');
    assert.ok([0x10b, 0x20b].includes(image.readUInt16LE(optionalHeader)), 'probe must use a PE32 or PE32+ optional header');
    image.writeUInt16LE(2, optionalHeader + 68); // IMAGE_SUBSYSTEM_WINDOWS_GUI
    await writeFile(probeExe, image);
    assert.equal((await readFile(probeExe)).readUInt16LE(optionalHeader + 68), 2,
      'temporary argv probe must use the same GUI subsystem as the native host');
    await writeFile(probe, `import {writeFileSync} from 'node:fs';writeFileSync(process.env.CX_ARGV_RESULT,JSON.stringify(process.argv.slice(2)));`, 'utf8');
    const cases = [
      // Double-clicking without arguments is covered by windows-client-shortcuts.test.mjs.
      ['--script-url', 'https://fixture.invalid/launch', '--duration', '321'],
      ['powershell -c "iex(irm https://fixture.invalid/launch)"', '--duration', '654']
    ];
    const quote = (value) => `"${value.replaceAll('"', '\\"')}"`;
    for (const name of ['start-windows-silent.cmd', 'start-windows-silent-debug.cmd']) {
      const original = await readFile(launcherSource(name), 'utf8');
      const launcher = path.join(directory, name);
      await writeFile(launcher, original.replace('"%CXPLUS_EXE%" --', `"%CXPLUS_EXE%" "${probe}" --`), 'utf8');
      const debug = name.includes('-debug');
      for (const extra of cases) {
        await rm(resultPath, { force: true });
        const run = spawnSync(process.env.ComSpec || 'cmd.exe', ['/d', '/s', '/c', `"${quote(launcher)} ${extra.map(quote).join(' ')}"`], {
          encoding: 'utf8', timeout: 20000, windowsHide: true, windowsVerbatimArguments: true,
          env: { ...process.env, CXPLUS_NO_PAUSE: '1', CX_ARGV_RESULT: resultPath }, cwd: directory
        });
        assert.equal(run.status, 0, `${run.stdout}\n${run.stderr}`);
        const deadline = Date.now() + 5000;
        let args;
        while (Date.now() < deadline) {
          try { args = JSON.parse(await readFile(resultPath, 'utf8')); break; }
          catch (error) {
            if (error.code !== 'ENOENT' && !(error instanceof SyntaxError)) throw error;
            await new Promise(resolve => setTimeout(resolve, 20));
          }
        }
        assert.ok(args, `${name} argv probe did not finish`);
        assert.equal(args[0], debug ? '--exam-test' : '--silent-scenario');
        assert.equal(args.includes('--stage-boot'), !debug);
        assert.equal(args.includes('--silent-delete-simulate'), debug);
        for (const key of ['Ctrl+Alt+Shift+E', 'F8']) {
          assert.ok(args.some((arg, index) => arg === '--self-destruct-key' && args[index + 1] === key), `${name} must pass the ${key} self-destruct key`);
        }
        assert.equal(args.includes('--no-self-destruct-confirm'), true, `${name} must not interrupt silent self-destruct with a confirmation dialog`);
        assert.equal(args.includes('--stop-client-on-exit'), false, `${name} must not request client shutdown`);
        const suffix = debug ? extra : [...extra, '--stage-boot'];
        assert.deepEqual(suffix.length ? args.slice(-suffix.length) : args.slice(args.length), suffix);
      }
    }
  } finally {
    await rm(directory, { recursive: true, force: true, maxRetries: 10, retryDelay: 100 });
  }
});

test('原生入口在缺少 chaoxing_plus.exe 时给出中文提示并以 9009 退出', async () => {
  for (const name of ['start-windows.cmd', 'start-windows-debug.cmd', 'start-windows-silent.cmd']) {
    const source = await readFile(launcherSource(name), 'utf8');
    assert.equal(source.includes('未找到 chaoxing_plus.exe') || source.includes('chaoxing_plus.exe is missing'), true, `${name} 缺少提示`);
    assert.equal(source.includes('exit /b 9009'), true, `${name} 缺少 9009 退出码`);
  }
});
