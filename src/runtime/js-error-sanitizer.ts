// 仅提取白名单 JS 错误类型与本客户端自身脚本的脱敏调用帧（脚本名、函数名、行号、列号）。
// 严格剥离域名、路径、查询串、锚点、第三方/网页脚本帧以及原始错误消息文本。

export const ALLOWED_JS_ERROR_TYPES = new Set([
  'Error',
  'TypeError',
  'ReferenceError',
  'SyntaxError',
  'RangeError',
  'URIError',
  'EvalError',
  'AggregateError',
  'DOMException',
  'AbortError',
  'NetworkError',
  'SecurityError',
  'QuotaExceededError',
  'DataCloneError',
  'TimeoutError',
  'NotAllowedError',
  'InvalidStateError',
  'UnknownError'
]);

export const EXTENSION_OWN_SCRIPTS = new Set([
  'chaoxing-plus.js',
  'extension-entry.js',
  'extension-worker.js',
  'extension-agreement-content.js'
]);

export const WINDOWS_EXAM_OWN_SCRIPTS = new Set([
  'chaoxing-plus.windows.js',
  'windows-bootstrap.js',
  'trampoline.js'
]);

const SAFE_FN_RE = /^[A-Za-z0-9_.$]{1,40}$/;
const MAX_STACK_FRAMES = 6;
const MAX_STACK_CHARS = 280;

export function sanitizeJsErrorType(error: unknown): string {
  if (!error || typeof error !== 'object') return '';
  const name = typeof (error as { name?: unknown }).name === 'string'
    ? (error as { name: string }).name.trim()
    : '';
  if (ALLOWED_JS_ERROR_TYPES.has(name)) return name;
  return name ? 'UnknownError' : '';
}

function matchOwnScript(
  rawSource: string,
  allowedScripts: ReadonlySet<string>,
  allowedOriginPrefix?: string
): string {
  const source = String(rawSource || '').trim();
  if (!source) return '';
  if (allowedOriginPrefix) {
    if (!source.startsWith(allowedOriginPrefix)) return '';
    const rest = source.slice(allowedOriginPrefix.length);
    if (rest.includes('?') || rest.includes('#') || rest.includes('/') || rest.includes('\\')) return '';
    return allowedScripts.has(rest) ? rest : '';
  }
  // 无扩展前缀时（Windows 考试模式通过 //# sourceURL= 标记）：只认精确基名，拒绝任何 URL/路径。
  if (source.includes(':') || source.includes('/') || source.includes('\\') || source.includes('?') || source.includes('#')) {
    return '';
  }
  return allowedScripts.has(source) ? source : '';
}

function parseFrameLocation(
  location: string,
  allowedScripts: ReadonlySet<string>,
  allowedOriginPrefix?: string
): { script: string; line: number; col: number } | null {
  const match = /^(.*):(\d{1,6}):(\d{1,6})$/.exec(location.trim());
  if (!match) return null;
  const script = matchOwnScript(match[1], allowedScripts, allowedOriginPrefix);
  if (!script) return null;
  const line = Number(match[2]);
  const col = Number(match[3]);
  if (!Number.isSafeInteger(line) || line < 0 || line > 999_999) return null;
  if (!Number.isSafeInteger(col) || col < 0 || col > 999_999) return null;
  return { script, line, col };
}

export function sanitizeOwnScriptStack(
  error: unknown,
  options: {
    allowedScripts: ReadonlySet<string>;
    allowedOriginPrefix?: string;
    fallbackFilename?: string;
    fallbackLine?: number;
    fallbackCol?: number;
  }
): string {
  const frames: string[] = [];
  const rawStack = error && typeof error === 'object' && typeof (error as { stack?: unknown }).stack === 'string'
    ? (error as { stack: string }).stack
    : '';
  if (rawStack) {
    const lines = rawStack.split(/\r?\n/);
    for (const rawLine of lines) {
      if (frames.length >= MAX_STACK_FRAMES) break;
      const line = rawLine.trim();
      if (!line.startsWith('at ')) continue;
      const body = line.slice(3).trim();
      let fnName = '';
      let locPart = body;
      const openIdx = body.lastIndexOf(' (');
      if (openIdx >= 0 && body.endsWith(')')) {
        const candidateFn = body.slice(0, openIdx).replace(/^async\s+/, '').trim();
        if (SAFE_FN_RE.test(candidateFn)) fnName = candidateFn;
        locPart = body.slice(openIdx + 2, -1);
      }
      const parsed = parseFrameLocation(locPart, options.allowedScripts, options.allowedOriginPrefix);
      if (!parsed) continue;
      const formatted = fnName
        ? `${fnName}@${parsed.script}:${parsed.line}:${parsed.col}`
        : `${parsed.script}:${parsed.line}:${parsed.col}`;
      const nextLen = (frames.length ? frames.join(' <- ').length + 4 : 0) + formatted.length;
      if (nextLen > MAX_STACK_CHARS) break;
      frames.push(formatted);
    }
  }
  if (frames.length === 0 && options.fallbackFilename) {
    const script = matchOwnScript(options.fallbackFilename, options.allowedScripts, options.allowedOriginPrefix);
    const line = Number(options.fallbackLine);
    const col = Number(options.fallbackCol);
    if (script && Number.isSafeInteger(line) && line >= 0 && line <= 999_999
      && Number.isSafeInteger(col) && col >= 0 && col <= 999_999) {
      frames.push(`${script}:${line}:${col}`);
    }
  }
  return frames.join(' <- ');
}
