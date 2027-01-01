#!/usr/bin/env node
import { createHash } from 'node:crypto';
import { promises as fs } from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

// 原生发布包含单文件 EXE 和可选的多文件包，共用完整性清单。
const repoRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..', '..');
const DIST_REQUIRED = [
  'windows-bootstrap.js',
  'chaoxing-plus.windows.js',
  'trampoline.js',
  path.join('vendor', 'sweetalert2.min.css'),
  'package-manifest.json'
];
const MULTI_RUNTIME_FILES = [
  'chaoxing_plus.exe',
  'chaoxing_plus.com',
  'assets/windows-bootstrap.js',
  'assets/chaoxing-plus.windows.js',
  'assets/trampoline.js',
  'assets/vendor/sweetalert2.min.css',
  'winmm-proxy.dll',
  'wininet-proxy.dll',
  'crypt32-proxy.dll',
  'iphlpapi-proxy.dll',
  'oleacc-proxy.dll',
  'package-to-single/chaoxing_plus.exe'
];

function fail(message, code = 2) {
  console.error(`[release] ${message}`);
  process.exit(code);
}

async function pathExists(target) {
  try {
    await fs.lstat(target);
    return true;
  } catch {
    return false;
  }
}

async function walkFiles(directory, base = directory) {
  const result = [];
  const entries = await fs.readdir(directory, { withFileTypes: true });
  entries.sort((a, b) => a.name.localeCompare(b.name));
  for (const entry of entries) {
    const absolute = path.join(directory, entry.name);
    if (entry.isDirectory()) {
      result.push(...await walkFiles(absolute, base));
    } else if (entry.isFile()) {
      result.push(path.relative(base, absolute).split(path.sep).join('/'));
    }
  }
  return result;
}

async function hashFile(filePath) {
  const hash = createHash('sha256');
  hash.update(await fs.readFile(filePath));
  return hash.digest('hex').toUpperCase();
}

function parseArgs(argv) {
  const options = {
    out: '',
    distDir: path.join(repoRoot, 'dist-windows'),
    configExample: path.join(repoRoot, 'windows', 'share-file', 'config.example.json'),
    verifier: path.join(repoRoot, 'windows', 'share-file', 'verify-release.mjs'),
    exe: path.join(repoRoot, 'windows', 'native-build', 'bin', 'chaoxing_plus.exe'),
    multiDir: path.join(repoRoot, 'windows', 'native-build', 'bin', 'multi-file'),
    name: '',
    version: ''
  };
  for (let index = 0; index < argv.length; index += 1) {
    const argument = argv[index];
    const value = () => {
      const next = argv[index + 1];
      if (next === undefined || next.startsWith('--')) fail(`${argument} 缺少参数值`);
      index += 1;
      return next;
    };
    switch (argument) {
      case '--out': options.out = path.resolve(value()); break;
      case '--dist-dir': options.distDir = path.resolve(value()); break;
      case '--config-example': options.configExample = path.resolve(value()); break;
      case '--verifier': options.verifier = path.resolve(value()); break;
      case '--exe': options.exe = path.resolve(value()); break;
      case '--multi-dir': options.multiDir = path.resolve(value()); break;
      case '--name': options.name = value(); break;
      case '--version': options.version = value(); break;
      case '--help': case '-h':
        console.log([
          '用法: node windows/share-file/package-windows.mjs [选项]',
          '  --out <dir>        原生发布目录（默认 windows/native-build/release）',
          '  --dist-dir <dir>   dist-windows 资源目录',
          '  --config-example <file>   windows/share-file/config.example.json（首跑配置模板）',
          '  --verifier <file>          windows/share-file/verify-release.mjs（包内完整性校验器）',
          '  --exe <file>       原生 EXE（默认原生构建产物）',
          '  --multi-dir <dir>  多文件构建目录（默认 windows/native-build/bin/multi-file）',
          '  --name <name>      发布名称（默认 chaoxing-plus-<version>-windows）',
          '  --version <ver>    覆盖 package.json 的版本号',
          '  --help             显示帮助'
        ].join('\n'));
        process.exit(0);
        break;
      default: fail(`未知参数：${argument}`);
    }
  }
  return options;
}

async function multiLaunchers() {
  const launchers = new Map();
  for (const stem of ['start-windows', 'start-windows-silent', 'start-windows-silent-no-full-scan']) {
    for (const debug of [false, true]) {
      const name = stem + (debug ? '-debug.cmd' : '.cmd');
      let text = await fs.readFile(path.join(repoRoot, 'windows', 'native-scripts', name), 'utf8');
      if (stem.includes('-silent')) {
        // Only ship the ordinary Windows open action. The multi-file build
        // does not support the development scripts' staged execution path.
        const body = text.split(/^:local_client\r?$/mu);
        if (body.length !== 2 || !body[1].includes('--open-local-client ') ||
            /--(?:silent-scenario|stage-boot|self-destruct)|%\*/u.test(body[1])) fail(`本机启动入口无效 ${name}`);
        text = [
          '@echo off', 'setlocal', 'set "CXPLUS_EXE=%~dp0chaoxing_plus.exe"',
          'if not exist "%CXPLUS_EXE%" (echo [windows] chaoxing_plus.exe is missing. 1>&2& exit /b 9009)',
          'if not "%~1"=="" (echo [windows] This local shortcut takes no arguments. 1>&2& exit /b 2)',
        ].join('\n') + body[1];
      }
      launchers.set(name, debug ? text.replaceAll('chaoxing_plus.exe', 'chaoxing_plus.com') : text);
    }
  }
  return launchers;
}

async function main() {
  const options = parseArgs(process.argv.slice(2));
  const packageJson = JSON.parse(await fs.readFile(path.join(repoRoot, 'package.json'), 'utf8'));
  const version = options.version || packageJson.version;
  const packageRoot = options.out || path.join(repoRoot, 'windows', 'native-build', 'release');
  const name = options.name || `chaoxing-plus-${version}-windows`;

  if (!/^\d+\.\d+\.\d+(?:[-+][0-9A-Za-z.-]+)?$/u.test(String(version))) fail(`版本号不合法：${version}`);
  if (!name || name === '.' || name === '..' || /[\\/:]/u.test(name)) fail('原生发布名称不能包含路径');
  if (!(await pathExists(options.distDir))) fail(`缺少 dist-windows 目录：${options.distDir}（先运行 npm run build:windows）`);
  for (const required of DIST_REQUIRED) {
    if (!(await pathExists(path.join(options.distDir, required)))) fail(`dist-windows 缺少资源：${required}`);
  }
  // 本地 windows/local-features.json 可能开启调试面板日志；发布包必须由
  // `npm run build:windows -- --release` 强制关闭后再构建，避免把调试构建发出去。
  const manifestPath = path.join(options.distDir, 'package-manifest.json');
  let packageManifest;
  try {
    packageManifest = JSON.parse(await fs.readFile(manifestPath, 'utf8'));
  } catch (error) {
    fail(`dist-windows/package-manifest.json 不是合法 JSON：${error.message}`);
  }
  // 旧构建常被误打成新版本；包清单版本必须与发布版本一致，失败关闭。
  const manifestVersion = packageManifest && packageManifest.version !== undefined ? String(packageManifest.version) : '';
  if (!manifestVersion) {
    fail('dist-windows/package-manifest.json 缺少 version；请重新运行 npm run build:windows 后再打包');
  }
  if (manifestVersion !== String(version)) {
    fail(`dist-windows/package-manifest.json 版本 ${manifestVersion} 与发布版本 ${version} 不一致；请重新运行 npm run build:windows -- --release 后再打包`);
  }
  if (packageManifest && packageManifest.features && packageManifest.features.injectionLog === true) {
    fail('dist-windows 包含本地调试注入日志（features.injectionLog=true），发布包拒绝打包；请先运行 npm run build:windows -- --release 并重新构建原生宿主');
  }
  if (!(await pathExists(options.configExample))) fail(`缺少配置模板：${options.configExample}`);
  if (!(await pathExists(options.verifier))) fail(`缺少发布包校验器：${options.verifier}`);

  if (!(await pathExists(options.exe)) || !(await fs.lstat(options.exe)).isFile()) {
    fail(`缺少原生 EXE：${options.exe}，请先运行 npm run build:native`);
  }
  const includeMulti = (await Promise.all(MULTI_RUNTIME_FILES.map((relative) =>
    pathExists(path.join(options.multiDir, relative))))).some(Boolean);
  if (!includeMulti) {
    console.warn(`[release] 未找到多文件运行文件（${options.multiDir}），将跳过 multi-file 变体。`);
  } else {
    for (const relative of MULTI_RUNTIME_FILES) {
      const source = path.join(options.multiDir, relative);
      if (!(await pathExists(source)) || !(await fs.lstat(source)).isFile()) {
        fail(`多文件构建缺少运行文件：${relative}；请重新运行 npm run build:native`);
      }
    }
  }

  const launchers = includeMulti ? await multiLaunchers() : null;

  // Native --out is the final directory, so refuse to replace source trees or
  // unrelated files instead of treating an arbitrary parent as staging space.
  const inputs = [repoRoot, options.distDir, options.exe, options.multiDir, options.configExample, options.verifier];
  for (const input of inputs) {
    const relative = path.relative(packageRoot, input);
    if (!relative || (!relative.startsWith(`..${path.sep}`) && relative !== '..' && !path.isAbsolute(relative))) {
      fail('原生发布目录不能包含源码或构建输入文件');
    }
  }
  if (await pathExists(packageRoot)) {
    const allowed = new Set(['single-file', 'multi-file', 'chaoxing_plus.exe', 'release-info.json', 'SHA256SUMS.txt', 'verify-release.mjs']);
    for (const entry of await fs.readdir(packageRoot)) {
      if (!allowed.has(entry)) fail(`原生发布目录包含无关文件，拒绝覆盖：${entry}`);
    }
  }
  // Remove only the archive formerly generated for this exact release name.
  await fs.rm(path.join(path.dirname(packageRoot), `${name}.zip`), { force: true });
  // Preserve variant directories: an open Windows terminal can hold its cwd
  // even when all files inside that directory can be safely replaced.
  if (await pathExists(packageRoot)) {
    for (const entry of await fs.readdir(packageRoot, { withFileTypes: true })) {
      const target = path.join(packageRoot, entry.name);
      if (['single-file', 'multi-file'].includes(entry.name) && entry.isDirectory()) {
        for (const child of await fs.readdir(target)) await fs.rm(path.join(target, child), { recursive: true, force: true });
      } else await fs.rm(target, { recursive: true, force: true });
    }
  }
  await fs.mkdir(packageRoot, { recursive: true });

  await fs.copyFile(options.verifier, path.join(packageRoot, 'verify-release.mjs'));
  // 两种变体均以 GUI EXE 为主入口；multi-file 另带同名 Console .com 辅助入口。
  const variants = {};
  const singleDirectory = path.join(packageRoot, 'single-file');
  await fs.mkdir(singleDirectory, { recursive: true });
  await fs.copyFile(options.exe, path.join(singleDirectory, 'chaoxing_plus.exe'));
  variants['single-file'] = {
    directory: 'single-file',
    executable: 'single-file/chaoxing_plus.exe',
    subsystem: 'windows'
  };
  if (includeMulti) {
    const multiDirectory = path.join(packageRoot, 'multi-file');
    await fs.mkdir(multiDirectory, { recursive: true });
    for (const relative of MULTI_RUNTIME_FILES) {
      const target = path.join(multiDirectory, relative);
      await fs.mkdir(path.dirname(target), { recursive: true });
      await fs.copyFile(path.join(options.multiDir, relative), target);
    }
    for (const [launcherName, text] of launchers) {
      await fs.writeFile(path.join(multiDirectory, launcherName), text, 'utf8');
    }
    await fs.mkdir(path.join(multiDirectory, 'windows', 'share-file'), { recursive: true });
    await fs.copyFile(options.configExample, path.join(multiDirectory, 'windows', 'share-file', 'config.example.json'));
    await fs.copyFile(options.verifier, path.join(multiDirectory, 'verify-release.mjs'));
    const multiFiles = await walkFiles(multiDirectory);
    const multiInfo = {
      name: `${name}-multi-file`,
      version,
      host: 'windows',
      createdAt: new Date().toISOString(),
      nativeHost: true,
      nodeHost: false,
      node: '',
      entrypoints: {
        native: 'chaoxing_plus.exe',
        consoleHelper: 'chaoxing_plus.com',
        packageToSingle: 'package-to-single/chaoxing_plus.exe'
      },
      assetsDir: 'assets',
      runtime: '',
      payloadFiles: multiFiles.length,
      verifier: 'verify-release.mjs',
      subsystem: 'windows'
    };
    await fs.writeFile(path.join(multiDirectory, 'release-info.json'), `${JSON.stringify(multiInfo, null, 2)}\n`, 'utf8');
    const multiHashTargets = [...multiFiles, 'release-info.json'].sort();
    const multiSums = [];
    for (const relative of multiHashTargets) {
      multiSums.push(`${await hashFile(path.join(multiDirectory, relative))} *${relative}`);
    }
    await fs.writeFile(path.join(multiDirectory, 'SHA256SUMS.txt'), `${multiSums.join('\n')}\n`, 'utf8');
    variants['multi-file'] = {
      directory: 'multi-file',
      executable: 'multi-file/chaoxing_plus.exe',
      consoleHelper: 'multi-file/chaoxing_plus.com',
      packageToSingle: 'multi-file/package-to-single/chaoxing_plus.exe',
      assetsDir: 'multi-file/assets',
      subsystem: 'windows'
    };
  }

  const files = await walkFiles(packageRoot);
  const info = {
    name,
    version,
    host: 'windows',
    createdAt: new Date().toISOString(),
    nativeHost: true,
    nodeHost: false,
    node: '',
    entrypoints: {
      native: 'single-file/chaoxing_plus.exe',
      ...(includeMulti ? {
        nativeMulti: 'multi-file/chaoxing_plus.exe',
        nativeConsole: 'multi-file/chaoxing_plus.com',
        nativePackage: 'multi-file/package-to-single/chaoxing_plus.exe'
      } : {})
    },
    assetsDir: '',
    runtime: '',
    variants,
    payloadFiles: files.length,
    verifier: 'verify-release.mjs'
  };
  await fs.writeFile(path.join(packageRoot, 'release-info.json'), `${JSON.stringify(info, null, 2)}\n`, 'utf8');

  const hashTargets = [...files, 'release-info.json'].sort();
  const sums = [];
  for (const relative of hashTargets) {
    sums.push(`${await hashFile(path.join(packageRoot, relative))} *${relative}`);
  }
  await fs.writeFile(path.join(packageRoot, 'SHA256SUMS.txt'), `${sums.join('\n')}\n`, 'utf8');

  console.log(JSON.stringify({
    ok: true,
    name,
    version,
    packageRoot,
    archive: null,
    nativeHost: true,
    variants,
    files: hashTargets.length,
    verifier: 'verify-release.mjs',
    sizeBytes: (await fs.stat(path.join(packageRoot, 'single-file/chaoxing_plus.exe'))).size
  }, null, 2));
}

main().catch((error) => fail(error && error.message ? error.message : String(error), 1));
