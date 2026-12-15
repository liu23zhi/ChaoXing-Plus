import {
  createTikuAdapterRequestError,
  hasTikuAdapterAnswer,
  isTikuAdapterBalanceBlocked,
  isTikuAdapterRequestUrl,
  markTikuAdapterBalanceBlocked,
  resolveTikuAdapterRequestIdentity,
  TikuAdapterRequestError
} from './tiku-adapter-error.js';
import {
  DEVICE_ID_HEADER, DEVICE_INSTANCE_HEADER, DEVICE_ADMISSION_REQUIRED_MESSAGE,
  isDeviceIdConflict,
  recoverDeviceIdAfterConflict,
  matchesOrdinaryDeviceProvider, tikuAdapterAdmittedDeviceHeaders, usesOrdinaryDeviceAdmission
} from '../../runtime/device-identity.js';
import { AgreementRequiredError, hasTikuAgreement, nativeProviderRequestOptions, usesBrowserAgreementGate } from '../../runtime/agreement-gate.js';
import { runtimeStore } from '../../runtime/store.js';

export async function request<T extends 'json' | 'text'>(
  url: string,
  opts: {
    type?: 'fetch' | 'GM_xmlhttpRequest';
    method?: 'get' | 'post' | 'head';
    responseType?: T;
    headers?: Record<string, string>;
    data?: Record<string, any>;
    timeoutMs?: number;
    signal?: AbortSignal;
    /** Local permission check for extension resources outside the configured provider. */
    authorize?: () => Promise<boolean>;
    retry?: {
      maxAttempts?: number;
      delayMs?: number;
    };
  }
): Promise<T extends 'json' ? any : string> {
  const { responseType = 'json' as T, method = 'get', headers = {}, data = {} } = opts || {};
  const upperMethod = method.toUpperCase();
  const isBodyMethod = upperMethod === 'POST';
  const contentType = headers['Content-Type'] || headers['content-type'] || 'application/json';
  const body = isBodyMethod
    ? contentType === 'application/x-www-form-urlencoded'
      ? new URLSearchParams(data).toString()
      : JSON.stringify(data)
    : undefined;

  const idempotencyKey = Object.entries(headers).find(([name]) => name.toLowerCase() === 'idempotency-key')?.[1];
  const canReplay = upperMethod === 'GET' || upperMethod === 'HEAD' || Boolean(String(idempotencyKey ?? '').trim());
  const maxAttempts = canReplay ? Math.max(1, Math.floor(opts?.retry?.maxAttempts ?? 1)) : 1;
  const delayMs = Math.max(0, Math.floor(opts?.retry?.delayMs ?? 500));
  const deadlineAt = Date.now() + (opts?.timeoutMs && opts.timeoutMs > 0 ? opts.timeoutMs : 60000);
  let lastError: unknown;

  // 141 §6.3 / §4.2: a structured conflict permits exactly one dedicated replay
  // (even for POST), separate from the ordinary transport allowance.
  // Keep this declaration above the balance guard; the bundle check matches that guard followed by the loop.
  let conflictReplay: { deviceId: string; error: TikuAdapterRequestError } | undefined;

  const ordinary = usesOrdinaryDeviceAdmission();
  const candidateIdentity = isTikuAdapterRequestUrl(url) ? resolveTikuAdapterRequestIdentity(url, headers) : undefined;
  const tikuIdentity = candidateIdentity && (!ordinary || matchesOrdinaryDeviceProvider(candidateIdentity.baseurl))
    ? candidateIdentity : undefined;
  const isTikuAdapterRequest = Boolean(tikuIdentity);
  const providerRevision = ordinary && isTikuAdapterRequest ? runtimeStore.getProviderConfigRevision() : undefined;
  const currentProvider = () => !ordinary || !isTikuAdapterRequest || providerRevision === runtimeStore.getProviderConfigRevision();
  const callerIdentity = Object.keys(headers).some(name => {
    const header = name.toLowerCase();
    return header === 'x-script-identity' || header === 'x-device-id';
  });
  if (tikuIdentity && isTikuAdapterBalanceBlocked(tikuIdentity.baseurl, tikuIdentity.key)) {
    throw new TikuAdapterRequestError('INSUFFICIENT_BALANCE');
  }

  for (let attempt = 1; attempt <= maxAttempts; attempt++) {
    if (opts?.signal?.aborted) throw opts.signal.reason || new DOMException('request aborted', 'AbortError');
    const remainingMs = deadlineAt - Date.now();
    if (remainingMs <= 0) throw conflictReplay?.error ?? new Error('request timeout');
    const controller = new AbortController();
    let attemptTimedOut = false;
    let observedConflict: TikuAdapterRequestError | undefined;
    const attemptTimeoutMs = Number.isFinite(remainingMs)
      ? Math.max(1, Math.min(30000, Math.floor(remainingMs / (conflictReplay ? 1 : maxAttempts - attempt + 1))))
      : undefined;
    const onAbort = () => controller.abort(opts.signal?.reason);
    opts?.signal?.addEventListener('abort', onAbort, { once: true });
    const timeout = attemptTimeoutMs === undefined ? undefined : setTimeout(() => {
      attemptTimedOut = true;
      controller.abort();
    }, attemptTimeoutMs);

    try {
      // Never start a protected ordinary request with an unconfirmed ID.
      const mayDispatch = () => currentProvider() && !controller.signal.aborted && Date.now() < deadlineAt;
      const admissionHeaders = () => tikuAdapterAdmittedDeviceHeaders(tikuIdentity ?? { baseurl: '', key: '' }, { mayDispatch });
      // The replay's admission and live consent are still preparation for the
      // original conflict, not a new transport attempt.
      observedConflict = conflictReplay?.error;
      const scopedHeaders = !isTikuAdapterRequest ? {} : conflictReplay
        ? await beforeConflictDeadline(deadlineAt, opts?.signal, admissionHeaders)
        : await admissionHeaders();
      if (!scopedHeaders) throw observedConflict ?? new Error(DEVICE_ADMISSION_REQUIRED_MESSAGE);
      if (isTikuAdapterRequest && ordinary && Object.entries(headers).some(([name, value]) => {
        switch (name.toLowerCase()) {
          case 'x-script-identity': return true;
          case 'x-device-id': return value !== scopedHeaders[DEVICE_ID_HEADER];
          case 'x-device-instance': return value !== scopedHeaders[DEVICE_INSTANCE_HEADER];
          default: return false;
        }
      })) {
        throw new Error(DEVICE_ADMISSION_REQUIRED_MESSAGE);
      }
      const attemptHeaders = isTikuAdapterRequest ? { ...scopedHeaders, ...headers } : headers;
      if (controller.signal.aborted) throw controller.signal.reason;
      if (conflictReplay) {
        if (attemptHeaders[DEVICE_ID_HEADER] !== conflictReplay.deviceId
          || (ordinary && (!tikuIdentity || !mayDispatch()
            || !(await beforeConflictDeadline(deadlineAt, opts?.signal,
              () => hasTikuAgreement(tikuIdentity.baseurl, tikuIdentity.key, mayDispatch)))))) throw conflictReplay.error;
        if (!mayDispatch()) throw conflictReplay.error;
      } else if (tikuIdentity && usesBrowserAgreementGate()) {
        // The device receipt also survives a withdrawal. It cannot authorize
        // an initial request or a transport retry by itself.
        if (!await hasTikuAgreement(tikuIdentity.baseurl, tikuIdentity.key, mayDispatch)) throw new AgreementRequiredError();
        if (!mayDispatch()) throw controller.signal.reason ?? new Error('request timeout');
      }
      if (opts.authorize) {
        if (!await opts.authorize()) throw new AgreementRequiredError();
        if (!mayDispatch()) throw controller.signal.reason ?? new Error('request timeout');
      }
      // Consent and admission are asynchronous. A reply for the prior source
      // cannot authorize dispatch after the browser has hydrated new settings.
      if (!currentProvider()) throw conflictReplay?.error ?? new Error(DEVICE_ADMISSION_REQUIRED_MESSAGE);
      observedConflict = undefined; // Preserve the outcome of the actual replay once it dispatches.
      const response = await fetch(url, {
        ...(isTikuAdapterRequest ? nativeProviderRequestOptions() : {}),
        method: upperMethod,
        headers: Object.keys(attemptHeaders).length ? attemptHeaders : undefined,
        body,
        signal: controller.signal
      });

      if (!response.ok) {
        const text = await response.text();
        if (isTikuAdapterRequest) {
          let payload: unknown = text;
          try { payload = JSON.parse(text); } catch { /* legacy servers may return plain text */ }
          const error = createTikuAdapterRequestError(payload, response.status) as TikuAdapterRequestError & { retryAfterMs?: number };
          error.retryAfterMs = readRetryAfterMs(response.headers.get('Retry-After'));
          if (isDeviceIdConflict(response.status, payload)) {
            observedConflict = error;
            // The structured response was received in full. Local persistence and consent
            // are bounded by the whole request, not the completed fetch's transport slice.
            clearTimeout(timeout);
            opts?.signal?.removeEventListener('abort', onAbort);
            if (!conflictReplay && !callerIdentity) {
              const signal = opts?.signal;
              const deviceId = await beforeConflictDeadline(deadlineAt, signal,
                () => recoverDeviceIdAfterConflict(attemptHeaders[DEVICE_ID_HEADER], tikuIdentity,
                  () => currentProvider() && !signal?.aborted && Date.now() < deadlineAt));
              if (deviceId && Date.now() < deadlineAt) {
                conflictReplay = { deviceId, error };
                attempt--;
                continue;
              }
            }
            throw error;
          }
          if (error.code === 'INSUFFICIENT_BALANCE' && tikuIdentity) {
            markTikuAdapterBalanceBlocked(tikuIdentity.baseurl, tikuIdentity.key);
          }
          throw error;
        }

        const error = new Error(text || `HTTP ${response.status}`) as Error & { status?: number; retryAfterMs?: number };
        error.status = response.status;
        error.retryAfterMs = readRetryAfterMs(response.headers.get('Retry-After'));
        throw error;
      }

      if (responseType === 'text') {
        return (await response.text()) as T extends 'json' ? any : string;
      }

      const responseData = await response.json();
      if (isTikuAdapterRequest && responseData?.error && !hasTikuAdapterAnswer(responseData)) {
        const error = createTikuAdapterRequestError(responseData);
        if (error.code === 'INSUFFICIENT_BALANCE' && tikuIdentity) {
          markTikuAdapterBalanceBlocked(tikuIdentity.baseurl, tikuIdentity.key);
        }
        throw error;
      }
      return responseData as T extends 'json' ? any : string;
    } catch (err) {
      if (opts?.signal?.aborted) throw opts.signal.reason || new DOMException('request aborted', 'AbortError');
      if (observedConflict) throw observedConflict;
      lastError = attemptTimedOut ? new Error('request timeout') : err;
      if (conflictReplay || attempt >= maxAttempts || !isRetryableRequestError(lastError)) {
        throw lastError;
      }
      const errorWithStatus = lastError as { status?: number; retryAfterMs?: number };
      const backoffMs = errorWithStatus.status === 429 && errorWithStatus.retryAfterMs !== undefined
        ? errorWithStatus.retryAfterMs
        : Math.round(delayMs * (2 ** (attempt - 1)) * (1 + Math.random() * 0.25));
      if (deadlineAt - Date.now() <= backoffMs) throw lastError;
      await waitRequestRetryDelay(backoffMs, opts?.signal);
    } finally {
      if (timeout !== undefined) {
        clearTimeout(timeout);
      }
      opts?.signal?.removeEventListener('abort', onAbort);
    }
  }

  throw lastError instanceof Error ? lastError : new Error(String(lastError ?? 'request failed'));
}

// Return no confirmation if a local stage fails or runs out of budget. The caller
// preserves the known 409; a caller-supplied abort remains cancellation, never a replay.
function beforeConflictDeadline<T>(deadlineAt: number, signal: AbortSignal | undefined, work: () => Promise<T>): Promise<T | undefined> {
  if (signal?.aborted) return Promise.reject(signal.reason || new DOMException('request aborted', 'AbortError'));
  const remaining = deadlineAt - Date.now();
  if (remaining <= 0) return Promise.resolve(undefined);
  return new Promise((resolve, reject) => {
    let settled = false;
    const finish = (complete: () => void) => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      signal?.removeEventListener('abort', onAbort);
      complete();
    };
    const onAbort = () => finish(() => reject(signal?.reason || new DOMException('request aborted', 'AbortError')));
    const timer = Number.isFinite(remaining) ? setTimeout(() => finish(() => resolve(undefined)), remaining) : undefined;
    signal?.addEventListener('abort', onAbort, { once: true });
    Promise.resolve()
      .then(() => !settled && Date.now() < deadlineAt ? work() : undefined)
      .then(value => finish(() => resolve(Date.now() < deadlineAt ? value : undefined)),
        () => finish(() => resolve(undefined)));
  });
}

function isRetryableStatus(status: number) {
  return status === 408 || status === 425 || status === 429 || status >= 500 && status <= 599;
}

function isRetryableRequestError(err: unknown) {
  if (err instanceof TikuAdapterRequestError && err.code === 'INSUFFICIENT_BALANCE') return false;
  if (err && typeof err === 'object' && typeof (err as { status?: unknown }).status === 'number') {
    return isRetryableStatus((err as { status: number }).status);
  }
  if (err instanceof DOMException && err.name === 'AbortError') {
    return true;
  }
  if (!(err instanceof Error)) {
    return false;
  }
  return /network|fetch|timeout|abort|connection|socket|ECONNRESET|ETIMEDOUT|EAI_AGAIN/i.test(err.message);
}

function readRetryAfterMs(value: string | null): number | undefined {
  if (value === null) return undefined;
  const seconds = Number(value);
  if (Number.isFinite(seconds) && seconds >= 0) return seconds * 1000;
  const dateMs = Date.parse(value);
  return Number.isFinite(dateMs) ? Math.max(0, dateMs - Date.now()) : undefined;
}

async function waitRequestRetryDelay(waitMs: number, signal?: AbortSignal) {
  if (waitMs <= 0) return;
  await new Promise<void>((resolve, reject) => {
    const timeout = setTimeout(() => {
      signal?.removeEventListener('abort', onAbort);
      resolve();
    }, waitMs);
    const onAbort = () => {
      clearTimeout(timeout);
      reject(signal?.reason || new DOMException('request aborted', 'AbortError'));
    };
    signal?.addEventListener('abort', onAbort, { once: true });
  });
}
