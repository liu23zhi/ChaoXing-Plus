import test from 'node:test';
import assert from 'node:assert/strict';
import { resolve } from 'node:path';
import { loadCompiledTypeScriptModule } from './test-helpers/load-compiled-typescript.mjs';

const helperSourcePath = resolve(process.cwd(), 'src', 'projects', 'cx-manual-state.ts');

async function loadHelperModule() {
  return loadCompiledTypeScriptModule(helperSourcePath, ['cx-manual-state.js', 'projects/cx-manual-state.js']);
}

function createRoot({ checked = false, checkedAttribute = false, ariaChecked = false, choiceClass = '', textareaValue = '', frameText = '', fillText = '', active = false } = {}) {
  return {
    querySelectorAll(selector) {
      if (selector === 'input[type="radio"], input[type="checkbox"], label input') {
        return checked || checkedAttribute
          ? [
              {
                checked,
                getAttribute: (name) => name === 'checked' && checkedAttribute ? 'checked' : null
              }
            ]
          : [];
      }

      if (selector === 'textarea') {
        return textareaValue ? [{ value: textareaValue }] : [];
      }

      if (selector === 'iframe') {
        return frameText ? [{ contentDocument: { body: { innerText: frameText } } }] : [];
      }

      if (selector === '.filling_answer, .reading_answer') {
        return fillText ? [{ textContent: fillText }] : [];
      }

      return [];
    },
    querySelector(selector) {
      if (selector === '[aria-checked="true"]') {
        return ariaChecked ? {} : null;
      }

      if (selector === '.check_answer, .check_answer_dx') {
        return ['check_answer', 'check_answer_dx'].includes(choiceClass) ? {} : null;
      }

      if (selector === '.line_answer_ct .selectBox [class*="active"]') {
        return active ? {} : null;
      }

      return null;
    }
  };
}

test('automatic completed answers do not become manual just because the DOM is filled', async () => {
  const mod = await loadHelperModule();

  assert.equal(typeof mod.resolveManualAnswerState, 'function');
  assert.equal(
    mod.resolveManualAnswerState({
      root: createRoot({ checked: true }),
      type: 'single',
      previousManual: false,
      result: {
        requested: true,
        resolved: true,
        finish: true
      }
    }),
    false
  );
});

test('a previously marked manual answer stays manual while queued before search', async () => {
  const mod = await loadHelperModule();

  assert.equal(
    mod.resolveManualAnswerState({
      root: createRoot(),
      type: 'single',
      previousManual: true,
      result: { searching: false, requested: false, resolved: false }
    }),
    true
  );
});

test('an active search clears a previously marked manual answer before the request returns', async () => {
  const mod = await loadHelperModule();

  assert.equal(
    mod.resolveManualAnswerState({
      root: createRoot({ checked: true }),
      type: 'single',
      previousManual: true,
      result: { searching: true, requested: false, resolved: false }
    }),
    false
  );
});

test('a completed automatic answer no longer displays its previous manual state', async () => {
  const mod = await loadHelperModule();

  assert.equal(
    mod.resolveManualAnswerState({
      root: createRoot({ checked: true }),
      type: 'single',
      previousManual: true,
      result: {
        requested: true,
        resolved: true,
        finish: true
      }
    }),
    false
  );
});

test('a failed search clears a previously marked manual answer even when the DOM retains it', async () => {
  const mod = await loadHelperModule();

  assert.equal(
    mod.resolveManualAnswerState({
      root: createRoot({ textareaValue: '原来的人工答案' }),
      type: 'completion',
      previousManual: true,
      result: { searching: false, requested: true, resolved: true, finish: false }
    }),
    false
  );
});

test('a retry does not rediscover a manual answer from the DOM when request flags reset', async () => {
  const mod = await loadHelperModule();

  assert.equal(
    mod.resolveManualAnswerState({
      root: createRoot({ checked: true }),
      type: 'single',
      result: { retrying: true, requested: false, resolved: false }
    }),
    false
  );
});

test('unfinished filled answers still count as manual intervention before a search happens', async () => {
  const mod = await loadHelperModule();

  assert.equal(
    mod.resolveManualAnswerState({
      root: createRoot({ textareaValue: '人工填写' }),
      type: 'completion',
      previousManual: false,
      result: {
        requested: false,
        resolved: false,
        finish: false
      }
    }),
    true
  );
});

test('native choices use live checkedness instead of a stale checked attribute', async () => {
  const { resolveManualAnswerState } = await loadHelperModule();

  assert.equal(resolveManualAnswerState({ root: createRoot({ checked: true }), type: 'single' }), true);
  assert.equal(resolveManualAnswerState({ root: createRoot({ checkedAttribute: true }), type: 'single' }), false);
});

test('work and exam choice markers count as manual selection before search without a checked input', async () => {
  const { resolveManualAnswerState } = await loadHelperModule();

  for (const [type, choiceClass] of [['single', 'check_answer'], ['multiple', 'check_answer_dx']]) {
    const root = createRoot({ choiceClass });
    assert.equal(resolveManualAnswerState({ root, type }), true, choiceClass);
    assert.equal(resolveManualAnswerState({ root, type, result: { searching: true } }), false, choiceClass);
  }
  assert.equal(resolveManualAnswerState({ root: createRoot({ choiceClass: 'check_answer' }), type: 'completion' }), false);
  assert.equal(resolveManualAnswerState({ root: createRoot({ choiceClass: 'check_answer_hint' }), type: 'single' }), false);
});

test('requested but unresolved unanswered results do not become manual just because the DOM already has answer widgets', async () => {
  const mod = await loadHelperModule();

  assert.equal(
    mod.resolveManualAnswerState({
      root: createRoot({ fillText: '系统题面残留' }),
      type: 'fill',
      previousManual: false,
      result: {
        requested: true,
        resolved: false,
        finish: false
      }
    }),
    false
  );
});

test('observeManualAnswerChanges syncs trusted user edits and ignores synthetic bot events', async () => {
  const mod = await loadHelperModule();
  const listeners = new Map();
  let answered = false;
  const root = {
    querySelectorAll(selector) {
      if (selector === 'input[type="radio"], input[type="checkbox"], label input') {
        return [{ checked: answered, getAttribute: () => null }];
      }
      return [];
    },
    querySelector: () => null,
    addEventListener(name, fn) {
      const list = listeners.get(name) ?? [];
      list.push(fn);
      listeners.set(name, list);
    },
    removeEventListener(name, fn) {
      const list = listeners.get(name) ?? [];
      listeners.set(name, list.filter((item) => item !== fn));
    }
  };
  const emit = (name, isTrusted) => {
    for (const fn of listeners.get(name) ?? []) fn({ isTrusted });
  };
  const flush = () => new Promise((resolve) => setTimeout(resolve, 15));

  const results = [
    { requested: false, searching: false, retrying: false, resolved: false, finish: false, manual: false }
  ];
  const patches = [];
  const stop = mod.observeManualAnswerChanges({
    targets: [{ root, index: 0, type: 'single' }],
    getResult: (index) => results[index],
    onSync: (index, patch) => {
      patches.push([index, patch]);
      Object.assign(results[index], patch);
    }
  });

  try {
    // Untrusted synthetic clicks must never mark a question as manually answered.
    answered = true;
    emit('click', false);
    await flush();
    assert.deepEqual(patches, []);

    // Trusted user click before search immediately marks manual.
    emit('click', true);
    await flush();
    assert.deepEqual(patches.at(-1), [0, { manual: true }]);

    // Trusted user click clearing the choice returns to unanswered.
    answered = false;
    emit('change', true);
    await flush();
    assert.deepEqual(patches.at(-1), [0, { manual: false, finish: false }]);

    // After a failed search, trusted manual answering marks manual + finish and clears error.
    results[0] = { requested: true, searching: false, retrying: false, resolved: true, finish: false, manual: false, error: '未找到答案' };
    answered = true;
    emit('click', true);
    await flush();
    assert.deepEqual(patches.at(-1), [0, { manual: true, finish: true, resolved: true, error: undefined }]);

    // Subsequent status recomputation keeps manual=true while DOM remains answered and no new search/retry started.
    assert.equal(mod.resolveManualAnswerState({ root, type: 'single', result: { requested: true, resolved: true, finish: false } }), true);

    // Starting a retry clears the manual override immediately.
    assert.equal(mod.resolveManualAnswerState({ root, type: 'single', result: { retrying: true, requested: false, resolved: false } }), false);
    assert.equal(mod.resolveManualAnswerState({ root, type: 'single', result: { requested: true, resolved: true, finish: true } }), false);
  } finally {
    stop();
  }

  // Disposed observer stops listening.
  results[0] = { requested: false, searching: false, retrying: false, resolved: false, finish: false, manual: false };
  answered = true;
  const countBefore = patches.length;
  emit('click', true);
  await flush();
  assert.equal(patches.length, countBefore);
});
