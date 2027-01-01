import test from 'node:test';
import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import fs from 'node:fs/promises';
import os from 'node:os';
import path from 'node:path';

const executable = process.env.CX_NATIVE_SELECTION_EXE;

function parseCaps(stdout) {
  const match = /caps: injectMask=0x([0-9a-f]+) carrierMask=0x([0-9a-f]+) reasons=0x([0-9a-f]+)/iu.exec(stdout);
  assert.ok(match, `缺少 caps 输出：${stdout}`);
  const extra = /manifest=(\d+) elevate=(\d+)/u.exec(stdout);
  return {
    injectMask: Number.parseInt(match[1], 16),
    carrierDisabledMask: Number.parseInt(match[2], 16),
    reasons: Number.parseInt(match[3], 16),
    manifestLevel: extra ? Number.parseInt(extra[1], 10) : null,
    willElevate: extra ? Number.parseInt(extra[2], 10) : null
  };
}

test('packed clients keep dll-proxy selectable while cdp-port stays greyed', { skip: !executable }, async () => {
  const hookDll = path.join(path.dirname(executable), '..', 'hook', 'winmm.dll');
  const directory = await fs.mkdtemp(path.join(os.tmpdir(), 'cxplus-caps-'));
  try {
    // 载体目录相对"宿主自身"的目录扫描，所以探测器也要复制进同一目录。
    const probeHost = path.join(directory, 'probe-host.exe');
    await fs.copyFile(executable, probeHost);
    const hook = path.join(directory, 'hook');
    await fs.mkdir(hook, { recursive: true });
    // selection-tests.exe 导入 VERSION.dll；载体目录只要存在同名代理，dll-proxy 就应可用。
    if (await fs.stat(hookDll).catch(() => null)) {
      await fs.copyFile(hookDll, path.join(hook, 'version.dll'));
    } else {
      await fs.writeFile(path.join(hook, 'version.dll'), 'placeholder');
    }
    const probe = path.join(directory, 'probe.exe');
    await fs.copyFile(executable, probe);

    const plain = spawnSync(probeHost, ['--caps', probe], { encoding: 'utf8', timeout: 15_000, windowsHide: true });
    assert.equal(plain.status, 0, plain.stdout + plain.stderr);
    assert.match(plain.stdout, /embedded=winmm\.dll/u, 'winmm 代理必须内嵌在 EXE 里');
    const plainCaps = parseCaps(plain.stdout);
    assert.equal(plainCaps.injectMask & 0x2, 0, '未加壳客户端可以选择 cdp-port');
    assert.equal(plainCaps.injectMask & 0x4, 0, '有代理 DLL 时 dll-proxy 可选');
    assert.equal(plainCaps.reasons, 0, '没有灰化原因时不显示提示');

    // 把第一个节名改成 .themida，模拟 4.3.0.4 这类加壳客户端。
    const packed = path.join(directory, 'packed.exe');
    await fs.copyFile(executable, packed);
    const handle = await fs.open(packed, 'r+');
    try {
      const header = Buffer.alloc(4096);
      await handle.read(header, 0, header.length, 0);
      const peOffset = header.readUInt32LE(0x3c);
      const sections = header.readUInt16LE(peOffset + 6);
      const optionalSize = header.readUInt16LE(peOffset + 20);
      assert.ok(sections > 0, '测试二进制必须带节表');
      const name = Buffer.alloc(8);
      name.write('.themida', 'ascii');
      await handle.write(name, 0, name.length, peOffset + 24 + optionalSize);
    } finally {
      await handle.close();
    }
    const packedRun = spawnSync(probeHost, ['--caps', packed], { encoding: 'utf8', timeout: 15_000, windowsHide: true });
    assert.equal(packedRun.status, 0, packedRun.stdout + packedRun.stderr);
    assert.match(packedRun.stdout, /embedded=winmm\.dll/u);
    const packedCaps = parseCaps(packedRun.stdout);
    assert.equal(packedCaps.injectMask & 0x2, 0x2, '加壳客户端禁用 cdp-port');
    assert.equal(packedCaps.injectMask & 0x4, 0, '加壳客户端的 dll-proxy 必须仍然可选');
    assert.equal(packedCaps.reasons & 0x1, 0x1, '加壳原因必须记录，供界面提示');
  } finally {
    await fs.rm(directory, { recursive: true, force: true });
  }
});


test('compiled native client selection builds its real hidden controls', { skip: !executable }, () => {
  const result = spawnSync(executable, [], {
    encoding: 'utf8', timeout: 10_000, windowsHide: true
  });
  assert.equal(result.status, 0, result.stdout + result.stderr);
  assert.match(result.stdout, /NATIVE SELECTION TESTS PASS/);
  assert.match(result.stdout, /full disk scan remains available/);
  for (const expected of [
    /hidden full-scan progress window thread starts/,
    /progress window binds discovery progress\/cancel hooks/,
    /ending the progress window normally is not a cancellation/,
    /the auto-cancel timer reports cancellation/,
    /discovery reports visited directory progress/,
    /the cancel callback reports a cancelled full scan/,
    /the injection hint control exists for greyed modes/,
    /injection reasons stay hidden unless --show-inject-reasons is passed/,
    /explained mode shows the injection reason line/,
    /auto injection mode keeps only the automatic carrier entry/,
    /dll-proxy mode expands the carrier list/,
    /cdp-port mode keeps only the automatic carrier and disables the list/,
    /the winmm proxy DLL is embedded in the executable/,
    /the embedded proxy is a PE image/,
    /selection layout uses the active DPI scale/,
    /the high-DPI progress window scales its width from 96 DPI metrics/
  ]) {
    assert.match(result.stdout, expected);
  }
  assert.doesNotMatch(result.stdout, /^FAIL /mu);
});

test('standalone EXE lists the embedded carrier without any hook directory', { skip: !executable }, async () => {
  const directory = await fs.mkdtemp(path.join(os.tmpdir(), 'cxplus-standalone-'));
  try {
    // 空目录里只有 EXE：载体列表必须来自内嵌资源，否则 dll-proxy 会被误灰化。
    const copy = path.join(directory, 'selection-tests.exe');
    await fs.copyFile(executable, copy);
    const result = spawnSync(copy, [], { encoding: 'utf8', timeout: 20_000, windowsHide: true });
    assert.equal(result.status, 0, result.stdout + result.stderr);
    assert.match(result.stdout, /auto injection mode keeps only the automatic carrier entry/u);
    assert.match(result.stdout, /dll-proxy mode expands the carrier list/u);
    assert.match(result.stdout, /the winmm proxy DLL is embedded in the executable/u);
  } finally {
    await fs.rm(directory, { recursive: true, force: true });
  }
});

test('an installed reusable proxy keeps dll-proxy available when the client directory is not writable', {
  skip: process.platform !== 'win32' || !executable,
}, async t => {
  const directory = await fs.mkdtemp(path.join(os.tmpdir(), 'cxplus-reuse-'));
  const hostDir = path.join(directory, 'host');
  const clientDir = path.join(directory, 'client');
  await fs.mkdir(path.join(hostDir, 'hook'), { recursive: true });
  await fs.mkdir(clientDir, { recursive: true });
  const probeHost = path.join(hostDir, 'probe-host.exe');
  const client = path.join(clientDir, 'CXExam.exe');
  await fs.copyFile(executable, probeHost);
  await fs.copyFile(executable, client);
  await fs.writeFile(path.join(hostDir, 'hook', 'version.dll'), 'placeholder');
  await fs.writeFile(path.join(clientDir, 'version.dll'), 'placeholder');
  const marker = path.join(clientDir, 'cxhook-proxy.marker');
  await fs.writeFile(marker, 'cxhook-proxy\r\ncarrier=version\r\n');
  const user = os.userInfo().username;
  const acl = args => spawnSync('icacls', [clientDir, ...args], { encoding: 'utf8', windowsHide: true });
  let denied = false;
  try {
    const readable = spawnSync(probeHost, ['--caps', client], { encoding: 'utf8', timeout: 15_000, windowsHide: true });
    assert.equal(readable.status, 0, readable.stdout + readable.stderr);
    assert.equal(parseCaps(readable.stdout).injectMask & 0x4, 0, 'writable installed proxy is selectable');

    const deny = acl(['/deny', `${user}:(OI)(CI)(WD,AD)`]);
    assert.equal(deny.status, 0, deny.stderr);
    denied = true;
    await assert.rejects(fs.writeFile(path.join(clientDir, 'write-probe.tmp'), 'x'),
      'the test directory must reject normal writes after the deny ACE');
    const reused = spawnSync(probeHost, ['--caps', client], { encoding: 'utf8', timeout: 15_000, windowsHide: true });
    assert.equal(reused.status, 0, reused.stdout + reused.stderr);
    const reusedCaps = parseCaps(reused.stdout);
    assert.equal(reusedCaps.injectMask & 0x4, 0, 'an already installed usable proxy does not need directory writes');
    assert.equal(reusedCaps.reasons & 0x4, 0, 'unwritable client directory is not reported when the installed proxy is reusable');

    await fs.unlink(marker);
    const missing = spawnSync(probeHost, ['--caps', client], { encoding: 'utf8', timeout: 15_000, windowsHide: true });
    assert.equal(missing.status, 0, missing.stdout + missing.stderr);
    const missingCaps = parseCaps(missing.stdout);
    assert.equal(missingCaps.injectMask & 0x4, 0x4, 'without a reusable proxy an unwritable client directory disables dll-proxy');
    assert.equal(missingCaps.reasons & 0x4, 0x4, 'the unwritable directory reason is shown when no installed proxy can be reused');
  } finally {
    if (denied) acl(['/remove:d', user]);
    await fs.rm(directory, { recursive: true, force: true, maxRetries: 5, retryDelay: 100 });
  }
});

test('manifest-required UAC predicts an elevated directory write for dll-proxy install', {
  skip: process.platform !== 'win32' || !executable,
}, async t => {
  const fixture = path.join(path.dirname(executable), 'admin-client-fixture.exe');
  if (!(await fs.stat(fixture).catch(() => null))) {
    t.skip('admin-client-fixture.exe is not built');
    return;
  }
  const directory = await fs.mkdtemp(path.join(os.tmpdir(), 'cxplus-admin-caps-'));
  const hostDir = path.join(directory, 'host');
  const clientDir = path.join(directory, 'client');
  await fs.mkdir(path.join(hostDir, 'hook'), { recursive: true });
  await fs.mkdir(clientDir, { recursive: true });
  const probeHost = path.join(hostDir, 'probe-host.exe');
  const client = path.join(clientDir, 'CXExam.exe');
  await fs.copyFile(executable, probeHost);
  await fs.copyFile(fixture, client);
  await fs.writeFile(path.join(hostDir, 'hook', 'version.dll'), 'placeholder');
  const user = os.userInfo().username;
  const acl = args => spawnSync('icacls', [clientDir, ...args], { encoding: 'utf8', windowsHide: true });
  const restore = () => acl(['/inheritance:e']);
  // Program Files 形态：没有 deny ACE，只是当前用户没有被授予写权限；提权后的
  // Administrators 令牌可以写，所以按 UAC 预估应保留 dll-proxy。
  const readOnly = acl([
    '/inheritance:r',
    '/grant:r', `${user}:(OI)(CI)(RX)`,
    '/grant:r', 'Administrators:(OI)(CI)(F)',
    '/grant:r', 'SYSTEM:(OI)(CI)(F)',
  ]);
  assert.equal(readOnly.status, 0, readOnly.stderr);
  try {
    const writeProbe = path.join(clientDir, 'write-probe.tmp');
    let alreadyElevatedWritable = false;
    try {
      await fs.writeFile(writeProbe, 'x');
      alreadyElevatedWritable = true;
      await fs.rm(writeProbe, { force: true });
    } catch {
      alreadyElevatedWritable = false;
    }
    const run = spawnSync(probeHost, ['--caps', client], { encoding: 'utf8', timeout: 15_000, windowsHide: true });
    assert.equal(run.status, 0, run.stdout + run.stderr);
    const caps = parseCaps(run.stdout);
    assert.equal(caps.manifestLevel, 2, 'the fixture manifest carries requireAdministrator');
    if (alreadyElevatedWritable) {
      assert.equal(caps.willElevate, 0, 'an already elevated host does not need another UAC restart');
      assert.equal(caps.injectMask & 0x4, 0, 'the elevated host can already write the Administrators-writable directory');
      assert.equal(caps.reasons & 0x4, 0);
    } else if (caps.willElevate === 1) {
      assert.equal(caps.injectMask & 0x4, 0, 'UAC elevation makes the directory writable for installing dll-proxy');
      assert.equal(caps.reasons & 0x4, 0, 'a predicted elevated write is not reported as an unwritable directory');
    } else {
      assert.equal(caps.injectMask & 0x4, 0x4, 'an already elevated host keeps the real permission failure');
    }
    const noElevate = spawnSync(probeHost, ['--caps-no-elevate', client], {
      encoding: 'utf8', timeout: 15_000, windowsHide: true
    });
    assert.equal(noElevate.status, 0, noElevate.stdout + noElevate.stderr);
    const blocked = parseCaps(noElevate.stdout);
    assert.equal(blocked.manifestLevel, 2);
    assert.equal(blocked.willElevate, 0, '--no-elevate disables the future elevated-write estimate');
    if (!alreadyElevatedWritable) {
      assert.equal(blocked.injectMask & 0x4, 0x4, 'without elevation the unwritable directory keeps dll-proxy unavailable');
      assert.equal(blocked.reasons & 0x4, 0x4);
    }

    // 显式 deny ACE 对提权令牌同样生效：不能假装 UAC 之后可以写。
    const deny = acl(['/deny', `${user}:(OI)(CI)(WD,AD)`]);
    assert.equal(deny.status, 0, deny.stderr);
    await assert.rejects(fs.writeFile(writeProbe, 'x'),
      'an explicit deny ACE must block writes even for an elevated runner');
    const denied = spawnSync(probeHost, ['--caps', client], { encoding: 'utf8', timeout: 15_000, windowsHide: true });
    assert.equal(denied.status, 0, denied.stdout + denied.stderr);
    const deniedCaps = parseCaps(denied.stdout);
    assert.equal(deniedCaps.willElevate, alreadyElevatedWritable ? 0 : 1, 'elevation prediction matches current token state');
    assert.equal(deniedCaps.injectMask & 0x4, 0x4, 'an explicit deny ACE survives elevation and keeps dll-proxy unavailable');
    assert.equal(deniedCaps.reasons & 0x4, 0x4);
  } finally {
    acl(['/remove:d', user]);
    restore();
    await fs.rm(directory, { recursive: true, force: true, maxRetries: 5, retryDelay: 100 });
  }
});

test('native full-scan progress window is visible and cancellable', {
  skip: !executable || process.env.CX_TEST_NATIVE_WINDOW !== '1'
}, () => {
  const result = spawnSync(executable, ['--scan-progress'], {
    encoding: 'utf8', timeout: 15_000, windowsHide: true
  });
  assert.equal(result.status, 0, result.stdout + result.stderr);
  assert.match(result.stdout, /the progress window is visible to the operating system/);
  assert.match(result.stdout, /clicking cancel reports a progress-window cancellation/);
  assert.match(result.stdout, /NATIVE SELECTION TESTS PASS/);
  assert.doesNotMatch(result.stdout, /^FAIL /mu);
});

test('native full scan button returns a scan request without selecting or launching a client', {
  skip: !executable || process.env.CX_TEST_NATIVE_WINDOW !== '1'
}, () => {
  const result = spawnSync(executable, ['--request-scan-all'], {
    encoding: 'utf8', timeout: 10_000, windowsHide: true,
    env: { ...process.env, CXPLUS_NATIVE_SELECTION_AUTO_CLOSE_MS: '3000' }
  });
  assert.equal(result.status, 0, result.stdout + result.stderr);
  assert.match(result.stdout, /the full scan button requests scanning without selecting or launching a client/);
  assert.match(result.stdout, /NATIVE SELECTION TESTS PASS/);
});

test('native client selection displays and cancels without launching a client', {
  skip: !executable || process.env.CX_TEST_NATIVE_WINDOW !== '1'
}, () => {
  const result = spawnSync(executable, ['--show-cancel'], {
    encoding: 'utf8', timeout: 10_000, windowsHide: true,
    env: { ...process.env, CXPLUS_NATIVE_SELECTION_AUTO_CLOSE_MS: '200' }
  });
  assert.equal(result.status, 0, result.stdout + result.stderr);
  assert.match(result.stdout, /closing the actual window cancels without a selected client/);
  assert.match(result.stdout, /NATIVE SELECTION TESTS PASS/);
});

test('native client selection returns a validated Unicode client path after choosing its row', {
  skip: !executable || process.env.CX_TEST_NATIVE_WINDOW !== '1'
}, async () => {
  const directory = await fs.mkdtemp(path.join(os.tmpdir(), 'cxplus-native-select-中文 空格-'));
  try {
    const client = path.join(directory, 'CXExam.exe');
    await fs.copyFile(executable, client);
    const result = spawnSync(executable, ['--choose', client], {
      encoding: 'utf8', timeout: 10_000, windowsHide: true,
      env: { ...process.env, CXPLUS_NATIVE_SELECTION_AUTO_CLOSE_MS: '3000' }
    });
    assert.equal(result.status, 0, result.stdout + result.stderr);
    assert.match(result.stdout, /choosing a row returns its validated Unicode PE path/);
    assert.match(result.stdout, /NATIVE SELECTION TESTS PASS/);
  } finally {
    await fs.rm(directory, { recursive: true, force: true });
  }
});

test('native selection and progress windows scale their layout at a configured high DPI', {
  skip: !executable
}, () => {
  const result = spawnSync(executable, [], {
    encoding: 'utf8', timeout: 15000, windowsHide: true,
    env: { ...process.env, CXPLUS_NATIVE_UI_DPI: '144' }
  });
  assert.equal(result.status, 0, result.stdout + result.stderr);
  assert.match(result.stdout, /selection layout uses the active DPI scale/);
  assert.match(result.stdout, /the high-DPI progress window scales its width from 96 DPI metrics/);
  assert.match(result.stdout, /NATIVE SELECTION TESTS PASS/);
  assert.doesNotMatch(result.stdout, /^FAIL /mu);
});
