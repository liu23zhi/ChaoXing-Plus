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
  const sourceKeys = ['common.settings.tiku-adapter.baseurl', 'common.settings.tiku-adapter.key',
    'common.settings.extension-enabled', 'common.settings.device-instance', 'common.settings.tiku-adapter.script-identity'];
  let configuredBase = '', loaded = false, editable = false, busy = false, version = 0;
  let confirmClear = false, hasToken = false, website = '';

  function send(operation, params) {
    try {
      return chrome.runtime.sendMessage({ kind: 'chaoxing-plus:agreement', operation, ...params }).catch(() => null);
    } catch { return Promise.resolve(null); }
  }
  function paint() {
    for (const control of [sourceBase, sourceKey, sourceSave, sourceCancel, sourceProbe]) control.disabled = busy || !editable;
    sourceClear.disabled = busy || !editable || !hasToken;
    sourceClear.textContent = confirmClear ? '确认删除令牌' : '删除已保存的令牌';
    sourceWebsite.disabled = busy || !editable || !website;
    sourceKey.placeholder = hasToken ? '已保存，输入新令牌可替换' : '可留空';
  }
  async function refresh() {
    const request = ++version;
    const result = await send('source-settings');
    if (request !== version) return;
    if (!result || typeof result.editable !== 'boolean' || typeof result.serviceBase !== 'string') {
      editable = false;
      message.textContent = '暂时无法读取题库配置，请重新打开或刷新页面。';
    } else if (typeof result.hasToken !== 'boolean' || typeof result.website !== 'string') {
      editable = false;
      message.textContent = '扩展后台仍是旧版。请在浏览器的扩展管理页重新加载本扩展，再打开题库设置。';
    } else {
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
    sourceKey.value = '';
    busy = true;
    paint();
    message.textContent = '正在保存题库配置…';
    try {
      const result = await send('configure-source', { base, key });
      if (result?.sourceSaved === true && typeof result.serviceBase === 'string') {
        configuredBase = result.serviceBase;
        sourceBase.value = configuredBase;
        message.textContent = '题库地址已确认。';
        await refresh();
      } else message.textContent = typeof result?.sourceError === 'string' ? result.sourceError : '无法保存配置，请重试。';
    } finally { busy = false; paint(); }
  }
  function unsaved() {
    return sourceBase.value.trim() !== configuredBase || !!sourceKey.value.trim();
  }
  function cancel(event) {
    if (!event.isTrusted || sourceCancel.disabled) return;
    confirmClear = false;
    sourceKey.value = '';
    sourceBase.value = configuredBase;
    message.textContent = '已取消修改。';
    paint();
  }
  async function openWebsite(event) {
    if (!event.isTrusted || sourceWebsite.disabled) return;
    confirmClear = false;
    paint();
    if (unsaved()) {
      message.textContent = '请先保存或取消修改，再跳转到网站。';
      return;
    }
    busy = true;
    paint();
    try {
      const current = await send('source-settings');
      if (!current?.editable || !website || current.website !== website || current.serviceBase !== sourceBase.value.trim()) {
        message.textContent = '服务地址已变更，请核对后再打开。';
        await refresh();
        return;
      }
      await chrome.tabs.create({ url: website });
      message.textContent = '已打开网站首页。';
    } catch { message.textContent = '无法打开网站，请检查已保存的服务地址。'; }
    finally { busy = false; paint(); }
  }
  async function act(event) {
    if (!event.isTrusted || sourceSave.disabled) return;
    const clear = event.currentTarget === sourceClear;
    if (clear && !confirmClear) {
      confirmClear = true;
      message.textContent = '再次确认后将删除扩展保存的令牌并丢弃未保存的修改，网站上的令牌仍有效。';
      paint();
      return;
    }
    confirmClear = false;
    if (!clear && unsaved()) {
      message.textContent = '请先确认并保存当前输入，再测试连接。';
      paint();
      return;
    }
    busy = true;
    paint();
    message.textContent = clear ? '正在移除本地令牌…' : '正在测试连接…';
    try {
      const result = await send(clear ? 'clear-source-key' : 'diagnose');
      if (clear) {
        if (result?.cleared) {
          sourceKey.value = '';
          sourceBase.value = configuredBase;
          hasToken = false;
          await refresh();
        }
        message.textContent = result?.cleared ? '已移除本地令牌，未替你在服务器撤销该令牌。' : '无法移除当前令牌。';
        return;
      }
      const used = Number.isSafeInteger(result?.deviceUsed) && Number.isSafeInteger(result?.deviceLimit)
        ? `（已用 ${result.deviceUsed}/${result.deviceLimit} 台）` : '';
      const messages = { ok: '连接正常，访问令牌有效' + used + '。', 'missing-key': '请先配置访问令牌。',
        'invalid-config': '已保存的题库地址无效：远程使用 HTTPS，本机 127.0.0.1 可用 HTTP。',
        'agreement-required': '请先联网确认并同意当前用户协议，再测试连接。',
        'device-unavailable': '无法读取本地协议设备状态。请重新加载扩展后重试。',
        'mode-unavailable': '当前模式不能在此测试题库连接。',
        'source-unconfirmed': '请先确认当前题库地址。',
        'connection-failed': '无法连接题库。请检查网络、题库服务及 HTTPS 证书。',
        'invalid-key': '访问令牌未获服务器许可。', 'rate-limited': '校验过于频繁，请稍后再试。',
        'device-limit-exceeded': '超出设备数量上限' + used + '。', 'server-error': '无法验证题库服务响应。' };
      message.textContent = messages[result?.state] ?? '无法完成连接测试。';
    } finally { busy = false; paint(); }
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
    confirmClear = false;
    message.textContent = '';
    paint();
  });
  chrome.storage.onChanged.addListener((changes, area) => {
    if (area === 'local' && sourceKeys.some(key => Object.hasOwn(changes, key))) {
      confirmClear = false;
      paint();
      void refresh();
    }
  });
  void refresh();
})();
