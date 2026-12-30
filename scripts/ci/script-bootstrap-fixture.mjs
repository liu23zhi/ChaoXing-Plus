import { spawn } from 'node:child_process';
import http from 'node:http';

/**
 * Async replacement for spawnSync when the child process calls back into an
 * in-process loopback HTTP fixture (spawnSync would block Node's event loop).
 */
export function spawnAsync(command, args, options = {}) {
  const { timeout = 30_000, ...rest } = options;
  return new Promise((resolve) => {
    const child = spawn(command, args, { ...rest, stdio: ['ignore', 'pipe', 'pipe'] });
    let stdout = '';
    let stderr = '';
    let error;
    let settled = false;
    child.stdout?.setEncoding('utf8');
    child.stderr?.setEncoding('utf8');
    child.stdout?.on('data', (chunk) => { stdout += chunk; });
    child.stderr?.on('data', (chunk) => { stderr += chunk; });
    const timer = timeout > 0 ? setTimeout(() => {
      if (settled) return;
      error = Object.assign(new Error(`ETIMEDOUT after ${timeout}ms`), { code: 'ETIMEDOUT' });
      try { child.kill(); } catch { }
    }, timeout) : null;
    child.once('error', (err) => {
      if (settled) return;
      settled = true;
      if (timer) clearTimeout(timer);
      resolve({ status: null, signal: null, stdout, stderr, error: err, pid: child.pid });
    });
    child.once('close', (status, signal) => {
      if (settled) return;
      settled = true;
      if (timer) clearTimeout(timer);
      resolve({ status, signal, stdout, stderr, error, pid: child.pid });
    });
  });
}

/**
 * Starts a local loopback HTTP fixture server implementing the post-d01337b
 * script-activation / preflight / heartbeat / end endpoints so authorized
 * native host CLI tests can exercise real host flows without weakening
 * production security boundaries.
 */
export async function startScriptBootstrapFixture() {
  const server = http.createServer((req, res) => {
    const url = req.url || '/';
    if (req.method === 'POST' && url.startsWith('/api/script-command/fixture/activate')) {
      if (url.includes('preflight=1')) {
        res.writeHead(204);
        res.end();
        return;
      }
      res.writeHead(200, { 'Content-Type': 'application/json' });
      res.end(JSON.stringify({
        token: 'sr_ci_fixture_token_0123456789abcdef',
        expiresAt: '2099-01-01T00:00:00Z',
        heartbeatUrl: '/api/script-command/fixture/heartbeat',
      }));
      return;
    }
    if (req.method === 'POST' && url.startsWith('/api/script-command/fixture/heartbeat')) {
      res.writeHead(200, { 'Content-Type': 'application/json' });
      res.end('{"expiresAt":"2099-01-01T00:00:00Z"}');
      return;
    }
    res.writeHead(200, { 'Content-Type': 'application/json' });
    res.end('{}');
  });
  await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve));
  const { port } = server.address();
  const origin = `http://127.0.0.1:${port}`;
  const bootstrap = Buffer.from(JSON.stringify({
    noDiskWrite: true,
    settings: {
      'common.settings.tiku-adapter.baseurl': origin,
      'common.settings.tiku-adapter.script-session-url': `${origin}/api/script-command/fixture/activate`,
      'common.settings.tiku-adapter.script-activation-token': 'ci_fixture_activation_ticket',
    },
  })).toString('base64');
  return {
    origin,
    bootstrap,
    env: (extra = {}) => ({ ...process.env, CXPLUS_SCRIPT_BOOTSTRAP_B64: bootstrap, ...extra }),
    close: () => new Promise((resolve) => server.close(resolve)),
  };
}
