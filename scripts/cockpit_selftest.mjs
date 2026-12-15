#!/usr/bin/env node
// Cockpit self-test against the RUNNING bridge (host/bridge/server.js) and sim.
// Connects to /ws the way host/web/index.html does, sends `record start:selftest`,
// 10 s of 60 Hz wheel lines (src "replay", gentle integer sine), then `record stop`.
// Checks hello + state lines, sim time advancing, and a new recordings/selftest_*.jsonl
// (size > 0); then deletes that recording and its .pub.
//
//   node scripts/cockpit_selftest.mjs [--url ws://127.0.0.1:8080/ws] [--rec-dir DIR]
//   node scripts/cockpit_selftest.mjs --drive-only [--seconds N]   (SYNTHETIC driver for a recording
//        that scripts/rec.sh opened: no record start/stop, no file checks, N s of the same sine)
//
// Defaults: url from MW_HTTP_HOST / MW_HTTP_PORT (as the bridge), rec-dir <repo>/recordings
// (mw_hostsim writes recordings/ relative to its own working directory).
// Run it with no browser tab steering: its wheel lines drive the car for 10 s.
import { createRequire } from 'node:module';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const REPO = path.resolve(HERE, '..');
const require = createRequire(path.join(REPO, 'host', 'bridge', 'package.json'));
const WebSocket = require('ws');

const WHEEL_HZ = 60;
const DRIVE_ONLY = process.argv.includes('--drive-only');
const WHEEL_S = Math.max(1, parseInt(process.argv[process.argv.indexOf('--seconds') + 1], 10) || 10);
const SINE_AMP_MRAD = 30;
const SINE_PERIOD_S = 4;
const REC_NAME = 'selftest';

function argVal(name) {
  const i = process.argv.indexOf(name);
  return i > 0 && i + 1 < process.argv.length ? process.argv[i + 1] : null;
}
const host = process.env.MW_HTTP_HOST || '127.0.0.1';
const port = parseInt(process.env.MW_HTTP_PORT || '8080', 10) || 8080;
const url = argVal('--url') || `ws://${host}:${port}/ws`;
const recDir = path.resolve(argVal('--rec-dir') || path.join(REPO, 'recordings'));

const results = [];
function check(name, ok, detail = '') {
  results.push(ok);
  console.log(`${ok ? 'PASS' : 'FAIL'}  ${name}${detail ? `  (${detail})` : ''}`);
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
async function waitFor(pred, ms) {
  const end = Date.now() + ms;
  while (Date.now() < end) {
    if (pred()) return true;
    await sleep(20);
  }
  return pred();
}
function selftestFiles() {
  try {
    return new Set(fs.readdirSync(recDir).filter((f) => f.startsWith(`${REC_NAME}_`) && f.endsWith('.jsonl')));
  } catch {
    return new Set();
  }
}

const seen = { status: null, hello: 0, state: 0, firstSimMs: null, lastSimMs: null, errors: [] };
let wheelPhase = false;

console.log(`cockpit self-test: ${url}  recordings: ${recDir}`);
const ws = new WebSocket(url);
ws.on('message', (data) => {
  let msg;
  try {
    msg = JSON.parse(String(data));
  } catch {
    return;
  }
  if (msg.t === 'bridge_status') seen.status = msg;
  else if (msg.t === 'hello') seen.hello += 1;
  else if (msg.t === 'bridge_error') seen.errors.push(msg.error);
  else if (msg.t === 'state') {
    seen.state += 1;
    if (wheelPhase && typeof msg.sim_ms === 'number') {
      if (seen.firstSimMs === null) seen.firstSimMs = msg.sim_ms;
      seen.lastSimMs = msg.sim_ms;
    }
  }
});
ws.on('error', () => {});

function send(obj) {
  if (ws.readyState === WebSocket.OPEN) ws.send(JSON.stringify(obj));
}
function ctl(cmd, arg) {
  send({ t: 'ctl', v: 1, cmd, arg });
}

async function main() {
  const opened = await waitFor(() => ws.readyState === WebSocket.OPEN || ws.readyState === WebSocket.CLOSED, 5000);
  check('ws /ws connects', opened && ws.readyState === WebSocket.OPEN);
  if (ws.readyState !== WebSocket.OPEN) return;

  const ready = await waitFor(
    () => seen.status && seen.status.wheel_connected && seen.status.telemetry_connected && seen.status.ctl_allowed,
    5000,
  );
  check(
    'bridge connected to sim (wheel + telemetry) and ctl allowed',
    ready,
    seen.status ? `wheel=${seen.status.wheel_connected} telemetry=${seen.status.telemetry_connected} ctl=${seen.status.ctl_allowed}` : 'no bridge_status',
  );
  if (!ready) return;

  await waitFor(() => seen.hello > 0 && seen.state > 0, 3000);
  check('hello line arrives', seen.hello > 0);
  check('state lines arrive', seen.state > 0, `${seen.state} so far`);

  if (DRIVE_ONLY) {
    await driveWheel();
    const adv = seen.firstSimMs !== null && seen.lastSimMs !== null ? seen.lastSimMs - seen.firstSimMs : null;
    check('sim time advances while wheel lines flow', adv !== null && adv > 1000, adv === null ? 'no state' : `+${adv} ms sim over ${WHEEL_S} s`);
    check('no bridge_error replies', seen.errors.length === 0, seen.errors.slice(0, 3).join(' | '));
    return;
  }
  const before = selftestFiles();
  ctl('record', `start:${REC_NAME}`);
  let ours = null;
  await waitFor(() => {
    ours = [...selftestFiles()].find((f) => !before.has(f)) || null;
    return ours !== null;
  }, 2000);
  check('recording starts (new selftest_*.jsonl)', ours !== null, ours || `none in ${recDir}`);
  if (!ours) {
    // Do not send `record stop`: it would close a recording that is not ours (start is ignored while one is open).
    console.log('      not sending wheel lines or `record stop`: another recording may be open, or the sim runs from another directory (--rec-dir)');
    return;
  }

  await driveWheel();
  ctl('record', 'stop');
  await afterDrive(ours);
}

async function driveWheel() {
  wheelPhase = true;
  const t0 = Date.now();
  const n = WHEEL_HZ * WHEEL_S;
  for (let seq = 1; seq <= n; seq += 1) {
    const t = (seq - 1) / WHEEL_HZ;
    const mrad = Math.round(SINE_AMP_MRAD * Math.sin((2 * Math.PI * t) / SINE_PERIOD_S));
    send({ t: 'wheel', v: 1, seq, t_host_ms: Date.now(), wheel_mrad: mrad === 0 ? 0 : mrad, src: 'replay' });
    const due = t0 + (seq * 1000) / WHEEL_HZ;
    await sleep(Math.max(1, due - Date.now()));
  }
  await sleep(200);
  wheelPhase = false;
}

async function afterDrive(ours) {

  const adv = seen.firstSimMs !== null && seen.lastSimMs !== null ? seen.lastSimMs - seen.firstSimMs : null;
  check('sim time advances while wheel lines flow', adv !== null && adv > 1000, adv === null ? 'no state during wheel phase' : `+${adv} ms sim over ${WHEEL_S} s`);
  check('no bridge_error replies', seen.errors.length === 0, seen.errors.slice(0, 3).join(' | '));

  const recPath = path.join(recDir, ours);
  let size = 0;
  await waitFor(() => {
    try {
      size = fs.statSync(recPath).size;
    } catch {
      size = 0;
    }
    return size > 0;
  }, 2000);
  check('recording saved with size > 0', size > 0, `${ours} ${size} B`);

  const pubPath = recPath.replace(/\.jsonl$/, '.pub');
  for (const f of [recPath, pubPath]) {
    try {
      fs.unlinkSync(f);
      console.log(`      deleted ${path.relative(REPO, f)}`);
    } catch (err) {
      console.log(`      could not delete ${path.relative(REPO, f)}: ${err.code || err.message}`);
    }
  }
}

main()
  .catch((err) => check('self-test ran', false, err.message))
  .finally(() => {
    try {
      ws.close();
    } catch {
      /* closing */
    }
    const failed = results.filter((ok) => !ok).length;
    console.log(failed === 0 ? `\nALL ${results.length} CHECKS PASS` : `\n${failed} of ${results.length} CHECKS FAIL`);
    console.log('Reminder: look at the mw_hostsim stderr for "dropped a line" during this run.');
    process.exitCode = failed === 0 ? 0 : 1;
  });
