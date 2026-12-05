interface DeepThinkingDialogActions {
  open(): Promise<boolean>;
  dismiss(): void;
}

export function mountDeepThinkingDialog(actions: DeepThinkingDialogActions) {
  const host = document.createElement('div');
  host.id = 'cx-deep-thinking-guide';
  const shadow = host.attachShadow({ mode: 'open' });
  // Static markup in the isolated world. Native dialog contains keyboard focus and handles Escape.
  // Use CSS pixels here: rem resolves against the site root even inside this shadow tree.
  shadow.innerHTML = `
    <style>
      dialog{box-sizing:border-box;width:min(464px,calc(100vw - 32px));max-width:none;max-height:calc(100dvh - 32px);overflow:auto;padding:24px;border:1px solid #979db1;border-radius:16px;color:#202337;background:#fff;font:16px/1.5 system-ui,sans-serif;box-shadow:0 14px 48px #171d3d55}
      dialog::backdrop{background:#171d3d80}
      h2{font-size:20.8px;margin:0 32px 0 0}
      p{margin:14.4px 0}
      .close{position:absolute;inset:16px 16px auto auto;min-width:40px;padding:4px;font-size:20px}
      .actions{display:flex;justify-content:flex-end;gap:10.4px;flex-wrap:wrap}
      button{font:inherit;font-weight:600;color:#202337;background:#f6f7fb;min-height:40px;padding:5.6px 14.4px;border:1px solid #979db1;border-radius:8px;cursor:pointer}
      button:focus-visible{outline:3px solid #5039bf;outline-offset:2px}
      button:disabled{opacity:.65;cursor:wait}
      .configure{color:#fff;background:#452bb3;border-color:#452bb3}
      .notice{color:#99231a;margin:8px 0 0}
      .notice:empty{display:none}
    </style>
    <dialog aria-labelledby="guide-title" aria-describedby="guide-description">
      <button type="button" class="close" aria-label="关闭深度思考引导" autofocus>×</button>
      <h2 id="guide-title">设置深度思考</h2>
      <p id="guide-description">请在扩展自己的设置页查看说明，再选择是否开启。</p>
      <div class="actions">
        <button type="button" class="configure">打开扩展设置</button>
      </div>
      <p class="notice" role="status" aria-live="polite"></p>
    </dialog>`;
  const dialog = shadow.querySelector('dialog')!;
  const configure = shadow.querySelector<HTMLButtonElement>('.configure')!;
  const notice = shadow.querySelector<HTMLElement>('.notice')!;
  const restoreFocus = document.activeElement;
  let destroyed = false;
  let pending = false;

  async function open(event: Event) {
    if (!event.isTrusted || destroyed || pending || !dialog.open) return;
    pending = configure.disabled = true;
    notice.textContent = '';
    const opened = await actions.open();
    if (destroyed) return;
    if (!opened) notice.textContent = '未能打开扩展设置，请重试。';
    pending = configure.disabled = false;
  }
  configure.addEventListener('click', event => { void open(event); });
  shadow.querySelector('.close')?.addEventListener('click', event => { if (event.isTrusted) actions.dismiss(); });
  dialog.addEventListener('cancel', event => {
    event.preventDefault();
    if (event.isTrusted) actions.dismiss();
  });
  document.body.append(host);
  dialog.showModal();
  return {
    destroy() {
      destroyed = true;
      dialog.close();
      host.remove();
      if (restoreFocus instanceof HTMLElement && restoreFocus.isConnected) restoreFocus.focus({ preventScroll: true });
    }
  };
}
