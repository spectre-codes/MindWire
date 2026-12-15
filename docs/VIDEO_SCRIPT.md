# MINDWIRE Demo Video Script (2:50)

- **Total runtime:** 2:50 (170 s), 6 shots.
- **Tone:** Plain engineering walkthrough. No marketing claims. All timings from QEMU are labelled QEMU/KVM (not ECU WCET), simulated/scripted drivers are labelled synthetic, and the opening freeze clip is labelled **ACTED**.
- **Pre-recording setup (local replay server):**
  ```sh
  cd host/web && python3 -m http.server 8765
  ```
  (Uses port `8765` only; leaves QEMU's forwarded `7001`/`7002` free for Shot d.)

---

## Shot (a) — 0:00–0:12 (12 s): Acted freeze + steering pulse

- **Visual:** Picture-in-picture or split frame:
  - Top/left: short webcam clip of a driver staring straight ahead with eyes open and hands held still on the wheel, with a permanent lower-third banner reading **`ACTED — NOT A CLINICAL EPISODE`**.
  - Bottom/right: close-up of the cockpit `DRIVER STEERING` pulse widget (`host/web/pulse.js`) flatlining as the wheel stops moving: cyan -> **amber** (`LOW STEERING ACTIVITY` after 4 s quiet) -> **red** (`NO STEERING INPUT · 8.0 s` after 8 s quiet).
- **Source URL (for pulse overlay capture):**
  - Pages: `https://spectre-codes.github.io/MindWire/?fixture=fixtures/qnx_freeze.ndjson&split=1&clean=1`
  - Local: `http://127.0.0.1:8765/?fixture=fixtures/qnx_freeze.ndjson&split=1&clean=1`
- **Narration (~26 words):**
  > "This clip is acted, not medical footage. Eyes open. Hands on the wheel. Nobody driving. Standard eye and hand checks pass—so MINDWIRE watches the steering pulse instead."

---

## Shot (b) — 0:12–0:40 (28 s): Split view of the live QNX 8.0 replay

- **Visual:** Full-screen browser replay of the recorded live QNX 8.0.0 run (`host/web/fixtures/qnx_freeze.ndjson`, scenario `highway_truck`) in split view (`split=1&clean=1`), showing both the conventional eyes-and-hands red twin (stays green/active) and the MINDWIRE-protected car.
- **Exact URLs:**
  - GitHub Pages:
    `https://spectre-codes.github.io/MindWire/?fixture=fixtures/qnx_freeze.ndjson&split=1&clean=1`
  - Local server (`cd host/web && python3 -m http.server 8765`):
    `http://127.0.0.1:8765/?fixture=fixtures/qnx_freeze.ndjson&split=1&clean=1`
- **On-screen cues (from `qnx_freeze.ndjson`):**
  - 0:15: `Q1_START` (13.1 s after freeze) -> `Q1_FAIL` -> `Q2_START` -> `Q2_FAIL`.
  - 0:22: `RMF_START` (18.1 s after freeze), hazards active, 5.0 s UN R79 lane-change hold (`LC_ALLOWED` at +5 s).
  - 0:28: Truck occupies right lane (`lane 0`); MINDWIRE waits until rear deceleration check clears, then `LC_APPROVED` to lane 0, `LC_APPROVED` to shoulder (`lane -1`).
  - 0:36: `STOPPED` on the shoulder (43.1 s after freeze).
- **Narration (~66 words):**
  > "This is a recorded run from QNX 8.0 in QEMU, replaying directly in the browser. On one side, a conventional eyes-and-hands monitor still thinks the driver is fine. On the other, MINDWIRE asks a small steering question, then a second one. When neither is answered, it enters a UN R79 minimal-risk manoeuvre, holds five seconds, checks the truck behind before changing lanes, and stops safely on the shoulder."

---

## Shot (c) — 0:40–1:00 (20 s): Same replay with camera director (`&director=1`)

- **Visual:** Same live QNX fixture (`fixtures/qnx_freeze.ndjson`) with `&director=1` enabled so the camera switches automatically on live phase telemetry (`host/web/director.js`): front-left cue-light close-up during `ASK1`/`ASK2`, high right-rear blind-spot view while the truck blocks lane 0, rising crane during `RMF_LANE_CHANGE`, and slow orbit at `RMF_STOPPED`.
- **Exact URLs:**
  - GitHub Pages:
    `https://spectre-codes.github.io/MindWire/?fixture=fixtures/qnx_freeze.ndjson&split=1&clean=1&director=1`
    *(single-viewport director alternative: `https://spectre-codes.github.io/MindWire/?fixture=fixtures/qnx_freeze.ndjson&clean=1&director=1`)*
  - Local server:
    `http://127.0.0.1:8765/?fixture=fixtures/qnx_freeze.ndjson&split=1&clean=1&director=1`
    *(single-viewport alternative: `http://127.0.0.1:8765/?fixture=fixtures/qnx_freeze.ndjson&clean=1&director=1`)*
- **Narration (~45 words):**
  > "Adding `director=1` drives the camera from the same QNX telemetry stream—closing in on the cue light during the two steering questions, cutting to the right-rear blind spot while the truck clears, lifting to a crane shot for the lane changes, and orbiting once stopped."

---

## Shot (d) — 1:00–1:45 (45 s): Live QNX 8.0 QEMU terminal (`rescue_kill` + `mw-verify`)

- **Visual:** Single crisp terminal (large font, 1080p readable) running live commands against the QNX 8.0.0 QEMU target on SSH port `2222`, then verifying the captured Ed25519 evidence chain and demonstrating a 1-hex-digit tamper failure.
- **Exact commands (run in order):**
  ```sh
  # 1. Show live QNX 8.0.0 kernel and running processes
  ssh -p 2222 root@127.0.0.1 uname -a
  ssh -p 2222 root@127.0.0.1 pidin

  # 2. Run the live rescue_kill smoke (deploys daemons, runs 7 breakout probes,
  #    kills jailed rescue_aid mid-rescue, verifies fallback + respawn + evidence)
  MW_SKIP_BUILD=1 MW_RUNS="rescue_kill" MW_PYTHON=/tmp/mwvenv/bin/python scripts/qnx_phase3_smoke.sh

  # 3. Verify the captured NDJSON evidence chain (PASS) and a 1-hex-digit tamper (FAIL)
  CAP=$(ls -t evidence/phase3_*_telemetry.ndjson | head -1)
  PUB="${CAP%_telemetry.ndjson}_evidence.pub"
  build/host/mw-verify --pubkey "$PUB" "$CAP"
  /tmp/mwvenv/bin/python scripts/evidence_tamper.py "$CAP" /tmp/tamper_sig.ndjson --field sig
  build/host/mw-verify --pubkey "$PUB" /tmp/tamper_sig.ndjson
  ```
- **What to hold on screen:**
  - 1:00–1:08: `QNX noname 8.0.0 ... x86pc x86_64` and `pidin` thread list.
  - 1:08–1:30: `qnx_phase3_smoke.sh` output showing separate UIDs (`plantd` 1003, `arbiterd` 1002, `driver_detd` 1001, `rescue_aid` 1000, `telemetryd` 1004), `7/7` breakout probes denied, `rescue_kill` (`AI_GONE`, `FALLBACK`, `respawned rescue_aid`, `plantd revoke on io_close_ocb`), and `0 failed checks`.
  - 1:30–1:45: `mw-verify: PASS ... t_ns = tick ms (arbiterd)` followed by `evidence_tamper.py` flipping 1 hex digit of `sig` and `mw-verify: FAIL line ...: bad Ed25519 signature` (exit 1).
- **Narration (~100 words):**
  > "Now live on QNX 8.0.0 in QEMU. `uname` and `pidin` show the microkernel and separate processes. Next, the smoke script deploys the seven daemons, verifies all seven breakout probes fail against the jailed rescue planner, and kills `rescue_aid` mid-rescue. `arbiterd` catches the disconnect in `io_close_ocb`, switches immediately to its built-in fallback, `plantd` revokes the shared-memory handle, and `supervisord` respawns the planner while the car still stops on the shoulder. Finally, `mw-verify` checks the SHA-512 hash chain and Ed25519 signatures: PASS on the real capture, FAIL the instant a single hex digit is flipped."

---

## Shot (e) — 1:45–2:25 (40 s): Verification numbers card

- **Visual:** Clean dark-background summary slide showing only measured figures from `docs/PHASE5_NOTES.md` and `docs/PROOFS.md`, grouped into four blocks, with explicit scope labels at the bottom.

- **Exact card text (every number sourced strictly from `docs/PHASE5_NOTES.md` and `docs/PROOFS.md`):**

  | Area | Verified figures | Source |
  |---|---|---|
  | **Live QNX 8.0.0 (QEMU/KVM)** | Fix-pass smoke: **87/87 PASS** (no policy), **95/95 PASS** (`MW_SECPOL=1`), **67/67 PASS** (policy + slog2 head). Live matrix: **50/50** shoulder stops (no policy, **1,327/1,327** chain PASS) + **10/10** with `MW_SECPOL=1` (**306/306** PASS), **0** crashes. `tracelogger -w`: **0** dropped, **1,000.0** wakes/s, plantd worst gap **1.631 ms** idle / **1.248 ms** under hog (arbiterd **8.001 ms** due to blocking log write, F4). | `docs/PHASE5_NOTES.md` |
  | **CBMC 5.95.1 (`core/mw_core.c`)** | One step from inductive `S`: **P1 (3/3), P2a–f (6/6), P3a–k (11/11), P4a–f (6/6), P5a–d (4/4), P5f–h (3/3), P6/P7 (4/4), O1–O10 (10/10), S (10/10)** SUCCESS; validators **P8 + helpers (13/13)** SUCCESS; **H1–H4 (9/9)** + **J (11/11)** by induction; `TRACE` **K = 4** (20/20; K = 5 no verdict in 10 min); `step_ub` **0 / 2,674** UB checks failed; **7 / 8** mutants caught. **No verdict:** P2g, P5e (60 min budget), P2-N1 (15 min); P2-N2/N3 not run. | `docs/PROOFS.md`, `docs/PHASE5_NOTES.md` |
  | **Fault matrix & adversarial (synthetic)** | Host matrix: **1,092** runs (**0** envelope breach ticks; **43/84** synthetic freeze misses with no pre-RMF lane keeping). 400-world scan: **5,200** runs (**0** breach ticks; 1 crash after approved LC, F3). Adversarial proposals: **9,086** injections, **0** applied commands outside E1–E9 (**8,904/8,904** NaN/Inf/range refused at IPC; **164/164** legal LCs granted). | `docs/PHASE5_NOTES.md` |
  | **libFuzzer (ASan/UBSan) & MISRA** | **0** crashes / leaks / timeouts / OOM across 5 targets: `nj_parse` **20M**, `nj_evidence` **20M**, `nn` **20M**, `replay` **7,163,712** (interrupted), `core_props` **1,160,522** (interrupted; **99.07%** lines = 848/856, **97.39%** branches = 522/536; 0 failures on P2g/P5e across **248,376** RESCUE and **180,373** AEB corpus ticks). MISRA C:2012 (cppcheck 2.13, 131 rules): **74** findings over 6 rules, each recorded as a deviation (not a compliance claim). | `docs/PHASE5_NOTES.md`, `docs/PROOFS.md` |

- **Footer text on card:** `QEMU/KVM measurements include host jitter (not bare-metal WCET). Fault matrix uses synthetic drivers. Two defects found and fixed during verification: F1 (11 live false-stale events -> 0) and F2 (slow handback 180/720 -> 720/720).`
- **Narration (~92 words):**
  > "Here is what we measured—and where the limits sit. On QEMU QNX 8.0, all 60 live matrix runs stopped on the shoulder with zero crashes and every evidence record verified; kernel traces held 1,000 wakes per second, though QEMU is not bare-metal WCET. In CBMC, all one-step safety groups, 2,674 UB checks, and history induction H1 through H4 passed, with 7 of 8 mutants caught—while P2g, P5e, and non-interference stayed no-verdict. Across 9,086 adversarial proposals and over 68 million fuzzer executions, zero commands left the envelope and zero crashes occurred."

---

## Shot (f) — 2:25–2:50 (25 s): Repository, browser replay, and QNX 8.0 codelab

- **Visual:** Clean closing card with three clickable/readable URLs and a brief preview inset of the browser replay and the standalone QNX 8.0 codelab page.
- **Exact links shown on screen:**
  - **Repository:** `https://github.com/spectre-codes/MindWire`
  - **Live QNX Replay (no install):**
    - Split view: `https://spectre-codes.github.io/MindWire/?fixture=fixtures/qnx_freeze.ndjson&split=1&clean=1`
    - Director view: `https://spectre-codes.github.io/MindWire/?fixture=fixtures/qnx_freeze.ndjson&director=1`
  - **QNX 8.0 Codelab (7 steps, standalone C):**
    - Static page: `https://spectre-codes.github.io/MindWire/codelab/`
    - Repo Markdown + sources: `docs/CODELAB.md` and `codelab/`
- **Footer disclaimer on card:** `QNX SDP 8.0 is not QNX OS for Safety. MINDWIRE is a research prototype, not a medical device.`
- **Narration (~50 words):**
  > "Every trace, proof log, and test script is in the repository. You can replay the recorded QNX 8.0 run directly in your browser with nothing to install, or follow the seven-step QNX 8.0 codelab to build the resource manager, revocable `SHM_ANON` handle, and `procmgr_ability` jail yourself. Thanks for watching."
