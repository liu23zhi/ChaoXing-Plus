import test from 'node:test';
import assert from 'node:assert/strict';
import { promises as fs } from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const root = path.resolve(fileURLToPath(new URL('..', import.meta.url)));
const DEVICE_SOURCE = path.join(root, 'windows', 'native-source', 'device-quota.c');
const DEVICE_HEADER = path.join(root, 'windows', 'native-source', 'device-quota.h');
const HOME_SOURCE = path.join(root, 'windows', 'native-source', 'home.c');

/* 剥掉 C 注释，避免把「反例说明」误判成「又改回去了」。 */
function stripComments(source) {
  return source.replace(/\/\*[\s\S]*?\*\//g, '').replace(/\/\/[^\n]*/g, '');
}

test('the browser and native host share the same device storage keys', async () => {
  const identity = await fs.readFile(path.join(root, 'src/runtime/device-identity.ts'), 'utf8');
  assert.match(identity, /DEVICE_ID_STORAGE_KEY = 'common\.settings\.device-id'/u);
  assert.match(identity, /HOST_BROWSER_STORAGE_KEY = 'common\.settings\.device-instance'/u);
  const header = await fs.readFile(DEVICE_HEADER, 'utf8');
  assert.match(header, /#define CX_DEVICE_ID_KEY "common\.settings\.device-id"/u);
  assert.match(header, /#define CX_DEVICE_INSTANCE_KEY "common\.settings\.device-instance"/u);
});

// A known full quota only displays the reminder. The actual Windows tests
// drive both choices and Close. A user cancellation must not start a worker.
test('quota cannot deny a session and the caller respects a cancelled reminder', async () => {
  const source = stripComments(await fs.readFile(HOME_SOURCE, 'utf8'));
  const begin = source.slice(source.indexOf('static void home_begin('));
  const body = begin.slice(0, begin.indexOf('\nstatic void '));
  assert.doesNotMatch(body, /cx_device_over_limit\s*\(|state->quota\b/u);
  assert.match(body, /state->quotaAcknowledged = FALSE;[\s\S]*home_device_confirm_over_limit\(state\)/u);
  assert.match(body, /if\s*\(!home_device_confirm_over_limit\(state\)\)\s*\{[^{}]*return;\s*\}/u);
  assert.ok(body.indexOf('home_device_confirm_over_limit(') < body.indexOf('CreateThread('));
  const prompt = source.slice(source.indexOf('static BOOL home_device_confirm_over_limit('));
  assert.match(prompt.slice(0, prompt.indexOf('\n}')),
    /\{\s*if \(!state \|\| !cx_device_over_limit\(&state->quota\)\) return TRUE;\s*if \(state->deviceInitialized && !home_open_sessions\(state\)[^{};]+\) return TRUE;\s*return home_device_prompt_modal\(state\);\s*$/u);
});

test('over-limit never fires for unlimited accounts or before a quota is known', async () => {
  const source = stripComments(await fs.readFile(DEVICE_SOURCE, 'utf8'));
  const fn = source.slice(source.indexOf('BOOL cx_device_over_limit('));
  const body = fn.slice(0, fn.indexOf('\nstatic '));
  assert.match(body, /quota->limit <= 0/u, 'limit==0 (unlimited) must never count as over limit');
  assert.match(body, /quota->known/u, 'an unknown quota must never count as over limit');
  assert.match(body, /quota->used >= quota->limit/u, 'the single over-limit judgement');
});

test('device reporting is fail-open: failures only change the status text', async () => {
  const source = stripComments(await fs.readFile(HOME_SOURCE, 'utf8'));
  // 上报/查询全部走独立线程，结果经 HOME_DEVICE_DONE 回来；失败只写文案。
  assert.match(source, /#define HOME_DEVICE_DONE \(WM_APP \+ 25\)/u);
  assert.match(source, /home_device_kick\(state, HOME_DEVICE_REPORT/u);
  assert.match(source, /home_device_flush_exit/u);
  // 失败分支必须只更新状态文案，不得 return / 不得改 operationOK。
  const settle = source.slice(source.indexOf('static void home_device_settle('));
  const settleBody = settle.slice(0, settle.indexOf('static BOOL home_device_prompt_modal('));
  assert.match(settleBody, /无法获取设备配额/u,
    'a failed quota fetch must surface as a status line');
  assert.doesNotMatch(settleBody, /state->operationOK\s*=\s*FALSE/u,
    'a failed device call must never fail the local operation');
  assert.doesNotMatch(settleBody, /state->closing\s*=/u,
    'a failed device call must never change the shutdown flow');
});
