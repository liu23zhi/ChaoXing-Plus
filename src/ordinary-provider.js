// This file runs in the native extension's isolated content world and worker.
// Both must bind requests and the encrypted cache to the same service.
globalThis.__CXPLUS_ORDINARY_BASE__ = raw => {
  if (typeof raw !== 'string' || raw.length >= 1024 || /[\s\x00-\x1f\x7f\\@?#]/.test(raw)) return '';
  // Check the literal address before URL can turn aliases such as 127.1,
  // 2130706433 or a percent-encoded hostname into the IPv4 loopback.
  const local = /^http:\/\/127\.0\.0\.1(?::[1-9][0-9]{0,4})?(?:\/(?:api|adapter-service))?\/*$/i.test(raw);
  if (!local && (!/^https:\/\/[^/]/i.test(raw) || /^https:\/\/[^/]*:(?:\/|$)/i.test(raw))) return '';
  try {
    const url = new URL(raw);
    if (!url.hostname || url.port === '0' || url.username || url.password || url.search || url.hash) return '';
    if (local) return url.origin;
    return url.origin + url.pathname.replace(/\/+$/, '').replace(/\/(?:api|adapter-service)$/, '');
  } catch { return ''; }
};
