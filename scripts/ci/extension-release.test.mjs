import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { readFileSync } from 'node:fs';
import { posix } from 'node:path';
import test from 'node:test';
import ts from '@typescript/typescript6';

// Use a reader independent of the build's ZIP writer. Read and compare every
// member (including its CRC), without extracting or executing packaged code.
const inspect = String.raw`
import json, stat, sys, zipfile
from html.parser import HTMLParser
from pathlib import Path

class References(HTMLParser):
    def handle_starttag(self, tag, attrs):
        for key, value in attrs:
            if key == 'src' or (key == 'href' and tag in ('link', 'a')):
                if not (tag == 'a' and value.startswith(('https://', '#'))):
                    pages[name].append(value)

root = Path('dist')
expected = set()
for f in root.rglob('*'):
    assert not f.is_symlink(), 'unexpected link in dist'
    if f.is_file():
        expected.add(f.relative_to(root).as_posix())
pages = {}
with zipfile.ZipFile(sys.argv[1]) as archive:
    files = archive.namelist()
    assert len({p.casefold() for p in files}) == len(files), 'duplicate archive paths'
    assert set(files) == expected, 'missing or stale archive entries'
    for item in archive.infolist():
        name = item.filename
        assert item.orig_filename == name and not set('\\:').intersection(name), 'ambiguous archive path'
        assert not stat.S_ISLNK(item.external_attr >> 16), 'unexpected archive link'
        source = root / name
        assert item.file_size == source.stat().st_size > 0, name
        data = archive.read(item)
        assert data == source.read_bytes(), name
        if name.endswith('.html'):
            pages[name] = []
            References().feed(data.decode('utf-8'))
    print(json.dumps([files, json.loads(archive.read('manifest.json')), pages]))
`;

test('release ZIP contains the exact MV3 build and a closed set of referenced resources', () => {
  const version = readFileSync('build.mjs', 'utf8').match(/^const version = '([\d.]+)';$/m)?.[1];
  assert.match(version, /^\d+(?:\.\d+){1,3}$/);
  const [files, manifest, pages] = JSON.parse(execFileSync('python3', [
    '-I', '-c', inspect, 'chaoxing-plus-' + version + '.zip'
  ], { encoding: 'utf8' }));
  assert.equal(manifest.version, version);
  assert.equal(manifest.manifest_version, 3);
  const reached = new Set([
    'manifest.json', '_locales/' + manifest.default_locale + '/messages.json',
    ...Object.values(manifest.icons), manifest.action.default_popup, manifest.background.service_worker,
    ...manifest.content_scripts.flatMap(entry => [...entry.js, ...(entry.css ?? [])]),
    ...manifest.web_accessible_resources.flatMap(entry => entry.resources)
  ]);
  for (const file of reached) {
    assert.ok(files.includes(file), 'Missing extension resource: ' + file);
    const refs = file.endsWith('.js')
      ? ts.preProcessFile(readFileSync('dist/' + file, 'utf8'), true, false).importedFiles.map(item => item.fileName)
      : pages[file] ?? [];
    for (const ref of refs) reached.add(posix.join(posix.dirname(file), ref));
  }
  assert.deepEqual([...reached].sort(), files.sort(), 'unreferenced files in release ZIP');
});
