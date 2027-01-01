import { relative, sep } from 'node:path';

// Test names, response bodies and user data never go into the uploaded report.
// Node also emits a final summary without "file". A file without any tests can
// be an "ok" TAP item, but has no per-file summary and must fail verification.
export default async function* summaries(events) {
  for await (const { type, data } of events) {
    if (type !== 'test:summary') continue;
    const file = data.file ? relative(process.cwd(), data.file).split(sep).join('/') : null;
    yield JSON.stringify({ file, success: data.success, counts: data.counts }) + '\n';
  }
}
