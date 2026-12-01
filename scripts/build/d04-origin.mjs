// A build-time trust setting, never inferred from an editable provider URL.
export function extensionStatusOrigin(value, ordinaryNative) {
  if (ordinaryNative || value === undefined || value === '') return '';
  try {
    const url = new URL(value);
    if (url.protocol === 'https:' && url.origin === value && !url.hostname.includes('*')) return value;
  } catch { /* produce the same configuration error for every invalid origin */ }
  throw new Error('D04_PROVIDER_ORIGIN must be one exact canonical HTTPS origin (no path or trailing slash)');
}
