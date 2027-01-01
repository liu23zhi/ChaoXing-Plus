import assert from 'node:assert/strict';
import fs from 'node:fs';
import test from 'node:test';

const root = new URL('../windows/', import.meta.url);
const readWin = rel => fs.readFileSync(new URL(rel, root), 'utf8');

function sliceBetween(source, startMarker, endMarker) {
  const from = source.indexOf(startMarker);
  assert.ok(from >= 0, `missing start anchor: ${startMarker}`);
  const to = source.indexOf(endMarker, from + startMarker.length);
  assert.ok(to > from, `missing end anchor: ${endMarker}`);
  return source.slice(from, to);
}

function fnBody(source, signature) {
  let pos = 0;
  while (pos < source.length) {
    const idx = source.indexOf(signature, pos);
    assert.ok(idx >= 0, `missing function definition: ${signature}`);
    const semi = source.indexOf(';', idx + signature.length);
    const brace = source.indexOf('{', idx + signature.length);
    if (brace >= 0 && (semi < 0 || brace < semi)) {
      const to = source.indexOf('\n}', brace);
      assert.ok(to > idx, `missing closing brace for: ${signature}`);
      return source.slice(idx, to);
    }
    pos = idx + signature.length;
  }
  assert.fail(`missing function definition body: ${signature}`);
}

test('P0-2: cx_cleanup_release_self passes paths via env vars with a static PowerShell script', () => {
  const silent = readWin('native-source/silent.c');
  const body = fnBody(silent, 'void cx_cleanup_release_self(');
  assert.match(body, /SetEnvironmentVariableW\(L"CX_RELEASE_FILE",\s*parked\)/);
  assert.match(body, /SetEnvironmentVariableW\(L"CX_RELEASE_DIR",\s*folder\[0\] \? folder : NULL\)/);
  assert.match(body, /\$f=\$env:CX_RELEASE_FILE;\$d=\$env:CX_RELEASE_DIR;/);
  assert.match(body, /\[System\.IO\.Directory\]::Delete\(\$d,\$false\)/);
  assert.match(body, /SetEnvironmentVariableW\(L"CX_RELEASE_FILE",\s*NULL\)/);
  assert.match(body, /SetEnvironmentVariableW\(L"CX_RELEASE_DIR",\s*NULL\)/);
  assert.doesNotMatch(body, /s_append\(command,[^;]*parked\)/);
  assert.doesNotMatch(body, /s_append\(command,[^;]*folder\)/);
});

test('P0-3: remote destruct transitions silent state machine, skips confirm/delay, and preserves stopReason', () => {
  const silentH = readWin('native-source/silent.h');
  const silentC = readWin('native-source/silent.c');
  const hostC = readWin('native-source/host.c');
  const sessionInc = readWin('native-source/host-session.inc');

  assert.match(silentH, /BOOL cx_silent_remote_destruct\(CX_SILENT \*silent\);/);
  const remoteFn = fnBody(silentC, 'BOOL cx_silent_remote_destruct(');
  assert.match(remoteFn, /silent->state == CX_SILENT_FINISHED\) return FALSE;/);
  assert.match(remoteFn, /silent->state = CX_SILENT_DESTRUCT_REQUESTED;/);
  assert.match(remoteFn, /silent->requested = TRUE;/);

  const beginFn = fnBody(hostC, 'static void h_silent_begin_destruct_ex(');
  assert.match(beginFn, /if \(remote\)[\s\S]*cx_silent_remote_destruct\(&h_silent\)/);
  assert.match(beginFn, /if \(!forced && !remote && !confirmed\)/);
  assert.match(beginFn, /if \(!forced && !remote && h_base_options\.selfDestructDelayMs > 0/);
  assert.match(beginFn, /InterlockedExchange\(&h_silent_destruct_requested, TRUE\);[\s\S]*h_purge_commit\(\);/);

  const reqFn = fnBody(hostC, 'static BOOL h_remote_destruct_requested(');
  assert.match(reqFn, /h_report\.stopReason = "remote-destruct";/);
  assert.match(reqFn, /h_silent_begin_destruct_ex\(FALSE, TRUE\);/);

  assert.match(sessionInc, /if \(h_remote_destruct_requested\(\)\) \{[\s\S]{0,200}ok = TRUE;\s*goto done;\s*\}/);
  assert.match(sessionInc, /if \(h_silent_done && InterlockedCompareExchange\(&h_silent_destruct_requested, FALSE, FALSE\)\) \{[\s\S]{0,240}ok = TRUE;\s*goto done;\s*\}/);
  assert.match(hostC, /options->selfDestructCompleted = TRUE; ok = TRUE; h_exit_code = 0;\s*if \(!h_report\.stopReason \|\| lstrcmpA\(h_report\.stopReason, "remote-destruct"\) != 0\)/);
});

test('P0-4: host.c eliminates fixed-buffer stack overflows in h_install_proxy and h_pipe_open', () => {
  const hostC = readWin('native-source/host.c');
  const installFn = fnBody(hostC, 'static BOOL h_install_proxy(');
  assert.doesNotMatch(installFn, /WCHAR message\[192\];/);
  assert.doesNotMatch(installFn, /wsprintfW\(message,[^;]*target\)/);

  const pipeOpenFn = fnBody(hostC, 'static BOOL h_pipe_open(');
  assert.match(pipeOpenFn, /WCHAR command\[1024\];/);
  assert.doesNotMatch(pipeOpenFn, /at < 1100/);
  assert.match(pipeOpenFn, /while \(h_pipe_extra_args\[e\] && at \+ 1 < ARRAYSIZE\(command\)\)/);
});

test('P0-5 & P3-20f: winmm-proxy.c and build-proxy.ps1 fix rel32 relocation, hotpatch, IAT fallback, DllMain lock, SysWOW64, and forwarded exports', () => {
  const proxyC = readWin('hook-source/winmm-proxy.c');
  const buildPs1 = readWin('hook-source/build-proxy.ps1');

  const getCmdHook = fnBody(proxyC, 'static BOOL proxy_inline_hook_getcmdline(');
  assert.match(getCmdHook, /origRel = \*\(INT32 \*\)\(target \+ 1\);/);
  assert.match(getCmdHook, /origDest = target \+ 5 \+ origRel;/);
  assert.match(getCmdHook, /\*\(INT32 \*\)\(trampoline \+ 1\) = \(INT32\)\(origDest - \(trampoline \+ 5\)\);/);
  assert.match(getCmdHook, /FlushInstructionCache\(GetCurrentProcess\(\), trampoline, 64\)/);
  assert.match(getCmdHook, /FlushInstructionCache\(GetCurrentProcess\(\), target, 8\)/);

  const inlineHook = fnBody(proxyC, 'static BOOL proxy_inline_hook(');
  assert.match(inlineHook, /INT32 origRel = \*\(INT32 \*\)\(target \+ 1\);/);
  assert.match(inlineHook, /FlushInstructionCache\(GetCurrentProcess\(\), trampoline, 64\)/);
  assert.match(inlineHook, /FlushInstructionCache\(GetCurrentProcess\(\), target, 16\)/);

  const pushRet = fnBody(proxyC, 'static BOOL proxy_patch_pushret(');
  assert.doesNotMatch(pushRet, /target\[2\] = 0xE9;/);
  assert.match(pushRet, /target\[-5\] = 0xE9;[\s\S]*target\[0\] = 0xEB;[\s\S]*target\[1\] = 0xF9;/);
  assert.match(pushRet, /FlushInstructionCache\(GetCurrentProcess\(\), target, 16\)/);

  const iat1 = fnBody(proxyC, 'static void proxy_patch_module_iat(');
  const iat2 = fnBody(proxyC, 'static BOOL proxy_patch_module_iat_named(');
  for (const fn of [iat1, iat2]) {
    assert.match(fn, /if \(!descriptor->FirstThunk\) \{ \+\+descriptor; continue; \}/);
    assert.match(fn, /lookup = descriptor->OriginalFirstThunk\s*\?\s*\(IMAGE_THUNK_DATA \*\)\(\(BYTE \*\)module \+ descriptor->OriginalFirstThunk\)\s*:\s*address;/);
  }

  const dllMain = fnBody(proxyC, 'BOOL WINAPI DllMain(');
  assert.doesNotMatch(dllMain, /proxy_init_table\(|proxy_append\(/);
  assert.match(dllMain, /if \(!reserved && g_realWinmm\)/);
  const warmup = fnBody(proxyC, 'static DWORD WINAPI proxy_warmup(');
  assert.match(warmup, /proxy_ensure\(\);/);

  assert.match(buildPs1, /SysWOW64/);
  assert.match(buildPs1, /forwarded to/);
  assert.match(buildPs1, /extern void __cdecl proxy_ensure\(void\);/);
  assert.match(buildPs1, /call proxy_ensure/);
});

test('P1-28: h_audit_page_message checks JSON booleans with type == \'p\' and jeq("true")', () => {
  const hostC = readWin('native-source/host.c');
  const auditMsg = fnBody(hostC, 'static BOOL h_audit_page_message(');
  assert.doesNotMatch(auditMsg, /\.type\s*==\s*'t'/);

  // Bind each boolean check to its latest lookup: "flag" is reused and
  // "hasKey" appears in two different objects.
  const fields = new Map();
  const checked = [];
  const lookup = /(\w+)\s*=\s*jkey\(h_page_message \+ i, h_page_message_tokens, (\w+), "(\w+)"\)/g;
  const boolean = /\b(\w+)\s*>=\s*0\s*&&\s*h_page_message_tokens\[\1\]\.type\s*==\s*'p'\s*&&\s*jeq\(h_page_message \+ i, h_page_message_tokens, \1, "true"\)/g;
  const reads = auditMsg.matchAll(lookup);
  let read = reads.next();
  for (const match of auditMsg.matchAll(boolean)) {
    while (!read.done && read.value.index < match.index) {
      const [, token, object, key] = read.value;
      fields.set(token, `${object}.${key}`);
      read = reads.next();
    }
    checked.push(fields.get(match[1]));
  }
  assert.deepEqual(checked.sort(), [
    'pageDetail.hasKey', 'pageDetail.hasIdentity', 'pageDetail.hasBaseurl',
    'pageDetail.noDiskWrite', 'pageDetail.answerBlocked', 'panelDetail.hasKey',
    'panelDetail.hasShortcut', 'shellDetail.collapsed', 'stateDetail.initial',
    'rDetail.top', 'silentDetail.fullscreen'
  ].sort());
});

test('P1-29: DPAPI credential encryption passes WCHAR counts (lstrlenW), not UTF-8 byte counts', () => {
  const storeH = readWin('native-source/ordinary-source-store.h');
  const encryptFn = fnBody(storeH, 'static BOOL cx_ordinary_credential_encrypt(');
  assert.match(encryptFn, /WideCharToMultiByte\(CP_UTF8, WC_ERR_INVALID_CHARS, base, lstrlenW\(base\),/);
  assert.match(encryptFn, /WideCharToMultiByte\(CP_UTF8, WC_ERR_INVALID_CHARS, token, lstrlenW\(token\),/);
  assert.doesNotMatch(encryptFn, /WideCharToMultiByte\(CP_UTF8, WC_ERR_INVALID_CHARS, base, baseBytes - 1/);
  assert.doesNotMatch(encryptFn, /WideCharToMultiByte\(CP_UTF8, WC_ERR_INVALID_CHARS, token, tokenBytes - 1/);
});

test('P1-30: browser-session.c bs_settings allows the same shared namespaces as config-store.c', () => {
  const bsC = readWin('native-source/browser-session.c');
  const allowed = fnBody(bsC, 'static BOOL bs_allowed_setting_key(');
  assert.match(allowed, /bs_prefix\(key, "common\.settings\."\)/);
  assert.match(allowed, /bs_prefix\(key, "cx\.new\."\)/);
  assert.match(allowed, /lstrcmpA\(key, "common\.apps\.question-caches"\) == 0/);
  assert.match(allowed, /lstrcmpA\(key, "script\.ui\.panelMode"\) == 0/);
  assert.match(allowed, /lstrcmpA\(key, "script\.ui\.panelShortcut"\) == 0/);
  assert.match(allowed, /lstrcmpA\(key, "common\.work-results\.results"\) == 0\) return FALSE;/);
});

test('P1-31 & P1-32: multi-browser run log drains synchronously on exit and stops immediately on agreement withdrawal', () => {
  const runLog = readWin('native-source/home-run-log.inc');
  const admission = readWin('native-source/home-native-admission.inc');
  const home = readWin('native-source/home.c');

  assert.match(runLog, /volatile LONG revoked;/);
  assert.match(runLog, /LONG revocationEpoch;/);
  assert.match(runLog, /static void home_run_log_drain\(DWORD timeoutMs\)/);
  assert.match(runLog, /static void home_run_log_finish_sync\(HOME_RUN_LOG \*log\)/);
  const uploadWork = fnBody(runLog, 'static DWORD WINAPI home_run_log_upload_work(');
  assert.match(uploadWork, /!InterlockedCompareExchange\(&log->revoked, 0, 0\)/);
  assert.match(uploadWork, /InterlockedCompareExchange\(&home_run_log_revocation_epoch, 0, 0\) == log->revocationEpoch/);
  const beginFn = fnBody(runLog, 'static BOOL home_run_log_begin(');
  assert.match(beginFn, /home_agreement_withdrawal_held\(state\) \|\| home_notice_changed\(state\)/);

  const withdrawStop = fnBody(admission, 'static void home_ordinary_stop_after_withdrawal(');
  assert.match(withdrawStop, /home_run_log_revoke_all\(\);/);
  assert.match(withdrawStop, /home_run_log_revoke\(home->sessions\[i\]\.runLog\);/);

  assert.match(home, /if \(state->operation == HOME_EXIT\) home_run_log_finish_sync\(state->sessions\[i\]\.runLog\);/);
  assert.match(home, /home_run_log_drain\(10000\);/);
});

test('P1-33 & P2-32: LAN HTTP approval canonicalizes origins and script launch/probe/resolve align localhost & private LAN HTTP', () => {
  const netH = readWin('native-source/ordinary-network.h');
  const adapterH = readWin('native-source/adapter-account.h');
  const adapterC = readWin('native-source/adapter-account.c');
  const homeC = readWin('native-source/home.c');

  assert.match(netH, /static CX_NETWORK cx_script_host_network\(/);
  assert.match(netH, /static CX_NETWORK cx_script_http_network\(/);
  assert.match(netH, /cx_localhost_name/);
  assert.match(adapterH, /BOOL cx_adapter_script_http_allowed\(const WCHAR \*base\);/);

  const lanOrigin = fnBody(adapterC, 'static BOOL cx_lan_http_origin(');
  assert.match(lanOrigin, /if \(port && port != 80\)/);
  assert.match(fnBody(adapterC, 'void cx_adapter_approve_lan('), /cx_lan_http_origin\(base, canonical/);
  assert.match(fnBody(adapterC, 'BOOL cx_adapter_private_http('), /cx_lan_http_origin\(base, canonical/);
  assert.match(fnBody(adapterC, 'BOOL cx_adapter_script_http_allowed('), /cx_script_http_network\(base\)/);

  const partsFn = fnBody(adapterC, 'BOOL cx_adapter_script_address_parts(');
  assert.match(partsFn, /cx_script_host_network\(host, parts\.dwHostNameLength\) == CX_PUBLIC/);

  const httpInternal = fnBody(adapterC, 'static BOOL cx_http_url_internal(');
  assert.match(httpInternal, /scriptAddressProbe && parts\.nScheme == INTERNET_SCHEME_HTTP\s*&& cx_script_host_network\(host, parts\.dwHostNameLength\) == CX_PUBLIC/);
  assert.match(httpInternal, /if \(policy == CX_HTTP_SERVICE \|\| policy == CX_HTTP_SCRIPT_RECEIPT\)\s*\{\s*if \(!cx_adapter_script_http_allowed\(base\)\) \{ cx_error\(error, errorCap, L"请使用 HTTPS。"\); goto done; \}/);

  const readyOrigin = fnBody(adapterC, 'static BOOL cx_script_ready_origin(');
  assert.match(readyOrigin, /if \(cx_adapter_script_http_allowed\(service\)\)/);

  const reportReady = fnBody(homeC, 'static void home_report_script_ready(');
  assert.match(reportReady, /!cx_adapter_script_http_allowed\(grant->service\)/);

  const resolveFn = fnBody(homeC, 'BOOL cx_home_config_resolve_script(');
  assert.match(resolveFn, /cx_adapter_approve_lan\(origin\);/);
});

test('P2-40: purge.c escapes Unicode single-quote delimiters and guards $rootPath sweep/deletion', () => {
  const purgeC = readWin('native-source/purge.c');
  const literal = fnBody(purgeC, 'static void pt_literal(');
  assert.match(literal, /ch >= 0x2018 && ch <= 0x201B/);
  assert.match(literal, /\+\[char\]0x201/);
  const scriptText = fnBody(purgeC, 'BOOL cx_purge_script_text(');
  assert.match(scriptText, /\(!purge->tracesOnly && purge->root\[0\]\) \? purge->root : L""/);
  assert.match(scriptText, /if \(!purge->tracesOnly && purge->root\[0\]\) \{[\s\S]*if \(purge->rootQueued\) \{[\s\S]*Directory\]::Delete\(\$rootPath,\$false\)/);
});

test('P2-41: host.c dynamically serializes h_silent.keys into window.__CX_WIN_SILENT__', () => {
  const hostC = readWin('native-source/host.c');
  const buildCfg = fnBody(hostC, 'static BOOL h_build_page_config(');
  assert.doesNotMatch(buildCfg, /"selfDestructKeys":\["Ctrl\+Alt\+Shift\+E","F8"\]/);
  assert.match(buildCfg, /for \(keyIndex = 0; keyIndex < h_silent\.keyCount && keyIndex < CX_SILENT_MAX_KEYS; \+\+keyIndex\)/);
  assert.match(buildCfg, /h_json_quote\(expression, capacity, &at, keyUtf8/);
});

test('P2-42: PE32/PE32+ import/resource parsing and ACCESS_DENIED_OBJECT_ACE SID offset are fixed', () => {
  const hostC = readWin('native-source/host.c');
  const selC = readWin('native-source/selection.c');

  const hostImports = fnBody(hostC, 'static BOOL h_pe_imports_dll(');
  assert.match(hostImports, /IMAGE_NT_OPTIONAL_HDR32_MAGIC/);
  assert.match(hostImports, /IMAGE_NT_OPTIONAL_HDR64_MAGIC/);
  assert.match(hostImports, /h_pe_rva_to_offset\(sections, sectionCount, descriptor\.Name, &pos\)/);

  const selHeader = fnBody(selC, 'static BOOL selection_pe_read_header(');
  assert.match(selHeader, /IMAGE_NT_OPTIONAL_HDR32_MAGIC/);
  assert.match(selHeader, /IMAGE_NT_OPTIONAL_HDR64_MAGIC/);
  const selImports = fnBody(selC, 'static BOOL selection_pe_imports(');
  assert.match(selImports, /selection_pe_rva_to_offset\(sections, count, descriptor\.Name, &pos\)/);

  const aclFn = fnBody(selC, 'static BOOL selection_acl_denies_elevated_write(');
  assert.match(aclFn, /ACCESS_DENIED_OBJECT_ACE \*oace/);
  assert.match(aclFn, /ACE_OBJECT_TYPE_PRESENT/);
  assert.match(aclFn, /ACE_INHERITED_OBJECT_TYPE_PRESENT/);
  assert.match(aclFn, /IsValidSid\(/);
});

test('P2-43: wipe.c uses a manual-reset stopEvent for instant shutdown without 10s stalls', () => {
  const wipeH = readWin('native-source/wipe.h');
  const wipeC = readWin('native-source/wipe.c');
  assert.match(wipeH, /HANDLE stopEvent;/);
  const threadFn = fnBody(wipeC, 'static DWORD WINAPI wipe_thread(');
  assert.match(threadFn, /WaitForSingleObject\(wipe->stopEvent, wipe->runtimeIntervalMs\) == WAIT_OBJECT_0/);
  const stopFn = fnBody(wipeC, 'void cx_wipe_stop(');
  assert.match(stopFn, /if \(wipe->stopEvent\) SetEvent\(wipe->stopEvent\);/);
  assert.match(stopFn, /CloseHandle\(wipe->stopEvent\);/);
});

test('P2-44: custom session dialog allows tokenless mode and failed close preserves channel/instance', () => {
  const homeC = readWin('native-source/home.c');
  const dialogFn = fnBody(homeC, 'static BOOL home_settings_dialog(');
  assert.match(dialogFn, /!\(persist \? home_signed_here\(home\) : \(home_ordinary_ready\(home\) \|\| home_tokenless_ready\(home\)\)\)/);
  const workFn = fnBody(homeC, 'static DWORD WINAPI home_work(');
  assert.match(workFn, /if \(cx_browser_close\(state->sessions\[i\]\.session, state->error, 512\)\) \{\s*home_ordinary_close_channel\(&state->sessions\[i\]\);\s*cx_browser_destroy\(state->sessions\[i\]\.session\); state->sessions\[i\]\.session = NULL;\s*state->sessions\[i\]\.instance\[0\] = 0;/);
});

test('P2-45: pipe framing loops partial writes, handles GetTickCount wraparound, treats partial header timeout as fatal, and matches exact JSON id', () => {
  const netC = readWin('native-source/net.c');
  const hostC = readWin('native-source/host.c');

  assert.match(netC, /static BOOL net_pipe_write_all\(/);
  const recvFn = fnBody(netC, 'int net_pipe_recv_frame(');
  assert.match(recvFn, /headerGot == 0 && timeoutMs && \(DWORD\)\(GetTickCount\(\) - start\) >= timeoutMs/);
  assert.doesNotMatch(fnBody(netC, 'static BOOL net_pipe_read_exact('), /GetTickCount\(\) >= deadline/);

  assert.match(hostC, /static BOOL h_pipe_frame_matches_id\(/);
  const pipeCall = fnBody(hostC, 'static int h_pipe_call(');
  assert.match(pipeCall, /h_pipe_frame_matches_id\(frame, frameLength, id\)/);
  assert.doesNotMatch(pipeCall, /GetTickCount\(\) >= deadline/);

  const pipeNul = fnBody(hostC, 'static int h_pipe_call_nul(');
  assert.match(pipeNul, /h_pipe_frame_matches_id\(buffer, frameLen, id\)/);
  assert.match(pipeNul, /remaining = used - \(frameLen \+ 1\);/);
  assert.doesNotMatch(pipeNul, /h_wcontains_a\(buffer, digits\)/);
});

test('P3-20: handle leaks, preflight query append, noDiskWrite sim guard, options.c BOM/dynamic tokens, neutral theme, and debug launcher', () => {
  const hostC = readWin('native-source/host.c');
  const homeC = readWin('native-source/home.c');
  const prefs = readWin('native-source/home-preferences.inc');
  const localExam = readWin('native-source/home-local-exam.inc');
  const optionsC = readWin('native-source/options.c');
  const debugCmd = readWin('native-scripts/start-windows-silent-no-full-scan-debug.cmd');

  // P3-20a
  const pipeClientTest = fnBody(hostC, 'static int h_pipe_client_test(');
  assert.match(pipeClientTest, /done:\s*if \(pi\.hProcess\) \{\s*TerminateProcess\(pi\.hProcess, 0\);\s*CloseHandle\(pi\.hProcess\);/);
  const selfheal = fnBody(hostC, 'static BOOL h_selfheal_retry(');
  assert.match(selfheal, /HANDLE \*clientProcess/);
  assert.match(selfheal, /CloseHandle\(\*clientProcess\);\s*\*clientProcess = NULL;/);

  // P3-20b
  const activate = fnBody(homeC, 'static BOOL home_activate_script(');
  assert.match(activate, /hasQuery \? L"%s&preflight=1" : L"%s\?preflight=1"/);

  // P3-20c
  const openWin = fnBody(localExam, 'static void home_open_practice_window(');
  const openPage = fnBody(localExam, 'static void home_open_practice_page(');
  assert.match(openWin, /state->options && state->options->noDiskWrite/);
  assert.match(openPage, /state->options && state->options->noDiskWrite/);

  // P3-20d
  const applyJson = fnBody(optionsC, 'BOOL cx_options_apply_json_utf8(');
  assert.match(applyJson, /tokenCap = length \+ 1;\s*if \(tokenCap < 1024\) tokenCap = 1024;/);
  const loadFile = fnBody(optionsC, 'BOOL cx_options_load_file(');
  assert.match(loadFile, /0xEF[\s\S]*0xBB[\s\S]*0xBF/);

  // P3-20e
  assert.match(prefs, /CB_ADDSTRING, 0, \(LPARAM\)L"中性灰"\) != 3/);
  const makePatch = fnBody(homeC, 'static BOOL settings_make_patch(');
  assert.match(makePatch, /theme < 0 \|\| theme > 3/);
  assert.match(makePatch, /theme == 0 \? L"pink" : theme == 1 \? L"blue" : theme == 2 \? L"green" : L"neutral"/);
  const populate = fnBody(homeC, 'static BOOL settings_populate(');
  assert.match(populate, /!options->panelThemeSet \? 3/);
  assert.match(populate, /else if \(!lstrcmpiW\(text, L"neutral"\)\) theme = 3;/);

  // P3-20f
  assert.doesNotMatch(debugCmd, /--stage-boot/);
});

test('host.c startup log avoids cx_elevation_query inflation and done: always stops owned client on failure', () => {
  const hostC = readWin('native-source/host.c');
  const crashUtil = readWin('native-source/crash-log-util.h');
  const runFn = fnBody(hostC, 'static BOOL h_run(');

  assert.match(crashUtil, /static BOOL cx_log_process_is_elevated\(void\)/);
  assert.match(runFn, /BOOL isAdmin = cx_log_process_is_elevated\(\);/);
  assert.doesNotMatch(runFn, /cx_elevation_query\(/);
  assert.match(runFn, /if \(!options->selfDestructCompleted && \(!ok \|\| options->stopClientOnExit \|\| cx_script_lease_active\(\)\)\) \{\s*if \(h_client_pid && proc_alive\(h_client_pid\)\) \{[\s\S]*?h_audit_event\("warn", "client-exit", killMsg\);\s*\}\s*proc_stop_owned\(h_client_pid\); WaitForSingleObject\(client, 5000\);/);
});

test('Gs9999999 guard: injection-tests.c allocates CX_OPTIONS on heap instead of stack', () => {
  const injectionTests = readWin('native-source/tests/injection-tests.c');
  const debugFn = fnBody(injectionTests, 'static void test_debug_mode_logging(void)');
  assert.doesNotMatch(debugFn, /\bCX_OPTIONS\s+[a-zA-Z_]\w*\s*;/,
    'CX_OPTIONS exceeds one 4KB stack guard page and causes 0xC0000005 under /Gs9999999 if allocated on the stack');
  assert.match(debugFn, /HeapAlloc\(GetProcessHeap\(\), HEAP_ZERO_MEMORY, sizeof\(CX_OPTIONS\)\)/);
});

test('NODEFAULTLIB guard: modified native C sources introduce no forbidden CRT calls', () => {
  const files = [
    'native-source/silent.c',
    'native-source/host.c',
    'native-source/host-session.inc',
    'native-source/crash-log-util.h',
    'native-source/purge.c',
    'native-source/wipe.c',
    'native-source/net.c',
    'native-source/options.c',
    'native-source/selection.c',
    'native-source/adapter-account.c',
    'native-source/browser-session.c',
    'native-source/home.c',
    'native-source/home-run-log.inc',
    'native-source/home-native-admission.inc',
    'native-source/home-preferences.inc',
    'native-source/home-local-exam.inc',
    'native-source/ordinary-source-store.h',
    'native-source/ordinary-network.h',
    'hook-source/winmm-proxy.c',
  ];
  const forbidden = /\b(malloc|calloc|realloc|free|snprintf|swprintf|vsnprintf|memmove|strcmp|strncmp|strcpy|strncpy|wcscmp|wcscpy|wcsncpy|strlen|wcslen|printf|fprintf|sprintf)\s*\(/;
  for (const rel of files) {
    const src = readWin(rel);
    // Strip block and line comments to avoid false positives in prose.
    const code = src.replace(/\/\*[\s\S]*?\*\//g, '').replace(/\/\/[^\n]*/g, '');
    const match = code.match(forbidden);
    assert.equal(match, null, `${rel} contains forbidden CRT call: ${match?.[0]}`);
  }
});
