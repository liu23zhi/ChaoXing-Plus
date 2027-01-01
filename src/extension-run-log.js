import { AGREEMENT_CONFIG_KEYS, AGREEMENT_VIEW_KEY, DIAGNOSTICS_WITHDRAWAL_FENCE } from './extension-agreement-core.js';

export const RUN_LOG_STORAGE_KEY = 'extension.diagnostics.run-log.v1';
export const RUN_LOG_ALARM = 'extension.diagnostics.run-log.flush.v1';
export const RUN_LOG_KIND = 'chaoxing-plus:extension-run-log';
export const RUN_LOG_CHUNK_BYTES = 32 * 1024;
const MAX_LOCAL_BUFFER_BYTES = 256 * 1024;
const MAX_SERVER_LOG_BYTES = 2 * 1024 * 1024;
const DAY_MS = 24 * 60 * 60 * 1000;
const MAX_RETRY_STEP = 5;
const retryDelay = step => Math.min(30_000, 1500 * 2 ** step);
const UUID = /^[a-f0-9]{8}-[a-f0-9]{4}-4[a-f0-9]{3}-[89ab][a-f0-9]{3}-[a-f0-9]{12}$/;

const LEVEL_ZH = {
  info: '信息',
  warn: '警告',
  error: '错误'
};

const CATEGORY_ZH = {
  worker: '扩展后台',
  agreement: '用户协议',
  panel: '悬浮面板',
  runtime: '运行环境',
  exam: '考试控制',
  search: '搜题答题',
  page: '页面运行',
  host: '原生宿主',
  network: '网络状态',
  settings: '设置变更',
  diagnostics: '日志上报'
};

const ALLOWED_EVENTS = new Map([
  ['worker.started', ['info', 'worker', '扩展后台已启动']],
  ['agreement.changed', ['info', 'agreement', '用户协议状态更新']],
  ['panel.mounted', ['info', 'panel', '悬浮面板已挂载']],
  ['panel.deferred', ['warn', 'panel', '弱网兜底延迟挂载面板']],
  ['panel.failed', ['error', 'panel', '悬浮面板脚本加载失败']],
  ['runtime.waiting', ['info', 'runtime', '等待扩展引导就绪']],
  ['runtime.ready', ['info', 'runtime', '脚本运行环境就绪']],
  ['runtime.skipped', ['warn', 'runtime', '跳过脚本初始化']],
  ['runtime.error', ['error', 'runtime', '脚本运行初始化异常']],
  ['exam.entry-skipped', ['warn', 'exam', '跳过考试自动入口']],
  ['exam.countdown', ['info', 'exam', '考试倒计时状态变更']],
  ['exam.answer-started', ['info', 'exam', '开始执行考试作答']],
  ['search.ok', ['info', 'search', '普通搜题成功']],
  ['search.empty', ['info', 'search', '普通搜题未命中答案']],
  ['search.error', ['warn', 'search', '普通搜题失败']],
  ['search.ai-ok', ['info', 'search', 'AI兜底搜题成功']],
  ['search.ai-empty', ['info', 'search', 'AI兜底未命中答案']],
  ['search.ai-error', ['warn', 'search', 'AI兜底搜题失败']],
  ['page.error', ['warn', 'page', '页面脚本未捕获异常']],
  ['page.unhandled-rejection', ['warn', 'page', '页面未处理的Promise拒绝']],
  ['host.check-ok', ['info', 'host', '原生宿主授权校验通过']],
  ['host.check-retry', ['warn', 'host', '原生宿主授权校验重试']],
  ['host.check-failed', ['warn', 'host', '原生宿主授权校验失败']],
  ['network.offline', ['warn', 'network', '网络已断开']],
  ['network.online', ['info', 'network', '网络已恢复']],
  ['settings.saved', ['info', 'settings', '扩展设置已保存']],
  ['diagnostics.realigned', ['warn', 'diagnostics', '日志上传偏移已自动重置对齐']],
  ['diagnostics.retry', ['warn', 'diagnostics', '日志分段上传失败，等待退避重试']]
]);

const ALLOWED_DETAILS = new Map([
  ['extension-runtime-unavailable', '扩展运行时不可用'],
  ['bootstrap-unavailable', '引导对象缺失'],
  ['bootstrap-declined', '总开关关闭或引导拒绝'],
  ['bootstrap', '引导阶段'],
  ['initialize', '初始化阶段'],
  ['unsupported-browser-mode', '当前浏览器模式不支持'],
  ['unsupported-preview-path', '当前预览路径不支持'],
  ['agreement-required', '尚未签收用户协议'],
  ['auto-answer-disabled', '未开启自动答题'],
  ['no-questions', '未检测到题目'],
  ['dom-fallback', '等待DOM超时兜底'],
  ['host-pending', '等待原生宿主响应'],
  ['host-offline', '当前处于离线状态'],
  ['host-retry-exhausted', '重试次数已耗尽'],
  ['script-load-error', '脚本资源加载出错'],
  ['top', '顶层页面'],
  ['iframe', '子框架'],
  ['answering', '答题页'],
  ['preview', '整卷预览'],
  ['stepwise', '逐题作答'],
  ['paused', '已暂停'],
  ['started', '已开始'],
  ['inherited', '延续已有倒计时'],
  ['preview-requested', '请求进入预览'],
  ['accepted', '确认开始作答'],
  ['cancelled', '已取消作答'],
  ['no-key', '缺少题库密钥'],
  ['missing-baseurl', '未配置题库地址'],
  ['invalid-baseurl', '题库地址无效'],
  ['timeout', '请求超时'],
  ['network', '网络中断'],
  ['unauthorized', '鉴权失败'],
  ['quota', '令牌额度耗尽'],
  ['balance', '余额不足'],
  ['ai-unavailable', '未启用AI兜底'],
  ['invalid-input', '题目数据无效'],
  ['unsafe', '不满足安全作答条件'],
  ['no-answer', '题库未命中答案'],
  ['http-error', '服务端HTTP错误'],
  ['parse-error', '响应解析失败'],
  ['upstream-error', '上游题库异常'],
  ['launch-rotated', '已轮换启动ID'],
  ['other', '其他']
]);

const ALLOWED_ERROR_TYPES = new Set([
  'Error', 'TypeError', 'ReferenceError', 'SyntaxError', 'RangeError',
  'URIError', 'EvalError', 'AggregateError', 'DOMException', 'AbortError',
  'NetworkError', 'SecurityError', 'QuotaExceededError', 'DataCloneError',
  'TimeoutError', 'NotAllowedError', 'InvalidStateError', 'UnknownError'
]);

const SAFE_OWN_STACK_FRAME = '(?:[A-Za-z0-9_.$]{1,40}@)?(?:chaoxing-plus\\.js|extension-entry\\.js|extension-worker\\.js|extension-agreement-content\\.js):\\d{1,6}:\\d{1,6}';
const SAFE_OWN_STACK_RE = new RegExp(`^${SAFE_OWN_STACK_FRAME}(?: <- ${SAFE_OWN_STACK_FRAME}){0,5}$`);
const MAX_OWN_STACK_LEN = 280;

const encoder = new TextEncoder();
const decoder = new TextDecoder();

function utf8Bytes(text) {
  return encoder.encode(text);
}

function sliceUtf8Chunk(bytes, start, maxBytes) {
  const end = Math.min(bytes.length, start + maxBytes);
  if (end >= bytes.length) return { chunkBytes: bytes.subarray(start, end), nextOffset: end };
  // Prefer breaking cleanly on a newline when one exists in the second half.
  let cut = end;
  for (let i = end - 1; i >= start + Math.floor(maxBytes / 2); i--) {
    if (bytes[i] === 0x0a) {
      cut = i + 1;
      break;
    }
  }
  if (cut === end) {
    // Avoid splitting a multi-byte UTF-8 sequence (continuation bytes 10xxxxxx).
    while (cut > start && (bytes[cut] & 0xc0) === 0x80) cut--;
    if (cut === start) cut = end;
  }
  return { chunkBytes: bytes.subarray(start, cut), nextOffset: cut };
}

function formatRedactedLine(event, extra, nowMs, { stackAllowed = false } = {}) {
  const spec = ALLOWED_EVENTS.get(event);
  if (!spec) return null;
  const [level, category, title] = spec;
  const details = [];
  if (extra && typeof extra === 'object') {
    if (typeof extra.detail === 'string' && ALLOWED_DETAILS.has(extra.detail)) {
      details.push(`明细=${ALLOWED_DETAILS.get(extra.detail)}`);
    }
    if (Number.isSafeInteger(extra.duration_ms) && extra.duration_ms >= 0 && extra.duration_ms <= 86_400_000) {
      details.push(`耗时=${extra.duration_ms}ms`);
    }
    if (Number.isSafeInteger(extra.count) && extra.count >= 0 && extra.count <= 1_000_000) {
      details.push(`数量=${extra.count}`);
    }
    if (stackAllowed) {
      if (typeof extra.error_type === 'string' && ALLOWED_ERROR_TYPES.has(extra.error_type)) {
        details.push(`错误类型=${extra.error_type}`);
      }
      if (typeof extra.stack === 'string' && extra.stack.length > 0 && extra.stack.length <= MAX_OWN_STACK_LEN
        && SAFE_OWN_STACK_RE.test(extra.stack)) {
        details.push(`调用帧=${extra.stack}`);
      }
    }
  }
  const suffix = details.length ? `（${details.join('，')}）` : '';
  return `${new Date(nowMs).toISOString()} [${LEVEL_ZH[level] || level}] [${CATEGORY_ZH[category] || category}] ${title}${suffix}\n`;
}

function validLaunchId(value) {
  return typeof value === 'string' && UUID.test(value);
}

function freshState(record, nowMs) {
  return record && typeof record === 'object'
    && typeof record.binding === 'string' && record.binding.length > 0
    && validLaunchId(record.launchId)
    && typeof record.startedAt === 'string' && record.startedAt.length >= 20
    && typeof record.text === 'string'
    && Number.isSafeInteger(record.baseOffset) && record.baseOffset >= 0
    && Number.isSafeInteger(record.uploadedOffset) && record.uploadedOffset >= record.baseOffset
    && Number.isSafeInteger(record.chunkIndex) && record.chunkIndex >= 0
    && typeof record.truncated === 'boolean'
    && Number.isSafeInteger(record.firstAt) && nowMs >= record.firstAt && nowMs - record.firstAt < DAY_MS;
}

export function createExtensionRunLog({
  storage, version, authority,
  now = Date.now,
  uuid = () => globalThis.crypto.randomUUID(),
  alarm,
  online = () => globalThis.navigator?.onLine !== false,
  schedule = setTimeout,
  cancel = clearTimeout,
  chunkBytes = RUN_LOG_CHUNK_BYTES
}) {
  let queue = Promise.resolve();
  let epoch = 0;
  let timer;
  let inFlight;

  const ordered = work => {
    const gen = epoch;
    const next = queue.then(async () => {
      if (gen === epoch) await work(() => gen === epoch);
    }).catch(() => {});
    queue = next;
    return next;
  };

  function stopTimer() {
    if (timer !== undefined) cancel(timer);
    timer = undefined;
  }

  function later(ms = 1500) {
    if (timer !== undefined) return;
    timer = schedule(() => {
      timer = undefined;
      void flush();
    }, ms);
  }

  async function syncAlarm(pending) {
    try { await (pending ? alarm?.ensure() : alarm?.clear()); } catch {}
  }

  async function loadRecord() {
    const stored = (await storage.get(RUN_LOG_STORAGE_KEY))[RUN_LOG_STORAGE_KEY];
    return freshState(stored, now()) ? stored : null;
  }

  async function saveRecord(record) {
    await storage.set({ [RUN_LOG_STORAGE_KEY]: record });
  }

  async function discard() {
    stopTimer();
    await syncAlarm(false);
    await storage.remove(RUN_LOG_STORAGE_KEY);
  }

  function createFreshRecord(binding, nowMs) {
    return {
      binding,
      launchId: uuid().toLowerCase(),
      startedAt: new Date(nowMs).toISOString(),
      text: '',
      baseOffset: 0,
      uploadedOffset: 0,
      chunkIndex: 0,
      truncated: false,
      firstAt: nowMs,
      retry: null
    };
  }

  function appendLineToRecord(record, line) {
    const nextText = record.text + line;
    const nextBytes = utf8Bytes(nextText);
    if (record.baseOffset + nextBytes.length > MAX_SERVER_LOG_BYTES) {
      record.truncated = true;
      return false;
    }
    if (nextBytes.length > MAX_LOCAL_BUFFER_BYTES) {
      // Keep the already-uploaded offset aligned; drop only oldest unconfirmed bytes if buffer overflows.
      const excess = nextBytes.length - MAX_LOCAL_BUFFER_BYTES;
      const keepStart = Math.max(record.uploadedOffset - record.baseOffset, 0);
      if (keepStart >= excess) {
        const sliced = nextBytes.subarray(keepStart);
        record.baseOffset += keepStart;
        record.text = decoder.decode(sliced);
        return true;
      }
      record.truncated = true;
      return false;
    }
    record.text = nextText;
    return true;
  }

  async function checkPolicy(auth, live) {
    const ctrl = new AbortController();
    inFlight = ctrl;
    let reply;
    try {
      reply = await auth.send(null, ctrl.signal, live);
    } catch {
      reply = null;
    } finally {
      if (inFlight === ctrl) inFlight = undefined;
    }
    if (!live()) return false;
    if (reply?.status === 401 || reply?.status === 403) {
      await discard();
      return false;
    }
    if (reply?.status === 200 && reply.body && typeof reply.body.enabled === 'boolean') {
      if (!reply.body.enabled) {
        await discard();
        return false;
      }
      return true;
    }
    return null; // transient network error
  }

  async function flushLocked(live, finalizing = false) {
    const auth = await authority({ forRunLog: true });
    if (!live()) return;
    if (!auth?.binding || typeof auth.sendRunLog !== 'function') {
      await discard();
      return;
    }
    let record = await loadRecord();
    if (!live() || !record) {
      await syncAlarm(false);
      return;
    }
    if (record.binding !== auth.binding) {
      await discard();
      return;
    }
    const bufBytes = utf8Bytes(record.text);
    const totalOffset = record.baseOffset + bufBytes.length;
    const pendingBytes = totalOffset - record.uploadedOffset;
    if (pendingBytes <= 0 && !finalizing) {
      await syncAlarm(false);
      return;
    }
    if (!online()) {
      await syncAlarm(true);
      return;
    }
    if (!finalizing && record.retry) {
      const wait = retryDelay(record.retry.step) - Math.max(0, now() - record.retry.at);
      if (wait > 0) {
        later(wait);
        await syncAlarm(true);
        return;
      }
    }

    const allowed = await checkPolicy(auth, live);
    if (!live()) return;
    if (allowed === false) return;
    if (allowed === null) {
      record.retry = { step: Math.min((record.retry?.step ?? -1) + 1, MAX_RETRY_STEP), at: now() };
      await saveRecord(record);
      later(retryDelay(record.retry.step));
      await syncAlarm(true);
      return;
    }

    // Drain pending UTF-8 bytes in bounded chunks (default 32 KiB per request).
    let chunksSent = 0;
    const maxChunksPerPass = finalizing ? 16 : 4;
    while (live() && chunksSent < maxChunksPerPass) {
      const bytes = utf8Bytes(record.text);
      const localStart = record.uploadedOffset - record.baseOffset;
      if (localStart < 0 || localStart > bytes.length) {
        record = createFreshRecord(auth.binding, now());
        await saveRecord(record);
        return;
      }
      const remaining = bytes.length - localStart;
      if (remaining === 0 && !finalizing) break;

      let chunkText = '';
      let nextLocal = localStart;
      if (remaining > 0) {
        const sliced = sliceUtf8Chunk(bytes, localStart, chunkBytes);
        chunkText = decoder.decode(sliced.chunkBytes);
        nextLocal = sliced.nextOffset;
      }
      const isLastChunk = finalizing && nextLocal >= bytes.length;
      if (chunkText.length === 0 && (record.uploadedOffset === 0 || !isLastChunk)) break;

      const packet = {
        version: String(version || '0.0.0'),
        device_id: auth.deviceId,
        launch_id: record.launchId,
        started_at: record.startedAt,
        offset: record.uploadedOffset,
        chunk_index: record.chunkIndex,
        in_progress: !isLastChunk,
        truncated: record.truncated,
        text: chunkText
      };

      const ctrl = new AbortController();
      inFlight = ctrl;
      let reply;
      try {
        reply = await auth.sendRunLog(packet, ctrl.signal, live);
      } catch {
        reply = null;
      } finally {
        if (inFlight === ctrl) inFlight = undefined;
      }
      if (!live()) return;

      if (reply?.status === 204) {
        const deltaBytes = nextLocal - localStart;
        record.uploadedOffset += deltaBytes;
        record.chunkIndex += 1;
        record.retry = null;
        // Trim committed prefix from local storage so storage stays small.
        if (nextLocal > 0) {
          record.text = decoder.decode(bytes.subarray(nextLocal));
          record.baseOffset += nextLocal;
        }
        chunksSent += 1;
        if (isLastChunk) {
          await discard();
          return;
        }
        await saveRecord(record);
        if (record.text.length === 0) break;
        continue;
      }

      if (reply?.status === 409) {
        const expected = reply.body?.code === 'run_log_offset_mismatch' && Number.isSafeInteger(reply.body.expected_offset)
          ? reply.body.expected_offset
          : -1;
        if (expected >= record.baseOffset && expected <= record.baseOffset + bytes.length) {
          record.uploadedOffset = expected;
          record.retry = null;
          await saveRecord(record);
          chunksSent += 1;
          continue;
        }
        // Unrecoverable divergence or already finalized row: rotate launch ID and keep unsent text.
        const unsent = decoder.decode(bytes.subarray(localStart));
        record = createFreshRecord(auth.binding, now());
        const rotatedLine = formatRedactedLine('diagnostics.realigned', { detail: 'launch-rotated' }, now());
        if (rotatedLine) appendLineToRecord(record, rotatedLine);
        if (unsent) appendLineToRecord(record, unsent);
        await saveRecord(record);
        chunksSent += 1;
        continue;
      }

      if (reply?.status === 401 || reply?.status === 403 || reply?.status === 400 || reply?.status === 404) {
        await discard();
        return;
      }

      // Transient network error / 5xx / 429: retain unsent bytes and schedule backoff retry.
      const firstRetryOfWave = !record.retry;
      record.retry = { step: Math.min((record.retry?.step ?? -1) + 1, MAX_RETRY_STEP), at: now() };
      if (firstRetryOfWave) {
        const retryLine = formatRedactedLine('diagnostics.retry', { count: record.retry.step + 1 }, now());
        if (retryLine) appendLineToRecord(record, retryLine);
      }
      await saveRecord(record);
      later(retryDelay(record.retry.step));
      await syncAlarm(true);
      return;
    }

    const stillPending = utf8Bytes(record.text).length > (record.uploadedOffset - record.baseOffset);
    if (stillPending) {
      later(500);
      await syncAlarm(true);
    } else {
      await syncAlarm(false);
    }
  }

  function recordEvent(event, extra) {
    if (!ALLOWED_EVENTS.has(event)) return Promise.resolve();
    const eventNow = now();
    return ordered(async live => {
      const auth = await authority({ forRunLog: true });
      if (!live()) return;
      if (!auth?.binding || typeof auth.sendRunLog !== 'function') {
        await discard();
        return;
      }
      const line = formatRedactedLine(event, extra, eventNow, {
        stackAllowed: auth.stackDiagnosticsAllowed === true
      });
      if (!line) return;
      let record = await loadRecord();
      if (!live()) return;
      if (!record || record.binding !== auth.binding) {
        record = createFreshRecord(auth.binding, eventNow);
      }
      appendLineToRecord(record, line);
      await saveRecord(record);
      const pendingBytes = utf8Bytes(record.text).length - (record.uploadedOffset - record.baseOffset);
      if (pendingBytes >= 4096) {
        await flushLocked(live, false);
      } else {
        later(1500);
        await syncAlarm(true);
      }
    });
  }

  function flush(finalizing = false) {
    return ordered(live => flushLocked(live, finalizing));
  }

  function reset() {
    epoch += 1;
    stopTimer();
    inFlight?.abort();
    inFlight = undefined;
    return ordered(async () => {
      await discard();
    });
  }

  return { recordEvent, flush, reset };
}

export function registerExtensionRunLog(chrome, authority) {
  const manifestVersion = chrome.runtime.getManifest?.().version || '0.0.0';
  const alarms = chrome.alarms;
  const runLog = createExtensionRunLog({
    storage: chrome.storage.local,
    version: manifestVersion,
    authority,
    alarm: alarms?.onAlarm ? {
      ensure: async () => {
        if (!await alarms.get(RUN_LOG_ALARM)) await alarms.create(RUN_LOG_ALARM, { periodInMinutes: 1 });
      },
      clear: () => alarms.clear(RUN_LOG_ALARM)
    } : undefined
  });

  if (alarms?.onAlarm) {
    alarms.onAlarm.addListener(alarm => {
      if (alarm.name === RUN_LOG_ALARM) void runLog.flush();
    });
  }

  chrome.runtime.onMessage.addListener((message, sender, sendResponse) => {
    if (message?.kind !== RUN_LOG_KIND || sender.id !== chrome.runtime.id) return false;
    if (typeof message.event !== 'string') return false;
    void runLog.recordEvent(message.event, message.extra).then(() => sendResponse({ ok: true }), () => sendResponse({ ok: false }));
    return true;
  });

  chrome.storage.onChanged.addListener((changes, area) => {
    if (area !== 'local') return;
    if (AGREEMENT_CONFIG_KEYS.some(key => Object.hasOwn(changes, key))
      || Object.hasOwn(changes, DIAGNOSTICS_WITHDRAWAL_FENCE)) {
      void runLog.reset();
    } else if (Object.hasOwn(changes, AGREEMENT_VIEW_KEY)) {
      void runLog.recordEvent('agreement.changed').then(() => runLog.flush());
    }
  });

  if (typeof globalThis.addEventListener === 'function') {
    globalThis.addEventListener('online', () => {
      void runLog.recordEvent('network.online').then(() => runLog.flush());
    });
    globalThis.addEventListener('offline', () => {
      void runLog.recordEvent('network.offline');
    });
  }

  void runLog.recordEvent('worker.started').then(() => runLog.flush());
  return runLog;
}
