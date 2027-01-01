import { isBrowserExamAnsweringPath, isBrowserExamPreviewPath } from '../extension-exam-preview.js';
import {
  EXTENSION_OWN_SCRIPTS,
  WINDOWS_EXAM_OWN_SCRIPTS,
  sanitizeJsErrorType,
  sanitizeOwnScriptStack
} from './js-error-sanitizer.js';

type BrowserExamEvent =
  | { event: 'runtime-waiting' }
  | { event: 'runtime-ready'; durationMs?: number }
  | { event: 'runtime-skipped'; reason: 'extension-runtime-unavailable' | 'bootstrap-unavailable' | 'bootstrap-declined' }
  | { event: 'runtime-error'; stage: 'bootstrap' | 'initialize'; error?: unknown }
  | { event: 'entry-skipped'; reason: 'unsupported-browser-mode' | 'unsupported-preview-path' | 'agreement-required' | 'auto-answer-disabled' | 'no-questions'; entry: 'answering' | 'preview' }
  | { event: 'countdown-paused' | 'countdown-started' | 'countdown-inherited' | 'preview-requested' }
  | { event: 'countdown-ended'; accepted: boolean }
  | { event: 'answer-started'; strategy: 'preview' | 'stepwise' };

export type SearchDiagnosticReason =
  | 'none'
  | 'no-key'
  | 'missing-baseurl'
  | 'invalid-baseurl'
  | 'timeout'
  | 'network'
  | 'unauthorized'
  | 'quota'
  | 'balance'
  | 'ai-unavailable'
  | 'invalid-input'
  | 'unsafe'
  | 'no-answer'
  | 'http-error'
  | 'parse-error'
  | 'upstream-error'
  | 'other';

export type PageRuntimeStage =
  | 'bundle-start'
  | 'bundle-ready'
  | 'bundle-failed'
  | 'panel-mounted'
  | 'panel-toggled'
  | 'window-error'
  | 'unhandled-rejection';

interface WinHostBridge {
  send?: (kind: string, detail: Record<string, unknown>) => void;
  getConfig?: () => Record<string, unknown> | undefined;
  isDebugMode?: () => boolean;
}

interface ExtensionRuntimeGlobals {
  __CXPLUS_ORDINARY_HOST__?: boolean;
  __CX_WIN_DEBUG_MODE__?: boolean;
  __CX_WIN_HOST__?: WinHostBridge;
  chrome?: {
    runtime?: {
      id?: string;
      getURL?: (path: string) => string;
      sendMessage?: (msg: unknown) => Promise<unknown> | void;
    };
  };
}

export function isWinHostDebugMode(): boolean {
  try {
    const g = globalThis as ExtensionRuntimeGlobals;
    if (g.__CX_WIN_DEBUG_MODE__ === true) return true;
    if (typeof g.__CX_WIN_HOST__?.isDebugMode === 'function' && g.__CX_WIN_HOST__.isDebugMode() === true) {
      return true;
    }
    const cfg = g.__CX_WIN_HOST__?.getConfig?.();
    if (cfg && cfg['script.ui.debugMode'] === true) return true;
  } catch {
    // ignore
  }
  return false;
}

function sendExtensionRunLog(
  event: string,
  extra?: { detail?: string; duration_ms?: number; count?: number; error_type?: string; stack?: string }
): void {
  try {
    const ext = globalThis as ExtensionRuntimeGlobals;
    if (!ext.__CXPLUS_ORDINARY_HOST__ && ext.chrome?.runtime?.id && typeof ext.chrome.runtime.sendMessage === 'function') {
      void Promise.resolve(ext.chrome.runtime.sendMessage({
        kind: 'chaoxing-plus:extension-run-log',
        event,
        extra
      })).catch(() => {});
    }
  } catch {
    // ignore runtime messaging failures
  }
}

function sendWinHostEvent(kind: string, detail: Record<string, unknown>): boolean {
  try {
    const host = (globalThis as ExtensionRuntimeGlobals).__CX_WIN_HOST__;
    if (host && typeof host.send === 'function') {
      host.send(kind, detail);
      return true;
    }
  } catch {
    // ignore host bridge failures
  }
  return false;
}

function sanitizePositiveInt(value: unknown, max: number): number | undefined {
  if (typeof value !== 'number' || !Number.isFinite(value)) return undefined;
  const rounded = Math.round(value);
  if (rounded < 0 || rounded > max) return undefined;
  return rounded;
}

function classifyExamPage(path: string) {
  if (isBrowserExamAnsweringPath(path)) return 'answering';
  if (isBrowserExamPreviewPath(path)) return 'preview';
  if (/(?:^|\/)(?:exam-ans|examcode)(?:\/|$)|^\/(?:mooc-ans\/|mooc2\/)?exam(?:\/|$)/i.test(path)) return 'other';
  return undefined;
}

/**
 * 将搜题或 AI 兜底返回中的错误对象/文本归一为固定脱敏枚举，绝不透传题目、答案、URL 或密钥。
 */
export function classifySearchFailureReason(searchInfos: ReadonlyArray<{ error?: unknown; response?: unknown }>): SearchDiagnosticReason {
  for (const info of searchInfos) {
    const resp = (info?.response && typeof info.response === 'object') ? (info.response as Record<string, unknown>) : undefined;
    const errObj = (resp?.error && typeof resp.error === 'object') ? (resp.error as Record<string, unknown>) : undefined;
    const code = String(errObj?.code ?? resp?.code ?? '').trim().toUpperCase();
    if (code === 'INSUFFICIENT_BALANCE') return 'balance';
    if (code === 'ACCESS_TOKEN_QUOTA_EXCEEDED') return 'quota';
    if (code === 'AI_UNAVAILABLE') return 'ai-unavailable';
    if (code === 'UNAUTHORIZED' || code === 'INVALID_TOKEN' || code === 'FORBIDDEN') return 'unauthorized';
    if (code === 'INVALID_INPUT' || code === 'BAD_REQUEST') return 'invalid-input';
    if (code === 'UNSAFE_QUESTION' || code === 'UNSAFE') return 'unsafe';
    if (code === 'UPSTREAM_ERROR') return 'upstream-error';

    const rawText = [
      typeof info?.error === 'string' ? info.error : '',
      typeof errObj?.message === 'string' ? errObj.message : '',
      typeof resp?.message === 'string' ? resp.message : ''
    ].join(' ');
    if (!rawText.trim()) continue;
    if (/余额不足/.test(rawText)) return 'balance';
    if (/额度已用尽|超额|quota/i.test(rawText)) return 'quota';
    if (/AI\s*兜底未配置|AI_UNAVAILABLE/i.test(rawText)) return 'ai-unavailable';
    if (/请先填写题库\s*key|缺少.*key|未配置.*密钥/i.test(rawText)) return 'no-key';
    if (/未配置题库.*地址|missing.*baseurl/i.test(rawText)) return 'missing-baseurl';
    if (/地址格式无效|invalid.*baseurl/i.test(rawText)) return 'invalid-baseurl';
    if (/超时|timeout|AbortError|aborted/i.test(rawText)) return 'timeout';
    if (/网络|Failed to fetch|NetworkError|ECONN|ERR_NETWORK/i.test(rawText)) return 'network';
    if (/401|403|未授权|鉴权|令牌.*无效|token/i.test(rawText)) return 'unauthorized';
    if (/JSON|解析失败|SyntaxError/i.test(rawText)) return 'parse-error';
    if (/HTTP\s*[45]\d\d|服务器内部错误|50[0234]/i.test(rawText)) return 'http-error';
    if (/不满足安全|unsafe/i.test(rawText)) return 'unsafe';
  }
  return 'other';
}

export function reportSearchDiagnostic(payload: {
  kind: 'search' | 'ai-fallback';
  status: 'ok' | 'empty' | 'error';
  reason?: SearchDiagnosticReason;
  durationMs?: number;
  count?: number;
  rawDetail?: string;
}): void {
  const durationMs = sanitizePositiveInt(payload.durationMs, 86_400_000);
  const count = sanitizePositiveInt(payload.count, 10_000) ?? 0;
  const reason: SearchDiagnosticReason = payload.reason ?? (payload.status === 'empty' ? 'no-answer' : 'none');
  const debugMode = isWinHostDebugMode();

  if (sendWinHostEvent('search-status', {
    kind: payload.kind,
    status: payload.status,
    reason,
    durationMs: durationMs ?? 0,
    count,
    ...(debugMode && typeof payload.rawDetail === 'string' && payload.rawDetail ? { rawDetail: payload.rawDetail } : {})
  })) {
    return;
  }

  const eventName = payload.kind === 'ai-fallback'
    ? (payload.status === 'ok' ? 'search.ai-ok' : (payload.status === 'empty' ? 'search.ai-empty' : 'search.ai-error'))
    : (payload.status === 'ok' ? 'search.ok' : (payload.status === 'empty' ? 'search.empty' : 'search.error'));

  sendExtensionRunLog(eventName, {
    detail: reason === 'none' ? undefined : reason,
    duration_ms: durationMs,
    count
  });
}

export function reportPageRuntimeDiagnostic(payload: {
  stage: PageRuntimeStage;
  reason?: string;
  durationMs?: number;
  error?: unknown;
}): void {
  const isTop = window === window.top;
  const durationMs = sanitizePositiveInt(payload.durationMs, 86_400_000);
  const debugMode = isWinHostDebugMode();
  const safeReason = debugMode
    ? (typeof payload.reason === 'string' ? payload.reason : '')
    : (typeof payload.reason === 'string' && /^[a-z0-9._-]{1,36}$/i.test(payload.reason) ? payload.reason : '');
  const rawError = payload.error;
  const rawErrObj = rawError && typeof rawError === 'object' ? (rawError as { name?: unknown; message?: unknown; stack?: unknown }) : undefined;
  const errorType = debugMode
    ? (rawError ? (typeof rawErrObj?.name === 'string' && rawErrObj.name ? rawErrObj.name : typeof rawError) : '')
    : (rawError ? sanitizeJsErrorType(rawError) : '');
  const rawMessage = debugMode && rawError
    ? (typeof rawErrObj?.message === 'string' && rawErrObj.message ? rawErrObj.message : String(rawError))
    : '';
  const winStack = debugMode
    ? (typeof rawErrObj?.stack === 'string' ? rawErrObj.stack : '')
    : (rawError ? sanitizeOwnScriptStack(rawError, { allowedScripts: WINDOWS_EXAM_OWN_SCRIPTS }) : '');

  if (sendWinHostEvent('page-runtime', {
    stage: payload.stage,
    reason: safeReason,
    top: isTop,
    durationMs: durationMs ?? -1,
    ...(errorType ? { errorType } : {}),
    ...(rawMessage ? { message: rawMessage } : {}),
    ...(winStack ? { stack: winStack } : {}),
    ...(debugMode && window.location?.href ? { href: window.location.href } : {})
  })) {
    return;
  }

  const extPrefix = (globalThis as ExtensionRuntimeGlobals).chrome?.runtime?.getURL?.('') || '';
  const extStack = payload.error && extPrefix
    ? sanitizeOwnScriptStack(payload.error, { allowedScripts: EXTENSION_OWN_SCRIPTS, allowedOriginPrefix: extPrefix })
    : '';
  if (payload.stage === 'window-error') {
    sendExtensionRunLog('page.error', {
      detail: isTop ? 'top' : 'iframe',
      ...(errorType ? { error_type: errorType } : {}),
      ...(extStack ? { stack: extStack } : {})
    });
  } else if (payload.stage === 'unhandled-rejection') {
    sendExtensionRunLog('page.unhandled-rejection', {
      detail: isTop ? 'top' : 'iframe',
      ...(errorType ? { error_type: errorType } : {}),
      ...(extStack ? { stack: extStack } : {})
    });
  }
}

export function reportBrowserExamDiagnostic(detail: BrowserExamEvent): void {
  const frame = window === window.top ? 'top' : 'iframe';
  switch (detail.event) {
    case 'runtime-waiting':
      sendExtensionRunLog('runtime.waiting', { detail: frame });
      break;
    case 'runtime-ready':
      sendExtensionRunLog('runtime.ready', { detail: frame, duration_ms: sanitizePositiveInt(detail.durationMs, 86_400_000) });
      break;
    case 'runtime-skipped':
      sendExtensionRunLog('runtime.skipped', { detail: detail.reason });
      break;
    case 'runtime-error': {
      const errorType = detail.error ? sanitizeJsErrorType(detail.error) : '';
      const extPrefix = (globalThis as ExtensionRuntimeGlobals).chrome?.runtime?.getURL?.('') || '';
      const extStack = detail.error && extPrefix
        ? sanitizeOwnScriptStack(detail.error, { allowedScripts: EXTENSION_OWN_SCRIPTS, allowedOriginPrefix: extPrefix })
        : '';
      sendExtensionRunLog('runtime.error', {
        detail: detail.stage,
        ...(errorType ? { error_type: errorType } : {}),
        ...(extStack ? { stack: extStack } : {})
      });
      break;
    }
    case 'entry-skipped':
      sendExtensionRunLog('exam.entry-skipped', { detail: detail.reason });
      break;
    case 'countdown-paused':
      sendExtensionRunLog('exam.countdown', { detail: 'paused' });
      break;
    case 'countdown-started':
      sendExtensionRunLog('exam.countdown', { detail: 'started' });
      break;
    case 'countdown-inherited':
      sendExtensionRunLog('exam.countdown', { detail: 'inherited' });
      break;
    case 'preview-requested':
      sendExtensionRunLog('exam.countdown', { detail: 'preview-requested' });
      break;
    case 'countdown-ended':
      sendExtensionRunLog('exam.countdown', { detail: detail.accepted ? 'accepted' : 'cancelled' });
      break;
    case 'answer-started':
      sendExtensionRunLog('exam.answer-started', { detail: detail.strategy });
      break;
  }

  const entry = classifyExamPage(location.pathname);
  if (!entry) return;
  const { error: _ignoredError, ...safeRecordFields } = detail as Record<string, unknown>;
  const record = {
    mode: 'browser-extension',
    frame,
    entry,
    ...safeRecordFields
  };
  const level = detail.event === 'runtime-error' || detail.event.endsWith('-skipped') ? 'warn' : 'info';
  console[level](`[chaoxing-plus][exam] ${JSON.stringify(record)}`);
}
