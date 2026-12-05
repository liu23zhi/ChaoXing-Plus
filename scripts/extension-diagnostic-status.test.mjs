import assert from 'node:assert/strict';
import {readFile} from 'node:fs/promises';
import test from 'node:test';
import vm from 'node:vm';
import {createReceiptDiagnostics, registerReceiptDiagnostics, OUTBOX_KEY, DIAGNOSTICS_OPT_OUT} from '../src/extension-diagnostic-receipt.js';

const sessionKey = 'extension.diagnostics.launch.receipt-v1', kind = 'chaoxing-plus:extension-diagnostics';
function area() {
  const values = {};
  return {values, async get(key) { return structuredClone({[key]:values[key]}); },
    async set(patch) { Object.assign(values,structuredClone(patch)); }, async remove(key) { delete values[key]; }};
}
const ttl = 86_400_000;
function setup() {
  const store=area(), session=area(), reports=[], entries=[], env={online:true,allowed:true,capable:true,policy:true,now:Date.now()};
  const authority=async () => !env.allowed ? {} : {binding:'first',deviceId:'owned-device',
    async send(packet) {
      if (!packet) return {status:200,body:{transport:'receipt-v1',enabled:env.policy}};
      entries.push(packet);
      if (env.response) return env.response(packet);
      const {batch_id,entries:items,...scope}=packet;
      return {status:201,body:{batch_id,scope,accepted_event_ids:items.map(i=>i.event_id)}};
    },
    ...(env.capable ? {async sendStatus(report,signal,canDispatch) {
      await env.beforeSend?.();
      if (!signal.aborted && canDispatch()) reports.push(structuredClone(report));
      if (env.rejectStatus) throw Error('fixture status unavailable');
      return {status:200,body:{accepted:true}};
    }} : {})
  };
  const opts={storage:store,session,version:'6.3.0',authority,now:()=>env.now,online:()=>env.online,
    schedule:()=>Symbol('manual'), cancel(){}};
  const start=()=>createReceiptDiagnostics(opts);
  return {env,store,session,reports,entries,authority,start};
}

test('actual batches count staged immutable prefix, unstaged suffix and independent launches; event names are not upload errors', async () => {
  const {env,session,reports,start}=setup(), d=start();
  await d.record('runtime.error'); assert.deepEqual(reports.at(-1),{queued_batches:1});
  env.response=()=>({status:200,body:{}}); await d.wake();
  for(let i=0;i<24;i++) await d.record('sync.failed');
  assert.deepEqual(reports.at(-1),{queued_batches:2}); // staged one + 24
  await d.record('network.offline');
  assert.deepEqual(reports.at(-1),{queued_batches:3}); // staged one + 25
  await session.remove(sessionKey);
  await start().record('extension.ready');
  assert.deepEqual(reports.at(-1),{queued_batches:4});
});
test('only actual classified upload failures carry an error; no exception or response text, unknown is omitted',async()=>{
  const {env,reports,start}=setup(), d=start(); await d.record('sync.success');
  env.response=()=>{throw new DOMException('sensitive message','TimeoutError');}; await d.wake();
  assert.deepEqual(reports.at(-1),{queued_batches:1,last_error:'network.timeout'});
  env.now+=2000;
  env.response=()=>({status:503}); await d.wake();
  assert.deepEqual(reports.at(-1),{queued_batches:1,last_error:'sync.failed'});
  env.now+=4000;
  env.response=()=>{throw Error('network.timeout sensitive message');}; await d.wake();
  assert.deepEqual(reports.at(-1),{queued_batches:1});
  env.now+=8000;
  env.response=()=>({status:200,body:{sensitive:'not a receipt'}}); await d.wake();
  assert.deepEqual(reports.at(-1),{queued_batches:1});
});
test('offline status and failed POST have no replay or durable queue, reconnect evaluates current receipts; no zero from drain/expiry/restart',async()=>{
  const {env,store,session,reports,start}=setup(),d=start();
  env.rejectStatus=true; await d.record('sync.success');
  assert.deepEqual(reports,[{queued_batches:1}]);
  env.online=false; await d.record('extension.ready'); await d.wake();
  assert.equal(reports.length,1);
  assert.doesNotMatch(JSON.stringify([store.values,session.values]),/queued_batches|last_error/);
  env.online=true; env.rejectStatus=false;
  await d.wake(); await start().wake(); assert.equal(reports.length,1);
  await d.record('runtime.error'); env.now+=ttl; await d.wake();
  assert.deepEqual(reports,[{queued_batches:1},{queued_batches:1}]);
});
test('missing status capability, no policy, opt-out and a changed generation before dispatch cannot post',async()=>{
  const {env,store,reports,start}=setup(),d=start();
  env.capable=false; await d.record('extension.ready'); await d.wake();
  env.capable=true; env.policy=false; await d.record('extension.ready');
  env.policy=true; env.allowed=false; await d.record('extension.ready');
  env.allowed=true; await store.set({[DIAGNOSTICS_OPT_OUT]:false}); await d.record('extension.ready');
  await store.set({[DIAGNOSTICS_OPT_OUT]:true});
  env.beforeSend=async()=>{await store.set({[DIAGNOSTICS_OPT_OUT]:false});d.changed({[DIAGNOSTICS_OPT_OUT]:{}},'local');};
  await d.record('runtime.error'); await d.wake(); assert.deepEqual(reports,[]);
});
test('malformed or foreign stored stream is not evidence for a count',async()=>{
  const {env,store,reports,start}=setup(),d=start();
  await d.record('extension.ready');
  const data=structuredClone(store.values[OUTBOX_KEY]), bogus=structuredClone(data.streams[0]);
  bogus.snapshot.scope.launch_id=crypto.randomUUID(); bogus.snapshot.scope.device_id='other-device';
  data.streams.push(bogus); await store.set({[OUTBOX_KEY]:data});
  env.response=()=>({status:503}); await d.wake();
  assert.deepEqual(reports,[{queued_batches:1}]);
});

function hook() {
  const listeners=new Set();
  return {addListener:f=>listeners.add(f),removeListener:f=>listeners.delete(f),
    emit(...args){for(const f of listeners)f(...args);},listeners};
}
const origin='chrome-extension://fixture';
const ownedTab={id:8,status:'complete',incognito:false,url:origin+'/extension-agreement.html'};
const ownContext={contextType:'TAB',tabId:8,frameId:0,incognito:false,documentUrl:ownedTab.url,
  documentOrigin:origin,documentId:'c3199341-d6d6-4d6e-aa55-024673541e09'};
const lifecycle=['onCreated','onUpdated','onRemoved','onReplaced','onAttached','onDetached'];
function browser(t) {
  const f=setup(),runtime={getURL:p=>origin+'/'+p,id:'fixture',getManifest:()=>({version:'6.3.0'}),
    onMessage:hook(),onInstalled:hook(),onStartup:hook()};
  let input=[ownedTab], contexts=[ownContext], queries=0;
  runtime.getContexts=async filter=>{assert.deepEqual(filter,{contextTypes:['TAB']}); return structuredClone(contexts);};
  let observation=()=>{};
  const tabs={...Object.fromEntries(lifecycle.map(k=>[k,hook()])),async query(filter){
    assert.deepEqual(filter,{}); await observation(++queries); return structuredClone(input);
  }};
  const api={tabs,extension:{isAllowedIncognitoAccess:async()=>false},storage:{local:f.store,session:f.session,onChanged:hook()},runtime};
  const previous=Object.getOwnPropertyDescriptor(navigator,'onLine');
  Object.defineProperty(navigator,'onLine',{configurable:true,get:()=>f.env.online});
  t.after(()=>{if(previous)Object.defineProperty(navigator,'onLine',previous);else delete navigator.onLine;});
  t.mock.method(Date,'now',()=>f.env.now);
  registerReceiptDiagnostics(api,f.authority);
  const popup={id:'fixture',url:runtime.getURL('popup.html')},content={id:'fixture',tab:{id:8},frameId:0,url:'https://school.chaoxing.com/'};
  const message=(op,sender=popup,extra={})=>new Promise(resolve=>{
    for(const fn of runtime.onMessage.listeners)if(fn({kind,op,...extra},sender,resolve))return;
    resolve(false);
  });
  return {...f,api,tabs,runtime,popup,content,message,queries:()=>queries,observe:fn=>{observation=fn;},setTabs:a=>{input=a;},setContexts:a=>{contexts=a;}};
}
test('a trusted popup can prove a new, bounded no-source interval; no tab metadata or status is stored',async t=>{
  const b=browser(t);
  // Do not turn the registration wake or a content online wake into an observation.
  await b.message('online',b.content); b.runtime.onStartup.emit(); await b.message('online',b.content);
  assert.equal(b.queries(),0); assert.deepEqual(b.reports,[]);
  await b.message('inspect'); assert.equal(b.queries(),2); assert.deepEqual(b.reports,[{queued_batches:0}]);
  assert.doesNotMatch(JSON.stringify([b.store.values,b.session.values]),/queued_batches|last_error|extension-agreement\.html/);
  for(const e of lifecycle)assert.equal(b.tabs[e].listeners.size,0,'observation listeners must be removed');
});
test('actual content and worker preserve the event clock across delayed delivery and exact retry',async t=>{
  const b=browser(t);
  const occurred=Date.now()-5_123;
  const messages=[], hooks=new Map();
  const window={addEventListener:(name,fn)=>hooks.set(name,fn)};
  window.top=window;
  // Run the actual bootstrap but keep its DOM in loading state. Only the
  // owned offline event is produced; no page application or remote site runs.
  vm.runInNewContext(await readFile(new URL('../src/extension-entry.js',import.meta.url),'utf8'), {
    window, document:{documentElement:{},readyState:'loading',addEventListener(){},querySelectorAll:()=>[]},
    location:{href:b.content.url},btoa,Date:{now:()=>occurred},
    chrome:{runtime:{id:b.content.id,sendMessage:message=>messages.push(structuredClone(message))}},
  });
  hooks.get('offline')();
  assert.equal(messages.length,1);
  const {op,kind:messageKind,...wire}=messages[0];
  assert.equal(messageKind,kind);
  assert.deepEqual(wire,{event:'network.offline',duration_ms:undefined,event_at:occurred});
  await b.message(op,b.content,wire);
  b.env.response=()=>({status:429});
  await b.message('online',b.content);
  assert.equal(b.entries.length,1);
  assert.equal(b.entries[0].entries[0].time,new Date(occurred).toISOString());
  b.env.now+=2000;
  b.env.response=()=>({status:503});
  await b.message('online',b.content);
  b.env.response=undefined;
  b.env.now+=4000;
  await b.message('online',b.content);
  assert.equal(b.entries.length,3);
  assert.equal(JSON.stringify(b.entries[1]),JSON.stringify(b.entries[0]));
  assert.equal(JSON.stringify(b.entries[2]),JSON.stringify(b.entries[0]));
  assert.equal(b.store.values[OUTBOX_KEY].streams[0].snapshot.entries.length,0);
});
test('a tab opened before consent reports fresh readiness after consent without a reload',async t=>{
  const b=browser(t);
  b.env.policy=false;
  b.env.capable=false;
  const messages=[], pending=[];
  const window={addEventListener(){}};
  window.top=window.self=window;
  const context=vm.createContext({
    window, mountCxAgreement(){}, location:{href:b.content.url}, btoa, Event, CustomEvent, setTimeout, clearTimeout,
    Date:{now:()=>b.env.now},
    document:{
      documentElement:{dataset:{},setAttribute(){},removeAttribute(){},appendChild(){}}, readyState:'complete',
      addEventListener(){},dispatchEvent(){},querySelectorAll:()=>[],querySelector:()=>null,
      getElementById:()=>null,createElement:()=>({dataset:{},appendChild(){}}),
    },
    chrome:{
      runtime:{...b.runtime,sendMessage(message, reply) {
        if (message.kind !== kind) return reply?.(null);
        const {op,...fields}=structuredClone(message);
        delete fields.kind;
        messages.push({op,...fields});
        pending.push(b.message(op,b.content,fields).then(reply));
      }},
      storage:{onChanged:b.api.storage.onChanged,local:{get(_keys, reply){reply({});}}},
    },
  });
  vm.runInContext(await readFile(new URL('../src/extension-entry.js',import.meta.url),'utf8'),context);
  await context.__CXPLUS_EXTENSION_BOOT__;
  await Promise.all(pending.splice(0));
  await b.message('online',b.content);
  assert.equal(b.store.values[OUTBOX_KEY],undefined,'no pre-consent event may be retained');
  assert.deepEqual(b.entries,[]);
  assert.equal(messages.filter(m=>m.event==='extension.ready').length,1);

  b.env.now+=1000;
  b.env.policy=true;
  const view='agreement.view.v1';
  const accept=()=>b.api.storage.onChanged.emit({[view]:{oldValue:{phase:'pending'},newValue:{phase:'accepted'}}},'local');
  accept();
  await Promise.all(pending.splice(0));
  await b.message('online',b.content);
  t.diagnostic('authorized entries: '+JSON.stringify(b.entries.flatMap(p=>p.entries.map(e=>e.event))));
  assert.deepEqual(b.entries.flatMap(p=>p.entries.map(e=>[e.event,e.time])),
    [['extension.ready',new Date(b.env.now).toISOString()]]);
  accept();
  await Promise.all(pending.splice(0));
  await b.message('online',b.content);
  assert.equal(b.entries.length,1,'presentation refresh cannot duplicate a queued readiness event');
});
test('worker does not substitute receipt time for invalid or missing producer time',async t=>{
  const b=browser(t);
  for(const invalid of [undefined,null,NaN,Infinity,1.5,'123',-1,Number.MAX_SAFE_INTEGER]) {
    await b.message('record',b.content,{event:'extension.ready',event_at:invalid});
  }
  // A delayed old message must not extend the 24-hour storage window.
  await b.message('record',b.content,{event:'extension.ready',event_at:Date.now()-ttl-1000});
  await b.message('online',b.content);
  assert.deepEqual(b.entries,[]);
  assert.equal(b.store.values[OUTBOX_KEY],undefined);
});
test('a backward clock change before worker delivery keeps occurrence time without extending queue age',async t=>{
  const b=browser(t);
  const before=Date.now(), occurred=before+1500;
  await b.message('record',b.content,{event:'runtime.error',event_at:occurred});
  const parked=b.store.values[OUTBOX_KEY].streams[0];
  assert.ok(parked.firstAt>=before && parked.firstAt<occurred);
  await b.message('online',b.content);
  assert.equal(b.entries[0].entries[0].time,new Date(occurred).toISOString());
  assert.equal(Object.hasOwn(b.entries[0].entries[0],'event_at'),false);
});
test('a late older event cannot inherit a newer pending stream deadline',async()=>{
  const {env,entries,start}=setup(), d=start();
  await d.record('extension.ready');
  await d.record('runtime.error',undefined,env.now-ttl+200);
  env.now+=200;
  await d.wake();
  assert.deepEqual(entries,[]);
});
test('redacted, incomplete, navigating, foreign or producer tab or unstable enumeration does not prove zero',async t=>{
  const b=browser(t); await b.message('online',b.content);
  for (const tab of [{id:9,status:'complete',incognito:false}, {...ownedTab,status:'loading'}, {...ownedTab,pendingUrl:'https://school.chaoxing.com/'},
    {...ownedTab,url:'https://school.chaoxing.com/'}, {...ownedTab,url:'chrome-extension://other/extension-agreement.html'}]) {
    b.setTabs([tab]); await b.message('inspect');
  }
  b.setTabs([ownedTab]); b.observe(()=>b.tabs.onReplaced.emit()); await b.message('inspect');
  assert.deepEqual(b.reports,[]);
  // Even if two individually safe samples disagree, evidence is incomplete.
  let i=0;b.observe(()=>b.setTabs([{...ownedTab,id:++i}]));await b.message('inspect');
  assert.deepEqual(b.reports,[]);
});
test('a producer arriving during observation or tab change at final dispatch invalidates zero',async t=>{
  const b=browser(t); await b.message('online',b.content);
  b.env.beforeSend=()=>b.tabs.onCreated.emit(); await b.message('inspect');
  assert.deepEqual(b.reports,[]); delete b.env.beforeSend;
  let work; b.observe(()=>{if(!work)work=b.message('record',b.content,{event:'extension.ready',event_at:Date.now()});});
  await b.message('inspect'); await work;
  assert.deepEqual(b.reports,[{queued_batches:1}]);
  b.observe(()=>{}); await b.message('inspect'); await b.message('inspect');
  assert.deepEqual(b.reports,[{queued_batches:1}],'cannot turn a drained stream into an inactivity report');
});
test('no policy, no capability, offline or page-originated commands cannot initiate a zero inspection',async t=>{
  const b=browser(t); await b.message('online',b.content);
  assert.equal(await b.message('inspect',b.content),false);
  assert.equal(await b.message('status',b.content,{queued_batches:0}),false);
  b.env.online=false; await b.message('inspect'); b.env.online=true; b.env.capable=false; await b.message('inspect');
  b.env.capable=true; b.env.policy=false; await b.message('inspect');
  assert.equal(b.queries(),0); assert.deepEqual(b.reports,[]);
});
test('a record begun offline cannot replay its status when the link returns before eligibility completes',async()=>{
  const {env,reports,start}=setup(),d=start();
  env.online=false;
  const work=d.record('extension.ready'); env.online=true; await work;
  assert.deepEqual(reports,[]);
  env.response=()=>({status:503}); await d.wake();
  assert.deepEqual(reports,[{queued_batches:1,last_error:'sync.failed'}], 'a new upload failure is fresh evidence');
});
test('owned online signal during a pending wake evaluates again and does not replay the earlier status',async t=>{
  const b=browser(t);await b.message('online',b.content); await b.message('record',b.content,{event:'sync.success',event_at:Date.now()});
  t.after(async()=>{b.env.policy=false; await b.message('online',b.content);});
  let enter,resume; const started=new Promise(r=>enter=r),block=new Promise(r=>resume=r);
  b.env.response=async()=>{enter();await block;return {status:503};};
  b.env.online=false; const old=b.message('online',b.content);
  await started; b.env.online=true;
  const fresh=b.message('online',b.content); resume(); await Promise.all([old,fresh]);
  assert.equal(b.entries.length,1,'reconnect must respect the pending upload deadline');
  assert.deepEqual(b.reports,[{queued_batches:1}], 'reconnect cannot replay the earlier offline failure as a new observation');
  b.env.now+=2000;
  await b.message('online',b.content);
  assert.equal(b.entries.length,2);
  assert.deepEqual(b.reports,[{queued_batches:1},{queued_batches:1,last_error:'sync.failed'}]);
});
test('redacted tab URLs are provable only by matching distinct active owned top documents for EVERY enumerated tab',async t=>{
  const b=browser(t); await b.message('online',b.content);
  const {url,...redacted}=ownedTab;
  const second={...redacted,id:9};
  const secondContext={...ownContext,tabId:9,documentUrl:origin+'/popup.html',documentId:'dbc488fc-ef58-4452-8bb2-5657dbdcc902'};
  b.setTabs([redacted,second]); b.setContexts([secondContext,ownContext]);
  await b.message('inspect'); assert.deepEqual(b.reports,[{queued_batches:0}]);
  b.setTabs([redacted,{...second,url:'https://school.chaoxing.com/'}]); await b.message('inspect');
  b.setTabs([redacted,second]);
  for(const contexts of [[ownContext], [ownContext,ownContext], [ownContext,{...secondContext,documentId:ownContext.documentId}],
    [ownContext,{...secondContext,frameId:1}], [ownContext,{...secondContext,contextType:'POPUP'}],
    [ownContext,{...secondContext,incognito:true}], [ownContext,{...secondContext,documentOrigin:'chrome-extension://other'}],
    [ownContext,{...secondContext,documentUrl:origin+'/unexpected.html'}], [ownContext,{...secondContext,documentId:''}],
    [ownContext,{...secondContext,documentLifecycle:'prerender'}], [ownContext,{...secondContext,documentLifecycle:'cached'}]]) {
    b.setContexts(contexts); await b.message('inspect');
  }
  b.setContexts([ownContext,secondContext]); b.setTabs([redacted,second,{...redacted,id:12}]); await b.message('inspect');
  b.setTabs([redacted,second]); let round=0;
  b.observe(()=>{if(++round===2)b.setContexts([ownContext,{...secondContext,documentId:crypto.randomUUID()}]);});
  await b.message('inspect');
  assert.deepEqual(b.reports,[{queued_batches:0}]);
});
