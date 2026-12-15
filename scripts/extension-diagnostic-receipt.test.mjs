import assert from 'node:assert/strict';
import test from 'node:test';

const get = () => import('../src/extension-diagnostic-receipt.js');

function memory(seed = {}) {
  let data = structuredClone(seed);
  return {
    async get(keys) {
      if (keys === null) return structuredClone(data);
      if (!Array.isArray(keys)) keys = [keys];
      return structuredClone(Object.fromEntries(keys.filter(key => Object.hasOwn(data, key)).map(key => [key, data[key]])));
    },
    async set(values) { data = {...data, ...structuredClone(values)}; },
    async remove(key) { delete data[key]; }
  };
}
function environment(mod) {
  let now = Date.parse('2026-11-28T07:00:00.000Z'), policy = false, allowed = true, binding = 'authorized-source-a';
  let beforeBatch = () => {};
  let policyResponse = () => ({status: 200, body: {enabled: policy, transport: 'receipt-v1'}});
  let reply = packet => ({
    status: 201,
    body: { scope: Object.fromEntries(Object.entries(packet).filter(([k]) => k !== 'batch_id' && k !== 'entries')),
      batch_id: packet.batch_id, accepted_event_ids: packet.entries.map(entry => entry.event_id) }
  });
  const store = memory({'agreement.view.v1': { phase: 'accepted' }}), requests = [];
  const authority = async () => !allowed ? { state: 'waiting-agreement' } : {
    binding, deviceId: 'owned-device',
    async send(packet, signal, canDispatch = () => true) {
      assert.ok(signal instanceof AbortSignal);
      if (packet !== null) {
        await beforeBatch();
        if (!canDispatch()) return {status: 410};
      }
      requests.push(packet === null ? null : structuredClone(packet));
      return packet === null ? policyResponse() : reply(packet, signal);
    }
  };
  const start = (session = memory(), lifecycle = {}) => mod.createReceiptDiagnostics({
    storage: store, session, version: '6.3.0', authority, now: () => now,
    schedule: () => Symbol('pending timer; explicit wake in fixture'), cancel: () => {}, ...lifecycle
  });
  const packets = () => requests.filter(Boolean);
  return { start, store, requests, packets, setPolicy(v) {policy=v;}, setReply(v) {reply=v;}, setBinding(v) {binding=v;},
    setAllowed(v) {allowed=v;}, advance(v) {now+=v;}, correct: reply,
    setPolicyResponse(v) {policyResponse=v;}, setBeforeBatch(v) {beforeBatch=v;} };
}

test('durable retry deadline survives popup, reconnect and worker restart, caps and resets', async () => {
  const mod = await get(), e = environment(mod);
  e.setPolicy(true);
  e.setReply(() => ({status: 429}));
  let d = e.start();
  await d.record('extension.ready');
  await d.wake();
  const first = e.packets()[0];
  for (const [index, delay] of [2000, 4000, 8000, 16000, 20000, 20000].entries()) {
    e.advance(delay-1);
    await d.inspectPopup();
    await d.reconnect();
    d = e.start(); // only durable state survives
    await d.wake();
    assert.equal(e.packets().length,index+1,'all wake sources honour the same earlier deadline');
    e.advance(1);
    if (index === 5) e.setReply(e.correct);
    await d.wake();
    assert.equal(e.packets().length,index+2);
    assert.deepEqual(e.packets().at(-1),first);
  }
  assert.equal((await e.store.get(mod.OUTBOX_KEY))[mod.OUTBOX_KEY].retry,undefined);
  await d.record('runtime.error');
  await d.wake();
  assert.equal(e.packets().length,8,'a new confirmed run does not inherit prior failures');
});

test('alarm fallback only follows durable authorised work and clears on denial, receipt or expiry', async () => {
  const mod = await get(), e = environment(mod);
  let armed = false;
  const alarm = {async ensure() { armed = true; }, async clear() { armed = false; }};
  let d = e.start(memory(), {alarm});
  await d.resume();
  assert.equal(armed,false);
  await d.record('extension.ready');
  assert.equal(armed,false,'no policy means no alarm or pending record');
  e.setPolicy(true);
  e.setReply(() => ({status: 503}));
  await d.record('extension.ready');
  assert.equal(armed,true);
  await d.wake();
  assert.equal(armed,true);
  e.advance(2000);
  e.setReply(e.correct);
  d = e.start(memory(), {alarm});
  await d.resume();
  assert.equal(armed,false);
  await d.record('runtime.error');
  assert.equal(armed,true);
  e.setPolicy(false);
  await d.resume();
  assert.equal(armed,false);
  assert.equal((await e.store.get(mod.OUTBOX_KEY))[mod.OUTBOX_KEY],undefined);
  e.setPolicy(true);
  await d.record('extension.ready');
  e.advance(86400000);
  await d.resume();
  assert.equal(armed,false);
  assert.equal(e.packets().length,2,'expired or denied data did not cause another submit');
});

test('default is authorized only after fresh policy; forged display or startup never stages a log', async () => {
  const mod = await get(), e = environment(mod), d = e.start();
  assert.equal((await d.wake()).state, 'policy-disabled');
  await d.record('extension.ready');
  assert.equal(e.packets().length, 0);
  assert.equal((await e.store.get(mod.OUTBOX_KEY))[mod.OUTBOX_KEY], undefined);
  e.setAllowed(false);
  e.setPolicy(true);
  assert.equal((await d.wake()).state, 'waiting-agreement');
  assert.equal(e.packets().length, 0);
  e.setAllowed(true);
  assert.equal((await d.wake()).state, 'enabled');
  await d.record('extension.ready');
  assert.equal((await d.wake()).state, 'received');
  const [p] = e.packets();
  assert.deepEqual(Object.keys(p).sort(), ['batch_id','device_id','entries','launch_id','mode','version']);
  assert.deepEqual(Object.keys(p.entries[0]).sort(), ['event','event_id','event_seq','level','time']);
  assert.equal(p.entries[0].time,'2026-11-28T07:00:00.000Z');
  assert.equal(p.mode,'extension');
  assert.ok(!JSON.stringify(await e.store.get(mod.OUTBOX_KEY)).includes('Bearer'));
});

test('unknown receipt retains the same original launch, ids and time across worker and Chrome restarts', async () => {
  const mod = await get(), e = environment(mod);
  e.setPolicy(true);
  const firstSession = memory(), d = e.start(firstSession);
  await d.record('network.timeout', 43);
  e.setReply(() => ({status: 200, body: {accepted: 1}}));
  assert.equal((await d.wake()).state, 'unconfirmed');
  const [initial] = e.packets();
  assert.equal(initial.entries[0].duration_ms,43);
  e.advance(2000);
  e.setReply(e.correct);
  assert.equal((await e.start(firstSession).wake()).state, 'received');
  assert.deepEqual(e.packets()[1], initial);

  const wakeAgain = e.start(firstSession);
  await wakeAgain.record('runtime.error');
  e.setReply(() => {throw new Error('fixture transport timeout');});
  assert.equal((await wakeAgain.wake()).state, 'pending');
  const oldest = e.packets().at(-1);
  e.advance(2000);
  e.setReply(e.correct);
  const nextBrowser = e.start();
  await nextBrowser.record('extension.ready');
  assert.equal((await nextBrowser.wake()).state, 'received');
  assert.deepEqual(e.packets().at(-1), oldest);
  assert.equal((await nextBrowser.wake()).state, 'received');
  assert.notEqual(e.packets().at(-1).launch_id, initial.launch_id);
});

test('disabled policy and agreement withdrawal purge unconfirmed data; changed account never ships old events', async () => {
  const mod = await get(), e = environment(mod), d = e.start();
  e.setPolicy(true);
  await d.record('sync.failed');
  e.setPolicy(false);
  assert.equal((await d.wake()).state,'policy-disabled');
  assert.equal(e.packets().length,0);
  e.setPolicy(true);
  await d.record('extension.ready');
  e.setAllowed(false);
  assert.equal((await d.wake()).state,'waiting-agreement');
  const parked = JSON.stringify(await e.store.get(mod.OUTBOX_KEY));
  assert.ok(!parked.includes('extension.ready'));
  const profileStillOff = e.start();
  assert.equal((await profileStillOff.wake()).state,'waiting-agreement');
  e.setAllowed(true);
  await d.record('sync.failed');
  e.setBinding('another-authorized-source');
  assert.equal((await d.wake()).state,'enabled');
  assert.equal(e.packets().length,0);
});

test('no replay after 24 hours and no retention of arbitrary event fields', async () => {
  const mod = await get(), e = environment(mod), d = e.start();
  e.setPolicy(true);
  await d.record('arbitrary-free-text');
  await d.record('sync.failed', {secret:'not a field'});
  e.advance(24*60*60*1000);
  assert.equal((await d.wake()).state,'enabled');
  assert.equal(e.packets().length,0);
  assert.ok(!JSON.stringify(await e.store.get(mod.OUTBOX_KEY)).includes('sync.failed'));
  await d.record('sync.failed', {secret:'not a field'});
  await d.wake();
  const [p] = e.packets();
  assert.equal(p.entries[0].duration_ms, undefined);
  assert.deepEqual(Object.keys(p.entries[0]).sort(), ['event','event_id','event_seq','level','time']);
});

test('private authority requires the approved source and existing device credential; never enrolls or exports a proof field', async () => {
  const {createAgreementController, digest} = await import('../src/extension-agreement-core.js');
  const base = 'https://127.0.0.1:12345', key = 'owned-fixture-key', device = 'owned-browser-installation';
  const [scope,keyHash] = await Promise.all([digest(JSON.stringify([base,device])), digest(key)]);
  const proofField = 'agreement.device.' + scope, bound = 'agreement.key-base.' + keyHash;
  const secret = 'agd_' + 'f'.repeat(43), deviceId = '7075530c-7398-40eb-b5b1-9f1ce331f762';
  const storage = memory({'common.settings.tiku-adapter.baseurl':base,'common.settings.tiku-adapter.key':key,
    'common.settings.device-id':device,'agreement.view.v1':{phase:'accepted'}});
  const hits = [];
  const controller = createAgreementController({read: storage.get,write:storage.set,remove:storage.remove, defaultBase:base,
    request:async (url, opts) => {hits.push({url,opts}); return Response.json({enabled:true,transport:'receipt-v1'});}});
  assert.deepEqual(await controller.diagnosticAuthority(), {state:'waiting-agreement'});
  assert.equal(hits.length,0);
  await storage.set({[proofField]:{deviceId,deviceCredential:secret}, [bound]:base,
    'agreement.approved-provider.v1':{base, rawBase:base, key}});
  assert.deepEqual(await controller.diagnosticAuthority(), {state:'waiting-agreement'}, 'enrollment alone must not even probe diagnostic policy');
  const offlineProof = await digest(JSON.stringify([keyHash,secret,null]));
  await storage.set({['agreement.cache.' + scope]: {deviceId, acceptedVersion:'v1', document:{version:'v1'}, offlineProof}});
  const authority = await controller.diagnosticAuthority();
  assert.deepEqual(Object.keys(authority).sort(),['binding','deviceId','send']);
  assert.doesNotMatch(JSON.stringify(authority), /owned-fixture-key|agd_/);
  const r = await authority.send(null,new AbortController().signal);
  assert.equal(r.status,200);
  assert.equal(hits[0].url,base+'/api/extension-logs/receipt-policy?mode=extension');
  assert.equal(hits[0].opts.headers.Authorization,'Bearer '+key);
  assert.equal(hits[0].opts.headers['X-Agreement-Device'],secret);
  assert.equal(hits[0].opts.redirect,'error');
  assert.equal(hits[0].opts.credentials,'omit');
  assert.equal((await authority.send({entries: []},new AbortController().signal,() => false)).status,410);
  assert.equal(hits.length,1,'expiry check is enforced by the actual private fetch boundary');
  await storage.set({'common.settings.tiku-adapter.baseurl':'https://127.0.0.1:12346'});
  assert.equal((await authority.send(null,new AbortController().signal)).status,403);
  assert.equal(hits.length,1);
  await storage.set({'common.settings.tiku-adapter.baseurl':base, 'common.settings.device-instance':deviceId});
  assert.deepEqual(await controller.diagnosticAuthority(), {state:'host-unavailable'});
  assert.equal(hits.length,1);
});

test('a late receipt after agreement withdrawal cannot clear data in a newer collection epoch', async () => {
  const mod = await get(), e = environment(mod), d = e.start();
  e.setPolicy(true);
  await d.record('network.offline');
  let signal;
  let finish;
  let sent;
  const observed = new Promise(resolve => {sent = resolve;});
  // A terminal signal that an adapter can ignore simulates an already
  // received server write; MV3 must still drop the old generation locally.
  const replies = new Promise(resolve => {finish=resolve;});
  e.setReply((packet, a) => {signal=a; sent(packet); return replies;});
  const pending = d.wake();
  const old = await observed;
  e.setAllowed(false);
  d.changed({'agreement.diagnostics-withdrawal-fence.v1':{newValue:crypto.randomUUID()}},'local');
  assert.equal(signal.aborted,true);
  finish(e.correct(old));
  await pending;
  assert.equal((await d.wake()).state,'waiting-agreement');
  assert.equal((await e.store.get(mod.OUTBOX_KEY))[mod.OUTBOX_KEY],undefined);
  assert.equal(e.packets().length,1);
  e.setAllowed(true);
  d.changed({'agreement.view.v1':{newValue:{phase:'accepted'}}},'local');
  e.setReply(e.correct);
  await d.record('sync.success');
  assert.equal((await d.wake()).state,'received');
  assert.notEqual(e.packets()[1].launch_id,old.launch_id);
  assert.deepEqual(e.packets()[1].entries.map(x=>x.event),['sync.success']);
});

test('slow policy crossing 24 hours expires the complete parked batch before POST', async () => {
  const mod = await get(), e = environment(mod), d = e.start();
  const day = 86_400_000;
  e.setPolicy(true);
  await d.record('network.timeout');
  e.advance(day - 6);
  e.setPolicyResponse(async () => {
    await Promise.resolve();
    e.advance(10); // age now 86,400,004 ms, despite the initial unexpired read
    return {status:200,body:{enabled:true,transport:'receipt-v1'}};
  });
  await d.wake();
  assert.equal(e.packets().length,0);
  assert.deepEqual((await e.store.get(mod.OUTBOX_KEY))[mod.OUTBOX_KEY]?.streams.flatMap(s => s.snapshot.entries) ?? [], []);
});

test('the last authority read before dispatch cannot cross the 24h deadline and send a batch', async () => {
  const mod = await get(), e = environment(mod), d = e.start();
  e.setPolicy(true);
  await d.record('sync.success');
  e.advance(86_400_000 - 6);
  e.setBeforeBatch(async () => { await Promise.resolve(); e.advance(10); });
  await d.wake();
  assert.equal(e.packets().length,0);
  assert.deepEqual((await e.store.get(mod.OUTBOX_KEY))[mod.OUTBOX_KEY]?.streams.flatMap(s => s.snapshot.entries) ?? [], []);
});

test('record must freshly observe current policy; explicit disable drops data and later enable cannot restore it', async () => {
  const mod = await get(), e = environment(mod), d = e.start();
  e.setPolicy(true);
  await d.record('sync.success');
  await d.wake();
  assert.deepEqual(e.packets().map(packet => packet.entries[0].event), ['sync.success']);
  e.setPolicy(false);
  const calls = e.requests.length;
  assert.equal((await d.record('settings.saved')).state, 'policy-disabled');
  assert.equal(e.requests.length, calls+1, 'remote changed without a local settings notification');
  assert.equal((await e.store.get(mod.OUTBOX_KEY))[mod.OUTBOX_KEY], undefined);
  e.setPolicy(true);
  assert.equal((await d.wake()).state, 'enabled');
  assert.deepEqual(e.packets().map(packet => packet.entries[0].event), ['sync.success']);
});

test('an unknown policy or a network failure cannot admit events, but preserves previously authorized batch for retry', async () => {
  const mod = await get(), e = environment(mod), d = e.start();
  e.setPolicy(true);
  await d.record('sync.success');
  const old = (await e.store.get(mod.OUTBOX_KEY))[mod.OUTBOX_KEY];
  e.setPolicyResponse(() => { throw new Error('owned simulated network outage'); });
  assert.equal((await d.record('runtime.error')).state, 'unavailable');
  e.setPolicyResponse(() => ({status:503}));
  assert.equal((await d.record('network.timeout')).state, 'unavailable');
  assert.deepEqual((await e.store.get(mod.OUTBOX_KEY))[mod.OUTBOX_KEY],old);
  assert.equal(e.packets().length,0);
  e.setPolicyResponse(() => ({status:200,body:{enabled:true,transport:'receipt-v1'}}));
  assert.equal((await d.wake()).state, 'received');
  assert.deepEqual(e.packets().flatMap(packet => packet.entries.map(x => x.event)), ['sync.success']);
});

test('explicit withdrawal purges queued diagnostics even with unavailable policy then rapid renewed consent', async () => {
  const mod = await get(), e = environment(mod), session = memory(), d = e.start(session);
  e.setPolicy(true);
  await d.record('sync.failed');
  const fw = 'agreement.diagnostics-withdrawal-fence.v1';
  const [old] = (await e.store.get(mod.OUTBOX_KEY))[mod.OUTBOX_KEY].streams;
  e.setPolicyResponse(() => { throw new Error('owned connection broken'); });
  assert.equal((await d.wake()).state,'unavailable');
  assert.ok((await e.store.get(mod.OUTBOX_KEY))[mod.OUTBOX_KEY], 'transient failure alone retains the pending entry');
  const nonce = '7075530c-7398-40eb-b5b1-9f1ce331f762';
  await e.store.set({[fw]:nonce}); d.changed({[fw]:{newValue:nonce}},'local');
  await d.wake();
  assert.equal((await e.store.get(mod.OUTBOX_KEY))[mod.OUTBOX_KEY],undefined,'withdrawal purges without waiting for policy transport');
  e.setPolicyResponse(() => ({status:200,body:{transport:'receipt-v1',enabled:true}}));
  await d.wake();
  assert.equal(e.packets().length,0,'rapid renewed consent cannot replay purged events');
  await d.record('extension.ready');
  await d.wake();
  assert.deepEqual(e.packets()[0].entries.map(x=>x.event),['extension.ready']);
  assert.notEqual(e.packets()[0].launch_id,old.snapshot.scope.launch_id);
  assert.ok(!JSON.stringify(e.packets()).includes(nonce),'fence must remain entirely private');
});

test('withdrawal fence changes only local binding and invalidates old transport before any storage event is handled', async () => {
  const {createAgreementController,digest} = await import('../src/extension-agreement-core.js');
  const base = 'https://127.0.0.1:12345', key = 'owned-fence-key', device = 'owned-browser-installation';
  const [scope,keyHash] = await Promise.all([digest(JSON.stringify([base,device])), digest(key)]);
  const proofField = 'agreement.device.' + scope, bound = 'agreement.key-base.' + keyHash;
  const secret = 'agd_' + 'f'.repeat(43), deviceId = '7075530c-7398-40eb-b5b1-9f1ce331f762';
  const storage = memory({'common.settings.tiku-adapter.baseurl':base,'common.settings.tiku-adapter.key':key,
    'common.settings.device-id':device,[proofField]:{deviceId,deviceCredential:secret},[bound]:base,
    'agreement.approved-provider.v1':{base,rawBase:base,key}});
  const hits = [];
  const core = createAgreementController({read:storage.get,write:storage.set,remove:storage.remove,defaultBase:base,
    request:async (url,options)=>{hits.push({url,options});return Response.json({enabled:true,transport:'receipt-v1'});}});
  const signed = async fence => storage.set({['agreement.cache.' + scope]: {
    deviceId, acceptedVersion:'v1', document:{version:'v1'}, offlineProof:await digest(JSON.stringify([keyHash,secret,fence]))
  }});
  await signed(null);
  const before = await core.diagnosticAuthority();
  const nonce = '4075530c-7398-40eb-b5b1-9f1ce331f762';
  await storage.set({'agreement.diagnostics-withdrawal-fence.v1':nonce});
  assert.deepEqual(await before.send(null,new AbortController().signal),{status:403});
  assert.equal(hits.length,0,'old transport ended before network dispatch');
  assert.deepEqual(await core.diagnosticAuthority(), {state:'waiting-agreement'});
  assert.equal(hits.length,0);
  await signed(nonce);
  const after = await core.diagnosticAuthority();
  assert.notEqual(after.binding,before.binding);
  assert.deepEqual(Object.keys(after).sort(),['binding','deviceId','send']);
  assert.equal((await after.send(null,new AbortController().signal)).status,200);
  assert.ok(!JSON.stringify(hits).includes(nonce),'private nonce does not widen HTTP shape');
});

test('a new explicit automatic-diagnostics agreement supersedes only the legacy preference, never consent or server policy', async () => {
  const {createAgreementController, digest} = await import('../src/extension-agreement-core.js');
  const base = 'https://fixture.invalid', key = 'synthetic-key', device = 'owned-test-device';
  const scope = await digest(JSON.stringify([base,device])), keyHash = await digest(key);
  const secret = 'agd_' + 'a'.repeat(43), deviceId = '7075530c-7398-40eb-b5b1-9f1ce331f762';
  const cache = 'agreement.cache.' + scope;
  const oldSetting = 'extension.diagnostics.enabled.v2';
  const storage = memory({
    'common.settings.tiku-adapter.baseurl':base, 'common.settings.tiku-adapter.key':key,
    'common.settings.device-id':device, [oldSetting]:false,
    ['agreement.device.'+scope]:{deviceId,deviceCredential:secret}, ['agreement.key-base.'+keyHash]:base,
    'agreement.approved-provider.v1':{base,rawBase:base,key}
  });
  const requests = [];
  let enabled = true;
  const controller = createAgreementController({read:storage.get,write:storage.set,remove:storage.remove,defaultBase:base,
    request:async (url, opts) => {
      requests.push(opts.method);
      if (opts.method === 'GET') return Response.json({enabled,transport:'receipt-v1'});
      const {entries,batch_id,...scope} = JSON.parse(opts.body);
      return Response.json({scope,batch_id,accepted_event_ids:entries.map(e=>e.event_id)});
    }});
  const {createReceiptDiagnostics, OUTBOX_KEY} = await get();
  const sender = createReceiptDiagnostics({storage, session: memory(), version:'6.3.0', authority:controller.diagnosticAuthority,
    schedule:()=>Symbol(),cancel:()=>{}});
  const offlineProof = await digest(JSON.stringify([keyHash,secret,null]));
  const previous = {version:'v1.3-extension',hash:'2fea41dd85cd09aa84eb89a163a13c48b37eade993ecff7bcedfb11379fcdf94'};
  const doc = {version:'v1.0',hash:'93a4c6d73427092e5b2f0154549bf40b70dfcae81f65a41128e3abdc9739b1c2'};
  const original = {version:'v1.0',hash:'bf373d707b4ed613a435174bcb5839029380e932aa19d367835bb66509124eed'};
  const signed = {deviceId,offlineProof:await digest(JSON.stringify([keyHash,secret,null,doc.hash])),
    document:doc,acceptedVersion:doc.version};
  const previousWindows = {version:'v1.0',hash:'30c6544c1425ede959e7ce6f5611990a67e7f2c83665e0b6f328d8c567caa305'};
  const signedWindows = {...signed,document:previousWindows,offlineProof:await digest(JSON.stringify([keyHash,secret,null,previousWindows.hash]))};
  const latest = {version:'v1.0',hash:'3f4434fa3d06ba0dc285ed3ad9cafa27b4046440c4e11a788f57de9eac643ca0'};
  const signedLatest = {...signed,document:latest,offlineProof:await digest(JSON.stringify([keyHash,secret,null,latest.hash]))};
  const scoped = {version:'v1.0',hash:'0762f23028b441737c54785ed58f3a6cbcca27aa92a2d692a03928f3fb42c016'};
  const signedScoped = {...signed,document:scoped,offlineProof:await digest(JSON.stringify([keyHash,secret,null,scoped.hash]))};
  for (const hash of [
    'd92f689502726f75984f057de15bb130fcee4e1296543585dad853afca5bc799',
    'b09a5964931fc6b8086e8c3f67d5af778bdea668130782f4b74501e642b0bac0',
    '6a855f29b3c3fcbf05f517d721493baeff46d5251a840de76a1014ab382aa4d3'
  ]) {
    const wrong = {...signed,document:{...scoped,hash},offlineProof:await digest(JSON.stringify([keyHash,secret,null,hash]))};
    await storage.set({[oldSetting]:true,[cache]:wrong});
    assert.deepEqual(await controller.diagnosticAuthority(),{state:'waiting-agreement'});
    assert.equal(await controller.diagnosticAuthority({forSwitch:true}),null);
  }
  for (const receipt of [
    {...signedLatest,document:scoped},
    {...signedScoped,document:latest},
    {...signedWindows,document:latest},
    {...signedLatest,document:previousWindows},
    {...signed,document:latest},
    {...signedLatest,document:doc},
    {...signedLatest,acceptedVersion:null},
    {document:doc,acceptedVersion:null},
    {document:doc,acceptedVersion:original.version}, // Legacy same-number proof without the current digest.
    {document:doc,acceptedVersion:previous.version},
    {document:{...doc,hash:previous.hash},acceptedVersion:doc.version},
    {document:{...previous,hash:doc.hash},acceptedVersion:previous.version},
    {document:{...doc,hash:'0'.repeat(64)},acceptedVersion:doc.version}
  ]) {
    await storage.set({[oldSetting]:true,[cache]:{deviceId,offlineProof,...receipt}});
    await sender.record('extension.ready');
    assert.deepEqual(requests,[],'a legacy opt-in cannot substitute for the exact new signature');
  }
  await storage.set({[oldSetting]:false,[cache]:{deviceId,offlineProof,
    document:{version:'v1.2-retention'},acceptedVersion:'v1.2-retention'}});
  await sender.record('extension.ready');
  assert.deepEqual(requests,[],'legacy notices keep the historical choice');
  await storage.set({[cache]:{deviceId,offlineProof,document:original,acceptedVersion:original.version}});
  assert.deepEqual(await controller.diagnosticAuthority(),{state:'waiting-agreement'});
  await storage.set({[oldSetting]:true});
  const originalGrant = await controller.diagnosticAuthority();
  assert.equal(typeof originalGrant.send,'function','an original v1.0 site still honors a positive choice');
  await sender.record('extension.ready');
  await storage.set({[oldSetting]:false,[cache]:signed});
  assert.deepEqual(await originalGrant.send(null,new AbortController().signal),{status:403});
  await sender.wake();
  assert.deepEqual(requests.splice(0),['GET','GET'],'a shared version number cannot transfer the old outbox');
  assert.deepEqual(await storage.get(OUTBOX_KEY),{});
  await storage.set({[cache]:{deviceId,offlineProof,document:previous,acceptedVersion:previous.version}});
  const oldGrant = await controller.diagnosticAuthority();
  assert.equal(oldGrant.binding, await digest(JSON.stringify([base,keyHash,scope,device,deviceId,secret,previous.hash])),
    'an unchanged v1.3 site keeps its own existing outbox');
  await sender.record('extension.ready');
  assert.equal((await sender.wake()).state,'received');
  await sender.record('sync.failed');
  const oldLaunch = (await storage.get(OUTBOX_KEY))[OUTBOX_KEY].streams[0].snapshot.scope.launch_id;
  assert.deepEqual(requests.splice(0),['GET','GET','POST','GET']);
  await storage.set({[cache]:signed});
  assert.notEqual((await controller.diagnosticAuthority()).binding, oldGrant.binding);
  assert.deepEqual(await oldGrant.send(null,new AbortController().signal),{status:403});
  await sender.wake();
  assert.deepEqual(requests.splice(0),['GET'],'the previous queue is not posted under the new notice');
  assert.deepEqual(await storage.get(OUTBOX_KEY),{});
  await sender.record('extension.ready');
  assert.notEqual((await storage.get(OUTBOX_KEY))[OUTBOX_KEY].streams[0].snapshot.scope.launch_id, oldLaunch);
  assert.equal((await sender.wake()).state,'received');
  const firstV1Grant = await controller.diagnosticAuthority();
  await sender.record('sync.failed');
  const firstLaunch = (await storage.get(OUTBOX_KEY))[OUTBOX_KEY].streams[0].snapshot.scope.launch_id;
  assert.deepEqual(requests.splice(0),['GET','GET','POST','GET']);
  await storage.set({[cache]:signedWindows});
  const previousGrant = await controller.diagnosticAuthority();
  assert.notEqual(previousGrant.binding,firstV1Grant.binding);
  await storage.set({[cache]:signedLatest});
  const latestGrant = await controller.diagnosticAuthority();
  assert.equal(latestGrant.binding, await digest(JSON.stringify([base,keyHash,scope,device,deviceId,secret,latest.hash])));
  assert.notEqual(latestGrant.binding,firstV1Grant.binding);
  assert.notEqual(latestGrant.binding,previousGrant.binding);
  assert.deepEqual(await previousGrant.send(null,new AbortController().signal),{status:403});
  assert.deepEqual(await firstV1Grant.send(null,new AbortController().signal),{status:403});
  await sender.wake();
  assert.deepEqual(requests.splice(0),['GET'],'same-version notices cannot exchange queued diagnostics');
  assert.deepEqual(await storage.get(OUTBOX_KEY),{});
  await sender.record('extension.ready');
  assert.notEqual((await storage.get(OUTBOX_KEY))[OUTBOX_KEY].streams[0].snapshot.scope.launch_id,firstLaunch);
  assert.equal((await sender.wake()).state,'received');
  assert.deepEqual(requests,['GET','GET','POST']);
  enabled=false;
  assert.equal((await sender.wake()).state,'policy-disabled');
  await storage.set({'agreement.diagnostics-withdrawal-fence.v1':crypto.randomUUID()});
  await sender.wake();
  assert.deepEqual(requests,['GET','GET','POST','GET']);
  assert.equal((await storage.get(oldSetting))[oldSetting],false);
});
