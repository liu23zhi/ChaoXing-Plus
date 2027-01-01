function resolveSafeHttpUrl(raw: string): string | undefined {
  const trimmed = String(raw ?? '').trim();
  if (!trimmed) return undefined;
  try {
    const parsed = new URL(trimmed);
    return parsed.protocol === 'http:' || parsed.protocol === 'https:' ? parsed.href : undefined;
  } catch {
    return undefined;
  }
}

export class SearchInfosElement extends HTMLElement {
  infos: Array<{ name: string; homepage: string; results: Array<[string, string, Record<string, unknown>]>; error?: string }> = [];
  question = '';

  connectedCallback(): void {
    const doc = this.ownerDocument;
    const title = doc.createElement('div');
    title.className = 'search-info-title';
    title.textContent = this.question || '无题目';

    const nodes: Node[] = [title];
    for (const info of this.infos || []) {
      const details = doc.createElement('details');
      details.open = true;

      const summary = doc.createElement('summary');
      const safeHomepage = resolveSafeHttpUrl(info.homepage);
      if (safeHomepage) {
        const link = doc.createElement('a');
        link.href = safeHomepage;
        link.target = '_blank';
        link.rel = 'noopener noreferrer';
        link.textContent = info.name ?? '';
        summary.append(link);
      } else {
        const label = doc.createElement('span');
        label.textContent = info.name ?? '';
        summary.append(label);
      }
      details.append(summary);

      if (info.error) {
        const errorEl = doc.createElement('div');
        errorEl.className = 'error';
        errorEl.textContent = info.error;
        details.append(errorEl);
      }

      for (const item of info.results || []) {
        const row = doc.createElement('div');
        const strong = doc.createElement('strong');
        strong.textContent = '答案：';
        const code = doc.createElement('code');
        code.textContent = item[1] ?? '';
        row.append(strong, code);
        details.append(row);
      }

      nodes.push(details);
    }

    this.replaceChildren(...nodes);
  }
}
