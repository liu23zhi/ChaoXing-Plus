import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { appendFile, cp, mkdir, mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { basename, join, resolve } from 'node:path';
import test from 'node:test';

const source = process.env.CX_NATIVE_ACCOUNT_WINDOW_EXE;
const release = resolve('windows/native-build/release');
const binary = 'single-file/chaoxing_plus.exe';

async function checkBytesAndIcons(original, directory) {
  const image = await readFile(join(directory, binary));
  assert.deepEqual(image, await readFile(original));
  assert.equal(image.toString('ascii', 0, 2), 'MZ');
  assert.equal(image.readUInt32LE(image.readUInt32LE(60)), 0x4550, 'expected a linked Windows PE');
  const icon = await readFile('windows/share-file/assets/app-icon.ico');
  const count = icon.readUInt16LE(4);
  assert.ok(count > 0);
  for (let i = 0; i < count; i++) {
    const entry = 6 + i * 16;
    const length = icon.readUInt32LE(entry + 8);
    const offset = icon.readUInt32LE(entry + 12);
    assert.ok(length && offset + length <= icon.length);
    assert.ok(image.includes(icon.subarray(offset, offset + length)), 'missing icon image ' + i);
  }
  const sha = createHash('sha256').update(image).digest('hex');
  const hashes = await readFile(join(directory, 'SHA256SUMS.txt'), 'utf8');
  assert.ok(hashes.toLowerCase().split(/\r?\n/).includes(sha + ' *' + binary));
  return { bytes: image.length, icons: count, sha256: sha };
}

// Exercise the packager against a newly linked first-party window, not the
// fake MZ bytes used in negative tests. Only run the JS verifier, never the PE.
test(source ? '自有窗口实际构建保留图标、字节、校验和，可复制并拒绝损坏' : '本机原生单文件发布保留构建产物与应用图标', async t => {
  if (!source) {
    assert.ok(!process.env.GITHUB_ACTIONS, 'CI must supply the freshly compiled account window');
    await checkBytesAndIcons(resolve('windows/native-build/bin/chaoxing_plus.exe'), release);
    return;
  }
  assert.equal(basename(source), 'account-window-tests.exe');
  const scratch = await mkdtemp(join(tmpdir(), 'cx-pack-'));
  t.after(() => rm(scratch, { recursive:true, force:true }));
  const dir = join(scratch, 'out');
  const pack = spawnSync(process.execPath, ['windows/share-file/package-windows.mjs',
    '--exe', source, '--out', dir, '--multi-dir', join(scratch, 'absent')], { encoding:'utf8', timeout:90_000 });
  assert.equal(pack.status, 0, pack.stderr || pack.error?.message);
  const copy = join(scratch, '复制后的目录');
  await cp(dir, copy, {recursive:true});
  const proof = await checkBytesAndIcons(source, copy);
  const verify = () => spawnSync(process.execPath, ['verify-release.mjs'], { cwd:copy, encoding:'utf8', timeout:60_000 });
  const good = verify();
  assert.equal(good.status, 0, good.stderr);
  await appendFile(join(copy,binary), Buffer.from([0x01]));
  const damaged = verify();
  assert.equal(damaged.status, 1, damaged.stderr);
  assert.match(damaged.stderr, /chaoxing_plus\.exe/);
  if (process.env.CX_CI_REPORT_DIR) {
    await mkdir(process.env.CX_CI_REPORT_DIR, { recursive:true });
    await writeFile(join(process.env.CX_CI_REPORT_DIR,'build.json'),
      JSON.stringify({ source: basename(source), ...proof, verifiedCopy:true, rejectedCorruption:true }) + '\n');
  }
});
