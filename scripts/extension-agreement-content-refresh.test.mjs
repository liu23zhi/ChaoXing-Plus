import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import vm from 'node:vm';
import { setImmediate as next } from 'node:timers/promises';

test('passive pages show only a verified online pending agreement, not a network error', async () => {
  const code = await readFile(new URL('../src/extension-agreement-view.js', import.meta.url), 'utf8');
  function makeSurface(internal) {
    const nodes = [];
    const node = () => ({
      style: {}, dataset: {}, append() {}, setAttribute() {}, addEventListener() {},
      attachShadow: () => node()
    });
    const document = { body: { append: host => nodes.push(host) }, createElement: () => node() };
    const navigator = { onLine: true };
    const view = vm.runInNewContext(code + '\nmountCxAgreement({ internal, send });', {
      document, navigator, internal, send: async () => null,
      CSSStyleSheet: class { replaceSync() {} }, requestAnimationFrame() {}
    });
    return { view, host: nodes[0], navigator };
  }
  const doc = { version: 'v1.0', hash: 'fixture-hash', summary: '测试协议', body: '仅供测试' };
  const passive = makeSurface(false), manual = makeSurface(true);
  const outage = { phase: 'unavailable', document: doc, acceptedVersion: 'v1.0', canSign: false };
  // A legacy cache can retain the read-only document even without an offline proof.
  passive.view.render(outage);
  assert.equal(passive.host.hidden, true, 'temporary failure with a cached body must not open the overlay');
  manual.view.render(outage);
  assert.equal(manual.host.hidden, false, 'an explicitly opened reader still shows the failure');
  for (const phase of ['offline', 'accepted-offline', 'contract', 'configuration', 'version-changed', 'not-published', 'submit-failed']) {
    passive.view.render({ ...outage, phase });
    assert.equal(passive.host.hidden, true, phase);
  }
  passive.view.render(null);
  assert.equal(passive.host.hidden, true, 'do not flash a loading overlay');
  passive.view.render({ phase: 'pending', document: doc, pendingVersion: 'v2', canSign: true });
  assert.equal(passive.host.hidden, true, 'an inconsistent pending document is not a prompt');
  const pending = { phase: 'pending', document: doc, pendingVersion: 'v1.0', canSign: true };
  passive.view.render(pending);
  assert.equal(passive.host.hidden, false, 'a verified pending version can still invite signing');
  passive.navigator.onLine = false;
  passive.view.render(pending);
  assert.equal(passive.host.hidden, true, 'a stale pending view cannot reopen after disconnect');
});

test('only a matching signed view keeps local panel controls available during an outage', async () => {
  const code = await readFile(new URL('../src/extension-agreement-content.js', import.meta.url), 'utf8');
  const window = new EventTarget();
  window.top = window;
  let changed;
  const context = {
    window, document: { body: {}, addEventListener() {} }, location: { href: 'https://fixture.chaoxing.com/' },
    EventTarget, Event, navigator: { onLine: true }, setInterval: () => 1,
    mountCxAgreement: () => ({render() {}}),
    chrome: { storage: {onChanged: {addListener(fn) {changed = fn;}}},
      runtime: {getURL: () => 'chrome-extension://fixture/extension-agreement.html', sendMessage: async () => ({phase:'pending'})} }
  };
  vm.runInNewContext(code, context);
  const panel = context.__CXPLUS_AGREEMENT_PRESENTATION__;
  assert.equal(panel.needsConsent(), true, 'startup');
  await next();
  assert.equal(panel.needsConsent(), true, 'first signature');
  const receipt = { phase:'accepted', acceptedVersion:'v1', document:{version:'v1',body:'测试正文'} };
  const render = fields => changed({ 'agreement.view.v1': {newValue: {...receipt, ...fields}} }, 'local');
  render({});
  assert.equal(panel.needsConsent(), false);
  render({phase:'accepted-offline'});
  assert.equal(panel.needsConsent(), false);
  assert.equal(panel.isAccepted(), false, 'the offline panel is not online authorization');
  for (const fields of [{phase:'pending'}, {phase:'withdrawn'}, {phase:'sync-pending'}, {phase:'unavailable'},
    {consentPending:true}, {publicReadOnly:true}, {document:{version:'v2'}}, {acceptedVersion:null}]) {
    render(fields);
    assert.equal(panel.needsConsent(), true, JSON.stringify(fields));
  }
});

test('a saved source causes a fresh render without requiring a changed view value in storage', async () => {
  const code = await readFile(new URL('../src/extension-agreement-content.js',import.meta.url),'utf8');
  const path='chrome-extension://fixture/extension-agreement.html';
  const status={phase:'pending',canSign:true,document:{version:'v1.0'}};
  let receive, refreshes=0;
  const rendered=[];
  const w={addEventListener(){},removeEventListener(){}}; w.top=w;
  vm.runInNewContext(code,{location:{href:path},window:w,document:{body:{},addEventListener(){},removeEventListener(){}},
    navigator:{onLine:true},EventTarget,Event,mountCxAgreement:()=>({render(value){rendered.push(value);}}),
    setInterval:()=>1,clearInterval(){},chrome:{storage:{onChanged:{addListener(cb){receive=cb;}}},
      runtime:{getURL:()=>path,sendMessage:async({operation})=>{assert.equal(operation,'refresh');refreshes++;return status;}}}});
  await next();
  assert.equal(rendered.at(-1),status);
  // The worker has re-observed an equivalent pending value and Chrome does
  // not dispatch a second event. This private content client must not hang.
  receive({'common.settings.tiku-adapter.key':{oldValue:'',newValue:'fixture-only'}},'local');
  await next();
  assert.equal(refreshes,2);
  const before = rendered.length;
  receive({'common.settings.extension-enabled':{oldValue:true,newValue:false}},'local');
  receive({'common.settings.extension-enabled':{oldValue:false,newValue:true}},'local');
  await next();
  assert.equal(refreshes, 2, 'the toolbar switch must not fetch the agreement again');
  assert.equal(rendered.length, before, 'a private reader keeps its original reading state');
  assert.equal(rendered.at(-1),status);
});
