import test from 'node:test';
import assert from 'node:assert/strict';
import fs from 'node:fs';

const root = new URL('../windows/native-source/', import.meta.url);
const source = file => fs.readFileSync(new URL(file, root), 'utf8');
function section(code, start, end) {
  const from = code.indexOf(start);
  assert.ok(from >= 0, 'missing source anchor: ' + start);
  const to = code.indexOf(end, from + start.length);
  assert.ok(to >= 0, 'missing source boundary: ' + end);
  return code.slice(from, to);
}
const body = (code, signature) => section(code, signature, '\n}');

test('native transport guards precisely the two ordinary D04 routes with the build pin', () => {
  const adapter = source('adapter-account.c');
  const shared = body(adapter, 'static BOOL cx_adapter_agreement_request_internal(');
  const regular = body(adapter, '\nBOOL cx_adapter_agreement_request(');
  const diagnostic = body(adapter, '\nBOOL cx_adapter_diagnostic_agreement_request(');
  const winhttp = body(adapter, 'static BOOL cx_http_url_internal(');
  // D04 stays pinned to HTTPS. Local receipt routes are checked separately.
  const local = body(adapter, 'static BOOL cx_local_receipt_request(');
  assert.match(diagnostic, /cx_adapter_private_http\(base\)/);
  assert.match(local, /CX_HTTP_DIAGNOSTIC/);
  assert.doesNotMatch(local, /extension-logs\/status|cx_d04|script-ready/);
  assert.match(regular, /return cx_adapter_agreement_request_internal\(base, method, path, authorization, proof, json, limit, reply, NULL\);/);
  assert.match(diagnostic, /return cx_adapter_agreement_request_internal\(base, method, path, authorization, proof, json, limit, reply, stop\);/);
  assert.match(shared, /if \(!cx_device_agreement_route\(method, path, json\)\s*&& !cx_d04_transport_allowed\(base, method, path, json\)/);
  assert.match(shared, /if \(stop && [\s\S]*lstrcmpW\(path, CX_D04_ADMISSION_PATH\) && cx_d04_transport_allowed\(base, method, path, json\)/);
  assert.match(shared, /if \(!authorization \|\| !proof\) return FALSE;/);
  assert.match(shared, /return cx_http_url_internal\([^;]*FALSE, CX_HTTP_HTTPS_ONLY, proof, NULL, stop\);/);
  assert.match(winhttp, /policy == CX_HTTP_HTTPS_ONLY && parts.nScheme != INTERNET_SCHEME_HTTPS/);
  assert.match(regular, /if \(!authorization\)[\s\S]*!cx_agreement_proof_valid\(proof\) \|\| !cx_device_agreement_route\(method, path, json\)/);
  assert.match(regular, /!cx_device_agreement_route\(method, path, json\)\) return FALSE;\s*return cx_http_url_internal\([^;]*CX_HTTP_ORDINARY/);
  assert.doesNotMatch(diagnostic + shared, /CX_HTTP_DEVICE_AGREEMENT|CX_HTTP_ORDINARY/);
  assert.doesNotMatch(body(adapter, 'static BOOL cx_device_agreement_route('), /extension-logs|cx_d04|consents/);
  assert.match(winhttp, /if \(parts.nScheme == INTERNET_SCHEME_HTTPS\) flags = WINHTTP_FLAG_SECURE/);
  assert.doesNotMatch(shared + winhttp, /WINHTTP_OPTION_SECURITY_FLAGS|SECURITY_FLAG_IGNORE/);
});

test('native build writes an explicit pin before compilation, never reads it from runtime settings', () => {
  const build = source('build-windows.ps1'), header = source('native-d04.h');
  assert.match(build, /write-native-d04-pin\.ps1/);
  assert.match(build, /\/FI/);
  assert.match(header, /#define CX_D04_PROVIDER_ORIGIN L""/);
  assert.doesNotMatch(header, /GetEnvironmentVariable|config\.json/);
});

test('only an explicit idle ordinary host inspection supplies no-event evidence', () => {
  const host = source('home.c');
  const inspect = section(host, 'case HOME_D04_INSPECT:', 'case HOME_NATIVE_WITHDRAW:');
  const kick = body(host, 'static void home_device_kick(HOME_STATE *state, DWORD operation, int count) {');
  const worker = body(host, 'static DWORD WINAPI home_device_work(');
  const poll = body(host, 'static void home_poll_sessions(HOME_STATE *state) {');
  assert.match(inspect, /GetDlgItem\(window, HOME_D04_INSPECT\) \|\| HIWORD\(wParam\) != BN_CLICKED/);
  assert.match(inspect, /!state->ordinaryLayout \|\| state->examPage/);
  assert.match(inspect, /!state->admittedOwner.d04Bound \|\| home_agreement_withdrawal_held\(state\)/);
  assert.match(inspect, /state->devicePending \|\| state->deviceOperation \|\| state->diagnosticReadyCount \|\| home_open_sessions\(state\)\)\s*\{[^}]*return 0;/);
  assert.match(inspect, /home_device_kick\(state, HOME_DEVICE_INSPECT \| HOME_DEVICE_RECEIPTS, 0\)/);
  assert.match(kick, /if \(\(operation & HOME_DEVICE_INSPECT\) && [^;]*home_open_sessions\(state\)\)\) return;/);
  assert.match(kick, /if \(\(state->deviceJob->operation & HOME_DEVICE_INSPECT\) && state->admittedOwner.d04Bound\) \{\s*state->deviceJob->diagnosticGuard.observing = TRUE;/);
  assert.match(worker, /cx_ordinary_receipts_pump_d04_until\([^;]*job->diagnosticGuard.observing \? home_diagnostic_no_event_current : NULL,\s*stop, &job->retryBeforeOutbox\);/);
  assert.match(poll, /home_device_kick\(state,[^,]*HOME_DEVICE_RECEIPTS[^,]*HOME_DEVICE_HEARTBEAT/);
  assert.doesNotMatch(poll, /HOME_DEVICE_INSPECT/);
});
