import {AGREEMENT_CONFIG_KEYS, AGREEMENT_VIEW_KEY, DIAGNOSTICS_OPT_OUT, DIAGNOSTICS_WITHDRAWAL_FENCE} from './extension-agreement-core.js';
import { createDiagnosticOutbox, diagnosticPendingBatches, DIAGNOSTIC_OUTBOX_PENDING_LIMIT } from './runtime/diagnostic-outbox.js';

export { DIAGNOSTICS_OPT_OUT };
export const OUTBOX_KEY = 'extension.diagnostics.outbox.v2';
const LAUNCH_KEY = 'extension.diagnostics.launch.receipt-v1';
const PENDING_ALARM = 'extension.diagnostics.pending.receipt-v1';
const KIND = 'chaoxing-plus:extension-diagnostics';
const DAY = 24 * 60 * 60 * 1000;
const EVENT_TIME_MIN = Date.UTC(2000, 0, 1);
const EVENT_TIME_MAX = Date.UTC(10_000, 0, 1);
const MAX_RETRY_STEP = 5;
const retryDelay = step => Math.min(20_000, 1000 * 2 ** step);
const UUID = /^[a-f0-9]{8}-[a-f0-9]{4}-4[a-f0-9]{3}-[89ab][a-f0-9]{3}-[a-f0-9]{12}$/;
const LEVELS = new Map([
  ['extension.ready','info'], ['settings.saved','info'], ['sync.success','info'], ['sync.failed','warn'],
  ['network.timeout','warn'], ['network.offline','warn'], ['runtime.error','error']
]);

// Ordinary receipts have exactly one producer class: top-level site content
// scripts. A popup can sometimes prove that there was no such producer for a
// short interval. Inspect no page data; use only exact extension-owned URLs.
// Redacted tabs need independent primary-document proof. Any ambiguity abstains.
function noProducerObservation(api) {
  const ownOrigin = api.runtime.getURL('').replace(/\/$/, '');
  const owned = new Set(['extension-agreement.html','extension-deep-thinking-settings.html','popup.html']
    .map(file => api.runtime.getURL(file)));
  return async (valid, publish) => {
    const tabs = api.tabs, hooks = ['onCreated','onReplaced','onUpdated','onRemoved','onAttached','onDetached'];
    if (!tabs?.query || !api.runtime.getContexts || !api.extension?.isAllowedIncognitoAccess ||
      !hooks.every(k => tabs[k]?.addListener && tabs[k]?.removeListener)) return;
    let stable = true, timer;
    const listeners = [];
    const invalidate = () => { stable = false; };
    const expires = performance.now() + 1500;
    const current = () => stable && valid() && performance.now() <= expires;
    const sample = async () => {
      const [all, contexts] = await Promise.all([tabs.query({}), api.runtime.getContexts({contextTypes:['TAB']})]);
      if (!current() || !Array.isArray(all) || all.length > 64 || !Array.isArray(contexts) ||
        all.length !== contexts.length) return;
      // Chrome can hide even our own tab URLs without the tabs permission.
      // getContexts binds the document UUID to its tab; Chrome assigns frame
      // ID 0 only to the primary main frame, not a cached/prerendered page.
      const documents = new Map(), unique = new Set();
      for (const c of contexts) {
        if (c.contextType !== 'TAB' || c.frameId !== 0 || c.incognito !== false || c.documentOrigin !== ownOrigin ||
          !owned.has(c.documentUrl) || typeof c.documentId !== 'string' || !c.documentId || c.documentId.length > 128 ||
          (c.documentLifecycle !== undefined && c.documentLifecycle !== 'active') ||
          documents.has(c.tabId) || unique.has(c.documentId)) return;
        documents.set(c.tabId, c);
        unique.add(c.documentId);
      }
      const observed = [];
      for (const t of all) {
        const c = documents.get(t.id);
        if (!c || !Number.isSafeInteger(t.id) || t.id < 0 || t.incognito !== false || t.status !== 'complete' ||
          t.pendingUrl || (t.url !== undefined && t.url !== c.documentUrl)) return;
        documents.delete(t.id); // duplicate or unmatched IDs cannot prove full coverage
        observed.push([t.id, c.documentId]);
      }
      return JSON.stringify(observed.sort((a,b) => a[0]-b[0]));
    };
    try {
      for (const k of hooks) { tabs[k].addListener(invalidate); listeners.push(tabs[k]); }
      const proof = async () => {
        if (await api.extension.isAllowedIncognitoAccess() !== false || !current()) return false;
        const first = await sample();
        if (first === undefined || !current()) return false;
        await new Promise(r => setTimeout(r, 50));
        return current() && first === await sample() && current();
      };
      const timeout = new Promise(r => { timer = setTimeout(() => r(false), 1500); });
      if (await Promise.race([proof(), timeout]) && current()) await publish(current);
    } catch { /* Missing APIs, failed observations and unknowns do not mean zero. */ }
    finally {
      stable = false; clearTimeout(timer);
      for (const event of listeners) event.removeListener(invalidate);
    }
  };
}

export function createReceiptDiagnostics({storage, session, version, authority, now = Date.now,
  observeNoProducer, alarm, online = () => globalThis.navigator?.onLine === true, schedule = setTimeout, cancel = clearTimeout}) {
  let queue = Promise.resolve(), timer, epoch = 0, inFlight, state = 'checking', queuedRecords = 0, producerVersion = 0, wakeFlight;
  let linkVersion = 0, statusController;
  const networkWindow = () => {
    const startedOnline = online(), initial = linkVersion;
    return () => startedOnline && initial === linkVersion && online();
  };
  function linkChanged() { linkVersion++; statusController?.abort(); }
  const inspect = () => ({state});
  const ordered = work => {
    const generation = epoch;
    const result = queue.then(async () => {
      if (generation === epoch) await work(() => generation === epoch);
      return inspect();
    }).catch(() => { if (generation === epoch) state = 'unavailable'; return inspect(); });
    queue = result;
    return result;
  };
  const setting = async (area, key) => (await area.get(key))[key];
  const optedOut = async () => (await setting(storage, DIAGNOSTICS_OPT_OUT)) === false;
  const fresh = at => {
    const age = now() - at;
    return age >= 0 && age < DAY;
  };
  function clearEntries(stream) {
    stream.firstAt = 0;
    stream.snapshot = {...stream.snapshot, entries: [], batch: null};
  }
  function stopTimer() { if (timer !== undefined) cancel(timer); timer = undefined; }
  function later(wait = 750) {
    if (timer !== undefined) return;
    timer = schedule(() => {
      timer = undefined;
      // A status report or another awaited operation can outlast the timer.
      // Resuming after that wake prevents the callback being absorbed by it.
      if (wakeFlight) void wakeFlight.work.then(resume);
      else void wake();
    }, wait);
  }
  async function syncAlarm(pending) {
    try { await (pending ? alarm?.ensure() : alarm?.clear()); }
    catch { /* The live Worker timer and ordinary lifecycle wakes still apply. */ }
  }
  const retryRemaining = data => data.retry ? Math.max(0, retryDelay(data.retry.step) - Math.max(0, now() - data.retry.at)) : 0;
  async function backoff(data, live) {
    let remaining = retryRemaining(data);
    if (!remaining && live()) {
      data.retry = {step: Math.min((data.retry?.step ?? 0) + 1, MAX_RETRY_STEP), at: now()};
      remaining = retryDelay(data.retry.step);
      await save(data);
    }
    if (live() && remaining) later(remaining);
  }
  async function discard() {
    stopTimer();
    await syncAlarm(false);
    if (await setting(storage, OUTBOX_KEY) !== undefined) {
      // A revoked collection epoch must never reuse sequence numbers with a
      // previous launch that the server may have committed before revocation.
      await session.remove(LAUNCH_KEY);
      await storage.remove(OUTBOX_KEY);
    }
  }
  async function deny(reason) { state = reason; await discard(); }
  async function authorityOrDeny(live) {
    if (await optedOut()) {
      if (live()) await deny('opted-out');
      return null;
    }
    const result = await authority();
    if (!live()) return null;
    if (!result?.binding) {
      await deny(result?.state === 'host-unavailable' || result?.state === 'unconfigured'
        ? result.state : 'waiting-agreement');
      return null;
    }
    return result;
  }
  async function request(a, packet, live, canDispatch = () => true) {
    if (!live() || await optedOut() || !live()) return {status: 403};
    if (!canDispatch()) return {status: 410};
    const ctrl = new AbortController();
    inFlight = ctrl;
    try {
      const result = await a.send(packet, ctrl.signal, canDispatch);
      return live() ? result : {status: 403};
    } finally { if (inFlight === ctrl) inFlight = undefined; }
  }
  async function policy(a, live) {
    let r;
    try { r = await request(a, null, live); } catch { r = null; }
    if (!live()) return false;
    if (r?.status === 401 || r?.status === 403) {
      await deny('waiting-agreement');
      return false;
    }
    const b = r?.body;
    if (r?.status === 200 && b?.transport === 'receipt-v1' && typeof b.enabled === 'boolean') {
      if (!b.enabled) { await deny('policy-disabled'); return false; }
      return true;
    }
    state = 'unavailable';
    return false; // Unknown policy never authorizes collection or upload.
  }
  async function load(a, live) {
    const [value, launch] = await Promise.all([setting(storage, OUTBOX_KEY), setting(session, LAUNCH_KEY)]);
    if (!live()) return null;
    if (value !== undefined && (value?.binding !== a.binding || value.schema !== 1
      || !Array.isArray(value.streams) || value.streams.length > DIAGNOSTIC_OUTBOX_PENDING_LIMIT
      || !value.streams.every(x => UUID.test(x?.snapshot?.scope?.launch_id ?? '')
        && Array.isArray(x.snapshot.entries) && Number.isSafeInteger(x.firstAt)))) {
      await discard();
      return {schema: 1, binding: a.binding, streams: []};
    }
    const result = value ?? {schema: 1, binding: a.binding, streams: []};
    let changed = false;
    result.streams = result.streams.filter(s => {
      const current = s.snapshot.scope.launch_id === launch;
      if (s.snapshot.entries.length && !fresh(s.firstAt)) {
        changed = true;
        clearEntries(s);
      }
      const keep = current || s.snapshot.entries.length > 0;
      if (!keep) changed = true;
      return keep;
    });
    if (Object.hasOwn(result, 'retry')) {
      const r = result.retry;
      if (!count(result) || !Number.isSafeInteger(r?.at) || r.at < 0 ||
        !Number.isSafeInteger(r.step) || r.step < 1 || r.step > MAX_RETRY_STEP) {
        delete result.retry;
        changed = true;
      } else if (r.at > now()) {
        // A backward wall clock change cannot park the queue indefinitely.
        result.retry = {step: r.step, at: now()};
        changed = true;
      }
    }
    if (changed && live()) await save(result);
    return live() ? result : null;
  }
  const count = data => data.streams.reduce((n, s) => n + s.snapshot.entries.length, 0);
  async function save(data) {
    const pending = count(data) !== 0;
    if (!pending) delete data.retry;
    if (data.streams.length) await storage.set({[OUTBOX_KEY]: data});
    else await storage.remove(OUTBOX_KEY);
    await syncAlarm(pending);
  }
  function outbox(data, scope, live, firstAt = 0) {
    return createDiagnosticOutbox({scope, storage: {
      async transact(fn) {
        if (!live()) throw new Error('diagnostic scope changed');
        const i = data.streams.findIndex(s => s.snapshot.scope.launch_id === scope.launch_id);
        const saved = i < 0 ? undefined : data.streams[i].snapshot;
        const {snapshot, value} = fn(saved);
        if (!live()) throw new Error('diagnostic scope changed');
        if (snapshot !== saved) {
          if (i < 0) data.streams.push({firstAt, snapshot});
          else {
            if (snapshot.entries.length > saved.entries.length) {
              // Delivery order can differ from occurrence order. A late older
              // event must not borrow the later deadline of the existing queue.
              data.streams[i].firstAt = saved.entries.length ? Math.min(data.streams[i].firstAt, firstAt) : firstAt;
            }
            data.streams[i].snapshot = snapshot;
          }
          await save(data);
        }
        return value;
      }
    }});
  }
  // An observation is never saved or retried. Failure of this independent
  // channel must not alter the durable receipt, its retry or the popup state.
  async function postStatus(a, report, live, valid) {
    const ready = () => live() && online() && valid();
    if (typeof a.sendStatus !== 'function' || !ready()) return;
    const ctrl = new AbortController();
    try {
      if (await optedOut() || !ready()) return;
      statusController = inFlight = ctrl;
      await a.sendStatus(report, ctrl.signal, ready);
    } catch { /* Drop. A later operation measures a new observation. */ }
    finally {
      if (inFlight === ctrl) inFlight = undefined;
      if (statusController === ctrl) statusController = undefined;
    }
  }
  function batches(data, a) {
    const launches = new Set();
    let total = 0;
    if (data.binding !== a.binding || count(data) > DIAGNOSTIC_OUTBOX_PENDING_LIMIT) return;
    try {
      for (const {snapshot:s} of data.streams) {
        if (s.scope.mode !== 'extension' || s.scope.device_id !== a.deviceId || launches.has(s.scope.launch_id)) return;
        launches.add(s.scope.launch_id);
        total += diagnosticPendingBatches(s);
      }
    } catch { return; } // Malformed or ambiguous durable input is not evidence.
    if (Number.isSafeInteger(total) && total >= 0 && total <= DIAGNOSTIC_OUTBOX_PENDING_LIMIT) return total;
  }
  async function reportPending(a, data, live, lastError, previous) {
    if (typeof a.sendStatus !== 'function') return;
    const n = batches(data, a);
    if (!n || n === previous) return;
    const report = lastError ? {queued_batches:n, last_error:lastError} : {queued_batches:n};
    await postStatus(a, report, live, () => data.streams.every(s => !s.snapshot.entries.length || fresh(s.firstAt)));
  }
  function record(event, duration, at = now(), onQueued) {
    const level = LEVELS.get(event), network = networkWindow();
    if (level) producerVersion++; // Include filtered/overflowed events in a concurrent no-source observation.
    if (!level || !Number.isSafeInteger(at) || at < EVENT_TIME_MIN || at >= EVENT_TIME_MAX ||
      queuedRecords >= DIAGNOSTIC_OUTBOX_PENDING_LIMIT) return Promise.resolve(inspect());
    // Age starts no later than the Worker saw the message. A backward clock
    // jump before delivery must neither extend retention nor rewrite event time.
    const firstAt = Math.min(at, now());
    queuedRecords++;
    return ordered(async live => {
      if (!fresh(firstAt)) return;
      const a = await authorityOrDeny(live);
      // Reconfirm the live server policy before collecting any new event.
      // An unavailable check may delay an existing batch but cannot admit new data.
      if (!a || !await policy(a, live)) return;
      const data = await load(a, live);
      if (!data || count(data) >= DIAGNOSTIC_OUTBOX_PENDING_LIMIT || !live() || !fresh(firstAt)) return;
      let launch_id = await setting(session, LAUNCH_KEY);
      if (!live()) return;
      if (!UUID.test(launch_id ?? '')) {
        launch_id = crypto.randomUUID();
        await session.set({[LAUNCH_KEY]: launch_id});
      }
      if (!live() || !fresh(firstAt)) return;
      const before = typeof a.sendStatus === 'function' ? batches(data, a) : undefined;
      const scope = {mode: 'extension', version, device_id: a.deviceId, launch_id};
      const entry = {time: new Date(at).toISOString(), event, level};
      if (Number.isSafeInteger(duration) && duration >= 0 && duration <= 60000) entry.duration_ms = duration;
      const added = await outbox(data, scope, live, firstAt).enqueue(entry);
      if (!live()) return;
      state = 'pending';
      later(retryRemaining(data) || 750);
      if (added.state === 'queued') {
        onQueued?.();
        await reportPending(a, data, () => live() && network(), undefined, before);
      }
    }).finally(() => { queuedRecords--; });
  }
  function wake(popup = false, reconnect = false) {
    if (wakeFlight?.epoch === epoch && (!popup || wakeFlight.popup) &&
      (!reconnect || (wakeFlight.reconnect && wakeFlight.network()))) return wakeFlight.work;
    const network = networkWindow();
    const flight = {epoch, popup, reconnect, network}, initialProducer = producerVersion;
    const clean = () => initialProducer === producerVersion && !queuedRecords && network();
    flight.work = ordered(async live => {
      stopTimer();
      const a = await authorityOrDeny(live);
      if (!a) return;
      const enabled = await policy(a, live);
      if (!live() || (!enabled && state !== 'unavailable')) return;
      // Observe only on a private popup inspection, never on startup/online,
      // expiry/discard, after drain, or merely because a queue looks empty.
      const probe = popup && enabled && observeNoProducer && typeof a.sendStatus === 'function' && clean() &&
        (await setting(storage, OUTBOX_KEY)) === undefined;
      const data = await load(a, live);
      if (!data) return;
      const next = data.streams.find(s => s.snapshot.entries.length);
      if (!enabled) {
        if (next) {
          await syncAlarm(true);
          await backoff(data, live);
        } else await syncAlarm(false);
        return;
      }
      if (!next) {
        await syncAlarm(false);
        if (state !== 'received') state = 'enabled';
        if (probe && !data.streams.length && clean() && live()) {
          await observeNoProducer(() => live() && clean(), async current => {
            if ((await setting(storage, OUTBOX_KEY)) === undefined && current()) {
              await postStatus(a, {queued_batches:0}, live, current);
            }
          });
        }
        return;
      }
      const scope = next.snapshot.scope;
      if (scope.device_id !== a.deviceId || scope.mode !== 'extension') { await deny('waiting-agreement'); return; }
      // Arm before attempting a POST: a stopped worker can lose the response
      // and its JS timer, but not both its pending work and browser wake-up.
      await syncAlarm(true);
      if (!live()) return;
      const hold = retryRemaining(data);
      if (hold) {
        if (state !== 'unconfirmed') state = 'pending';
        later(hold);
        return;
      }
      let expired = false, uploadError;
      const canDispatch = () => {
        expired ||= !fresh(next.firstAt);
        return live() && !expired;
      };
      const r = await outbox(data, scope, live).flush({enabled: true,
        transport: async packet => {
          try {
            const reply = await request(a, packet, live, canDispatch);
            const status = reply?.status;
            if (status === 429 || (Number.isInteger(status) && status >= 500 && status < 600)) uploadError = 'sync.failed';
            return {status, receipt: reply?.body};
          } catch (err) {
            // Generic fetch failures and missing/malformed receipts do not
            // prove a timeout, offline condition or server rejection.
            if (err instanceof DOMException && err.name === 'TimeoutError') uploadError = 'network.timeout';
            throw err;
          }
        }});
      if (!live()) return;
      if (expired) {
        // The durable staging write or last trusted credential read may have
        // crossed the deadline. Drop this parked batch, never post a partial one.
        clearEntries(next);
        delete data.retry;
        await save(data);
        state = count(data) ? 'pending' : 'enabled';
        if (count(data)) later();
      } else if (r.state === 'accepted') {
        state = 'received';
        if (data.retry) { delete data.retry; await save(data); }
        if (count(data)) later();
      } else if (r.state === 'unauthorized' || r.state === 'forbidden') await deny('waiting-agreement');
      else {
        state = r.state === 'unconfirmed' ? 'unconfirmed' : 'pending';
        await backoff(data, live);
      }
      if (!expired && r.state !== 'unauthorized' && r.state !== 'forbidden') await reportPending(a, data, () => live() && network(), uploadError);
    }).finally(() => { if (wakeFlight === flight) wakeFlight = undefined; });
    wakeFlight = flight;
    return flight.work;
  }
  function changed(changes, area) {
    if (area !== 'local') return;
    if ([...AGREEMENT_CONFIG_KEYS, 'agreement.approved-provider.v1', 'agreement.last-device-replacement.v1', DIAGNOSTICS_OPT_OUT, DIAGNOSTICS_WITHDRAWAL_FENCE]
      .some(key => Object.hasOwn(changes, key))) {
      epoch++; inFlight?.abort(); stopTimer();
      void ordered(async live => { if (live()) await discard(); });
      void wake();
    } else if (Object.hasOwn(changes, AGREEMENT_VIEW_KEY)) {
      // UI values are only wake signals, never evidence that consent exists.
      void wake();
    }
  }
  function resume() {
    let pending = false;
    return ordered(async live => {
      const data = await setting(storage, OUTBOX_KEY);
      if (!live()) return;
      pending = Array.isArray(data?.streams) && data.streams.some(s => s?.snapshot?.entries?.length);
      if (!pending) await syncAlarm(false);
    }).then(() => pending ? wake() : inspect());
  }
  return {record, wake: () => wake(), resume, inspectPopup: () => wake(true), reconnect: () => wake(false, true), changed, linkChanged};
}

export function registerReceiptDiagnostics(api, authority) {
  const alarms = api.alarms;
  const alarm = alarms?.onAlarm && {
    async ensure() {
      if (!await alarms.get(PENDING_ALARM)) await alarms.create(PENDING_ALARM, {delayInMinutes: 1});
    },
    clear: () => alarms.clear(PENDING_ALARM)
  };
  const d = createReceiptDiagnostics({storage: api.storage.local, session: api.storage.session,
    version: api.runtime.getManifest().version, authority, alarm, observeNoProducer:noProducerObservation(api)});
  if (alarm) alarms.onAlarm.addListener(event => {
    if (event.name === PENDING_ALARM) void d.resume();
  });
  globalThis.addEventListener?.('offline', d.linkChanged);
  globalThis.addEventListener?.('online', () => { d.linkChanged(); void d.reconnect(); });
  api.storage.onChanged.addListener(d.changed);
  api.runtime.onStartup.addListener(() => void d.resume());
  api.runtime.onInstalled.addListener(() => void d.resume());
  api.runtime.onMessage.addListener((msg, sender, reply) => {
    if (sender.id !== api.runtime.id || msg?.kind !== KIND) return false;
    let work;
    if (msg.op === 'inspect' && sender.url === api.runtime.getURL('popup.html') && Object.keys(msg).length === 2) work = d.inspectPopup();
    else if (sender.frameId === 0 && Number.isInteger(sender.tab?.id)
      && /^https?:\/\/(?:[a-z0-9-]+\.)*chaoxing\.com(?::[0-9]+)?(?:\/|$)/i.test(sender.url ?? '')) {
      if (msg.op === 'record') {
        let recorded = false;
        work = d.record(msg.event, msg.duration_ms, msg.event_at ?? null, () => { recorded = true; })
          .then(() => msg.event === 'extension.ready' ? {recorded} : null);
      }
      else if (msg.op === 'online') work = d.reconnect().then(() => null);
    }
    if (!work) return false;
    void work.then(reply, () => reply(null));
    return true;
  });
  void d.resume();
}
