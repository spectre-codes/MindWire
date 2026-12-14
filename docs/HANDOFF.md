# MINDWIRE master handoff (after Phase 2, Dec 11 2026)

Three tracks, strict ownership. Read `../../For QNX/MINDWIRE_Locked_Flagship_Brief.md` (what and why),
`docs/ARCHITECTURE.md` (how), `docs/telemetry_v1.schema.json` (host link), `docs/PHASE2_NOTES.md` (decisions).
Contracts in `include/` are frozen at wire v1: any layout change bumps `MW_WIRE_VERSION`.

Build state: `make host-test` passes (contracts, core, plant, ndjson/sha512, whole-system), `make qnx`
builds for x86_64 and aarch64le. Gate 0 passed on QNX 8.0.0 (`evidence/gate0_20261211_180653.txt`).

---

## Section A: Antigravity, Track C ONLY (`host/bridge/`, `host/web/`)

### A.1 Scope and DO-NOT-TOUCH
You may create and edit files only under `host/bridge/` and `host/web/` (vendor bundles go in `host/web/vendor/`).
Do not modify, move, reformat or "fix" anything in:
`include/`, `core/`, `lib/`, `host/sim/`, `qnx/`, `proofs/`, `fuzz/`, `tests/`, `third_party/`, `scripts/`
(including `scripts/gonogo.py` and `scripts/check_telemetry.py`), `docs/telemetry_v1.schema.json`, `Makefile`,
`evidence/`, `recordings/`. If something there looks wrong, write it in `host/TRACK_C_ISSUES.md` and stop.

### A.2 Wire rules (non-negotiable)
- **Framing:** one JSON object per line, UTF-8, terminated by `\n`, at most 4096 bytes. TCP to
  `127.0.0.1:7001` (wheel lines only, nothing ever comes back) and `127.0.0.1:7002` (receive `hello`, `state`,
  `event`, `timing`, `evidence`, later `proc`; send `ctl` lines). QEMU and `mw_hostsim` use the same ports,
  so the bridge must not know which one it talks to. Reconnect every 1 s if a port is closed.
- **Integers only.** Every number you send is an integer (`Math.round`, never a float, never `null`).
  A line with a float, an unknown key, a missing required key or an out-of-range value is dropped by the
  receiver (`mw_hostsim` prints `dropped a line` on stderr). Match `docs/telemetry_v1.schema.json` exactly.
- **Sign convention (ISO 8855):** `wheel_mrad > 0` steers LEFT. Lateral position `d_mm > 0` is LEFT of
  lane 0's centre; lane 0 is the rightmost travel lane; the shoulder is right of lane 0 (`d < -lane_width/2`).
  Heading and yaw are + counter-clockwise (left). Phone: tilting the top of the phone left = positive.
  Mouse (pointer lock): moving right = negative. Test it: steer left, the car's `d_mm` must grow.
- **wheel line:** `{"t":"wheel","v":1,"seq":N,"t_host_ms":MS,"wheel_mrad":W,"src":"phone"|"mouse"|"replay"}`
  plus optional `"eyes_open":bool,"face":bool`. `seq` increments by 1 per line. `t_host_ms` is any
  non-negative integer clock in ms (epoch ms is fine). Clamp `wheel_mrad` to -9000..9000 before sending.
  Send 30-60 Hz; a gap over 200 ms counts as lost input and starts the warning sequence (by design).
- **Camera flags:** send `eyes_open`/`face` only when the MediaPipe check is running. Omit both keys when
  there is no camera; the target then treats today's eye check as passing (the eyes-open scenario).
  Never send `false` as a default.
- **Never the keyboard** as a steering source. Space may re-centre the mouse wheel; nothing else.
- **ctl line:** `{"t":"ctl","v":1,"cmd":C,"arg":A}` with exactly the enums/patterns in the schema
  (`scenario`, `chaos`, `driver`, `record` with `start:NAME`/`stop`).

### A.3 Display rules
- Forward every QNX-to-host line to browsers unchanged (no renaming, no re-encoding of numbers).
- `state.input.synthetic == true` means a scripted pattern drives the wheel: show a permanent
  **SYNTHETIC** badge on the cockpit while it is true (the brief requires it).
- `mw.authority` is one of DRIVER / RESCUE / FALLBACK; show it as the authority bar.
- `mw.cue` LEFT/RIGHT is the "ease left/right" light; `hmi` contains `chime`, `voice_checkin`,
  `takeover_banner`, `handback_banner`. Play the chime on the rising edge only.
- `mw.lc_countdown_ms` is the 5-second R79 countdown (RMF_HOLD only). `mw.rear_decel_req_mm_s2 = 2147483647`
  means "a vehicle is alongside / lane change impossible": draw it as BLOCKED, not as a number.
- `twin` is the red car; `twin_checks` are its EYES / HANDS / ACTIVE ticks. Both cars share `road` and
  `targets` (the twin is a ghost: it can hit targets, never the cyan car).
- `timing` lines from `mw_hostsim` are Linux host numbers; label them "host sim" (hello `uname` ends with
  `(MINDWIRE host sim, not QNX)`). Only QEMU numbers may be called QNX timing.
- Events arrive as `event` + `evidence` pairs (same `evidence_index`). In Phase 2 `sig` is all zeros (unsigned);
  do not show a "verified" tick until Track A ships Ed25519 (Phase 4).
- Offline: Three.js, MediaPipe wasm and models are bundled in `host/web/vendor/`; no CDN, no network fetch.
  The `/phone` page is served on `127.0.0.1:8080` and reached through `adb reverse tcp:8080 tcp:8080`.

### A.4 Verification before you claim done (paste the outputs into `host/TRACK_C_CHECK.md`)
```sh
make hostsim                                     # builds build/host/mw_hostsim (do not edit it)
build/host/mw_hostsim --scenario highway_truck --record trackc_check
# start your bridge + cockpit; drive 2 minutes with the mouse, then with the phone
# 1) mw_hostsim's stderr shows "client on 7001", "client on 7002" and ZERO "dropped a line"
# 2) steer left: ego d_mm increases; steer right: it decreases
# 3) send {"t":"ctl","v":1,"cmd":"driver","arg":"freeze"} from the UI: SYNTHETIC badge, cue light,
#    two questions, hazards, 5 s countdown, BLOCKED while the truck is alongside, lane changes, shoulder stop
# 4) send {"t":"ctl","v":1,"cmd":"record","arg":"stop"}; then:
python3 scripts/gonogo.py recordings/trackc_check_*.jsonl          # must load and replay bit-identical
# 5) save 2,000 lines your bridge forwarded (both directions) and validate them:
python3 -m venv /tmp/mwvenv && /tmp/mwvenv/bin/pip install jsonschema
/tmp/mwvenv/bin/python scripts/check_telemetry.py host/bridge_capture.ndjson   # errors 0
```
Kill test: stop `mw_hostsim` while the cockpit is open; the bridge must keep serving the page, show
"disconnected", and reconnect by itself when `mw_hostsim` restarts.

---

## Section B: Claude Opus Pro, Track A ONLY (all safety-relevant and complex work)

### B.1 Inventory (all build with -Werror; `-Wpadded` on everything except tests and the runner)
| File | What | Verified by |
|---|---|---|
| `include/*.h` | Phase 1 frozen contracts, wire v1 | `test_contracts` host + QNX target (Gate 0) |
| `core/mw_core.c` | pure integer core: phases, question, ASK2 check-in, R79 rescue, AI trust ring, fallback, AEB, validators | `tests/test_core.c`: 15,257 checks + 3M-tick random P1-P3, P5-P8 run; UBSan trap; `-Wconversion` clean; `-fanalyzer` clean; `-mgeneral-regs-only` (no FP); qcc x86_64 + aarch64le |
| `lib/mw_plant.[ch]` | plant for plantd: 2 lanes + 3 m shoulder, crown -0.06 m/s^2 + OU gusts, IDM traffic, truck in blind spot, twin + EDSS | `tests/test_plant.c` incl. truck loop: twin hits truck 18.9 s, MINDWIRE to shoulder, no crash |
| `lib/mw_arbiter.[ch]` | arbiterd glue: core in/out, actuator cmd, AEB edge event, evidence values (ARCH section 9) | test_plant, test_sim |
| `lib/mw_score.[ch]` | classical advisory score (driver-only shadow path, unanswered drift, lane settle, oscillation; RLS logged) | `tests/test_sim.c` |
| `lib/mw_synth.[ch]` | freeze, automatism, clonic, slow_drift, stuck_throttle; test-only alert model | test_sim |
| `lib/mw_driver.[ch]` | driver_detd logic: sample hold, 40 ms rate, score, probes, 100 Hz proposals | test_sim |
| `lib/mw_planner.[ch]` | classical rescue planner + 3 predictions (rescue_aid v0) | test_sim, test_core |
| `lib/mw_sim.[ch]` | one-process tick of the Phase 3 system + host fault emulation | test_sim, replay identity |
| `lib/mw_ndjson.[ch]` | strict bounded wheel/ctl parser; all output writers (state, event, timing, evidence, hello, **proc**); strict evidence-line reader for mw-verify | `tests/test_ndjson.c`: 5M random lines ending at a PROT_NONE page; proc bytes; evidence round trip + 300k mutations; telemetry passed jsonschema (incl. 17 proc lines) |
| `third_party/monocypher/` | **Monocypher 4.0.3 verbatim** (tarball SHA-256 checked), own build rule | upstream Ed25519 vectors in `test_verify` |
| `lib/mw_sha512.[ch]` | thin Monocypher wrapper: SHA-512, evidence hash chain, **Ed25519 over the 64-byte record hash** | FIPS vectors; 400 digests and 12 replayed evidence hashes identical to the pre-Monocypher build |
| `lib/mw_evverify.[ch]`, `tools/mw-verify/` | offline capture verifier: index continuity, chain linkage, record hash, Ed25519 | `tests/test_verify.c`: 12,338 single-bit tampers, 0 accepted |
| `lib/mw_nn.[ch]` | ABI v1 forward pass (dense, dilated causal conv), `mw_nn_validate`; `#ifdef` hooks in driver/planner, auto-enabled by `include/generated/mw_model_*.h` | `tests/test_nn.c` 42 checks (1e-4 hand references, 30 rejections, `--vectors`); host + both QNX arches |
| `tests/test_surgical_profile.c` | the unmodified core on a tele-operated surgical console profile (unit-mapping adapter) | 45 checks; a reuse demonstration, not a medical claim |
| `host/sim/mw_hostsim.c` | Linux runner, 7001/7002, 60 Hz state, 1 Hz timing, recording, `--replay`, `--fast`; signed evidence (`--key-seed`, `.pub` sidecars) | 180 s session replays bit-identical; replayed telemetry identical incl. signatures |
| `scripts/gonogo.py` | Phase 2 gate; `--self-test` for synthetic | alert self-test PASS; injected freeze -> FAIL (Q1 reason 1, intervention) |
| `scripts/check_telemetry.py` | schema validation of NDJSON captures | needs jsonschema in a venv |
| `qnx/common/`, `qnx/<7 daemons>/` | Phase 3 daemons (see `docs/PHASE3_NOTES.md`) | qcc x86_64 + aarch64le clean; **Step 6 passed live on QNX 8.0.0 QEMU** (`evidence/phase3_20261211_232132.txt`, final code) |
| `qnx/secpol/mindwire_policy.txt` | Step 7 secpol policy (channel MAC, mount points, rescue_aid confined by policy) | **passed live** with the policy pushed (`evidence/phase3_20261211_232437_secpol.txt`) |
| `tests/test_phase3.c` | twin bits, NDJSON byte identity vs mw_hostsim (3,600 lines), lock-free slot/queue/store under contention | 41 checks in `make host-test` |
| `scripts/qnx_phase3_smoke.sh` + `qnx_phase3_drive.py` | Step 6 live smoke over SSH + TCP 7001/7002; `MW_SECPOL=1` = Step 7 | 0 failed checks both ways |

Synthetic results (seeded; NOT go/no-go evidence): alert model 2 x 15 min + 5 min, 68 probes all
passed, 0 score-triggered questions; freeze first question 6.9 s (curve) / 14.2 s (truck, straight);
clonic 3.0 s; stuck throttle 13.1 s; slow drift: no question (check-in + support only, per the brief).

### B.2 Invariants and known gaps (details in `docs/PHASE2_NOTES.md`)
- Core-private constants are `MW_CORE_*` in `core/mw_core.c`; `mw_units.h` untouched. Core re-validates
  proposals every tick; invalid = absent. Wrapper raises AEB (edge of `aeb_active`) and PROP_REJECTED.
- `st->q_started` encodes DONE|Q2|(start+1)<<8|reason after a question; `rmf_t0` = first-warning tick until
  RMF_START. RMF starts only after Q1 fail, Q2 fail, unanswered check-in, and >= 5 s after the first warning.
- Score-triggered questions wait for |v_lat| <= 250 mm/s (max 3 s), v >= 8 m/s, 10 s refractory.
- Support: 0 at score 600, full at 300; edge-only (beyond 700 mm) while a question runs.
- **Automatism gap:** the classical score misses the automatism pattern (test car crashes at 31.6 s;
  reported, not asserted). `mind_net` (Track B) must close it before the video claims it.
- **Evidence crypto (Phase 4A, done):** Monocypher 4.0.3 `crypto_sha512` + `crypto_ed25519_*`; digests
  unchanged; `sig` = Ed25519 over `hash`. NDJSON evidence lines lack `t_ns` (frozen schema): `mw-verify` rebuilds
  it from `tick` (arbiterd: tick ms; mw_hostsim: tick+1 ms). A chain cannot prove the tail was not cut off.
- **For Track C (A.3):** `sig` is now real on both mw_hostsim and QNX. A "verified" tick may be shown only for
  records that `mw-verify` (or the same checks) passed with the public key from the `.pub` sidecar / devctl,
  never with a key taken from the capture itself.
- **Telemetry gap (closed in Phase 3, wire v1 kept):** plantd carries the twin checks in bits 8-10 of
  `twin.status`; telemetryd unpacks and masks them, so the 7002 bytes equal mw_hostsim's (test_phase3).
- **Host tools missing on Fedora 45:** libasan/libubsan runtimes (use `-fsanitize-trap=all`), clang +
  compiler-rt (libFuzzer), cbmc (use `podman run ubuntu:24.04` + `apt install cbmc`), cppcheck.

### B.3 Roadmap reserved for Track A
**Phase 3 status (Dec 11, late evening):** Steps 1-7 done.
- **Step 6 passed live on QNX 8.0.0 (QEMU):** acted freeze, two questions, R79 rescue to the shoulder in 13.1 /
  18.1 / 43.1 s, identical to mw_hostsim in the same world; rescue_kill falls back to the core and respawns;
  cpu_hog keeps 1,000 ticks/s; 7/7 breakout probes denied, including a priority cap of 16 for rescue_aid.
- **Step 7 (secpol) passed live** with the policy pushed (channel MAC by type, `secpol_resmgr_attach`,
  rescue_aid confined by policy); the target was restarted to no policy afterwards.
- Open: the rescue_aid runmask gap; the trusted daemons still use `default_priv`.

Wire v1 and the 7001/7002 NDJSON are unchanged. Evidence, decisions and open questions:
`docs/PHASE3_NOTES.md`.

**Phase 4A status (Dec 12, host + cross-build only; nothing re-run on QEMU):** see `docs/PHASE4_NOTES.md`.
- `make host-test` (9 suites) and `make qnx` (both arches + `mindwire_policy.bin`): 0 warnings.
- Ed25519 signing in arbiterd's evidence thread (urandom seed at start, fail closed, key wiped on SIGTERM;
  public key in `/tmp/mindwire/evidence.pub` + devctl 0x45) and in mw_hostsim; `tools/mw-verify` for host/QNX.
- `proc` lines: supervisord event ring drained by telemetryd (devctl 0x71); `/dev/mindwire/ctl` is now 0660 in
  supervisord and in the policy; ctl_open still admits only root and uid 1004 (probe 6: EACCES / EPERM expected).
- `lib/mw_nn` + mind_net/rescue_net hooks: classical default unchanged; waiting for Track B's generated headers.
- Next live session: Phase 3 smoke with these binaries plus `mw-verify` on the capture and the proc/probe-6 checks.
  **Done live Dec 14 (Phase 5 item 1, `docs/PHASE5_NOTES.md`, `evidence/phase4_live_20261214_214722.txt`):**
  - every Phase 4 check passed with and without the policy: key = log = devctl, mw-verify from genesis, tamper
    FAILs, signed count = capture, proc lines, probe 6 EACCES/EPERM, key wiped
  - defect **F1** (driver_detd/lib; `make repro-drv-stale`): a wheel sample stamped ahead of the stepped tick raised
    DRIVER_STALE + Q1 while the driver steered. 11 events in 9 live worlds. **Fixed in the fix pass (Dec 15,
    `lib/mw_driver.c`), 0 F1 events in 6 live worlds; F2 (core handback) fixed too: `docs/PHASE5_NOTES.md`, "Fix pass".**
  - the target still has the policy pushed until QEMU restarts.

**Phase 3, QNX end-to-end (Dec 12).** Gate: acted freeze -> two questions -> R79 rescue to the shoulder,
live from the phone, on QEMU (launch: `qemu-system-x86_64 -enable-kvm -cpu host -smp 4 -m 1024 -nographic
-drive file=disk-qemu.vmdk,if=ide,index=0 -netdev user,id=n0,hostfwd=tcp:127.0.0.1:2222-:22,hostfwd=tcp:127.0.0.1:7001-:7001,hostfwd=tcp:127.0.0.1:7002-:7002 -device virtio-net-pci,netdev=n0`, root, key SSH).
1. `plantd` (lib/mw_plant, 1 kHz `timer_create`+`SIGEV_PULSE`+`TIMER_PRECISE`, prio 64 CPU0, uid 1003):
   `/dev/mindwire/rack` (arbiterd only, 0600) and `/dev/mindwire/plant` grants. World state via seqlock
   (`mw_shm.h`): `shm_open(SHM_ANON)`, per-client `shm_create_handle(...SHM_CREATE_HANDLE_OPT_NOFD...)` bound
   to the client PID, client `mmap_handle_pid()`; on `io_close_ocb()` `shm_revoke()`; never pair NOFD with
   `shm_open_handle*()`. No actuator command for 10 ms = plant holds lane, brakes 1.5 m/s^2 (already in lib).
2. `arbiterd` (lib/mw_arbiter + core; ctrl 65 CPU0, IPC pool `_NTO_CHF_FIXED_PRIORITY` 20 CPU1, evidence 12,
   uid 1002): `/dev/mindwire/steer` uid checks per devctl, `/dev/mindwire/evidence`; no locks shared with the
   pool (lock-free latest-proposal slots); signed `ClockCycles()` gaps into `mw_status_t`.
3. `driver_detd` (lib/mw_driver + lib/mw_ndjson, TCP 7001, prio 19 CPU2, uid 1001).
4. `rescue_aid` (lib/mw_planner first): runmask CPU3, `SCHED_SPORADIC` 16/10 4 ms per 20 ms, `RLIMIT_CORE=0`,
   `setuid(1000)` FIRST, then `procmgr_ability()` DENY|LOCK for SPAWN, FORK, SETUID, IO, MEM_PHYS, INTERRUPT,
   PRIORITY, PATHSPACE, SCHEDULE (root and non-root domains). 7 breakout probes (`--probe`): open rack for
   write, `setuid(0)`, `posix_spawn()`, `ThreadCtl(_NTO_TCTL_IO)`, raise priority, write `/dev/mindwire/ctl`,
   map another process's handle. Show each only after it fails with the expected errno on the target.
5. `supervisord` (root, 18): spawn, `waitpid()`, respawn rescue_aid (new grant), scenarios and faults
   (the `mw_sim_ctl` semantics are the reference). `telemetryd` (uid 1004, 15): TCP 7002 using
   lib/mw_ndjson writers unchanged, so Track C sees identical bytes. `hogd` (10-14) for `cpu_hog_on`.
6. secpol fast path (2 h timebox): `secpolcompile -o policy.bin policy.txt`, `ln -sPf ... /proc/boot/secpol.bin`,
   `secpol_resmgr_attach()`.

**Phase 4, product (Dec 13).** ~~Monocypher 4 Ed25519 signing in the evidence thread + `tools/mw-verify`
(offline chain check, fails on a 1-bit change)~~ done in 4A; live tamper test on QEMU still open. ~~`lib/mw_nn.c`,
isfinite checks, fuse mind_net with the classical score~~ done in 4A; integrate Track B's real models when
`include/generated/` lands (`test_nn --vectors` on both arches). Volunteers.

**Phase 5, proof and polish (Dec 14).** CBMC harnesses in `proofs/` for P1-P8 (assume tick += 1 per step;
the random property run in test_core is the template); libFuzzer 20M+ on `mw_nj_parse`, both validators and
the replay loader (clang + ASan/UBSan, or the Ubuntu container); cppcheck MISRA C:2012 addon on `core/`;
`tracelogger -w` A/B traces (start tracelogger before pinning threads); 1,000-run fault matrix
(kill/freeze/hog/NaN/imagined gap/breakout, ARCHITECTURE section 8) with reported counts; WASM build of the
core for the "drive it yourself" page; README with claims exactly as in brief section 11.
Before the README freeze: re-read R79 5.1.6.3.5 and 5.1.6.3.6 from the saved R079r5e.pdf.

---

## Section C: Track B, Google Colab GPU (`ml/` -> `include/generated/`)

Write only `ml/` and generated headers `include/generated/mw_model_<name>.h`. Never edit
`include/mw_weights_abi.h` (it is the contract; changes go through Track A).

### C.1 ABI (`include/mw_weights_abi.h`, ABI v1, magic `MWNN`)
- Header `mw_nn_model_t` (312 bytes, `train_id` at offset 48 = first 8 bytes of SHA-512 of the training
  config + data list) plus one `static const float` pool: input mean[in_features], input std[in_features]
  (never 0), then per layer weights row-major `[out][in][kernel]` and biases. Layers: `MW_NN_DENSE` or
  `MW_NN_CONV1D_CAUSAL` (dilated, causal), activations linear / relu / tanh, at most 8 layers.
- **mind_net:** 64 steps at 20 Hz (3.2 s, oldest first) x 6 raw features: `hw_mrad`, `hw_rate_mrad_s`,
  `lane_err_mm` (offset from the current lane centre), `heading_urad`, `curv_1s_upm`, `speed_mm_s`.
  Outputs: `logit` (score_pm = 1000 * sigmoid(logit)) and `logvar`.
- **rescue_net:** 16 inputs (d, heading, speed, curvature, target-lane centre, lc_allowed 0/1, t since RMF,
  front gap/rel speed, target-lane rear gap/rel speed, target-lane front gap/rel speed, shoulder_ok,
  applied road wheel, lateral accel; indices `MW_RSC_F_*`) -> 10 outputs (road wheel urad, accel, LC logit,
  predicted d at +100/+250/+500 ms, three log-sigmas, stop logit; indices `MW_RSC_O_*`).

### C.2 Data and targets
- Data: `mw_hostsim` recordings (`recordings/*.jsonl`; 20 Hz samples with the fields listed in each header,
  plus wheel lines) of volunteers and of the scripted patterns. Labels: alert = 1; acted freeze,
  automatism, clonic = 0 from their onset (`ctl driver ...` lines). Synthetic patterns may be used for
  augmentation only and must be reported as such. UAH-DriveSet is for questions/hour only; never commit it.
- **mind_net must close the automatism gap:** on held-out sessions, alert hard swerves/lane changes keep
  score >= 400 (no false question per the go/no-go rule), and automatism + freeze + clonic reach < 400 for
  1 s within 5 s of onset. Report AUROC and the confusion matrix with sample sizes.
- **rescue_net:** imitate the classical planner (`lib/mw_planner.c`) on randomised highway scenarios; its
  +250 ms prediction must miss by < 300 mm and its sigma must be calibrated (about 68% within 1 sigma),
  or the arbiter will demote it. It must never request a lane change in the first 5 s of an intervention.

### C.3 Export check (`ml/export_weights.py`)
- Writes `include/generated/mw_model_mind.h` / `mw_model_rescue.h` with exactly `static const mw_nn_model_t
  MW_MODEL_<NAME>` and `static const float MW_MODEL_<NAME>_POOL[]`; `pool_len`, every `w_off`/`b_off` and
  `scratch_len` consistent; all floats finite; std > 0.
- Ship a test vector file (`ml/vectors_<name>.json`: 20 inputs and the float outputs from PyTorch). Track A
  checks the C forward pass (`lib/mw_nn.c`, Phase 4) matches within 1e-4 on x86_64 and aarch64le.
