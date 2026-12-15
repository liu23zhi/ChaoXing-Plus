import { needsLANConfirmation, SETTINGS_LOCK_KEYS } from './extension-agreement-core.js';

(() => {
  const form = document.querySelector('form');
  const sourceBase = form.querySelector('.source-base');
  const sourceKey = form.querySelector('.source-key');
  const sourceSave = form.querySelector('.source-save');
  const sourceCancel = form.querySelector('.source-cancel');
  const sourceWebsite = form.querySelector('.source-website');
  const sourceProbe = document.querySelector('.source-probe');
  const sourceClear = form.querySelector('.source-clear');
  const message = form.querySelector('.source-status');
  const agreement = form.querySelector('.source-agreement');
  const tokenHint = form.querySelector('#token-hint');
  const sourceKeys = ['common.settings.tiku-adapter.baseurl', 'common.settings.tiku-adapter.key',
    'common.settings.extension-enabled', 'common.settings.device-instance', 'common.settings.tiku-adapter.script-identity'];
  let configuredBase = '', loaded = false, editable = false, busy = false, version = 0;
  let awaitingLAN = '';
  let confirmClear = false, hasToken = false, website = '', actionRevision = 0;

  function send(operation, params) {
    try {
      return chrome.runtime.sendMessage({ kind: 'chaoxing-plus:agreement', operation, ...params }).catch(() => null);
    } catch { return Promise.resolve(null); }
  }
  function paint() {
    for (const control of [sourceBase, sourceKey, sourceSave, sourceCancel, sourceProbe]) control.disabled = busy || !editable;
    sourceSave.textContent = awaitingLAN ? '确认风险并保存' : '保存';
    sourceClear.disabled = busy || !editable || !hasToken;
    sourceClear.textContent = confirmClear ? '确认删除令牌' : '删除已保存的令牌';
    sourceWebsite.disabled = busy || !editable || !website;
    sourceKey.placeholder = !editable ? '' : hasToken ? '已保存' : '可留空';
  }
  function freeze() {
    // A former request can finish after the user has already re-signed.
    // Do not let it restore an old draft, confirmation or navigation target.
    ++version;
    ++actionRevision;
    awaitingLAN = '';
    loaded = editable = busy = confirmClear = hasToken = false;
    sourceKey.value = sourceBase.value = configuredBase = website = '';
    message.textContent = '题库设置已锁定。重新签署用户协议并经服务器确认后即可使用。';
    agreement.hidden = false;
    tokenHint.hidden = true;
    paint();
  }
  function stale(revision, result) {
    if (revision !== actionRevision) return true;
    if (result?.locked) { freeze(); return true; }
    return false;
  }
  function finish(revision) {
    if (revision !== actionRevision) return;
    busy = false;
    paint();
  }
  async function refresh() {
    const request = ++version;
    const result = await send('source-settings');
    if (request !== version) return;
    if (result?.locked) { freeze(); return; }
    if (!result || typeof result.editable !== 'boolean' || typeof result.serviceBase !== 'string') {
      editable = false;
      message.textContent = '暂时无法读取题库配置，请重新打开或刷新页面。';
    } else if (typeof result.hasToken !== 'boolean' || typeof result.website !== 'string') {
      editable = false;
      message.textContent = '扩展后台仍是旧版。请在浏览器的扩展管理页重新加载本扩展，再打开题库设置。';
    } else {
      agreement.hidden = true;
      tokenHint.hidden = false;
      if (!loaded) sourceKey.value = '';
      if (!loaded || sourceBase.value.trim() === configuredBase) sourceBase.value = result.serviceBase;
      configuredBase = result.serviceBase;
      hasToken = result.hasToken === true;
      website = result.website || '';
      editable = result.editable;
      if (!loaded) message.textContent = editable ? '' : '当前模式不能在此修改题库配置。';
      loaded = true;
    }
    paint();
  }
  async function save(event) {
    event.preventDefault();
    if (!event.isTrusted || sourceSave.disabled) return;
    confirmClear = false;
    const base = sourceBase.value.trim(), key = sourceKey.value.trim();
    const lan = needsLANConfirmation(base);
    if (lan && awaitingLAN !== base) {
      awaitingLAN = base;
      message.textContent = '局域网 HTTP 不加密。访问令牌、设备凭据、题目和诊断日志可能被截获或篡改。请仅在可信网络中测试，确认后再保存。';
      paint();
      return;
    }
    awaitingLAN = '';
    const revision = ++actionRevision;
    sourceKey.value = '';
    busy = true;
    paint();
    message.textContent = '正在保存题库配置…';
    try {
      const result = await send('configure-source', { base, key, ...(lan && {allowLAN:true}) });
      if (stale(revision, result)) return;
      if (result?.sourceSaved === true && typeof result.serviceBase === 'string') {
        configuredBase = result.serviceBase;
        sourceBase.value = configuredBase;
        message.textContent = '题库地址已确认。';
        await refresh();
      } else message.textContent = typeof result?.sourceError === 'string' ? result.sourceError : '无法保存配置，请重试。';
    } finally { finish(revision); }
  }
  function unsaved() {
    return sourceBase.value.trim() !== configuredBase || !!sourceKey.value.trim();
  }
  function cancel(event) {
    if (!event.isTrusted || sourceCancel.disabled) return;
    awaitingLAN = '';
    confirmClear = false;
    sourceKey.value = '';
    sourceBase.value = configuredBase;
    message.textContent = '已取消修改。';
    paint();
  }
  async function openWebsite(event) {
    if (!event.isTrusted || sourceWebsite.disabled) return;
    awaitingLAN = '';
    confirmClear = false;
    paint();
    if (unsaved()) {
      message.textContent = '请先保存或取消修改，再跳转到网站。';
      return;
    }
    const revision = ++actionRevision;
    busy = true;
    paint();
    try {
      const current = await send('source-settings');
      if (stale(revision, current)) return;
      if (!current?.editable || !website || current.website !== website || current.serviceBase !== sourceBase.value.trim()) {
        message.textContent = '服务地址已变更，请核对后再打开。';
        await refresh();
        return;
      }
      await chrome.tabs.create({ url: website });
      if (!stale(revision)) message.textContent = '已打开网站首页。';
    } catch { if (!stale(revision)) message.textContent = '无法打开网站，请检查已保存的服务地址。'; }
    finally { finish(revision); }
  }
  async function act(event) {
    if (!event.isTrusted || event.currentTarget.disabled || !editable) return;
    const clear = event.currentTarget === sourceClear;
    if (clear && !confirmClear) {
      confirmClear = true;
      message.textContent = '再次确认后将删除扩展保存的令牌并丢弃未保存的修改，网站上的令牌仍有效。';
      paint();
      return;
    }
    awaitingLAN = '';
    confirmClear = false;
    if (!clear && unsaved()) {
      message.textContent = '请先确认并保存当前输入，再测试连接。';
      paint();
      return;
    }
    const revision = ++actionRevision;
    busy = true;
    paint();
    message.textContent = clear ? '正在移除本地令牌…' : '正在测试连接…';
    try {
      const result = await send(clear ? 'clear-source-key' : 'diagnose');
      if (stale(revision, result)) return;
      if (clear) {
        if (result?.cleared) {
          sourceKey.value = '';
          sourceBase.value = configuredBase;
          hasToken = false;
          await refresh();
          if (stale(revision)) return;
        }
        message.textContent = result?.cleared ? '已移除本地令牌，未替你在服务器撤销该令牌。' : '无法移除当前令牌。';
        return;
      }
      const used = Number.isSafeInteger(result?.deviceUsed) && Number.isSafeInteger(result?.deviceLimit)
        ? `（已用 ${result.deviceUsed}/${result.deviceLimit} 台）` : '';
      const messages = { ok: '连接正常，访问令牌有效' + used + '。', 'missing-key': '请先配置访问令牌。',
        'invalid-config': '已保存的题库地址无效。请使用 HTTPS，或在本机和局域网中使用私有 IPv4 地址。',
        'agreement-required': '请先联网确认并同意当前用户协议，再测试连接。',
        'device-unavailable': '无法读取本地协议设备状态。请重新加载扩展后重试。',
        'mode-unavailable': '当前模式不能在此测试题库连接。',
        'source-unconfirmed': '请先确认当前题库地址。',
        'connection-failed': '无法连接题库。请检查网络、题库服务及 HTTPS 证书。',
        'invalid-key': '访问令牌未获服务器许可。', 'rate-limited': '校验过于频繁，请稍后再试。',
        'device-limit-exceeded': '超出设备数量上限' + used + '。', 'server-error': '无法验证题库服务响应。' };
      message.textContent = messages[result?.state] ?? '无法完成连接测试。';
    } finally { finish(revision); }
  }
  form.addEventListener('submit', save);
  sourceCancel.addEventListener('click', cancel);
  form.addEventListener('keydown', event => {
    if (event.key !== 'Escape' || event.isComposing || sourceCancel.disabled) return;
    event.preventDefault();
    cancel(event);
  });
  sourceWebsite.addEventListener('click', openWebsite);
  sourceProbe.addEventListener('click', act);
  sourceClear.addEventListener('click', act);
  form.addEventListener('input', () => {
    if (!editable) return;
    awaitingLAN = '';
    confirmClear = false;
    message.textContent = '';
    paint();
  });
  chrome.storage.onChanged.addListener((changes, area) => {
    if (area !== 'local') return;
    if (SETTINGS_LOCK_KEYS.some(key => changes[key]?.newValue !== undefined)) { freeze(); return; }
    if ([...sourceKeys, ...SETTINGS_LOCK_KEYS].some(key => Object.hasOwn(changes, key))) {
      awaitingLAN = '';
      confirmClear = false;
      paint();
      void refresh();
    }
  });
  window.addEventListener('pageshow', event => {
    if (event.persisted) { freeze(); void refresh(); }
  });
  void refresh();
})();
