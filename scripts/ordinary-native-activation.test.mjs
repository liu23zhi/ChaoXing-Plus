import assert from 'node:assert/strict'
import { readFileSync } from 'node:fs'
import test from 'node:test'

const home = readFileSync(new URL('../windows/native-source/home.c', import.meta.url), 'utf8')
const inside = (start, end) => {
  const off = home.indexOf(start)
  assert.ok(off >= 0, start)
  const stop = home.indexOf(end, off + start.length)
  assert.ok(stop > off, end)
  return home.slice(off, stop)
}

test('ordinary startup schedules explicit T07 admission, never speculates a binding', () => {
  const init = inside('static void home_initialize_device(HOME_STATE *state) {', 'static void home_show_exam')
  assert.doesNotMatch(init, /cx_device_id_ensure|home_device_(report|kick)/)
  assert.match(init, /home_begin\(state,\s*HOME_ORDINARY_ADMIT/)
})

test('agreement precedes extension network access and signed package validation still precedes browser launch', () => {
  const work = inside('static DWORD WINAPI home_work(LPVOID context) {', 'static void home_buttons')
  const checked = work.lastIndexOf('cx_browser_extension_verify_ordinary')
  const admitted = work.lastIndexOf('home_ordinary_device_admit(state)')
  const download = work.indexOf('cx_adapter_extension_fetch_cached')
  assert.ok(admitted >= 0 && admitted < download && download < checked)
  assert.ok(work.indexOf('home_ordinary_owner_current(&state->pendingOwner)') > checked)
  for (const next of ['home_device_begin_injection', 'cx_browser_start']) {
    assert.ok(work.indexOf(next) > checked, next)
  }
  assert.match(work, /HOME_ORDINARY_ADMIT[\s\S]*state->operationOK\s*=\s*TRUE;\s*goto done/)
})

test('startup checks the exact prior receipt and first use goes through explicit consent', () => {
  const wiring = readFileSync(new URL('../windows/native-source/home-native-admission.inc', import.meta.url), 'utf8')
  const cold = wiring.indexOf('cx_device_host_confirmed')
  const register = wiring.indexOf('cx_device_host_admit(path')
  assert.ok(cold >= 0 && cold < register)
  assert.match(wiring.slice(cold, register), /home_ordinary_owner_current/)
  assert.doesNotMatch(wiring.slice(cold, register), /home->operation == HOME_ORDINARY_ADMIT/)
  assert.match(wiring.slice(register), /home_ordinary_candidate, home/)
  const candidate = wiring.match(/static BOOL home_ordinary_candidate\([^]*?\n\}/)?.[0]
  assert.match(candidate, /if \(!home_agreement_admit_for\(home, device, &home->pendingOwner\)\) return FALSE;/)
  const signed = candidate.indexOf('home_agreement_admit_for(')
  const authorized = candidate.indexOf('home_ordinary_consent_decision(')
  assert.ok(signed < authorized && authorized < candidate.indexOf('return TRUE;'))
  assert.match(candidate, /home->pendingOwner\.deviceOnly &&\s*home_ordinary_consent_decision\(&home->pendingOwner, NULL\) != HOME_NATIVE_CURRENT\) \{[^}]*return FALSE;/)
})

test('a separate browser keeps the main host registration scope even before first admission', () => {
  // Bound this check to the settings function, not the unrelated next symbol.
  const settings = inside('static BOOL home_settings_dialog(', '\n}')
  assert.doesNotMatch(settings, /SETTINGS_BASE_URL|SETTINGS_API_KEY|ES_PASSWORD/)
  assert.match(settings, /home_copy\(out->adapterBaseUrl,[^;]*home->config->adapterBaseUrl\)/)
  assert.match(settings, /home_copy\(out->apiKey,[^;]*home->config->apiKey\)/)
  const wiring = readFileSync(new URL('../windows/native-source/home-native-admission.inc', import.meta.url), 'utf8')
  assert.match(wiring, /lstrcmpW\(cfg->apiKey, home->config->apiKey\)/)
})
