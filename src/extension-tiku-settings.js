import { needsLANConfirmation, normalizeAgreementBase, SETTINGS_LOCK_KEYS } from './extension-agreement-core.js';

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
  function report(text, tone = 'neutral', showAgreement = false) {
    message.dataset.tone = tone;
    message.textContent = text;
    agreement.hidden = !showAgreement;
  }
  function paint() {
    for (const control of [sourceBase, sourceKey, sourceSave, sourceCancel, sourceProbe]) control.disabled = busy || !editable;
    sourceSave.textContent = awaitingLAN ? '确认风险并保存' : '保存';
    sourceClear.disabled = busy || !editable || !hasToken;
    sourceClear.textContent = confirmClear ? '确认删除令牌' : '删除已保存的令牌';
    sourceClear.toggleAttribute('data-confirm', confirmClear);
    sourceWebsite.disabled = busy || !editable || !website;
    // Use the worker's normalization so a trailing slash is not a change of service.
    const sameBase = normalizeAgreementBase(sourceBase.value) === configuredBase;
    sourceKey.placeholder = !editable ? '' : hasToken && sameBase ? '已保存' : '可留空';
    tokenHint.hidden = !editable;
    tokenHint.textContent = !hasToken ? '尚未保存访问令牌。需要使用时，请输入令牌。'
      : sameBase ? '留空则继续使用原令牌。如需更新，请输入新令牌。'
      : '原令牌不适用于此服务。留空保存将清除原令牌。';
  }
  function resetForm(text, tone, showAgreement) {
    // A previous request must not restore a draft, confirmation or link
    // from before a change in consent or host ownership.
    ++version;
    ++actionRevision;
    awaitingLAN = '';
    loaded = editable = busy = confirmClear = hasToken = false;
    sourceKey.value = sourceBase.value = configuredBase = website = '';
    report(text, tone, showAgreement);
    paint();
  }
  function reloadForm(reviewSource = false) {
    resetForm('正在读取题库配置…');
    void refresh(reviewSource);
  }
  function legacyLock() {
    resetForm('当前扩展后台暂不支持在签署前修改题库设置。请重新加载扩展，或查看用户协议并确认签收状态。', 'warning', true);
  }
  function stale(revision, result) {
    if (revision !== actionRevision) return true;
    if (result?.locked) { legacyLock(); return true; }
    return false;
  }
  function finish(revision) {
    if (revision !== actionRevision) return;
    busy = false;
    paint();
  }
  async function refresh(reviewSource = false) {
    const request = ++version;
    const result = await send('source-settings');
    if (request !== version) return;
    if (result?.locked) { legacyLock(); return; }
    if (!result || typeof result.editable !== 'boolean' || typeof result.serviceBase !== 'string') {
      editable = false;
      report('暂时无法读取题库配置，请重新打开或刷新页面。', 'warning');
    } else if (typeof result.hasToken !== 'boolean' || typeof result.website !== 'string') {
      editable = false;
      report('扩展后台仍是旧版。请在浏览器的扩展管理页重新加载本扩展，再打开题库设置。', 'warning');
    } else if (!result.editable) {
      resetForm('当前模式不能在此修改题库配置。');
      return;
    } else {
      if (!loaded) sourceKey.value = '';
      if (!loaded || sourceBase.value.trim() === configuredBase) sourceBase.value = result.serviceBase;
      configuredBase = result.serviceBase;
      hasToken = result.hasToken === true;
      website = result.website || '';
      editable = true;
      if (reviewSource) report('本机题库设置已更新。请核对当前用户协议。', 'warning', true);
      else if (!loaded) report('');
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
      report('局域网 HTTP 不加密。访问令牌、设备凭据、题目和诊断日志可能被截获或篡改。请仅在可信网络中测试，确认后再保存。', 'warning');
      paint();
      return;
    }
    awaitingLAN = '';
    const revision = ++actionRevision;
    sourceKey.value = '';
    busy = true;
    paint();
    report('正在保存题库配置…');
    try {
      const result = await send('configure-source', { base, key, ...(lan && {allowLAN:true}) });
      if (stale(revision, result)) return;
      if (result?.sourceSaved === true && typeof result.serviceBase === 'string') {
        configuredBase = result.serviceBase;
        sourceBase.value = configuredBase;
        report('题库地址已确认。', 'success');
        await refresh();
      } else report(typeof result?.sourceError === 'string' ? result.sourceError : '无法保存配置，请重试。', 'warning');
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
    report('已取消修改。');
    paint();
  }
  async function openWebsite(event) {
    if (!event.isTrusted || sourceWebsite.disabled) return;
    awaitingLAN = '';
    confirmClear = false;
    paint();
    if (unsaved()) {
      report('请先保存或取消修改，再跳转到网站。', 'warning');
      return;
    }
    const revision = ++actionRevision;
    busy = true;
    paint();
    try {
      const current = await send('source-settings');
      if (stale(revision, current)) return;
      if (!current?.editable || !website || current.website !== website || current.serviceBase !== sourceBase.value.trim()) {
        report('服务地址已变更，请核对后再打开。', 'warning');
        await refresh();
        return;
      }
      await chrome.tabs.create({ url: website });
      if (!stale(revision)) report('已打开网站首页。', 'success');
    } catch { if (!stale(revision)) report('无法打开网站，请检查已保存的服务地址。', 'warning'); }
    finally { finish(revision); }
  }
  async function act(event) {
    if (!event.isTrusted || event.currentTarget.disabled || !editable) return;
    const clear = event.currentTarget === sourceClear;
    awaitingLAN = '';
    if (clear && !confirmClear) {
      confirmClear = true;
      report('再次确认后将删除扩展保存的令牌并丢弃未保存的修改，网站上的令牌仍有效。', 'warning');
      paint();
      return;
    }
    confirmClear = false;
    if (!clear && unsaved()) {
      report('请先确认并保存当前输入，再测试连接。', 'warning');
      paint();
      return;
    }
    const revision = ++actionRevision;
    busy = true;
    paint();
    report(clear ? '正在移除本地令牌…' : '正在测试连接…');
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
        if (result?.cleared) report('已移除本地令牌，未替你在服务器撤销该令牌。', 'success');
        else report('无法移除当前令牌。', 'warning');
        return;
      }
      const used = Number.isSafeInteger(result?.deviceUsed) && Number.isSafeInteger(result?.deviceLimit)
        ? `（已用 ${result.deviceUsed}/${result.deviceLimit} 台）` : '';
      const messages = { ok: '连接正常，访问令牌有效' + used + '。', 'missing-key': '请先配置访问令牌。',
        'invalid-config': '已保存的题库地址无效。请使用 HTTPS，或在本机和局域网中使用私有 IPv4、IPv6 地址。',
        'agreement-required': '请先联网确认并同意当前用户协议，再测试连接。',
        'device-unavailable': '无法读取本地协议设备状态。请重新加载扩展后重试。',
        'mode-unavailable': '当前模式不能在此测试题库连接。',
        'source-unconfirmed': '请先确认当前题库地址。',
        'connection-failed': '无法连接题库。请检查网络、题库服务及 HTTPS 证书。',
        'invalid-key': '访问令牌未获服务器许可。', 'rate-limited': '校验过于频繁，请稍后再试。',
        'device-limit-exceeded': '超出设备数量上限' + used + '。', 'server-error': '无法验证题库服务响应。' };
      const state = result?.state;
      report(Object.hasOwn(messages, state) ? messages[state] : '无法完成连接测试。',
        state === 'ok' ? 'success' : 'warning', state === 'agreement-required');
    } finally { finish(revision); }
  }
  if (chrome.runtime.getManifest?.()?.version_name === '普通 Windows 原生通道 v1') {
    resetForm('题库设置由 Windows 客户端管理。');
    return;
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
    report('');
    paint();
  });
  chrome.storage.onChanged.addListener((changes, area) => {
    if (area !== 'local') return;
    const sourceChanged = sourceKeys.some(key => Object.hasOwn(changes, key));
    if (SETTINGS_LOCK_KEYS.some(key => changes[key]?.oldValue !== changes[key]?.newValue)) {
      // Editing during a pending re-sign can also stop the old consent retry
      // in the same write. Acknowledge the fresh settings, not the old reply.
      reloadForm(sourceChanged);
      return;
    }
    if (sourceChanged) {
      awaitingLAN = '';
      confirmClear = false;
      if (!busy && editable) report('');
      paint();
      void refresh();
    }
  });
  window.addEventListener('pageshow', event => {
    if (event.persisted) reloadForm();
  });
  void refresh();
})();
