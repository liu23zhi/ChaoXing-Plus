import test, { before, after } from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { createRequire } from 'node:module';
import { resolve } from 'node:path';
import ts from '@typescript/typescript6';

const puppeteer = createRequire(resolve(process.env.CX_BROWSER_DEPENDENCIES ?? '.', 'package.json'))('puppeteer');
let browser;
let runtime;
const confirmation = `<div id="workpop" style="display:none;position:fixed;inset:0;background:white">
  <div class="popDiv wid440 Marking">
    <div id="workpopFocus" class="popHead"><a id="popCloseFocus" href="#">关闭</a></div>
    <p id="popcontent">确认提交？</p><button id="popok">提交</button><button id="popno">取消</button>
  </div>
</div>`;

before(async () => {
  const compile = async (path) => ts.transpileModule(await readFile(path, 'utf8'), {
    compilerOptions: { module: ts.ModuleKind.CommonJS, target: ts.ScriptTarget.ES2020 }
  }).outputText;
  runtime = `
    (() => { const exports = {}; ${await compile('src/projects/cx-chapter-dialog.ts')}; window.fixtureDialog = exports; })();
    (() => { const exports = {}; const require = () => window.fixtureDialog;
      ${await compile('src/projects/cx-late-review-ui.ts')}; window.fixtureLate = exports; })();
  `;
  browser = await puppeteer.launch({
    executablePath: process.env.CX_BROWSER_EXECUTABLE, headless: true,
    args: ['--no-first-run', '--no-default-browser-check', '--no-proxy-server', '--disable-background-networking']
  });
});

after(async () => { await browser?.close(); });

async function fixture(run) {
  const page = await browser.newPage();
  try {
    await page.setContent(`<!doctype html><html><body>
      <form><input type="hidden" name="jobid" value="fixture-A"><button type="button" id="submit">提交作业</button></form>
      ${confirmation}</body></html>`);
    await page.addScriptTag({ content: runtime });
    return await page.evaluate(run);
  } finally {
    await page.close();
  }
}

test('late review never clicks without permission, unique identity or a visible enabled button', async () => {
  const result = await fixture(async () => {
    const button = document.querySelector('#submit');
    const input = document.querySelector('input[name="jobid"]');
    let allowed = false, current = true, clicks = 0, reservations = 0;
    button.addEventListener('click', () => { clicks += 1; });
    const options = {
      isAllowed: () => allowed, isCurrent: () => current, isComplete: () => false,
      reserve: () => { reservations += 1; return true; }, wait: async () => {}
    };
    const run = (id = 'fixture-A') => window.fixtureLate.attemptVisibleLateSubmission(document, id, options);
    const results = [await run()];
    allowed = true;
    current = false;
    results.push(await run());
    current = true;
    results.push(await run('fixture-B'));
    const duplicate = input.cloneNode();
    input.after(duplicate);
    results.push(await run());
    duplicate.remove();
    button.disabled = true;
    results.push(await run());
    button.disabled = false;
    button.style.display = 'none';
    results.push(await run());
    button.style.display = '';
    button.style.opacity = '0';
    results.push(await run());
    button.style.opacity = '';
    const overlay = document.createElement('div');
    overlay.style.cssText = 'position:fixed;inset:0;z-index:1000;background:white';
    document.body.append(overlay);
    results.push(await run());
    overlay.remove();
    document.querySelector('#workpop').style.display = 'block';
    results.push(await run());
    return { results, clicks, reservations };
  });
  assert.deepEqual(result, { results: Array(9).fill(false), clicks: 0, reservations: 0 });
});

test('late review reserves before one native attempt and verifies the newly opened confirmation once', async () => {
  const result = await fixture(async () => {
    let complete = false, clicks = 0, confirmations = 0, reservations = 0;
    const order = [];
    document.querySelector('#submit').addEventListener('click', () => {
      clicks += 1;
      order.push('submit-control');
      document.querySelector('#workpop').style.display = 'block';
    });
    document.querySelector('#popok').addEventListener('click', () => {
      confirmations += 1;
      order.push('confirm-control');
      complete = true;
      document.querySelector('#workpop').style.display = 'none';
    });
    const options = {
      isAllowed: () => true, isCurrent: () => true, isComplete: () => complete,
      reserve: () => { reservations += 1; order.push('reserve'); return reservations === 1; },
      wait: async () => {}
    };
    const result = await window.fixtureLate.attemptVisibleLateSubmission(document, 'fixture-A', options);
    const again = await window.fixtureLate.attemptVisibleLateSubmission(document, 'fixture-A', options);
    return { result, again, clicks, confirmations, reservations, order };
  });
  assert.deepEqual(result, {
    result: true, again: true, clicks: 1, confirmations: 1, reservations: 1,
    order: ['reserve', 'submit-control', 'confirm-control']
  });
});

test('late review cancels after a change of context or permission and never replays a reserved attempt', async () => {
  const result = await fixture(async () => {
    let allowed = true, current = true, clicks = 0, confirmations = 0, reservations = 0;
    const modal = document.querySelector('#workpop');
    const input = document.querySelector('input[name="jobid"]');
    document.querySelector('#submit').addEventListener('click', () => {
      clicks += 1;
      modal.style.display = 'block';
    });
    document.querySelector('#popok').addEventListener('click', () => { confirmations += 1; });
    const run = (onReserve, onWait) => window.fixtureLate.attemptVisibleLateSubmission(document, 'fixture-A', {
      isAllowed: () => allowed, isCurrent: () => current, isComplete: () => false,
      reserve: onReserve, wait: onWait || (async () => {})
    });
    const previous = await run(() => { reservations += 1; return false; });
    const ineligible = await run(() => { allowed = false; return true; });
    allowed = true;
    const moved = await run(() => { current = false; return true; });
    current = true;
    const identityChanged = await run(() => { input.value = 'fixture-B'; return true; });
    input.value = 'fixture-A';
    const first = await run(() => true, async () => { allowed = false; });
    allowed = true;
    modal.style.display = 'none';
    const repeat = await run(() => false);
    return { previous, ineligible, moved, identityChanged, first, repeat, clicks, confirmations, reservations };
  });
  assert.deepEqual(result, {
    previous: false, ineligible: false, moved: false, identityChanged: false, first: false,
    repeat: false, clicks: 1, confirmations: 0, reservations: 1
  });
});

test('late review verifies the target is reachable through its enclosing iframe', async () => {
  const result = await fixture(async () => {
    const frame = document.createElement('iframe');
    frame.style.cssText = 'display:block;width:400px;height:100px;border:2px solid';
    document.body.append(frame);
    const doc = frame.contentDocument;
    doc.body.innerHTML = '<form><input name="jobid" value="fixture-in-frame" type="hidden"><button type="button">提交</button></form>';
    let clicks = 0, reservations = 0;
    doc.querySelector('button').addEventListener('click', () => { clicks += 1; });

    const button = doc.querySelector('button');
    const buttonRect = button.getBoundingClientRect();
    const frameRect = frame.getBoundingClientRect();
    const overlay = document.createElement('div');
    overlay.style.cssText = `position:fixed;z-index:10;background:white;left:${frameRect.left + frame.clientLeft + buttonRect.left}px;top:${frameRect.top + frame.clientTop + buttonRect.top}px;width:${buttonRect.width}px;height:${buttonRect.height}px`;
    document.body.append(overlay);

    const options = {
      isAllowed: () => true, isCurrent: () => true, isComplete: () => clicks > 0,
      reserve: () => { reservations += 1; return true; }, wait: async () => {}
    };
    const blocked = await window.fixtureLate.attemptVisibleLateSubmission(doc, 'fixture-in-frame', options);
    overlay.remove();
    const reached = await window.fixtureLate.attemptVisibleLateSubmission(doc, 'fixture-in-frame', options);
    return { blocked, reached, clicks, reservations };
  });
  assert.deepEqual(result, { blocked: false, reached: true, clicks: 1, reservations: 1 });
});

test('late review does not confirm a second action after a native form submit', async () => {
  const result = await fixture(async () => {
    const button = document.querySelector('#submit');
    button.type = 'submit';
    let submissions = 0, confirmations = 0;
    button.form.addEventListener('submit', (event) => {
      event.preventDefault();
      submissions += 1;
      document.querySelector('#workpop').style.display = 'block';
    });
    document.querySelector('#popok').addEventListener('click', () => { confirmations += 1; });
    const result = await window.fixtureLate.attemptVisibleLateSubmission(document, 'fixture-A', {
      isAllowed: () => true, isCurrent: () => true, isComplete: () => false,
      reserve: () => true, wait: async () => {}
    });
    return { result, submissions, confirmations };
  });
  assert.deepEqual(result, { result: false, submissions: 1, confirmations: 0 });
});
