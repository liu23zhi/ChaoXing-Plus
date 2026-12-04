import { execSync } from 'node:child_process';
import { existsSync, mkdirSync, mkdtempSync, readFileSync, renameSync, rmSync } from 'node:fs';
import { createRequire } from 'node:module';
import path from 'node:path';

const require = createRequire(import.meta.url);
const prefix = '[build-windows]';
const readJson = (filename) => JSON.parse(readFileSync(filename, 'utf8'));

function restoreMissingBinding() {
  if (process.platform !== 'win32') {
    throw new Error('Use a Windows Node.js installation to build the native release.');
  }

  const fromVite = createRequire(require.resolve('vite'));
  const rolldownManifest = fromVite.resolve('rolldown/package.json');
  const fromRolldown = createRequire(rolldownManifest);
  const binding = `@rolldown/binding-win32-${process.arch}-msvc`;
  const version = readJson(rolldownManifest).optionalDependencies?.[binding];
  if (!['x64', 'arm64', 'ia32'].includes(process.arch) ||
      typeof version !== 'string' || !/^\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?(?:\+[0-9A-Za-z.-]+)?$/u.test(version)) {
    throw new Error(`Installed Rolldown does not declare an exact version for ${binding}.`);
  }

  // Don't replace any existing package if Vite failed for some other reason.
  // Resolve in Rolldown's dependency tree, not just the repository root.
  const candidates = fromRolldown.resolve.paths(binding) ?? [];
  if (candidates.some((directory) => existsSync(path.join(directory, binding)))) return;

  const scope = path.join(path.dirname(path.dirname(rolldownManifest)), '@rolldown');
  const destination = path.join(scope, path.basename(binding));
  mkdirSync(scope, { recursive: true });
  const stage = mkdtempSync(path.join(scope, '.cx-binding-'));
  try {
    console.log(`${prefix} Installing missing ${binding}@${version}...`);
    // npm runs in the isolated prefix: don't reify the project's dependency tree
    // or update its lockfile. Only validated package/version text reaches cmd.exe.
    execSync(`npm.cmd install --prefix . --global=false --no-save --package-lock=false --ignore-scripts --no-audit --no-fund ${binding}@${version}`, {
      cwd: stage, stdio: 'inherit',
    });
    const installed = path.join(stage, 'node_modules', binding);
    const manifest = readJson(path.join(installed, 'package.json'));
    if (manifest.name !== binding || manifest.version !== version) {
      throw new Error(`npm did not install the expected package ${binding}@${version}.`);
    }
    if (!existsSync(destination)) renameSync(installed, destination);
  } finally {
    rmSync(stage, { recursive: true, force: true });
  }
}

try {
  restoreMissingBinding();
} catch (error) {
  console.error(`${prefix} Could not restore the Rolldown binding: ${error.message}`);
  console.error(`${prefix} Check npm registry access and the installed dependencies, then rerun the build.`);
  process.exitCode = 1;
}
