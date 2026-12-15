// Shared by the isolated content script, provider worker and Windows bundle.
// Match the supplied text before URL can canonicalize shorthand, octal,
// integer or percent-encoded hosts into a local IPv4 address.
(() => {
  const transport = raw => {
    if (typeof raw !== 'string' || /[\s\x00-\x1f\x7f\\#]/.test(raw)) return '';
    try {
      const url = new URL(raw);
      if (!url.hostname || url.port === '0' || url.username || url.password) return '';
      if (url.protocol === 'https:') return /^https:\/\/[^/]/i.test(raw) ? 'https' : '';
      const host = /^http:\/\/(\d+\.\d+\.\d+\.\d+)(?::[1-9]\d{0,4})?(?:\/|\?|$)/i.exec(raw)?.[1];
      if (!host || host !== url.hostname) return '';
      if (host === '127.0.0.1') return 'loopback';
      return /^(?:10\.|172\.(?:1[6-9]|2\d|3[01])\.|192\.168\.)/.test(host) ? 'lan' : '';
    } catch { return ''; }
  };
  globalThis.__CXPLUS_PROVIDER_TRANSPORT__ = transport;
  globalThis.__CXPLUS_ORDINARY_BASE__ = raw => {
    const kind = transport(raw);
    if (!kind || raw.length >= 1024 || /[@?#]/.test(raw) || /^https:\/\/[^/]*:(?:\/|$)/i.test(raw)) return '';
    const url = new URL(raw);
    if (kind !== 'https') {
      if (!/^http:\/\/[^/]+(?:\/(?:api|adapter-service))?\/*$/i.test(raw)) return '';
      return url.origin;
    }
    return url.origin + url.pathname.replace(/\/+$/, '').replace(/\/(?:api|adapter-service)$/, '');
  };
})();
