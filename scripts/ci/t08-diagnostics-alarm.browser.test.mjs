import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { copyFile, mkdir, mkdtemp, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { isAbsolute, join } from 'node:path';
import test from 'node:test';
import { setTimeout as sleep } from 'node:timers/promises';
import puppeteer from 'puppeteer';
import { diagnosticBrowserArgs, openDiagnosticPage } from '../test-helpers/local-diagnostic-page.mjs';

// Explicit opt-in, no sockets needed by the fixture. The parent puts Chrome
// and Node in a private network namespace with no outside routes:
// TMPDIR=/dev/shm unshare --user --map-current-user --keep-caps --net bash -ec 'ip link set lo up; ip link add cx0 type veth peer name cx1; ip addr add 192.0.2.1/32 dev cx0; ip link set cx0 up; ip link set cx1 up; CX_BROWSER_EXECUTABLE="$1" node --test scripts/ci/t08-diagnostics-alarm.browser.test.mjs' _ /absolute/local/chrome
const executable = process.env.CX_BROWSER_EXECUTABLE;
const outboxKey = 'extension.diagnostics.outbox.v2';
const attemptsKey = 't08-owned-alarm.attempts';
const wakesKey = 't08-owned-alarm.wakes';
const ownedLinks = new Set(['lo', 'cx0', 'cx1']);

function ipJSON(...args) {
  return JSON.parse(execFileSync('ip', ['-j', ...args], {encoding: 'utf8', maxBuffer: 16_384}));
}

function requirePrivateNetwork() {
  assert.equal(process.platform, 'linux');
  const links = ipJSON('-d', 'link', 'show');
  assert.deepEqual(links.map(link => link.ifname).sort(), [...ownedLinks].sort(),
    'require only loopback and two veth peers in the fixture namespace');
  const peers = links.filter(link => link.ifname !== 'lo');
  for (const [i, peer] of peers.entries()) {
    assert.equal(peer.linkinfo?.info_kind, 'veth');
    const other = peers[1 - i];
    assert.ok(peer.link === other.ifname || peer.link_index === other.ifindex, 'both veth peers must be local');
    assert.equal(peer.link_netnsid, undefined, 'no connected external namespace');
  }
  for (const family of ['-4', '-6']) {
    for (const route of ipJSON(family, 'route', 'show', 'table', 'all')) {
      if (route.type === 'unreachable') continue;
      assert.ok(ownedLinks.has(route.dev) && route.dst !== 'default' && !route.gateway,
        'the fixture cannot have a default, external or gateway route');
    }
  }
}

async function waitFor(check, limit, reason) {
  const until = performance.now() + limit;
  do {
    const value = await check();
    if (value) return value;
    await sleep(35);
  } while (performance.now() < until);
  assert.fail(reason);
}

test('ordinary MV3 wakes a stopped worker on the real one-shot alarm and replays the same packet', {
  skip: !executable && 'set CX_BROWSER_EXECUTABLE inside the isolated network namespace', timeout: 123_000,
}, async t => {
  assert.ok(isAbsolute(executable), 'select an absolute local Chrome executable');
  requirePrivateNetwork();
  const root = await mkdtemp(join(tmpdir(), 't08-owned-alarm-'));
  let browser;
  let stage = 'scratch initialization';
  t.after(async () => {
    t.diagnostic('last alarm stage: ' + stage);
    try { await browser?.close(); }
    finally { await rm(root, {recursive: true, force: true, maxRetries: 3}); }
  });
  const ext = join(root, 'extension');
  await mkdir(join(ext, 'runtime'), {recursive: true, mode: 0o700});
  for (const file of ['extension-agreement-core.js', 'extension-diagnostic-receipt.js', 'runtime/diagnostic-outbox.js']) {
    await copyFile(new URL('../../src/' + file, import.meta.url), join(ext, file));
  }
  await writeFile(join(ext, 'manifest.json'), JSON.stringify({
    manifest_version: 3, name: 'T08 private MV3 alarm fixture', version: '6.3.0',
    permissions: ['storage', 'alarms'],
    background: {service_worker: 'owned-worker.js', type: 'module'},
    content_scripts: [{matches: ['https://fixture.chaoxing.com/*'], js: ['owned-producer.js']}],
  }));
  await writeFile(join(ext, 'observer.html'), '<!doctype html><title>Passive alarm observer</title>');
  await writeFile(join(ext, 'owned-producer.js'), `
    void chrome.runtime.sendMessage({kind:'chaoxing-plus:extension-diagnostics',
      op:'record', event:'extension.ready', event_at:Date.now()}).catch(()=>{});
  `);
  await writeFile(join(ext, 'owned-worker.js'), `
    import {registerReceiptDiagnostics} from './extension-diagnostic-receipt.js';
    const boot = crypto.randomUUID(), attemptsKey = ${JSON.stringify(attemptsKey)}, wakesKey = ${JSON.stringify(wakesKey)};
    async function note(key, value) {
      const old = (await chrome.storage.local.get(key))[key] ?? [];
      if (old.length < 4) await chrome.storage.local.set({[key]: [...old, value]});
      return old.length;
    }
    chrome.alarms.onAlarm.addListener(alarm => {
      void note(wakesKey, {boot, name:alarm.name, scheduledTime:alarm.scheduledTime, seenAt:Date.now()});
    });
    registerReceiptDiagnostics(chrome, async () => ({
      binding:'owned-alarm-synthetic-scope', deviceId:'owned-device',
      async send(packet, signal, canDispatch) {
        if (signal.aborted || !canDispatch()) return {status:403};
        if (!packet) return {status:200, body:{enabled:true,transport:'receipt-v1'}};
        const n = await note(attemptsKey, {boot, at:Date.now(), wire:JSON.stringify(packet)});
        if (!n) return {status:429};
        const {batch_id, entries, ...scope} = packet;
        return {status:200, body:{batch_id, scope, accepted_event_ids:entries.map(e => e.event_id)}};
      },
    }));
  `);

  stage = 'actual Chromium startup';
  const env = Object.fromEntries(['PATH', 'LANG', 'LC_ALL', 'TZ', 'LD_LIBRARY_PATH']
    .filter(key => process.env[key]).map(key => [key, process.env[key]]));
  for (const [key, name] of Object.entries({HOME:'home', XDG_CONFIG_HOME:'config', XDG_DATA_HOME:'data',
    XDG_CACHE_HOME:'cache', XDG_RUNTIME_DIR:'runtime', TMPDIR:'tmp'})) {
    env[key] = join(root, name);
    await mkdir(env[key], {mode:0o700});
  }
  browser = await puppeteer.launch({
    executablePath: executable, userDataDir: join(root, 'profile'), headless: true, pipe: true,
    enableExtensions: true, acceptInsecureCerts: false, env, timeout: 22_000, protocolTimeout: 12_000,
    dumpio: process.env.CX_BROWSER_DUMPIO === '1',
    args: [...diagnosticBrowserArgs, '--load-extension=' + ext],
  });
  const isWorker = target => target.type() === 'service_worker' &&
    /^chrome-extension:\/\/[a-p]{32}\/owned-worker\.js$/.test(target.url());
  const initial = await browser.waitForTarget(isWorker, {timeout: 12_000});
  const observer = await browser.newPage();
  await observer.goto(new URL('observer.html', initial.url()).href);
  const inspect = () => observer.evaluate(async ({outboxKey, attemptsKey, wakesKey}) => {
    const saved = await chrome.storage.local.get([outboxKey, attemptsKey, wakesKey]);
    return {online:navigator.onLine, attempts:saved[attemptsKey] ?? [], wakes:saved[wakesKey] ?? [],
      alarms:await chrome.alarms.getAll(), streams:saved[outboxKey]?.streams ?? [], retry:saved[outboxKey]?.retry ?? null};
  }, {outboxKey, attemptsKey, wakesKey});
  const quiet = await inspect();
  assert.equal(quiet.online, true, 'the isolated links must be reported online; do not spoof Chromium');
  assert.deepEqual([quiet.attempts.length, quiet.wakes.length, quiet.alarms.length, quiet.streams.length],
    [0, 0, 0, 0], 'an idle profile must not arm a diagnostic alarm');

  stage = 'real top-frame event and synthetic transient result';
  const producer = await openDiagnosticPage(browser);
  assert.equal(await producer.title(), 'Owned diagnostic page');
  const parked = await waitFor(async () => {
    const state = await inspect();
    return state.attempts.length === 1 && state.streams[0]?.snapshot?.batch && state.retry?.step === 1 &&
      Number.isSafeInteger(state.retry.at) && state.alarms.length === 1 && state;
  }, 10_000, 'one rejected packet must remain durable with exactly one alarm');
  await producer.close(); // no remaining producer, popup, reconnection or reload can wake the worker
  const alarm = parked.alarms[0];
  assert.equal(alarm.periodInMinutes, undefined, 'the diagnostic alarm must be one-shot');
  assert.ok(alarm.scheduledTime - Date.now() >= 30_000,
    'the alarm must be a background wake, not the active retry timer');

  stage = 'stop owned worker while leaving passive observer only';
  const worker = await initial.worker();
  assert.ok(worker, 'owned service worker must be attachable for shutdown');
  await worker.close();
  await waitFor(() => !browser.targets().some(isWorker), 6_000, 'the old worker must actually disappear');
  const dormant = await inspect();
  assert.deepEqual([dormant.attempts.length, dormant.wakes.length, dormant.alarms.length], [1, 0, 1]);
  assert.deepEqual(dormant.retry, parked.retry, 'backoff must remain durable while the worker is stopped');

  stage = 'real Chromium alarm wakes new worker; receipt drains parked packet';
  const final = await waitFor(async () => {
    const value = await inspect();
    return value.attempts.length > 1 && value.wakes.length &&
      !value.alarms.length && value.retry === null && value.streams.every(s => s.snapshot.entries.length === 0) && value;
  }, 95_000, 'real browser alarm did not wake, replay and drain the parked packet');
  assert.equal(final.attempts.length, 2);
  assert.equal(final.wakes.length, 1);
  const [first, replay] = final.attempts;
  const [wake] = final.wakes;
  assert.notEqual(first.boot, replay.boot, 'the replay must come from a new worker');
  assert.equal(replay.boot, wake.boot, 'the new worker must receive the actual alarm event');
  assert.equal(wake.name, alarm.name);
  assert.equal(wake.scheduledTime, alarm.scheduledTime);
  assert.ok(replay.at >= alarm.scheduledTime - 500, 'the packet replayed ahead of the background alarm');
  assert.equal(replay.wire, first.wire, 'exact serialized packet after Worker restart');
  const batch = JSON.parse(first.wire);
  assert.equal(batch.entries.length, 1);
  assert.equal(batch.entries[0].event, 'extension.ready');
  assert.equal(batch.entries[0].event_seq, 1);
  assert.match(batch.entries[0].time, /\.\d{3}Z$/);
  assert.equal(Object.hasOwn(batch.entries[0], 'event_at'), false);
  stage = 'one real alarm, exact replay, exact receipt and cleared alarm';
  t.diagnostic('Chrome Worker stopped and restarted by one real alarm; two identical serialized submissions; synthetic transport only');
});
