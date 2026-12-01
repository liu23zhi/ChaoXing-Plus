import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import vm from 'node:vm';
import { setImmediate as next } from 'node:timers/promises';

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
  assert.equal(rendered.at(-1),status);
});
