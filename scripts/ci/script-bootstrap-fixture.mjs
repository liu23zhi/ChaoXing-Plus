import http from 'node:http';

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
