# MINDWIRE Phase 5 notes: proof and polish (Track A, Dec 14 2026)

Scope rules for this phase:
- Phase 5 adds files in `proofs/`, `fuzz/`, `tools/`, `scripts/`, `docs/`, `evidence/` and `site/`, plus new Makefile targets.
- `core/`, `include/`, `lib/`, `qnx/` logic, `host/web/` and `host/bridge/` are frozen. A defect found in frozen code is written up here with a reproducer and is not fixed.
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

### Finding F1: a wheel sample stamped ahead of the stepped tick raises DRIVER_STALE + Q1 while the driver steers (frozen code, not fixed)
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
| STEP `step_ub` | automatic memory/UB checks of the core, one step | **not run**: lost to the environment failure below and not in the wrap-up plan. **No UB claim** |
| Mutants (2c) | 8 copies under `proofs/mutants/gen/`, each run only against a property that passes on the real core | **7 of 8 caught**: m1 P1b, m3 P6a and H3, m4 P3a and H2, m5 P8b, m7 P4a (counterexamples in 0.2-208 s). **m8 survived** its H2 run (see Findings) |
| native self-test | the same property/invariant code under gcc, 4 x 3M random ticks (not a proof) | 0 failures, every phase reached |

### Findings
- **F2 (frozen core, not fixed): a slow handback gesture can be absorbed by a stale gesture timer.**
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
