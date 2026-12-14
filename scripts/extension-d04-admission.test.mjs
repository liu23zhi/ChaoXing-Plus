import test from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createHash, randomUUID } from 'node:crypto';
import { createAgreementController, DIAGNOSTICS_OPT_OUT, DIAGNOSTICS_WITHDRAWAL_FENCE } from '../src/extension-agreement-core.js';

const review = readFileSync(new URL('./fixtures/d04-v1.1-reviewed.txt', import.meta.url), 'utf8');
const hash = s => createHash('sha256').update(s).digest('hex');
const base = 'https://first-party.invalid', key = 'fixture-only-ordinary-key';
const deviceKey = 'common.settings.device-id', admitted = 'agreement.device-admission.v1';
const apiKey = 'common.settings.tiku-adapter.key', source = 'common.settings.tiku-adapter.baseurl';
const admission = '/api/extension-logs/status/admission?mode=extension', legacy = '/api/user/device-admission';
const status = '/api/extension-logs/status?mode=extension&device_id=';
const decisions = '/api/agreements/decisions', policy = '/api/extension-logs/receipt-policy?mode=extension';
const summary = '用户协议与必要运行日志告知';

function fixture({trusted = base, origin = base, initial = {}, document = {}, decision = {}} = {}) {
  const values = { [apiKey]: key, ...initial }, requests = [];
  const doc = {version: 'v1.1', body: review, summary, publishedAt:'2026-12-01T02:03:04Z', ...document};
  const proof = 'agd_' + 'Q'.repeat(43), installation = randomUUID();
  const state = { clock:100, needsAcceptance:false, decision: {accepted: true, epoch: 1, ...decision}, doc, online: true,
    reply: packet => Response.json({admitted: true, deviceId: packet.deviceId}), onDecision: () => {},
    policy: {enabled:true,transport:'receipt-v1'}, replyStatus: () => Response.json({accepted: true}) };
  let ctrl;
  function restart() {
    ctrl = createAgreementController({defaultBase: origin, d04ProviderOrigin: trusted, offline: () => !state.online, now: () => state.clock,
      read: async names => structuredClone(Object.fromEntries(names.map(k => [k,values[k]]))),
      write: async v => Object.assign(values,structuredClone(v)), remove: async names => names.forEach(k => delete values[k]),
      async request(url, init) {
        const u = new URL(url);
        assert.equal(u.origin, new URL(origin).origin);
        const path = u.pathname.slice(new URL(origin).pathname.replace(/\/$/,'').length) + u.search;
        requests.push({path, init});
        if (path === legacy || path === admission) return state.reply(JSON.parse(init.body),path);
        if (path.startsWith(status)) return state.replyStatus();
        if (path === '/api/agreements/devices') return Response.json({deviceId: installation,deviceCredential: proof});
        assert.equal(init.headers.Authorization,'Bearer ' + key);
        assert.equal(init.headers['X-Agreement-Device'], proof);
        const common = {deviceId: installation, version: doc.version, content_hash: hash(doc.body)};
        if (path === policy) return Response.json(state.policy);
        if (path === decisions) {
          if (init.method === 'POST') {
            const action = JSON.parse(init.body);
            assert.equal(action.epoch, state.decision.epoch);
            state.decision.epoch++;
            state.decision.accepted = action.action === 'accept';
            state.needsAcceptance = !state.decision.accepted;
            return Response.json({...common,...state.decision,request_id:action.request_id,decidedAt:doc.publishedAt});
          }
          await state.onDecision();
          return Response.json({...common, ...state.decision});
        }
        assert.ok(path.startsWith('/api/agreements/current?') || path === '/api/agreements/status',path);
        return Response.json({...doc, ...common, type:'user_agreement', needsAcceptance:state.needsAcceptance});
      }});
  }
  restart();
  return {values,requests,proof,state,restart,
    admit: (extra = {}) => ctrl.run('admit-device',{base:origin,keyHash:hash(key),...extra}),
    run: (op, data) => ctrl.run(op,data,'settings'), authority: () => ctrl.diagnosticAuthority(), hits: route => requests.filter(r => r.path.startsWith(route))};
}

test('fresh v1.1 admission is an exact first-party transaction, exposing only the ordinary device pair', async () => {
  assert.equal(hash(review),'e9c967cd8432aa719b6f3055548dbd7ec16055b54180ce7198813ba98dfd35d9');
  const f = fixture();
  const pair = await f.admit();
  assert.equal(f.hits(admission).length,1);
  assert.equal(f.hits(legacy).length,0);
  assert.deepEqual(Object.keys(pair).sort(), ['clientInstance','deviceId']);
  assert.equal(f.values[deviceKey],pair.deviceId);
  const {init} = f.hits(admission)[0];
  assert.deepEqual(JSON.parse(init.body),pair);
  assert.deepEqual(init.headers,{Authorization:'Bearer ' + key,'X-Agreement-Device':f.proof,'Content-Type':'application/json'});
  for (const k of ['redirect','credentials','cache','referrerPolicy']) assert.equal(init[k],{redirect:'error',credentials:'omit',cache:'no-store',referrerPolicy:'no-referrer'}[k]);
  f.restart();
  assert.equal((await f.admit()).deviceId,pair.deviceId);
  const scope = await f.authority();
  assert.equal(typeof scope.sendStatus,'function');
  assert.ok(!JSON.stringify(scope).includes(f.proof));
  const report = {queued_batches:1,last_error:'network.timeout'};
  assert.equal((await scope.sendStatus(report)).status,403,'a current enabled receipt policy must precede a status');
  assert.equal(f.hits(status).length,0);
  const checkPolicy = () => scope.send(null,new AbortController().signal);
  await checkPolicy();
  assert.deepEqual(await scope.sendStatus(report),{status:200, body:{accepted:true}});
  const [sent] = f.hits(status);
  assert.equal(sent.path,status + pair.deviceId);
  assert.equal(sent.init.method,'POST');
  assert.deepEqual(JSON.parse(sent.init.body),report);
  assert.deepEqual(sent.init.headers,init.headers);
  assert.equal(f.hits('/api/extension-logs/batches').length,0,'never a receipt');
  f.state.replyStatus = () => Response.json({accepted:true, private:'must not escape'});
  await checkPolicy();
  assert.deepEqual(await scope.sendStatus({queued_batches:0}),{status:200,body:null});
});

test('old device/disabled build, custom origin, changed text/summary, old release or opt-out stays ordinary-only',async () => {
  for (const opts of [
    {trusted:''},{trusted:'http://first-party.invalid'},{trusted:base+'/prefix'},{trusted:'https://other.invalid'},
    {origin:base+'/custom'}, {document:{version:'v1.0'}},{document:{body:review+' '}},{document:{summary:'unreviewed'}},
    {initial:{[DIAGNOSTICS_OPT_OUT]:false}},{initial:{[deviceKey]:randomUUID()}}
  ]) {
    const f = fixture(opts);
    assert.ok(await f.admit(),JSON.stringify(opts));
    assert.equal(f.hits(admission).length,0);
    assert.equal(f.hits(legacy).length,1);
    assert.equal(typeof (await f.authority()).sendStatus,'undefined');
    f.state.doc.body = review; f.state.doc.version = 'v1.1'; f.state.doc.summary = summary;
    delete f.values[DIAGNOSTICS_OPT_OUT];
    assert.ok(await f.admit());
    assert.equal(f.hits(admission).length,0,'a previously admitted device is not adopted or replaced');
  }
});

test('old decision, stale installation, changed release or missing decision never downgrades to legacy',async () => {
  for (const decision of [{epoch:0},{accepted:false},{deviceId:randomUUID()},{version:'v1.0'},{content_hash:hash('changed')}]) {
    const f = fixture({decision});
    assert.equal(await f.admit(),null);
    assert.equal(f.hits(legacy).length + f.hits(admission).length,0);
    assert.equal(f.values[deviceKey],undefined);
  }
});

test('HTTP denial, unrelated conflict or invalid receipt cannot rotate, confirm or fall back, even after restart',async () => {
  for (const [code,receipt] of [[409,{code:'binding_required'}],[422,{code:'consent_required'}],[403,{}],[200,{admitted:true,deviceId:'wrong'}]]) {
    const f = fixture();
    f.state.reply = () => Response.json(receipt,{status:code});
    assert.equal(await f.admit(),null);
    f.restart();
    const [first] = f.hits(admission);
    assert.ok(first);
    assert.equal(await f.admit(),null);
    assert.equal(JSON.parse(f.hits(admission)[1].init.body).deviceId, JSON.parse(first.init.body).deviceId);
    assert.equal(f.values[deviceKey],undefined);
    f.values[DIAGNOSTICS_OPT_OUT]=false;
    assert.equal(await f.admit(),null);
    assert.equal(f.hits(legacy).length,0);
    assert.equal(f.hits(admission).length,2);
  }
});

test('two explicit conflicts consume one rotation across restarts; matching receipt is mandatory',async () => {
  const f = fixture();
  f.state.reply = () => Response.json({code:'DEVICE_ID_CONFLICT'},{status:409});
  assert.equal(await f.admit(),null);
  f.restart();
  assert.equal(await f.admit(),null);
  assert.equal(f.hits(admission).length,2);
  assert.equal(new Set(f.hits(admission).map(r=>JSON.parse(r.init.body).deviceId)).size,2);
  assert.equal(f.values[deviceKey],undefined);
});

test('private sender checks shape, fresh decision, admission, opt-out, fence, source, network and deadline before dispatch',async () => {
  const f = fixture(); await f.admit();
  const a = await f.authority(), signal = AbortSignal.abort();
  for (const invalid of [{},{last_error:'sync.failed'},{queued_batches:0,last_error:'sync.failed'},
    {queued_batches:-1},{queued_batches:1.2},{queued_batches:65},{queued_batches:1,extra:'x'},
    {queued_batches:1,last_error:'raw message'},{queued_batches:1,last_error:undefined}]) {
    assert.equal((await a.sendStatus(invalid)).status,400);
  }
  await a.send(null,new AbortController().signal);
  const good = {queued_batches:64};
  await a.sendStatus(good,signal);
  await a.sendStatus(good,undefined,()=>false);
  const check = async (mutate,restore) => {
    mutate();
    assert.equal(typeof (await f.authority()).sendStatus,'undefined');
    assert.equal((await a.sendStatus(good)).status,403);
    restore();
  };
  const saved=f.values[admitted];
  await check(()=>f.state.decision.epoch++,()=>f.state.decision.epoch--);
  await check(()=>f.state.decision.accepted=false,()=>f.state.decision.accepted=true);
  await check(()=>f.values[DIAGNOSTICS_WITHDRAWAL_FENCE]=randomUUID(),()=>delete f.values[DIAGNOSTICS_WITHDRAWAL_FENCE]);
  await check(()=>f.values[DIAGNOSTICS_OPT_OUT]=false,()=>delete f.values[DIAGNOSTICS_OPT_OUT]);
  await check(()=>delete f.values[admitted],()=>f.values[admitted]=saved);
  await check(()=>f.values[source]='https://other.invalid',()=>delete f.values[source]);
  await check(()=>f.state.online=false,()=>f.state.online=true);
  f.state.onDecision=()=>{f.values[DIAGNOSTICS_OPT_OUT]=false};
  assert.equal((await a.sendStatus(good)).status,403);
  assert.equal(f.hits(status).length,0);
});

test('an ambiguous or later disabled policy cannot authorize a status or echo inherited error text',async () => {
  const f = fixture(); await f.admit();
  const a = await f.authority(), checkPolicy = () => a.send(null,new AbortController().signal);
  for (const value of [{enabled:false,transport:'receipt-v1'},{enabled:true,transport:'legacy'},{enabled:1,transport:'receipt-v1'}]) {
    f.state.policy = value;
    await checkPolicy();
    assert.equal((await a.sendStatus({queued_batches:1})).status,403);
    assert.equal(f.hits(status).length,0);
  }
  f.state.policy = {enabled:true,transport:'receipt-v1'};
  await checkPolicy();
  const inherited = Object.assign(Object.create({last_error:'private free text'}),{queued_batches:1});
  await a.sendStatus(inherited);
  assert.ok(f.hits(status).every(({init})=>!init.body.includes('private free text')));
  f.state.policy.enabled = false;
  await checkPolicy();
  const calls = f.hits(status).length;
  assert.equal((await a.sendStatus({queued_batches:1})).status,403);
  assert.equal(f.hits(status).length,calls);
});

test('source, opt-out or proof changes while D04 admission is in flight never confirm the wrong subject',async () => {
  for (const mutate of [f => {f.values[source]='https://different.invalid'},f => {f.values[DIAGNOSTICS_OPT_OUT]=false},
    f => {f.values[DIAGNOSTICS_WITHDRAWAL_FENCE]=randomUUID()},
    f => {delete f.values[Object.keys(f.values).find(k=>k.startsWith('agreement.device.') && k!=='agreement.device-admission.v1')]}]) {
    const f = fixture();
    f.state.reply = packet => {
      mutate(f);
      return Response.json({admitted:true,deviceId:packet.deviceId});
    };
    assert.equal(await f.admit(),null);
    assert.equal(f.hits(admission).length,1);
    assert.equal(f.hits(legacy).length,0);
    assert.equal(f.values[deviceKey],undefined);
    assert.equal(f.values[admitted],undefined);
  }
});

test('withdraw and explicitly reaccept: status waits for explicit same-slot admission with matching renewed receipt',async () => {
  const f = fixture(), pair = await f.admit(), doc = {version:'v1.1',hash:hash(review)};
  assert.equal(typeof (await f.authority()).sendStatus,'function');
  assert.equal((await f.run('prepare-withdraw',doc)).withdrawReady,true);
  assert.equal((await f.run('withdraw',doc)).withdrawResult,'withdrawn');
  assert.equal(typeof (await f.authority()).sendStatus,'undefined');
  await f.run('review-withdrawn');
  await f.run('prepare',doc);
  f.state.clock += 5000;
  assert.equal((await f.run('accept',doc)).phase,'accepted');
  assert.equal(f.hits(admission).length,1,'no registration while reading or signing');
  f.restart();
  assert.equal(typeof (await f.authority()).sendStatus,'undefined');
  assert.equal((await f.admit({readOnly:true})).deviceId,pair.deviceId);
  assert.equal(f.hits(admission).length,1,'passive lookup is not a renewal');
  for (const reply of [() => Response.json({code:'DEVICE_ID_CONFLICT'},{status:409}),
    () => { throw new Error('lost reply') },() => Response.json({admitted:true,deviceId:randomUUID()})]) {
    f.state.reply=reply;
    assert.equal((await f.admit()).deviceId,pair.deviceId,'old ordinary admission survives a status-only refusal');
    assert.equal(typeof (await f.authority()).sendStatus,'undefined');
    assert.equal(f.hits(legacy).length,0);
  }
  f.state.reply=packet=>Response.json({admitted:true,deviceId:packet.deviceId});
  assert.equal((await f.admit()).deviceId,pair.deviceId);
  assert.equal(typeof (await f.authority()).sendStatus,'function');
  assert.equal(f.hits(admission).length,5);
  assert.deepEqual([...new Set(f.hits(admission).map(r=>JSON.parse(r.init.body).deviceId))],[pair.deviceId]);
  f.values[apiKey]='different-token';
  assert.equal(typeof (await f.authority()).sendStatus,'undefined');
  assert.equal(await f.admit(),null);
  assert.equal(f.hits(admission).length,5);
});

test('pending D04 renewal after opt-out does not swallow explicit ordinary business ID conflict recovery',async () => {
  const f = fixture(), pair = await f.admit(), doc = {version:'v1.1',hash:hash(review)};
  assert.equal((await f.run('prepare-withdraw',doc)).withdrawReady,true);
  assert.equal((await f.run('withdraw',doc)).withdrawResult,'withdrawn');
  await f.run('review-withdrawn');
  await f.run('prepare',doc); f.state.clock += 5000;
  assert.equal((await f.run('accept',doc)).phase,'accepted');
  f.values[DIAGNOSTICS_OPT_OUT] = false;
  f.restart();
  assert.equal((await f.admit()).deviceId,pair.deviceId);
  assert.equal((await f.admit({rejectedId:randomUUID()})).deviceId,pair.deviceId);
  assert.equal(f.hits(legacy).length,0,'neither a status refusal nor a foreign ID triggers recovery');

  f.state.reply=({deviceId},path)=>{
    assert.equal(path,legacy);
    if (deviceId !== pair.deviceId) return Response.json({admitted:true, deviceId});
    f.state.needsAcceptance=true; f.state.decision={accepted:false,epoch:0};
    return Response.json({code:'DEVICE_ID_CONFLICT'},{status:409});
  };
  assert.equal(await f.admit({rejectedId:pair.deviceId}),null,'the ordinary server conflict starts existing recovery, not D04 renewal');
  assert.equal(f.hits(legacy).length,1);
  assert.equal(f.values[deviceKey],pair.deviceId,'replacement cannot be published before its own confirmed admission');
  assert.equal(await f.admit(),null,'replacement is pending agreement');
  await f.run('prepare',doc); f.state.clock += 5000;
  assert.equal((await f.run('accept',doc)).phase,'accepted');
  const next = await f.admit();
  assert.ok(next);
  assert.notEqual(next.deviceId,pair.deviceId);
  assert.equal(f.hits(legacy).length,2);
  assert.equal(f.hits(admission).length,1,'recovery cannot allocate a new D04 slot');
  assert.equal(typeof (await f.authority()).sendStatus,'undefined');
});
