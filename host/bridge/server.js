'use strict';

const fs = require('fs');
const http = require('http');
const net = require('net');
const path = require('path');
const { StringDecoder } = require('string_decoder');
const { WebSocketServer, WebSocket } = require('ws');

const HTTP_HOST = process.env.MW_HTTP_HOST || '127.0.0.1';
const HTTP_PORT = parseInt(process.env.MW_HTTP_PORT || '8080', 10) || 8080;
const TCP_HOST = process.env.MW_TCP_HOST || '127.0.0.1';
const WHEEL_PORT = parseInt(process.env.MW_WHEEL_PORT || '7001', 10) || 7001;
const TEL_PORT = parseInt(process.env.MW_TELEM_PORT || '7002', 10) || 7002;
const RECONNECT_MS = 1000;
const MAX_LINE_BYTES = 4096;
const MIN_WHEEL_INTERVAL_NS = 16_666_667n; // max 60 Hz
const WEB_ROOT = path.resolve(__dirname, '..', 'web');

const MIME_TYPES = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'application/javascript; charset=utf-8',
  '.mjs': 'application/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.ndjson': 'application/x-ndjson; charset=utf-8',
  '.jsonl': 'application/x-ndjson; charset=utf-8',
  '.wasm': 'application/wasm',
  '.glb': 'model/gltf-binary',
  '.gltf': 'model/gltf+json',
  '.task': 'application/octet-stream',
  '.bin': 'application/octet-stream',
  '.png': 'image/png',
  '.jpg': 'image/jpeg',
  '.jpeg': 'image/jpeg',
  '.svg': 'image/svg+xml',
  '.ico': 'image/x-icon',
  '.woff2': 'font/woff2',
  '.txt': 'text/plain; charset=utf-8',
};

// Exact enums and patterns from docs/telemetry_v1.schema.json
const WHEEL_SOURCES = new Set(['phone', 'mouse', 'replay']);
const WHEEL_ALLOWED_KEYS = new Set([
  't', 'v', 'seq', 't_host_ms', 'wheel_mrad', 'src', 'eyes_open', 'face',
]);

const CTL_ALLOWED_KEYS = new Set(['t', 'v', 'cmd', 'arg']);
const CTL_SCENARIO_ARGS = new Set([
  'straight', 'curve', 'highway_truck', 'volunteer_protocol',
]);
const CTL_CHAOS_ARGS = new Set([
  'rescue_kill', 'rescue_stop', 'rescue_cont', 'rescue_nan',
  'rescue_hallucinate_gap', 'cpu_hog_on', 'cpu_hog_off',
  'breakout_probe', 'driver_kill', 'link_drop',
]);
const CTL_DRIVER_RE = /^(live|freeze|automatism|clonic|slow_drift|stuck_throttle|replay:[A-Za-z0-9_.-]+)$/;
const CTL_RECORD_RE = /^(start:[A-Za-z0-9_-]{1,32}|stop)$/;

function parseArgs(argv) {
  let capturePath = null;
  for (let i = 2; i < argv.length; i += 1) {
    const arg = argv[i];
    if (arg === '--capture') {
      if (i + 1 >= argv.length || !argv[i + 1]) {
        console.error('[bridge] --capture requires a file path');
        process.exit(2);
      }
      capturePath = path.resolve(argv[i + 1]);
      i += 1;
    } else if (arg.startsWith('--capture=')) {
      const val = arg.slice('--capture='.length);
      if (!val) {
        console.error('[bridge] --capture= requires a file path');
        process.exit(2);
      }
      capturePath = path.resolve(val);
    } else {
      console.error(`[bridge] unknown argument: ${arg}`);
      process.exit(2);
    }
  }
  return { capturePath };
}

const { capturePath } = parseArgs(process.argv);
let captureStream = null;
if (capturePath) {
  fs.mkdirSync(path.dirname(capturePath), { recursive: true });
  captureStream = fs.createWriteStream(capturePath, { flags: 'w', encoding: 'utf8' });
  captureStream.on('error', (err) => {
    console.error(`[bridge] capture write error: ${err.message}`);
  });
  console.log(`[bridge] capturing NDJSON to ${capturePath}`);
}

function writeCaptureLine(line) {
  if (captureStream && !captureStream.destroyed && captureStream.writable) {
    captureStream.write(line + '\n');
  }
}

function isLoopbackAddress(addr) {
  if (!addr) return false;
  return addr === '127.0.0.1' || addr === '::1' || addr === '::ffff:127.0.0.1';
}

function isCtlAllowed(remoteAddress) {
  if (HTTP_HOST === '127.0.0.1') return true;
  return isLoopbackAddress(remoteAddress);
}

function clampInt(val, min, max) {
  const r = Math.round(val);
  const clamped = r < min ? min : (r > max ? max : r);
  return clamped === 0 ? 0 : clamped;
}

function validateWheelInput(msg) {
  if (!msg || typeof msg !== 'object' || Array.isArray(msg)) {
    return { error: 'wheel message must be a JSON object' };
  }
  for (const key of Object.keys(msg)) {
    if (!WHEEL_ALLOWED_KEYS.has(key)) {
      return { error: `wheel has unknown key: ${key}` };
    }
  }
  if (msg.t !== 'wheel') {
    return { error: 'wheel.t must be "wheel"' };
  }
  if (msg.v !== undefined && msg.v !== 1) {
    return { error: 'wheel.v must be 1' };
  }
  if (typeof msg.wheel_mrad !== 'number' || !Number.isFinite(msg.wheel_mrad)) {
    return { error: 'wheel.wheel_mrad must be a finite number' };
  }
  if (typeof msg.src !== 'string' || !WHEEL_SOURCES.has(msg.src)) {
    return { error: 'wheel.src must be "phone", "mouse", or "replay"' };
  }
  if (msg.eyes_open !== undefined && msg.eyes_open !== null && typeof msg.eyes_open !== 'boolean') {
    return { error: 'wheel.eyes_open must be boolean when present' };
  }
  if (msg.face !== undefined && msg.face !== null && typeof msg.face !== 'boolean') {
    return { error: 'wheel.face must be boolean when present' };
  }

  const normalized = {
    wheel_mrad: clampInt(msg.wheel_mrad, -9000, 9000),
    src: msg.src,
  };
  // Omit eyes_open / face whenever camera is inactive (never default false)
  if (typeof msg.eyes_open === 'boolean') {
    normalized.eyes_open = msg.eyes_open;
  }
  if (typeof msg.face === 'boolean') {
    normalized.face = msg.face;
  }
  return { value: normalized };
}

function validateCtlInput(msg) {
  if (!msg || typeof msg !== 'object' || Array.isArray(msg)) {
    return { error: 'ctl message must be a JSON object' };
  }
  for (const key of Object.keys(msg)) {
    if (!CTL_ALLOWED_KEYS.has(key)) {
      return { error: `ctl has unknown key: ${key}` };
    }
  }
  if (msg.t !== 'ctl') {
    return { error: 'ctl.t must be "ctl"' };
  }
  if (msg.v !== undefined && msg.v !== 1) {
    return { error: 'ctl.v must be 1' };
  }
  if (typeof msg.cmd !== 'string' || typeof msg.arg !== 'string') {
    return { error: 'ctl.cmd and ctl.arg must be strings' };
  }
  if (msg.arg.length > 64) {
    return { error: 'ctl.arg exceeds maxLength 64' };
  }

  switch (msg.cmd) {
    case 'scenario':
      if (!CTL_SCENARIO_ARGS.has(msg.arg)) {
        return { error: `invalid scenario arg: ${msg.arg}` };
      }
      break;
    case 'chaos':
      if (!CTL_CHAOS_ARGS.has(msg.arg)) {
        return { error: `invalid chaos arg: ${msg.arg}` };
      }
      break;
    case 'driver':
      if (!CTL_DRIVER_RE.test(msg.arg)) {
        return { error: `invalid driver arg: ${msg.arg}` };
      }
      break;
    case 'record':
      if (!CTL_RECORD_RE.test(msg.arg)) {
        return { error: `invalid record arg: ${msg.arg}` };
      }
      break;
    default:
      return { error: `invalid ctl.cmd: ${msg.cmd}` };
  }

  return {
    value: {
      t: 'ctl',
      v: 1,
      cmd: msg.cmd,
      arg: msg.arg,
    },
  };
}

// Bridge state
let shuttingDown = false;
let wheelSock = null;
let wheelConnected = false;
let wheelReconnectTimer = null;
let wheelConnectFailedLogged = false;

let telSock = null;
let telConnected = false;
let telReconnectTimer = null;
let telConnectFailedLogged = false;
let lastHelloLine = null;
let lastProcLine = null;

// Wheel sequencing & 60 Hz coalescing rate limiter
let wheelSeq = 0;
let lastWheelSentNs = 0n;
let pendingWheel = null;
let wheelFlushTimer = null;

const wsClients = new Set();

function sendStatusToClient(ws) {
  if (ws.readyState !== WebSocket.OPEN) return;
  const payload = JSON.stringify({
    t: 'bridge_status',
    v: 1,
    connected: wheelConnected && telConnected,
    wheel_connected: wheelConnected,
    telemetry_connected: telConnected,
    ctl_allowed: Boolean(ws._ctlAllowed),
  });
  ws.send(payload);
}

function broadcastBridgeStatus() {
  for (const ws of wsClients) {
    sendStatusToClient(ws);
  }
}

function sendErrorToClient(ws, message) {
  if (ws.readyState !== WebSocket.OPEN) return;
  ws.send(JSON.stringify({ t: 'bridge_error', v: 1, error: message }));
}

function broadcastRawTelemetry(line) {
  for (const ws of wsClients) {
    if (ws.readyState === WebSocket.OPEN && ws.bufferedAmount < 1024 * 1024) {
      ws.send(line);
    }
  }
}

function sendWheelNow(sample) {
  if (!wheelConnected || !wheelSock || wheelSock.destroyed || !wheelSock.writable) {
    return false;
  }
  const nextSeq = Math.round(wheelSeq + 1);
  const nowMs = Math.max(0, Math.round(Date.now()));
  const out = {
    t: 'wheel',
    v: 1,
    seq: nextSeq,
    t_host_ms: nowMs,
    wheel_mrad: sample.wheel_mrad,
    src: sample.src,
  };
  if (typeof sample.eyes_open === 'boolean') {
    out.eyes_open = sample.eyes_open;
  }
  if (typeof sample.face === 'boolean') {
    out.face = sample.face;
  }

  const line = JSON.stringify(out);
  if (Buffer.byteLength(line, 'utf8') + 1 > MAX_LINE_BYTES) {
    return false;
  }

  wheelSeq = nextSeq;
  lastWheelSentNs = process.hrtime.bigint();
  wheelSock.write(line + '\n');
  writeCaptureLine(line);
  return true;
}

function clearPendingWheel() {
  pendingWheel = null;
  if (wheelFlushTimer) {
    clearTimeout(wheelFlushTimer);
    wheelFlushTimer = null;
  }
}

function queueWheelSample(sample) {
  if (!wheelConnected || !wheelSock || wheelSock.destroyed || !wheelSock.writable) {
    return false;
  }
  const nowNs = process.hrtime.bigint();
  const elapsedNs = lastWheelSentNs === 0n ? MIN_WHEEL_INTERVAL_NS : (nowNs - lastWheelSentNs);

  if (elapsedNs >= MIN_WHEEL_INTERVAL_NS) {
    clearPendingWheel();
    return sendWheelNow(sample);
  }

  pendingWheel = sample;
  if (!wheelFlushTimer) {
    const remainingNs = MIN_WHEEL_INTERVAL_NS - elapsedNs;
    const waitMs = Math.max(1, Math.ceil(Number(remainingNs) / 1e6));
    wheelFlushTimer = setTimeout(flushPendingWheel, waitMs);
  }
  return true;
}

function flushPendingWheel() {
  wheelFlushTimer = null;
  if (!pendingWheel || !wheelConnected) {
    pendingWheel = null;
    return;
  }
  const nowNs = process.hrtime.bigint();
  const elapsedNs = nowNs - lastWheelSentNs;
  if (elapsedNs < MIN_WHEEL_INTERVAL_NS) {
    const remainingNs = MIN_WHEEL_INTERVAL_NS - elapsedNs;
    const waitMs = Math.max(1, Math.ceil(Number(remainingNs) / 1e6));
    wheelFlushTimer = setTimeout(flushPendingWheel, waitMs);
    return;
  }
  const sample = pendingWheel;
  pendingWheel = null;
  sendWheelNow(sample);
}

function sendCtlNow(ctlObj) {
  if (!telConnected || !telSock || telSock.destroyed || !telSock.writable) {
    return false;
  }
  const line = JSON.stringify(ctlObj);
  if (Buffer.byteLength(line, 'utf8') + 1 > MAX_LINE_BYTES) {
    return false;
  }
  telSock.write(line + '\n');
  writeCaptureLine(line);
  return true;
}

function handleTelemetryLine(line) {
  writeCaptureLine(line);
  // Cache latest hello / proc lines verbatim so late-joining browsers see them
  if (line.indexOf('"hello"') !== -1) {
    try {
      const parsed = JSON.parse(line);
      if (parsed && parsed.t === 'hello') lastHelloLine = line;
    } catch (_) {
      // Forward raw line unchanged regardless
    }
  } else if (line.indexOf('"proc"') !== -1) {
    try {
      const parsed = JSON.parse(line);
      if (parsed && parsed.t === 'proc') lastProcLine = line;
    } catch (_) {
      // Forward raw line unchanged regardless
    }
  }
  broadcastRawTelemetry(line);
}

function scheduleWheelReconnect() {
  if (shuttingDown || wheelReconnectTimer) return;
  wheelReconnectTimer = setTimeout(() => {
    wheelReconnectTimer = null;
    connectWheel();
  }, RECONNECT_MS);
}

function connectWheel() {
  if (shuttingDown || wheelSock) return;
  const sock = net.createConnection({ host: TCP_HOST, port: WHEEL_PORT });
  wheelSock = sock;
  sock.setNoDelay(true);

  sock.on('connect', () => {
    wheelConnected = true;
    wheelConnectFailedLogged = false;
    console.log(`[bridge] connected TCP ${TCP_HOST}:${WHEEL_PORT} (wheel)`);
    broadcastBridgeStatus();
  });

  // Port 7001 is write-only; drain any unexpected bytes
  sock.on('data', () => {});

  sock.on('error', (err) => {
    if (!wheelConnectFailedLogged) {
      console.error(`[bridge] TCP ${TCP_HOST}:${WHEEL_PORT} error: ${err.code || err.message} (retrying every 1s)`);
      wheelConnectFailedLogged = true;
    }
  });

  sock.on('close', () => {
    const wasConnected = wheelConnected;
    wheelConnected = false;
    if (wheelSock === sock) wheelSock = null;
    clearPendingWheel();
    if (wasConnected) {
      console.log(`[bridge] disconnected TCP ${TCP_HOST}:${WHEEL_PORT} (wheel)`);
      broadcastBridgeStatus();
    }
    scheduleWheelReconnect();
  });
}

function scheduleTelReconnect() {
  if (shuttingDown || telReconnectTimer) return;
  telReconnectTimer = setTimeout(() => {
    telReconnectTimer = null;
    connectTelemetry();
  }, RECONNECT_MS);
}

function connectTelemetry() {
  if (shuttingDown || telSock) return;
  const sock = net.createConnection({ host: TCP_HOST, port: TEL_PORT });
  telSock = sock;
  sock.setNoDelay(true);

  const decoder = new StringDecoder('utf8');
  let rxBuf = '';

  sock.on('connect', () => {
    telConnected = true;
    telConnectFailedLogged = false;
    lastHelloLine = null;
    lastProcLine = null;
    rxBuf = '';
    console.log(`[bridge] connected TCP ${TCP_HOST}:${TEL_PORT} (telemetry/ctl)`);
    broadcastBridgeStatus();
  });

  sock.on('data', (chunk) => {
    rxBuf += decoder.write(chunk);
    let nl;
    while ((nl = rxBuf.indexOf('\n')) !== -1) {
      let line = rxBuf.slice(0, nl);
      rxBuf = rxBuf.slice(nl + 1);
      if (line.endsWith('\r')) line = line.slice(0, -1);
      if (line.length > 0) {
        handleTelemetryLine(line);
      }
    }
    if (rxBuf.length > 65536) {
      rxBuf = '';
    }
  });

  sock.on('error', (err) => {
    if (!telConnectFailedLogged) {
      console.error(`[bridge] TCP ${TCP_HOST}:${TEL_PORT} error: ${err.code || err.message} (retrying every 1s)`);
      telConnectFailedLogged = true;
    }
  });

  sock.on('close', () => {
    const rem = (rxBuf + decoder.end()).replace(/\r$/, '');
    if (rem.length > 0 && telConnected) {
      handleTelemetryLine(rem);
    }
    rxBuf = '';
    const wasConnected = telConnected;
    telConnected = false;
    lastHelloLine = null;
    lastProcLine = null;
    if (telSock === sock) telSock = null;
    if (wasConnected) {
      console.log(`[bridge] disconnected TCP ${TCP_HOST}:${TEL_PORT} (telemetry/ctl)`);
      broadcastBridgeStatus();
    }
    scheduleTelReconnect();
  });
}

// Static HTTP server for host/web/
function resolveWebPath(rawUrl) {
  let pathname;
  try {
    const parsed = new URL(rawUrl, 'http://localhost');
    pathname = decodeURIComponent(parsed.pathname);
  } catch (_) {
    return { status: 400 };
  }

  if (pathname === '/') pathname = '/index.html';
  else if (pathname === '/debug' || pathname === '/debug/') pathname = '/debug.html';
  else if (pathname === '/phone' || pathname === '/phone/') pathname = '/phone.html';

  const rel = pathname.replace(/^\/+/, '');
  const fullPath = path.resolve(WEB_ROOT, rel);
  if (fullPath !== WEB_ROOT && !fullPath.startsWith(WEB_ROOT + path.sep)) {
    return { status: 403 };
  }
  return { status: 200, fullPath };
}

const server = http.createServer((req, res) => {
  if (req.method !== 'GET' && req.method !== 'HEAD') {
    res.writeHead(405, { 'Content-Type': 'text/plain; charset=utf-8' });
    res.end('Method Not Allowed');
    return;
  }

  const resolved = resolveWebPath(req.url || '/');
  if (resolved.status !== 200) {
    res.writeHead(resolved.status, { 'Content-Type': 'text/plain; charset=utf-8' });
    res.end(resolved.status === 400 ? 'Bad Request' : 'Forbidden');
    return;
  }

  fs.stat(resolved.fullPath, (err, stat) => {
    if (err || !stat.isFile()) {
      res.writeHead(404, { 'Content-Type': 'text/plain; charset=utf-8' });
      res.end('Not Found');
      return;
    }

    const ext = path.extname(resolved.fullPath).toLowerCase();
    const contentType = MIME_TYPES[ext] || 'application/octet-stream';
    res.writeHead(200, {
      'Content-Type': contentType,
      'Content-Length': stat.size,
      'Cache-Control': 'no-cache',
    });

    if (req.method === 'HEAD') {
      res.end();
      return;
    }

    const stream = fs.createReadStream(resolved.fullPath);
    stream.on('error', () => {
      if (!res.headersSent) {
        res.writeHead(500, { 'Content-Type': 'text/plain; charset=utf-8' });
      }
      res.end();
    });
    stream.pipe(res);
  });
});

// WebSocket hub on /ws
const wss = new WebSocketServer({ noServer: true, maxPayload: 16 * 1024 });

server.on('upgrade', (req, socket, head) => {
  let pathname = '';
  try {
    pathname = new URL(req.url || '/', 'http://localhost').pathname;
  } catch (_) {
    socket.write('HTTP/1.1 400 Bad Request\r\n\r\n');
    socket.destroy();
    return;
  }
  if (pathname !== '/ws') {
    socket.write('HTTP/1.1 404 Not Found\r\n\r\n');
    socket.destroy();
    return;
  }
  wss.handleUpgrade(req, socket, head, (ws) => {
    wss.emit('connection', ws, req);
  });
});

wss.on('connection', (ws, req) => {
  const remoteAddress = req.socket.remoteAddress || '';
  ws._remoteAddress = remoteAddress;
  ws._ctlAllowed = isCtlAllowed(remoteAddress);
  wsClients.add(ws);

  sendStatusToClient(ws);
  if (lastHelloLine && ws.readyState === WebSocket.OPEN) {
    ws.send(lastHelloLine);
  }
  if (lastProcLine && ws.readyState === WebSocket.OPEN) {
    ws.send(lastProcLine);
  }

  ws.on('message', (data) => {
    const text = typeof data === 'string' ? data : data.toString('utf8');
    const trimmed = text.trim();
    if (!trimmed) return;

    let msg;
    try {
      msg = JSON.parse(trimmed);
    } catch (_) {
      sendErrorToClient(ws, 'invalid JSON');
      return;
    }

    if (!msg || typeof msg !== 'object' || Array.isArray(msg)) {
      sendErrorToClient(ws, 'message must be a JSON object');
      return;
    }

    if (msg.t === 'wheel') {
      const checked = validateWheelInput(msg);
      if (checked.error) {
        sendErrorToClient(ws, checked.error);
        return;
      }
      if (!queueWheelSample(checked.value)) {
        sendErrorToClient(ws, 'wheel port 7001 disconnected');
      }
    } else if (msg.t === 'ctl') {
      if (!ws._ctlAllowed) {
        console.error(`[bridge] rejected ctl from non-loopback client ${ws._remoteAddress}`);
        sendErrorToClient(ws, 'ctl rejected: only 127.0.0.1 / ::1 clients allowed');
        return;
      }
      const checked = validateCtlInput(msg);
      if (checked.error) {
        sendErrorToClient(ws, checked.error);
        return;
      }
      if (!sendCtlNow(checked.value)) {
        sendErrorToClient(ws, 'telemetry/ctl port 7002 disconnected');
      }
    } else {
      sendErrorToClient(ws, `unsupported outgoing message type: ${String(msg.t)}`);
    }
  });

  ws.on('error', () => {
    wsClients.delete(ws);
  });

  ws.on('close', () => {
    wsClients.delete(ws);
  });
});

server.on('error', (err) => {
  console.error(`[bridge] HTTP server error: ${err.message}`);
  process.exit(1);
});

server.listen(HTTP_PORT, HTTP_HOST, () => {
  console.log(`[bridge] HTTP + WS (/ws) listening on http://${HTTP_HOST}:${HTTP_PORT} (serving ${WEB_ROOT})`);
  if (HTTP_HOST !== '127.0.0.1') {
    console.log('[bridge] security: ctl restricted to 127.0.0.1 / ::1 clients');
  }
  connectWheel();
  connectTelemetry();
});

function shutdown() {
  if (shuttingDown) return;
  shuttingDown = true;
  clearPendingWheel();
  if (wheelReconnectTimer) clearTimeout(wheelReconnectTimer);
  if (telReconnectTimer) clearTimeout(telReconnectTimer);
  if (wheelSock) wheelSock.destroy();
  if (telSock) telSock.destroy();
  for (const ws of wsClients) {
    try { ws.close(); } catch (_) {}
  }
  wss.close(() => {});
  server.close(() => {
    if (captureStream) {
      captureStream.end(() => process.exit(0));
    } else {
      process.exit(0);
    }
  });
  setTimeout(() => process.exit(0), 500).unref();
}

process.on('SIGINT', shutdown);
process.on('SIGTERM', shutdown);
