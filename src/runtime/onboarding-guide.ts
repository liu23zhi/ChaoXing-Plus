import {
  ONBOARDING_COMPLETE, ONBOARDING_KEY, ONBOARDING_KIND, isExtensionOnboardingTarget
} from '../extension-onboarding.js';
import { browserExtensionRuntime } from './agreement-gate.js';

type OnboardingStorageChanged = (
  changes: Record<string, { oldValue?: unknown; newValue?: unknown }>,
  areaName: string
) => void;
type OnboardingStorage = {
  get(keys: string | string[]): Promise<Record<string, unknown>>;
  set(values: Record<string, unknown>): Promise<void>;
  onChanged?: {
    addListener(listener: OnboardingStorageChanged): void;
    removeListener(listener: OnboardingStorageChanged): void;
  };
};
type OnboardingGlobals = {
  chrome?: {
    storage?: { local?: OnboardingStorage };
    runtime?: { sendMessage?(message: Record<string, unknown>): Promise<{ opened?: boolean } | undefined> };
  };
};

declare const __CXPLUS_ORDINARY_NATIVE__: boolean;
const nativeManaged = typeof __CXPLUS_ORDINARY_NATIVE__ !== 'undefined' && __CXPLUS_ORDINARY_NATIVE__;
const globals = globalThis as OnboardingGlobals;

type OnboardingStep = {
  title: string;
  description: string;
  points: string[];
  actions?: boolean;
};

const STEPS: OnboardingStep[] = [
  {
    title: '扩展已成功加载',
    description: '欢迎使用超星学习助手。扩展会在支持的超星页面自动运行，帮助管理学习任务。',
    points: [
      '打开课程、作业或考试页面后，扩展会自动识别当前任务。',
      '页面右上角会显示悬浮面板，可查看进度并随时暂停或继续。'
    ]
  },
  {
    title: '配置题库与访问令牌',
    description: '首次使用答题等联网功能前，请先同意用户协议，并填写题库服务地址和个人访问令牌。',
    points: [
      '点击「查看用户协议」阅读并同意当前协议，也可从浏览器工具栏的扩展弹窗进入。',
      '打开「题库设置」，填写服务地址和访问令牌并保存；可点「测试连接」确认连接。',
      '也可以稍后在页面悬浮面板中打开「题库配置」进行修改。'
    ],
    actions: true
  },
  {
    title: '开始使用',
    description: '完成配置后，即可在超星页面使用学习助手。',
    points: [
      '进入学习、作业或考试页面，脚本会按当前设置自动运行。',
      '页面右上角的悬浮面板可拖动、折叠，并提供暂停、继续、答题设置和用户协议入口。',
      '扩展弹窗中的「启用扩展」只控制学习工具；用户协议和诊断回传状态也可在弹窗中查看。',
      '未配置访问令牌时，答题相关功能会自动停用，其他学习功能仍可正常使用。'
    ]
  }
];

const CSS = `
  :host { all: initial; }
  dialog {
    position: fixed; inset: 0; box-sizing: border-box; width: 100%; height: 100%;
    max-width: none; max-height: none; margin: 0; padding: 0; border: 0;
    background: transparent; overflow: auto; color-scheme: light;
    font: 14px/1.65 system-ui, "PingFang SC", "Microsoft YaHei UI", "Noto Sans CJK SC", sans-serif;
    color: #1c1c1c;
  }
  dialog[open] { display: block; }
  dialog::backdrop { background: rgba(0, 0, 0, .42); }
  *, *::before, *::after { box-sizing: border-box; }
  [hidden] { display: none !important; }
  .shell {
    display: flex; align-items: center; justify-content: center;
    min-height: 100%; padding: 12px;
  }
  .card {
    width: min(560px, 100%); max-height: calc(100vh - 24px); max-height: calc(100dvh - 24px);
    overflow: auto; overscroll-behavior: contain;
    padding: clamp(18px, 4vw, 28px); border-radius: 16px;
    background: #fff;
    border: 1px solid #e3e3e3; box-shadow: 0 16px 40px rgba(0, 0, 0, .14);
  }
  .top { display: flex; align-items: center; gap: 10px; }
  .brand {
    display: grid; place-items: center; flex: none; width: 38px; height: 38px;
    border-radius: 11px; color: white; background: #1c1c1c;
  }
  .brand svg {
    width: 23px; height: 23px; fill: none; stroke: currentColor;
    stroke-width: 1.8; stroke-linecap: round; stroke-linejoin: round;
  }
  .eyebrow { flex: 1; min-width: 0; color: #424242; font-size: 13px; font-weight: 600; }
  button {
    font: inherit; cursor: pointer; min-height: 40px; border-radius: 9px; padding: 8px 15px; font-weight: 550;
  }
  button:focus-visible { outline: 2px solid #1c1c1c; outline-offset: 2px; }
  .close {
    display: grid; place-items: center; flex: none; width: 36px; height: 36px; min-height: 36px;
    padding: 0; border-radius: 50%; border: 1px solid #e3e3e3; background: #fff;
    color: #424242; font-size: 22px; line-height: 1;
  }
  .progress-row {
    display: flex; align-items: center; justify-content: space-between;
    gap: 12px; margin: 20px 0 8px; color: #646464; font-size: 12px;
  }
  .dots { display: flex; align-items: center; gap: 6px; margin: 0; padding: 0; list-style: none; }
  .dots li { width: 16px; height: 4px; border-radius: 2px; background: #e3e3e3; }
  .dots li.active { width: 28px; background: #1c1c1c; }
  h2 { margin: 8px 0; font-size: 23px; line-height: 1.35; letter-spacing: .01em; }
  h2:focus { outline: none; }
  .description, .points li { text-wrap: pretty; }
  .description { margin: 0 0 16px; color: #424242; }
  .points { display: grid; gap: 10px; margin: 0; padding: 15px 16px; list-style: none; background: #f6f6f6; border-radius: 10px; }
  .points li {
    position: relative; padding-left: 15px; color: #424242; font-size: 13px;
  }
  .points li::before {
    content: ""; position: absolute; left: 0; top: .63em;
    width: 5px; height: 5px; border-radius: 50%; background: #646464;
  }
  .actions { display: flex; flex-wrap: wrap; gap: 8px; margin-top: 12px; }
  .status { min-height: 20px; margin: 8px 0 0; color: #165d45; font-size: 12px; }
  .footer {
    display: flex; align-items: center; justify-content: space-between; flex-wrap: wrap;
    gap: 10px; margin-top: 12px; padding-top: 16px; border-top: 1px solid #e3e3e3;
  }
  .nav { display: flex; flex-wrap: wrap; gap: 8px; margin-left: auto; }
  .primary {
    border: 0; color: #fff; font-weight: 700;
    background: #1c1c1c;
  }
  .secondary { border: 1px solid #d8d8d8; background: #fff; color: #1c1c1c; }
  .skip {
    border: 0; min-height: 36px; padding: 6px 4px; background: transparent;
    color: #646464; text-decoration: underline; text-underline-offset: 3px;
  }
  .secondary:enabled:hover, .close:enabled:hover { background: #f6f6f6; border-color: #bdbdbd; }
  .primary:enabled:hover { background: #383838; }
  .skip:enabled:hover { color: #1c1c1c; }
  .status:empty { min-height: 0; }
  .primary:disabled, .secondary:disabled, .skip:disabled, .close:disabled {
    cursor: default; opacity: .55;
  }
  @media (max-width: 360px) {
    .shell { padding: 6px; }
    .card { padding: 14px; border-radius: 14px; }
    h2 { font-size: 19px; }
    .points { padding: 12px; gap: 8px; }
    .actions button { flex: 1 1 auto; padding-inline: 9px; font-size: 13px; }
    .nav { width: 100%; }
    .nav button { flex: 1 1 0; }
  }
  @media (max-height: 460px) {
    .shell { align-items: flex-start; padding: 4px; }
    .card { max-height: calc(100vh - 8px); max-height: calc(100dvh - 8px); }
  }
  @media (prefers-reduced-motion: reduce) {
    *, *::before, *::after { transition: none !important; animation: none !important; }
  }
  @media (forced-colors: active) {
    .card { border: 1px solid CanvasText; }
    .brand, .points li, .secondary, .close { border: 1px solid ButtonText; }
    .dots li.active { background: Highlight; }
    .primary { border: 1px solid ButtonText; }
  }
`;

const TEMPLATE = `
  <dialog data-cx-onboarding="dialog" aria-labelledby="cxplus-onboarding-title" aria-describedby="cxplus-onboarding-description">
    <div class="shell">
      <section class="card">
        <header class="top">
          <span class="brand" aria-hidden="true">
            <svg viewBox="0 0 24 24"><path d="M10 4c1.2 6.2 2.8 7.8 9 9-6.2 1.2-7.8 2.8-9 9-1.2-6.2-2.8-7.8-9-9 6.2-1.2 7.8-2.8 9-9Z M19 2v6 M16 5h6 M20 17v4 M18 19h4"/></svg>
          </span>
          <div class="eyebrow">超星学习助手 · 使用引导</div>
          <button type="button" class="close" data-cx-onboarding-action="close" aria-label="关闭引导">×</button>
        </header>
        <div class="progress-row">
          <span class="step-label" data-cx-onboarding-step-label></span>
          <ol class="dots" aria-hidden="true"><li></li><li></li><li></li></ol>
        </div>
        <div class="content" aria-live="polite">
          <h2 id="cxplus-onboarding-title" tabindex="-1" data-cx-onboarding-title></h2>
          <p id="cxplus-onboarding-description" class="description" data-cx-onboarding-description></p>
          <ul class="points" data-cx-onboarding-points></ul>
          <div class="actions" data-cx-onboarding-actions hidden>
            <button type="button" class="secondary" data-cx-onboarding-action="settings">打开题库设置</button>
            <button type="button" class="secondary" data-cx-onboarding-action="agreement">查看用户协议</button>
          </div>
          <p class="status" data-cx-onboarding-status role="status" aria-live="polite"></p>
        </div>
        <footer class="footer">
          <button type="button" class="skip" data-cx-onboarding-action="skip">跳过引导</button>
          <div class="nav">
            <button type="button" class="secondary" data-cx-onboarding-action="back">上一步</button>
            <button type="button" class="primary" data-cx-onboarding-action="next">下一步</button>
          </div>
        </footer>
      </section>
    </div>
  </dialog>`;

function waitForVisibleDocument(): Promise<boolean> {
  return new Promise(resolve => {
    let settled = false;
    const cleanup = () => {
      document.removeEventListener('visibilitychange', check);
      document.removeEventListener('DOMContentLoaded', check);
      window.removeEventListener('pagehide', onHide);
    };
    const done = (visible: boolean) => {
      if (settled) return;
      settled = true;
      cleanup();
      resolve(visible);
    };
    const check = () => {
      if (document.visibilityState === 'visible' && document.body) done(true);
    };
    const onHide = () => done(false);
    if (document.visibilityState === 'visible' && document.body) {
      done(true);
      return;
    }
    document.addEventListener('visibilitychange', check);
    document.addEventListener('DOMContentLoaded', check, { once: true });
    window.addEventListener('pagehide', onHide, { once: true });
  });
}

function showGuideOnce(storage: OnboardingStorage): Promise<'complete' | 'dismissed'> {
  return new Promise(resolve => {
    const host = document.createElement('div');
    host.id = 'cx-plus-onboarding';
    const shadow = host.attachShadow({ mode: 'open' });
    try {
      if (typeof CSSStyleSheet === 'function') {
        const sheet = new CSSStyleSheet();
        sheet.replaceSync(CSS);
        shadow.adoptedStyleSheets = [sheet];
      } else {
        const style = document.createElement('style');
        style.textContent = CSS;
        shadow.append(style);
      }
    } catch {
      const style = document.createElement('style');
      style.textContent = CSS;
      shadow.append(style);
    }
    const template = document.createElement('template');
    template.innerHTML = TEMPLATE;
    shadow.append(template.content);
    const dialog = shadow.querySelector<HTMLDialogElement>('[data-cx-onboarding="dialog"]')!;
    const title = shadow.querySelector<HTMLElement>('[data-cx-onboarding-title]')!;
    const description = shadow.querySelector<HTMLElement>('[data-cx-onboarding-description]')!;
    const points = shadow.querySelector<HTMLElement>('[data-cx-onboarding-points]')!;
    const stepLabel = shadow.querySelector<HTMLElement>('[data-cx-onboarding-step-label]')!;
    const dots = Array.from(shadow.querySelectorAll<HTMLElement>('.dots li'));
    const actions = shadow.querySelector<HTMLElement>('[data-cx-onboarding-actions]')!;
    const status = shadow.querySelector<HTMLElement>('[data-cx-onboarding-status]')!;
    const back = shadow.querySelector<HTMLButtonElement>('[data-cx-onboarding-action="back"]')!;
    const next = shadow.querySelector<HTMLButtonElement>('[data-cx-onboarding-action="next"]')!;
    if (!dialog || !title || !description || !points || !stepLabel || !actions || !status || !back || !next) {
      resolve('dismissed');
      return;
    }

    let closed = false;
    let stepIndex = 0;
    const observer = new MutationObserver(() => {
      if (!host.isConnected || !dialog.isConnected) finish('dismissed');
    });
    const finish = (result: 'complete' | 'dismissed') => {
      if (closed) return;
      closed = true;
      observer.disconnect();
      window.removeEventListener('pagehide', onPageHide);
      storage.onChanged?.removeListener(onStorageChanged);
      dialog.removeEventListener('cancel', onCancel);
      dialog.removeEventListener('click', onClick);
      dialog.removeEventListener('close', onDialogClose);
      try { if (dialog.open) dialog.close(); } catch { /* the page may have removed the host */ }
      host.remove();
      resolve(result);
    };
    const onPageHide = () => finish('dismissed');
    const onDialogClose = () => { if (!closed) finish('dismissed'); };
    const onStorageChanged: OnboardingStorageChanged = (changes, areaName) => {
      if (areaName === 'local' && changes[ONBOARDING_KEY]?.newValue === ONBOARDING_COMPLETE) finish('dismissed');
    };
    const onCancel = (event: Event) => {
      event.preventDefault();
      if (event.isTrusted) finish('complete');
    };

    async function openPage(operation: 'open-settings' | 'open-agreement') {
      const opening = operation === 'open-settings' ? '正在打开题库设置…' : '正在打开用户协议…';
      const opened = operation === 'open-settings' ? '已在新标签页打开题库设置。' : '已在新标签页打开用户协议。';
      status.textContent = opening;
      try {
        const reply = await globals.chrome?.runtime?.sendMessage?.({ kind: ONBOARDING_KIND, operation });
        if (closed) return;
        status.textContent = reply?.opened === true ? opened : '未能打开页面，请点击浏览器工具栏中的扩展图标操作。';
      } catch {
        if (!closed) status.textContent = '未能打开页面，请点击浏览器工具栏中的扩展图标操作。';
      }
    }

    function render() {
      const step = STEPS[stepIndex];
      title.textContent = step.title;
      description.textContent = step.description;
      points.replaceChildren(...step.points.map(text => {
        const item = document.createElement('li');
        item.textContent = text;
        return item;
      }));
      stepLabel.textContent = `${stepIndex + 1} / ${STEPS.length}`;
      dots.forEach((dot, index) => { dot.classList.toggle('active', index === stepIndex); });
      actions.hidden = !step.actions;
      if (!step.actions) status.textContent = '';
      back.hidden = stepIndex === 0;
      back.disabled = stepIndex === 0;
      next.textContent = stepIndex === STEPS.length - 1 ? '开始使用' : '下一步';
      try { title.focus({ preventScroll: true }); } catch { title.focus(); }
    }

    function onClick(event: MouseEvent) {
      if (!event.isTrusted) return;
      const target = event.target instanceof Element
        ? event.target.closest<HTMLElement>('[data-cx-onboarding-action]') : null;
      if (!target || target.hidden || (target as HTMLButtonElement).disabled) return;
      const action = target.dataset.cxOnboardingAction;
      if (action === 'close' || action === 'skip') {
        finish('complete');
        return;
      }
      if (action === 'next') {
        if (stepIndex >= STEPS.length - 1) finish('complete');
        else { stepIndex += 1; render(); }
        return;
      }
      if (action === 'back') {
        if (stepIndex > 0) { stepIndex -= 1; render(); }
        return;
      }
      if (action === 'settings') { void openPage('open-settings'); return; }
      if (action === 'agreement') void openPage('open-agreement');
    }

    dialog.addEventListener('cancel', onCancel);
    dialog.addEventListener('click', onClick);
    dialog.addEventListener('close', onDialogClose);
    window.addEventListener('pagehide', onPageHide);
    storage.onChanged?.addListener(onStorageChanged);
    document.getElementById('cx-plus-onboarding')?.remove();
    document.body.append(host);
    observer.observe(document.documentElement, { childList: true, subtree: true });
    try {
      dialog.showModal();
    } catch {
      finish('dismissed');
      return;
    }
    render();
  });
}

async function runOnboarding(): Promise<void> {
  if (nativeManaged || window !== window.top) return;
  if (!isExtensionOnboardingTarget(location.href) || !browserExtensionRuntime()) return;
  const storage = globals.chrome?.storage?.local;
  if (!storage) return;
  let stored: Record<string, unknown>;
  try {
    stored = await storage.get(ONBOARDING_KEY);
  } catch {
    return;
  }
  if (stored?.[ONBOARDING_KEY] === ONBOARDING_COMPLETE) return;
  if (!(await waitForVisibleDocument())) return;
  try {
    stored = await storage.get(ONBOARDING_KEY);
  } catch {
    return;
  }
  if (stored?.[ONBOARDING_KEY] === ONBOARDING_COMPLETE) return;
  const result = await showGuideOnce(storage);
  if (result !== 'complete') return;
  try {
    await storage.set({ [ONBOARDING_KEY]: ONBOARDING_COMPLETE });
  } catch {
    // A failed local write only means the guide can be offered on a later open.
  }
}

let activeGuide: Promise<void> | undefined;

export function startBrowserOnboarding(): Promise<void> {
  if (!activeGuide) {
    activeGuide = runOnboarding().catch(() => {}).finally(() => { activeGuide = undefined; });
  }
  return activeGuide;
}
