import { browserExtensionRuntime, browserSettingsLocked } from './agreement-gate.js';

type CacheView<T> = { ok: boolean; generation: string; revision: string; rows: T[] };
const channel = 'chaoxing-plus:ordinary-question-cache';

/** The isolated script owns only a view. Serialize edits from this document,
 * and invalidate late responses when its credential or consent changes. */
export function createOrdinaryQuestionCache<T>(
  enabled: () => boolean, display: (rows: T[], error: boolean) => void
) {
  let generation: string | undefined, revision: string | undefined, epoch = 0;
  let pending = Promise.resolve();
  let reading: Promise<void> | undefined;
  const active = () => !browserSettingsLocked() && enabled();
  function reset() {
    epoch++;
    reading = undefined;
    generation = revision = undefined;
    display([], false);
  }
  function enqueue(op: 'read' | 'clear' | 'append', items?: T[]) {
    if (!active()) return Promise.resolve();
    const expected = epoch;
    const current = () => expected === epoch && active();
    async function dispatch(action: typeof op) {
      if (!current()) return;
      const message = { kind: channel, op: action, ...(action !== 'read' && { generation }),
        ...(action === 'append' && { items }) };
      const result = await browserExtensionRuntime()?.sendMessage?.(message) as CacheView<T> | undefined;
      if (!current()) return;
      if (!result?.ok || !Array.isArray(result.rows) || !result.generation || !result.revision) throw Error('unavailable');
      const changed = revision !== result.revision;
      generation = result.generation;
      revision = result.revision;
      if (changed || action === 'clear') display(result.rows, false);
    }
    pending = pending.then(async () => {
      if (op !== 'read' && !generation) await dispatch('read');
      if (current()) await dispatch(op);
    }).catch(() => {
      if (!current()) return;
      generation = revision = undefined;
      display([], true);
    });
    return pending;
  }
  function refresh() {
    if (reading === pending) return reading;
    reading = enqueue('read');
    const task = reading;
    void task.finally(() => { if (reading === task) reading = undefined; });
    return task;
  }
  return {
    reset, refresh,
    append(items: T[]) { if (items.length) void enqueue('append', items.slice(-200)); },
    clear() { return enqueue('clear'); }
  };
}
