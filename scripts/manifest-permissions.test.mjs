import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { resolve } from 'node:path';

const manifestPath = resolve(process.cwd(), 'dist', 'manifest.json');
const localePath = resolve(process.cwd(), 'dist', '_locales', 'zh_CN', 'messages.json');
const expectedChaoxingHosts = [
  '*://*.chaoxing.com/*'
];

test('manifest declares storage permission for shared tiku config sync', async () => {
  const source = await readFile(manifestPath, 'utf8');
  const manifest = JSON.parse(source);

  assert.deepEqual(manifest.permissions, ['storage', 'alarms', 'nativeMessaging']);
});

test('one manifest serves both browser and Windows sessions with unchanged host scope', async () => {
  const manifest = JSON.parse(await readFile(manifestPath, 'utf8'));
  assert.deepEqual(manifest.optional_permissions, ['activeTab']);
  assert.equal(manifest.version_name, undefined, 'normal installation cannot start in host mode');
  assert.ok(manifest.content_scripts[0].js.includes('ordinary-provider.js'));
  assert.deepEqual(manifest.background, { service_worker: 'extension-worker.js', type: 'module' });
  assert.equal(await readFile(resolve('dist/extension-worker.js'),'utf8'), await readFile(resolve('src/extension-worker.js'),'utf8'));
  for (const name of ['extension-question-images.js', 'extension-diagnostic-receipt.js', 'extension-switch-state.js', 'runtime/diagnostic-outbox.js']) {
    assert.equal(await readFile(resolve('dist', name), 'utf8'), await readFile(resolve('src', name), 'utf8'));
  }
  await assert.rejects(readFile(resolve('dist/extension-diagnostics.js')), { code: 'ENOENT' });
  assert.match(await readFile(resolve('dist/extension-worker.js'), 'utf8'), /import '\.\/extension-tab-pause\.js'/);
  assert.deepEqual(manifest.permissions, ['storage', 'alarms', 'nativeMessaging']);
  assert.equal(await readFile(resolve('dist/extension-tab-pause.js'), 'utf8'),
    await readFile(resolve('src/extension-tab-pause.js'), 'utf8'));
});

test('manifest uses zh_CN locale, chaoxing helper name, and chaoxing host permissions', async () => {
  const source = await readFile(manifestPath, 'utf8');
  const manifest = JSON.parse(source);

  assert.equal(manifest.default_locale, 'zh_CN');
  assert.equal(manifest.name, '超星学习助手');
  assert.deepEqual(manifest.host_permissions, expectedChaoxingHosts);
});

test('manifest content script matches exactly the official chaoxing domain scope', async () => {
  const source = await readFile(manifestPath, 'utf8');
  const manifest = JSON.parse(source);

  assert.deepEqual(manifest.content_scripts[0].matches, expectedChaoxingHosts);
  assert.equal(manifest.content_scripts[0].matches.includes('*://*.xueyinonline.com/*'), false);
  assert.equal(manifest.content_scripts[0].matches.includes('*://*.sslibrary.com/*'), false);
});

test('manifest does not inject into broad edu.cn or org.cn domains', async () => {
  const source = await readFile(manifestPath, 'utf8');
  const manifest = JSON.parse(source);

  assert.equal(manifest.host_permissions.includes('*://*.edu.cn/*'), false);
  assert.equal(manifest.host_permissions.includes('*://*.org.cn/*'), false);
  assert.equal(manifest.content_scripts[0].matches.includes('*://*.edu.cn/*'), false);
  assert.equal(manifest.content_scripts[0].matches.includes('*://*.org.cn/*'), false);
});

test('dist includes the zh_CN locale messages required by the manifest locale setting', async () => {
  const source = await readFile(localePath, 'utf8');
  const messages = JSON.parse(source);

  assert.deepEqual(messages, {});
});

test('the inline settings document is web-accessible only on the existing Chaoxing hosts', async () => {
  const manifest = JSON.parse(await readFile(manifestPath, 'utf8'));
  const settings = manifest.web_accessible_resources.filter(entry =>
    entry.resources.some(resource => resource.startsWith('extension-tiku-settings')));
  assert.deepEqual(settings, [{ matches: expectedChaoxingHosts, resources: ['extension-tiku-settings.html'] }]);
  for (const ext of ['html', 'js', 'css']) {
    const name = 'extension-tiku-settings.' + ext;
    assert.equal(await readFile(resolve('dist', name), 'utf8'), await readFile(resolve('src', name), 'utf8'));
  }
});

test('only the embedded deep-thinking document is accessible to the existing Chaoxing hosts', async () => {
  const manifest = JSON.parse(await readFile(manifestPath, 'utf8'));
  const resources = manifest.web_accessible_resources.filter(entry =>
    entry.resources.some(resource => resource.startsWith('extension-deep-thinking')));
  assert.deepEqual(resources, [{ matches: expectedChaoxingHosts, resources: ['extension-deep-thinking-settings.html'] }]);
});

test('expose only the read-only agreement pane, never the signing document', async () => {
  const manifest = JSON.parse(await readFile(manifestPath, 'utf8'));
  const agreement = manifest.web_accessible_resources.filter(entry =>
    entry.resources.some(resource => resource.startsWith('extension-agreement')));
  assert.deepEqual(agreement, [{ matches: expectedChaoxingHosts, resources: ['extension-agreement-panel.html'] }]);
  for (const ext of ['html', 'js']) {
    const name = 'extension-agreement-panel.' + ext;
    assert.equal(await readFile(resolve('dist', name), 'utf8'), await readFile(resolve('src', name), 'utf8'));
  }
});
