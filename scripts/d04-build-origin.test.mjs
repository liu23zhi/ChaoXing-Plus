import { test } from 'node:test';
import assert from 'node:assert/strict';
import { extensionStatusOrigin } from './build/d04-origin.mjs';

test('D04 is off when unconfigured, including ordinary-native builds', () => {
  assert.equal(extensionStatusOrigin(undefined, false), '');
  assert.equal(extensionStatusOrigin('', false), '');
  assert.equal(extensionStatusOrigin('https://fixture.invalid:8443', true), '');
});

test('ordinary worker pins one literal HTTPS origin including its port', () => {
  assert.equal(extensionStatusOrigin('https://fixture.invalid:8443', false), 'https://fixture.invalid:8443');
  for (const invalid of ['*', 'https://*.invalid', 'http://fixture.invalid', 'https://u:p@fixture.invalid',
    'https://fixture.invalid/a', 'https://fixture.invalid?x', 'https://fixture.invalid/#x',
    'https://fixture.invalid/', 'https://fixture.invalid:443', ' https://fixture.invalid']) {
    assert.throws(() => extensionStatusOrigin(invalid, false), /D04_PROVIDER_ORIGIN/);
  }
});
