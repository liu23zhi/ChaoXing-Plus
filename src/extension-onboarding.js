// First-open guide policy shared by the content runtime and MV3 worker.
// Only the main Chaoxing site is an onboarding target; course subdomains and
// unrelated hosts keep their existing startup behavior.
export const ONBOARDING_KIND = 'chaoxing-plus:extension-onboarding';
export const ONBOARDING_KEY = 'extension.onboarding.v1';
export const ONBOARDING_COMPLETE = 'complete';

export function isExtensionOnboardingTarget(value) {
  try {
    const url = new URL(value);
    return (url.protocol === 'https:' || url.protocol === 'http:')
      && (url.hostname === 'chaoxing.com' || url.hostname === 'www.chaoxing.com')
      && !url.username && !url.password;
  } catch {
    return false;
  }
}

export function isExtensionOnboardingSender(sender, extensionId) {
  if (!sender || sender.id !== extensionId || !Number.isInteger(sender.tab?.id)
    || sender.frameId !== 0 || typeof sender.documentId !== 'string' || !sender.documentId
    || (sender.documentLifecycle !== undefined && sender.documentLifecycle !== 'active')
    || typeof sender.url !== 'string' || !isExtensionOnboardingTarget(sender.url)) return false;
  try {
    return sender.origin === new URL(sender.url).origin;
  } catch {
    return false;
  }
}

export function registerOnboardingActions(chrome) {
  if (!chrome?.runtime?.onMessage?.addListener || !chrome.tabs?.create
    || typeof chrome.runtime.getURL !== 'function') return false;
  chrome.runtime.onMessage.addListener((message, sender, respond) => {
    if (message?.kind !== ONBOARDING_KIND
      || !isExtensionOnboardingSender(sender, chrome.runtime.id)) return false;
    if (Object.keys(message).length !== 2 || typeof message.operation !== 'string') return false;
    const page = message.operation === 'open-settings' ? 'extension-tiku-settings.html'
      : message.operation === 'open-agreement' ? 'extension-agreement.html' : '';
    if (!page) return false;
    try {
      chrome.tabs.create({ url: chrome.runtime.getURL(page) }, () => {
        const failed = Boolean(chrome.runtime.lastError);
        respond({ opened: !failed });
      });
      return true;
    } catch {
      respond({ opened: false });
      return true;
    }
  });
  return true;
}
