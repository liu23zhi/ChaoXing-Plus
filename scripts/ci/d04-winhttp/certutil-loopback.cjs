// No backend and no outbound calls: a one-response TLS server for the trust probe.
const fs = require('node:fs');
const https = require('node:https');
const { SSL_OP_NO_TICKET } = require('node:crypto').constants;
const server = https.createServer({
  cert: fs.readFileSync('cert.pem'),
  key: fs.readFileSync('key.pem'),
  minVersion: 'TLSv1.2',
  secureOptions: SSL_OP_NO_TICKET,
}, (req, res) => {
  res.writeHead(req.method === 'GET' && req.url === '/probe' ? 204 : 404, { Connection: 'close' });
  res.end();
});
// Force an independent TLS handshake after installing and removing trust.
server.on('resumeSession', (_id, cb) => cb(null, null));
server.listen(37441, '127.0.0.1', () => fs.writeFileSync('ready', 'ready\n', { flag: 'wx' }));
