Every number below has an evidence file in the [repository](https://github.com/spectre-codes/MindWire); the paths
are in code font. Items marked SYNTHETIC come from scripted drivers, not people.

## Inspiration

Driver monitoring checks two things: eyes on the road and hands on the wheel. A driver in an absence seizure, a
cardiac event or automatism can have both and still not be driving. We wanted a monitor that judges the driver by
how they steer.

## What it does

A present driver makes small, continuous steering corrections, because road crown and wind drift the car. MINDWIRE
scores those corrections. When they stop or turn abnormal, it asks a question the driver answers with the wheel
("ease left"), then a second one. If both fail, it takes authority and brings the car to a stop on the shoulder.
Every decision goes into an Ed25519-signed evidence chain that `mw-verify` checks offline; a copy with one hash
digit flipped fails the check (`evidence/phase3_20261215_013852.txt`). A three.js cockpit shows
the run live, or replays a recorded live QNX run in the browser.

## How we built it

- QNX OS 8.0.0 (SDP 8.0) on QEMU/KVM, built with qcc for x86_64 and aarch64le.
- Separate daemons: plantd (1 kHz world), arbiterd (safety core + evidence), driver_detd (wheel input),
  rescue_aid (jailed planner), supervisord (respawn), telemetryd (7002 stream).
- Resource managers via `secpol_resmgr_attach()`, with per-devctl uid checks. Shared memory via
  `shm_open(SHM_ANON)` + per-client `shm_create_handle()` + `mmap_handle_pid()`, revoked with `shm_revoke()` on
  `io_close_ocb`.
- rescue_aid jailed with `procmgr_ability()` and a secpol policy, scheduled `SCHED_SPORADIC`. The arbiter's IPC
  pool uses `_NTO_CHF_FIXED_PRIORITY`. 1 kHz loops use `timer_create` + `SIGEV_PULSE` + `TIMER_PRECISE`, with
  `ClockCycles()` gap stats.
- The safety core (`core/mw_core.c`) is checked with CBMC, fuzzed with libFuzzer, and checked with the cppcheck
  MISRA addon.
- Host sim (`mw_hostsim`), a Node bridge, and a three.js cockpit with mouse or phone steering.

## Challenges we ran into

- F1: a wheel sample stamped one tick ahead made the input look stale, and Q1 fired while the driver was steering.
  Before the fix: 11 events in 9 live worlds. After: 0 events in 6 live worlds (`evidence/phase5/fix/f1_counts.txt`).
- F2: a slow handback gesture was absorbed by a stale gesture timer. Fixed in 7 lines.
- The secpol policy locked sshd out: no new SSH logins until a `derive_type` rule was added.
- supervisord's spawn priority (18) was above the policy's cap, and `setgroups()` is checked as SETGID
  (`docs/PHASE3_NOTES.md`).
- An old actuator command was applied to the next world at tick 0.
- Podman's `:Z` relabel cut one proof container off mid-run.
- F3: a 400-world scan with the host fault matrix, 5,200 runs (SYNTHETIC): 0 envelope breach ticks, but one world
  crashed into a vehicle after a lane change the core had approved. The core checks only the target lane, not the
  lane the car still straddles after an abort. Open, with a reproducer (`make repro-lc-straddle`). Most other crashes
  in the scan are synthetic drivers leaving the road before any intervention (freeze: 207 crashes, 202 with no
  RMF_START) (`evidence/phase5/fault_matrix_scan400_summary.txt`, `evidence/phase5/fault_matrix_scan400_xtab.txt`).
- F5: in a human-in-the-loop session (one driver, mouse as the steering wheel, 9.2 min of live driving, replay
  bit-identical over 41,429 lines), the classical detector raised 16 questions the driver did not need, lost input
  raised 2 more, and 1 of 8 probes passed (`evidence/gonogo_20261215_204337.txt`). The detector is not yet
  validated on human driving. Split at its 11 NEW TEST resets, the drive has 12 worlds: one probe was cut off by a
  reset before its question, and gonogo.py matched its slot to a question the score raised in the next world, so
  per world it is 7 probes asked (1 passed) and 17 score-triggered questions (`evidence/phase5/drive1_segments.txt`).
  The safety arbiter does not depend on the detector.

## Accomplishments that we're proud of

- Live QNX smoke after the F1/F2 fix: 87/87 checks with no policy and 95/95 with the policy; `mw-verify` 29/29
  from genesis, and copies with one hex digit flipped fail (`evidence/phase3_20261215_013852.txt`,
  `evidence/phase3_20261215_014210_secpol.txt`).
- 50 live QEMU runs: 50/50 shoulder stops, 0 crashes, evidence chain 1,327/1,327 PASS
  (`evidence/phase5/live_matrix_20261215_095736.txt`). With the policy, 10/10 stops and chain 306/306
  (`evidence/phase5/live_matrix_20261215_110202_secpol.txt`).
- 9,086 crafted rescue proposals through validator + arbiter + core: 0 envelope breach ticks
  (`evidence/phase5/adversarial_summary.txt`, SYNTHETIC).
- CBMC: every one-step property group succeeds except P2g and P5e (no verdict). `step_ub` 2,674/2,674. Induction for
  H1-H4 and J. 7 of 8 mutants caught (`evidence/phase5/fix/cbmc_summary.txt`, `evidence/phase5/fix/cbmc_step_ub.txt`).
- libFuzzer (ASan + UBSan), 5 targets: 0 crashes; 2 of the 5 (replay, core_props) were stopped early by a host
  power-off; `core/mw_core.c` line coverage 848/856 (99.07 %) (`evidence/phase5/fuzz/fuzz_summary.txt`).

## What we learned

- Count before you change anything: F1 was found by counting DRIVER_STALE events per live world.
- A pushed security policy can lock you out of your own target. Keep a session open before the push.
- Timing on QEMU/KVM is not WCET. The plantd worst gap was 24.326 ms in one run and 2.064 ms in the next.
  The kernel trace attributed an 8.001 ms arbiterd gap to its own blocking log write
  (`evidence/phase3_20261215_013852.txt`, `evidence/phase3_20261215_014210_secpol.txt`,
  `evidence/phase5/trace/trace_analysis.txt`).

## What's next for MINDWIRE

- Tune the classical detector on real steering-wheel data (F5). Train `mind_net` (the runtime and hooks are in
  place). The classical score misses automatism.
- Train `rescue_net`. Move the evidence key into an HSM. Load the policy at boot. Close the rescue_aid runmask gap.
- Fix F3 (a lane change after an abort mid-lane). Get verdicts for P2g/P5e.
- A real wheel with a torque sensor in place of the mouse or phone, and clinical data in place of acted data.

## Built with

QNX SDP 8.0 / QNX OS 8.0.0, qcc, QEMU/KVM, C11, CBMC, libFuzzer (clang 18), cppcheck 2.13 (MISRA addon),
Monocypher 4.0.3 (Ed25519), Python 3, Node.js + ws, three.js, MediaPipe Tasks Vision, Podman, GitHub Actions/Pages.
Built with AI coding assistants (Claude Code, Gemini/Antigravity), directed and reviewed by the author.

## QNX evidence (short)

- **resource managers + uid checks**: `qnx/common/mw_qnxd.c:mw_qx_rm_attach`, `qnx/arbiterd/arbiterd.c:steer_devctl`. Run: `scripts/qnx_phase3_smoke.sh`. Output: `evidence/phase3_20261215_013852.txt`.
- **shm handles + revoke**: `qnx/plantd/plantd.c:shm_setup`, `plant_devctl`, `plant_close`. Run: `scripts/qnx_phase3_smoke.sh`. Output: `evidence/phase3_20261215_013852.txt`.
- **jail + 7 breakout probes, SCHED_SPORADIC**: `qnx/rescue_aid/rescue_aid.c:jail`, `run_probes`. Run: `scripts/qnx_phase3_smoke.sh`. Output: `evidence/phase3_20261215_013852.txt`.
- **secpol policy**: `qnx/secpol/mindwire_policy.txt`. Run: `MW_SECPOL=1 scripts/qnx_phase3_smoke.sh`. Output: `evidence/phase3_20261215_014210_secpol.txt`.
- **1 kHz pulse timer, ClockCycles**: `qnx/common/mw_qnxd.c:mw_qx_timer_start`, `mw_qx_gap_tick`. Run: `scripts/qnx_phase3_smoke.sh`. Output: `evidence/phase3_20261215_013852.txt`.
- **respawn**: `qnx/supervisord/supervisord.c:spawn_proc`, `monitor`. Run: `scripts/qnx_phase3_smoke.sh` (its `rescue_kill` step). Output: `evidence/phase3_20261215_013852.txt`.
- **slog2 chain head**: `qnx/arbiterd/arbiterd.c:evlog_head`. Run: `slog2info -b mw_evidence`. Output: `evidence/phase3_20261215_023917_secpol.txt`.
- **kernel trace**: `scripts/qnx_trace_ab.sh`, which runs `tracelogger -w`. Output: `evidence/phase5/trace/trace_analysis.txt`.
- **offline evidence check**: `tools/mw-verify/mw_verify.c` (`make verify`). Run: `scripts/judge_check.sh`. Output: `evidence/phase5/b5_ci_dryrun.txt`.
