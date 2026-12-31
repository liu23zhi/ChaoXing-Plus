import test from 'node:test';
import assert from 'node:assert/strict';
import { createExtensionRunLog, RUN_LOG_STORAGE_KEY } from '../src/extension-run-log.js';

function memoryStorage() {
  const data = new Map();
  return {
    data,
    async get(keys) {
      if (typeof keys === 'string') return data.has(keys) ? { [keys]: structuredClone(data.get(keys)) } : {};
      const out = {};
      for (const k of keys) if (data.has(k)) out[k] = structuredClone(data.get(k));
      return out;
    },
    async set(obj) {
      for (const [k, v] of Object.entries(obj)) data.set(k, structuredClone(v));
    },
    async remove(keys) {
      for (const k of Array.isArray(keys) ? keys : [keys]) data.delete(k);
    }
  };
}

test('扩展运行日志按固定分段切块上传，支持弱网退避、409 偏移自愈与撤回清空', async () => {
  const storage = memoryStorage();
  let clock = Date.UTC(2026, 11, 31, 10, 0, 0);
  const uploaded = [];
  let failNext = false;
  let mismatchOnce = false;
  let authorized = true;
  let policyEnabled = true;

  const authority = async () => authorized ? {
    binding: 'binding-v1',
    deviceId: 'ext-device-001',
    async send(packet) {
      assert.equal(packet, null);
      return { status: 200, body: { enabled: policyEnabled, transport: 'receipt-v1' } };
    },
    async sendRunLog(packet) {
      if (failNext) {
        failNext = false;
        return { status: 503 };
      }
      if (mismatchOnce) {
        mismatchOnce = false;
        return { status: 409, body: { code: 'run_log_offset_mismatch', expected_offset: uploaded.reduce((n, p) => n + Buffer.byteLength(p.text), 0) } };
      }
      uploaded.push(structuredClone(packet));
      return { status: 204 };
    }
  } : { state: 'withdrawn' };

  const runLog = createExtensionRunLog({
    storage,
    version: '7.0.1',
    authority,
    now: () => clock,
    uuid: () => '55555555-5555-4555-8555-555555555555',
    online: () => true,
    schedule: () => 1,
    cancel: () => {},
    chunkBytes: 160
  });

  // 忽略非白名单事件，防止 URL/题目/自由文本进入日志。
  await runLog.recordEvent('arbitrary.user.text', { detail: 'https://secret.example/q' });
  assert.equal(storage.data.has(RUN_LOG_STORAGE_KEY), false);

  // 记录多条脱敏中文事件，验证 160 字节分段切块并全部刷完。
  for (let i = 0; i < 6; i++) {
    clock += 1000;
    await runLog.recordEvent('panel.mounted', { detail: 'top', count: i });
  }
  await runLog.flush();
  await runLog.flush();
  assert.ok(uploaded.length >= 2, `预期至少切成 2 段上传，实际 ${uploaded.length} 段`);
  assert.equal(uploaded[0].offset, 0);
  assert.equal(uploaded[0].in_progress, true);
  assert.match(uploaded[0].text, /\[信息\] \[悬浮面板\] 悬浮面板已挂载（明细=顶层页面，数量=0）/);
  let cursor = 0;
  for (const seg of uploaded) {
    assert.equal(seg.offset, cursor, '各段 offset 必须严格连续');
    assert.ok(Buffer.byteLength(seg.text) <= 160, '单段字节数不得超出上限');
    cursor += Buffer.byteLength(seg.text);
  }
  assert.equal(storage.data.get(RUN_LOG_STORAGE_KEY).text, '', '已确认上传的前缀应从本地缓存裁剪');

  // 弱网 503 后保留未发送文本并追加中文重试记录，退避到期后无损续传。
  failNext = true;
  clock += 1000;
  await runLog.recordEvent('network.offline');
  await runLog.flush();
  const countAfterFail = uploaded.length;
  clock += 5000;
  await runLog.flush();
  assert.ok(uploaded.length > countAfterFail);
  let recoveredText = '';
  for (const seg of uploaded.slice(countAfterFail)) {
    assert.equal(seg.offset, cursor);
    cursor += Buffer.byteLength(seg.text);
    recoveredText += seg.text;
  }
  assert.match(recoveredText, /\[警告\] \[网络状态\] 网络已断开/);
  assert.match(recoveredText, /\[警告\] \[日志上报\] 日志分段上传失败，等待退避重试（数量=1）/);

  // 409 expected_offset 自动对齐并续传，同时验证搜题与异常中文事件脱敏输出。
  mismatchOnce = true;
  clock += 1000;
  await runLog.recordEvent('runtime.ready', { detail: 'top', duration_ms: 42 });
  await runLog.recordEvent('search.error', { detail: 'timeout', duration_ms: 3200, count: 0 });
  await runLog.recordEvent('page.error', { detail: 'https://leak.invalid/?token=secret' });
  await runLog.flush();
  let alignedText = '';
  const tailSegments = uploaded.filter(seg => seg.offset >= cursor);
  for (const seg of tailSegments) {
    assert.equal(seg.offset, cursor);
    cursor += Buffer.byteLength(seg.text);
    alignedText += seg.text;
  }
  assert.match(alignedText, /\[信息\] \[运行环境\] 脚本运行环境就绪（明细=顶层页面，耗时=42ms）/);
  assert.match(alignedText, /\[警告\] \[搜题答题\] 普通搜题失败（明细=请求超时，耗时=3200ms，数量=0）/);
  assert.match(alignedText, /\[警告\] \[页面运行\] 页面脚本未捕获异常\n/);
  assert.equal(alignedText.includes('leak.invalid'), false, '非白名单 detail 必须被丢弃');

  // 撤回同意后立即清空本地队列且不再上传。
  authorized = false;
  await runLog.recordEvent('panel.mounted');
  await runLog.flush();
  assert.equal(storage.data.has(RUN_LOG_STORAGE_KEY), false);

  // 服务端关闭日志回传策略时清空本地队列。
  authorized = true;
  policyEnabled = false;
  await runLog.recordEvent('worker.started');
  await runLog.flush();
  assert.equal(storage.data.has(RUN_LOG_STORAGE_KEY), false);
});

test('扩展运行日志仅在签收当前含堆栈告知的 v1.0 协议后上传白名单错误类型与自身脚本调用帧，并拒绝第三方帧与原始消息', async () => {
  const storage = memoryStorage();
  let clock = Date.UTC(2026, 11, 31, 11, 0, 0);
  const uploaded = [];
  let stackAllowed = false;
  let binding = 'binding-gen2';

  const authority = async () => ({
    binding,
    deviceId: 'ext-device-stack',
    stackDiagnosticsAllowed: stackAllowed,
    async send() { return { status: 200, body: { enabled: true, transport: 'receipt-v1' } }; },
    async sendRunLog(packet) { uploaded.push(structuredClone(packet)); return { status: 204 }; }
  });

  const runLog = createExtensionRunLog({
    storage,
    version: '7.0.1',
    authority,
    now: () => clock,
    uuid: () => '66666666-6666-4666-8666-666666666666',
    online: () => true,
    schedule: () => 1,
    cancel: () => {},
    chunkBytes: 4096
  });

  // 1) 未签收新版协议（Gen 2）：即便传入合法 error_type/stack 也必须完全剥离。
  await runLog.recordEvent('page.error', {
    detail: 'top',
    error_type: 'TypeError',
    stack: 'renderPanel@chaoxing-plus.js:412:18 <- mount@chaoxing-plus.js:120:5'
  });
  await runLog.flush();
  assert.equal(uploaded.length, 1);
  assert.match(uploaded[0].text, /\[警告\] \[页面运行\] 页面脚本未捕获异常（明细=顶层页面）/);
  assert.equal(uploaded[0].text.includes('TypeError'), false, '旧版协议不得继承错误类型上报权限');
  assert.equal(uploaded[0].text.includes('renderPanel'), false, '旧版协议不得继承调用帧上报权限');

  // 2) 签收新版协议（Gen 3）：保留白名单错误类型与自身脚本调用帧，拦截伪造 URL/第三方帧/非法类型。
  stackAllowed = true;
  binding = 'binding-gen3';
  clock += 1000;
  await runLog.recordEvent('page.error', {
    detail: 'top',
    error_type: 'TypeError',
    stack: 'renderPanel@chaoxing-plus.js:412:18 <- mount@extension-entry.js:88:4'
  });
  clock += 1000;
  await runLog.recordEvent('page.error', {
    detail: 'iframe',
    error_type: 'SecretMessageType',
    stack: 'leak@https://mooc1.chaoxing.com/exam?cpi=999:10:2'
  });
  await runLog.flush();
  const gen3Text = uploaded.slice(1).map(p => p.text).join('');
  assert.match(gen3Text, /错误类型=TypeError，调用帧=renderPanel@chaoxing-plus\.js:412:18 <- mount@extension-entry\.js:88:4/);
  assert.equal(gen3Text.includes('SecretMessageType'), false, '非白名单错误类型必须丢弃');
  assert.equal(gen3Text.includes('mooc1.chaoxing.com'), false, '第三方 URL 帧必须丢弃');
  assert.equal(gen3Text.includes('cpi=999'), false, '查询参数必须丢弃');
});
