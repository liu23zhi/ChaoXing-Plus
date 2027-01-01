import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';

const projectsSource = await readFile(new URL('../src/projects/index.ts', import.meta.url), 'utf8');
const cxSource = await readFile(new URL('../src/projects/cx.ts', import.meta.url), 'utf8');

test('通用面板在可能等待网络的项目钩子之前注册', () => {
  assert.match(projectsSource, /return \[CommonProject, CXProject, BackgroundProject\];/u,
    '本地通用面板必须先于学习通项目的可选远程/长流程钩子初始化');
});

test('繁体字还原按需请求且不阻塞启动，同一文档共享在途请求', () => {
  const hook = cxSource.slice(cxSource.indexOf('cxSecretFontRecognize: {'), cxSource.indexOf('jfkGuide: {'));
  assert.match(hook, /void mappingRecognize\(document\)\.catch/u);
  assert.doesNotMatch(hook, /await mappingRecognize/u, '远程字库不能阻塞后续项目或本地面板');
  const mapping = cxSource.slice(cxSource.indexOf('async function mappingRecognize('), cxSource.indexOf('let typrMappingLoad'));
  assert.ok(mapping.indexOf('collectSecretFontEvidence(doc)') < mapping.indexOf('loadTyprMapping()'),
    '没有 font-cxsecret 标记的普通页面必须在任何远程请求之前返回');
  assert.match(mapping, /if \(evidence\.markedElementCount === 0\) return;/u);
  const loader = cxSource.slice(cxSource.indexOf('async function loadTyprMapping('), cxSource.indexOf('export function hasFaceRecognition'));
  assert.match(loader, /if \(typrMappingLoad\) return typrMappingLoad;/u);
  assert.match(loader, /if \(!result \|\| Object\.keys\(result\)\.length === 0\) typrMappingLoad = undefined;/u);
});
