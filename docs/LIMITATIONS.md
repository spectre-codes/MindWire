# MINDWIRE limitations

Stated so nobody has to find them.

## Platform and timing
- **QEMU/KVM, not ECU WCET.** Every timing number comes from QNX OS 8.0.0 on QEMU/KVM (4 vCPU) on a desktop host.
  Worst-case gaps vary from run to run: plantd worst 24.326 ms with no policy and 2.064 ms with the policy in the
  fix-pass smoke (`evidence/phase3_20261215_013852.txt`, `evidence/phase3_20261215_014210_secpol.txt`). They are not a
  worst-case execution time and say nothing about a real ECU.
- The kernel trace explains one 8.001 ms arbiterd gap under load as the control thread's own blocking log write to
  devb-eide (finding F4, not fixed: `evidence/phase5/trace/trace_analysis.txt`, `docs/PHASE5_NOTES.md`).

## Evidence chain
- **The Ed25519 key is in RAM, not in an HSM.** arbiterd generates it at start and wipes it at shutdown. A
  compromised target could sign anything while it runs.
- **Chain tail.** A capture cut at the tail is detected through the shutdown line, the devctl count, and the slog2
  chain head written every second (`evidence/phase3_20261215_023917_secpol.txt`). Still open: records signed in the
  last second before a crash with no shutdown line. slog2 lives in RAM on the same target, so it does not survive a
  reboot and shares arbiterd's trust domain.

## Isolation
- **rescue_aid runmask gap.** No ability guards a thread that changes its own runmask, so rescue_aid can move
  itself off CPU 3. `SCHED_SPORADIC` and the priority cap still bound it.
- **Trusted daemons keep `default_priv`** under the policy and drop privileges in code (`mw_qx_drop`). Only
  rescue_aid is fully typed and jailed.
- **The policy is pushed at runtime** (`secpolpush`) and stays mutable until reboot. It is not a boot-time policy
  built into the image. `allow_attach default /...` also gives type-0 non-root processes PATHSPACE.

## Proofs (CBMC on `core/mw_core.c`)
- **P2g** (RESCUE lateral-accel bound) and **P5e** (AEB ⇔ predicted collision): no verdict within the budget
  (64-bit nonlinear arithmetic).
- **Trace depth K = 4** from init (K = 5: no verdict in 10 min). Within 4 steps only NORMAL/ASK1 occur. Deeper phases
  rest on the induction: H1-H4 and J hold on every execution from init, for what H1-H4 and J state, not for every
  property.
- Non-interference mode 1: no verdict; modes 2-3 not run. Mutant m8 survives its H2 run.
- The proofs cover the core's C code under CBMC's model. They do not cover the compiler, QNX, the plant model or
  the hardware.

## Detection
- **mind_net:** runtime (`lib/mw_nn`) and hooks are in place, but no model is trained. The classical score
  misses the automatism pattern (`docs/HANDOFF.md`).
- **rescue_net** is not trained. The classical planner (`lib/mw_planner`) drives the rescue.
- In the host fault matrix, a freeze reached RMF in 41 of 84 synthetic worlds. In the other 43, the car left the
  lane first, because those synthetic worlds have no lane keeping before RMF
  (`evidence/phase5/fault_matrix_summary.txt`).
- Finding F3: a lane change after an abort mid-lane is checked against one lane only. In the 5,200-run scan, one
  world crashed into a vehicle after such an approved lane change (`evidence/phase5/fault_matrix_scan400_summary.txt`,
  `docs/PHASE5_NOTES.md`). Not fixed.
- **Finding F5: the classical detector is not yet validated on human driving.** In one human-in-the-loop session
  (one driver, mouse as the steering wheel, 9.2 min of live driving, replay bit-identical over 41,429 lines), it
  raised 16 questions the driver did not need, lost input raised 2 more, and 1 of 8 probes passed
  (`evidence/gonogo_20261215_204337.txt`). Split per world at the 11 NEW TEST resets, it is 7 probes asked (1
  passed) and 17 score-triggered questions, because one probe was cut off by a reset
  (`evidence/phase5/drive1_segments.txt`). Next step: tune the detector on real steering-wheel data. The safety
  arbiter does not depend on the detector.

## Data and input
- **Acted and simulated data, not clinical.** No patient data, no seizure recordings. Freeze, automatism and other
  patterns are scripted (SYNTHETIC) or acted.
- **A mouse or phone stands in for the steering wheel.** There is no torque sensor and no real vehicle.
- The camera check (MediaPipe) is optional and local. MINDWIRE's decision does not depend on it.
