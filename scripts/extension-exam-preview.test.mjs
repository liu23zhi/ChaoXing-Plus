import test from 'node:test';
import assert from 'node:assert/strict';
import { registerExamPreviewConfirmation } from '../src/extension-exam-preview.js';

const origin = 'https://exam.chaoxing.com';
const answeringUrl = `${origin}/exam-ans/exam/test/reVersionTestStartNew?tId=101&id=202`;
const previewUrl = `${origin}/exam-ans/mooc2/exam/preview?examRelationId=101&examRelationAnswerId=202`;

function sender(url, documentId, extras = {}) {
  return { id: 'fixture-extension', tab: { id: 12 }, frameId: 3, documentLifecycle: 'active',
    origin: new URL(url).origin, url, documentId, ...extras };
}

const answering = sender(answeringUrl, 'answering-document');
const preview = sender(previewUrl, 'preview-document');

function fixture() {
  const state = new Map();
  let onMessage;
  const chrome = {
    runtime: { id: 'fixture-extension', onMessage: { addListener(listener) { onMessage = listener; } } },
    tabs: { onRemoved: { addListener() {} } },
    storage: { session: {
      async get(key) { return state.has(key) ? { [key]: structuredClone(state.get(key)) } : {}; },
      async set(patch) { for (const [key, value] of Object.entries(patch)) state.set(key, structuredClone(value)); },
      async remove(key) { state.delete(key); }
    } }
  };
  const startWorker = () => registerExamPreviewConfirmation(chrome);
  startWorker();
  const send = (operation, from) => new Promise(resolve => {
    const message = { kind: 'chaoxing-plus:exam-preview-confirmation', operation };
    if (!onMessage(message, from, response => resolve(response?.allowed === true))) resolve(false);
  });
  return { send, startWorker };
}

test('a same-frame confirmation survives worker restart and is consumed once across concurrent requests', async () => {
  const { send, startWorker } = fixture();
  assert.equal(await send('consume', preview), false);
  assert.equal(await send('remember', answering), true);
  startWorker();
  const results = await Promise.all([send('consume', preview), send('consume', preview)]);
  assert.deepEqual(results, [true, false]);
  assert.equal(await send('consume', preview), false);
});

test('another tab, frame, attempt or origin cannot consume the confirmation', async () => {
  const { send } = fixture();
  assert.equal(await send('remember', answering), true);
  for (const invalid of [
    { ...preview, tab: { id: 13 } },
    { ...preview, frameId: 4 },
    { ...preview, documentId: answering.documentId },
    { ...preview, id: 'another-extension' },
    sender(previewUrl.replace('Id=101', 'Id=102'), 'other-paper'),
    sender(previewUrl.replace('Id=202', 'Id=203'), 'other-attempt'),
    sender(previewUrl.replace(origin, 'https://other.chaoxing.com'), 'other-origin'),
    sender(previewUrl.replace('/preview?', '/preview-browse?'), 'teacher-preview'),
    sender(`${previewUrl}&examRelationAnswerId=203`, 'ambiguous-preview')
  ]) assert.equal(await send('consume', invalid), false);
  assert.equal(await send('consume', preview), true);
});

test('only the source document can discard its unconsumed confirmation', async () => {
  const { send } = fixture();
  assert.equal(await send('remember', answering), true);
  await send('discard', { ...answering, documentId: 'different-answering-document' });
  assert.equal(await send('consume', preview), true);
  assert.equal(await send('remember', answering), true);
  await send('discard', answering);
  assert.equal(await send('consume', preview), false);
});

test('an expired confirmation cannot skip the countdown', async (t) => {
  let now = 1_000;
  t.mock.method(Date, 'now', () => now);
  const { send } = fixture();
  assert.equal(await send('remember', answering), true);
  now += 20_001;
  assert.equal(await send('consume', preview), false);
});
