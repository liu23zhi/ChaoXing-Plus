import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { existsSync } from 'node:fs';
import { copyFile, mkdir, mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import test from 'node:test';
import { setTimeout as delay } from 'node:timers/promises';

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

test('六个无参客户端入口按三组配对，只有调试版等待程序退出', async () => {
  for (const { name, args, debug } of shortcuts) {
    const cmd = await readFile(source(name), 'utf8');
    const calls = cmd.split(/\r?\n/u).filter(line => line.includes('--open-local-client'));
    const prefix = debug ? [] : ['start', '""'];
    assert.deepEqual(calls.map(line => line.trim().split(/\s+/u)), [[...prefix, '"%CXPLUS_EXE%"', ...args]], name);
    if (!debug) assert.doesNotMatch(cmd.split(/^:local_client\r?$/mu).at(-1), /\bpause\b/iu, name);
  }
});

test('非调试 CMD 先退出而 GUI 继续运行，调试版保留原控制台输出和退出码', {
  skip: process.platform !== 'win32',
}, async t => {
  const root = await mkdtemp(join(tmpdir(), 'cx-shortcuts-'));
  t.after(() => rm(root, { recursive: true, force: true, maxRetries: 5, retryDelay: 100 }));
  const bin = join(root, '本地 测试');
  await mkdir(bin);
  // A non-debug probe can finish only after Node has observed CMD's exit.
  await writeFile(join(bin, 'Probe.cs'), String.raw`
using System;
using System.IO;
public class Probe {
    public static int Main(string[] args) {
        string file = Environment.GetEnvironmentVariable("CX_PROBE_FILE");
        File.AppendAllText(file, String.Join("|", args) + "\n");
        if (Array.IndexOf(args, "--console") >= 0) {
            Console.WriteLine("fixture-debug-output");
        } else {
            if (!System.Threading.SpinWait.SpinUntil(() => File.Exists(file + ".release"), 8000)) return 92;
            File.WriteAllText(file + ".done", "");
        }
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
        // Inherited pipes could keep spawnSync waiting after CMD itself exits.
        stdio: debug ? 'pipe' : 'ignore',
        env: {
          ...process.env, CXPLUS_NO_PAUSE: debug ? '1' : '', CXPLUS_SCRIPT_BOOTSTRAP_B64: '',
          CX_PROBE_FILE: capture, CX_PROBE_EXIT: String(code),
        },
      });
      assert.ifError(result.error);
      if (debug) {
        assert.equal(result.status, code, name + '\n' + result.stdout + result.stderr);
        assert.match(result.stdout, /fixture-debug-output/u, name);
      } else {
        await writeFile(capture + '.release', '');
        assert.equal(result.status, 0, name);
        const deadline = Date.now() + 5000;
        while (!existsSync(capture + '.done') && Date.now() < deadline) await delay(20);
        assert.ok(existsSync(capture + '.done'), name + ' GUI 未在 CMD 退出后响应');
      }
      assert.equal(await readFile(capture, 'utf8'), args.join('|') + '\n', name);
    }
  }
});
