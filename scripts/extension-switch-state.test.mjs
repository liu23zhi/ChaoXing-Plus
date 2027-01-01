import assert from 'node:assert/strict';
import test from 'node:test';
import {setImmediate as drain} from 'node:timers/promises';
import {createAgreementController, digest, LEARNING_ENABLED_KEY, AGREEMENT_VIEW_KEY,
  CONFIRMED_ADMISSION, DIAGNOSTICS_WITHDRAWAL_FENCE, AGREEMENT_WITHDRAWAL_HOLD_KEY} from '../src/extension-agreement-core.js';
import {registerExtensionSwitchState} from '../src/extension-switch-state.js';

const base = 'https://switch.invalid', key = 'fixture-key', device = 'fixture-device';
const deviceId = '7075530c-7398-40eb-b5b1-9f1ce331f762', deviceCredential = 'agd_' + 'a'.repeat(43);
const previous = {version:'v1.3-extension',hash:'2fea41dd85cd09aa84eb89a163a13c48b37eade993ecff7bcedfb11379fcdf94'};
const automatic = {version:'v1.0',hash:'93a4c6d73427092e5b2f0154549bf40b70dfcae81f65a41128e3abdc9739b1c2'};
const accepted = {phase:'accepted'};
function area(initial = {}) {
  const data = {...initial};
  return {data, async get(keys) {return Object.fromEntries([keys].flat().map(k=>[k,data[k]]));},
    async set(update) {Object.assign(data,update);}, async remove(key) {delete data[key];}};
}
async function fixture() {
  const scope = await digest(JSON.stringify([base,device])), keyHash = await digest(key);
  const oldProof = await digest(JSON.stringify([keyHash,deviceCredential,null]));
  const proof = await digest(JSON.stringify([keyHash,deviceCredential,null,automatic.hash]));
  const cache = 'agreement.cache.'+scope;
  const session = area(), local = area({
    'common.settings.tiku-adapter.baseurl':base, 'common.settings.tiku-adapter.key':key,
    'common.settings.device-id':device, 'extension.diagnostics.enabled.v2':false,
    ['agreement.device.'+scope]: {deviceId,deviceCredential},
    ['agreement.key-base.'+keyHash]:base, 'agreement.approved-provider.v1': {base,rawBase:base,key},
    [cache]: {deviceId,acceptedVersion:automatic.version,document:automatic,offlineProof:proof}
  });
  const events=[], settings={enabled:true};
  const controller=createAgreementController({read:local.get,write:local.set,defaultBase:base,offline:()=>settings.offline,
    request:async(url,init)=>{
      events.push({url,...init});
      if (init.method==='GET') {
        if (settings.pause) await settings.pause;
        return Response.json({transport:'receipt-v1',enabled:settings.enabled});
      }
      return new Response(null,{status:204});
    }});
  let listener, startup;
  const start=()=>registerExtensionSwitchState({runtime:{onStartup:{addListener(fn){startup=fn;}}},storage:{local,session,onChanged:{addListener(fn){listener=fn;}}}},controller.diagnosticAuthority);
  function set(k,value) {
    const oldValue=local.data[k];
    local.data[k]=value;
    listener({[k]:{oldValue,newValue:value}},'local');
  }
  const admit=()=>set(CONFIRMED_ADMISSION,{deviceId:device,base,keyHash});
  const posts=()=>events.filter(x=>x.method==='POST').map(x=>JSON.parse(x.body));
  start();
  return {settings,local,session,cache,events,set,admit,posts,start,controller,proof,oldProof,startup:()=>startup()};
}
async function waitFor(predicate) {
  const until=Date.now()+4000;
  while (!predicate() && Date.now()<until) await drain();
  assert.ok(predicate(),'the expected observation did not arrive');
}

test('only an admitted, signed ordinary extension reports the initial device snapshot and real transitions',async()=>{
  const f=await fixture();
  f.set(AGREEMENT_VIEW_KEY,accepted);
  assert.equal(await f.controller.diagnosticAuthority({forSwitch:true}),null);
  await drain();
  assert.equal(f.events.length,0,'no implicit admission or upload');
  f.admit();
  await waitFor(()=>f.posts().length===1);
  f.set(LEARNING_ENABLED_KEY,false);
  f.set(LEARNING_ENABLED_KEY,true);
  await waitFor(()=>f.posts().length===3);
  assert.deepEqual(f.posts(),[
    {device_id:device,enabled:true,changed:false},
    {device_id:device,enabled:false,changed:true},
    {device_id:device,enabled:true,changed:true}
  ]);
  for (const event of f.events.filter(x=>x.method==='POST')) {
    assert.equal(event.url,base+'/api/extension-logs/switch-state');
    assert.equal(event.headers['X-Agreement-Device'],deviceCredential);
    assert.equal(event.headers.Authorization,'Bearer '+key);
    assert.equal(event.credentials,'omit');
    assert.equal(event.redirect,'error');
  }
  await waitFor(()=>Object.values(f.session.data).some(x=>x?.enabled===true));
  assert.doesNotMatch(JSON.stringify(f.session.data),/fixture-|agd_/);
  f.start();
  f.set(AGREEMENT_VIEW_KEY,accepted);
  f.set(LEARNING_ENABLED_KEY,true);
  f.set(LEARNING_ENABLED_KEY,false);
  await waitFor(()=>f.posts().length===4);
  assert.equal(f.posts().at(-1).enabled,false,'a duplicate snapshot does not count as an opening');
});

test('exact v1.3 sites retain switch reports, but their policy check and acknowledgement cannot cross a notice change', async()=>{
  const f=await fixture();
  const saved=f.local.data[f.cache];
  saved.document=previous;
  saved.acceptedVersion=previous.version;
  saved.offlineProof=f.oldProof;
  f.admit();
  await waitFor(()=>Object.values(f.session.data).some(x=>x?.enabled===true));
  const grant=await f.controller.diagnosticAuthority({forSwitch:true});
  const signal=new AbortController().signal;
  assert.equal((await grant.send(null,signal)).status,200);
  saved.document=automatic;
  assert.equal(await f.controller.diagnosticAuthority({forSwitch:true}),null);
  saved.acceptedVersion=automatic.version;
  assert.equal(await f.controller.diagnosticAuthority({forSwitch:true}),null);
  saved.offlineProof=f.proof;
  assert.equal(await grant.sendSwitch(false,true,signal),false);
  f.set(AGREEMENT_VIEW_KEY,accepted);
  await waitFor(()=>f.posts().length===2);
  assert.deepEqual(f.posts(),[0,1].map(()=>({device_id:device,enabled:true,changed:false})));
});

for (const [version, hash] of [
  ['v1.0', 'a6036a4ee6e194bc2a085447417596a6f1f4cb585cb6fe4be3d257567aed2a54'],
  ['v1.0', '6870b60240f47a3db880ba7cde2cfcfa5ee19cbfccc48a98ddbfea0a2bbce887'],
  ['v1.0', '881bbf7472d15bbb8e1a4e3da809c4efe9bb2c46f9d22b6e5ec91c23874aaf1b'],
  ['v1.0', '0762f23028b441737c54785ed58f3a6cbcca27aa92a2d692a03928f3fb42c016'],
  ['v1.0', '30c6544c1425ede959e7ce6f5611990a67e7f2c83665e0b6f328d8c567caa305'],
  ['v1.0', '3f4434fa3d06ba0dc285ed3ad9cafa27b4046440c4e11a788f57de9eac643ca0']
]) test(`notice ${version} text ${hash.slice(0, 8)} requires its own consent proof, policy and switch acknowledgement`,async()=>{
  const f=await fixture();
  f.admit();
  await waitFor(()=>Object.values(f.session.data).some(x=>x?.enabled===true));
  const before=await f.controller.diagnosticAuthority({forSwitch:true});
  const signal=new AbortController().signal;
  assert.equal((await before.send(null,signal)).status,200);
  const saved=f.local.data[f.cache];
  saved.document={version,hash};
  saved.acceptedVersion=version;
  assert.equal(await f.controller.diagnosticAuthority({forSwitch:true}),null);
  saved.offlineProof=await digest(JSON.stringify([await digest(key),deviceCredential,null,saved.document.hash]));
  const after=await f.controller.diagnosticAuthority({forSwitch:true});
  assert.notEqual(after.binding,before.binding);
  assert.equal(await before.sendSwitch(false,true,signal),false);
  assert.equal(await after.sendSwitch(false,true,signal),false,'prior policy checks cannot carry over');
  f.set(AGREEMENT_VIEW_KEY,accepted);
  await waitFor(()=>f.posts().length===2);
  f.set(LEARNING_ENABLED_KEY,false);
  await waitFor(()=>f.posts().length===3);
  assert.deepEqual(f.posts(),[
    {device_id:device,enabled:true,changed:false},
    {device_id:device,enabled:true,changed:false},
    {device_id:device,enabled:false,changed:true}
  ]);
});

test('server denial, withdrawn identity and old notices do not send switch observations',async()=>{
  const f=await fixture();
  f.settings.enabled=false;
  f.admit();
  await waitFor(()=>f.events.length===1);
  await drain();
  assert.equal(f.posts().length,0);
  f.settings.enabled=true;
  f.local.data[f.cache].document={version:'v1.2-retention'};
  f.local.data[f.cache].acceptedVersion='v1.2-retention';
  f.local.data[f.cache].offlineProof=f.oldProof;
  f.local.data['extension.diagnostics.enabled.v2']=true;
  assert.equal(await f.controller.diagnosticAuthority({forSwitch:true}),null);
  f.local.data[f.cache].document={version:'v1.0',hash:'bf373d707b4ed613a435174bcb5839029380e932aa19d367835bb66509124eed'};
  f.local.data[f.cache].acceptedVersion='v1.0';
  assert.equal(await f.controller.diagnosticAuthority({forSwitch:true}),null);
  f.local.data[f.cache].document=automatic;
  assert.equal(await f.controller.diagnosticAuthority({forSwitch:true}),null,'an old v1.0 receipt cannot sign a replacement text');
  f.local.data[f.cache].offlineProof=f.proof;
  let finish;
  f.settings.pause=new Promise(resolve=>{finish=resolve;});
  f.set(LEARNING_ENABLED_KEY,false);
  await waitFor(()=>f.events.length===2);
  f.set(LEARNING_ENABLED_KEY,true);
  f.set(AGREEMENT_WITHDRAWAL_HOLD_KEY,'withdrawn');
  f.set(DIAGNOSTICS_WITHDRAWAL_FENCE,crypto.randomUUID());
  assert.ok(f.events[1].signal.aborted);
  finish();
  f.set(LEARNING_ENABLED_KEY,false);
  f.start();
  f.set(LEARNING_ENABLED_KEY,true);
  assert.deepEqual(await f.controller.diagnosticAuthority({forSwitch:true}),{state:'withdrawn'});
  await drain();
  assert.equal(f.events.length,2);
  assert.deepEqual(f.posts(),[]);
});

test('rapid toggling coalesces backlog but preserves the final state and the last actual opening',async()=>{
  const f=await fixture();
  f.admit();
  await waitFor(()=>f.posts().length===1);
  let finish;
  f.settings.pause=new Promise(resolve=>{finish=resolve;});
  f.set(LEARNING_ENABLED_KEY,false);
  await waitFor(()=>f.events.length===3);
  for(let i=0;i<20;i++) f.set(LEARNING_ENABLED_KEY,i%2===0);
  finish();
  await waitFor(()=>f.posts().length===4);
  assert.deepEqual(f.posts().map(x=>x.enabled),[true,false,true,false]);
});

test('a lost admission cancels queued transitions and cannot reuse a policy check from another device',async()=>{
  const f=await fixture();
  f.admit();
  await waitFor(()=>Object.values(f.session.data).some(x=>x?.enabled===true));
  const grant=await f.controller.diagnosticAuthority({forSwitch:true});
  const signal=new AbortController().signal;
  assert.equal((await grant.send(null,signal)).status,200);
  let finish;
  f.settings.pause=new Promise(resolve=>{finish=resolve;});
  f.set(LEARNING_ENABLED_KEY,false);
  await waitFor(()=>f.events.length===4);
  f.set(LEARNING_ENABLED_KEY,true);
  f.set(CONFIRMED_ADMISSION,undefined);
  assert.deepEqual(f.session.data,{});
  assert.ok(f.events.at(-1).signal.aborted);
  finish();
  assert.equal(await grant.sendSwitch(false,true,signal),false);
  await drain();
  assert.deepEqual(f.posts(),[{device_id:device,enabled:true,changed:false}]);
});

test('startup after an offline change refreshes only the snapshot and never connects after withdrawal',async()=>{
  const f=await fixture();
  f.admit();
  await waitFor(()=>Object.values(f.session.data).some(x=>x?.enabled===true));
  f.settings.offline=true;
  f.set(LEARNING_ENABLED_KEY,false);
  await drain();
  assert.equal(f.events.length,2);
  f.settings.offline=false;
  f.startup();
  await waitFor(()=>f.posts().length===2);
  assert.deepEqual(f.posts().at(-1),{device_id:device,enabled:false,changed:false});
  f.set(AGREEMENT_WITHDRAWAL_HOLD_KEY,'withdrawn');
  f.start();
  f.startup();
  await drain();
  assert.equal(f.events.length,4);
});
