# MINDWIRE

A QNX 8.0 driver-incapacitation monitor that judges the driver by how they steer, not by whether their eyes are
open or their hands are on the wheel.

## The problem

Driver monitoring in cars checks two things: eyes on the road and hands on the wheel. A driver having an absence
seizure, a cardiac event, or automatism can pass both checks with eyes open and hands on the wheel while nobody is
driving. MINDWIRE watches steering behaviour instead. A present driver makes small, continuous corrections, because
road crown and wind drift the car. When those corrections stop or turn abnormal, MINDWIRE asks a question the
driver answers with the wheel ("ease left"). Then it asks a second one. If both fail, it takes authority and brings
the car to a stop on the shoulder (R79-style minimal-risk manoeuvre, MRM). Every decision is signed into an Ed25519
evidence chain. The safety core runs as separate QNX processes: a resource manager per role, shared memory with
per-client handles, a jailed rescue planner under `SCHED_SPORADIC`, and a supervisor that respawns it.

## Links

- Video: https://youtu.be/UMbGZdE6ON0
- Replay of a recorded live QNX 8.0 run (QEMU), in the browser, nothing to install:
  [director view](https://spectre-codes.github.io/MindWire/?fixture=fixtures/qnx_freeze.ndjson&director=1) ·
  [split view](https://spectre-codes.github.io/MindWire/?fixture=fixtures/qnx_freeze.ndjson&director=1&split=1)
  (the fixture is a byte copy of `evidence/phase3_20261215_023917_secpol_telemetry.ndjson`)
- Codelab: [/codelab/](https://spectre-codes.github.io/MindWire/codelab/)
- Evidence index: [`docs/EVIDENCE_INDEX.md`](docs/EVIDENCE_INDEX.md)
- Limitations: [`docs/LIMITATIONS.md`](docs/LIMITATIONS.md)

## Results

QEMU numbers are QEMU/KVM on a desktop host. They are not ECU WCET. Rows marked SYNTHETIC come from scripted
drivers, not people.

| What | Result | Evidence |
|---|---|---|
| Live QNX smoke after the F1/F2 fix, no policy | 87/87 CHECK PASS, 0 failed; mw-verify 29/29 from genesis; tampered copies FAIL | `evidence/phase3_20261215_013852.txt` |
| Live QNX smoke after the F1/F2 fix, `MW_SECPOL=1` | 95/95 CHECK PASS, 0 failed | `evidence/phase3_20261215_014210_secpol.txt` |
| Live QNX freeze run with policy + slog2 chain head | 67/67 CHECK PASS; freeze → Q1 13.1 s, RMF 18.1 s, stopped 43.1 s (the same as `mw_hostsim`) | `evidence/phase3_20261215_023917_secpol.txt` |
| F1 (false DRIVER_STALE + Q1 while steering) before/after | pre-fix 11 events in 9 live worlds; fixed: 0 in 6 live worlds | `evidence/phase5/fix/f1_counts.txt` |
| Host fault matrix (SYNTHETIC drivers) | 1,092 runs (84 worlds × 12 faults + 84 controls), 0 envelope breach ticks; freeze: RMF in 41/84, missed 43/84 (synthetic worlds with no lane keeping before RMF) | `evidence/phase5/fault_matrix_summary.txt` |
| 400-world scan (SYNTHETIC) | 5,200 runs, 0 envelope breach ticks; one world crashed into a vehicle after an approved lane change (finding F3); most other crashes are synthetic drivers leaving the road before any intervention (freeze: 207 crashes, 202 with no RMF_START) | `evidence/phase5/fault_matrix_scan400_summary.txt`, `evidence/phase5/fault_matrix_scan400_xtab.txt` |
| Adversarial rescue proposals (SYNTHETIC) | 9,086 crafted injections through validator + arbiter + core: 0 breach ticks over E1-E9 | `evidence/phase5/adversarial_summary.txt` |
| Live QEMU runs, no policy | 50 runs: 50/50 shoulder stops, 0 crashes; evidence chain 1,327/1,327 PASS | `evidence/phase5/live_matrix_20261215_095736.txt` |
| Live QEMU runs, `MW_SECPOL=1` | 10 runs: 10/10 shoulder stops, 0 crashes; chain 306/306 PASS | `evidence/phase5/live_matrix_20261215_110202_secpol.txt` |
| CBMC, one step of `core/mw_core.c` | every STEP group SUCCESS (P1, P2a-f, P3a-k, P4a-f, P5a-d, P5f-h, P6/P7, O1-O10, S); **P2g and P5e: no verdict** in the 60 min budget | `evidence/phase5/fix/cbmc_summary.txt`, `evidence/phase5/cbmc_summary.txt` |
| CBMC `step_ub` | 0 of 2,674 automatic memory-safety/UB checks failed, one step from any S state | `evidence/phase5/fix/cbmc_step_ub.txt` |
| CBMC induction / trace | H1-H4 and J by induction from init: SUCCESS; bounded trace from init reaches K = 4 (K = 5: no verdict in 10 min) | `evidence/phase5/fix/cbmc_induct_H.txt`, `evidence/phase5/fix/cbmc_induct_J.txt`, `evidence/phase5/cbmc_trace_k4.txt`, `evidence/phase5/cbmc_trace_k5.txt` |
| CBMC mutants | 7 of 8 caught; m8 survives its H2 run | `evidence/phase5/fix/cbmc_mutant_*.txt` |
| libFuzzer (ASan + UBSan) | 0 crashes / leaks / timeouts / OOM; `nj_parse` 20,000,000 execs (lines 98.64 %), `nj_evidence` 20,000,000, `nn` 20,000,000, `replay` 7,163,712 and `core_props` 1,160,522 (both interrupted by a host power-off); `core/mw_core.c` lines 848/856 (99.07 %) | `evidence/phase5/fuzz/fuzz_summary.txt` |
| MISRA C:2012 (cppcheck 2.13 addon, 131 rules) | `core/mw_core.c`: 74 findings over 6 rules, each a recorded deviation. Not a compliance claim | `evidence/phase5/misra/misra_summary.txt`, `docs/MISRA_REPORT.md` |
| QEMU timing, plantd 1 kHz loop (fix-pass smoke) | no policy: p99 1.130 ms, worst 24.326 ms; policy: p99 1.110 ms, worst 2.064 ms; p50 not logged by the daemons | `evidence/phase3_20261215_013852.txt`, `evidence/phase3_20261215_014210_secpol.txt` |
| QEMU timing, kernel trace (tracelogger -w) | A idle: plantd 1 kHz wakes 1000.0/s, gap p50 1.000 ms, p99 1.015 ms, worst 1.631 ms. B cpu_hog: plantd p50 1.000 / p99 1.006 / worst 1.248 ms; arbiterd worst 8.001 ms (its own blocking log write, finding F4) | `evidence/phase5/trace/trace_analysis.txt` |
| Host tests | `make host-test` exit 0 (11 suites, 0 failed) | `evidence/phase5/a6_host_test.log` |
| Cockpit pipeline (SYNTHETIC) | cockpit selftest 8/8; rec.sh recording replays bit-identical (1,546 lines); gonogo self-test PASS (10/10 probes) | `host/TRACK_C_CHECK.md` |
| Human-in-the-loop session (one driver, mouse as the steering wheel) | 9.2 min live driving; replay bit-identical (41,429 lines); 7 probe questions asked (counted per world; gonogo.py counts 8, see F5); answer start median 687 ms (the 1 passed probe). Detector result: finding F5 | `evidence/gonogo_20261215_204337.txt`, `evidence/phase5/drive1_segments.txt` |

## QNX 8.0 evidence map

| Primitive | Where (file:function) | How to see it | Evidence |
|---|---|---|---|
| `secpol_resmgr_attach()` (resmgr_attach + the policy's mount rule) | `qnx/common/mw_qnxd.c:mw_qx_rm_attach` | `scripts/qnx_phase3_smoke.sh` | `evidence/phase3_20261215_014210_secpol.txt` |
| per-devctl uid checks (`ConnectClientInfo` euid) | `qnx/arbiterd/arbiterd.c:steer_open`, `steer_devctl`, `evid_open`; `qnx/common/mw_qnxd.c` OCB setup | smoke probe 6 | `evidence/phase3_20261215_013852.txt` (EACCES), `_014210_secpol.txt` (EPERM) |
| `io_close_ocb` liveness (rescue_aid gone → AI_GONE) | `qnx/arbiterd/arbiterd.c:steer_close` | smoke `rescue_kill` run | `evidence/phase3_20261215_013852.txt` |
| `shm_open(SHM_ANON)` | `qnx/plantd/plantd.c:shm_setup` | smoke | `evidence/phase3_20261215_013852.txt` |
| `shm_create_handle(... SHM_CREATE_HANDLE_OPT_NOFD)` bound to the client PID | `qnx/plantd/plantd.c:plant_devctl` | smoke | same |
| `mmap_handle_pid()` | `qnx/common/mw_qnxd.c:mw_qx_plant_open`; breakout probe in `qnx/rescue_aid/rescue_aid.c:run_probes` | smoke | same |
| `shm_revoke()` on close | `qnx/plantd/plantd.c:plant_close` | smoke (plantd logs revoke calls) | same |
| `procmgr_ability()` jail + 7 breakout probes | `qnx/rescue_aid/rescue_aid.c:jail`, `run_probes`; `qnx/common/mw_qnxd.c:mw_qx_drop` | `rescue_aid --probe` in the smoke | `evidence/phase3_20261215_013852.txt` |
| secpol policy | `qnx/secpol/mindwire_policy.txt` → `build/secpol/mindwire_policy.bin` | `MW_SECPOL=1 scripts/qnx_phase3_smoke.sh` | `evidence/phase3_20261215_014210_secpol.txt` |
| `SCHED_SPORADIC` (rescue_aid 16/10, 4 ms per 20 ms) | `qnx/rescue_aid/rescue_aid.c:jail` | smoke `cpu_hog` run | `evidence/phase3_20261215_013852.txt`, `docs/HANDOFF.md` |
| `timer_create` + `SIGEV_PULSE` + `TIMER_PRECISE` (1 kHz) | `qnx/common/mw_qnxd.c:mw_qx_timer_start` | smoke timing lines | same |
| `_NTO_CHF_FIXED_PRIORITY` channels | `qnx/arbiterd/arbiterd.c:main`, `qnx/plantd/plantd.c:paths_setup`, `qnx/rescue_aid/rescue_aid.c:jail` | smoke | same |
| `ClockCycles()` gap stats | `qnx/common/mw_qnxd.c:mw_qx_gap_tick`, `qnx/arbiterd/arbiterd.c:main` | timing lines on 7002 | same |
| `posix_spawn()` + `waitpid()` respawn | `qnx/supervisord/supervisord.c:spawn_proc`, `monitor` | smoke `rescue_kill` | same |
| slog2 evidence chain head | `qnx/arbiterd/arbiterd.c:evlog_open`, `evlog_head` | `slog2info -b mw_evidence`; `scripts/check_evhead.py` | `evidence/phase3_20261215_023917_secpol.txt` |
| tracelogger kernel trace | `scripts/qnx_trace_ab.sh`, `scripts/trace_analyze.py` | `tracelogger -w`, `traceprinter -f` | `evidence/phase5/trace/` |

## Design decisions

- **`_NTO_CHF_FIXED_PRIORITY` on the arbiter's IPC pool.** The pool runs at a fixed priority of 20. That is above
  every client (19 and below) and below io-sock (21). A client cannot pull the pool's priority around by sending to
  it. The control threads (65, 64) never send to or wait on the pool. They read lock-free latest-proposal slots, so
  a slow or hostile client cannot stall the control loop through priority inheritance (`docs/ARCHITECTURE.md`).
- **`SCHED_SPORADIC` for rescue_aid.** The planner gets 4 ms per 20 ms at priority 16 and drops to 10 when its
  budget runs out. A runaway planner cannot starve the 1 kHz loops, and it is still scheduled (`docs/HANDOFF.md`,
  `qnx/rescue_aid/rescue_aid.c`).
- **The detector only needs small corrections.** The plant has road crown (−0.06 m/s², `lib/mw_plant.c`) and wind
  gusts. A present driver corrects for them, so an alert driver keeps steering slightly even on a straight road.
  MINDWIRE needs no big manoeuvres to see that someone is driving. When the corrections stop, the score drops.

## War stories

Each one has a reproducer or a check, and a fix, except F5 (open).

1. **F1: DRIVER_STALE while the driver was steering.** driver_detd stamped a wheel sample one tick ahead of the
   stepped tick. The unsigned age wrapped, so the input looked stale and Q1 fired. Reproducer: `make repro-drv-stale`.
   Fix: signed serial-number age in `lib/mw_driver.c`; `tests/test_f1_sample_ahead.c`. Live: 0 events in 6 worlds
   (`evidence/phase5/fix/f1_counts.txt`).
2. **F2: a slow handback gesture was absorbed by a stale gesture timer.** Reproducer: `make repro-handback-slow`.
   Fix: 7 lines in `core/mw_core.c:purposeful_step`; `tests/test_f2_handback.c` (28/28; 543 of 568 checks fail on the
   unfixed core, `evidence/phase5/fix_f2_test_on_unfixed.txt`).
3. **sshd secpol lock-out.** Under a policy, sshd moves its pre-auth child to a derived type. With no
   `derive_type ... privsep` rule, every new login died (`unable to resolve privilege separation type`). The first
   recovery was a QEMU restart. Fix: the rule, plus a ControlMaster SSH session opened before every push
   (`docs/PHASE3_NOTES.md`).
4. **Spawn priority against the policy's cap.** supervisord ran at 18. Its children started at 18, above the
   priority the policy locks for `rescue_t`, so the spawn was refused. Fix: spawn at 10; each daemon sets its own
   priority (`docs/PHASE3_NOTES.md`).
5. **`setgroups()` is checked as SETGID.** The jail failed closed (`rescue_t lacks ability SETGID(0)`):
   `setgroups(0, NULL)` counts as setgid 0. Fix: `setgid:0,1000` allowed in the root domain
   (`docs/PHASE3_NOTES.md`).
6. **Stamp-ahead.** When the control thread ran late, a fresh proposal could be stamped a few ticks ahead of the
   tick being stepped. Discarding it raised DRIVER_STALE. Fix: up to 50 ticks ahead counts as age 0
   (`RX_AHEAD_MAX`), and the drive script checks "no question while the driver is still driving"
   (`docs/PHASE3_NOTES.md`).
7. **The old actuator command in a new world.** The command parked after a stop (unlock + eCall) was applied to the
   next world at tick 0. Fix: plantd takes an arbiter command only if its tick is in the current world and at most
   10 ticks old (`ACT_MAX_LAG_TICKS`). The smoke checks "no body state carried over from the last world".
8. **The `:Z` relabel.** Two CBMC containers shared one bind mount. Podman's `:Z` relabels the mount for the newest
   container only, so the older one lost access mid-run and three proof groups were lost. Fix: `:z` (shared label),
   one proof container at a time, `--memory=5g`.
9. **Today's scenario-reset hold.** In the host sim, a `ctl scenario` reset left the new world running before any
   wheel sample arrived. Check: `scripts/check_reset_hold.py` (`evidence/phase5/a1_reset_hold_check.txt`). Fix:
   `host/sim/mw_hostsim.c:apply_ctl` holds the new world at tick 0 until the first wheel sample, as plantd does.
10. **F5: the classical detector on human driving.** In the human-in-the-loop session (one driver, mouse as the
   steering wheel, 9.2 min), the classical detector raised 16 questions the driver did not need, lost input raised
   2 more, and 1 of 8 probes passed (`evidence/gonogo_20261215_204337.txt`). The detector is not yet validated on
   human driving. Split at its 11 NEW TEST resets, the drive has 12 worlds: one probe was cut off by a reset before
   its question, and gonogo.py matched its slot to a question the score raised in the next world, so per world it is
   7 probes asked (1 passed) and 17 score-triggered questions (`evidence/phase5/drive1_segments.txt`). Next step:
   tune the detector on real steering-wheel data. The safety arbiter does not depend on the detector. Open, no fix.

## Limitations

The short list is below. The full text is in [`docs/LIMITATIONS.md`](docs/LIMITATIONS.md).

- Timing is QEMU/KVM on a desktop, not ECU WCET.
- The Ed25519 evidence key lives in RAM, not in an HSM.
- Chain tail: records signed in the last second before a crash are not covered by the slog2 head, and slog2 lives
  in RAM on the same target.
- rescue_aid can change its own runmask (no ability guards it). The trusted daemons keep `default_priv` and drop
  privileges in code.
- The security policy is pushed at runtime and is mutable until reboot. It is not a boot-time policy.
- CBMC: P2g and P5e have no verdict; the trace depth is K = 4; deeper phases rest on the induction.
- `mind_net`: runtime and hooks are in place but no model is trained. The classical score misses automatism.
  `rescue_net` is not trained.
- Data is acted or simulated, not clinical. A mouse or phone stands in for the steering wheel.
- The classical detector is not yet validated on human driving: in one mouse-driven session it raised 16 questions
  the driver did not need (finding F5, `evidence/gonogo_20261215_204337.txt`).

## Build and run

Target: **QNX SDP 8.0, QNX OS 8.0.0** (`uname`: `QNX noname 8.0.0 ... x86pc`), on QEMU/KVM:

```sh
qemu-system-x86_64 -enable-kvm -cpu host -smp 4 -m 1024 -nographic \
  -drive file=disk-qemu.vmdk,if=ide,index=0 \
  -netdev user,id=n0,hostfwd=tcp:127.0.0.1:2222-:22,hostfwd=tcp:127.0.0.1:7001-:7001,hostfwd=tcp:127.0.0.1:7002-:7002 \
  -device virtio-net-pci,netdev=n0
```

Host (Linux, gcc, python3, node 18+):

```sh
make host-test                              # contracts, core, plant, ndjson, sim, phase3, verify, nn, F1, F2
make hostsim verify                         # build/host/mw_hostsim, build/host/mw-verify
source ~/qnx800/qnxsdp-env.sh && make qnx   # qcc: x86_64 and aarch64le daemons + build/secpol/mindwire_policy.bin
scripts/qnx_phase3_smoke.sh                 # live smoke over SSH 2222 + TCP 7001/7002; MW_SECPOL=1 pushes the policy
scripts/judge_check.sh                      # what CI runs: host tests + mw-verify PASS and tamper FAIL on a sample
```

Cockpit (three.js, in the browser):

```sh
cd host/bridge && npm ci && cd ../..
build/host/mw_hostsim --scenario highway_truck &           # or the QNX target on 7001/7002
node host/bridge/server.js                                 # http://127.0.0.1:8080
```

`?fixture=fixtures/qnx_freeze.ndjson` replays the recorded live QNX run with no WebSocket. `&director=1` and
`&split=1` select the views.

Recording a human drive for the go/no-go (ports 17001/17002 when QEMU holds 7001/7002):

```sh
scripts/rec.sh --help                       # what the gate needs
scripts/rec.sh drive1 volunteer_protocol    # drive in http://127.0.0.1:8080, Ctrl+C to stop
python3 scripts/gonogo.py recordings/drive1_<timestamp>.jsonl
```

## Credits

- "Cargo Truck" by J-Toastie (https://poly.pizza/m/Fy3WI3uXNQ), licensed under
  [CC BY 3.0](https://creativecommons.org/licenses/by/3.0/), modified (trailer and emblem removed, smoothed,
  re-oriented). "Sports Car" by Quaternius (CC0).
- three.js (MIT), MediaPipe Tasks Vision and the Face Landmarker model (Apache-2.0), Monocypher 4.0.3
  (BSD-2-Clause or CC0), ws (MIT). See [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).
- Built with AI coding assistants (Claude Code, Gemini/Antigravity), directed and reviewed by the author. Every
  claim links to a file in `evidence/`.

Licence: MIT ([`LICENSE`](LICENSE)).
