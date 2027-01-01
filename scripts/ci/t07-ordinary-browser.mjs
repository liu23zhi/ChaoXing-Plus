// First-party unsigned extension exercised against a disposable real provider.
// Stdin is private: one configuration line, then OPEN_TARGET and REFRESH_TARGET.
// The opt-in double-conflict mode uses fd 3 for the synthetic replacement ID
// and one stdin acknowledgement instead; it never opens a target page.
// Withdrawal mode acknowledges the initial receipt and opens one owned target
// after the cold browser has observed the persisted withdrawal.
// Fresh-install mode uses no seeded identity and opens no course page.
// Cross-tab admission mode uses two inert owned pages with diagnostics off.
// Stdout carries only the fixed stage markers understood by the Go test.
import { execFile } from 'node:child_process';
import { createHash } from 'node:crypto';
import { closeSync, writeSync } from 'node:fs';
import { chmod, cp, lstat, mkdir, mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { isAbsolute, join } from 'node:path';
import { createInterface } from 'node:readline';
import { setTimeout as sleep } from 'node:timers/promises';
import { fileURLToPath } from 'node:url';
import { promisify } from 'node:util';
import { diagnosticBrowserArgs, diagnosticPageURL, openDiagnosticPage } from '../test-helpers/local-diagnostic-page.mjs';

const keySetting = 'common.settings.tiku-adapter.key';
const deviceSetting = 'common.settings.device-id';
const hostInstanceSetting = 'common.settings.device-instance';
const confirmedSetting = 'agreement.device-admission.v1';
const pendingSetting = 'agreement.pending-device-admission.v1';
const learningKey = 'common.settings.extension-enabled';
const diagnosticsEnabledSetting = 'extension.diagnostics.enabled.v2';
const outboxSetting = 'extension.diagnostics.outbox.v2';
const launchSetting = 'extension.diagnostics.launch.receipt-v1';
const agreementMessage = 'chaoxing-plus:agreement';
const uuid = /^[a-f0-9]{8}-[a-f0-9]{4}-4[a-f0-9]{3}-[89ab][a-f0-9]{3}-[a-f0-9]{12}$/;
const hash = /^[a-f0-9]{64}$/;
const runFile = promisify(execFile);

class FixtureFailure extends Error {}
function requireFixture(condition, stage) {
  if (!condition) throw new FixtureFailure(stage);
}

function readLine(iter, timeout, stage) {
  let timer;
  return Promise.race([iter.next(), new Promise((_, reject) => {
    timer = setTimeout(() => reject(new FixtureFailure(stage)), timeout);
  })]).finally(() => clearTimeout(timer)).then(({done, value}) => {
    requireFixture(!done && typeof value === 'string' && value.length <= 4096, stage);
    return value;
  });
}

function parseConfig(line) {
  let cfg, url;
  try { cfg = JSON.parse(line); url = new URL(cfg.origin); } catch { throw new FixtureFailure('configuration'); }
  requireFixture(Object.keys(cfg).sort().join(',') === 'accessToken,caFile,legacyDevice,origin', 'configuration-shape');
  requireFixture(cfg.origin === url.origin && url.protocol === 'https:' && url.hostname === '127.0.0.1' && url.port,
    'loopback-origin');
  requireFixture(typeof cfg.accessToken === 'string' && /^[A-Za-z0-9_-]{1,128}$/.test(cfg.accessToken) &&
    typeof cfg.legacyDevice === 'string' && uuid.test(cfg.legacyDevice) && typeof cfg.caFile === 'string' &&
    isAbsolute(cfg.caFile), 'configuration-fields');
  return cfg;
}

async function plainFile(path, stage, max = Infinity) {
  const info = await lstat(path);
  requireFixture(info.isFile() && info.size <= max, stage);
}

async function installScratchRoot(root, caFile) {
  const importer = process.env.CX_T07_NSS_IMPORTER;
  requireFixture(importer && isAbsolute(importer), 'private-root-importer');
  await plainFile(importer, 'private-root-importer-file');
  await plainFile(caFile, 'fixture-ca-file', 65536);
  const env = Object.fromEntries(['PATH', 'LANG', 'LC_ALL', 'TZ', 'LD_LIBRARY_PATH'].filter(k => process.env[k])
    .map(k => [k, process.env[k]]));
  for (const [key, dir] of Object.entries({HOME: 'home', XDG_CONFIG_HOME: 'config', XDG_DATA_HOME: 'data',
    XDG_CACHE_HOME: 'cache', XDG_RUNTIME_DIR: 'runtime', TMPDIR: 'tmp'})) {
    env[key] = join(root, dir);
    await mkdir(env[key], {mode: 0o700});
  }
  try {
    const {stdout} = await runFile('python3', [importer, env.HOME, caFile], {env, timeout: 20000, maxBuffer: 65536});
    requireFixture(stdout.trim() === 'NSS_PRIVATE_DB_READY trust=C,,', 'private-ca-unconfirmed');
  } catch (error) {
    // The importer can include system paths in errors. Keep the CI marker fixed.
    if (error instanceof FixtureFailure) throw error;
    const message = String(error.stderr || '');
    if (error.killed) throw new FixtureFailure('private-ca-timeout');
    if (error.code === 'ENOENT') throw new FixtureFailure('private-ca-python');
    if (message.includes('mode 0700')) throw new FixtureFailure('private-ca-directory-mode');
    if (message.includes('cannot open shared object')) throw new FixtureFailure('private-ca-library');
    if (message.includes('failed (NSS')) throw new FixtureFailure('private-ca-nss');
    throw new FixtureFailure('private-ca-import');
  }
  if (process.env.CHROME_DEVEL_SANDBOX === '/opt/google/chrome/chrome-sandbox') {
    env.CHROME_DEVEL_SANDBOX = process.env.CHROME_DEVEL_SANDBOX;
  }
  return env;
}

async function scratchExtension(root, origin) {
  const supplied = process.env.CX_T07_ORDINARY_BUNDLE;
  requireFixture(!supplied || isAbsolute(supplied), 'ordinary-bundle-path');
  const source = supplied || fileURLToPath(new URL('../../dist', import.meta.url));
  const extension = join(root, 'extension');
  await cp(source, extension, {recursive: true, filter: async path => {
    requireFixture(!(await lstat(path)).isSymbolicLink(), 'ordinary-bundle-symlink');
    return true;
  }});
  const manifestFile = join(extension, 'manifest.json');
  await plainFile(manifestFile, 'manifest-file', 65536);
  const manifest = JSON.parse(await readFile(manifestFile, 'utf8'));
  requireFixture(manifest.manifest_version === 3 && manifest.background?.service_worker === 'extension-worker.js' &&
    !manifest.version_name?.includes('普通 Windows 原生通道') &&
    manifest.permissions?.includes('nativeMessaging'),
    'ordinary-bundle-manifest');
  const configFile = join(extension, 'extension-agreement-config.js');
  await plainFile(configFile, 'bundle-config-file', 16384);
  const sourceConfig = await readFile(configFile, 'utf8');
  const defaultBase = /^export const defaultBase = "(?:[^"\\]|\\.)*";$/gm;
  requireFixture([...sourceConfig.matchAll(defaultBase)].length === 1 &&
    /^export const ordinaryNative = globalThis\.chrome.*getManifest.*version_name === '普通 Windows 原生通道 v1';$/m.test(sourceConfig) &&
    /^export const d04ProviderOrigin = "";$/m.test(sourceConfig), 'ordinary-bundle-config');
  await writeFile(configFile, sourceConfig.replace(defaultBase, () => 'export const defaultBase = ' + JSON.stringify(origin) + ';'));
  return extension;
}

async function eventually(check, stage, timeout = 14000) {
  const until = Date.now() + timeout;
  do {
    const value = await check();
    if (value) return value;
    await sleep(90);
  } while (Date.now() < until);
  throw new FixtureFailure(stage);
}

const agreement = (page, operation, fields = {}) => page.evaluate(({kind, operation, fields}) =>
  chrome.runtime.sendMessage({kind, operation, ...fields}), {kind: agreementMessage, operation, fields});

function currentDevice(page) {
  return page.evaluate(async ({deviceKey, pendingKey, confirmedKey, hostInstanceKey}) => {
    const state = await chrome.storage.local.get([deviceKey, pendingKey, confirmedKey, hostInstanceKey]);
    return {device: state[deviceKey] ?? null, pending: state[pendingKey] ?? null, confirmed: state[confirmedKey] ?? null,
      hostInstance: state[hostInstanceKey] ?? null};
  }, {deviceKey: deviceSetting, pendingKey: pendingSetting, confirmedKey: confirmedSetting, hostInstanceKey: hostInstanceSetting});
}

async function watchPrivateDevice(page, workerURL) {
  const extensionId = new URL(workerURL).hostname;
  const session = await page.createCDPSession();
  const contexts = new Set();
  let navigated = false;
  page.on('framenavigated', frame => { if (frame === page.mainFrame()) navigated = true; });
  session.on('Runtime.executionContextCreated', ({context}) => {
    if (context.auxData?.type === 'isolated') contexts.add(context.id);
  });
  await session.send('Runtime.enable');
  const read = async () => {
    for (const contextId of contexts) {
      const {result} = await session.send('Runtime.evaluate', {contextId, returnByValue: true,
        expression: `globalThis.chrome?.runtime?.id === ${JSON.stringify(extensionId)}
          ? [globalThis.__CXPLUS_PRIVATE_SETTINGS__?.get(${JSON.stringify(deviceSetting)}) ?? null] : null`});
      if (Array.isArray(result.value)) return {device: result.value[0]};
    }
    return null;
  };
  const check = async (device, stage) => {
    await eventually(async () => (await read())?.device === device, stage);
    requireFixture(await page.evaluate(key => localStorage.getItem(key) === null &&
      !document.documentElement.hasAttribute('data-chaoxing-plus-shared-common-settings-device-id') &&
      !Object.hasOwn(globalThis, '__CXPLUS_PRIVATE_SETTINGS__'), deviceSetting), stage + '-not-public');
    requireFixture(!navigated, stage + '-without-navigation');
  };
  return {check};
}

async function confirmAgreement(page, stage) {
  const pending = await eventually(async () => {
    const v = await agreement(page, 'refresh', {online: true});
    return v?.phase === 'pending' && v.canSign === true ? v : null;
  }, stage + '-pending');
  const {version, hash: digest} = pending.document ?? {};
  requireFixture(typeof version === 'string' && typeof digest === 'string' && hash.test(digest), stage + '-document');
  const prepared = await agreement(page, 'prepare', {version, hash: digest});
  requireFixture(prepared?.phase === 'pending' && prepared.canSign === true, stage + '-prepared');
  await sleep(5100);
  const accepted = await agreement(page, 'accept', {version, hash: digest});
  requireFixture(accepted?.phase === 'accepted' && accepted.scope === pending.scope, stage + '-accepted');
  return accepted.scope;
}

async function withdrawAgreement(page, scope) {
  const accepted = await agreement(page, 'refresh', {online: true});
  const {version, hash: digest} = accepted?.document ?? {};
  requireFixture(accepted?.phase === 'accepted' && accepted.scope === scope && accepted.canWithdraw === true &&
    typeof version === 'string' && typeof digest === 'string' && hash.test(digest), 'withdraw-current-agreement');
  const prepared = await agreement(page, 'prepare-withdraw', {version, hash: digest});
  requireFixture(prepared?.phase === 'accepted' && prepared.scope === scope && prepared.withdrawReady === true,
    'withdraw-prepared');
  const withdrawn = await agreement(page, 'withdraw', {version, hash: digest});
  requireFixture(withdrawn?.phase === 'withdrawn' && !withdrawn.canSign && withdrawn.scope === scope && withdrawn.withdrawResult === 'withdrawn',
    'withdraw-confirmed');
}

async function verifyWithdrawnTarget(browser, internal, oldPreference) {
  const page = await openDiagnosticPage(browser);
  const popup = await browser.newPage();
  try {
    requireFixture(await page.title() === 'Owned diagnostic page', 'cold-owned-document');
    // The stock content script sets this marker after the top-level
    // extension.ready call; merely reaching DOMContentLoaded proves less.
    await page.waitForFunction(url => document.documentElement.dataset.cxPlusInjected === btoa(url).replace(/=+$/, ''),
      {timeout: 12000}, diagnosticPageURL);
    await popup.goto(internal('popup.html'), {waitUntil: 'domcontentloaded', timeout: 12000});
    await eventually(() => popup.evaluate(async ({outboxKey, launchKey, optOutKey, oldPreference}) => {
      const result = await chrome.runtime.sendMessage({kind: 'chaoxing-plus:extension-diagnostics', op: 'inspect'});
      const [local, session] = await Promise.all([
        chrome.storage.local.get([outboxKey, optOutKey]), chrome.storage.session.get(launchKey)
      ]);
      // Preserve the pre-upgrade preference even if this notice made
      // diagnostics automatic. Withdrawal itself must stop all networking.
      return result?.state === 'withdrawn' && (local[optOutKey] === false) === oldPreference &&
        !Object.hasOwn(local, outboxKey) && !Object.hasOwn(session, launchKey);
    }, {outboxKey: outboxSetting, launchKey: launchSetting, optOutKey: diagnosticsEnabledSetting, oldPreference}), 'withdrawn-cold-policy');
    await popup.goto(internal('extension-tiku-settings.html'), {waitUntil: 'domcontentloaded', timeout: 12000});
    requireFixture((await agreement(popup, 'diagnose'))?.state === 'agreement-required', 'withdrawn-health-check-denied');
  } finally {
    await popup.close();
    await page.close();
  }
}

function inspectReceipt(page, device, passive = false) {
  return page.evaluate(async ({outboxKey, launchKey, device, passive}) => {
    const result = passive ? null : await chrome.runtime.sendMessage({kind: 'chaoxing-plus:extension-diagnostics', op: 'inspect'});
    const [outbox, session] = await Promise.all([chrome.storage.local.get(outboxKey), chrome.storage.session.get(launchKey)]);
    const launchId = session[launchKey];
    const streams = outbox[outboxKey]?.streams ?? [];
    const current = streams.find(s => s.snapshot?.scope?.launch_id === launchId)?.snapshot;
    if (!launchId || current?.scope.mode !== 'extension' || current.scope.device_id !== device ||
      !Number.isSafeInteger(current.next_seq) || current.batch !== null ||
      streams.some(s => s.snapshot.entries.length !== 0)) return null;
    return {state: result?.state, launchId, nextSeq: current.next_seq};
  }, {outboxKey: outboxSetting, launchKey: launchSetting, device, passive});
}

async function receiveTarget(browser, internal, device, {
  previous = null, sameLaunch = false, existingPage = null, retainPage = false, passivePage = null
} = {}) {
  const popup = passivePage ?? await browser.newPage();
  let page = existingPage, keep = false;
  try {
    if (!passivePage) await popup.goto(internal('popup.html'), {waitUntil: 'domcontentloaded', timeout: 12000});
    if (page) await page.reload({waitUntil: 'domcontentloaded', timeout: 10000});
    else page = await openDiagnosticPage(browser);
    const receipt = await eventually(async () => {
      const state = await inspectReceipt(popup, device, Boolean(passivePage));
      if (!state || (!passivePage && state.state !== 'received') ||
        (sameLaunch ? state.launchId !== previous?.launchId : state.launchId === previous?.launchId) ||
        state.nextSeq <= (sameLaunch ? previous.nextSeq : 1)) return null;
      return {launchId: state.launchId, nextSeq: state.nextSeq};
    }, 'target-receipt', passivePage ? 28000 : 14000);
    keep = retainPage;
    return {receipt, page: keep ? page : null};
  } finally {
    if (!keep) await page?.close();
    if (!passivePage) await popup.close();
  }
}

async function restartOwnedWorker(browser, workerURL, internal, device, previous) {
  const ownedWorker = target => target.type() === 'service_worker' && target.url() === workerURL;
  const stopped = await browser.waitForTarget(ownedWorker, {timeout: 10000});
  const worker = await stopped.worker();
  requireFixture(worker, 'owned-worker-attached');
  await worker.close();
  await eventually(() => !browser.targets().some(ownedWorker), 'owned-worker-stopped', 10000);
  const popup = await browser.newPage();
  try {
    // The popup performs a real policy inspection, but is not a producer.
    // Only after Chrome has run a distinct worker target do we release the reload.
    await popup.goto(internal('popup.html'), {waitUntil: 'domcontentloaded', timeout: 12000});
    await browser.waitForTarget(target => target !== stopped && ownedWorker(target), {timeout: 10000});
    const awakened = await inspectReceipt(popup, device);
    requireFixture(awakened?.state === 'enabled' && awakened.launchId === previous.launchId &&
      awakened.nextSeq === previous.nextSeq, 'owned-worker-wake-kept-scope');
  } finally {
    await popup.close();
  }
}

function marker(value) {
  return new Promise((yes, no) => process.stdout.write(value + '\n', err => err ? no(err) : yes()));
}

async function main() {
  let root, browser, stage = 'input';
  const input = createInterface({input: process.stdin, crlfDelay: Infinity});
  const iter = input[Symbol.asyncIterator]();
  const timeout = AbortSignal.timeout(125000);
  try {
    const doubleConflict = process.argv.length === 3 && process.argv[2] === '--double-conflict';
    const withdrawal = process.argv.length === 3 && process.argv[2] === '--withdrawal';
    const freshInstall = process.argv.length === 3 && process.argv[2] === '--fresh-install';
    const crossTabAdmission = process.argv.length === 3 && process.argv[2] === '--cross-tab-admission';
    requireFixture(process.argv.length === 2 || doubleConflict || withdrawal || freshInstall || crossTabAdmission, 'fixture-mode');
    const cfg = parseConfig(await readLine(iter, 10000, 'configuration-line'));
    const executable = process.env.CX_BROWSER_EXECUTABLE;
    requireFixture(process.platform === 'linux' && executable && isAbsolute(executable), 'local-chromium-path');
    const keyHash = createHash('sha256').update(cfg.accessToken).digest('hex');
    const admit = page => agreement(page, 'admit-device', {base: cfg.origin, keyHash});
    const matchCommitted = (state, device) => state.device === device && state.pending === null && state.hostInstance === null &&
      state.confirmed?.deviceId === device && state.confirmed.keyHash === keyHash && state.confirmed.base === cfg.origin;
    stage = 'scratch';
    const tmp = process.env.TMPDIR ?? '';
    const parent = /^\/(tmp|dev\/shm)\/t08-browser\.[A-Za-z0-9]{8}$/.test(tmp) ? tmp : '/tmp';
    root = await mkdtemp(join(parent, 't07-browser-'));
    await chmod(root, 0o700);
    stage = 'private-root';
    const env = await installScratchRoot(root, cfg.caFile);
    stage = 'ordinary-bundle';
    const extension = await scratchExtension(root, cfg.origin);
    const {default: puppeteer} = await import('puppeteer');
    let workerURL;
    const internal = path => new URL(path, workerURL).href;
    const launch = async () => {
      const useAPI = process.env.CX_T08_EXTENSION_MODE === 'api';
      browser = await puppeteer.launch({headless: true, pipe: true, acceptInsecureCerts: false, enableExtensions: true, signal: timeout,
        userDataDir: join(root, 'profile'), executablePath: executable, env, timeout: 30000, protocolTimeout: 30000,
        args: useAPI ? diagnosticBrowserArgs : [...diagnosticBrowserArgs, '--load-extension=' + extension]});
      if (useAPI) await browser.installExtension(extension);
      if (!workerURL) {
        const worker = await browser.waitForTarget(t => t.type() === 'service_worker' &&
          /^chrome-extension:\/\/[a-p]{32}\/extension-worker\.js$/.test(t.url()), {timeout: 15000});
        workerURL = worker.url();
        const service = await worker.worker();
        requireFixture(await service?.evaluate(() => navigator.onLine === true), 'browser-network-offline');
      }
      const reader = await browser.newPage();
      await reader.goto(internal('extension-agreement.html'), {waitUntil: 'domcontentloaded', timeout: 12000});
      return {reader, pid: browser.process()?.pid};
    };
    const close = async () => { await browser.close(); browser = null; };
    const configureSource = async () => {
      const settings = await browser.newPage();
      try {
        await settings.goto(internal('extension-tiku-settings.html'), {waitUntil: 'domcontentloaded', timeout: 12000});
        const result = await agreement(settings, 'configure-source', {base: cfg.origin, key: cfg.accessToken});
        requireFixture(result?.sourceSaved === true, 'source-settings-saved');
      } finally {
        await settings.close();
      }
    };

    if (freshInstall) {
      stage = 'fresh-install';
      const first = await launch();
      const checkEmpty = async () => {
        const state = await currentDevice(first.reader);
        requireFixture(state.device === null && state.confirmed === null && state.pending === null && state.hostInstance === null,
          'unseeded-profile');
      };
      await checkEmpty();
      await first.reader.evaluate(key => chrome.storage.local.set({[key]: false}), diagnosticsEnabledSetting);
      await configureSource();
      requireFixture(await admit(first.reader) === null, 'fresh-denied-before-consent');
      await checkEmpty();
      await confirmAgreement(first.reader, 'fresh-consent');
      await checkEmpty();
      const accepted = await admit(first.reader);
      requireFixture(uuid.test(accepted?.deviceId ?? '') && uuid.test(accepted?.clientInstance ?? '') &&
        accepted.deviceId !== accepted.clientInstance && matchCommitted(await currentDevice(first.reader), accepted.deviceId),
        'fresh-matching-receipt');
      await close();

      stage = 'fresh-cold-reuse';
      const cold = await launch();
      requireFixture(Number.isSafeInteger(cold.pid) && cold.pid !== first.pid, 'fresh-cold-browser');
      requireFixture(matchCommitted(await currentDevice(cold.reader), accepted.deviceId), 'fresh-cold-storage');
      const retained = await admit(cold.reader);
      requireFixture(retained?.deviceId === accepted.deviceId && uuid.test(retained.clientInstance) &&
        retained.clientInstance !== accepted.clientInstance, 'fresh-cold-receipt');
      await close();
      await rm(root, {recursive: true, force: true, maxRetries: 3});
      root = null;
      await marker('T07_CHROME_FRESH_INSTALL_COMPLETE');
      return;
    }

    stage = 'legacy-admission';
    const first = await launch();
    // Keep the old disabled preference in admission-only scenarios. New
    // notices may still allow a switch snapshot after verified admission.
    await first.reader.evaluate(fields => chrome.storage.local.set(fields), {
      [deviceSetting]: cfg.legacyDevice, ...((doubleConflict || crossTabAdmission) ? {[diagnosticsEnabledSetting]: false} : {})
    });
    await configureSource();
    const oldScope = await confirmAgreement(first.reader, 'legacy-consent');
    requireFixture(await admit(first.reader) === null, 'legacy-conflict');
    const rejected = await currentDevice(first.reader);
    requireFixture(rejected.device === cfg.legacyDevice && rejected.confirmed === null &&
      rejected.pending?.previous === cfg.legacyDevice && rejected.pending.rotated === true && !rejected.pending.stopped &&
      rejected.pending.base === cfg.origin && rejected.pending.keyHash === keyHash &&
      !Object.hasOwn(rejected.pending, 'clientInstance'), 'legacy-not-committed');
    const candidate = rejected.pending.device;
    requireFixture(uuid.test(candidate) && candidate !== cfg.legacyDevice, 'replacement-id');
    await close();
    if (doubleConflict) {
      stage = 'competing-admission';
      const payload = Buffer.from(candidate, 'ascii');
      requireFixture(writeSync(3, payload) === payload.length, 'private-candidate-write');
      closeSync(3);
      await marker('T07_CHROME_REPLACEMENT_STAGED');
      requireFixture(await readLine(iter, 15000, 'competing-admission-line') === 'COMPETING_DEVICE_ADMITTED',
        'competing-admission-confirmation');
    }

    stage = 'replacement-admission';
    const second = await launch();
    requireFixture(Number.isSafeInteger(second.pid) && second.pid !== first.pid, 'replacement-cold-browser');
    const pending = await agreement(second.reader, 'refresh', {online: true});
    requireFixture(pending?.phase === 'pending' && pending.scope !== oldScope, 'replacement-fresh-consent');
    requireFixture(await admit(second.reader) === null, 'replacement-not-accepted');
    const blocked = await currentDevice(second.reader);
    requireFixture(blocked.device === cfg.legacyDevice && blocked.pending?.device === candidate &&
      blocked.confirmed === null, 'replacement-still-pending');
    // Two already-open owned tabs must update without a reload or a new read
    // from chrome.storage in the tabs. Inspect the actual extension world.
    const tabs = [];
    if (crossTabAdmission) {
      stage = 'replacement-cross-tab-before';
      for (let i = 0; i < 2; i++) {
        const page = await openDiagnosticPage(browser);
        const watch = await watchPrivateDevice(page, workerURL);
        await watch.check(cfg.legacyDevice, 'existing-tab-still-legacy');
        tabs.push({page, watch});
      }
      stage = 'replacement-admission';
    }
    const oldPreference = withdrawal && (
      (pending.document?.version === 'v1.3-extension' &&
        pending.document.hash === '2fea41dd85cd09aa84eb89a163a13c48b37eade993ecff7bcedfb11379fcdf94') ||
      (pending.document?.version === 'v1.0' && [
        'a6036a4ee6e194bc2a085447417596a6f1f4cb585cb6fe4be3d257567aed2a54',
        '6870b60240f47a3db880ba7cde2cfcfa5ee19cbfccc48a98ddbfea0a2bbce887',
        '881bbf7472d15bbb8e1a4e3da809c4efe9bb2c46f9d22b6e5ec91c23874aaf1b',
        '0762f23028b441737c54785ed58f3a6cbcca27aa92a2d692a03928f3fb42c016',
        '93a4c6d73427092e5b2f0154549bf40b70dfcae81f65a41128e3abdc9739b1c2',
        '30c6544c1425ede959e7ce6f5611990a67e7f2c83665e0b6f328d8c567caa305',
        '3f4434fa3d06ba0dc285ed3ad9cafa27b4046440c4e11a788f57de9eac643ca0'
      ].includes(pending.document.hash))
    );
    if (oldPreference) {
      await second.reader.evaluate(key => chrome.storage.local.set({[key]: false}), diagnosticsEnabledSetting);
    }
    const newScope = await confirmAgreement(second.reader, 'replacement-consent');
    requireFixture(newScope === pending.scope, 'replacement-consent-scope');
    if (doubleConflict) {
      stage = 'second-conflict';
      requireFixture(await admit(second.reader) === null, 'second-conflict-denied');
      const matchStopped = state => state.device === cfg.legacyDevice && state.confirmed === null &&
        state.pending?.device === candidate && state.pending.previous === cfg.legacyDevice &&
        state.pending.base === cfg.origin && state.pending.keyHash === keyHash &&
        state.pending.rotated === true && state.pending.stopped === true &&
        !Object.hasOwn(state.pending, 'clientInstance');
      requireFixture(matchStopped(await currentDevice(second.reader)), 'second-conflict-persisted');
      await close();

      stage = 'stopped-cold-admission';
      const third = await launch();
      requireFixture(Number.isSafeInteger(third.pid) && third.pid !== first.pid && third.pid !== second.pid,
        'stopped-cold-browser');
      requireFixture(matchStopped(await currentDevice(third.reader)), 'cold-stopped-read');
      requireFixture(await admit(third.reader) === null && await admit(third.reader) === null,
        'cold-stopped-deny');
      requireFixture(matchStopped(await currentDevice(third.reader)), 'cold-stopped-unchanged');
      await close();
      stage = 'cleanup';
      await rm(root, {recursive: true, force: true, maxRetries: 3});
      root = null;
      await marker('T07_CHROME_DOUBLE_CONFLICT_COMPLETE');
      return;
    }
    const assigned = await admit(second.reader);
    requireFixture(assigned?.deviceId === candidate && uuid.test(assigned.clientInstance) &&
      matchCommitted(await currentDevice(second.reader), candidate), 'replacement-receipt');
    if (crossTabAdmission) {
      stage = 'replacement-cross-tab-after';
      for (const {page, watch} of tabs) {
        await watch.check(candidate, 'existing-tab-received-replacement');
        await page.close();
      }
      await close();
      await rm(root, {recursive: true, force: true, maxRetries: 3});
      root = null;
      await marker('T07_CHROME_CROSS_TAB_ADMISSION_COMPLETE');
      return;
    }

    stage = 'before-target';
    await marker('T07_CHROME_BEFORE_TARGET');
    requireFixture(await readLine(iter, 20000, 'target-permission-line') === 'OPEN_TARGET', 'target-permission');
    stage = 'first-launch-target';
    if (['401', '403'].includes(process.env.T08_ORDINARY_BROWSER_DENIAL)) {
      stage = 'denied-first-post';
      const target = await openDiagnosticPage(browser);
      const queued = () => second.reader.evaluate(async ({outboxKey, launchKey}) => {
        const [local, session] = await Promise.all([chrome.storage.local.get(outboxKey), chrome.storage.session.get(launchKey)]);
        return {
          staged: local[outboxKey]?.streams?.some(({snapshot}) => snapshot?.batch && snapshot.entries.length > 0),
          purged: !Object.hasOwn(local, outboxKey) && !Object.hasOwn(session, launchKey)
        };
      }, {outboxKey: outboxSetting, launchKey: launchSetting});
      await eventually(async () => (await queued()).staged, 'denial-stage-exact-pending-batch');
      await marker('T08_CHROME_DENIAL_QUEUED');
      await eventually(async () => (await queued()).purged, 'denial-must-purge-local-queue');
      await sleep(4500); // allow a would-be 2s retry; never wake the worker here
      requireFixture((await queued()).purged, 'denial-must-not-requeue');
      await target.close();
      await close();
      await rm(root, {recursive: true, force: true, maxRetries: 3});
      root = null;
      await marker('T08_CHROME_DENIAL_COMPLETE');
      return;
    }
    // In the retry exercise, a popup inspection can itself wake the sender.
    // Read only storage from the already-open agreement page until the real
    // gateway test confirms the exact receipt; leave retry timing to the worker.
    const passivePage = process.env.T08_ORDINARY_BROWSER_RETRY === '1' ? second.reader : null;
    const {receipt: firstReceipt} = await receiveTarget(browser, internal, candidate, {passivePage});
    requireFixture(uuid.test(firstReceipt.launchId), 'first-launch');
    if (withdrawal) {
      stage = 'withdraw-agreement';
      await marker('T07_CHROME_BEFORE_WITHDRAW');
      if (oldPreference) {
        for (const enabled of [false, true]) {
          const next = await readLine(iter, 20000, 'learning-switch-permission');
          requireFixture(next === (enabled ? 'ENABLE_LEARNING' : 'DISABLE_LEARNING'), 'learning-switch-order');
          await second.reader.evaluate((key, value) => chrome.storage.local.set({[key]: value}), learningKey, enabled);
          if (!enabled) {
            const review = await agreement(second.reader, 'refresh', {online: true});
            requireFixture(review?.phase === 'accepted' && review.scope === newScope && review.canWithdraw === true
              && review.document?.hash === pending.document.hash, 'disabled-learning-reader-available');
            requireFixture(await admit(second.reader) === null, 'disabled-learning-admission-denied');
          }
          requireFixture(matchCommitted(await currentDevice(second.reader), candidate), 'learning-switch-preserved-admission');
          const receipt = await inspectReceipt(second.reader, candidate, true);
          requireFixture(receipt?.launchId === firstReceipt.launchId && receipt.nextSeq === firstReceipt.nextSeq,
            'learning-switch-preserved-receipt');
        }
      }
      requireFixture(await readLine(iter, 20000, 'withdraw-agreement-line') === 'WITHDRAW_AGREEMENT',
        'withdraw-permission');
      await withdrawAgreement(second.reader, newScope);
      await close();

      stage = 'cold-withdrawal';
      const third = await launch();
      requireFixture(Number.isSafeInteger(third.pid) && third.pid !== first.pid && third.pid !== second.pid,
        'withdrawal-cold-browser');
      const cold = await agreement(third.reader, 'refresh', {online: true});
      requireFixture(cold?.phase === 'withdrawn' && cold.scope === newScope && cold.canSign === false,
        'withdrawal-persists-after-restart');
      const retained = await admit(third.reader);
      requireFixture(retained === null && matchCommitted(await currentDevice(third.reader), candidate),
        'withdrawal-is-not-business-unbind');
      await marker('T07_CHROME_COLD_WITHDRAWAL');
      requireFixture(await readLine(iter, 20000, 'withdrawn-target-line') === 'OPEN_WITHDRAWN_TARGET',
        'withdrawn-target-permission');
      stage = 'withdrawn-cold-target';
      if (oldPreference) {
        for (const enabled of [false, true]) {
          await third.reader.evaluate((key, value) => chrome.storage.local.set({[key]: value}), learningKey, enabled);
        }
      }
      await verifyWithdrawnTarget(browser, internal, oldPreference);
      await close();
      stage = 'cleanup';
      await rm(root, {recursive: true, force: true, maxRetries: 3});
      root = null;
      await marker('T07_CHROME_WITHDRAWAL_COMPLETE');
      return;
    }
    // Opening a second top-level page in the same process must not recycle the
    // previous receipt or allocate a new launch. Require the next durable seq.
    stage = 'same-launch-second-target';
    const {receipt: repeated, page: targetToRefresh} = await receiveTarget(browser, internal, candidate, {
      previous: firstReceipt, sameLaunch: true, retainPage: true
    });
    requireFixture(repeated.launchId === firstReceipt.launchId && repeated.nextSeq > firstReceipt.nextSeq,
      'same-launch-next-sequence');
    stage = 'same-launch-worker-wake';
    await second.reader.close();
    await restartOwnedWorker(browser, workerURL, internal, candidate, repeated);
    requireFixture(browser.process()?.pid === second.pid, 'worker-wake-same-browser-pid');
    await marker('T07_CHROME_AFTER_WORKER_WAKE');
    requireFixture(await readLine(iter, 20000, 'refresh-permission-line') === 'REFRESH_TARGET', 'refresh-permission');
    stage = 'same-launch-refresh';
    const {receipt: refreshed} = await receiveTarget(browser, internal, candidate, {
      previous: repeated, sameLaunch: true, existingPage: targetToRefresh
    });
    requireFixture(refreshed.launchId === repeated.launchId && refreshed.nextSeq > repeated.nextSeq,
      'refreshed-page-kept-launch');
    await close();

    stage = 'retained-admission';
    const third = await launch();
    requireFixture(Number.isSafeInteger(third.pid) && third.pid !== second.pid, 'retained-cold-browser');
    const retained = await admit(third.reader);
    requireFixture(retained?.deviceId === candidate && uuid.test(retained.clientInstance) &&
      retained.clientInstance !== assigned.clientInstance && matchCommitted(await currentDevice(third.reader), candidate),
    'retained-receipt');
    stage = 'cold-launch-target';
    const {receipt: coldReceipt} = await receiveTarget(browser, internal, candidate, {previous: refreshed});
    requireFixture(uuid.test(coldReceipt.launchId) && coldReceipt.launchId !== refreshed.launchId, 'cold-launch');
    await close();
    stage = 'cleanup';
    await rm(root, {recursive: true, force: true, maxRetries: 3});
    root = null;
    await marker('T07_CHROME_COMPLETE');
  } catch (error) {
    // Browser/library errors may include URLs or response bodies. Never relay
    // them to the provider transcript; FixtureFailure carries static labels only.
    const detail = error instanceof FixtureFailure ? error.message : 'unexpected';
    process.stderr.write(`T07_CHROME_FAILED ${stage} ${detail}\n`);
    process.exitCode = 1;
  } finally {
    input.close();
    process.stdin.pause();
    await browser?.close().catch(() => { process.exitCode = 1; });
    if (root) await rm(root, {recursive: true, force: true, maxRetries: 3}).catch(() => { process.exitCode = 1; });
  }
}

await main();
