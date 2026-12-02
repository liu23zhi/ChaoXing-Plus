// Invoke only the independently compiled first-party receipt fixture.
// The fixture replaces WinHTTP I/O, keeps TLS/URL/header validation in the
// executable, and never starts a target process or contacts a service.
import assert from 'node:assert/strict';
import { execFile } from 'node:child_process';
import { promisify } from 'node:util';
import { basename } from 'node:path';

const bin = process.argv[2];
if (!bin || basename(bin).toLowerCase() !== 'owned-receipt.exe')
  throw new Error('Supply the isolated owned-receipt.exe fixture.');
const { stdout, stderr } = await promisify(execFile)(bin, []);
assert.equal(stderr, '');
assert.match(stdout, /^NATIVE EXAM RECEIPT PASS\r?$/m);
process.stdout.write(stdout);
