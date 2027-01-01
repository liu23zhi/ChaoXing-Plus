import test from 'node:test';
import assert from 'node:assert/strict';
import crypto from 'node:crypto';
import dgram from 'node:dgram';
import http from 'node:http';
import { spawn } from 'node:child_process';
import { copyFile, mkdtemp, readFile, rm } from 'node:fs/promises';
import { existsSync } from 'node:fs';
import { tmpdir } from 'node:os';
import path from 'node:path';

function sha256Hex(value) {
  return crypto.createHash('sha256').update(value, 'utf8').digest('hex');
}

function verifyUdpEndPacket(raw, expectedShortCode, expectedToken, expectedIdentity) {
  const parts = String(raw).trim().split(' ');
  if (parts.length !== 5 || parts[0] !== 'CXEND1') return false;
  const [, shortCode, ts, tokenHash, proof] = parts;
  if (shortCode !== expectedShortCode) return false;
  if (!/^\d{8}T\d{6}Z$/u.test(ts)) return false;
  const expectedTokenHash = sha256Hex(expectedToken);
  const expectedIdentityHash = sha256Hex(expectedIdentity);
  if (tokenHash !== expectedTokenHash) return false;
  const expectedProof = sha256Hex(`tikuhelper/udp-end/v1:${shortCode}:${ts}:${expectedTokenHash}:${expectedIdentityHash}`);
  return proof === expectedProof;
}

test('源码接线：15 秒心跳、1 分钟断网自毁、先释放租约再上传最终日志且跳过多余 script-ready', async () => {
  const read = async (rel) => (await readFile(new URL(`../windows/native-source/${rel}`, import.meta.url), 'utf8')).replace(/\r\n/g, '\n');
  const [lease, host, session, homeLog, adapter] = await Promise.all([
    read('script-lease.c'),
    read('host.c'),
    read('host-session.inc'),
    read('home-run-log.inc'),
    read('adapter-account.c')
  ]);

  assert.match(lease, /#define\s+LEASE_HEARTBEAT_INTERVAL\s+\(15ULL\s*\*\s*LEASE_SECOND\)/u);
  assert.match(lease, /#define\s+LEASE_DISCONNECT_LIMIT\s+LEASE_MINUTE/u);
  assert.match(lease, /CXEND1 %s %s %s %s/u);
  assert.match(session, /连续断网达到1分钟触发断网自毁并退出/u);

  const doneIdx = host.indexOf('done:\n    h_active_stage = "收尾与上传最终日志";');
  assert.ok(doneIdx > 0, 'host.c done label found');
  const doneBlock = host.slice(doneIdx, doneIdx + 8500);
  const endPos = doneBlock.indexOf('cx_script_lease_end(');
  const finalizePos = doneBlock.indexOf('h_run_log_stream_finalize_grant(');
  assert.ok(endPos > 0 && finalizePos > 0 && endPos < finalizePos,
    'h_run 必须先释放服务端租约再上传最终日志，避免弱网日志阻塞立即重启');

  for (const fn of ['h_unhandled_exception_filter', 'h_console_ctrl_handler']) {
    const m = new RegExp(`^static [^\\n]*${fn}\\([\\s\\S]*?\\n\\}`, 'm').exec(host);
    assert.ok(m, `${fn} exists`);
    const ep = m[0].indexOf('cx_script_lease_end_emergency()');
    const lp = m[0].indexOf('cx_adapter_report_script_run_log_snapshot(');
    assert.ok(ep > 0 && lp > 0 && ep < lp, `${fn} 必须先紧急释放租约再上传崩溃/信号日志`);
  }
  const homeCrash = /^static LONG WINAPI home_unhandled_exception_filter\([\s\S]*?\n\}/m.exec(homeLog);
  assert.ok(homeCrash && homeCrash[0].indexOf('cx_script_lease_end_emergency()') < homeCrash[0].indexOf('home_run_log_flush_segments('),
    'home_unhandled_exception_filter 必须先紧急释放租约再冲刷多浏览器日志');
  assert.match(adapter, /if\s*\(inProgress(?:\s*&&\s*!cx_adapter_script_debug_mode\(\))?\)\s*\{[\s\S]*?policyPath/u,
    '最终封口日志（inProgress=FALSE）跳过多余 GET /script-ready 预请求以减少弱网往返');
});

const hostExe = process.env.CX_NATIVE_HOST_EXE || path.resolve('windows/native-build/bin/chaoxing_plus.exe');

test('Windows 真进程：客户端闪退后在弱网慢日志上传期间，UDP 立即释放令牌且新启动不被 409 拦截', {
  skip: process.platform !== 'win32' || !existsSync(hostExe),
  timeout: 45000
}, async (t) => {
  const dir = await mkdtemp(path.join(tmpdir(), 'cx-crash-weak-restart-'));
  t.after(() => rm(dir, { recursive: true, force: true, maxRetries: 10, retryDelay: 100 }));

  const tokenA = 'sr_' + 'a'.repeat(43);
  const tokenB = 'sr_' + 'b'.repeat(43);
  let activeSession = null;
  let endedSession = null;
  let udpReleasedAt = 0;
  let slowFinalLogStartedAt = 0;
  let slowFinalLogFinishedAt = 0;
  let slowFinalLogBody = '';
  let restartSucceededWhileLogInFlight = false;
  let udpPacketCount = 0;
  let rawSecretLeakedInUdp = false;
  let preflightCount = 0;
  let activateCount = 0;
  let runLogRequests = 0;

  // 真实回环 UDP 监听（模拟服务端 SCRIPT_LEASE_END_UDP_ADDR）
  const udpServer = dgram.createSocket('udp4');
  await new Promise((resolve) => udpServer.bind(0, '127.0.0.1', resolve));
  const udpPort = udpServer.address().port;
  t.after(() => new Promise((resolve) => udpServer.close(() => resolve())));

  udpServer.on('message', (msg) => {
    const text = msg.toString('utf8');
    if (text.includes(tokenA) || (activeSession && activeSession.identity && text.includes(activeSession.identity))) {
      rawSecretLeakedInUdp = true;
    }
    if (activeSession && verifyUdpEndPacket(text, 'a1', activeSession.token, activeSession.identity)) {
      udpPacketCount += 1;
      if (!udpReleasedAt) udpReleasedAt = Date.now();
      endedSession = { ...activeSession, endedAt: Date.now(), reason: 'client_ended' };
      activeSession = null;
    }
  });

  // 真实回环 HTTP 弱网服务端：最终日志人为延迟 2500ms，/end 也延迟 800ms，且单设备槽位互斥
  const server = http.createServer((req, res) => {
    const chunks = [];
    req.on('data', (c) => chunks.push(c));
    req.on('end', async () => {
      const bodyText = Buffer.concat(chunks).toString('utf8');
      let bodyJson = null;
      try { bodyJson = bodyText ? JSON.parse(bodyText) : null; } catch {}
      const auth = String(req.headers.authorization || '');
      const identity = String(req.headers['x-script-identity'] || '');
      const urlPath = req.url || '';

      if (urlPath.startsWith('/api/script-command/a1/activate')) {
        const isPreflight = urlPath.includes('preflight=1');
        if (activeSession) {
          res.writeHead(409, { 'Content-Type': 'application/json' });
          res.end(JSON.stringify({ code: 'SCRIPT_DEVICE_BUSY', message: '该脚本已有设备在线' }));
          return;
        }
        if (isPreflight) {
          preflightCount += 1;
          res.writeHead(204);
          res.end();
          return;
        }
        const ticket = String((bodyJson && bodyJson.activationToken) || req.headers['x-script-activation'] || '');
        const reqIdentity = String((bodyJson && bodyJson.identity) || identity || '');
        if (!ticket || !reqIdentity) {
          res.writeHead(400, { 'Content-Type': 'application/json' });
          res.end(JSON.stringify({ message: 'missing activationToken or identity' }));
          return;
        }
        activateCount += 1;
        const issuedToken = ticket === 'ticket-second' ? tokenB : tokenA;
        activeSession = { token: issuedToken, identity: reqIdentity };
        res.writeHead(200, { 'Content-Type': 'application/json' });
        res.end(JSON.stringify({
          token: issuedToken,
          expiresAt: '2099-01-01T00:00:00Z',
          heartbeatUrl: '/api/script-command/a1/heartbeat',
          endUdpPort: udpPort
        }));
        return;
      }

      if (urlPath === '/api/script-command/a1/heartbeat') {
        if (!activeSession || auth !== `Bearer ${activeSession.token}` || identity !== activeSession.identity) {
          res.writeHead(401, { 'Content-Type': 'application/json' });
          res.end('{"message":"unauthorized"}');
          return;
        }
        res.writeHead(200, { 'Content-Type': 'application/json' });
        res.end('{"expiresAt":"2099-01-01T00:00:00Z"}');
        return;
      }

      if (urlPath === '/api/script-command/a1/end') {
        // 模拟弱网 TCP/HTTPS 延迟 800ms
        await new Promise((r) => setTimeout(r, 800));
        if (activeSession && auth === `Bearer ${activeSession.token}` && identity === activeSession.identity) {
          endedSession = { ...activeSession, endedAt: Date.now(), reason: 'client_ended' };
          activeSession = null;
          res.writeHead(204);
          res.end();
          return;
        }
        if (endedSession && auth === `Bearer ${endedSession.token}` && identity === endedSession.identity) {
          res.writeHead(204);
          res.end();
          return;
        }
        res.writeHead(401);
        res.end();
        return;
      }

      if (urlPath === '/api/extension-logs/script-ready') {
        if (!activeSession || auth !== `Bearer ${activeSession.token}` || identity !== activeSession.identity) {
          res.writeHead(401);
          res.end();
          return;
        }
        if (req.method === 'POST') {
          res.writeHead(204);
          res.end();
          return;
        }
        res.writeHead(200, { 'Content-Type': 'application/json' });
        res.end('{"enabled":true,"content_hash":"87971b0901e36873c4fff36cfa8df2fa04c3104554562a3752a4c2274385c2f1"}');
        return;
      }

      if (urlPath === '/api/extension-logs/script-run-log') {
        runLogRequests += 1;
        const parsed = bodyJson;
        const isFinal = parsed && parsed.in_progress === false;
        const matchesActive = activeSession && auth === `Bearer ${activeSession.token}` && identity === activeSession.identity;
        const matchesEndedGrace = isFinal && endedSession && auth === `Bearer ${endedSession.token}`
          && identity === endedSession.identity && (Date.now() - endedSession.endedAt) <= 60000;
        if (!matchesActive && !matchesEndedGrace) {
          res.writeHead(401);
          res.end();
          return;
        }
        if (isFinal) {
          slowFinalLogStartedAt = Date.now();
          slowFinalLogBody = parsed.text || '';
          // 模拟弱网：最终崩溃封口日志慢传 2500ms；就在这段耗时内模拟用户立刻重启第二份脚本！
          const retryPromise = new Promise((resolve) => {
            setTimeout(async () => {
              try {
                const retryRes = await fetch(`http://127.0.0.1:${server.address().port}/api/script-command/a1/activate`, {
                  method: 'POST',
                  headers: { 'Content-Type': 'application/json' },
                  body: JSON.stringify({
                    activationToken: 'ticket-second',
                    identity: '2'.repeat(64)
                  })
                });
                restartSucceededWhileLogInFlight = retryRes.status === 200;
              } catch {
                restartSucceededWhileLogInFlight = false;
              }
              resolve();
            }, 150);
          });
          await Promise.all([
            retryPromise,
            new Promise((r) => setTimeout(r, 2500))
          ]);
          slowFinalLogFinishedAt = Date.now();
        }
        res.writeHead(204);
        res.end();
        return;
      }

      res.writeHead(404);
      res.end();
    });
  });

  await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve));
  t.after(() => new Promise((resolve) => server.close(() => resolve())));
  const origin = `http://127.0.0.1:${server.address().port}`;

  // 复制系统自带的 where.exe 为 CXExam.exe（优先 32 位 SysWOW64 版本，兼容 32/64 位 Windows）：
  // 收到 --remote-debugging-port 参数会立刻以非零退出码退出，
  // 真实复现第三方考试客户端启动后瞬间闪退且不等待标准输入的场景。
  const systemRoot = process.env.SystemRoot || 'C:\\Windows';
  const sysWow64Where = path.join(systemRoot, 'SysWOW64', 'where.exe');
  const whereExe = existsSync(sysWow64Where) ? sysWow64Where : path.join(systemRoot, 'System32', 'where.exe');
  const crashClient = path.join(dir, 'CXExam.exe');
  await copyFile(whereExe, crashClient);
  const bootstrap = Buffer.from(JSON.stringify({
    noDiskWrite: true,
    silentScenario: true,
    settings: {
      'common.settings.tiku-adapter.baseurl': origin,
      'common.settings.tiku-adapter.script-session-url': `${origin}/api/script-command/a1/activate`,
      'common.settings.tiku-adapter.script-activation-token': 'ticket-first'
    }
  })).toString('base64');

  const child = spawn(hostExe, [
    '--silent-scenario', '--silent-delete-simulate', '--silent-client', crashClient,
    '--no-disk-write', '--no-log', '--no-scan-all', '--quiet',
    '--inject-mode', 'cdp-port', '--debug-timeout', '1500', '--no-elevate', '--port', '0',
    '--data-dir', dir
  ], {
    cwd: dir,
    windowsHide: true,
    stdio: ['ignore', 'pipe', 'pipe'],
    env: { ...process.env, USERPROFILE: dir, CXPLUS_SCRIPT_BOOTSTRAP_B64: bootstrap }
  });
  let stdout = '';
  let stderr = '';
  child.stdout?.setEncoding('utf8');
  child.stderr?.setEncoding('utf8');
  child.stdout?.on('data', (chunk) => { stdout += chunk; });
  child.stderr?.on('data', (chunk) => { stderr += chunk; });

  const exitCode = await new Promise((resolve, reject) => {
    const timer = setTimeout(() => { child.kill(); reject(new Error('host timed out')); }, 30000);
    child.once('error', reject);
    child.once('close', (code) => { clearTimeout(timer); resolve(code); });
  });

  const diag = `exitCode=${exitCode} preflight=${preflightCount} activate=${activateCount} runLogs=${runLogRequests} udp=${udpPacketCount} stdout=${stdout.slice(0, 400)} stderr=${stderr.slice(0, 400)}`;
  assert.equal(rawSecretLeakedInUdp, false, `UDP 快速释放包绝不得包含明文令牌或身份码（${diag}）`);
  assert.ok(udpPacketCount >= 1 && udpReleasedAt > 0, `期望收到真实 UDP CXEND1 快速释放包，实际收到 ${udpPacketCount} 个（${diag}）`);
  assert.ok(slowFinalLogStartedAt > 0 && slowFinalLogFinishedAt > slowFinalLogStartedAt,
    `旧进程在释放租约后仍应完成弱网最终崩溃日志封口上传（${diag}）`);
  assert.ok(udpReleasedAt <= slowFinalLogStartedAt + 500 && udpReleasedAt < slowFinalLogFinishedAt,
    `UDP 释放 (${udpReleasedAt}) 必须早于弱网最终日志上传完成 (${slowFinalLogFinishedAt})（${diag}）`);
  assert.equal(restartSucceededWhileLogInFlight, true,
    `旧进程弱网慢传日志尚未结束时，用户立即重新启动脚本必须直接成功（不能报 409）（${diag}）`);
  assert.match(slowFinalLogBody, /退出归因=/u, `封口崩溃日志中应保留明确中文退出归因（${diag}）`);
});
