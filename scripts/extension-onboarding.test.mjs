import test from 'node:test';
import assert from 'node:assert/strict';
import {
  ONBOARDING_COMPLETE, ONBOARDING_KEY, ONBOARDING_KIND, isExtensionOnboardingTarget, registerOnboardingActions
} from '../src/extension-onboarding.js';

test('extension onboarding targets only the main Chaoxing site', () => {
  for (const url of [
    'https://www.chaoxing.com/',
    'https://www.chaoxing.com/base',
    'https://chaoxing.com/',
    'http://www.chaoxing.com:8080/path?x=1'
  ]) assert.equal(isExtensionOnboardingTarget(url), true, url);
  for (const url of [
    'https://fixture.chaoxing.com/',
    'https://mooc1.chaoxing.com/',
    'https://chaoxing.com.evil.test/',
    'https://evil.test/www.chaoxing.com',
    'https://user@www.chaoxing.com/',
    'chrome-extension://owned/popup.html',
    'about:blank',
    'not a url'
  ]) assert.equal(isExtensionOnboardingTarget(url), false, url);
});

test('onboarding action worker opens only owned settings or agreement pages from a trusted top-level page', async () => {
  let listener;
  const created = [];
  const runtime = {
    id: 'owned-extension',
    getURL: page => 'chrome-extension://owned-extension/' + page,
    onMessage: { addListener(callback) { listener = callback; } },
    lastError: null
  };
  const chrome = {
    runtime,
    tabs: { create(options, callback) { created.push(options); callback?.({ id: created.length }); } }
  };
  assert.equal(registerOnboardingActions(chrome), true);
  const sender = {
    id: runtime.id, tab: { id: 12 }, frameId: 0, documentId: 'owned-document',
    documentLifecycle: 'active', url: 'https://www.chaoxing.com/base', origin: 'https://www.chaoxing.com'
  };
  const send = (message, source = sender) => new Promise(resolve => {
    let replied = false;
    const handled = listener(message, source, value => { replied = true; resolve(value); });
    if (!handled) resolve(undefined);
    else if (!replied) setTimeout(() => resolve(undefined), 50);
  });
  assert.deepEqual(await send({ kind: ONBOARDING_KIND, operation: 'open-settings' }), { opened: true });
  assert.deepEqual(created, [{ url: 'chrome-extension://owned-extension/extension-tiku-settings.html' }]);
  assert.deepEqual(await send({ kind: ONBOARDING_KIND, operation: 'open-agreement' }), { opened: true });
  assert.deepEqual(created[1], { url: 'chrome-extension://owned-extension/extension-agreement.html' });

  assert.equal(listener({ kind: ONBOARDING_KIND, operation: 'open-settings' },
    { ...sender, frameId: 2 }, () => assert.fail('subframe must not open')), false);
  assert.equal(listener({ kind: ONBOARDING_KIND, operation: 'open-settings' },
    { ...sender, url: 'https://fixture.chaoxing.com/', origin: 'https://fixture.chaoxing.com' }, () => assert.fail('other host')), false);
  assert.equal(listener({ kind: ONBOARDING_KIND, operation: 'open-settings' },
    { ...sender, origin: 'https://evil.test' }, () => assert.fail('wrong origin')), false);
  assert.equal(listener({ kind: ONBOARDING_KIND, operation: 'open-settings', extra: 1 }, sender,
    () => assert.fail('extra field')), false);
  assert.equal(listener({ kind: ONBOARDING_KIND, operation: 'other' }, sender,
    () => assert.fail('unknown operation')), false);
  assert.equal(listener({ kind: 'chaoxing-plus:other', operation: 'open-settings' }, sender,
    () => assert.fail('other message kind')), false);
  assert.equal(created.length, 2);
  assert.equal(ONBOARDING_KEY, 'extension.onboarding.v1');
  assert.equal(ONBOARDING_COMPLETE, 'complete');
});

test('onboarding action worker reports failure when the browser refuses to open a tab', async () => {
  let listener;
  const chrome = {
    runtime: {
      id: 'owned-extension', getURL: page => 'chrome-extension://owned-extension/' + page,
      onMessage: { addListener(callback) { listener = callback; } },
      get lastError() { return new Error('blocked'); }
    },
    tabs: { create(_options, callback) { callback?.(undefined); } }
  };
  assert.equal(registerOnboardingActions(chrome), true);
  const sender = {
    id: 'owned-extension', tab: { id: 12 }, frameId: 0, documentId: 'owned-document',
    documentLifecycle: 'active', url: 'https://chaoxing.com/', origin: 'https://chaoxing.com'
  };
  const answer = await new Promise(resolve => {
    if (listener({ kind: ONBOARDING_KIND, operation: 'open-settings' }, sender, resolve) !== true) resolve(undefined);
  });
  assert.deepEqual(answer, { opened: false });
});
