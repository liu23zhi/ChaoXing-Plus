import { QuestionResolver, QuestionTypes, WorkContext } from './interface';
import { resolvePlainAnswer } from './utils';
import { answerSimilar, removeRedundant, answerExactMatch, normalizeCanonicalOptionText, Rating } from '../utils/string';
import { runtimeLog } from '../../runtime/logger.js';

function nowrap(value: string, replacement = ''): string {
  return value.replace(/\s+/g, replacement);
}

type SimilarResultScore = {
  similarCount: number;
  similarSum: number;
};

/** Sort higher-confidence multi-choice candidates first. */
export function compareSimilarResults(a: SimilarResultScore, b: SimilarResultScore): number {
  const aScore = a.similarCount * 100 + a.similarSum;
  const bScore = b.similarCount * 100 + b.similarSum;
  return bScore - aScore;
}

function readDisplayLabel(value: string): string | undefined {
  const normalized = String(value ?? '').trim().toUpperCase();
  const match = normalized.match(/^(?:(?:答案|选项|选择)(?:是|为)?\s*[:：]?\s*)?([A-Z])(?=$|[.。、,:：])/u);
  return match?.[1];
}

/**
 * Find the visible-label scope for an option element.
 *
 * `work.ts` reads the visible label from `.answerBg, li`; the resolver used to
 * look only at `.answerBg, .clearfix`, so chapter-test options (`ul li .after`)
 * never exposed a label. The silent positional fallback hid that: the label was
 * unreadable and the answer was still "found".
 */
function optionLabelScope(option: HTMLElement): Element | null | undefined {
  return option.closest?.('.answerBg, .clearfix, li');
}

/** Read one option's visible label, falling back to its own text prefix. */
function readOptionDisplayLabel(option: HTMLElement): string | undefined {
  const optionRoot = optionLabelScope(option);
  const visibleLabel = optionRoot?.querySelector<HTMLElement>('.num_option, .num_option_dx, .option_label, [data-option-label]');
  const explicitLabel = readDisplayLabel(visibleLabel?.textContent || visibleLabel?.innerText || '');
  return explicitLabel ?? readDisplayLabel(option.textContent || option.innerText);
}

/**
 * Report why a letter answer could not be mapped onto an option.
 *
 * Abstaining is only useful if it is observable: a silent `undefined` looks the
 * same as "the answer letter is simply wrong", and a silent array index looks
 * like success. Everything this resolver refuses to map must leave a trace.
 */
function warnUnresolvedOptionLabel(reason: string, label: string, options: HTMLElement[]): void {
  const preview = options
    .map((option, index) => `${index}:${nowrap(option.textContent || option.innerText || '').slice(0, 24)}`)
    .join(' | ');
  runtimeLog('warn', `[option-label] ${reason}`, `label=${label}`, `optionCount=${options.length}`, preview);
}

/**
 * Find an option by its visible label; Chaoxing data values may be remapped.
 *
 * The visible label (`.num_option`, `.num_option_dx`, or a label attribute) and
 * the platform submit value (`data`) are different things and may be
 * misaligned, so an answer letter may only be resolved through a label that was
 * actually read off the page. When no option exposes a label, the array position
 * carries no meaning: returning `options[letter - 65]` used to pick an option
 * that merely sat in that slot, with no warning and no trace on a wrong answer.
 */
export function resolveOptionByDisplayLabel(options: HTMLElement[], answer: string): HTMLElement | undefined {
  const label = readDisplayLabel(answer);
  if (!label) {
    return undefined;
  }

  const labels = options.map((option) => readOptionDisplayLabel(option));
  if (!labels.some(Boolean)) {
    warnUnresolvedOptionLabel('no visible option label; refusing positional fallback', label, options);
    return undefined;
  }

  const matches = options.filter((_, index) => labels[index] === label);
  if (matches.length === 1) {
    return matches[0];
  }
  warnUnresolvedOptionLabel(
    matches.length === 0 ? 'no option carries the answer letter' : 'several options carry the answer letter',
    label,
    options
  );
  return undefined;
}

type UnresolvedReason = 'NO_MATCH' | 'AMBIGUOUS_MATCH' | 'INVALID_ANSWER_GROUP';

function unresolved(reason: UnresolvedReason = 'NO_MATCH') {
  return { finish: false as const, reason };
}

/** Similar text must not differ in a negation, sign or numeric condition. */
function contrastKey(value: string): string {
  const text = removeRedundant(value).normalize('NFKC').replace(/−/gu, '-').toLowerCase();
  return (text.match(/\b(?:no|not|never|without|false)\b|不|未|无|非|否|没|禁|[+\-]?\d+(?:\.\d+)?|[+\-±]/gu) || []).join('\0');
}

function guardedRatings(answers: string[], options: string[]): Rating[] {
  const groups = new Map<string, string[]>();
  for (const answer of answers) {
    const key = contrastKey(answer);
    const list = groups.get(key) ?? [];
    list.push(answer);
    groups.set(key, list);
  }
  return options.map(option => answerSimilar(groups.get(contrastKey(option)) ?? [], [option])[0]);
}

// The v1 provider already sends exact answer values. Its legacy display
// string cannot express whether a '#' belongs to one value or separates slots.
function canonicalAnswerParts(row: { extra_data?: unknown }): string[] | undefined {
  const meta = row.extra_data;
  if (!meta || typeof meta !== 'object') return undefined;
  const { ai, answerParts } = meta as { ai?: unknown; answerParts?: unknown };
  if (ai !== true || !Object.prototype.hasOwnProperty.call(meta, 'answerParts')) return undefined;
  return Array.isArray(answerParts) && answerParts.every(part => typeof part === 'string' && part.trim() !== '')
    ? answerParts : []; // Invalid authoritative data never falls back to display text.
}

const defaultSlotSeparators = ['===', '#', '---', '###', '|', ';', '；'];

function readOrderedSlots(raw: string, separators = defaultSlotSeparators): string[] | undefined {
  const text = raw.trim();
  if (!text) return [];
  if (text.startsWith('[')) {
    try {
      const value: unknown = JSON.parse(text);
      if (!Array.isArray(value) || value.some(slot => typeof slot !== 'string' && !Number.isFinite(slot))) return undefined;
      return value.map(String);
    } catch {
      return undefined;
    }
  }
  for (const separator of separators.length === 0 ? defaultSlotSeparators : separators) {
    if (separator.trim() && raw.includes(separator)) return raw.split(separator);
  }
  return [raw];
}

/** 默认答案题目处理器 */
export function createDefaultQuestionResolver<E>(
  ctx: WorkContext<E>
): Record<'single' | 'multiple' | 'completion' | 'judgement', QuestionResolver<E>> {
  const apply = async (type: QuestionTypes, answer: string, option: HTMLElement, handler: Parameters<QuestionResolver<E>>[2]) => {
    await ctx.waitForContinue?.();
    await handler(type, answer, option, ctx);
  };

  return {
    async single(infos, options, handler) {
      const rawAnswers: string[] = [];
      const looseAnswers: string[] = [];
      const authoritative: string[] = [];
      for (const row of infos.flatMap(info => info.results)) {
        const parts = canonicalAnswerParts(row);
        if (parts !== undefined) {
          if (parts.length !== 1) return unresolved('INVALID_ANSWER_GROUP');
          authoritative.push(parts[0]);
        } else {
          const slots = readOrderedSlots(row.answer, ctx.answerSeparators);
          if (!slots || slots.some(value => !value.trim())) return unresolved('INVALID_ANSWER_GROUP');
          rawAnswers.push(row.answer);
          looseAnswers.push(...slots);
        }
      }
      const allAnswer = [...authoritative, ...looseAnswers];
      const optionStrings = options.map(o => removeRedundant(o.innerText));
      const canonicalOptionStrings = options.map(o => normalizeCanonicalOptionText(o.innerText));
      let ratings: Rating[] = [];
      const unmatched = (reason: UnresolvedReason = 'NO_MATCH') => ({
        ...unresolved(reason), allAnswer, ratings: ratings.map(r => r.rating), options: optionStrings
      });
      const exact = ctx.answerMatchMode === 'similar' || ctx.answerMatchMode === 'exact'
        ? options.filter((option, index) => {
            // Legacy answers keep their existing exact comparison. Authoritative
            // AI parts already passed through the backend option formatter and
            // may differ from the page only by that formatter's punctuation or
            // full-width normalization. Compare both in that same representation.
            const matchesLegacy = answerExactMatch(looseAnswers, [option.innerText]).length === 1;
            const canonicalOption = canonicalOptionStrings[index];
            const matchesCanonical = canonicalOption !== '' && authoritative.some(answer => {
              const canonicalAnswer = normalizeCanonicalOptionText(answer);
              return canonicalAnswer !== '' && canonicalAnswer === canonicalOption;
            });
            return matchesLegacy || matchesCanonical;
          }) : [];
      const candidates = new Set(exact);
      let duplicateLabel = false;
      for (const row of rawAnswers) {
        const label = nowrap(row, '').trim();
        if (!/^[A-Z]$/u.test(label)) continue;
        // A literal option text takes precedence over interpreting that
        // same answer as a label, not over a different source's evidence.
        if (options.some(candidate => answerExactMatch([label], [candidate.innerText]).length > 0)) continue;
        const option = resolveOptionByDisplayLabel(options, label);
        if (option) candidates.add(option);
        else if (options.filter(candidate => readOptionDisplayLabel(candidate) === label).length > 1) duplicateLabel = true;
      }
      if (candidates.size > 1 || duplicateLabel) return unmatched('AMBIGUOUS_MATCH');
      const option = candidates.values().next().value;
      if (option) {
        await apply('single', option.innerText, option, handler);
        return exact.includes(option) ? { finish: true } : { finish: true, option };
      }
      if (ctx.answerMatchMode === 'similar') {
        ratings = guardedRatings(looseAnswers, optionStrings);
        const ranked = ratings.map((rating, index) => ({ rating, index }))
          .sort((a, b) => b.rating.rating - a.rating.rating || a.index - b.index);
        const [best, second] = ranked;
        if (best && best.rating.rating >= 0.7) {
          if (second && best.rating.rating - second.rating.rating < 0.1) return unmatched('AMBIGUOUS_MATCH');
          await apply('single', best.rating.target, options[best.index], handler);
          return { finish: true, ratings: ratings.map(r => r.rating) };
        }
      }
      return unmatched();
    },
    async multiple(infos, options, handler) {
      const targetAnswers: string[][] = [];
      const targetOptions: HTMLElement[][] = [];

      type SimilarResult = {
        options: HTMLElement[];
        answers: string[];
        ratings: number[];
        similarSum: number;
        similarCount: number;
      };

      const similar_list: SimilarResult[] = [];
      const exact_list: HTMLElement[][] = [];
      const results = infos.map((info) => info.results).flat();
      const recognizedLabelRows = new Set<(typeof results)[number]>();
      const plainLabelCandidates = new Map<string, { options: HTMLElement[]; votes: number }>();
      const optionIndexes = new Map(options.map((option, index) => [option, index]));
      let hasResolvedPlainLabelAnswer = false;
      const hasExplicitLabels = options.some((option) => Boolean(readOptionDisplayLabel(option)));
      const hasUnlabelledExactTextAnswer = !hasExplicitLabels && results.some((result) =>
        canonicalAnswerParts(result) === undefined && options.some((option) => answerExactMatch(
          [nowrap(result.answer, '').trim()],
          [removeRedundant(option.innerText)]
        ).length === 1)
      );

      if (!hasUnlabelledExactTextAnswer) infos.forEach((info) => {
        const sourceCandidates = new Map<string, HTMLElement[]>();
        for (const result of info.results) {
          if (canonicalAnswerParts(result) !== undefined) continue;
          const plainAnswer = resolvePlainAnswer(nowrap(result.answer, '').trim());
          if (!plainAnswer) continue;

          const resolved = [...plainAnswer].map((label) => resolveOptionByDisplayLabel(options, label));
          if (resolved.some((option) => option === undefined)) continue;
          const selected = new Set(resolved as HTMLElement[]);
          if (selected.size !== resolved.length) continue;

          hasResolvedPlainLabelAnswer = true;
          recognizedLabelRows.add(result);
          const selectedOptions = options.filter((option) => selected.has(option));
          const key = selectedOptions.map((option) => optionIndexes.get(option)).join(',');
          sourceCandidates.set(key, selectedOptions);
        }

        // A provider contributes one vote only when all of its usable rows agree.
        if (sourceCandidates.size === 1) {
          const [key, selectedOptions] = sourceCandidates.entries().next().value!;
          const candidate = plainLabelCandidates.get(key);
          if (candidate) {
            candidate.votes++;
          } else {
            plainLabelCandidates.set(key, { options: selectedOptions, votes: 1 });
          }
        }
      });

      let plainLabelResolution: HTMLElement[] | undefined;
      let plainLabelConflict = false;
      if (plainLabelCandidates.size > 0) {
        const ranked = [...plainLabelCandidates.values()].sort((a, b) => b.votes - a.votes);
        const totalVotes = ranked.reduce((sum, candidate) => sum + candidate.votes, 0);
        plainLabelConflict = ranked[0].votes * 2 <= totalVotes;
        plainLabelResolution = plainLabelConflict ? undefined : ranked[0].options;
      }

      let invalidGroup = false;
      let ambiguous = false;
      const optionTexts = options.map(option => option.innerText);
      const conflicting = (sets: HTMLElement[][]) => new Set(sets.filter(set => set.length > 0)
        .map(set => set.map(option => optionIndexes.get(option)!).sort((a, b) => a - b).join(','))).size > 1;

      for (let i = 0; i < results.length; i++) {
        const result = results[i];
        if (recognizedLabelRows.has(result)) continue;
        const canonical = canonicalAnswerParts(result);
        const answers = canonical ?? readOrderedSlots(result.answer, ctx.answerSeparators);
        if (!answers || (canonical && canonical.length === 0) || answers.some(answer => !answer.trim())) {
          invalidGroup = true;
          continue;
        }
        // AI answerParts use the backend's normalized option text. Compare them
        // against the same projection of page options; displayed option text and
        // legacy-answer matching remain untouched.
        const comparableOptions = canonical === undefined
          ? optionTexts : options.map(option => normalizeCanonicalOptionText(option.innerText));
        const comparableAnswers = canonical === undefined
          ? answers : answers.map(answer => normalizeCanonicalOptionText(answer));
        if (canonical !== undefined && comparableAnswers.some(answer => answer === '')) {
          invalidGroup = true;
          continue;
        }

        if (ctx.answerMatchMode === 'similar') {
          const ratingResult: SimilarResult = { options: [], answers: [], ratings: [], similarSum: 0, similarCount: 0 };
          let complete = answers.length > 0;
          for (let answerIndex = 0; answerIndex < answers.length; answerIndex++) {
            const answer = answers[answerIndex];
            const ranked = guardedRatings([comparableAnswers[answerIndex]], comparableOptions)
              .map((rating, index) => ({ ...rating, index }))
              .sort((a, b) => b.rating - a.rating || a.index - b.index);
            const best = ranked[0];
            const second = ranked[1];
            const uniqueExact = best?.rating === 1 && second?.rating !== 1;
            if (!best || (!uniqueExact && (canonical !== undefined || best.rating < 0.7 || (second && best.rating - second.rating < 0.1)))) {
              if (best?.rating >= 0.7) ambiguous = true;
              complete = false;
              break;
            }
            const option = options[best.index];
            if (ratingResult.options.includes(option)) {
              invalidGroup = true;
              complete = false;
              break;
            }
            ratingResult.options.push(option);
            ratingResult.answers.push(answer);
            ratingResult.ratings.push(best.rating);
            ratingResult.similarSum += best.rating;
            ratingResult.similarCount++;
          }
          similar_list[i] = complete ? ratingResult
            : { options: [], answers: [], ratings: [], similarSum: 0, similarCount: 0 };
        } else if (ctx.answerMatchMode === 'exact') {
          const matched: HTMLElement[] = [];
          let complete = answers.length > 0;
          for (let answerIndex = 0; answerIndex < answers.length; answerIndex++) {
            const answer = answers[answerIndex];
            const candidates = options.filter((option, index) =>
              canonical !== undefined
                ? comparableOptions[index] === comparableAnswers[answerIndex]
                : answerExactMatch([answer], [removeRedundant(option.innerText)]).length === 1);
            if (candidates.length !== 1 || matched.includes(candidates[0])) {
              ambiguous ||= candidates.length > 1;
              invalidGroup ||= candidates.length === 1;
              complete = false;
              break;
            }
            matched.push(candidates[0]);
          }
          exact_list[i] = complete ? matched : [];
        }
      }

      if (hasResolvedPlainLabelAnswer) {
        const textSets = ctx.answerMatchMode === 'similar' ? similar_list.map(candidate => candidate.options) : exact_list;
        if (plainLabelConflict || !plainLabelResolution || conflicting([plainLabelResolution, ...textSets.filter(Boolean)])) {
          return unresolved('AMBIGUOUS_MATCH');
        }
        for (const option of plainLabelResolution) {
          await apply('multiple', option.innerText, option, handler);
        }
        return { finish: true, plainOptions: plainLabelResolution };
      }

      if (ctx.answerMatchMode === 'similar') {
        const sorted_similar_list = similar_list
          .filter((i) => i.similarCount !== 0)
          .sort((a, b) => {
            return compareSimilarResults(a, b);
          });

        if (conflicting(sorted_similar_list.map(candidate => candidate.options))) return unresolved('AMBIGUOUS_MATCH');
        if (sorted_similar_list[0]) {
          for (let i = 0; i < sorted_similar_list[0].options.length; i++) {
            await apply('multiple', sorted_similar_list[0].answers[i], sorted_similar_list[0].options[i], handler);
          }

          return { finish: true, sorted_similar_list, targetOptions, targetAnswers };
        }
      } else if (ctx.answerMatchMode === 'exact') {
        if (conflicting(exact_list)) return unresolved('AMBIGUOUS_MATCH');
        const sorted_exact_list = exact_list.sort((a, b) => b.length - a.length);
        if (sorted_exact_list[0]?.length) {
          for (let i = 0; i < sorted_exact_list[0].length; i++) {
            await apply('multiple', sorted_exact_list[0][i].innerText, sorted_exact_list[0][i], handler);
          }

          return {
            finish: true,
            sorted_exact_list: sorted_exact_list.map((i) => i.map((e) => e.innerText)),
            targetOptions,
            targetAnswers
          };
        }
      }

      return unresolved(ambiguous ? 'AMBIGUOUS_MATCH' : invalidGroup ? 'INVALID_ANSWER_GROUP' : 'NO_MATCH');
    },
    async judgement(infos, options, handler) {
      const correct = new Set(['是', '对', '正确', '确定', '√', '✓', '对的', '是的', '正确的',
        'true', 't', 'yes', 'y', '1']);
      const incorrect = new Set(['非', '否', '错', '错误', '×', '✗', 'x', '错的', '不对',
        '不正确的', '不正确', '不是', '不是的', 'false', 'f', 'no', 'n', '0']);
      const polarity = (text: string): boolean | undefined => {
        const key = removeRedundant(text).toLowerCase()
          .replace(/^[\s([（【]+|[\s.。!！)）\]】]+$/gu, '');
        return correct.has(key) ? true : incorrect.has(key) ? false : undefined;
      };
      const answers = new Map<boolean, string>();
      for (const row of infos.flatMap(info => info.results)) {
        const parts = canonicalAnswerParts(row);
        if (parts !== undefined && parts.length !== 1) return unresolved('INVALID_ANSWER_GROUP');
        const text = parts?.[0] ?? row.answer;
        const side = polarity(text);
        if (side !== undefined && !answers.has(side)) answers.set(side, text);
      }
      if (answers.size > 1) return unresolved('AMBIGUOUS_MATCH');
      if (!answers.size) return unresolved();
      const [side, answer] = answers.entries().next().value!;
      const candidates = options.filter(option => polarity(option.innerText) === side);
      if (candidates.length > 1) return unresolved('AMBIGUOUS_MATCH');
      if (candidates.length === 0) return unresolved();
      const [option] = candidates;
      await apply('judgement', answer, option, handler);
      return { finish: true, option };
    },
    async completion(infos, options, handler) {
      const complete = new Map<string, string[]>();
      let invalidGroup = false;
      for (const source of infos) {
        const answers = source.results.map(row => row.answer);
        if (!answers.some(answer => answer.trim())) continue;
        const slots = answers.length === 1
          ? canonicalAnswerParts(source.results[0]) ?? readOrderedSlots(answers[0], ctx.answerSeparators)
          : answers;
        if (!slots || slots.length === 0 || slots.length !== options.length || slots.some(slot => !slot.trim())) {
          invalidGroup = true;
          continue;
        }
        complete.set(JSON.stringify(slots), slots);
      }
      if (complete.size > 1) return unresolved('AMBIGUOUS_MATCH');
      const slots = complete.values().next().value;
      if (!slots) return unresolved(invalidGroup ? 'INVALID_ANSWER_GROUP' : 'NO_MATCH');
      for (let i = 0; i < slots.length; i++) await apply('completion', slots[i], options[i], handler);
      return { finish: true };
    }
  };
}
