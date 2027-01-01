import { existsSync } from 'node:fs';
import { join } from 'node:path';

// A Windows PATH entry can point to a standalone binary without openssl.cnf.
// Git for Windows ships the CLI together with its configuration.
const gitOpenSSL = join(process.env.ProgramFiles || 'C:\\Program Files', 'Git', 'usr', 'bin', 'openssl.exe');
export const openssl = process.platform === 'win32' && existsSync(gitOpenSSL) ? gitOpenSSL : 'openssl';
