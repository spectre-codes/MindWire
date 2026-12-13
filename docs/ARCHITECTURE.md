# MINDWIRE architecture (Phase 1, wire v1)

Companion to `For QNX/MINDWIRE_Locked_Flagship_Brief.md` (the what and why). This file is the how. Everything in section 6 is frozen: changing it bumps `MW_WIRE_VERSION`.

Status on Dec 11: the contract headers compile and pass their checks with `-Werror -Wpadded` on host gcc and on qcc for x86_64 and aarch64le. The JSON schema validates good and bad sample messages. Running Gate 0 on the QEMU target is the last open Phase-1 item.

---

## 1. System at a glance

```mermaid
flowchart LR
  subgraph HOST["Fedora host"]
    PHONE["Android phone<br/>/phone page, gyro"] -- "adb reverse :8080" --> BRIDGE
    MOUSE["Mouse<br/>(pointer lock)"] --> COCKPIT
    COCKPIT["Cockpit (browser)<br/>Three.js + MediaPipe eye check"] <-- "WebSocket" --> BRIDGE["bridge (Node)<br/>static files, WS hub, recorder"]
  end
  subgraph QNX["QNX 8.0 in QEMU (4 vCPU)"]
    DRV["driver_detd<br/>uid 1001, prio 19, CPU2"]
    AI["rescue_aid (jailed)<br/>uid 1000, sporadic 16/10, CPU3"]
    ARB["arbiterd<br/>ctrl 65 CPU0 / pool fixed 20 CPU1"]
    PLANT["plantd<br/>physics 64, CPU0"]
    TEL["telemetryd<br/>uid 1004, prio 15, CPU1"]
    SUP["supervisord<br/>root, prio 18, CPU1"]
  end
  BRIDGE -- "TCP 7001 wheel NDJSON" --> DRV
  BRIDGE <-- "TCP 7002 telemetry / ctl" --> TEL
  DRV -- "devctl DRIVER proposal (100 Hz)" --> ARB
  AI -- "devctl RESCUE proposal (100 Hz)" --> ARB
  ARB -- "devctl ACTUATE (1 kHz)" --> PLANT
  PLANT -. "world state, shared memory (seqlock)" .-> ARB
  PLANT -. "read-only grant" .-> DRV
  PLANT -. "read-only grant" .-> AI
  PLANT -. "read-only grant" .-> TEL
  TEL -- "devctl STATUS, read evidence" --> ARB
  TEL -- "write ctl lines" --> SUP
  SUP -. "posix_spawn / signals" .-> AI
```

Solid arrows are blocking QNX messages (`MsgSend` under `devctl()`/`write()`). Dotted arrows are shared memory or process control. Messages only ever flow from clients toward `plantd`; `plantd` never sends to anyone, and `arbiterd` never sends to its clients. The graph has no cycles, so no send-send deadlock is possible.

---

## 2. Processes

| Process | Job | CPU | Priority | UID | Sends to | Serves |
|---|---|---|---|---|---|---|
| `plantd` | Simulates the road, traffic, the MINDWIRE car and the red twin at 1 kHz; applies actuator commands; owns the world-state shared memory | 0 | 64 (physics); rack channel inherits from arbiterd | 1003 | nobody | `/dev/mindwire/rack` (arbiterd only), `/dev/mindwire/plant` (grants) |
| `arbiterd` | The steering-authority service: validates proposals, runs `mw_core_step()` every 1 ms, sends the actuator command, writes the evidence chain | ctrl 0, pool 1 | ctrl 65, IPC pool fixed 20, evidence 12 | 1002 | plantd | `/dev/mindwire/steer`, `/dev/mindwire/evidence` |
| `driver_detd` | Receives wheel samples from the host, computes the advisory mind score (mind_net + per-driver model), sends driver proposals at 100 Hz | 2 | 19 | 1001 | arbiterd, plantd (grant) | none |
| `rescue_aid` | Jailed neural rescue planner: steering, braking, lane-change requests and path predictions at 100 Hz | 3 | SCHED_SPORADIC 16 / 10, 4 ms per 20 ms | 1000 | arbiterd, plantd (grant) | none |
| `supervisord` | Starts everything, watches with `waitpid()`, respawns `rescue_aid`, runs scenarios and faults | 1 | 18 | root | none (signals only) | `/dev/mindwire/ctl` |
| `telemetryd` | Streams state at 60 Hz, events as they happen and timing at 1 Hz to the host; forwards control lines | 1 | 15 | 1004 | arbiterd, plantd (grant), supervisord | none |
| `hogd` | Fault injection: CPU load at priority 10–14 | any | 10–14 | 1000 | none | none |

Priority rule: the arbiter's IPC pool has a fixed priority (20) above every client (19 and below) and below io-sock (21, checked at Gate 0). The control loops (65, 64) sit above everything and share no locks with the pool.

---

## 3. Timing and data flow

| Loop | Rate | Notes |
|---|---|---|
| `plantd` physics + shared-memory publish | 1 kHz | `timer_create` + `SIGEV_PULSE`, `TIMER_PRECISE` |
| `arbiterd` decision + actuator devctl | 1 kHz | reads the newest world state and proposals, never blocks on a client |
| Host wheel samples | 30–60 Hz | phone gyro or mouse; the bridge stamps `seq` and `t_host_ms` |
| `driver_detd` proposals | 100 Hz | holds the last sample; mind_net runs at 20 Hz on a 3.2 s window |
| `rescue_aid` proposals | 100 Hz | inside a 4 ms / 20 ms sporadic budget |
| Telemetry | 60 Hz state, 1 Hz timing, events immediately | browser interpolates |

Input-to-wheel latency inside QNX is about 10–15 ms (up to 10 ms of proposal period, one arbiter tick, one plant tick). With USB, QEMU networking, telemetry and rendering, the driver sees the car respond in roughly 50 ms, well under human reaction time.

Staleness: a driver proposal older than 200 ms or a rescue proposal older than 50 ms counts as missing. The 60 Hz host rate is bridged by `driver_detd`, so it never looks stale by itself.

Timing evidence: both 1 kHz loops timestamp every tick with `ClockCycles()`, compute signed deltas, and keep worst gap, a 10 µs histogram (p50/p99/p99.9) and the count of gaps over 2 ms. These are QEMU/KVM numbers with host jitter disclosed, never bare-metal WCET. `qnx/tools/gate0_tick` is the same measurement on its own.

---

## 4. The decision core

`core/mw_core.c` is pure integer C (section 6, rule 2). The arbiter wrapper fills `mw_core_in_t` each tick and applies `mw_core_out_t`.

### 4.1 Phases

```mermaid
stateDiagram-v2
  [*] --> NORMAL
  NORMAL --> ASK1: score < 400 for 1 s, or wheel input lost
  ASK1 --> NORMAL: answered
  ASK1 --> ASK2: not answered (pause 0.5 s)
  ASK2 --> NORMAL: answered
  ASK2 --> RMF_HOLD: not answered + check-in ignored (driver confirmed unavailable)
  RMF_HOLD --> RMF_LANE_CHANGE: >= 5 s since intervention start and lane change approved
  RMF_LANE_CHANGE --> RMF_HOLD: arrived in the next lane, shoulder not reached
  RMF_LANE_CHANGE --> RMF_STOPPING: on the shoulder
  RMF_HOLD --> RMF_STOPPING: no shoulder reachable (stop in lane)
  RMF_STOPPING --> RMF_STOPPED: speed < 0.1 m/s
  RMF_HOLD --> NORMAL: purposeful input for 300 ms
  RMF_LANE_CHANGE --> NORMAL: purposeful input for 300 ms
  RMF_STOPPING --> NORMAL: purposeful input for 300 ms
  RMF_STOPPED --> NORMAL: manual input
```

Authority is DRIVER in NORMAL, ASK1 and ASK2. During the intervention it is RESCUE while the AI holds earned authority and FALLBACK otherwise. Before confirmation, a falling score only adds lane-keeping support to the driver's command.

### 4.2 The steering question

- **Trigger:** the mind score stays below 400 for 1 s, or wheel input is lost. Lost input counts as no answer, so the same warning sequence runs.
- **Side:** random (core LFSR mixed with wrapper entropy) when the car is within 250 mm of the lane centre and both sides are clear; otherwise toward the lane centre or the clear side; never toward a vehicle.
- **Pass:** the hand wheel moves at least 15 mrad toward the cue within 1.5 s, and the car moves at least 100 mm toward it within 3.0 s, with at most 2 direction reversals.
- **Fail reasons (logged):** no start, wrong side, oscillation, no movement.
- **Starting values** live in `mw_units.h` and are tuned on volunteer data so at least 99% of alert answers pass.

The mind score is advisory. It decides when to ask, never when to act: a buggy score costs annoyance (counted as questions per hour), not a takeover.

### 4.3 The rescue under UN R79

| Step | Rule enforced in the core | R79 clause |
|---|---|---|
| Warning | Question light and chime are the optical and acoustic warning | 5.1.6.3.1–5.1.6.3.2 |
| Intervention starts | Hazards on; planned braking ≤ 4 m/s² (2.5 m/s² nominal) | 5.1.6.3.6 |
| First 5 s | No lane change | 5.1.6.3.9.3 |
| Lane change | Extra lateral acceleration ≤ 1 m/s²; vehicle behind in the target lane must not need > 3.7 m/s²; targets known front, side and rear | 5.1.6.3.9.8.1, 5.1.6.3.9.8.2.1, 5.1.6.3.9.1 |
| Target stop area | Shoulder if reachable (several lane changes allowed), else stop in lane | 5.1.6.3.9.4 |
| Stopped | Hazards stay on, emergency call, horn; no move-away without manual input. Doors unlock as MINDWIRE's own step | 5.1.6.3.7, 5.1.6.3.10 |
| Override | Purposeful input returns control at any time; involuntary input does not | 5.1.6.3.5 |

Rear-vehicle check: with gap `g`, closing speed `dv`, reaction delay 0.4 s and a 2 m minimum gap, the vehicle behind would need `dv² / (2 (g − dv·0.4 s − 2 m))`. Computed in int64; impossible geometry saturates to "reject".

Extra lateral acceleration: `v² (δ / L − κ)`, with `δ` in µrad, `L` the wheelbase and `κ` the road curvature. In int64 this is `v_mm_s² · δ_urad / (10⁶ · L_mm) − v_mm_s² · κ_upm / 10⁹`.

Emergency braking: if a vehicle ahead in the ego lane gives a time-to-collision under 1.6 s, the core may brake up to 9 m/s² and raises `AEB`. This is the only path past 4 m/s².

### 4.4 Rescue AI earned authority

- Each proposal carries predicted lateral positions at +100, +250 and +500 ms with a 1-sigma. The core stores them in a 64-entry ring and checks each one when its tick comes due.
- A miss over 300 mm at +250 ms (or over 3 sigma) lowers trust; hits raise it. Trust starts at 500 per-mille. Below 300 the AI is demoted to FALLBACK for at least 2 s.
- An illegal request, such as a lane change that breaks a rule in 4.3, demotes it immediately.
- A proposal older than 50 ms, or the process dying (`io_close_ocb()`), means FALLBACK in the same tick.
- The AI sees only physical state and the applied steering angle from shared memory, never its own rejected commands, so it can re-earn trust.

The FALLBACK controller is part of the core: lane centring on lateral error and heading, braking at ≤ 2.5 m/s², and lane changes only when the core approves them, at ≤ 0.5 m/s² lateral. It can always finish the rescue, just more slowly than a trusted AI.

### 4.5 Proof contract

The properties P1–P8 are written in `include/mw_core.h` and checked by CBMC harnesses in `proofs/`. The 1 m/s² and 3.7 m/s² limits are stricter than R79, which asks the RMF to aim to avoid exceeding them.

---

## 5. Regulatory and source notes

Clause numbers are from the official R79 text (checked by Neon; 5.1.6.3.9.3 and 5.1.6.3.9.8.2.1 quoted verbatim). Before the README freeze, save R079r5e.pdf from a browser and re-read 5.1.6.3.5 and 5.1.6.3.6. The pending GRVA/2026/33 amendment (hazard lights mark the intervention start, at the earliest 5 s after the warning) is shown as pending. The MINDWIRE timeline satisfies it anyway: the intervention starts after two questions, at least 5 s after the first warning.

---

## 6. Frozen contracts

| File | Contents | Pure? |
|---|---|---|
| `include/mw_units.h` | Units, R79 limits, question timing, thresholds, vehicle constants | yes |
| `include/mw_wire.h` | Message header, proposals, actuator command, world state, status, shared-memory grant, evidence record | yes |
| `include/mw_core.h` | Core inputs, state, outputs, API, proof contract P1–P8 | yes |
| `include/mw_weights_abi.h` | Neural model container, layer table, feature and output indices | yes (floats allowed, no pointers) |
| `include/mw_shm.h` | Seqlock segments and bounded-retry reader | C11 atomics |
| `include/mw_qnx.h` | Paths, devctl codes, uids, priorities, CPU masks, ports | QNX only |
| `docs/telemetry_v1.schema.json` | Host link messages | JSON Schema 2020-12 |

Rules:
1. Floats never cross a process boundary. Clients convert to integers and reject NaN/Inf; the arbiter validates every field again.
2. `core/` includes only `mw_units.h`, `mw_wire.h` and `mw_core.h`: no OS headers, atomics, heap, floating point or unbounded loops.
3. Wire structs are naturally aligned with explicit `_pad` fields and `_Static_assert` sizes, and compile under `-Wpadded`.
4. Fine angles (road wheel, heading, yaw) are in µrad; at 110 km/h, 1 mrad of road wheel is about 0.33 m/s², too coarse for lane keeping.
5. Any layout change bumps `MW_WIRE_VERSION`; receivers reject other versions.

Sizes (locked by asserts): header 16, driver proposal 48, rescue proposal 64, actuator 48, world state 424, status 144, grant 24, evidence 256, model header 312 bytes.

---

## 7. Security model

- **Identities:** each daemon starts as root, does its privileged setup (priority, runmask, path attach), then drops to its own uid. supervisord stays root.
- **rescue_aid jail order:**
  1. Set runmask (CPU 3) and sporadic scheduling.
  2. Set `RLIMIT_CORE=0`.
  3. `setuid(1000)`.
  4. `procmgr_ability()` DENY and LOCK for SPAWN, FORK, SETUID, IO, MEM_PHYS, INTERRUPT, PRIORITY, PATHSPACE and SCHEDULE, in both the root and non-root domains.

  SPAWN and FORK are allowed to non-root processes by default (checked in `sys/procmgr.h`), so they must be denied explicitly.
- **Paths:**
  - `/dev/mindwire/rack` is owned by uid 1002, mode 0600, on its own channel, so nothing else can even queue on it.
  - `/dev/mindwire/steer` accepts driver proposals only from uid 1001 and rescue proposals only from uid 1000, checked per devctl.
  - `/dev/mindwire/ctl` accepts writes only from root and uid 1004.
  - Every open handler checks the caller's uid. secpol (`mount_point` rules via `secpol_resmgr_attach()`) adds the same rules as policy.
- **Shared memory:**
  - `plantd` creates the segment with `shm_open(SHM_ANON, ...)`. For each client it creates a handle with `SHM_CREATE_HANDLE_OPT_NOFD`, read-only, bound to that client's PID; the client maps it with `mmap_handle_pid()`.
  - When a client's connection closes, `plantd` calls `shm_revoke()` for that PID. A respawned AI asks for a new grant.
- **Breakout probes** (`rescue_aid --probe`), shown only once each is verified on the target:
  - open the rack for writing
  - `setuid(0)`
  - `posix_spawn()`
  - `ThreadCtl(_NTO_TCTL_IO)`
  - raise its own priority
  - write `/dev/mindwire/ctl`
  - map another process's handle

---

## 8. Failure handling

| Fault (demo command) | Detected by | Response | Event |
|---|---|---|---|
| rescue_aid killed (`rescue_kill`) | `io_close_ocb()` on its steer connection | FALLBACK in the same tick; respawn; new grant; trust re-earned | AI_GONE |
| rescue_aid frozen (`rescue_stop`) | proposal age > 50 ms | FALLBACK | AI_STALE |
| NaN or garbage (`rescue_nan`) | client sanitiser, then arbiter validation | proposal rejected, trust lowered | PROP_REJECTED |
| Imagined gap (`rescue_hallucinate_gap`) | rear-vehicle rule in the core | lane change rejected, AI demoted | LC_REJECT_REAR, AI_DEMOTED |
| CPU runaway (`cpu_hog_on`) | sporadic budget, priorities | control loops, pool and io-sock unaffected; shown in timing | timing |
| Wheel link lost (`link_drop`, `driver_kill`) | age > 200 ms or connection closed | treated as no answer: warning sequence | DRIVER_STALE |
| Acted seizure (`driver freeze/automatism/clonic`) | low score, then two failed questions | intervention | Q*_FAIL, RMF_START |
| Healthy hard driving | score may dip; the question is answered | none | Q*_PASS |
| Stuck throttle (`stuck_throttle`) | constant pedal without purposeful steering | ignored after confirmation | none |
| arbiterd killed (P2 demo option) | plantd: no actuator command for 10 ms | plantd holds lane straight and brakes gently; respawn | plant status |

---

## 9. Evidence record

`mw_evidence_t` (256 bytes): index, time, tick, event code, eight values, previous hash, hash (SHA-512) and signature (Ed25519, Monocypher with `monocypher-ed25519.c`). The control thread appends events to an in-memory ring; the evidence thread (priority 12) hashes and signs them. Nothing on the hot path touches disk. `tools/mw-verify` checks the chain offline and fails on a 1-bit change.

| Event | v[0..7] |
|---|---|
| Q1/Q2_START | cue side, lateral offset mm, score pm, hand wheel mrad |
| Q1/Q2_PASS | start ms, move mm, reversals |
| Q1/Q2_FAIL | reason (1 no start, 2 wrong side, 3 oscillation, 4 no move), start ms, move mm, reversals |
| RMF_START | speed mm/s, lane, lateral offset mm, ms since first warning |
| LC_* | target lane, rear gap mm, closing speed mm/s, rear decel needed, extra lateral accel |
| AI_* | trust pm, prediction miss mm, proposal age ms, pid |
| HANDBACK | purposeful ms, hand wheel mrad, lateral offset mm |
| STOPPED | lane, rescue duration ms, on shoulder (0/1) |

---

## 10. Host side

- **bridge (Node 24, `host/bridge/`):**
  - Serves `host/web/` on 127.0.0.1:8080.
  - Runs the WebSocket hub at `/ws`.
  - Connects to QEMU's forwarded 7001 (wheel) and 7002 (telemetry and control).
  - Merges the latest webcam flags into wheel messages and rate-limits to 60 Hz.
  - Records sessions as JSONL in `recordings/`.
- **Phone (Android):**
  - Run `adb reverse tcp:8080 tcp:8080`, then open `http://localhost:8080/phone`. localhost is a secure context, so the orientation sensors work.
  - Hold the phone in landscape like a wheel. A tap re-centres it.
  - The page sends the wheel angle at 60 Hz.
- **Mouse:** the cockpit's pointer-lock mode maps horizontal movement to wheel angle; space re-centres. Never the keyboard.
- **Cockpit:** Three.js night highway, the cyan MINDWIRE car and the red twin, the cue light, authority bar, R79 limits, the 5-second countdown and the timing strip. The MediaPipe face landmarker runs locally for "today's checks" and is labelled as such.
- **Offline:** Three.js and the MediaPipe files are bundled in `host/web/vendor/`.
- **QEMU networking:** user mode with hostfwd `127.0.0.1:2222→22`, `7001→7001` and `7002→7002`.

---

## 11. Machine learning

- **mind_net:** a causal dilated 1D CNN over 64 steps × 6 features (see `mw_weights_abi.h`). It outputs a logit and a log-variance, turned into `score_pm`.
  - Trained on volunteer simulator recordings: alert driving, plus labelled acted freezes and automatisms.
  - UAH-DriveSet is used only to measure questions per hour on real roads; its drowsy runs are acted.
- **Per-driver model in driver_detd:** recursive least squares on curve preview plus lateral and heading error, learned in the first minutes. Its residual is fused with mind_net into the advisory score.
- **rescue_net:** an MLP with 16 inputs and 10 outputs, trained in Colab to imitate the core's planner and an expert planner on randomised highway scenarios. It outputs steering, braking, a lane-change request and three predictions with sigmas.
- **Export:** `ml/export_weights.py` writes `include/generated/mw_model_*.h` per the ABI, with `train_id` set from SHA-512 of the training config.

---

## 12. Repository layout and ownership

| Path | Owner | Notes |
|---|---|---|
| `include/`, `core/`, `qnx/`, `proofs/`, `fuzz/`, `tests/` | Track A (Kiro/Opus) | contracts frozen; changes bump the wire version |
| `ml/`, `include/generated/` | Track B (Colab) | generated headers only; must match the ABI |
| `host/bridge/`, `host/web/` | Track C (Antigravity) | builds against `docs/telemetry_v1.schema.json` |
| `scripts/`, `docs/`, `tools/`, README, CODELAB, MODEL_CARD | Track D (you + automation) | evidence capture, video, submission |
| `third_party/monocypher/` | Track A | Monocypher 4 core + optional ed25519 |

One repo, one branch, merges twice a day. Move the checkout to a path without spaces (for example `~/qnx-hackathon/work/mindwire`) when the GitHub repo is created; the Makefile only uses relative paths either way.

---

## 13. Phases and gates

| Phase | When (PKT) | Deliverables | Gate |
|---|---|---|---|
| 1 Contracts | Dec 11 evening | headers, schema, Makefile, Gate 0 tools | host + qcc ×2 builds clean (done); `scripts/gate0.sh` on the target: uname, contracts, io-sock priority, 1 kHz worst gap |
| 2 Core + host loop | Dec 11 night – Dec 12 morning | `core/mw_core.c`, host plant model, host sim runner, bridge, phone and mouse pages | go/no-go: swerves keep the score up and every alert answer passes on your own recorded driving |
| 3 QNX end-to-end | Dec 12 | plantd, arbiterd, driver_detd, supervisord, telemetryd, rescue_aid (classical planner first) on QEMU | acted freeze → two questions → R79 rescue to the shoulder, live from the phone |
| 4 Product | Dec 13 | 3D cockpit + MediaPipe, neural models, volunteers, evidence signing, jail + probes, secpol fast path | full video script runs end to end |
| 5 Proof + polish | Dec 14 | CBMC P1–P8, fuzzing, MISRA report, 1,000-run fault matrix, tracelogger A/B, WASM page, codelab, README | feature freeze at night |
| Submit | Dec 15 | video, final checks | submitted by 18:00 PKT |

---

## 14. Open items

- [ ] Gate 0 on the target: login method (key-based SSH?), io-sock's real priority, idle worst gap.
- [ ] How the existing QEMU image is launched, so hostfwd for 7001/7002 can be added.
- [ ] Install host tools: clang, compiler-rt, cppcheck, cbmc (or an Ubuntu container), android-tools.
- [ ] Line up volunteers for Dec 13.
