export const EXAM_PREVIEW_CONFIRMATION_KIND = 'chaoxing-plus:exam-preview-confirmation';

export function isBrowserExamAnsweringPath(path) {
  return /^\/(?:exam-ans\/|mooc-ans\/)?exam\/test\/reVersionTestStartNew$/i.test(path);
}

export function isBrowserExamPreviewPath(path) {
  return /^\/(?:exam-ans\/)?mooc2\/exam\/preview$/.test(path);
}

function examIdentity(url, preview) {
  const keys = preview ? ['examRelationId', 'examRelationAnswerId'] : ['tId', 'id'];
  const ids = keys.map(key => url.searchParams.getAll(key));
  if (ids.some(values => values.length !== 1 || !/^[\w-]{1,128}$/.test(values[0]))) return undefined;
  return JSON.stringify([url.origin, ids[0][0], ids[1][0]]);
}

export function registerExamPreviewConfirmation(chrome) {
  const storage = chrome.storage.session;
  if (!storage) return;
  const pending = new Map();
  const storageKey = tabId => `exam-preview.confirmation:${tabId}`;
  function enqueue(tabId, action) {
    const task = (pending.get(tabId) ?? Promise.resolve()).then(action).catch(() => false);
    pending.set(tabId, task);
    void task.then(() => { if (pending.get(tabId) === task) pending.delete(tabId); });
    return task;
  }

  chrome.runtime.onMessage.addListener((message, sender, respond) => {
    const { frameId, documentId } = sender;
    const tabId = sender.tab?.id;
    const operation = message?.operation;
    if (message?.kind !== EXAM_PREVIEW_CONFIRMATION_KIND || !['remember', 'consume', 'discard'].includes(operation)
      || sender.id !== chrome.runtime.id || !Number.isInteger(tabId) || tabId < 0
      || !Number.isInteger(frameId) || frameId < 0 || !documentId
      || (sender.documentLifecycle && sender.documentLifecycle !== 'active')) return false;
    let url;
    try { url = new URL(sender.url); } catch { return false; }
    if (!['https:', 'http:'].includes(url.protocol)
      || !(url.hostname === 'chaoxing.com' || url.hostname.endsWith('.chaoxing.com'))) return false;
    const preview = operation === 'consume';
    if (!(preview ? isBrowserExamPreviewPath(url.pathname) : isBrowserExamAnsweringPath(url.pathname))) return false;
    const identity = examIdentity(url, preview);
    if (!identity) { respond({ allowed: false }); return false; }

    void enqueue(tabId, async () => {
      const key = storageKey(tabId);
      const frames = (await storage.get(key))[key] ?? {};
      const record = frames[frameId];
      if (operation === 'remember') {
        frames[frameId] = { identity, documentId, expiresAt: Date.now() + 20000 };
        await storage.set({ [key]: frames });
        return true;
      }
      if (!record || (preview ? record.documentId === documentId : record.documentId !== documentId)) return false;
      const fresh = record.expiresAt > Date.now();
      if (preview && fresh && record.identity !== identity) return false;
      delete frames[frameId];
      if (Object.keys(frames).length) await storage.set({ [key]: frames });
      else await storage.remove(key);
      return preview && fresh;
    }).then(allowed => respond({ allowed }));
    return true;
  });
  chrome.tabs.onRemoved.addListener(tabId => {
    void enqueue(tabId, () => storage.remove(storageKey(tabId)));
  });
}
