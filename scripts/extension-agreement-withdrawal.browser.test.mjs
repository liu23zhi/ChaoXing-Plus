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
const sign = async page => {
  await page.bringToFront();
  await page.$eval('pierce/.body', el => { el.scrollTop=el.scrollHeight; });
  await page.waitForFunction(() => document.querySelector('#cx-plus-agreement')?.shadowRoot?.querySelector('.accept').disabled===false,
    { timeout:12000, polling:100 });
  await click(page,'accept');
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
    '-addext','subjectAltName=IP:127.0.0.1','-keyout',keyFile,'-out',certFile], {stdio:'ignore',windowsHide:true});
  const cert=await readFile(certFile), key=await readFile(keyFile);
  const pin=createHash('sha256').update(new X509Certificate(cert).publicKey.export({type:'spki',format:'der'})).digest('base64');
  let accepted=false, epoch=0, decisionReads=0, legacyWrites=0;
  const observed=[], fixtureErrors=[];
  listener=createServer({cert,key}, async (req,res) => {
    const reply=(obj, code=200)=>res.writeHead(code,{'Content-Type':'application/json','Cache-Control':'no-store'}).end(JSON.stringify(obj));
    res.setHeader('Access-Control-Allow-Origin','*');
    res.setHeader('Access-Control-Allow-Methods','GET, POST, OPTIONS');
    res.setHeader('Access-Control-Allow-Headers','Authorization, Content-Type, X-Agreement-Device');
    if(req.method==='OPTIONS') return res.writeHead(204).end();
    try {
      const endpoint=new URL(req.url,'https://127.0.0.1');
      const path=endpoint.pathname;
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
      accepted=intent.action==='accept';epoch++;
      return reply({...state(),request_id:intent.request_id,decidedAt:date});
    } catch(error){fixtureErrors.push(error);if(!res.headersSent)reply({},400);}
  });
  listener.listen(0,'127.0.0.1');await once(listener,'listening');
  const base='https://127.0.0.1:'+listener.address().port;
  await writeFile(join(ext,'extension-agreement-config.js'),'export const defaultBase = '+JSON.stringify(base)+';\n');
  browser=await puppeteer.launch({headless:true,pipe:true,enableExtensions:true,executablePath:process.env.CX_BROWSER_EXECUTABLE,
    userDataDir:join(root,'profile'),args:[...diagnosticBrowserArgs,'--load-extension='+ext,'--ignore-certificate-errors-spki-list='+pin]});
  const worker=await browser.waitForTarget(target=>target.type()==='service_worker'&&
    /^chrome-extension:\/\/[a-p]{32}\/extension-worker\.js$/.test(target.url()),{timeout:15000});
  const readerURL=new URL('extension-agreement.html',worker.url()).href;
  const reader=await (await browser.waitForTarget(target=>target.type()==='page'&&target.url()===readerURL,{timeout:15000})).page();
  const settings=await browser.newPage();
  await settings.goto(new URL('extension-tiku-settings.html', readerURL).href);
  await settings.waitForSelector('.source-key:enabled');
  assert.equal(await reader.$('pierce/.source-key'),null,'protocol-only page exposes no credential field');
  await settings.type('.source-key',token);
  await settings.click('.source-save');
  await settings.waitForFunction(()=>document.querySelector('.source-status').textContent.includes('题库地址已确认'));
  await settings.close();
  await reader.bringToFront();
  // Source storage change can leave a byte-identical worker view; this must
  // reach the same pending reader without any manual click on Re-fetch.
  await ui(reader,'完整阅读并同意');
  const tabA=await openDiagnosticPage(browser),tabB=await openDiagnosticPage(browser);
  assert.equal(await tabA.$('pierce/.withdraw-start'),null,'withdrawal has no website control');
  await sign(reader);
  assert.equal(observed.length,1);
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
  await Promise.all([ui(tabA,'完整阅读并同意'),ui(tabB,'完整阅读并同意')]);
  assert.deepEqual(observed.map(x=>[x.action,x.epoch]),[['accept',0],['withdraw',1]]);
  assert.equal(accepted,false);
  await sign(reader);
  assert.deepEqual(observed.map(x=>[x.action,x.epoch]),[['accept',0],['withdraw',1],['accept',2]]);
  assert.equal(accepted,true);
  assert.equal(legacyWrites,0);
  assert.deepEqual(fixtureErrors,[]);
});
