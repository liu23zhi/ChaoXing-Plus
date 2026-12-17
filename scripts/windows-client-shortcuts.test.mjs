import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { copyFile, mkdir, mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import test from 'node:test';

const shortcuts = [
  ['start-windows', 'choose'],
  ['start-windows-silent', 'auto'],
  ['start-windows-silent-no-full-scan', 'common'],
].flatMap(([stem, mode]) => [false, true].map(debug => ({
  name: stem + (debug ? '-debug.cmd' : '.cmd'),
  args: ['--open-local-client', mode, ...(debug ? ['--console'] : [])],
  debug,
})));
const source = name => new URL('../windows/native-scripts/' + name, import.meta.url);

test('六个无参客户端入口按三组配对，调试版只增加控制台输出', async () => {
  for (const { name, args } of shortcuts) {
    const cmd = await readFile(source(name), 'utf8');
    const calls = cmd.split(/\r?\n/u).filter(line => line.includes('--open-local-client'));
    assert.deepEqual(calls.map(line => line.trim().split(/\s+/u)), [['"%CXPLUS_EXE%"', ...args]], name);
  }
});

test('CMD 无参双击只调用一次原生入口，保留输出和退出码', {
  skip: process.platform !== 'win32',
}, async t => {
  const root = await mkdtemp(join(tmpdir(), 'cx-shortcuts-'));
  t.after(() => rm(root, { recursive: true, force: true, maxRetries: 5, retryDelay: 100 }));
  const bin = join(root, '本地 测试');
  await mkdir(bin);
  // Match the GUI host's subsystem. The only executable in this folder records
  // argv and exits without opening a client or accessing an installation.
  await writeFile(join(bin, 'Probe.cs'), String.raw`
using System;
using System.IO;
public class Probe {
    public static int Main(string[] args) {
        File.AppendAllText(Environment.GetEnvironmentVariable("CX_PROBE_FILE"), String.Join("|", args) + "\n");
        if (Array.IndexOf(args, "--console") >= 0) Console.WriteLine("fixture-debug-output");
        return Int32.Parse(Environment.GetEnvironmentVariable("CX_PROBE_EXIT"));
    }
}`);
  const build = spawnSync('powershell.exe', [
    '-NoProfile', '-NonInteractive', '-Command',
    "$ErrorActionPreference = 'Stop'; Add-Type -Path ./Probe.cs -OutputAssembly ./chaoxing_plus.exe -OutputType WindowsApplication",
  ], { cwd: bin, encoding: 'utf8', windowsHide: true, timeout: 30000 });
  assert.ifError(build.error);
  assert.equal(build.status, 0, build.stdout + build.stderr);

  for (const { name, args, debug } of shortcuts) {
    const launcher = join(bin, name);
    await copyFile(source(name), launcher);
    for (const code of [0, 1, 37]) {
      const capture = join(root, name + '.' + code);
      const result = spawnSync(process.env.ComSpec || 'cmd.exe', ['/d', '/s', '/c', '""' + launcher + '""'], {
        cwd: root, encoding: 'utf8', windowsHide: true, windowsVerbatimArguments: true, timeout: 10000,
        env: {
          ...process.env, CXPLUS_NO_PAUSE: '1', CXPLUS_SCRIPT_BOOTSTRAP_B64: '',
          CX_PROBE_FILE: capture, CX_PROBE_EXIT: String(code),
        },
      });
      assert.ifError(result.error);
      assert.equal(result.status, code, name + '\n' + result.stdout + result.stderr);
      assert.equal(await readFile(capture, 'utf8'), args.join('|') + '\n', name);
      if (debug) assert.match(result.stdout, /fixture-debug-output/u, name);
    }
  }
});
