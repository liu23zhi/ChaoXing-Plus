import type { QuestionEvidence, QuestionImageEvidence, SearchInformation } from '../core/index.js';
import { browserSettingsLocked, onBrowserSettingsLockChanged } from '../runtime/agreement-gate.js';
import { captureQuestionScreenshot, collectQuestionImages, questionImageRevision } from '../utils/question-images.js';
import { canSendQuestionImages, type TikuAdapterConfig } from './tiku-adapter-config.js';

const MiB = 1024 * 1024;
const maxCachedBytes = 32 * MiB;
const stripped = ({ base64: _bytes, ...metadata }: QuestionImageEvidence) => metadata;

// The panel, local answer cache and deduplication keys never retain encoded images.
export function imageIdentity(e: QuestionEvidence): QuestionEvidence {
  return {
    stemImages: e.stemImages.map(stripped),
    optionImages: e.optionImages.map(stripped),
    ...(e.questionScreenshot ? { questionScreenshot: stripped(e.questionScreenshot) } : {})
  };
}

// The backend strips leading A./B. prefixes before matching. Empty
// image-only choices would otherwise all collapse to the same empty value.
export function imageOptionTexts(rows: string[], evidence: QuestionEvidence): string[] {
  if (evidence.version !== 2) return rows;
  return rows.map((row, index) => {
    const label = /^([A-Z])[.．、:：]$/u.exec(row.trim())?.[1];
    if ((!label && row.trim()) || index >= 26 || (!evidence.questionScreenshot &&
      !evidence.optionImages.some(image => image.optionIndex === index))) return row;
    const letter = label || String.fromCharCode(65 + index);
    return letter + '. [选项' + letter + '图]';
  });
}

export function withQuestionScreenshot(e: QuestionEvidence, shot: QuestionImageEvidence): QuestionEvidence {
  // Reserve space for the screenshot before trimming individual image bytes.
  // Keep URL fallback and positional metadata even for trimmed images.
  let remaining = 16 * MiB - Math.ceil((shot.base64?.length ?? 0) * 3 / 4);
  const fit = (img: QuestionImageEvidence) => {
    const size = Math.ceil((img.base64?.length ?? 0) * 3 / 4);
    if (size > remaining) return stripped(img);
    remaining -= size;
    return img;
  };
  return { version: 2, stemImages: e.stemImages.map(fit), optionImages: e.optionImages.map(fit), questionScreenshot: shot };
}

interface Entry {
  revision: string;
  missed: boolean;
  images?: QuestionEvidence;
  pending?: Promise<QuestionEvidence>;
  screenshot?: Promise<QuestionImageEvidence | undefined>;
  size: number;
}

let lifetime = new AbortController();
onBrowserSettingsLockChanged(() => {
  if (browserSettingsLocked()) {
    lifetime.abort();
    lifetime = new AbortController();
  }
});

export function createQuestionImageSession(config: () => TikuAdapterConfig, generation: () => number,
  options: { disableOptionalImages?: boolean } = {}) {
  // Windows exam hosts run an older embedded CEF. Optional image enrichment
  // must never sit on their text-answer critical path: no capability probe,
  // no image download, no screenshot and no new rejection path. Keep the
  // session shape so callers and extension/browser multimodal mode are unchanged.
  if (options.disableOptionalImages === true) {
    return {
      expire() {},
      async prepare(_root: HTMLElement, _titleNodes: (HTMLElement | undefined)[], _options: HTMLElement[],
        _title: string, _optionsText: string, legacy: QuestionEvidence, _forceFallback: boolean) {
        return {
          check() {},
          evidence: legacy,
          identity: imageIdentity(legacy),
          fallback: async () => legacy,
          observe(_results: SearchInformation[]) {}
        };
      }
    };
  }
  let entries = new WeakMap<HTMLElement, Entry>();
  const recent = new Set<Entry>();
  let bytes = 0;
  let probe: Promise<boolean> | undefined;
  let current = -1;
  let task = new AbortController();
  let idle: ReturnType<typeof setTimeout> | undefined;
  function expire() {
    clearTimeout(idle);
    task.abort();
    for (const entry of recent) {
      entry.images = entry.pending = entry.screenshot = undefined;
      entry.size = 0;
    }
    entries = new WeakMap();
    recent.clear();
    bytes = 0;
    probe = undefined;
  }

  function remember(entry: Entry, size: number) {
    recent.delete(entry);
    recent.add(entry);
    bytes += size;
    entry.size += size;
    while (bytes > maxCachedBytes || recent.size > 64) {
      const first = recent.values().next().value!;
      recent.delete(first);
      bytes -= first.size;
      first.size = 0;
      first.images = first.screenshot = undefined;
    }
  }

  return {
    expire,
    async prepare(root: HTMLElement, titleNodes: (HTMLElement | undefined)[], options: HTMLElement[],
      title: string, optionsText: string, legacy: QuestionEvidence, forceFallback: boolean) {
      if (current !== generation() || task.signal.aborted) {
        expire();
        current = generation();
        task = new AbortController();
        lifetime.signal.addEventListener('abort', expire, { once: true, signal: task.signal });
      }
      // Drop the strong reference from the page lifetime listener after inactivity.
      clearTimeout(idle);
      idle = setTimeout(expire, 15 * 60 * 1000);
      const signal = task.signal;
      const source = config();
      const check = () => {
        const live = config();
        if (signal.aborted || browserSettingsLocked() || source.baseurl !== live.baseurl ||
          source.key !== live.key || source.scriptIdentity !== live.scriptIdentity) {
          throw new DOMException('题库授权或答题任务已变化', 'AbortError');
        }
      };
      check();
      const permitted = async () => {
        check();
        // Coalesce only concurrent probes; a subsequent retry must observe withdrawal.
        probe ??= canSendQuestionImages(source).finally(() => { probe = undefined; });
        const allowed = await probe;
        check();
        return allowed;
      };
      const allowed = await permitted();
      const titles = titleNodes.filter((n): n is HTMLElement => !!n);
      const revisionNow = () => JSON.stringify([current, title, optionsText,
        allowed ? questionImageRevision(root, titles, options) : null]);
      const revision = revisionNow();
      let entry = entries.get(root);
      if (!entry || entry.revision !== revision) {
        entry = { revision, missed: false, size: 0 };
        entries.set(root, entry);
      }
      const state = entry;
      let evidence = legacy;
      if (allowed) {
        if (!state.images) {
          state.pending ??= collectQuestionImages(root, titles, options, signal).catch(() => legacy)
            .finally(() => { state.pending = undefined; });
          const collected = await state.pending;
          check();
          if (!state.images) {
            state.images = { ...collected, version: 2 };
            remember(state, [...collected.stemImages, ...collected.optionImages]
              .reduce((sum, i) => sum + (i.base64?.length ?? 0), 0));
          }
        }
        evidence = state.images;
      }
      const addScreenshot = async (recheck: boolean) => {
        check();
        if (!allowed) return legacy;
        if (recheck && !await permitted()) return legacy;
        if (evidence.questionScreenshot) return evidence;
        if (!root.isConnected || entries.get(root) !== state ||
          revisionNow() !== revision) {
          return evidence;
        }
        if (!state.screenshot) {
          state.screenshot = captureQuestionScreenshot(root, titles, options, signal, evidence)
            .catch(() => undefined).then(shot => {
              if (!signal.aborted && shot) remember(state, shot.base64?.length ?? 0);
              return shot;
            });
        }
        const shot = await state.screenshot;
        check();
        if (!shot) state.screenshot = undefined;
        return shot ? withQuestionScreenshot(evidence, shot) : evidence;
      };
      if (state.missed || forceFallback) evidence = await addScreenshot(false);
      const identity = imageIdentity(evidence);
      return {
        check,
        evidence,
        identity,
        fallback: async () => {
          const withShot = await addScreenshot(true);
          // A successful fallback belongs to the screenshot-specific key.
          if (withShot.questionScreenshot) Object.assign(identity, imageIdentity(withShot));
          return withShot;
        },
        observe(results: SearchInformation[]) {
          if (results.length && results.every(info => !info.error && !info.results.length &&
            (info.response?.error?.code === 'NO_ANSWER' || (!info.response?.error && info.response?.answer)))) {
            state.missed = true;
          }
        }
      };
    }
  };
}
