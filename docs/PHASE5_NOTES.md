# MINDWIRE Phase 5 notes: proof and polish (Track A, Dec 14 2026)

Scope rules for this phase:
- Phase 5 adds files in `proofs/`, `fuzz/`, `tools/`, `scripts/`, `docs/`, `evidence/` and `site/`, plus new Makefile targets.
- `core/`, `include/`, `lib/`, `qnx/` logic, `host/web/` and `host/bridge/` are frozen. A defect found in frozen code is written up here with a reproducer and is not fixed.
- Exception: the **fix pass** (Dec 15, last section) was the one pass allowed to edit `lib/` and `core/`, for F1 and F2 only.
- All timing figures are QEMU/KVM measurements (4 vCPU on the dev host, host jitter included), never bare-metal WCET.

## Item 1: live QEMU session with the Phase 4 binaries

**Status.**
- Every Phase 4 item that had not yet run on the target has now been observed live, with and without the secpol policy.
- All Phase 3 checks pass again, with one exception: "no question while the driver is still driving". It failed in all three runs, together with a dependent check in two worlds. The cause is **finding F1** below: a defect in frozen driver_detd / `lib/mw_driver` code. It is not caused by the Phase 4 changes, and it also appears in 3 Phase 3 captures from Dec 11.

### What ran
QNX 8.0.0 on QEMU/KVM. Root SSH on 127.0.0.1:2222, TCP 7001/7002 forwarded. The world is pinned with `MW_SEED` 445397932 (= `mw_hostsim --seed 445397931`).

| # | Run | Script | Policy | Evidence | Smoke result |
|---|---|---|---|---|---|
| 0 | `make qnx` | | | `evidence/phase5/item1_make_qnx.log` | nothing to rebuild, exit 0 |
| 1 | baseline: Phase 4 binaries, **unmodified** Phase 3 smoke | `2f40ba2` version | none | `evidence/phase3_20261214_212803.txt` (+ `_telemetry.ndjson`) | 54 CHECK lines, 3 FAIL (2 × F1, and the "live runs" roll-up) |
| 2 | extended smoke | `ed4b18b` | none | `evidence/phase3_20261214_214000.txt` (+ `_telemetry.ndjson`, `_evidence.pub`) | 87 CHECK lines, 3 FAIL (F1 × 2 lines, roll-up) |
| 3 | extended smoke, `MW_SECPOL=1` | `ed4b18b` | **pushed, id 1d6c7632** | `evidence/phase3_20261214_214334_secpol.txt` (+ `_telemetry.ndjson`, `_evidence.pub`) | 95 CHECK lines, 4 FAIL (F1 × 3 lines, roll-up) |

- **Summary file:** `evidence/phase4_live_20261214_214722.txt` (`scripts/live_summary.py`). It has the pass/fail of every check per run and every timing figure, labelled QEMU.
- `make host-test` passed inside every run.
- **The run order is forced by the policy.** The policy lives in RAM and only a QEMU restart removes it, so both no-policy runs had to come first. **QEMU was not restarted after run 3: the MINDWIRE policy is still in force on the target** (`secpol -Q` = `policy id:1d6c7632`). Restart QEMU before any no-policy run.
- **Run 1 was checked offline afterwards.** Its script had no Phase 4 checks. Results are in `evidence/phase5/item1_baseline_offline.txt`:
  - The key came from arbiterd's log over SSH and equals `/tmp/mindwire/evidence.pub`.
  - `mw-verify` gave PASS, 37/37 from genesis, `t_ns = tick ms (arbiterd)`.
  - arbiterd's last log line, read on the target: `stopping: 37 evidence records signed; secret key wiped`, which equals the 37 records in the capture.

### Smoke script extension (permanent, `scripts/qnx_phase3_smoke.sh`)
New steps, each a CHECK line:

| Step | Checks |
|---|---|
| 1 | `make qnx-tools` (new: `tools/mw-pubkey`, below) |
| 3 | `/tmp/mindwire/evidence.pub` is removed before start, so a stale key file cannot pass |
| 3k | `scp` of `evidence.pub` (saved as `evidence/phase3_<stamp>_evidence.pub`): 64 hex digits; the same key as arbiterd's log line; the same key over devctl 0x45 (alg 1 = Ed25519 over the hash); the evidence node refuses uid 1000 |
| 5a/5b | probes 1 and 6, strictly: EACCES without the policy, EPERM with it, both ways (direct and via supervisord's handle). The 7/7 check accepts either errno. |
| 7k | the key is unchanged after the runs (no new arbiterd key); devctl records-signed count; every daemon stops on `slay supervisord`; arbiterd logs `secret key wiped`, and its signed count is kept for step 8 |
| 8 | `proc` lines alone through the schema; `build/host/mw-verify --pubkey <.pub>` on the capture must PASS with `t_ns = tick ms (arbiterd)`; a forced `--t-ns tick1` must FAIL; three copies with one hex digit flipped in the middle record's `hash`, `sig` and `prev_hash` must each FAIL with a diagnostic naming that line; the **QNX x86_64 `mw-verify` on the target** must PASS the capture and FAIL the sig copy; `scripts/check_capture.py`: every event line has its evidence record (same index, tick and code), every record has its event, and the capture runs from genesis and holds exactly the number arbiterd says it signed |

`scripts/qnx_phase3_drive.py` gains these checks:
- the `proc` table is the line right after `hello`, with the 6 MINDWIRE processes running
- rescue_kill: rescue_aid goes dead → respawning → running, the dead line names the killed pid, and the new pid comes with restarts + 1
- cpu_hog: hogd running, then dead after `cpu_hog_off`
- arbiterd never restarted, so there is one chain and one key
- every DRIVER_STALE is classified as F1 or not, by its values

New helpers:
- `scripts/check_capture.py`
- `scripts/evidence_tamper.py`: changes exactly one byte, and checks that before writing
- `scripts/live_summary.py`

### Results of the Phase 4 checks (runs 2 and 3; run 1 offline where stated)
| Check | No policy (run 2) | Policy (run 3) |
|---|---|---|
| `evidence.pub` = arbiterd log key = devctl 0x45 key, alg 1 | PASS (`7554…c622`) | PASS (`fb42…afef`) |
| devctl records signed: at start / after the runs | 0 (at 3k) / 39 | 0 / 34 |
| evidence node, uid 1000 | refused: EACCES (`Permission denied`) | refused: EPERM. secpolmonitor: `type default lacks ability CHANNEL_CONNECT(12) (mw_evid_t) as non-root` |
| probe 1 / probe 6, direct and via supervisord | EACCES / EACCES both ways (run 1 also EACCES) | EPERM / EPERM both ways |
| proc table right after hello, 6 running | PASS (line 2) | PASS (line 2) |
| rescue_kill proc lines | dead (pid 2826264) → respawning (pid 0) → running (pid 3674114, restarts 1). The dead line arrived 15 ms after the ctl was sent and running 1,520 ms later (host wall clock, QEMU; the respawn delay is 1.5 s) | the same sequence; 19 ms / 1,520 ms |
| hogd proc lines | running → dead | running → dead |
| proc lines through the schema | 6 lines, 0 errors (the full capture also passes) | 6 lines, 0 errors |
| arbiterd never restarted | PASS | PASS |
| all daemons stop; `secret key wiped` at shutdown | PASS, `stopping: 39 evidence records signed; secret key wiped` | PASS, 34 |
| `mw-verify` (host) | PASS 39/39, index 0..38 from genesis, `t_ns = tick ms (arbiterd)` | PASS 34/34, 0..33 |
| forced `--t-ns tick1` | FAIL, exit 1: every record gives "hash does not match" | FAIL, exit 1 |
| one `hash` hex digit flipped (line 3244, index 19) | FAIL: `index 19: hash does not match the record`, then `index 20: chain break` | FAIL (line 2885) |
| one `sig` hex digit flipped | FAIL: `index 19: bad Ed25519 signature` | FAIL |
| one `prev_hash` hex digit flipped | FAIL: `index 19: chain break: prev_hash is not the previous record's hash` | FAIL |
| `mw-verify` built for QNX x86_64, **on the target** | capture PASS; sig copy FAIL | the same |
| event ↔ evidence one to one | 39 / 39 | 34 / 34 |
| from genesis, records = arbiterd's signed count (nothing cut off at the tail) | 39 = 39 | 34 = 34 (run 1: 37 = 37) |

The Phase 3 policy checks all passed again in run 3:
- a new SSH login after the push
- supervisord in `supervisord_t` and rescue_aid in `rescue_t`
- `secpol_resmgr_attach` applied on 5/5 paths
- channel MAC: driver_t may reach steer; hogd_t, with the same uid, is refused
- probes 7/7 both ways

The other Phase 3 checks passed in all three runs:
- host gates, deploy, uids, 7/7 probes both ways
- the rescue in every world: two questions, then RMF, an R79 lane change (freeze and cpu_hog), stopped on the shoulder, no crash, no body state carried over, live phone input
- AI_GONE + FALLBACK + respawn + plantd revoke on rescue_kill
- 1,000 ticks/s with 0 late ticks during the hog
- the schema

The exceptions are F1's check, and "first question within 15 s of the freeze" in two worlds where F1's question came before the freeze.

### Timing (QEMU/KVM, not bare-metal WCET)
| Run | plantd 1 kHz worst / p99 / >2 ms | arbiterd worst / p99 / >2 ms | driver_detd worst / >2 ms | cpu_hog | AI_GONE after the kill tick |
|---|---|---|---|---|---|
| 1 | 19.316 / 1.200 ms / 24 | 13.550 / 1.190 ms / 21 | 16.336 ms / 13 | 1,000 ticks/s over 46.1 s, 0 late; longest state-line gap 20 ms | 2 ms |
| 2 | 3.537 / 1.190 ms / 10 | 15.332 / 1.190 ms / 10 | 15.669 ms / 12 | 1,000/s over 47.0 s, 0 late; 19 ms | 11 ms |
| 3 | 22.698 / 1.130 ms / 16 | 15.688 / 1.130 ms / 14 | 22.738 ms / 11 | 1,000/s over 46.1 s, 0 late; 19 ms | 6 ms |

- Each run has 130,000-140,000 gaps per loop.
- In every run arbiterd reported plant read fails 0, rack errors 0, events dropped 0, and stamped ahead 0 (max 0 ticks).
- The worst gaps exceed Phase 3's (5.6 ms) and are reported as measured. No cause was established. During run 1 the host also compiled (`make qnx-tools`, the reproducer); during runs 2 and 3 it was only lightly loaded from this session.
- The freeze timeline matched the host reference to the millisecond whenever F1 did not interfere: run 2's freeze world gave Q1 13.1 s, RMF 18.1 s and stopped 43.1 s after the freeze, equal to `mw_hostsim`.

### Finding F1: a wheel sample stamped ahead of the stepped tick raises DRIVER_STALE + Q1 while the driver steers (FIXED in the fix pass, Dec 15)
**Fixed** in `lib/mw_driver.c` (candidate 2 below, with arbiterd's 50-tick window). Live after the fix: 0 F1 events in 6 worlds. See "Fix pass: F1 + F2". The text below is the Dec 14 write-up, unchanged.
- **Where.**
  - `qnx/driver_detd/driver_detd.c`, `handle_line()`: `mw_drv_wheel(&G.drv, G.ps.tick, ...)` stamps the sample with the newest plant tick T.
  - `loop()`: after a late wake-up it catches up with `mw_drv_step(t)` for t = T-n+1 .. T (`STEP_CATCHUP` 20).
  - `lib/mw_driver.c`, `mw_drv_step()`: only t % `MW_DRV_PROP_MS` (10) == 0 builds a proposal. `age = tick - d->sample_tick` is `uint32_t`, with no guard for a sample newer than the tick. When the proposal tick t0 < T, the age wraps and saturates at 1,000,000, `fresh` = 0, and `MW_DRV_F_INPUT_VALID` is cleared.
  - `core/mw_core.c:346` then sets `drv_ok` = 0, and `:815` raises `MW_EV_DRIVER_STALE | MW_EV_Q1_START` in NORMAL.
- **Signature in the event values:** `[driver_age 0, sample_age 1000000, alive 1, flags 268|270]`. The proposal itself is fresh. It reports its own sample as 1,000,000 ms old. Flags 268 = PHONE|FACE|EYES without INPUT_VALID (270 adds SCORE_VALID). **All 16 DRIVER_STALE events in the 13 live captures carry this signature** (Dec 11: 5; Dec 14: 11).
- **Conditions.** All of these in one driver_detd loop iteration:
  - the link is polled (every 2nd loop)
  - a wheel line is read (50 Hz from the drive script)
  - the plant tick moved by n ≥ 2 since the last step
  - a multiple of 10 lies in T-n+1 .. T-1
- **Not affected:** `lib/mw_sim` and mw_hostsim. They step one tick at a time and stamp with that tick, so the host reference never shows this.
- **Reproducer:** `make repro-drv-stale` (`tools/repro/drv_future_sample.c`, the unmodified lib/core objects; output in `evidence/phase5/item1_repro_drv_stale.txt`). The program exits 0 when the defect reproduces.
  - Part 1: `mw_drv_wheel(2761)` then `mw_drv_step(2760)` gives flags 268, sample age 1,000,000, INPUT_VALID clear.
  - Part 2: the host reference (`lib/mw_sim`, the smoke's world, the wheel moving the whole time):
    - untouched: no DRIVER_STALE and no question to tick 3,500
    - with one sample stamped one tick ahead at tick 2760: DRIVER_STALE and Q1_START at exactly 2760, values `[0,1000000,1,268]`, the live signature
- **Live counts.**
  - Today: 11 F1 events in 9 worlds (`evidence/phase5/item1_f1_outcomes.txt`). 8 came while the test driver was still moving: the open-loop motion happened to answer 6 of those questions; 1 was **failed while the wheel still moved** (run 3 freeze: Q1 2221, Q1_FAIL 3721, freeze 4001, then Q2, and RMF at 7221); 1 was still open at the freeze. 3 came after the freeze.
  - 5 of the 9 worlds had their rescue timeline moved earlier by F1. The 3 cpu_hog worlds had none.
  - Dec 11 captures: `230207_secpol` 1, `230729_secpol` 1, `231538` 3, the other 7 none.
- **Effect.**
  - A spurious question while the driver is steering. The core behaves exactly as its contract says for the proposal it was given, so this is not a P1-P8 violation.
  - It raises the false-question rate.
  - With a driver who does not answer, as the open-loop test driver does here, it can open the R79 path early: two failed questions are still required before RMF.
  - It is relevant to any claim about nuisance interventions, and to the demo timeline.
- **Erratum to `docs/PHASE3_NOTES.md` decision 4.** Run `231538` was attributed there to arbiterd discarding stamped-ahead proposals. Its three DRIVER_STALE events have `driver_age_ms` = 0 and sample age 1,000,000, which is F1. A discarded proposal would show a growing `driver_age_ms` instead. The RX_AHEAD change may still be right on its own (arbiterd counts stamped-ahead proposals), but stamped ahead was 0 in all three runs today, and F1 still fired. The Phase 3 runs that passed this check passed by chance.
- **Candidate fixes**, for the owner of the frozen code (not applied):
  1. driver_detd stamps the sample with the first tick its catch-up steps (`stepped_tick + 1`), or reads the link after stepping.
  2. `mw_drv_step` treats a sample ahead of the tick (age ≥ 2^31) as age 0.
  3. A `test_sim` / `test_phase3` case that steps a catch-up after a sample stamped ahead, as the reproducer does.

### New files and targets
| File / target | What |
|---|---|
| `tools/mw-pubkey/mw_pubkey.c`, `make qnx-tools` | QNX only (x86_64, aarch64le; `DWARN`, 0 warnings): reads arbiterd's key, alg and signed count over the read-only devctl 0x45. It is a second channel for the key, besides `evidence.pub` |
| `tools/repro/drv_future_sample.c`, `make repro-drv-stale` | F1 reproducer (host, unmodified lib/core objects) |
| `scripts/check_capture.py` | event ↔ evidence one to one; from genesis, records = arbiterd's signed count |
| `scripts/evidence_tamper.py` | a copy with exactly one hex digit of one evidence field changed |
| `scripts/live_summary.py` | smoke logs → one summary with PASS/FAIL per check and QEMU-labelled timing |
| `scripts/qnx_phase3_smoke.sh`, `scripts/qnx_phase3_drive.py` | the Phase 4 checks above (permanent) |

### Limits (stated, not hidden)
- **Key trust.** The `.pub` file, arbiterd's log and the devctl all come from the same target over SSH, a channel independent of the 7002 capture. They agree, but a compromised target could lie consistently. The checks prove integrity relative to the key arbiterd published, not a hardware-rooted identity.
- **The tail check depends on arbiterd's own counter** (the shutdown log line and the devctl). It shows that the capture holds every record arbiterd signed while it ran.
- **The live tamper test flips 3 hex digits of one record per run**, plus one wrong t_ns convention. Exhaustive single-bit coverage is the host test (`test_verify`, 12,338 tampers, Phase 4).
- **The devctl's uid check was tried with root (allowed) and uid 1000 (refused) only.** uid 1004 (telemetryd's) was not tried from the shell.
- **The drive script's wheel is open-loop.** It does not try to answer questions, so "answered" and "failed" for an F1 question describe this test driver, not a person.
- Track B's `test_nn --vectors` did not run: `include/generated/` does not exist yet.
- **The secpol policy is still pushed on the running target** (see above).

### Commands
```
source ~/qnx-hackathon/qnx800/qnxsdp-env.sh && make qnx qnx-tools
MW_PYTHON=/tmp/mwvenv/bin/python scripts/qnx_phase3_smoke.sh              # QEMU up, no policy loaded
MW_SECPOL=1 MW_PYTHON=/tmp/mwvenv/bin/python scripts/qnx_phase3_smoke.sh  # pushes the policy (RAM until QEMU restarts)
make repro-drv-stale                                                       # F1 reproducer, host only
build/host/mw-verify --pubkey evidence/phase3_<stamp>_evidence.pub evidence/phase3_<stamp>_telemetry.ndjson
scripts/check_capture.py evidence/phase3_<stamp>_telemetry.ndjson --signed <N from arbiterd's shutdown line>
scripts/live_summary.py evidence/phase4_live_<stamp>.txt evidence/phase3_<run>.txt ...
```

## Item 2: CBMC on core/mw_core.c (Dec 14)
**Full write-up, property table and method: `docs/PROOFS.md`.**
- Evidence: `evidence/phase5/cbmc_*.txt`, one file per run, with command, versions, core md5, output, wall time, RSS. `cbmc_summary.txt` has one line per run.
- Core unchanged (md5 `ec9b3c04…`). Nothing in `core/`, `include/` or `lib/` was edited.
- All runs: CBMC 5.95.1 (MiniSat) in the `mw-verify-tools` image (`tools/Containerfile`, Ubuntu 24.04 + cbmc, clang 18 + compiler-rt, cppcheck, emscripten).

### What ran and the numbers
| Harness | What | Result |
|---|---|---|
| STEP (2a), one step from any S state, any `mw_core_in_t` | 10 property groups | P1 (3), P2a-f (6), P3a-k (11), P4a-e (5), P5a-d (4), P5f-h (3), P6/P7 (4), O1-O10 (10), S-base + S-ind (10): **all VERIFICATION SUCCESSFUL**, 5.4-80.3 s per group, <= 1.0 GB RSS |
| STEP | P2g (RESCUE lateral-accel bound), P5e (AEB <=> predicted collision) | **no verdict within the 60 min budget (64-bit nonlinear arithmetic)**. Attempts: both inside the 25 min monolithic run (no verdict). P2g: one 330 s Z3 attempt (VERIFICATION ERROR). P5e: never run alone, because its group run was lost to the environment failure below. Not re-run per the wrap-up plan. The cause is presumed, not measured |
| VALIDATORS (P8) | exact-size heap objects, any bytes, any `n_lanes` | **SUCCESS**: 13 properties (P8a-d both validators + 3 helper checks), 4.2 s |
| INDUCT (history) | base: J after init; step: one step from any J state with tick += 1 | **SUCCESS**: H1-H4 (9) in 17.2 s, J-base + J-ind (11) in 201.3 s, so H1-H4 hold on every execution from init by induction |
| TRACE (2b) | BMC from init, depth K, H1-H4 + J (20 properties) on every step, 10 min cap per K, 4 GB | **K reached = 4**: K=1-4 SUCCESS in 13.6 / 15.5 / 29.9 / 40.9 s (RSS 0.6 -> 3.1 GB). K=5: no verdict (10 min cap, exit 124, 4.1 GB). Within 4 steps only NORMAL/ASK1 occur, so the deep phases rest on the induction |
| NONINT mode 1 (P2) | DRIVER: the rescue side cannot change authority or command | **no verdict** within the 15 min cap (900 s, exit 124, 2.3 GB). Modes 2-3 **not run** |
| STEP `step_ub` | automatic memory/UB checks of the core, one step | **not run** on Dec 14 (lost to the environment failure below). **Run in the fix pass on the fixed core: SUCCESS, 2,674/2,674** (see "Fix pass") |
| Mutants (2c) | 8 copies under `proofs/mutants/gen/`, each run only against a property that passes on the real core | **7 of 8 caught**: m1 P1b, m3 P6a and H3, m4 P3a and H2, m5 P8b, m7 P4a (counterexamples in 0.2-208 s). **m8 survived** its H2 run (see Findings) |
| native self-test | the same property/invariant code under gcc, 4 x 3M random ticks (not a proof) | 0 failures, every phase reached |

### Findings
- **F2 (FIXED in the fix pass, Dec 15; was: frozen core, not fixed): a slow handback gesture can be absorbed by a stale gesture timer.**
  - Reproducer: `make repro-handback-slow`.
  - A 200 mrad gesture at 100 mrad/s hands back 600 ms after it starts from rest, but never (2,000 ms) after a 1 ms +80 mrad/s twitch the other way.
  - Impact: safety-relevant, low severity. No unsafe command results; the driver's override is delayed for slow gestures, not blocked for normal ones (> 120 mrad/s).
  - The core needs a fix, or P4's wording must be narrowed, before P4 is claimed unconditionally. Details: `docs/PROOFS.md`, P4 section.
- **Environment failure (proof infrastructure, not the core).** Two CBMC containers ran at once on the same tree. Podman's `:Z` gives the bind mount a label private to the newest container, so the older container lost access mid-run (`Permission denied`). Lost: the `step_P5` group (log stops 3 s in) and the `spec`, `ub`, `P2g` groups after it. Rule since then: one CBMC container at a time, `--memory=4g`.
- **Spec corrections (the core was right each time):**
  - ASK2 -> RMF_STOPPING and RMF_HOLD -> RMF_STOPPED can happen within one tick. The first was found by the self-test, the second by a CBMC counterexample; the second is pinned by the new P3k.
  - The first J was not inductive (unbounded ghost counters); the counters now saturate at 2^62.
- **m8 survived its H2 run.** In an induction step, a mutant that stops Q1 from setting the first-warning clock still satisfies H2 on that step, because J assumes a correct clock. It breaks J's preservation (J2), which that run did not check (8-run mutant limit). The native self-test with m8 (gcc, seed 1, 3M ticks) fails 2,041,429 checks (P3f, J2; `evidence/phase5/item2_selftest_mutant_m8.txt`). So this run shows only that **H2 alone, one step from J, is not a sufficient check for this kind of defect**; the induction needs J-ind as well.

### Limits (stated, not hidden)
- "Verified, one step | S" covers every reachable state only because S is inductive (`step_S`: S-base + S-ind).
- The history results are induction over two CBMC-checked cases, not a single unbounded CBMC run. They assume tick += 1.
- P4 is verified as one-step lemmas plus a hand-written induction over the gesture ticks. It does not hold for the F2 input.
- P2g and P5e have no CBMC verdict.
  - Other evidence: the existing 3M-tick random property run in `tests/test_core.c` checks P1-P3 and P5-P8 (decel bounds included) on every tick, though not P2g/P5e as stated here.
  - The native self-test evaluates P2g/P5e on 12M random ticks with 0 failures.
  - The Item 3 property fuzzer will also cover them. It has not run yet.
- The group runs check only their selected assertions. "No UB in one step" rests on `step_ub` alone (see the table).
- Results are about CBMC's C semantics of the core on x86_64 LP64. They do not cover qcc's object code, the wrapper, sensors, plant or the rescue AI.

### New files and targets (Item 2)
| File / target | What |
|---|---|
| `tools/Containerfile` | the `mw-verify-tools` image (built once; `make proofs-image`) |
| `proofs/mw_proof.[ch]` | S, every per-tick property, ghost record, J, history properties |
| `proofs/harness_{step,validators,nonint,induct,trace}.c` | CBMC harnesses |
| `proofs/run.sh`, `proofs/summarize.py`, `proofs/check_constants.py` | runner (groups, sweep, mutants), evidence summariser, core-constant mirror check |
| `proofs/selftest.c` | native self-test of the proof library |
| `proofs/mutants/mutate.py` | mutant copies of the core in `proofs/mutants/gen/` (git-ignored, regenerated) |
| `tools/repro/handback_slow_gesture.c`, `make repro-handback-slow` | F2 reproducer |
| `make proofs`, `proofs-trace K=`, `proofs-mutants`, `proofs-selftest` | new Makefile targets |

## Fix pass: F1 + F2 (Dec 15)
The one pass allowed to edit `lib/` and `core/`. Work on branch `fix-f1-f2`; `main` moves only by fast-forward, and only when every gate is green.

### Gates
| Gate | Result | Evidence |
|---|---|---|
| A. F1 fix + test | `tests/test_f1_sample_ahead.c` 17/17; the same test against the unfixed object: 9/17 fail | `evidence/phase5/fix_f1_test_on_unfixed.txt`, `fix_f1_repro_{before,after}.txt` |
| B. F2 fix + test | `tests/test_f2_handback.c` 28/28; against the unfixed core: 543 of 568 checks fail | `evidence/phase5/fix_f2_test_on_unfixed.txt`, `fix_f2_repro_{before,after}.txt` |
| C. `make host-test` | 11 suites, 0 failures (the 9 earlier suites unchanged in every count) | `evidence/phase5/fix/host_test.log`, `evidence/phase5/fix_host_test_diff.txt` |
| C. `make ubsan-test` | exit 0 (core 15,257 checks, ndjson 62) | `evidence/phase5/fix/ubsan_test.log` |
| C. `make -B qnx` | x86_64 + aarch64le daemons, tools, `mindwire_policy.bin`: exit 0, 0 warnings | `evidence/phase5/fix/make_qnx.log` |
| C. CBMC, every run that passed before | all SUCCESS on the fixed core; P4 is now 6/6 with the new P4f | `evidence/phase5/fix/cbmc_*.txt`, `docs/PROOFS.md` "Re-verification after the fix pass" |
| C. 8 mutants | 7 caught, m8 survives its H2 run: the same verdicts as Dec 14 | `evidence/phase5/fix/cbmc_mutant_*.txt` |
| C. `step_ub`, alone | **VERIFICATION SUCCESSFUL**: 0 of 2,674 automatic memory-safety/UB checks failed, one step from any S state; 1,618 s, 2.67 GB, `--memory=5g`, nothing else running | `evidence/phase5/fix/cbmc_step_ub.txt` |
| D. live, no policy | **0 failed checks** (87/87) | `evidence/phase3_20261215_013852.txt` (+ `_telemetry.ndjson`, `_evidence.pub`) |
| D. live, `MW_SECPOL=1` | **0 failed checks** (95/95) | `evidence/phase3_20261215_014210_secpol.txt` (+ `_telemetry.ndjson`, `_evidence.pub`) |

### A. F1: the change
- `lib/mw_driver.c`: a new `sample_age()` replaces `age = tick - d->sample_tick` (uint32, wrapped).
  - It uses the signed (serial-number) difference: at or after the stamp, age as before.
  - 1..`MW_DRV_AHEAD_MAX` (50, in `lib/mw_driver.h`) ticks ahead: age 0, the same window as arbiterd's `RX_AHEAD_MAX`. driver_detd's catch-up (at most 20 steps) puts a sample at most 19 ticks ahead.
  - Further ahead: another world, `MW_AGE_NONE`. The proposal comes out exactly as before (no INPUT_VALID, sample age 1,000,000).
- Nothing else changed: same flags, same score path, no change in `qnx/`.
- **Test** (`tests/test_f1_sample_ahead.c`, in `make host-test`):
  - the live case (stamp 2761, step 2760): flags 269, age 0;
  - the 50/51-tick edge, and across the 2^32 wrap;
  - ordinary ages 0/200/201/2,000,000 ms and "no sample yet", unchanged;
  - every driver_detd catch-up pattern (n = 2..20 x 10 grid phases): 209 proposals, 0 without valid input;
  - in the smoke's host world (`lib/mw_sim`, seed 445397931), one sample stamped one tick ahead: no DRIVER_STALE, no question, and the core output, actuator command, events and accepted proposal are byte-identical to the untouched run on all 3,500 ticks. The one honest difference is the 2770 proposal's sample age (9 ms instead of 10).
- **Reproducer** `make repro-drv-stale`: REPRODUCED (exit 0) before, NOT REPRODUCED (exit 1) after. Kept for the record.

### B. F2: the change
- `core/mw_core.c`, `purposeful_step()`, 7 lines:
  - motion of >= 60 mrad/s against the stored direction, while the wheel is at or behind the gesture's start (deflection <= 0), starts a new gesture that way;
  - the reset (lost input, jerk, reversal > 120 mrad/s) and the handback condition are unchanged;
  - no new state, integer only, `-Wpadded -Wconversion -Wsign-conversion -mgeneral-regs-only` clean.
- Core md5: `ec9b3c04abb2ff1189f2676514cbbc2c` → **`7b78cd18fb85b5f827970d12370f9f9f`** (also in `docs/PROOFS.md`).
- **Test** (`tests/test_f2_handback.c`, in `make host-test`):
  - the reproducer's cases A 600 / **B 600** (was: none) / C 300 / D 600 ms;
  - 720 slow gestures after a twitch the other way: **720/720** hand back (unfixed core: 180/720, only the 121 and 200 mrad/s ones);
  - 142 inputs that must never hand back (tremor, oscillation, jerks, single and double twitches): 142/142 on both cores;
  - residuals R1-R3, identical on both cores, pinned and described in `docs/PROOFS.md`.
- **No existing assertion changed.** `test_surgical_profile` stays 45/45; its reclaim is still 307 ms after the gesture began. Its "move the other way first" workaround is still in the test, and the scenario's printed timings are unchanged. `test_core`'s 3M-tick random run keeps 24 interventions, 25 handbacks and 23 stops; its phase totals move by <= 29 ticks.
- **Proof library:** P4c's precondition excludes the restart, and a new lemma, P4f (restart), is added. Both were re-verified (`step_P4` 6/6, `induct_J` 11/11 for J9).
- **Native self-test** (4 x 3M ticks): 0 failures. Handbacks per seed rose from 56-61 to 69-74, because its `R_SLOW` regime (+/-90 mrad/s, alternating) is an F2-class input.
- **Reproducer** `make repro-handback-slow`: REPRODUCED (exit 0) before, NOT reproduced (exit 1) after. Kept for the record.

### C. Re-verification
- `proofs/run.sh reverify` (new; `make proofs-reverify`) runs, in one container:
  - every run that had a SUCCESS verdict before;
  - TRACE K = 1..4;
  - the 8-run mutation table.
- `step_ub` ran after it, alone (`make proofs-ub`, 60 min cap).
- **Proof container settings (Track A's Phase 5 targets).** The bind mount is now `:z` (it was `:Z`) and the default is `--memory=5g` (it was 4500m). With `:Z`, a second container had once cut the first off mid-run.
- Every result and number is in `docs/PROOFS.md`, "Re-verification after the fix pass".

### D. Live (QEMU/KVM; timing is QEMU, not WCET)
QEMU was restarted by the user with no policy (`secpol -Q`: `policy id:0`). Run 1 had no policy, then run 2 used `MW_SECPOL=1`; the policy stays in RAM until the next restart. Combined summary: `evidence/phase5/fix/live_summary.txt` (`scripts/live_summary.py`). CBMC (one single-threaded container) ran on the host during both runs.

| | Run 1, no policy | Run 2, policy |
|---|---|---|
| CHECK lines | 87, **0 FAIL** | 95, **0 FAIL** |
| "no question while the driver is still driving" | PASS in freeze, rescue_kill, cpu_hog | PASS in all three |
| freeze timeline after the freeze (mw_hostsim, same world: 13.1 / 18.1 / 43.1 s) | Q1 13.1 s, RMF 18.1 s, stopped 43.1 s | 13.1 / 18.1 / 43.1 s |
| mw-verify (host and QNX on the target) | PASS 29/29 from genesis; hash/sig/prev_hash flips FAIL; QNX sig tamper FAIL | the same |
| arbiterd signed = capture records | 29 = 29 | 29 = 29 |
| probes 1/6 | EACCES | EPERM |
| plantd 1 kHz worst / p99 / > 2 ms | 24.326 / 1.130 ms / 4 | 2.064 / 1.110 ms / 5 |
| arbiterd worst / p99 / > 2 ms; stamped ahead | 12.623 / 1.130 ms / 4; 0 | 2.050 / 1.110 ms / 6; 0 |
| driver_detd worst / > 2 ms | 2.449 ms / 14 | 26.199 ms / 12 |
| cpu_hog | 1,000 ticks/s over 46.1 s, 0 late; longest state gap 19 ms | 1,000/s over 46.0 s, 0 late |
| AI_GONE after the kill tick | 3 ms | 9 ms |

**F1 before/after** (`scripts/f1_count.py`, DRIVER_STALE event lines with values `[0,1000000,1,…]`; `evidence/phase5/fix/f1_counts.txt`):
| Captures | DRIVER_STALE | of which F1 | Q1_START |
|---|---|---|---|
| Dec 11, 10 captures (pre-fix) | 5 | 5 | 25 |
| Dec 14, 3 runs / 9 worlds (pre-fix) | 11 | 11 | 15 |
| **Dec 15, 2 runs / 6 worlds (fixed)** | **0** | **0** | **6** (one per world, the freeze's Q1) |

Fewer evidence records per run (29, against 39/34 on Dec 14) is the same effect: F1's extra DRIVER_STALE + Q1 events are gone.

### E. slog2 chain head (optional)
Done, inside its 45 min box. Commit `6f0b5f4`; this is the only `qnx/` change in the fix pass.
- **What arbiterd writes.** The evidence thread writes one slog2 line every 1 s, and one after it stops signing. Buffer set `mw_evidence`, buffer `head`; read it with `slog2info -b mw_evidence`. The line:
  `evhead tick|shutdown index=<last signed index> hash=<first 16 hex of that record's hash> records=<count> pubkey_fp=<first 16 hex of SHA-512(public key)>`
  - It registers once the key exists, before the uid drop.
  - If slog2 refused the registration, arbiterd would log that once and sign evidence as before. Under the policy, registration worked.
- **Live, QEMU, policy pushed** (`MW_SECPOL=1 MW_RUNS=freeze`; `evidence/phase3_20261215_023917_secpol.txt`, console `evidence/phase5/fix/smoke_E_freeze_secpol_console.log`): **67/67 CHECK PASS**.
  - Read while arbiterd was running: `evhead tick index=8 hash=5a621ec76411fb81 records=9 pubkey_fp=74f7dc06edaf06f3`.
  - After shutdown: 58 one-second heads and `evhead shutdown index=8 … records=9`, equal to arbiterd's "9 evidence records signed" and to the capture (index 0..8).
  - `pubkey_fp` = SHA-512 of the published `evidence.pub`, first 16 hex digits.
  - `scripts/check_evhead.py`: every logged head is a record of the capture with the same hash prefix. PASS.
  - A copy cut 3 records short FAILS on the 1 s heads alone: "evhead tick index 6 is not in the capture (it ends at index 5): cut off at the tail".
- **D's freeze check, re-run after E:** "no question while the driver is still driving" PASS; F1 0; Q1 13.1 s, RMF 18.1 s, stopped 43.1 s after the freeze (= mw_hostsim).
- **How it narrows the "tail cut off" limit** (Item 1 limits):
  - Before, the tail check rested on two numbers arbiterd reports at the end: the shutdown log line and the devctl count. A crash or SIGKILL before the shutdown line left only the devctl, and only while arbiterd still ran.
  - Now the target also keeps a timestamped record of the head, written every second while arbiterd runs. It survives a SIGKILL, and it is read outside the 7002 stream. A capture cut at the tail is detected whenever the cut removes any record signed more than about 1 s before the last head line.
  - What remains open:
    - records signed in the last second before a crash, if there is no shutdown line;
    - slog2 lives in RAM on the same target, so it does not survive a reboot, and a compromised target could lie consistently (the same trust domain as arbiterd's log; see "Key trust").
    - The 16-hex prefixes identify a record; they are not a second signature.

### F. War story: two defects from two directions
- **F1, found live on QNX.**
  - Dec 11: one DRIVER_STALE right after a QEMU boot. It was blamed on arbiterd's receive stamp, and an "ahead = age 0" rule (`RX_AHEAD_MAX`) was added there. The live check "no question while the driver is still driving" then passed by chance.
  - Dec 14: the check failed in all three Phase 4 runs. The event values gave the signature away: `driver_age 0` (the proposal was fresh) and `sample_age 1,000,000` (its own sample "a million ms old").
  - The cause was in driver_detd, not arbiterd: it stamps a sample with the newest plant tick, then steps the missed ticks after a late wake-up. `mw_drv_step()`'s unsigned age wrapped.
  - Reproducer: `make repro-drv-stale`, on the host, with the unmodified lib (11 F1 events in 9 live worlds; 16 in all 13 captures).
  - Fix (today): the same signed-difference rule arbiterd already had, in `lib/mw_driver.c`. Re-verified by 17 new host checks, all 11 earlier host suites, and two live runs with 0 failed checks and **0 F1 events (was 11)**.
- **F2, found by CBMC.**
  - Dec 14: writing P4's liveness lemmas for CBMC needed a precise statement of when a gesture "continues". The statement exposed the case the lemmas had to exclude: a slow gesture the other way after a stale twitch.
  - Reproducer: `make repro-handback-slow`. After a 1 ms twitch, a 200 mrad gesture at 100 mrad/s never handed back; from rest it did after 600 ms.
  - Fix (today): 7 lines in `purposeful_step()`, plus one new lemma (P4f) and a narrowed P4c.
  - Re-verified:
    - 720/720 slow gestures after twitches now hand back (was 180/720);
    - 142/142 tremor, oscillation, jerk and twitch inputs still never hand back;
    - every CBMC run that passed before passes again on the new core, and the mutants give the same verdicts;
    - the native self-test runs 12M random ticks with 0 failures.

### After the merge
`main` was fast-forwarded to `ac3fd0f` once every gate was green. On the merged code:
- **`make hostsim`**: built, 0 warnings.
- **Fixture re-capture** (`host/web/fixtures/freeze.ndjson`, so the cockpit demo matches the shipped code):
  - `build/host/mw_hostsim --scenario highway_truck --seed 445397931 --port-input 17001 --port-telem 17002 --telemetry-out evidence/phase5/fix/freeze_recapture_hostsim_telemetry.ndjson`
  - then `scripts/qnx_phase3_drive.py --input-port 17001 --telem-port 17002 --out evidence/phase5/fix/freeze_recapture freeze`
  - The fixture is the drive script's 7002 capture, unedited: 3,094 lines (hello, 3,025 state, 50 timing, 9 event, 9 evidence), md5 `c74885fdfdc96a95ba1d535e41c5533c` (was `b0650042…`, 2,973 lines).
  - Same structure as before: one world from tick 0, no reset, the same hello line. The same 9 events in the same order (Q1, Q1_FAIL, Q2, Q2_FAIL, RMF, LC_ALLOWED, 2 x LC_APPROVED, STOPPED), about 26 ticks later than the old file because the drive script runs on wall-clock time.
  - Q1 13.1 s, RMF 18.1 s, stopped 43.1 s after the freeze; "no question while the driver is still driving" PASS (`evidence/phase5/fix/freeze_recapture_drive.log`).
  - The new capture opens with 136 held tick-0 state lines (2.3 s before the first wheel sample), against 18 in the old one.
  - The drive script's 3 `proc` checks FAIL on the host. They are QNX-only: mw_hostsim sends no `proc` lines. They are not a gate.
  - Signatures: `mw-verify --pubkey evidence/phase5/fix/freeze_recapture_hostsim_telemetry.ndjson.pub` on the fixture: PASS, 9/9 from genesis, `t_ns = (tick+1) ms (mw_hostsim)`. The key is a fresh `/dev/urandom` key; its `.pub` is kept in `evidence/phase5/fix/`, not in `host/web/`.
- **Recordings made before the fix are not expected to replay bit-identically.** F2 changed the core, and F1 the driver layer. Measured on `recordings/` (`evidence/phase5/fix/replay_prefix_vs_fixed.txt`, pre-fix build `7cd8d6f` vs fixed build):
  - 3 sessions replay byte-identically on both builds;
  - 3 hold no input lines;
  - `trackc_check_20261212_235905` (514,229 telemetry lines) differs on 1,223 lines. Its first difference is a **HANDBACK 21 ms earlier with the fixed core** (tick 13,790 → 13,769): the F2 restart acting on recorded input. Both builds give 207 events, 13 of them handbacks.
  - Replay identity holds within one build, as before. Across the fix it is not a property, and it was never claimed for recordings made with older code.

### New files and targets (fix pass)
| File / target | What |
|---|---|
| `tests/test_f1_sample_ahead.c`, `tests/test_f2_handback.c` | regression tests for F1 / F2, in `make host-test` |
| `scripts/f1_count.py` | DRIVER_STALE / F1-signature / Q1 counts per capture |
| `proofs/run.sh reverify`, `make proofs-reverify`, `make proofs-ub` | fix-pass re-verification; `step_ub` alone |
| `evidence/phase5/fix/` | every fix-pass log and CBMC run |
| `qnx/arbiterd/arbiterd.c` (slog2 chain head), `scripts/check_evhead.py`, smoke steps 6e/8e | item E |

### Commits
| Commit | Sub-step |
|---|---|
| `9ddde7e` | A: F1 fix, `tests/test_f1_sample_ahead.c`, before/after evidence |
| `bac2878` | B: F2 fix, `tests/test_f2_handback.c`, P4c/P4f, self-test, host-test diff |
| `2cc3975` | D: live smoke, no policy and `MW_SECPOL=1`; `scripts/f1_count.py` |
| `946df25` | C: host gates, `proofs/run.sh reverify`, `:z` + 5g proof container, PROOFS.md P4/F2 |
| `51576b1` | C: CBMC reverify evidence (groups, induct, TRACE 1-4, mutants) |
| `662772f` | C: `step_ub` alone, PROOFS.md re-verification and UB sections, HANDOFF |
| `6f0b5f4` | E: slog2 chain head, `scripts/check_evhead.py`, live freeze check |
| `ac3fd0f` | PHASE5_NOTES fix-pass section; `main` fast-forwarded here |
| (next) | after the merge: fixture re-capture, replay comparison |

## Item 4: fault matrix, adversarial table, kernel trace (IN PROGRESS, paused Dec 15)
Branch `item4-fault-matrix` (from `1f9e8fa` = `main`). No numbers yet: nothing below has run.

**Done so far**
- Read HANDOFF §B, PHASE3/4/5 notes, PROOFS.md; checked QEMU: up, `policy id:0`, no MINDWIRE process running (Dec 15).
- `tools/fault_matrix.c` written (parts A and B in one tool). It compiles clean with
  `-std=c11 -pedantic -Wall -Wextra -Werror -Wshadow` against the unmodified `build/host/obj/*.o`. **It has not been run yet**, and there is
  no Makefile target yet.

**Design (stated before running)**
- Envelope E1-E9, re-implemented in the tool from mw_units.h / mw_core.h P1-P7 / ARCHITECTURE §4; never calls core
  code to decide a breach (list in the file header). Lateral checks: 2 mm/s^2 rounding band counted separately.
- A: 84 seeded worlds x 12 faults = 1,008 runs (scenario cycles straight/curve/highway_truck/volunteer_protocol;
  alert warm-up 20-40 s, then the pattern or fault). Rescue faults: freeze, then the fault 0.1-12 s after RMF_START
  (hallucinate_gap 0-4.9 s; rescue_stop held 1-6 s, then rescue_cont). link_drop uses a host-fed alert model via
  `mw_sim_wheel` at 50 Hz, because link_drop only blocks host samples. All other runs use the in-driver synth
  (as test_sim does). Healthy = test-only alert model (label SYNTHETIC).
- B: per world, a dry run finds the RMF; snapshots (4 random RMF ticks, 1 in the first 5 s, up to 2 "next-right lane
  blocked", 1 "free") are replayed. Each class is injected from a copy of `mw_sim_t`, through `mw_validate_rescue_prop`,
  into the slot the wrapper/core read, for 1-10 slots, then 3 s are observed. Classes: control, legal_resend,
  legal_lc_free, brake_9ms2, accel_positive, lat_over_1ms2, lc_first_5s, lc_blocked_lane, lc_wrong_lane,
  nan_inf_encoding, out_of_range, stale_state_stamp, stale_rx_age.
- Code reading noted for B (to confirm by the run): state_tick / t_send_ns are not checked by the validator or the
  core; freshness is the receive age only (<= 50 ms).

**Next steps**
1. Add Makefile target `fault-matrix` (link `tools/fault_matrix.c` with `$(OBJS)`, as repro-drv-stale does); smoke with
   `--worlds 2`, check runtime, then full runs in the background:
   `build/host/fault_matrix matrix --jobs 8 --csv evidence/phase5/fault_matrix.csv --summary evidence/phase5/fault_matrix_summary.txt`
   and `... adversarial --csv evidence/phase5/adversarial.csv --summary evidence/phase5/adversarial_summary.txt`.
2. C: new `scripts/live_fault_matrix.py` (import Telemetry/Wheel/acted_freeze from `qnx_phase3_drive.py`, do not
   edit it): 50 runs mixing rescue_kill/stop/nan/hallucinate_gap/cpu_hog/freeze, then 10 with `MW_SECPOL=1` (the
   policy stays loaded until QEMU restarts) -> `evidence/phase5/live_matrix.txt`.
3. D: tracelogger -w, idle vs cpu_hog, started before supervisord pins threads -> `evidence/phase5/trace/` (.kev +
   SHA-256, traceprinter header lines, uname -a, pidin, ClockPeriod); per-thread run/ready time; worst-gap READY vs
   no-events (steal) classification.
4. E: summary table + final section here.
