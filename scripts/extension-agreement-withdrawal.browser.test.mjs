import test from 'node:test';
import assert from 'node:assert/strict';
import { createHash, X509Certificate } from 'node:crypto';
import { execFileSync } from 'node:child_process';
import { createServer } from 'node:https';
import { once } from 'node:events';
import { existsSync } from 'node:fs';
import { cp, mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { setTimeout as sleep } from 'node:timers/promises';
import puppeteer from 'puppeteer';
import { diagnosticBrowserArgs, openDiagnosticPage } from './test-helpers/local-diagnostic-page.mjs';

const deviceId = '7075530c-7398-40eb-b5b1-9f1ce331f762';
const deviceCredential = 'agd_' + 'a'.repeat(43);
const token = 'owned-withdrawal-fixture';
const body = '本地演练，撤回设备测试正文。\n'.repeat(200);
const contentHash = createHash('sha256').update(body).digest('hex');
const version = 'v1.0';
const date = '2026-12-01T00:00:00Z';
const click = (page, selector) => page.click('pierce/.' + selector);
const ui = (page, value) => page.waitForFunction(text =>
  document.querySelector('#cx-plus-agreement')?.shadowRoot?.querySelector('.status').textContent.includes(text),
  { timeout: 12000, polling: 100 }, value);
const visible = (page, target) => page.waitForSelector('pierce/.' + target,{visible:true,timeout:12000});
const clickAccept = async page => {
  await page.bringToFront();
  await page.$eval('pierce/.body', el => { el.scrollTop=el.scrollHeight; });
  await page.waitForFunction(() => document.querySelector('#cx-plus-agreement')?.shadowRoot?.querySelector('.accept').disabled===false,
    { timeout:12000, polling:100 });
  await click(page,'accept');
};
const sign = async page => {
  await clickAccept(page);
  await ui(page,'服务端已确认同意当前版本');
};

test('real owned Chromium: source save, two-stage private withdrawal, cross-tab revocation and explicit re-consent', {timeout:90000}, async t => {
  const root = await mkdtemp(join(tmpdir(), 'cxwd-'));
  let listener, browser;
  t.after(async () => {
    try { await browser?.close(); }
    finally {
      if (listener?.listening) {
        listener.closeAllConnections();
        await new Promise((done, fail) => listener.close(error => error ? fail(error) : done()));
      }
      await rm(root,{recursive:true,force:true,maxRetries:10,retryDelay:150});
    }
  });
  const ext = join(root,'extension');
  await cp(resolve('dist'),ext,{recursive:true});
  const certFile=join(root,'tls.crt'), keyFile=join(root,'tls.key');
  const windowsGit = join(process.env.ProgramFiles || 'C:\\Program Files', 'Git', 'usr', 'bin', 'openssl.exe');
  const openssl = process.platform === 'win32' && existsSync(windowsGit) ? windowsGit : 'openssl';
  execFileSync(openssl,['req','-x509','-newkey','rsa:2048','-nodes','-days','1','-subj','/CN=owned-withdrawal',
    '-addext','subjectAltName=IP:127.0.0.1,DNS:fixture.chaoxing.com','-keyout',keyFile,'-out',certFile], {stdio:'ignore',windowsHide:true});
  const cert=await readFile(certFile), key=await readFile(keyFile);
  const pin=createHash('sha256').update(new X509Certificate(cert).publicKey.export({type:'spki',format:'der'})).digest('base64');
  let accepted=false, epoch=0, decisionReads=0, legacyWrites=0, cutNextAccept=false;
  const observed=[], fixtureErrors=[], statusReads=[], apiRequests=[];
  listener=createServer({cert,key}, async (req,res) => {
    const reply=(obj, code=200)=>res.writeHead(code,{'Content-Type':'application/json','Cache-Control':'no-store'}).end(JSON.stringify(obj));
    res.setHeader('Access-Control-Allow-Origin','*');
    res.setHeader('Access-Control-Allow-Methods','GET, POST, OPTIONS');
    res.setHeader('Access-Control-Allow-Headers','Authorization, Content-Type, X-Client-Mode, X-Agreement-Device, X-Device-Id, X-Device-Instance');
    if(req.url.startsWith('/api/')) apiRequests.push(req.method + ' ' + req.url);
    if(req.method==='OPTIONS') return res.writeHead(204).end();
    try {
      const endpoint=new URL(req.url,'https://127.0.0.1');
      const path=endpoint.pathname;
      if (path==='/owned-status') {
        return res.writeHead(200, {'Content-Type':'text/html'}).end('<!doctype html><title>Owned status</title><main></main>');
      }
      if(path==='/api/service-status/summary' || path==='/api/service-status/series'){
        statusReads.push(path);
        assert.equal(accepted, true);
        assert.equal(req.headers.authorization, 'Bearer '+token);
        return reply({status: 'healthy', retained: 0, searchPoints: []});
      }
      if(path==='/api/agreements/devices'&&req.method==='POST') return reply({deviceId,deviceCredential},201);
      if(req.headers['x-agreement-device']!==deviceCredential) return reply({},401);
      const status={version,content_hash:contentHash,deviceId,needsAcceptance:!accepted};
      if(path==='/api/agreements/status') return reply(status);
      if(path==='/api/agreements/current') {
        assert.equal(endpoint.searchParams.get('version'),version);
        return reply({...status,type:'user_agreement',summary:'本地测试',publishedAt:date,body});
      }
      if(path==='/api/agreements/consents'){legacyWrites++;return reply({},409);}
      if(path!=='/api/agreements/decisions') return reply({},404);
      assert.equal(req.headers.authorization,'Bearer '+token);
      const state=()=>({version,content_hash:contentHash,deviceId,epoch,accepted});
      if(req.method==='GET'){decisionReads++;return reply(state());}
      let raw='';
      for await(const part of req){raw+=part;if(raw.length>4096)throw new Error('fixture oversized');}
      const intent=JSON.parse(raw);
      assert.equal(intent.version,version);
      assert.equal(intent.content_hash,contentHash);
      assert.match(intent.request_id,/^[a-f0-9-]{36}$/);
      assert.equal(intent.epoch,epoch);
      assert.ok(['accept','withdraw'].includes(intent.action));
      observed.push(intent);
      if (cutNextAccept && intent.action === 'accept') {
        cutNextAccept = false;
        return reply({ code: 'unavailable' }, 503);
      }
      accepted=intent.action==='accept';epoch++;
      return reply({...state(),request_id:intent.request_id,decidedAt:date});
    } catch(error){fixtureErrors.push(error);if(!res.headersSent)reply({},400);}
  });
  listener.listen(0,'127.0.0.1');await once(listener,'listening');
  const base='https://127.0.0.1:'+listener.address().port;
  await writeFile(join(ext,'extension-agreement-config.js'),'export const defaultBase = '+JSON.stringify(base)+';\n');
  browser=await puppeteer.launch({headless:true,pipe:true,enableExtensions:true,executablePath:process.env.CX_BROWSER_EXECUTABLE,
    userDataDir:join(root,'profile'),args:[...diagnosticBrowserArgs.map(arg=>arg.replace('MAP * ~NOTFOUND','MAP fixture.chaoxing.com 127.0.0.1, MAP * ~NOTFOUND')),
      '--load-extension='+ext,'--ignore-certificate-errors-spki-list='+pin]});
  const worker=await browser.waitForTarget(target=>target.type()==='service_worker'&&
    /^chrome-extension:\/\/[a-p]{32}\/extension-worker\.js$/.test(target.url()),{timeout:15000});
  const readerURL=new URL('extension-agreement.html',worker.url()).href;
  const reader=await (await browser.waitForTarget(target=>target.type()==='page'&&target.url()===readerURL,{timeout:15000})).page();
  const settingsURL=new URL('extension-tiku-settings.html', readerURL).href;
  const settings=await browser.newPage();
  await settings.goto(settingsURL);
  await settings.waitForSelector('.source-key:enabled');
  assert.equal(await reader.$('pierce/.source-key'),null,'protocol-only page exposes no credential field');
  await settings.type('.source-key',token);
  await settings.click('.source-save');
  await settings.waitForFunction(()=>document.querySelector('.source-status').textContent.includes('题库地址已确认'));
  await settings.waitForSelector('.source-clear:enabled');
  await settings.type('.source-key','unsubmitted-key');
  await settings.$eval('.source-base', input => { input.value='https://draft.invalid/unsaved'; });
  await reader.bringToFront();
  // Source storage change can leave a byte-identical worker view; this must
  // reach the same pending reader without any manual click on Re-fetch.
  await ui(reader,'完整阅读并同意');
  // Keep the real status consumer mounted across withdrawal and re-consent.
  // Only this owned listener and the inert document are reachable.
  const statusPage=await browser.newPage();
  await statusPage.goto('https://fixture.chaoxing.com:'+listener.address().port+'/owned-status');
  const checkLockedTabs = async page => {
    await page.waitForFunction(() => ['status','answer'].every(name => {
      const tab = document.querySelector('[data-cx-panel-tab="'+name+'"]');
      return tab && !tab.disabled && tab.getAttribute('aria-disabled') === 'true';
    }), {timeout:10000, polling:100});
    assert.ok(await page.$('[data-cx-panel-tab="tiku"]:enabled:not([aria-disabled="true"])'));
    assert.ok(await page.$('iframe[data-cx-tiku-settings-frame]'));
    assert.equal(await page.$('[data-cx-status-kind], [data-cx-panel-tab-panel="answer"] button'), null,
      'protected controls and any stale status snapshot are removed');
  };
  const expectGuide = async (page, name, keyboard = false) => {
    await page.bringToFront();
    await checkLockedTabs(page);
    const tab = '[data-cx-panel-tab="'+name+'"]';
    if (keyboard) {
      await page.focus(tab);
      await page.keyboard.press('Enter');
    } else await page.click(tab);
    const selected = '[data-cx-panel-tab="agreement"][aria-selected="true"]';
    await page.waitForSelector(selected, {visible:true,timeout:6000});
    assert.ok(await page.$eval(selected, tab => {
      const visible = tab.parentElement.getBoundingClientRect(), rect = tab.getBoundingClientRect();
      return rect.left >= visible.left - 1 && rect.right <= visible.right + 1 && document.activeElement === tab;
    }), 'the selected agreement tab is in view and receives focus');
    const frame = await (await page.waitForSelector('iframe[data-cx-agreement-frame]', {visible:true})).contentFrame();
    await frame.waitForSelector('a[href$="extension-agreement.html"]',{visible:true});
    assert.equal(await frame.$eval('a',link=>link.href),readerURL);
    assert.ok(await frame.$eval('a',link=>link.getBoundingClientRect().bottom <= innerHeight),
      'the signing link is visible before scrolling through a long notice');
    assert.equal(await frame.$('.accept'),null,'guidance is read-only and cannot sign on behalf of the user');
  };
  const checkLocalForm = async page => {
    await page.waitForFunction(base => document.querySelector('.source-base')?.value === base
      && document.querySelector('.source-key')?.value === '' && document.querySelector('.source-website')?.disabled
      && ['source-base','source-key','source-save','source-cancel','source-clear','source-probe']
        .every(name=>document.querySelector('.'+name+':enabled')), {timeout:10000,polling:100}, base);
  };
  const inspectStatus=async kind=>{
    await statusPage.bringToFront();
    await statusPage.waitForSelector('[data-cx-panel-tab="status"]:not([aria-disabled="true"])');
    await statusPage.evaluate(() => {
      document.querySelector('[data-cx-panel-tab="overview"]').click();
      document.querySelector('[data-cx-panel-tab="status"]').click();
    });
    await statusPage.waitForSelector('[data-cx-status-kind="'+kind+'"]',{timeout:10000});
  };
  await ui(statusPage,'完整阅读并同意');
  await click(statusPage,'dismiss');
  await expectGuide(statusPage,'status');
  await statusPage.click('[data-cx-panel-tab="overview"]');
  await expectGuide(statusPage,'answer',true);
  assert.equal(observed.length,0,'using either restricted tab never consents');
  assert.deepEqual(statusReads, []);
  const tabA=await openDiagnosticPage(browser),tabB=await openDiagnosticPage(browser);
  assert.equal(await tabA.$('pierce/.withdraw-start'),null,'withdrawal has no website control');
  await sign(reader);
  assert.equal(observed.length,1);
  const expectedReads=['/api/service-status/summary','/api/service-status/series'];
  await inspectStatus('empty');
  assert.deepEqual(statusReads.splice(0), expectedReads);
  const popup=await browser.newPage();
  await popup.goto(new URL('popup.html',readerURL).href);
  await popup.waitForSelector('#open-settings[href]');
  const checkPopup = async (phase, message) => {
    await popup.waitForFunction(({ phase, message }) =>
      document.querySelector('#agreement-state')?.dataset.phase === phase &&
      document.querySelector('#diagnostics-state')?.textContent.includes(message),
    { timeout: 10000, polling: 100 }, { phase, message });
    assert.doesNotMatch(await popup.evaluate(() => document.body.innerText), /本地演练|已连接|题库服务已就绪/u);
  };
  // A signed test notice is a valid receipt, but grants no diagnostics.
  await checkPopup('accepted', '尚未确认诊断回传授权');
  const configPage=await browser.newPage();
  await configPage.goto(statusPage.url());
  await configPage.waitForSelector('[data-cx-panel-tab="tiku"]:enabled');
  await configPage.$eval('[data-cx-panel-tab="tiku"]',button=>button.click());
  const iframe=await configPage.waitForSelector('iframe[data-cx-tiku-settings-frame]',{visible:true,timeout:10000});
  const panel=await iframe.contentFrame();
  await panel.waitForSelector('.source-key:enabled');
  await panel.type('.source-key','unsubmitted-iframe-key');
  assert.equal(await panel.$eval('.source-key',el=>el.value),'unsubmitted-iframe-key');
  assert.equal(await settings.$eval('.source-key',el=>el.value),'unsubmitted-key');
  assert.equal(await iframe.evaluate(frame=>frame.contentDocument),null);
  await reader.bringToFront();
  const before=decisionReads;
  await click(reader,'withdraw-start');await visible(reader,'withdraw-confirm');
  assert.equal(decisionReads,before+1,'fresh decision observed before showing confirmation');
  await reader.$eval('pierce/.withdraw-confirm',button=>button.click());
  await sleep(150);
  assert.equal(observed.length,1,'untrusted programmatic click did not withdraw');
  await click(reader,'withdraw-cancel');await visible(reader,'withdraw-start');
  assert.equal(observed.length,1,'cancel performed no mutation');
  await click(reader,'withdraw-start');await visible(reader,'withdraw-confirm');
  await click(reader,'withdraw-confirm');
  await reader.waitForFunction(()=>document.querySelector('#cx-plus-agreement')?.shadowRoot?.querySelector('.withdraw-status')
    .textContent.includes('已撤回本设备'),{timeout:12000,polling:100});
  const afterWithdrawal = apiRequests.lastIndexOf('POST /api/agreements/decisions') + 1;
  assert.ok(afterWithdrawal > 0);
  await Promise.all([ui(tabA,'已撤回本设备'),ui(tabB,'已撤回本设备')]);
  assert.deepEqual(observed.map(x=>[x.action,x.epoch]),[['accept',0],['withdraw',1]]);
  assert.equal(accepted,false);
  await checkLockedTabs(statusPage);
  await checkLockedTabs(configPage);
  await checkLocalForm(settings);
  assert.ok(await statusPage.$('[data-cx-panel-tab="agreement"][aria-selected="true"]'));
  assert.ok(await configPage.$('[data-cx-panel-tab="tiku"][aria-selected="true"]'));
  await checkLocalForm(panel);
  await checkPopup('withdrawn', '已停止联网');
  assert.equal(await popup.$eval('#open-agreement',el=>el.href),readerURL);
  assert.equal(await popup.$eval('#open-settings',el=>el.href),settingsURL);
  const beforeOpen=new Set(browser.targets());
  await popup.bringToFront();
  await popup.click('#open-settings');
  const opened=await (await browser.waitForTarget(target=>target.type()==='page'&&target.url()===settingsURL&&
    !beforeOpen.has(target),{timeout:10000})).page();
  await checkLocalForm(opened);
  await opened.close();
  await settings.bringToFront();
  await settings.click('.source-probe');
  await settings.waitForSelector('.source-agreement:not([hidden])',{visible:true});
  assert.equal(await settings.$eval('.source-agreement',link=>link.href),readerURL);
  assert.match(await settings.$eval('.source-status',el=>el.textContent), /协议/);
  await settings.click('.source-clear');
  await settings.click('.source-clear');
  await settings.waitForFunction(()=>document.querySelector('.source-status').textContent.includes('已移除本地令牌'));
  await settings.type('.source-key',token);
  await settings.click('.source-save');
  await settings.waitForFunction(()=>document.querySelector('.source-status').textContent.includes('题库地址已确认'));
  await settings.reload();
  await checkLocalForm(settings);
  await popup.reload();
  await popup.waitForSelector('#settings-lock-hint:not([hidden])');
  await expectGuide(statusPage,'answer',true);
  assert.deepEqual(statusReads, [], 'withdrawn profiles do not fetch summary or series');
  const tabC = await openDiagnosticPage(browser);
  await ui(tabC, '已撤回本设备');
  await reader.bringToFront();
  await reader.reload();
  await ui(reader, '已撤回本设备');
  assert.equal(await reader.$eval('pierce/.body', el => el.textContent), body);
  await reader.$eval('pierce/.retry', button => button.click());
  await reader.evaluate(() => chrome.alarms.create('agreement.offline-recheck', {when: Date.now() + 100}));
  await sleep(600);
  assert.deepEqual(apiRequests.slice(afterWithdrawal), [], 'no provider traffic on passive reload, status, alarm or untrusted click');
  await click(reader, 'retry');
  await ui(reader, '完整阅读并同意');
  const previewReads = apiRequests.length;
  assert.ok(previewReads > afterWithdrawal, 'only the explicit internal review may check the provider again');
  await checkLockedTabs(statusPage);
  await checkLocalForm(settings);
  assert.deepEqual(apiRequests.slice(previewReads), [], 'preview alone never restarts the status consumer');
  cutNextAccept = true;
  await clickAccept(reader);
  await ui(reader, '已在本机记录同意').catch(async error => {
    const evidence = await reader.evaluate(async key => {
      const stored = await chrome.storage.local.get([key, 'agreement.view.v1']);
      const view = stored['agreement.view.v1'];
      return { pending: Boolean(stored[key]), phase: view?.phase, version: view?.document?.version };
    }, 'agreement.pending-consent.v1');
    throw new Error('Expected the durable sync phase: ' + JSON.stringify({ evidence, accepted, epoch, attempts: observed.length }), { cause: error });
  });
  assert.equal(accepted, false, 'a lost connection before commit is not a consent receipt');
  await checkLockedTabs(configPage);
  await checkLocalForm(settings);
  assert.ok(await popup.$('#open-settings[href]'),'local configuration remains available until confirmation');
  await checkPopup('sync-pending', '等待签收记录同步');
  const alarm = 'agreement.offline-recheck', intentKey = 'agreement.pending-consent.v1';
  await reader.waitForFunction(async name => (await chrome.alarms.get(name))?.periodInMinutes === 5,
    { timeout: 12000 }, alarm);
  // Advance only this owned fixture's scheduled retry rather than sleeping
  // five minutes. The extension's real alarm handler must perform the sync.
  const queued = await reader.evaluate(async ({ key, name }) => {
    const intent = (await chrome.storage.local.get(key))[key];
    await chrome.storage.local.set({ [key]: { ...intent, retryAt: Date.now() - 1 } });
    await chrome.alarms.create(name, { when: Date.now() + 500 });
    return intent;
  }, { key: intentKey, name: alarm });
  assert.equal(queued.requestId, observed[2].request_id);
  await ui(reader, '服务端已确认同意当前版本');
  assert.deepEqual(observed.map(x=>[x.action,x.epoch]),[['accept',0],['withdraw',1],['accept',2],['accept',2]]);
  assert.deepEqual(observed[2], observed[3], 'the alarm sent the same pending decision, not a new one');
  assert.equal(await reader.evaluate(async key => (await chrome.storage.local.get(key))[key], intentKey), undefined);
  assert.equal(accepted,true);
  await popup.bringToFront();
  await popup.waitForSelector('#open-settings[href]');
  await checkPopup('accepted', '尚未确认诊断回传授权');
  await settings.waitForSelector('.source-clear:enabled');
  assert.deepEqual(await settings.$$eval('input',inputs=>inputs.map(el=>el.value)),[base,'']);
  assert.equal(await settings.evaluate(async key=>(await chrome.storage.local.get(key))[key]===undefined,
    'agreement.settings-locked.v1'),true);
  await configPage.bringToFront();
  await configPage.waitForSelector('[data-cx-panel-tab="tiku"]:enabled');
  await configPage.$eval('[data-cx-panel-tab="tiku"]',button=>button.click());
  const restoredFrame=await (await configPage.waitForSelector('iframe[data-cx-tiku-settings-frame]',{visible:true})).contentFrame();
  await restoredFrame.waitForSelector('.source-save:enabled');
  assert.equal(await restoredFrame.$eval('.source-key',el=>el.value),'','an old iframe draft cannot come back');
  await inspectStatus('empty');
  assert.deepEqual(statusReads, expectedReads, 'same mounted status consumer recovers after a confirmed re-consent');
  // Close the other targets before toggling. Follow the remaining target
  // through the real toolbar-triggered reloads and keep the private reader open.
  await Promise.all([tabA.close(), tabB.close(), tabC.close(),configPage.close(),popup.close(),settings.close()]);
  await reader.bringToFront();
  await ui(reader, '服务端已确认同意当前版本');
  const setLearning = async enabled => {
    const navigation = statusPage.waitForNavigation({ waitUntil:'domcontentloaded', timeout:12000 });
    await reader.evaluate(value => chrome.storage.local.set({'common.settings.extension-enabled': value}), enabled);
    await navigation;
    if (!enabled) {
      await ui(statusPage, '扩展已停用');
      assert.equal(await statusPage.$('#panel-common-work-results'), null);
      assert.equal(await statusPage.$eval('#cx-plus-agreement', host => host.hidden), true);
    }
  };
  await setLearning(false);
  await ui(reader, '服务端已确认同意当前版本');
  assert.equal(await reader.$eval('pierce/.body', el => el.textContent), body);
  await click(reader, 'withdraw-start'); await visible(reader, 'withdraw-confirm');
  await click(reader, 'withdraw-confirm');
  await ui(reader, '已撤回本设备');
  const afterOffWithdrawal = apiRequests.length;
  await setLearning(true); await setLearning(false);
  assert.deepEqual(apiRequests.slice(afterOffWithdrawal), [], 'switching never reconnects after withdrawal');
  await click(reader, 'retry');
  await ui(reader, '完整阅读并同意');
  await reader.$eval('pierce/.body', el => { el.scrollTop = el.scrollHeight; });
  await reader.waitForFunction(() => document.querySelector('#cx-plus-agreement')?.shadowRoot.querySelector('.accept').disabled === false);
  const beforeToggle = apiRequests.length;
  await setLearning(true); await setLearning(false);
  assert.deepEqual(apiRequests.slice(beforeToggle), [], 'toggling does not request the agreement again');
  assert.equal(await reader.$eval('pierce/.accept', button => button.disabled), false, 'a private reader keeps its five-second approval');
  await click(reader, 'accept');
  await ui(reader, '服务端已确认同意当前版本');
  await ui(statusPage, '扩展已停用');
  assert.equal(accepted, true);
  await setLearning(true);
  await inspectStatus('empty');
  assert.deepEqual(statusReads.slice(-2), expectedReads, 'learning tools can reconnect after a signed re-enable');
  assert.equal(legacyWrites,0);
  assert.deepEqual(fixtureErrors,[]);
});
