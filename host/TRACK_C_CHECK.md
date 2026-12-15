# Track C check: drivable cockpit + clean recordings (Dec 15, final pass)

All runs on the host (Fedora, x86_64), host sim on **127.0.0.1:17001/17002** because QEMU owns 7001/7002;
bridge `MW_WHEEL_PORT=17001 MW_TELEM_PORT=17002 node host/bridge/server.js` on http://127.0.0.1:8080.
Every scripted drive here is **SYNTHETIC** (a script sends the wheel lines, no human): pipeline checks only,
never go/no-go evidence.

| Step | Command | Result | Evidence |
|---|---|---|---|
| A1 scenario reset holds | `python3 scripts/check_reset_hold.py` | **PASS**: world at tick 1134 before reset; after `ctl scenario curve` and 1.5 s with no wheel: 89 state lines, all tick 0, 0 events; one wheel sample starts it; 0 "dropped a line" | `evidence/phase5/a1_reset_hold_check.txt` |
| host tests | `make host-test` | **EXIT 0**: core 15,257 / plant 47,461 / ndjson 62 / sim 142,139 / phase3 41 / test_verify 29 checks (12,338 single-bit tampers rejected) / nn 42 / surgical 45 / F1 17 / F2 28, 0 failed | `evidence/phase5/a6_host_test.log` |
| cockpit selftest | `node scripts/cockpit_selftest.mjs` (bridge + sim on 17001/17002) | **ALL 8 CHECKS PASS**; +10,183 ms sim over 10 s; recording 73,728 B written then deleted; sim stderr 0 "dropped a line" | `evidence/phase5/a6_cockpit_selftest.txt`, `evidence/phase5/a6_selftest_sim.err` |
| rec.sh drive (SYNTHETIC) | `scripts/rec.sh a6synthetic volunteer_protocol` + `node scripts/cockpit_selftest.mjs --drive-only --seconds 20` | recording 150,745 B; world held until the first wheel; 20,206 steps; 0 "dropped a line" | `evidence/phase5/a6_rec_sh.txt`, `evidence/phase5/a6_rec_drive.txt` |
| replay check | `python3 scripts/gonogo.py --self-test recordings/a6synthetic_*.jsonl` | **replay bit-identical: True (1,546 lines)**; labelled SYNTHETIC (src `replay`); verdict NO-GO, as expected for 20 s of sine with no probe; recording + .pub then deleted | `evidence/phase5/a6_gonogo_replay.txt` |
| gonogo self-test | `mw_hostsim --scenario volunteer_protocol --synthetic-alert --fast --duration 300 --seed 11 --record a6alert ...` then `python3 scripts/gonogo.py --self-test recordings/a6alert_*.jsonl` | **SELF-TEST PASS**: replay bit-identical True (6,030 lines); 16 manoeuvre windows, min score 1000 pm; probes 10, passed 10, 0 interventions; answer start median 770 ms, slowest 5 % 1,070 ms (SYNTHETIC alert model); recording deleted | `evidence/phase5/a6_gonogo_selftest.txt`, `evidence/phase5/a6_alert_sim.err` |
| A5 QNX replay | headless Chromium (SwiftShader) on `?fixture=fixtures/qnx_freeze.ndjson&director=1&seek=30000` and `&split=1` | header `MINDWIRE · QNX 8.0.0` from the hello line, banner "Replay of a recorded live QNX 8.0 run (QEMU)", RESCUE / RMF_HOLD at 30.2 s; split view: crashed twin left, MINDWIRE right; static server log: 0 requests for `/ws` | `evidence/phase5/a5_qnx_fixture_director.png`, `evidence/phase5/a5_qnx_fixture_split.png` |

"dropped a line" across all sim logs and `/tmp/bridge.log` in this pass: **0**.

## What changed

- **A1** `host/sim/mw_hostsim.c` `apply_ctl()`: `ctl scenario` sets `G.started = 0` (unless `--synthetic-alert`), so
  the new world holds at tick 0 until the first wheel sample, exactly as at start-up. Replay of a recording that
  contains a reset stays bit-identical (the held world does not advance `rec_step`). Log lines name the real ports.
- **A2** `host/web/input.js`: linear map, `MAX_MRAD 150`, deadzone 0.01, tau 40 ms, rate limit 2000 mrad/s. Over any
  HUD control (`button, input, select, textarea, a, label, [role=tab]`) or the CTL drawer the wheel HOLDS its last
  value and the 60 Hz loop keeps sending it; it never jumps to the cursor. `hud.js` bar and marker full scale 150.
- **A3** `host/web/index.html` `resetCockpit()` on every `hello`: HUD telemetry, phase, pulse, captions, record
  helper, input filter. Large **NEW TEST** button (bottom right, every phase): `ctl scenario <current>` + filter to 0.
- **A4** `scripts/rec.sh NAME SCENARIO` (`--help` states the go/no-go needs).
- **A5** `?fixture=<relative .ndjson path>`; `host/web/fixtures/qnx_freeze.ndjson` = byte copy of
  `evidence/phase3_20261215_023917_secpol_telemetry.ndjson` (fix-pass freeze run, live QNX 8.0.0 on QEMU, policy
  pushed; 3,466,894 B; 1 world, 48.1 s, highway_truck). Fixture mode never opens a WebSocket.
- `scripts/gonogo.py`: a wheel line whose `src` is not `mouse`/`phone` marks the recording SYNTHETIC.

## Human go/no-go

`scripts/rec.sh drive1 volunteer_protocol`, drive >= 3 min (5 min safer), Ctrl+C, then
`python3 scripts/gonogo.py recordings/drive1_<timestamp>.jsonl`. Result: **pending**.
