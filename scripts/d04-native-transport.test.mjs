import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';

const root = new URL('../windows/native-source/', import.meta.url);
const source = file => fs.readFileSync(new URL(file,root),'utf8');
test('native transport guards precisely the two ordinary D04 routes with the build pin',()=>{
  const adapter=source('adapter-account.c');
  const start=adapter.indexOf('BOOL cx_adapter_agreement_request('), end=adapter.indexOf('BOOL cx_adapter_ordinary_device_probe(', start);
  const body=adapter.slice(start,end);
  assert.match(body,/cx_d04_transport_allowed\(base, method, path, json\)/);
  assert.match(body,/FALSE, TRUE, proof, NULL\)/);
  assert.doesNotMatch(body,/WINHTTP_OPTION_SECURITY_FLAGS|SECURITY_FLAG_IGNORE/);
});
test('native build writes an explicit pin before compilation, never reads it from runtime settings',()=>{
  const build=source('build-windows.ps1'), header=source('native-d04.h');
  assert.match(build,/write-native-d04-pin\.ps1/);
  assert.match(build,/\/FI/);
  assert.match(header,/#define CX_D04_PROVIDER_ORIGIN L""/);
  assert.doesNotMatch(header,/GetEnvironmentVariable|config\.json/);
});
test('only an explicit idle ordinary host inspection supplies no-event evidence',()=>{
  const host=source('home.c');
  assert.match(host,/case HOME_D04_INSPECT:/);
  assert.match(host,/cx_ordinary_receipts_pump_d04\(/);
  const poll=host.slice(host.indexOf('static void home_poll'),host.indexOf('#include "home-agreement.inc"'));
  assert.doesNotMatch(poll,/HOME_DEVICE_INSPECT/);
});
