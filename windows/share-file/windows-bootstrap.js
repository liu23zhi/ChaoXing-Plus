/* Windows 端：页面侧 bootstrap（由宿主通过 CDP Runtime.evaluate 注入）。
 *
 * 职责（对齐 extension-entry.js 的平台无关部分）：
 *  1. Chrome75 缺失 API 的补丁（replaceChildren / Promise.allSettled / crypto.randomUUID）；
 *  2. 把宿主持久化的共享配置写入 localStorage 与 documentElement 属性，供业务 runtimeStore 读取；
 *  3. 建立页面 -> 宿主的消息通道（console 前缀通道，Chrome75 可用且无需 Runtime.addBinding）；
 *  4. 在 DOMContentLoaded 后通知宿主注入业务 bundle；
 *  5. 监听业务 store 的同步事件，把变更回传宿主持久化并广播到其它 origin/frame。
 *
 * 宿主在注入本文件前会先设置：
 *   window.__CX_WIN_CONFIG_JSON__  —— 共享配置快照（对象）
 *   window.__CX_WIN_INSTANCE__     —— 本次宿主运行的唯一标识
 *   window.__CX_WIN_STYLE_TEXT__   —— 需要注入的样式（SweetAlert2 CSS，字符串）
 *
 * 语言级别保持 ES5，客户端内核为 CEF/Chromium 75（不支持 ?. / ??）。
 */
(function () {
  'use strict';

  var BOOTSTRAP_VERSION = '1.0.0';
  var win = window;
  var doc = document;
  var MESSAGE_PREFIX = '__CX_WIN_MSG__';
  var MARK_KEY = '__CX_WIN_MARK__';
  var BUNDLE_KEY = '__CX_WIN_BUNDLE_LOADED__';
  var HOST_KEY = '__CX_WIN_HOST__';
  var STYLE_ID = 'chaoxing-plus-windows-swal-style';
  var HYDRATE_EVENT = 'chaoxing-plus:shared-store-hydrate';
  var REMOVE_EVENT = 'chaoxing-plus:shared-store-remove';
  var SYNC_EVENT = 'chaoxing-plus:shared-store-sync';
  var DIAGNOSTICS_EVENT = 'chaoxing-plus:windows-host-diagnostics';
  var diagnosticsEntries = [];
  var DIAGNOSTICS_CODES = [
    'host-started', 'client-started', 'endpoint-waiting', 'endpoint-ready',
    'session-connected', 'session-reconnected', 'session-retry', 'bootstrap-ready',
    'bootstrap-failed', 'bundle-ready', 'bundle-failed', 'config-updated',
    'config-failed', 'page-error', 'top-navigated'
  ];
  var ENABLED_KEY = 'common.settings.extension-enabled';
  var PANEL_ENABLED_KEY = 'common.settings.windows-panel-enabled';
  var PANEL_THEME_KEY = 'common.settings.windows-panel-theme';
  var NO_DISK_WRITE_KEY = 'common.settings.windows-no-disk-write';
  var noDiskWriteEnabled = false;
  var SHARED_STORE_PREFIXES = [
    'common.settings.',
    'cx.new.study.',
    'cx.new.work.',
    'cx.new.auto-read.',
    'cx.new.study-dispatcher.'
  ];
  var SHARED_STORE_EXCLUDED_KEYS = ['common.work-results.results'];
  var SHARED_STORE_EXACT_KEYS = ['common.apps.question-caches'];

  // ---- 按键：手动答题键与面板切换键（兼容旧配置值 hold） ----
  // 面板显示模式与显示面板按键是脚本所有者设置的 script.ui.* 偏好，由宿主原样下发；
  // 答题键沿用 common.settings.windows-answer-*，与业务 runtimeStore 同源。
  var ANSWER_MODE_KEY = 'common.settings.windows-answer-mode';
  var ANSWER_KEY_KEY = 'common.settings.windows-answer-key';
  var PANEL_MODE_KEY = 'script.ui.panelMode';
  var PANEL_SHORTCUT_KEY = 'script.ui.panelShortcut';
  var PANEL_HOLD_ATTR = 'data-cx-win-panel-hold';
  var PANEL_VISIBLE_ATTR = 'data-cx-win-panel-visible';
  var PANEL_HOLD_STYLE_ID = 'chaoxing-plus-windows-panel-hold-style';
  var HELD_NOTICE_ID = 'chaoxing-plus-windows-held-notice';
  var PANEL_HOLD_ENTER_EVENT = 'chaoxing-plus:windows-panel-hold-enter';
  // 短按切换常驻显示状态；达到该时长仍未松开则只做紧急隐藏，不再切换。
  var PANEL_LONG_PRESS_MS = 650;
  // 合成的键盘事件带这个标记，避免本文件的监听把自家派发的事件当成真实按键（会重复放行）。
  var SYNTHETIC_FLAG = '__cxWinSyntheticKey';
  var MODIFIER_ALIASES = { ctrl: 'ctrl', control: 'ctrl', alt: 'alt', shift: 'shift', meta: 'meta', win: 'meta', windows: 'meta', command: 'meta' };
  var KEY_ALIASES = { space: ' ', esc: 'escape', up: 'arrowup', down: 'arrowdown', left: 'arrowleft', right: 'arrowright' };

  function parseShortcut(value) {
    if (typeof value !== 'string' || !value) {
      return null;
    }
    var parts = value.split('+');
    var shortcut = { key: '', ctrl: false, alt: false, shift: false, meta: false };
    var index;
    for (index = 0; index < parts.length; index += 1) {
      var part = String(parts[index] || '').replace(/^\s+|\s+$/g, '').toLowerCase();
      if (!part) {
        continue;
      }
      var modifier = MODIFIER_ALIASES[part];
      if (modifier) {
        shortcut[modifier] = true;
        continue;
      }
      shortcut.key = KEY_ALIASES[part] || part;
    }
    return shortcut.key ? shortcut : null;
  }

  function shortcutEventKey(event) {
    var digit = /^Digit([0-9])$/.exec(event.code || '');
    return digit ? digit[1] : String(event.key || '').toLowerCase();
  }

  // 这些组合由原始 CXExam 或系统/CEF 保留，页面无法用 preventDefault 挽回：
  // Esc/Ctrl+W/Alt+Tab/Alt+Space/Alt+F1-F24/Win 组合会被其键盘钩子吞掉或干预；
  // Ctrl+Q/Ctrl+Shift+Q/Ctrl+F4 会退出或关闭客户端；F5/Ctrl+R/Alt+Left/Right 会重载或跳转；
  // F11 会切换全屏（可能误触发退全屏自毁）；F12/Ctrl+Shift+I/J 触发 DevTools。
  // 对服务端下发的存量原始设置再做一次防御性校验，危险组合不启用功能。
  function shortcutBlockedByClient(shortcut) {
    if (!shortcut || !shortcut.key) return true;
    var key = shortcut.key;
    if (shortcut.meta || key === 'escape') return true;
    if (shortcut.ctrl && (key === 'w' || key === 'q' || key === 'r' || key === 'f4')) return true;
    if (shortcut.ctrl && shortcut.shift && (key === 'i' || key === 'j')) return true;
    if (key === 'f5' || key === 'f11' || key === 'f12') return true;
    if (shortcut.alt && (key === 'tab' || key === ' ' || key === 'arrowleft' || key === 'arrowright')) return true;
    return Boolean(shortcut.alt && /^f(?:[1-9]|1[0-9]|2[0-4])$/.test(key));
  }

  function shortcutMatches(event, shortcut) {
    if (!event || event[SYNTHETIC_FLAG] || !shortcut || !shortcut.key) {
      return false;
    }
    var key = shortcutEventKey(event);
    return key === shortcut.key
      && Boolean(event.ctrlKey) === shortcut.ctrl
      && Boolean(event.altKey) === shortcut.alt
      && Boolean(event.shiftKey) === shortcut.shift
      && Boolean(event.metaKey) === shortcut.meta;
  }

  // Hold keys use the browser's logical key when it is available. Some older
  // keyboard paths report no printable key for modified input. In that case
  // use an identified key position, or a bounded legacy value if code is absent.
  function panelEventKey(event) {
    var key = shortcutEventKey(event);
    if (key && key !== 'unidentified' && !/^[\x00-\x1f\x7f]$/.test(key)) {
      return hasOwn(KEY_ALIASES, key) ? KEY_ALIASES[key] : key;
    }
    var code = String(event.code || '');
    var match = /^Key([A-Z])$/.exec(code);
    if (match) return match[1].toLowerCase();
    if (/^F(?:[1-9]|1[0-9]|2[0-4])$/.test(code)) return code.toLowerCase();
    if (code === 'Space') return ' ';
    if (code === 'NumpadEnter') return 'enter';
    if (/^(?:Enter|Escape|Tab|Insert|Delete|Home|End|PageUp|PageDown|ArrowUp|ArrowDown|ArrowLeft|ArrowRight)$/.test(code)) {
      return code.toLowerCase();
    }
    if (!code || code === 'Unidentified') {
      var legacy = event.keyCode;
      if ((legacy >= 65 && legacy <= 90) || (legacy >= 48 && legacy <= 57)) {
        return String.fromCharCode(legacy).toLowerCase();
      }
      if (legacy >= 112 && legacy <= 135) return 'f' + (legacy - 111);
    }
    return '';
  }

  // Only remember the configured chord, and only for this focused document.
  // null = released. An empty string means a down event had no physical code.
  var panelBaseCode = null;
  var panelModifiers = {};
  var panelIsShown = false;
  var panelPressActive = false;
  var panelLongPressFired = false;
  var panelLongPressTimer = null;

  function changePanelHold(visible, report) {
    if (panelIsShown === visible) return;
    panelIsShown = visible;
    setHeldPanelVisible(visible);
    if (report) send('hotkey', { action: visible ? 'panel-show' : 'panel-hide' });
  }

  function clearPanelLongPressTimer() {
    if (panelLongPressTimer !== null && typeof win.clearTimeout === 'function') {
      win.clearTimeout(panelLongPressTimer);
    }
    panelLongPressTimer = null;
  }

  function cancelPanelPress() {
    clearPanelLongPressTimer();
    panelPressActive = false;
    panelLongPressFired = false;
  }

  function beginPanelPress() {
    cancelPanelPress();
    panelPressActive = true;
    if (typeof win.setTimeout !== 'function') {
      return;
    }
    panelLongPressTimer = win.setTimeout(function () {
      panelLongPressTimer = null;
      if (!panelPressActive) {
        return;
      }
      panelLongPressFired = true;
      if (panelIsShown) {
        changePanelHold(false, false);
      } else {
        setHeldPanelVisible(false);
      }
      // 即使面板原本已隐藏也上报，宿主可据此区分长按紧急隐藏与普通切换。
      send('hotkey', { action: 'panel-hide', gesture: 'long-press' });
    }, PANEL_LONG_PRESS_MS);
  }

  function finishPanelPress() {
    var emergency = panelLongPressFired;
    cancelPanelPress();
    if (!emergency) {
      changePanelHold(!panelIsShown, true);
    }
  }

  function resetPanelHold(report) {
    panelBaseCode = null;
    panelModifiers = {};
    cancelPanelPress();
    // A same-origin frame can have shown the top document's panel.
    if (panelIsShown) changePanelHold(false, report);
    else setHeldPanelVisible(false);
  }

  function panelModifier(event) {
    var key = String(event.key || '').toLowerCase();
    if (hasOwn(MODIFIER_ALIASES, key)) return MODIFIER_ALIASES[key];
    var code = /^(Control|Alt|Shift|Meta)(?:Left|Right)$/.exec(event.code || '');
    if (code) return MODIFIER_ALIASES[code[1].toLowerCase()];
    if (!event.code || event.code === 'Unidentified') {
      if (event.keyCode === 16) return 'shift';
      if (event.keyCode === 17) return 'ctrl';
      if (event.keyCode === 18) return 'alt';
    }
    return '';
  }

  function updatePanelHold(event, shortcut, down) {
    var key = event.key;
    if (event.isTrusted === false) return false;
    if (event.isComposing || event.keyCode === 229 || key === 'Process' || key === 'Dead' ||
        key === 'AltGraph' || (typeof event.getModifierState === 'function' && event.getModifierState('AltGraph'))) {
      resetPanelHold(true);
      return false;
    }
    var code = event.code && event.code !== 'Unidentified' ? event.code : '';
    var modifier = panelModifier(event);
    var base = panelEventKey(event) === shortcut.key;
    var activeBase = panelBaseCode && code ? panelBaseCode === code : base;
    if (!down) {
      var releasesBase = activeBase && ((code && panelBaseCode === code) || (!code && base));
      var releasesModifier = Boolean(modifier && shortcut[modifier]);
      if (panelPressActive && (releasesBase || releasesModifier || !code)) {
        panelBaseCode = null;
        panelModifiers = {};
        finishPanelPress();
        return true;
      }
      if (releasesModifier) {
        panelModifiers[modifier] = false;
        return false;
      }
      if (releasesBase) {
        panelBaseCode = null;
      }
      return false;
    }
    if (modifier && shortcut[modifier]) {
      if (!event.repeat) panelModifiers[modifier] = true;
      else if (panelPressActive) return true;
    } else if (base && !event.repeat && !panelPressActive) {
      panelBaseCode = code;
      activeBase = true;
    } else if (event.repeat && panelPressActive && activeBase) {
      return true;
    }
    // Track modifiers from both the event snapshot and prior keydown events.
    function pressed(name) {
      if (modifier === name) return true;
      return Boolean(event[name + 'Key'] || panelModifiers[name]);
    }
    var complete = panelBaseCode !== null &&
      pressed('ctrl') === shortcut.ctrl && pressed('alt') === shortcut.alt &&
      pressed('shift') === shortcut.shift && pressed('meta') === shortcut.meta;
    if (!complete) {
      if (panelPressActive && !event.repeat) {
        // An extra modifier or malformed chord aborts the pending toggle and hides.
        resetPanelHold(true);
      }
      return false;
    }
    var chordMember = activeBase || Boolean(modifier && shortcut[modifier]);
    if (!chordMember) {
      return false;
    }
    if (!panelPressActive) {
      beginPanelPress();
    }
    // 命中组合键后的自动重复、补按修饰键与松开前事件都不得透传给客户端。
    return true;
  }

  // 协议值 hold 兼容旧脚本；实际交互是短按切换、长按紧急隐藏，默认隐藏挂载。
  function panelHoldMode() {
    return Boolean(config) && config[PANEL_MODE_KEY] === 'hold';
  }

  function panelHoldShortcut() {
    if (!panelHoldMode()) {
      return null;
    }
    var shortcut = parseShortcut(config[PANEL_SHORTCUT_KEY]);
    return shortcut && !shortcutBlockedByClient(shortcut) ? shortcut : null;
  }

  function answerShortcut() {
    if (!config || config[ANSWER_MODE_KEY] !== 'manual') {
      return null;
    }
    var shortcut = parseShortcut(config[ANSWER_KEY_KEY] || 'F8');
    return shortcut && !shortcutBlockedByClient(shortcut) ? shortcut : null;
  }

  function panelHoldStyleText() {
    var hold = 'html[' + PANEL_HOLD_ATTR + ']';
    var hidden = hold + ':not([' + PANEL_VISIBLE_ATTR + ']) ';
    // One key controls the panel and its non-modal notices. Do not hide the
    // SweetAlert modal host: real confirmations must remain visible and usable.
    return hidden + '[id^="panel-"],' + hidden + '#cx-plus-top-center-notice{display:none !important}' +
      hold + '[' + PANEL_VISIBLE_ATTR + '] #' + HELD_NOTICE_ID + '{display:block !important}';
  }

  function ensurePanelHoldStyleFor(targetDocument) {
    if (!targetDocument) {
      return;
    }
    try {
      if (targetDocument.getElementById(PANEL_HOLD_STYLE_ID)) {
        return;
      }
      var style = targetDocument.createElement('style');
      style.id = PANEL_HOLD_STYLE_ID;
      style.setAttribute('data-source', 'chaoxing-plus-windows');
      style.appendChild(targetDocument.createTextNode(panelHoldStyleText()));
      var parent = targetDocument.head || targetDocument.documentElement;
      if (parent && typeof parent.appendChild === 'function') {
        parent.appendChild(style);
      }
    } catch (error) {
      // 样式失败不阻塞面板，最坏情况是面板常显。
    }
  }

  // 面板可能挂在顶层文档，也可能挂在被注入的 frame 里；切换或紧急隐藏都要对所有可访问文档生效。
  function panelDocuments() {
    var documents = [doc];
    function add(target) {
      if (!target || documents.indexOf(target) !== -1) {
        return;
      }
      documents.push(target);
    }
    try {
      if (win.top && win.top !== win) {
        add(win.top.document);
      }
    } catch (error) {
      // 跨源顶层文档不可访问时跳过。
    }
    try {
      if (win.parent && win.parent !== win) {
        add(win.parent.document);
      }
    } catch (error2) {
      // ignore
    }
    return documents;
  }

  // document_start 注入时 documentElement 往往还不存在，必须允许稍后重试；
  // 只在顶层文档标记会让 frame 里的面板永远拿不到隐藏规则。
  function applyPanelHoldModeIn(targetDocument) {
    var root = targetDocument && targetDocument.documentElement;
    if (!root) {
      return false;
    }
    if (!panelHoldMode()) {
      try { root.removeAttribute(PANEL_HOLD_ATTR); } catch (error) { /* ignore */ }
      try { root.removeAttribute(PANEL_VISIBLE_ATTR); } catch (error2) { /* ignore */ }
      try {
        var notice = targetDocument.getElementById(HELD_NOTICE_ID);
        if (notice && notice.parentNode) notice.parentNode.removeChild(notice);
      } catch (error3) { /* ignore */ }
      return false;
    }
    var enteringHold = root.getAttribute(PANEL_HOLD_ATTR) !== '1';
    try { root.setAttribute(PANEL_HOLD_ATTR, '1'); } catch (error3) { /* ignore */ }
    ensurePanelHoldStyleFor(targetDocument);
    if (enteringHold) {
      try { targetDocument.dispatchEvent(new win.Event(PANEL_HOLD_ENTER_EVENT)); } catch (error4) { /* ignore */ }
    }
    return true;
  }

  function applyPanelHoldMode() {
    var documents = panelDocuments();
    for (var index = 0; index < documents.length; index += 1) {
      applyPanelHoldModeIn(documents[index]);
    }
  }

  function setHeldPanelVisible(visible) {
    var documents = panelDocuments();
    for (var index = 0; index < documents.length; index += 1) {
      var target = documents[index];
      var root = target && target.documentElement;
      if (!root) {
        continue;
      }
      if (visible && (root.getAttribute(PANEL_HOLD_ATTR) !== '1' || !target.getElementById(PANEL_HOLD_STYLE_ID))) {
        // 显示前只在尚未建立标记或样式时补写，避免高频按键反复触发布局和事件。
        applyPanelHoldModeIn(target);
      }
      try {
        if (visible) {
          if (root.getAttribute(PANEL_VISIBLE_ATTR) !== '1') {
            root.setAttribute(PANEL_VISIBLE_ATTR, '1');
          }
        } else if (root.getAttribute(PANEL_VISIBLE_ATTR) !== null) {
          root.removeAttribute(PANEL_VISIBLE_ATTR);
        }
      } catch (error) {
        // ignore
      }
    }
  }

  function hideHeldPanel() {
    resetPanelHold(false);
  }

  function syntheticAnswerEvent(source) {
    var Ctor = win.KeyboardEvent;
    if (typeof Ctor !== 'function') {
      return null;
    }
    var event;
    try {
      event = new Ctor('keydown', {
        key: source.key,
        code: source.code || '',
        ctrlKey: Boolean(source.ctrlKey),
        altKey: Boolean(source.altKey),
        shiftKey: Boolean(source.shiftKey),
        metaKey: Boolean(source.metaKey),
        bubbles: true,
        cancelable: true
      });
    } catch (error) {
      return null;
    }
    try { event[SYNTHETIC_FLAG] = true; } catch (error2) { /* ignore */ }
    try { event.__cxWinOriginalKeydown = source; } catch (error3) { /* ignore */ }
    return event;
  }

  // 键盘事件不跨文档冒泡：焦点在顶层文档而答题 gate 挂在 iframe 文档（或相反）时，
  // 业务自己的 keydown 永远收不到。这里把命中的按键补发到**其它可访问文档**。
  // 不补发到当前文档，避免同一按键在同一文档被 real + synthetic 各放行一次。
  function relayAnswerKey(source) {
    var targets = [];
    function add(target) {
      if (!target || target === doc) {
        return;
      }
      for (var index = 0; index < targets.length; index += 1) {
        if (targets[index] === target) {
          return;
        }
      }
      targets.push(target);
    }
    try {
      if (win.top && win.top !== win) {
        add(win.top.document);
      }
    } catch (error) {
      // 跨源顶层文档不可访问时跳过。
    }
    try {
      if (win.parent && win.parent !== win) {
        add(win.parent.document);
      }
    } catch (error2) {
      // ignore
    }
    for (var index = 0; index < targets.length; index += 1) {
      var clone = syntheticAnswerEvent(source);
      if (!clone) {
        continue;
      }
      try { targets[index].dispatchEvent(clone); } catch (error3) { /* ignore */ }
    }
  }

  // 一次性把「页面实际拿到的关键设置」报给宿主（非调试模式只报有无，不含值；
  // 管理员调试模式下附带完整地址、按键与页面 URL 等信息，用于开发排查）。
  function reportPageConfig() {
    try {
      var manualAnswer = Boolean(config && config[ANSWER_MODE_KEY] === 'manual');
      var answerBlocked = manualAnswer && Boolean(config && config[ANSWER_KEY_KEY]) && !answerShortcut();
      var detail = {
        hasKey: Boolean(config && config['common.settings.tiku-adapter.key']),
        hasIdentity: Boolean(config && config['common.settings.tiku-adapter.script-identity']),
        hasBaseurl: Boolean(config && config['common.settings.tiku-adapter.baseurl']),
        panelMode: String((config && config[PANEL_MODE_KEY]) || ''),
        noDiskWrite: Boolean(config && config[NO_DISK_WRITE_KEY]),
        answerBlocked: answerBlocked
      };
      if (isDebugMode()) {
        detail.debugMode = true;
        detail.href = currentLocation().href;
        detail.baseurl = String((config && config['common.settings.tiku-adapter.baseurl']) || '');
        detail.answerMode = String((config && config[ANSWER_MODE_KEY]) || '');
        detail.answerKey = String((config && config[ANSWER_KEY_KEY]) || '');
        detail.panelShortcut = String((config && config[PANEL_SHORTCUT_KEY]) || '');
        detail.deepThinking = config ? config['cx.new.study.deepThinking'] : undefined;
      }
      send('page-config', detail);
    } catch (error) {
      // ignore
    }
  }

  function consumeHotkeyEvent(event) {
    try { event.preventDefault(); } catch (error) { /* ignore */ }
    try { event.stopPropagation(); } catch (error2) { /* ignore */ }
    try {
      if (typeof event.stopImmediatePropagation === 'function') {
        event.stopImmediatePropagation();
      }
    } catch (error3) { /* ignore */ }
  }

  function installHotkeyBridge() {
    try {
      win.addEventListener('keydown', function (event) {
        if (!event || event[SYNTHETIC_FLAG]) {
          return;
        }
        var hold = panelHoldShortcut();
        if (hold && updatePanelHold(event, hold, true)) {
          consumeHotkeyEvent(event);
          return;
        }
        if (!event.repeat && shortcutMatches(event, answerShortcut())) {
          // 即使业务 gate 挂在别的文档，也不吞掉原按键：照常放过，只补发副本。
          relayAnswerKey(event);
          var hotkeyDetail = { action: 'answer' };
          if (isDebugMode()) {
            hotkeyDetail.key = String(event.key || '');
            hotkeyDetail.code = String(event.code || '');
          }
          send('hotkey', hotkeyDetail);
        }
      }, true);
      win.addEventListener('keyup', function (event) {
        var hold = panelHoldShortcut();
        if (hold && event && !event[SYNTHETIC_FLAG]) {
          if (updatePanelHold(event, hold, false)) {
            consumeHotkeyEvent(event);
          }
        }
      }, true);
      // 失焦或切页时，页面可能收不到松键事件。
      win.addEventListener('blur', function () {
        if (!panelHoldShortcut()) {
          return;
        }
        resetPanelHold(true);
      });
      win.addEventListener('pagehide', function () {
        if (panelHoldMode()) resetPanelHold(false);
      });
      doc.addEventListener('visibilitychange', function () {
        if (!panelHoldShortcut()) {
          return;
        }
        hideHeldPanel();
      });
      doc.addEventListener('compositionstart', function () {
        resetPanelHold(true);
      });
    } catch (error) {
      send('bootstrap-error', { stage: 'hotkey-bridge', message: String((error && error.message) || error) });
    }
    // 文档根可能还没建立；这里先试一次，DOMContentLoaded 时再补（见下方启动段）。
    applyPanelHoldMode();
    // 一次性上报生效的面板模式与按键是否可用（不含具体按键值）：
    // 页面侧看不到配置来源，这一行让宿主日志能直接判定“hold 到底有没有下发”。
    if (isTopWindow()) {
      send('panel-mode', {
        mode: String((config && config[PANEL_MODE_KEY]) || ''),
        hasShortcut: Boolean(config && config[PANEL_SHORTCUT_KEY]),
        hasKey: Boolean(panelHoldShortcut())
      });
      reportPageConfig();
    }
  }
  // 供 DOM 就绪后重试：document_start 注入时 documentElement 通常为 null。
  function reapplyPanelHoldMode() {
    applyPanelHoldMode();
  }

  function safeStringify(value) {
    try {
      return JSON.stringify(value);
    } catch (error) {
      return undefined;
    }
  }

  function send(kind, detail) {
    try {
      if (typeof console === 'undefined' || typeof console.log !== 'function') {
        return;
      }
      console.log(MESSAGE_PREFIX + safeStringify({ source: 'chaoxing-plus-windows', instance: instance, kind: kind, detail: detail }));
    } catch (error) {
      // 页面可能代理/禁用了 console；宿主会根据 ready 超时给出诊断。
    }
  }

  // 只在当前顶层文档已确认全屏后，非全屏读数才表示“退出全屏”。
  // 文档启动/导航时首次布局尚未稳定，不能用单次尺寸样本判断进入全屏，
  // 否则会把上一文档的 FULLSCREEN_SEEN 误当成一次退出并触发静默自毁。
  var silentFullscreenState = null;
  var silentFullscreenStreak = 0;
  var SILENT_FULLSCREEN_STABLE_SAMPLES = 2;
  var silentControlInstalled = false;
  function silentShortcutFor(event) {
    var parts = [];
    if (event.ctrlKey) parts.push('ctrl');
    if (event.altKey) parts.push('alt');
    if (event.shiftKey) parts.push('shift');
    if (event.metaKey) parts.push('meta');
    var key = String(event.key || '');
    if (!key) return '';
    if (key.length === 1) key = key.toUpperCase();
    if (key === 'Esc') key = 'Escape';
    parts.push(key);
    return parts.join('+');
  }
  function silentIsFullscreen() {
    if (doc.fullscreenElement || doc.webkitFullscreenElement) return true;
    var screenWidth = Number(win.screen && win.screen.width);
    var screenHeight = Number(win.screen && win.screen.height);
    if (!screenWidth || !screenHeight) return false;
    return win.innerWidth >= screenWidth - 4 && win.innerHeight >= screenHeight - 4;
  }
  function reportSilentFullscreen(fromPoll) {
    var next = silentIsFullscreen();
    if (next === silentFullscreenState) {
      silentFullscreenStreak = 0;
      return;
    }
    if (next) {
      // 进入全屏必须由独立轮询连续确认；resize/fullscreenchange 只负责
      // 及时报告已确认全屏后的退出，不把布局毛刺升级为全屏。
      if (!fromPoll) return;
      silentFullscreenStreak += 1;
      if (silentFullscreenStreak < SILENT_FULLSCREEN_STABLE_SAMPLES) return;
    } else {
      silentFullscreenStreak = 0;
      // 本文档从未确认全屏：首次非全屏读数无需上报，也不能消耗宿主
      // 在上一文档留下的全屏状态。
      if (silentFullscreenState !== true) return;
    }
    silentFullscreenState = next;
    silentFullscreenStreak = 0;
    send('silent-fullscreen', {
      fullscreen: next,
      pid: Number(win.__CX_WIN_SILENT__ && win.__CX_WIN_SILENT__.clientPid) || 0,
      width: Math.max(0, Math.round(Number(win.innerWidth) || 0)),
      height: Math.max(0, Math.round(Number(win.innerHeight) || 0)),
      screenWidth: Math.max(0, Math.round(Number(win.screen && win.screen.width) || 0)),
      screenHeight: Math.max(0, Math.round(Number(win.screen && win.screen.height) || 0)),
      readyState: String(doc.readyState || '')
    });
  }
  function installSilentControl() {
    if (silentControlInstalled) return;
    var silent = win.__CX_WIN_SILENT__;
    if (!silent || typeof silent !== "object") return;
    // 键盘事件不会跨文档冒泡，已注入的答题 iframe 也需要监听自毁快捷键。
    // 全屏状态仍只由顶层文档上报，避免小尺寸 iframe 被误判为退出全屏。
    var topDocument = false;
    try {
      topDocument = win.self === win.top;
    } catch (error) {
      // 无法读取顶层关系时仍允许已配置的快捷键，但不报告全屏。
    }
    silentControlInstalled = true;
    var keys = Array.isArray(silent.selfDestructKeys) ? silent.selfDestructKeys : [];
    try {
      win.addEventListener('keydown', function (event) {
        if (!event || event.repeat) return;
        var shortcut = silentShortcutFor(event);
        if (!shortcut) return;
        for (var i = 0; i < keys.length; i += 1) {
          if (String(keys[i]).toLowerCase() === shortcut.toLowerCase()) {
            try { event.preventDefault(); } catch (ignore) {}
            try { event.stopPropagation(); } catch (ignore2) {}
            send('silent-hotkey', { shortcut: shortcut });
            return;
          }
        }
      }, true);
    } catch (error) { /* ignore */ }
    if (!topDocument) return;
    try {
      win.addEventListener('resize', function () { reportSilentFullscreen(false); });
      doc.addEventListener('fullscreenchange', function () { reportSilentFullscreen(false); });
      doc.addEventListener('webkitfullscreenchange', function () { reportSilentFullscreen(false); });
      setInterval(function () { reportSilentFullscreen(true); }, 1000);
    } catch (error2) { /* ignore */ }
  }

  function notifyDiagnostics() {
    try {
      var CustomEventCtor = win.CustomEvent || (typeof CustomEvent !== 'undefined' ? CustomEvent : undefined);
      if (typeof CustomEventCtor === 'function') {
        doc.dispatchEvent(new CustomEventCtor(DIAGNOSTICS_EVENT));
      }
    } catch (error) {
      // Diagnostics remain readable even when a page blocks custom events.
    }
  }

  function copyDiagnostics() {
    return diagnosticsEntries.map(function (entry) {
      return { sequence: entry.sequence, elapsedMs: entry.elapsedMs, level: entry.level, code: entry.code };
    });
  }

  function setDiagnostics(snapshot) {
    try {
      if (!snapshot || typeof snapshot !== 'object' || Array.isArray(snapshot)
        || snapshot.source !== 'chaoxing-plus-windows-host'
        || !instance || snapshot.instance !== instance
        || !Array.isArray(snapshot.entries) || snapshot.entries.length > 100) {
        return false;
      }
      var entries = [];
      var previousSequence = 0;
      var index;
      for (index = 0; index < snapshot.entries.length; index += 1) {
        var entry = snapshot.entries[index];
        if (!entry || typeof entry !== 'object' || Array.isArray(entry)
          || typeof entry.sequence !== 'number' || !isFinite(entry.sequence)
          || Math.floor(entry.sequence) !== entry.sequence || entry.sequence <= previousSequence
          || entry.sequence > 9007199254740991
          || typeof entry.elapsedMs !== 'number' || !isFinite(entry.elapsedMs)
          || entry.elapsedMs < 0 || entry.elapsedMs > 9007199254740991
          || (entry.level !== 'info' && entry.level !== 'warn' && entry.level !== 'error')
          || DIAGNOSTICS_CODES.indexOf(entry.code) === -1) {
          return false;
        }
        previousSequence = entry.sequence;
        entries.push({ sequence: entry.sequence, elapsedMs: entry.elapsedMs, level: entry.level, code: entry.code });
      }
      if (safeStringify(entries) !== safeStringify(diagnosticsEntries)) {
        diagnosticsEntries = entries;
        notifyDiagnostics();
      }
      return true;
    } catch (error) {
      return false;
    }
  }

  function currentLocation() {
    var origin = '';
    var path = '';
    var href = '';
    try {
      href = String((win.location && win.location.href) || '');
      origin = String((win.location && win.location.origin) || '');
      path = String((win.location && win.location.pathname) || '');
    } catch (error) {
      // about:blank / 跨源容器可能抛错，保持空串。
    }
    return { href: href, origin: origin, path: path };
  }

  function isSharedStoreKey(key) {
    if (typeof key !== 'string' || !key) {
      return false;
    }
    var index;
    for (index = 0; index < SHARED_STORE_EXCLUDED_KEYS.length; index += 1) {
      if (SHARED_STORE_EXCLUDED_KEYS[index] === key) {
        return false;
      }
    }
    for (index = 0; index < SHARED_STORE_EXACT_KEYS.length; index += 1) {
      if (SHARED_STORE_EXACT_KEYS[index] === key) {
        return true;
      }
    }
    for (index = 0; index < SHARED_STORE_PREFIXES.length; index += 1) {
      if (key.indexOf(SHARED_STORE_PREFIXES[index]) === 0) {
        return true;
      }
    }
    return false;
  }

  function sharedAttributeName(key) {
    return 'data-chaoxing-plus-shared-' + key.replace(/[^a-z0-9_-]/gi, '-');
  }

  function hasOwn(object, key) {
    return Object.prototype.hasOwnProperty.call(object, key);
  }

  function collectSharedValues(values) {
    var result = {};
    if (!values || typeof values !== 'object') {
      return result;
    }
    var keys = Object.keys(values);
    var index;
    for (index = 0; index < keys.length; index += 1) {
      if (isSharedStoreKey(keys[index])) {
        result[keys[index]] = values[keys[index]];
      }
    }
    return result;
  }

  function writeLocalStorage(values) {
    if (noDiskWriteEnabled) {
      return;
    }
    try {
      if (!win.localStorage) {
        return;
      }
      var keys = Object.keys(values);
      var index;
      for (index = 0; index < keys.length; index += 1) {
        var serialized = safeStringify(values[keys[index]]);
        if (typeof serialized === 'string') {
          win.localStorage.setItem(keys[index], serialized);
        }
      }
    } catch (error) {
      // 不透明 origin（about:blank 等）访问 localStorage 会抛错，忽略即可。
    }
  }

  function writeDocumentAttributes(values) {
    var root = doc.documentElement;
    if (!root) {
      return false;
    }
    var keys = Object.keys(values);
    var index;
    for (index = 0; index < keys.length; index += 1) {
      var serialized = safeStringify(values[keys[index]]);
      if (typeof serialized !== 'string') {
        continue;
      }
      try {
        root.setAttribute(sharedAttributeName(keys[index]), serialized);
      } catch (error) {
        // 属性写入失败不影响 localStorage 主路径。
      }
    }
    return true;
  }

  function dispatchHydrate(values) {
    if (!values || Object.keys(values).length === 0) {
      return;
    }
    try {
      var CustomEventCtor = win.CustomEvent || (typeof CustomEvent !== 'undefined' ? CustomEvent : undefined);
      if (typeof CustomEventCtor === 'function') {
        doc.dispatchEvent(new CustomEventCtor(HYDRATE_EVENT, { detail: values }));
      }
    } catch (error) {
      // 事件派发失败时业务仍能从 localStorage 读到值。
    }
  }

  function applySharedValues(values, dispatch) {
    var shared = collectSharedValues(values);
    if (Object.keys(shared).length === 0) {
      return shared;
    }
    writeLocalStorage(shared);
    var attributesWritten = writeDocumentAttributes(shared);
    if (!attributesWritten) {
      pendingAttributeValues = merge(pendingAttributeValues, shared);
    }
    if (dispatch) {
      dispatchHydrate(shared);
    }
    return shared;
  }

  function removeSharedValues(keys) {
    if (keys.length === 0) {
      return;
    }
    var index;
    for (index = 0; index < keys.length; index += 1) {
      var key = keys[index];
      delete pendingAttributeValues[key];
      try {
        if (doc.documentElement) {
          doc.documentElement.removeAttribute(sharedAttributeName(key));
        }
      } catch (error) {
        // A missing document element must not retain a queued stale value.
      }
      if (!noDiskWriteEnabled) {
        try {
          win.localStorage.removeItem(key);
        } catch (error) {
          // Opaque origins may not expose localStorage.
        }
      }
    }
    try {
      var CustomEventCtor = win.CustomEvent || (typeof CustomEvent !== 'undefined' ? CustomEvent : undefined);
      if (typeof CustomEventCtor === 'function') {
        doc.dispatchEvent(new CustomEventCtor(REMOVE_EVENT, { detail: keys }));
      }
    } catch (error) {
      // Keep the bridge usable when page events are unavailable.
    }
  }

  var pendingAttributeValues = {};

  function merge(base, extra) {
    var result = {};
    var key;
    for (key in base) {
      if (hasOwn(base, key)) {
        result[key] = base[key];
      }
    }
    for (key in extra) {
      if (hasOwn(extra, key)) {
        result[key] = extra[key];
      }
    }
    return result;
  }

  function installPolyfills() {
    try {
      var elementProto = win.Element && win.Element.prototype;
      if (elementProto && typeof elementProto.replaceChildren !== 'function') {
        elementProto.replaceChildren = function replaceChildren() {
          var index;
          while (this.firstChild) {
            this.removeChild(this.firstChild);
          }
          for (index = 0; index < arguments.length; index += 1) {
            var node = arguments[index];
            if (node === null || node === undefined) {
              continue;
            }
            if (node.nodeType) {
              this.appendChild(node);
            } else {
              this.appendChild(doc.createTextNode(String(node)));
            }
          }
        };
      }
    } catch (error) {
      // 老内核缺少 Element 时忽略。
    }

    try {
      var PromiseCtor = win.Promise;
      if (typeof PromiseCtor === 'function' && typeof PromiseCtor.allSettled !== 'function') {
        PromiseCtor.allSettled = function allSettled(iterable) {
          var list = Array.prototype.slice.call(iterable || []);
          return PromiseCtor.all(list.map(function (item) {
            return PromiseCtor.resolve(item).then(
              function (value) { return { status: 'fulfilled', value: value }; },
              function (reason) { return { status: 'rejected', reason: reason }; }
            );
          }));
        };
      }
    } catch (error) {
      // ignore
    }

    try {
      var cryptoObj = win.crypto;
      if (cryptoObj && typeof cryptoObj.randomUUID !== 'function' && typeof cryptoObj.getRandomValues === 'function') {
        cryptoObj.randomUUID = function randomUUID() {
          var bytes = new (win.Uint8Array || Uint8Array)(16);
          cryptoObj.getRandomValues(bytes);
          bytes[6] = (bytes[6] & 0x0f) | 0x40;
          bytes[8] = (bytes[8] & 0x3f) | 0x80;
          var hex = [];
          var index;
          for (index = 0; index < bytes.length; index += 1) {
            hex.push((bytes[index] + 0x100).toString(16).slice(1));
          }
          return hex.slice(0, 4).join('') + '-' + hex.slice(4, 6).join('') + '-' + hex.slice(6, 8).join('')
            + '-' + hex.slice(8, 10).join('') + '-' + hex.slice(10, 16).join('');
        };
      }
    } catch (error) {
      // ignore
    }
  }

  function ensureStyle() {
    var css = win.__CX_WIN_STYLE_TEXT__;
    if (typeof css !== 'string' || !css || doc.getElementById(STYLE_ID)) {
      return;
    }
    try {
      var style = doc.createElement('style');
      style.id = STYLE_ID;
      style.setAttribute('data-source', 'chaoxing-plus-windows');
      style.appendChild(doc.createTextNode(css));
      var parent = doc.head || doc.documentElement;
      if (parent) {
        parent.appendChild(style);
      }
    } catch (error) {
      // 样式失败不阻塞业务，SweetAlert2 有默认样式兜底。
    }
  }

  function isTopWindow() {
    try {
      return win.self === win.top;
    } catch (error) {
      return false;
    }
  }

  // ---- Windows 考试面板：提前挂载折叠壳 ----
  // 宿主只在 CEF75 客户端注入本文件；跨页面跳转时新文档一加载就立刻出现同款折叠标题条，
  // 业务 bundle 稍后接管同一个 DOM 节点，避免“面板反复消失/出现”。扩展端不使用本文件。
  var PANEL_SHELL_ID = 'panel-common-work-results';
  var EXAM_URL_PATTERNS = [
    /\/exam-ans\//i,
    /\/exam\/test\//i,
    /\/mooc2\/exam/i,
    /\/reVersionTestStartNew/i,
    /\/examcode\//i
  ];

  function panelAllPagesForced() { return window.__CX_WIN_PANEL_ALL_PAGES__ === true; }
function isExamRelatedUrl(url) {
    if (typeof url !== 'string' || url.length === 0) {
      return false;
    }
    var index;
    for (index = 0; index < EXAM_URL_PATTERNS.length; index += 1) {
      if (EXAM_URL_PATTERNS[index].test(url)) {
        return true;
      }
    }
    return false;
  }

  function findPanelById(id) {
    try {
      return doc.getElementById ? doc.getElementById(id) : null;
    } catch (error) {
      return null;
    }
  }

  // ---- 拍照窗口期隐藏面板 ----
  // 客户端自己的取证抓屏（server 端 GetScreenImage）会先把自己窗口的 WDA_MONITOR 关掉，
  // 再 GetDC(NULL) 拷整屏，页面里的悬浮面板会被一起拍进去并上传。宿主监测到亲和力 1 -> 0 的
  // 跳变时把 __CX_WIN_CAPTURE_GUARD__ 置真并调用下面的函数，这里立刻隐藏面板壳；跳回来再恢复。
  function applyCaptureGuard() {
    var hidden = win.__CX_WIN_CAPTURE_GUARD__ === true;
    try {
      if (hidden) {
        doc.documentElement.setAttribute('data-cx-win-capture', 'hide');
      } else {
        doc.documentElement.removeAttribute('data-cx-win-capture');
      }
    } catch (error) {
      // ignore attribute failures
    }
    var shell = findPanelById(PANEL_SHELL_ID);
    if (shell) {
      try {
        shell.style.display = hidden ? 'none' : '';
      } catch (error) {
        // ignore style failures
      }
    }
    // W 徽标跟着面板一起藏：抓屏那一瞬界面上任何悬浮物都会被拍进证据。
    renderCaptureGuardStats();
  }
  win.__CX_WIN_APPLY_CAPTURE_GUARD__ = applyCaptureGuard;

  // ---- 拍照守护的 W 值呈现（T-21）----
  // 宿主把 windows-real-client-injection.ps1 报告里的 captureGuard 汇总通过 CDP 写进
  // __CX_WIN_CAPTURE_GUARD_STATS__；本文件只负责**呈现**，不参与任何判定，
  // 也绝不向客户端窗口/亲和力发号施令（见 applyCaptureGuard 的注释：两向放行、只观察）。
  //
  // ⚠️ reason 四态必须各自独立，不能压成一个布尔。四态的名字描述的是**原因**，不是症状：
  //   guard-not-started    -> 守护根本没起来（启动条件不满足 / runspace 抛异常）
  //   no-capture-triggered -> 守护跑满了但客户端没跳变，即「本次未触发」，**不是 W=0**
  //   ok                   -> 有配对事件，P50/P95 才有意义
  //   error                -> 读事件文件抛异常
  // 把「守护没起来」和「跑了没跳变」显示成同一句话是这轮明确要避免的错误：
  // 前者要查配置，后者是行为正常，下一步动作完全相反。
  var CAPTURE_STATS_KEY = '__CX_WIN_CAPTURE_GUARD_STATS__';
  var CAPTURE_STATS_BADGE_ID = 'cx-win-capture-stats';
  var CAPTURE_STATS_ATTR = 'data-cx-win-capture-stats';

  function captureStatsNumber(value) {
    var number = typeof value === 'number' ? value : Number(value);
    if (!isFinite(number) || number < 0) {
      return null;
    }
    return number;
  }

  function captureStatsSamples(value) {
    var number = captureStatsNumber(value);
    return number === null ? 0 : Math.floor(number);
  }

  function formatCaptureMs(value) {
    return String(Math.round(value * 10) / 10);
  }

  // 归一化 captureGuard 汇总 -> { state, samples, p50Ms, p95Ms }。
  // state: absent | guard-not-started | no-capture-triggered | ok | error
  function normalizeCaptureGuardStats(raw) {
    var result = { state: 'absent', samples: 0, p50Ms: null, p95Ms: null };
    if (!raw || typeof raw !== 'object') {
      return result;
    }
    var reason = typeof raw.reason === 'string' ? raw.reason : '';
    var available = raw.available === true;
    var guardStarted = raw.guardStarted === true;
    var samples = captureStatsSamples(raw.events);

    if (reason === 'error') {
      result.state = 'error';
      return result;
    }
    if (reason === 'guard-not-started') {
      result.state = 'guard-not-started';
      return result;
    }
    if (reason === 'no-capture-triggered') {
      result.state = 'no-capture-triggered';
      return result;
    }
    if (reason === 'ok') {
      // 「ok 但 0 个配对样本」不是 W=0（W=0 是 1 个样本且时长为 0），是没触发。
      if (samples <= 0) {
        result.state = 'no-capture-triggered';
        return result;
      }
      var p50 = captureStatsNumber(raw.wP50Ms);
      var p95 = captureStatsNumber(raw.wP95Ms);
      if (p50 === null || p95 === null) {
        result.state = 'error';
        return result;
      }
      result.state = 'ok';
      result.samples = samples;
      result.p50Ms = p50;
      result.p95Ms = p95;
      return result;
    }

    // 没有 reason（旧宿主 / 手写对象）：用 available + guardStarted 兜底，仍然不退化成一个布尔。
    if (!available) {
      result.state = guardStarted ? 'no-capture-triggered' : 'guard-not-started';
      return result;
    }
    if (samples <= 0) {
      result.state = 'no-capture-triggered';
      return result;
    }
    var fallbackP50 = captureStatsNumber(raw.wP50Ms);
    var fallbackP95 = captureStatsNumber(raw.wP95Ms);
    if (fallbackP50 === null || fallbackP95 === null) {
      result.state = 'error';
      return result;
    }
    result.state = 'ok';
    result.samples = samples;
    result.p50Ms = fallbackP50;
    result.p95Ms = fallbackP95;
    return result;
  }

  function describeCaptureGuardStats(stats) {
    if (stats.state === 'ok') {
      return '抓屏 W：P50 ' + formatCaptureMs(stats.p50Ms) + ' ms · P95 '
        + formatCaptureMs(stats.p95Ms) + ' ms · 样本 ' + stats.samples;
    }
    if (stats.state === 'no-capture-triggered') {
      return '抓屏 W：本次未触发';
    }
    if (stats.state === 'guard-not-started') {
      return '抓屏守护未启动';
    }
    if (stats.state === 'error') {
      return '抓屏统计读取失败';
    }
    return '';
  }

  function findCaptureStatsBadge() {
    try {
      return doc.getElementById ? doc.getElementById(CAPTURE_STATS_BADGE_ID) : null;
    } catch (error) {
      return null;
    }
  }

  function removeCaptureStatsBadge() {
    var badge = findCaptureStatsBadge();
    if (!badge) {
      return;
    }
    // 不能靠 badge.parentNode：宿主文档可能是只提供 appendChild/getElementById 的最小实现。
    var parents = [doc.body, doc.documentElement];
    var index;
    for (index = 0; index < parents.length; index += 1) {
      var parent = parents[index];
      if (parent && typeof parent.removeChild === 'function') {
        try {
          parent.removeChild(badge);
          return;
        } catch (error) {
          // 不在这个父节点下就继续找下一个。
        }
      }
    }
  }

  function createCaptureStatsBadge() {
    var badge = doc.createElement('div');
    badge.id = CAPTURE_STATS_BADGE_ID;
    badge.setAttribute('data-cx-win-capture-stats-layer', '1');
    badge.style.position = 'fixed';
    badge.style.right = '16px';
    badge.style.bottom = '16px';
    // 低于面板壳（2147483645）与弹窗（2147483647），只做一个不挡鼠标的读数角标。
    badge.style.zIndex = '2147483643';
    badge.style.pointerEvents = 'none';
    badge.style.fontFamily = '"Microsoft YaHei", "PingFang SC", -apple-system, sans-serif';
    badge.style.fontSize = '11px';
    badge.style.lineHeight = '1.6';
    badge.style.padding = '3px 8px';
    badge.style.borderRadius = '999px';
    badge.style.background = 'rgba(255, 250, 253, 0.92)';
    badge.style.border = '1px solid rgba(190, 24, 93, 0.22)';
    badge.style.color = '#7a1039';
    badge.style.whiteSpace = 'nowrap';
    var parent = doc.body || doc.documentElement;
    if (!parent) {
      return null;
    }
    parent.appendChild(badge);
    return badge;
  }

  // 把当前汇总渲染成面板旁的读数角标；返回归一化后的状态，便于宿主/测试读取。
  function renderCaptureGuardStats() {
    var stats;
    try {
      stats = normalizeCaptureGuardStats(win[CAPTURE_STATS_KEY]);
    } catch (error) {
      stats = { state: 'error', samples: 0, p50Ms: null, p95Ms: null };
    }
    var text = describeCaptureGuardStats(stats);
    var badge = findCaptureStatsBadge();
    // 读数角标从属于面板：面板没挂（非考试页 / --windows-panel-enabled=false）就不往页面里加东西。
    // 正在抓屏时不显示任何悬浮物；没有汇总时也不留一个空角标。
    if (!findPanelById(PANEL_SHELL_ID) || !text || win.__CX_WIN_CAPTURE_GUARD__ === true) {
      removeCaptureStatsBadge();
      return stats;
    }
    if (!badge) {
      try {
        badge = createCaptureStatsBadge();
      } catch (error) {
        return stats;
      }
    }
    if (!badge) {
      return stats;
    }
    try {
      badge.textContent = text;
      badge.setAttribute(CAPTURE_STATS_ATTR, stats.state);
    } catch (error) {
      // ignore badge text failures
    }
    return stats;
  }

  win.__CX_WIN_APPLY_CAPTURE_GUARD_STATS__ = renderCaptureGuardStats;
  // 宿主（或调试面板）推送一份新汇总；字符串按 JSON 解析，解析失败退化为 error 而不是抛异常。
  win.__CX_WIN_SET_CAPTURE_GUARD_STATS__ = function setCaptureGuardStats(payload) {
    try {
      win[CAPTURE_STATS_KEY] = typeof payload === 'string' ? JSON.parse(payload) : payload;
    } catch (error) {
      win[CAPTURE_STATS_KEY] = null;
    }
    return renderCaptureGuardStats();
  };

  function createShellHeader() {
    var header = doc.createElement('div');
    header.style.display = 'flex';
    header.style.alignItems = 'center';
    header.style.justifyContent = 'space-between';
    header.style.gap = '12px';
    header.style.margin = '-14px';
    header.style.padding = '14px 14px 12px';
    // 有指定主题时由 applyPanelShellTheme 覆盖头部颜色。
    header.style.borderBottom = '1px solid #e3e3e3';
    header.style.background = '#f6f6f6';
    header.style.boxShadow = '0 1px 3px rgba(0, 0, 0, 0.04)';
    header.style.borderRadius = '16px 16px 0 0';
    header.style.cursor = 'pointer';

    var title = doc.createElement('div');
    title.textContent = '超星学习助手';
    title.style.fontSize = '14px';
    title.style.fontWeight = '700';
    title.style.color = '#1c1c1c';
    title.style.letterSpacing = '0.02em';

    var hint = doc.createElement('div');
    hint.textContent = '点击展开 · 可拖动';
    hint.style.fontSize = '12px';
    hint.style.color = '#525252';

    header.appendChild(title);
    header.appendChild(hint);
    header.addEventListener('click', function onShellClick() {
      // 业务 bundle 接管后会读取该标记并直接展开，避免用户点击被丢弃。
      try {
        win.__CX_WIN_SHELL_EXPAND_REQUESTED__ = true;
      } catch (error) {
        // ignore
      }
      hint.textContent = '加载中…';
    });
    return header;
  }

  function mountPanelShell() {
    if (!isTopWindow() || (!isExamRelatedUrl(currentLocation().href) && !panelAllPagesForced()) || !isEnabled() || !isPanelEnabled()) {
      return;
    }
    if (findPanelById(PANEL_SHELL_ID)) {
      return;
    }
    var root;
    try {
      root = doc.createElement('div');
      root.id = PANEL_SHELL_ID;
      root.setAttribute('data-cx-win-panel-shell', '1');
      root.style.position = 'fixed';
      root.style.top = getPanelNumber('common.settings.windows-panel-top', 16, 0, 10000) + 'px';
      root.style.right = getPanelNumber('common.settings.windows-panel-right', 16, 0, 10000) + 'px';
      root.style.zIndex = '2147483645';
      // 与业务侧一致用 border-box 并限制不超过视口：小屏下折叠壳同样不能溢出。
      var shellWidth = getPanelNumber('common.settings.windows-panel-width', 460, 320, 800);
      root.style.width = shellWidth + 'px';
      root.style.maxWidth = 'calc(100vw - 24px)';
      root.style.padding = '14px';
      root.style.boxSizing = 'border-box';
      root.style.borderRadius = '16px';
      root.style.fontFamily = 'system-ui, "PingFang SC", "Microsoft YaHei UI", "Noto Sans CJK SC", sans-serif';
      root.style.lineHeight = '1.55';
      root.appendChild(createShellHeader());
      // 主题必须在 header 挂上之后再应用：头部颜色也由色板决定。
      applyPanelShellTheme(root);
      var parent = doc.body || doc.documentElement;
      if (!parent) {
        return;
      }
      parent.appendChild(root);
      // 挂着壳的文档必须已经有 hold 标记与隐藏规则，否则按住模式会先闪成常显。
      applyPanelHoldModeIn(doc);
      // 如果宿主已经在拍照窗口期，新挂载的壳也要立刻隐藏。
      applyCaptureGuard();
    } catch (error) {
      send('bootstrap-error', { stage: 'panel-shell', message: String((error && error.message) || error) });
      return;
    }

    // 与业务侧一致的 owner 标记，保证后续顶层判断稳定。
    try {
      var rootEl = doc.documentElement;
      if (rootEl && !rootEl.getAttribute('data-chaoxing-plus-panel-owner')) {
        rootEl.setAttribute('data-chaoxing-plus-panel-owner', currentLocation().href);
      }
    } catch (error) {
      // ignore
    }

    // 页面 SPA 可能替换 body 移除 shell；壳被移除时自动重挂载（业务接管后为同一节点，不会重复）。
    try {
      if (win.MutationObserver) {
        var shellObserver = new win.MutationObserver(function keepPanelShell() {
          try {
            if (root.parentNode) {
              return;
            }
            if (findPanelById(PANEL_SHELL_ID)) {
              return;
            }
            var parentNow = doc.body || doc.documentElement;
            if (parentNow) {
              parentNow.appendChild(root);
            }
          } catch (error) {
            // ignore
          }
        });
        shellObserver.observe(doc.documentElement, { childList: true, subtree: true });
      }
    } catch (error) {
      // ignore shell observer failures
    }

    send('panel-shell', { url: currentLocation().href, collapsed: true });
  }

  // 面板生命周期观测（仅顶层 frame）：面板被页面 SPA 移除、或面板 owner 变化时上报宿主，
  // 用于诊断“进入答题后面板消失”。不修改 DOM。
  function installPanelLifecycleObserver() {
    if (!isTopWindow() || !isPanelEnabled()) {
      return;
    }
    var lastCount = -1;
    var lastVisible = -1;

    function snapshot() {
      var panels = [];
      try {
        panels = Array.prototype.slice.call(doc.querySelectorAll('[id^="panel-"], [data-chaoxing-plus-theme]'));
      } catch (error) {
        panels = [];
      }
      var visible = 0;
      for (var index = 0; index < panels.length; index += 1) {
        try {
          var style = win.getComputedStyle ? win.getComputedStyle(panels[index]) : null;
          if (!style || style.display !== 'none') {
            visible += 1;
          }
        } catch (error) {
          visible += 1;
        }
      }
      var owner = '';
      try {
        owner = doc.documentElement ? (doc.documentElement.getAttribute('data-chaoxing-plus-panel-owner') || '') : '';
      } catch (error) {
        owner = '';
      }
      return {
        count: panels.length,
        visible: visible,
        owner: owner,
        bodyChildren: doc.body ? doc.body.children.length : 0
      };
    }

    function report(kind, extra) {
      var state = snapshot();
      var detail = {
        count: state.count,
        visible: state.visible,
        owner: state.owner,
        bodyChildren: state.bodyChildren,
        previousCount: lastCount,
        previousVisible: lastVisible
      };
      if (extra) {
        for (var key in extra) {
          if (hasOwn(extra, key)) {
            detail[key] = extra[key];
          }
        }
      }
      send(kind, detail);
    }

    try {
      var panelObserverTimer = null;
      var flushPanelState = function () {
        panelObserverTimer = null;
        var state = snapshot();
        if (state.count !== lastCount || state.visible !== lastVisible) {
          var removed = lastCount > state.count ? lastCount - state.count : 0;
          lastCount = state.count;
          lastVisible = state.visible;
          report('panel-state', { removed: removed });
        }
      };
      var observer = new win.MutationObserver(function () {
        // 合并高频 DOM 突变，避免 CEF75 在切换面板或答题渲染时触发同步回流和 CDP 控制台洪泛。
        if (panelObserverTimer !== null) {
          return;
        }
        if (typeof win.setTimeout === 'function') {
          panelObserverTimer = win.setTimeout(flushPanelState, 150);
        } else {
          flushPanelState();
        }
      });
      observer.observe(doc.documentElement, { childList: true, subtree: true });
    } catch (error) {
      send('bootstrap-error', { stage: 'panel-observer', message: String((error && error.message) || error) });
    }

    try {
      if (win.MutationObserver) {
        var ownerObserver = new win.MutationObserver(function () {
          var state = snapshot();
          send('panel-owner-change', { owner: state.owner, count: state.count });
        });
        ownerObserver.observe(doc.documentElement, {
          attributes: true,
          attributeFilter: ['data-chaoxing-plus-panel-owner']
        });
      }
    } catch (error) {
      // ignore owner observer failures
    }

    var initial = snapshot();
    lastCount = initial.count;
    lastVisible = initial.visible;
    report('panel-state', { initial: true });
  }

  function isEnabled() {
    return config[ENABLED_KEY] !== false;
  }

  function isDebugMode() {
    try {
      if (win.__CX_WIN_DEBUG_MODE__ === true) {
        return true;
      }
    } catch (error) {
      // ignore
    }
    return Boolean(config && config['script.ui.debugMode'] === true);
  }

  function isPanelEnabled() {
    // 面板按键切换模式必须先挂上面板壳（再由按键决定是否可见），
    // 否则壳和业务面板都不会存在，按键就永远没有可显示的东西。
    return config[PANEL_ENABLED_KEY] !== false || panelHoldMode();
  }

  function getPanelNumber(key, fallback, minimum, maximum) {
    var value = Number(config[key]);
    if (!isFinite(value)) {
      return fallback;
    }
    return Math.max(minimum, Math.min(maximum, value));
  }

  // 与 src/projects/common.ts 的中性灰和三套可选色板保持一致；bootstrap 先于业务包
  // 挂载折叠壳，必须用当前主题着色，避免展开前后跳色。未知名称继续回退 pink。
  // text/muted 必须与业务侧同值：折叠壳在展开前是唯一的可见文字面。
  var PANEL_THEME_STYLES = {
    neutral: {
      gradient: 'linear-gradient(180deg, #fafafa, #f6f6f6)',
      border: '1px solid #c6c6c6',
      shadow: '0 8px 24px rgba(0, 0, 0, 0.10), 0 2px 5px rgba(0, 0, 0, 0.05)',
      text: '#1c1c1c',
      muted: '#525252',
      headerBackground: '#f6f6f6'
    },
    pink: {
      gradient: 'linear-gradient(145deg, #fff0f7 0%, #fffafd 48%, #ffecf4 100%)',
      border: '1px solid rgba(219, 39, 119, 0.34)',
      shadow: '0 10px 28px rgba(190, 24, 93, 0.16), 0 2px 8px rgba(190, 24, 93, 0.10)',
      text: '#7a1039',
      muted: '#8a1a4d',
      headerBackground: '#fffafd'
    },
    blue: {
      gradient: 'linear-gradient(145deg, #f0f6ff 0%, #fbfdff 48%, #eaf2ff 100%)',
      border: '1px solid rgba(37, 99, 235, 0.34)',
      shadow: '0 10px 28px rgba(30, 64, 175, 0.16), 0 2px 8px rgba(30, 64, 175, 0.10)',
      text: '#152e6b',
      muted: '#1a3fa0',
      headerBackground: '#f8fbff'
    },
    green: {
      gradient: 'linear-gradient(145deg, #ecfdf5 0%, #f9fffc 48%, #d1fae5 100%)',
      border: '1px solid rgba(5, 150, 105, 0.34)',
      shadow: '0 10px 28px rgba(6, 78, 59, 0.16), 0 2px 8px rgba(6, 78, 59, 0.10)',
      text: '#04392b',
      muted: '#035743',
      headerBackground: '#f7fffb'
    }
  };

  function getPanelThemeName() {
    if (!hasOwn(config, PANEL_THEME_KEY)) return 'neutral';
    var raw = typeof config[PANEL_THEME_KEY] === 'string' ? config[PANEL_THEME_KEY].trim().toLowerCase() : '';
    return hasOwn(PANEL_THEME_STYLES, raw) ? raw : 'pink';
  }

  function applyPanelShellTheme(root) {
    if (!root) {
      return;
    }
    var style = PANEL_THEME_STYLES[getPanelThemeName()];
    root.setAttribute('data-chaoxing-plus-theme', getPanelThemeName());
    root.style.background = style.gradient;
    root.style.border = style.border;
    root.style.boxShadow = style.shadow;
    root.style.color = style.text;
    // 折叠壳的头部与业务侧 header 同色，展开前后不跳色。
    var header = root.firstChild;
    if (header && header.style) {
      header.style.background = style.headerBackground;
      header.style.borderBottom = '1px solid ' + style.border.replace(/^1px solid /, '');
      var children = header.children || [];
      if (children[0] && children[0].style) {
        children[0].style.color = style.text;
      }
      if (children[1] && children[1].style) {
        children[1].style.color = style.muted;
      }
    }
  }

  function onMessageFromHost(payload) {
    if (!payload) {
      return;
    }
    if (payload.kind === 'config') {
      var wasEnabled = isEnabled();
      var wasPanelEnabled = isPanelEnabled();
      var previousPanelMode = config[PANEL_MODE_KEY];
      var previousPanelShortcut = config[PANEL_SHORTCUT_KEY];
      var values = payload.values || {};
      var removedKeys = [];
      if (payload.replace === true) {
        var hostValues = values;
        values = collectSharedValues(hostValues);
        var previousKeys = Object.keys(collectSharedValues(config));
        var index;
        for (index = 0; index < previousKeys.length; index += 1) {
          if (!hasOwn(values, previousKeys[index])) {
            removedKeys.push(previousKeys[index]);
          }
        }
        config = values;
        // These two host-only options control the panel but are not part of
        // the page's shared store. Keep them in full native config snapshots.
        if (hasOwn(hostValues, PANEL_MODE_KEY)) config[PANEL_MODE_KEY] = hostValues[PANEL_MODE_KEY];
        if (hasOwn(hostValues, PANEL_SHORTCUT_KEY)) config[PANEL_SHORTCUT_KEY] = hostValues[PANEL_SHORTCUT_KEY];
      } else {
        config = merge(config, values);
      }
      noDiskWriteEnabled = config[NO_DISK_WRITE_KEY] === true;
      // Hydration can synchronously publish notices; apply visibility before it.
      if (previousPanelMode !== config[PANEL_MODE_KEY] || previousPanelShortcut !== config[PANEL_SHORTCUT_KEY]) hideHeldPanel();
      applyPanelHoldMode();
      // Hydrate the current write policy before runtimeStore handles removals.
      applySharedValues(values, true);
      removeSharedValues(removedKeys);
      mountPanelShell();
      // 宿主补推设置后（例如激活完成才拿到会话令牌），重新上报一次有无凭据。
      if (isTopWindow()) {
        reportPageConfig();
      }
      // 已挂载的折叠壳同步刷新主题；业务包尚未加载时也能立即跟随 --panel-theme。
      try {
        applyPanelShellTheme(findPanelById(PANEL_SHELL_ID));
      } catch (error) {
        // ignore shell theme refresh failures
      }
      if (wasEnabled !== isEnabled() || wasPanelEnabled !== isPanelEnabled()) {
        // 与扩展行为一致：总开关变化后顶层刷新，让业务脚本按新状态重新注入。
        try {
          if (win.top === win) {
            win.location.reload();
          }
        } catch (error) {
          // ignore
        }
      }
      return;
    }
    if (payload.kind === 'ping') {
      send('pong', { version: BOOTSTRAP_VERSION });
    }
  }

  function whenDomReady(callback) {
    var called = false;
    var fallbackTimer = null;
    var pollTimer = null;
    function clearTimers() {
      if (fallbackTimer !== null && typeof win.clearTimeout === 'function') {
        win.clearTimeout(fallbackTimer);
      }
      if (pollTimer !== null && typeof win.clearTimeout === 'function') {
        win.clearTimeout(pollTimer);
      }
      fallbackTimer = null;
      pollTimer = null;
    }
    function invoke() {
      if (called) {
        return;
      }
      called = true;
      clearTimers();
      callback();
    }
    try {
      if (doc.readyState === 'loading') {
        doc.addEventListener('DOMContentLoaded', invoke, { once: true });
        // 弱网下外部脚本可能长时间阻塞 DOMContentLoaded；body 就绪后尽早挂载折叠壳，
        // 若超过 2.5s 仍未完成解析则幂等触发 ready，避免迟迟无法注入业务包和面板。
        if (typeof win.setTimeout === 'function') {
          var pollBody = function (remaining) {
            pollTimer = null;
            if (called || doc.readyState !== 'loading') {
              return;
            }
            if (doc.body) {
              try { mountPanelShell(); } catch (ignore) {}
              if (fallbackTimer === null) {
                fallbackTimer = win.setTimeout(invoke, 2500);
              }
              return;
            }
            if (remaining > 0) {
              pollTimer = win.setTimeout(function () { pollBody(remaining - 1); }, 150);
            }
          };
          if (doc.body) {
            fallbackTimer = win.setTimeout(invoke, 2500);
          } else {
            pollTimer = win.setTimeout(function () { pollBody(20); }, 150);
          }
        }
        return;
      }
    } catch (error) {
      // ignore
    }
    invoke();
  }

  // ---- 启动 ----
  var config = {};
  try {
    if (win.__CX_WIN_CONFIG_JSON__ && typeof win.__CX_WIN_CONFIG_JSON__ === 'object') {
      config = win.__CX_WIN_CONFIG_JSON__;
    }
  } catch (error) {
    config = {};
  }
  noDiskWriteEnabled = config[NO_DISK_WRITE_KEY] === true;

  var instance = '';
  try {
    instance = String(win.__CX_WIN_INSTANCE__ || '');
  } catch (error) {
    instance = '';
  }

  var locationInfo = currentLocation();
  var markValue = instance + '|' + locationInfo.href;

  try {
    if (win[MARK_KEY] === markValue) {
      // 宿主重连会更新快照，复用原配置桥同步其闭包，避免重复安装监听和面板。
      try {
        if (typeof win.__CX_WIN_ON_CONFIG__ === 'function') {
          win.__CX_WIN_ON_CONFIG__({ kind: 'config', values: config, replace: true });
        }
      } catch (error) {
        send('bootstrap-error', { stage: 'rehydrate-config', message: String((error && error.message) || error) });
      }
      return;
    }
    win[MARK_KEY] = markValue;
  } catch (error) {
    // 无法写标记时继续，宿主侧也有 context 级别去重。
  }

  installPolyfills();

  // 尽早挂载折叠面板壳（仅 Windows 考试相关页面、仅顶层 frame）。
  mountPanelShell();

  if (win[HOST_KEY]) {
    // A new native host must update the original bridge's sending closure.
    if (typeof win[HOST_KEY].adoptInstance === 'function') {
      win[HOST_KEY].adoptInstance(instance, config);
    }
    whenDomReady(function () {
      reapplyPanelHoldMode();
      mountPanelShell();
      send('ready', { origin: locationInfo.origin, path: locationInfo.path, version: BOOTSTRAP_VERSION });
    });
    return;
  }

  win[HOST_KEY] = {
    version: BOOTSTRAP_VERSION,
    instance: instance,
    send: send,
    log: function log(message) {
      send('log', { message: String(message) });
    },
    getConfig: function getConfig() {
      return config;
    },
    isDebugMode: isDebugMode,
    setDiagnostics: setDiagnostics,
    getDiagnostics: copyDiagnostics,
    adoptInstance: function adoptInstance(nextInstance, nextConfig) {
      var normalizedInstance = String(nextInstance || '');
      var changedInstance = normalizedInstance !== instance;
      instance = normalizedInstance;
      win[HOST_KEY].instance = instance;
      if (changedInstance) {
        diagnosticsEntries = [];
        notifyDiagnostics();
      }
      onMessageFromHost({ kind: 'config', values: nextConfig, replace: true });
    },
    requestBundle: function requestBundle() {
      send('ready', { origin: locationInfo.origin, path: locationInfo.path, version: BOOTSTRAP_VERSION, recheck: true });
    }
  };

  win.__CX_WIN_ON_CONFIG__ = function onConfig(json) {
    try {
      onMessageFromHost(typeof json === 'string' ? JSON.parse(json) : json);
    } catch (error) {
      send('bootstrap-error', { stage: 'on-config', message: String((error && error.message) || error) });
    }
  };

  var ALLOWED_ERROR_TYPES = {
    Error: true, TypeError: true, ReferenceError: true, SyntaxError: true, RangeError: true,
    URIError: true, EvalError: true, AggregateError: true, DOMException: true, AbortError: true,
    NetworkError: true, SecurityError: true, QuotaExceededError: true, DataCloneError: true,
    TimeoutError: true, NotAllowedError: true, InvalidStateError: true, UnknownError: true
  };
  var OWN_SCRIPT_NAMES = {
    'chaoxing-plus.windows.js': true,
    'windows-bootstrap.js': true,
    'trampoline.js': true
  };
  function sanitizeErrorType(err) {
    if (!err || typeof err !== 'object') {
      return '';
    }
    var name = typeof err.name === 'string' ? err.name.replace(/^\s+|\s+$/g, '') : '';
    if (!name) {
      return '';
    }
    return hasOwn(ALLOWED_ERROR_TYPES, name) ? name : 'UnknownError';
  }
  function sanitizeOwnScriptName(source) {
    var text = typeof source === 'string' ? source.replace(/^\s+|\s+$/g, '') : '';
    if (!text || /[:/\\?#]/.test(text)) {
      return '';
    }
    return hasOwn(OWN_SCRIPT_NAMES, text) ? text : '';
  }
  function sanitizeOwnStack(err, fallbackFile, fallbackLine, fallbackCol) {
    var frames = [];
    var totalLen = 0;
    var rawStack = (err && typeof err === 'object' && typeof err.stack === 'string') ? err.stack : '';
    if (rawStack) {
      var lines = rawStack.split(/\r?\n/);
      var idx;
      for (idx = 0; idx < lines.length && frames.length < 6; idx += 1) {
        var line = lines[idx].replace(/^\s+|\s+$/g, '');
        if (line.indexOf('at ') !== 0) {
          continue;
        }
        var body = line.slice(3).replace(/^\s+|\s+$/g, '');
        var fnName = '';
        var locPart = body;
        var openIdx = body.lastIndexOf(' (');
        if (openIdx >= 0 && body.charAt(body.length - 1) === ')') {
          var cand = body.slice(0, openIdx).replace(/^async\s+/, '').replace(/^\s+|\s+$/g, '');
          if (/^[A-Za-z0-9_.$]{1,40}$/.test(cand)) {
            fnName = cand;
          }
          locPart = body.slice(openIdx + 2, -1);
        }
        var locMatch = /^(.*):(\d{1,6}):(\d{1,6})$/.exec(locPart.replace(/^\s+|\s+$/g, ''));
        if (!locMatch) {
          continue;
        }
        var script = sanitizeOwnScriptName(locMatch[1]);
        if (!script) {
          continue;
        }
        var formatted = (fnName ? (fnName + '@') : '') + script + ':' + locMatch[2] + ':' + locMatch[3];
        var extraLen = (frames.length > 0 ? 4 : 0) + formatted.length;
        if (totalLen + extraLen > 280) {
          break;
        }
        frames.push(formatted);
        totalLen += extraLen;
      }
    }
    if (frames.length === 0 && fallbackFile) {
      var fbScript = sanitizeOwnScriptName(fallbackFile);
      var fbLine = Number(fallbackLine);
      var fbCol = Number(fallbackCol);
      if (fbScript && isFinite(fbLine) && fbLine >= 0 && fbLine <= 999999 && isFinite(fbCol) && fbCol >= 0 && fbCol <= 999999) {
        frames.push(fbScript + ':' + Math.floor(fbLine) + ':' + Math.floor(fbCol));
      }
    }
    return frames.join(' <- ');
  }

  var runtimeErrorReports = 0;
  function rawErrorName(err) {
    if (!err) return '';
    if (typeof err === 'object' && typeof err.name === 'string' && err.name) return err.name;
    return typeof err;
  }
  function rawErrorMessage(err, fallback) {
    if (err && typeof err === 'object' && typeof err.message === 'string' && err.message) {
      return err.message;
    }
    if (typeof fallback === 'string' && fallback) {
      return fallback;
    }
    if (typeof err === 'string') {
      return err;
    }
    try {
      return err !== undefined && err !== null ? String(err) : '';
    } catch (e) {
      return '';
    }
  }
  function rawErrorStack(err) {
    if (err && typeof err === 'object' && typeof err.stack === 'string') {
      return err.stack;
    }
    return '';
  }
  function installRuntimeErrorReporter() {
    try {
      win.addEventListener('error', function (event) {
        var debug = isDebugMode();
        var limit = debug ? 500 : 8;
        if (!isEnabled() || runtimeErrorReports >= limit) {
          return;
        }
        runtimeErrorReports += 1;
        var err = event && event.error;
        var payload = { stage: 'window-error', top: isTopWindow() };
        if (debug) {
          payload.errorType = rawErrorName(err);
          payload.message = rawErrorMessage(err, event && event.message);
          payload.stack = rawErrorStack(err);
          if (event && typeof event.filename === 'string' && event.filename) {
            payload.filename = event.filename;
          }
          if (event && typeof event.lineno === 'number') {
            payload.lineno = event.lineno;
          }
          if (event && typeof event.colno === 'number') {
            payload.colno = event.colno;
          }
          payload.href = currentLocation().href;
        } else {
          var errType = sanitizeErrorType(err);
          var ownStack = sanitizeOwnStack(err, event && event.filename, event && event.lineno, event && event.colno);
          if (errType) {
            payload.errorType = errType;
          }
          if (ownStack) {
            payload.stack = ownStack;
          }
        }
        send('page-runtime', payload);
      });
      win.addEventListener('unhandledrejection', function (event) {
        var debug = isDebugMode();
        var limit = debug ? 500 : 8;
        if (!isEnabled() || runtimeErrorReports >= limit) {
          return;
        }
        runtimeErrorReports += 1;
        var reason = event && event.reason;
        var payload = { stage: 'unhandled-rejection', top: isTopWindow() };
        if (debug) {
          payload.errorType = rawErrorName(reason);
          payload.message = rawErrorMessage(reason, '');
          payload.stack = rawErrorStack(reason);
          payload.href = currentLocation().href;
        } else {
          var errType = sanitizeErrorType(reason);
          var ownStack = sanitizeOwnStack(reason, '', -1, -1);
          if (errType) {
            payload.errorType = errType;
          }
          if (ownStack) {
            payload.stack = ownStack;
          }
        }
        send('page-runtime', payload);
      });
    } catch (error) {
      // ignore runtime error listener failures
    }
  }

  installSilentControl();
  installHotkeyBridge();
  installRuntimeErrorReporter();

  // 初始配置水合：先落 localStorage（业务 runtimeStore 读取主路径），属性在 documentElement 可用后补写。
  applySharedValues(config, false);

  // 业务 store 写入时回传宿主：只允许共享键，避免把逐题缓存写进宿主配置。
  try {
    doc.addEventListener(SYNC_EVENT, function onSync(event) {
      var detail = event && event.detail;
      var shared = collectSharedValues(detail);
      if (Object.keys(shared).length === 0) {
        return;
      }
      send('config-sync', shared);
    });
  } catch (error) {
    // ignore
  }

  if (!isEnabled()) {
    send('disabled', { origin: locationInfo.origin, path: locationInfo.path });
    return;
  }

  // 宿主直接注入 bootstrap 时（已有文档/未触发 trampoline），这里也补发一次 boot 请求语义的 ready。
  whenDomReady(function () {
    // documentElement 就绪后补写属性，保证业务 store 冷启动能读到跨 origin 配置。
    if (Object.keys(pendingAttributeValues).length > 0) {
      writeDocumentAttributes(pendingAttributeValues);
      pendingAttributeValues = {};
    }
    ensureStyle();
    installPanelLifecycleObserver();
    reapplyPanelHoldMode();
    mountPanelShell();
    send('ready', { origin: locationInfo.origin, path: locationInfo.path, version: BOOTSTRAP_VERSION, top: isTopWindow() });
  });
})();
//# sourceURL=windows-bootstrap.js
