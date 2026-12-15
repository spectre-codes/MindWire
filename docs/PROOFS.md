# MINDWIRE proofs: CBMC on `core/mw_core.c` (Phase 5 item 2, Track A, Dec 14 2026)

What was checked, how, with which bounds, and what was not.
- Code under check: `core/mw_core.c` md5 **`7b78cd18fb85b5f827970d12370f9f9f`**, the core after the fix pass (Dec 15: the F2 fix in `purposeful_step()`, the only change).
  - The item 2 runs (Dec 14) were made on md5 `ec9b3c04abb2ff1189f2676514cbbc2c`, unchanged since Phase 2.
  - Every run that had a SUCCESS verdict then was repeated on the fixed core, and `step_ub` ran for the first time: see "Re-verification after the fix pass". Their evidence is in `evidence/phase5/fix/`; the Dec 14 files in `evidence/phase5/` are kept as they were.
- Tools: CBMC 5.95.1 with its default MiniSat back end, in the `mw-verify-tools` image (`tools/Containerfile`, Ubuntu 24.04).
- Evidence: `evidence/phase5/cbmc_*.txt`. Each file holds the exact command, the core md5, the full CBMC output, wall time, max RSS and exit code. `evidence/phase5/cbmc_summary.txt` has one line per run.
- **Wording.** "Verified, one step" means: CBMC reported VERIFICATION SUCCESSFUL for one `mw_core_step()` from any state satisfying the stated predicate, with any input. "By induction" means: base case and step case were each CBMC-checked. Nothing here says "proven" without one of these qualifiers.

## Status
| Group | Result |
|---|---|
| Per-tick properties P1, P2a-f, P3a-k, P4a-f, P5a-d, P5f-h, P6a-c, P7, O1-O10 | **verified, one step from any state satisfying S, with any input** (S is CBMC-checked inductive from `mw_core_init`) |
| P8 (validators) | **verified for any proposal bytes and any `n_lanes`** |
| History properties H1-H4 (question order, RMF only after Q1 fail + Q2 fail + >= 5 s, lane change >= 5 s after RMF start, handback after >= 300 ms of input) | **verified by induction with the invariant J**: any execution from `mw_core_init` with tick += 1, any length, any inputs |
| P2g (RESCUE only while its proposal adds <= 1 m/s^2 lateral acceleration), P5e (AEB active exactly when a collision is predicted) | **no verdict within the 60 min budget** (64-bit nonlinear arithmetic) |
| Non-interference P2-N1 | **no verdict** within the 15 min cap |
| Non-interference P2-N2, P2-N3 | **not run** |
| Memory safety / UB of one step (`step_ub`) | **verified, one step from any state satisfying S, with any input** (fix pass, fixed core): 0 of 2,674 automatic checks failed. See the UB section for what this covers |
| TRACE depth K, mutants | see the sections below |
| P4 as worded in `mw_core.h` | **F2 is fixed** (fix pass). The liveness argument now covers a gesture that starts from rest, after a fast reversal, or against an earlier gesture with no progress (the F2 case). Three residuals (R1-R3) are stated in the P4 section. |

## How to run
```
make proofs                  # constants check, native self-test, validators, STEP groups, non-interference, induction
make proofs-trace K=3        # TRACE harness, depth 3 (TRACE_OPTS="notargets" / "reach 2")
make proofs-mutants          # mutation sanity (item 2c)
make proofs-selftest         # host gcc only: the proof library on 4 x 3M random ticks (not a proof)
make repro-handback-slow     # finding F2
proofs/run.sh step P1 P3 ... # single STEP groups; proofs/run.sh trace-sweep 600; proofs/summarize.py FILE...
```
All CBMC runs happen inside the container, one CBMC job at a time. `make` starts it with `--memory=5g` and a `:z` bind mount (since the fix pass; before: 4500m and `:Z`, see "Runs without a verdict" for what `:Z` did). The Dec 14 wrap-up runs used `--memory=4g`.
```
make proofs-reverify         # fix pass: every run that passed before, into evidence/phase5/fix/ (one container)
make proofs-ub               # then, alone: step_ub, 60 min cap
# by hand (what the fix pass ran):
podman run --rm --memory=5g -v "$PWD":/w:z -w /w -e MW_EV=evidence/phase5/fix mw-verify-tools sh proofs/run.sh reverify
``` The flags on every run are `--bounds-check --pointer-check --signed-overflow-check --undefined-shift-check --conversion-check --div-by-zero-check --unwind 66 --unwinding-assertions --slice-formula`. The longest loop in the core is the 64-entry prediction ring, so 66 unwindings cover every loop, and the unwinding assertions check that.

## Method
- **STEP harness** (`proofs/harness_step.c`, item 2a):
  - One `mw_core_step()` from every state satisfying S, with every `mw_core_in_t`: all fields, all bits, no input range assumed, because the contract says "for every `mw_core_in_t` value".
  - S-base checks S after `mw_core_init()` for every seed. S-ind checks S after that one step.
  - So S holds in every reachable state, and a per-tick property verified this way holds on every tick of every execution, for any input sequence (even one that breaks tick += 1).
  - **Property groups.** One CBMC run per property group (`--property` + `--slice-formula`), each with its own cone of influence. A single run with all 61 assertions gave no verdict in 25 min (`cbmc_step_monolithic_stopped.txt`). A group run checks only its own assertions. The automatic UB checks of the core are their own group, `step_ub`.
- **INDUCT harness** (`proofs/harness_induct.c`):
  - The state is extended with a ghost record that the harness keeps from the core's events. J is the invariant over both.
  - **Base:** J after `mw_core_init()`, any seed and start tick.
  - **Step:** from any (state, ghost) satisfying J, with any input whose tick is the previous tick + 1: the history properties H1-H4 hold on that step, and J holds again.
  - Both cases passed, so by induction on the number of steps H1-H4 hold on every step of every execution from `mw_core_init` with tick += 1, tick wrap included.
  - This closes the depth gap of the TRACE harness: RMF needs >= 5,001 ticks from init and Q2 >= 601, far beyond any depth BMC reaches here.
- **TRACE harness** (`proofs/harness_trace.c`, item 2b): bounded model checking. Every execution of exactly K steps from `mw_core_init`, with a nondeterministic first tick, tick += 1, and a fresh nondeterministic input each step. On every step it checks H1-H4 and J (and with `MW_TRACE_ALL=1` every per-tick property). `-DMWP_REACH_PHASE=n` adds a witness check, "phase n is never reached", which fails when phase n is reachable within K.
- **Non-interference harness** (`proofs/harness_nonint.c`): two runs from the same S state. The inputs are identical except for the fields of the source not in authority (P2's "commands from that source only").
- **Validators harness** (`proofs/harness_validators.c`): each proposal in a heap object of exactly its size with arbitrary bytes, `n_lanes` any int32. Pointer and bounds checks flag any read outside `*p`.
- **Mutants** (`proofs/mutants/mutate.py`, item 2c): a COPY of the core with one deliberate defect, in `proofs/mutants/gen/`. Each edit must match the core exactly once. CBMC must print a counterexample for the property the defect breaks. `core/` is never touched.
- **Native self-test** (`proofs/selftest.c`, not a proof): the same property and invariant code under gcc, on 4 x 3,000,000 random ticks from init. Result: 0 failures, every phase reached (55-58 interventions, 56-61 handbacks, 3,935-19,206 lane-change approvals per seed). It caught one spec error before any CBMC time was spent.

## Assumptions
### Input
- **STEP, non-interference, validators:** none.
- **INDUCT, TRACE:** none except `tick` = previous + 1 (mod 2^32). The first TRACE tick is free.
- **TRACE `notargets` variant:** also `n_targets == 0`. Not used in the results below unless stated.

### S: state sanity (`MWP_S_PARTS` in `proofs/mw_proof.c`)
| | Conjunct | Needed for |
|---|---|---|
| S1 | phase is one of the 7 defined phases | the phase graph (P3b) |
| S2 | authority is DRIVER exactly in NORMAL/ASK1/ASK2, else RESCUE or FALLBACK | "leaves DRIVER" (P3a) is about the stored authority |
| S3 | `q_side` is NONE/LEFT/RIGHT | cue range (O2) |
| S4 | `last_road_wheel_urad` within +/-MW_ROAD_WHEEL_MAX_URAD | P1b |
| S5 | `lc_active` is 0/1, and 1 exactly in RMF_LANE_CHANGE | lane-change steering |
| S6 | `lc_target_lane` is UNSET (-100), the shoulder, or 0..5 | `lane * width` has no overflow |
| S7 | in RMF_LANE_CHANGE the target is the shoulder or 0..4 | as S6 |
| S8 | `ai_trust_pm` within 0..1000 | trust range (O4) |
| S9 | in the ASK2 check-in, Q2's recorded result is a failure | P3a |

Every other field is unconstrained in the STEP harness: all timers (`phase_t0`, `rmf_t0`, `low_score_t0`, `ai_demoted_until`), the gesture fields, `q_started` outside S9, the 64-entry prediction ring, the counters and the LFSR.

### J: history invariant (`MWP_J_PARTS`)
The ghost record holds:
- the last tick;
- the flags warned, Q1 failed, Q2 started, Q2 failed (since the last Q1_START), and RMF seen;
- the true elapsed ms since the last Q1_START and since the last RMF_START (64-bit, saturating at 2^62);
- the run of consecutive ticks with valid, jerk-free driver input.

The conjuncts:
- **J0** S
- **J1** the ghost counters are within their saturation bound
- **J2** while asking, `rmf_t0` is the first-warning tick (mod 2^32)
- **J3** in ASK1, no Q2 has started
- **J4** in ASK2, Q1 failed
- **J5** in the pause, Q2 has not started
- **J6** while Q2 runs, it has started and not failed
- **J7** in the check-in, Q2 failed
- **J8** in RMF, `rmf_t0` is the RMF_START tick (mod 2^32)
- **J9** in the check-in and in RMF, the gesture timer <= the run of valid jerk-free driver ticks

### Spec values
- From `mw_units.h` / `mw_wire.h`, except ">= 5 s after the first warning" (prose in HANDOFF B.2), which is `MWP_SPEC_WARN_TO_RMF_MS` = 5000 in the proofs, independent of the core's own constant.
- 18 core-private values that the predicates mirror (`MWP_CORE_*`) are compared with `core/mw_core.c` before every run (`proofs/check_constants.py`: 0 mismatches).

## Property table
**Columns.**
- "One step | S" = one step from any S state, any input.
- "Induction | J" = base + step, so any depth.
- Runtime is the wall time of the group run that checked the row (several rows share a run): the Dec 14 run on the pre-fix core, except the P4 rows (fix pass). Every fix-pass time is in "Re-verification after the fix pass".
- Mutant: the mutant in the mutation table that CBMC caught on this property, if any.

| ID | Property (contract item) | Harness | Depth | Result | Runtime | Assumptions | Mutant caught |
|---|---|---|---|---|---|---|---|
| P1a-c | road-wheel command within +/-600,000 urad; changes <= 700 urad per tick; the stored last command is the output (P1) | STEP `step_P1` | one step \| S | **SUCCESS** (3/3) | 5.8 s | S | m1 (P1b) |
| P2a-c | authority is exactly one of DRIVER/RESCUE/FALLBACK, equals the stored one, DRIVER exactly in NORMAL/ASK1/ASK2 (P2) | STEP `step_P2` | one step \| S | **SUCCESS** | 8.2 s | S | - |
| P2d-f | RESCUE only with a valid, fresh (<= 50 ms) proposal from a live rescue_aid; then the command IS that proposal's angle, rate-limited; trust >= 300 (P2) | STEP `step_P2` | one step \| S | **SUCCESS** (P2a-f: 6/6) | 8.2 s | S | - |
| P2g | RESCUE only while the proposal adds <= 1 m/s^2 lateral acceleration (code-level) | STEP `step_P2g` | one step \| S | **no verdict within the 60 min budget (64-bit nonlinear arithmetic)** | - | S | none |
| P2-N1 | under DRIVER the rescue side cannot change the authority or the command (P2, non-interference) | NONINT mode 1 | one step \| S, two runs | **no verdict** within the 15 min cap (exit 124, 2.3 GB) | 900 s (cap) | S | - |
| P2-N2, N3 | under RESCUE / FALLBACK the other source cannot change the command | NONINT modes 2, 3 | - | **not run** | - | - | - |
| P3a | DRIVER -> other only from the ASK2 check-in after Q2 failed, >= 5 s after the first warning (P3) | STEP `step_P3` | one step \| S | **SUCCESS** | 8.3 s | S | m4 (P3a) |
| P3b-k | documented phase graph; RMF_START exactly at the start; the intervention clock starts there and never restarts; Q1 only from NORMAL and it starts the first-warning clock; Q2 only after the pause; results only while a question runs; HOLD -> STOPPED only at the 5 s mark when already stopped (P3) | STEP `step_P3` | one step \| S | **SUCCESS** (P3a-k: 11/11) | 8.3 s | S | - |
| P4a | RMF -> DRIVER only by HANDBACK with valid jerk-free input, gesture timer >= 299 before the tick, deflection >= 60 mrad (P4 soundness) | STEP `step_P4` | one step \| S | **SUCCESS** (fixed core) | 10.2 s (fix pass) | S | m7 (P4a) |
| P4b-f | lemmas: a held gesture fires; a non-reversing gesture keeps its anchor and counts +1 ms (unless P4f); from rest, motion >= 60 mrad/s starts a gesture; a reversal > 120 mrad/s resets; **P4f (fix pass):** 60..120 mrad/s against a gesture with no progress restarts it the other way (P4 liveness, see below) | STEP `step_P4` | one step \| S | **SUCCESS** (P4a-f: 6/6, fixed core) | 10.2 s (fix pass) | S | - |
| P5a-d | without AEB braking <= 4 m/s^2; never > 9 m/s^2; accel <= 3 m/s^2; `aeb_active` is 0/1 (P5) | STEP `step_P5ad` | one step \| S | **SUCCESS** (4/4) | 5.4 s | S | - |
| P5e | AEB active exactly when a collision is predicted (overlap ahead, closing, TTC < 1.6 s) (P5 "only the emergency path") | STEP `step_P5e` | one step \| S | **no verdict within the 60 min budget (64-bit nonlinear arithmetic)** | - | S | none |
| P5f-h | AEB brakes >= 4 m/s^2; during an intervention never accelerates; RMF_STOPPING/STOPPED brake >= 1 m/s^2 (P5, code-level) | STEP `step_P5fh` | one step \| S | **SUCCESS** (3/3) | 10.0 s | S | - |
| P6a | no lane change during the first 5 s of the intervention clock (P6) | STEP `step_P6P7` | one step \| S | **SUCCESS** | 6.0 s | S | m3 (P6a) |
| P6b-c, P7 | during a lane change \|lateral accel\| <= 1 m/s^2; countdown 0..5000 ms only in RMF_HOLD; no lane change while the vehicle behind would need > 3.7 m/s^2 (P6, P7) | STEP `step_P6P7` | one step \| S | **SUCCESS** (4/4) | 6.0 s | S | - |
| O1-O10 | output ranges: phase, cue only in ASK1/2, question clock < 3 s, trust 0..1000, only defined hmi/body/event bits; hazards + banner on every RMF tick; unlock/eCall/park/horn only in STOPPED; brake lights exactly when braking > 1 m/s^2 | STEP `step_O` | one step \| S | **SUCCESS** (10/10) | 80.3 s | S | - |
| S-base, S-ind | S holds after init and is preserved (S1-S9) | STEP `step_S` | one step \| S | **SUCCESS** (10/10) | 18.7 s | S | - |
| UB | memory safety and no UB in one step (bounds, pointer, signed overflow, shift, conversion, div-by-zero, unwinding) | STEP `step_ub` | one step \| S | **SUCCESS** (2,674/2,674, fixed core) | 1,618 s (fix pass) | S | - |
| P8a-d | validators read only inside `*p` and never write it; accept only if every field is in range; accept every in-range proposal; NULL and return codes (P8) | VALIDATORS | all inputs | **SUCCESS** (10/10) | 4.2 s | none | m5 (P8b) |
| HLP1-3 | `mw_rear_decel_required_mm_s2` >= 0, gap < 2 m saturates (= reject); `mw_lat_accel_mm_s2` = 0 with no steering on a straight road; no UB for any argument | VALIDATORS | all inputs | **SUCCESS** (3/3) | 4.2 s | none | - |
| H1a-d | question sequence: Q1 only from NORMAL; a Q1 result only after a Q1 start; Q2 only after Q1 of the same sequence failed, once; a Q2 result only after a Q2 start, once | INDUCT `induct_H` | induction \| J | **SUCCESS** | 17.2 s (+ J 201 s) | tick += 1 | - |
| H2, H2b | RMF starts only after Q1 failed, Q2 failed and >= 5 s (true ms) after the first warning; authority leaves DRIVER only with RMF_START (P3) | INDUCT `induct_H` | induction \| J | **SUCCESS** | 17.2 s (+ J 201 s) | tick += 1 | m4 (H2), m8 (H2) |
| H3 | a lane change only >= 5 s (true ms) after RMF_START (P6 over history) | INDUCT `induct_H` | induction \| J | **SUCCESS** | 17.2 s (+ J 201 s) | tick += 1 | m3 (H3) |
| H4, H4b | handback only after >= 300 consecutive ms of valid jerk-free driver input; authority returns to DRIVER only with HANDBACK (P4) | INDUCT `induct_H` | induction \| J | **SUCCESS** (H: 9/9) | 17.2 s (+ J 201 s) | tick += 1 | - |
| J-base, J-ind | J holds after init (any seed, any start tick) and is preserved (J0-J9) | INDUCT `induct_J` | induction \| J | **SUCCESS** (11/11) | 201.3 s | tick += 1 | - |
| TRACE | H1-H4 and J on every step of every K-step execution from init | TRACE | BMC, depth K | see the TRACE section | - | tick += 1 | - |

**What was actually attempted for P2g and P5e:**
- Both were inside the 61-assertion monolithic run (no verdict in about 25 min).
- P2g had one more 330 s attempt with CBMC's Z3 back end, which ended with VERIFICATION ERROR (exit 6). That image layer has since been removed.
- P5e has never had a run of its own. Its group run (`step_P5`, all of P5) was lost to an environment failure 3 s after start (see "Runs without a verdict").
- Under the wrap-up plan neither was re-run. "64-bit nonlinear arithmetic" is the presumed cause: both recompute 64-bit multiply/divide chains (lateral acceleration; TTC over 8 targets), while the P5 sub-properties without them verify in 5-10 s. It is not measured.

**Other evidence for the two no-verdict rows (P2g, P5e), not a proof:**
- The existing randomised property run in `tests/test_core.c` (3,000,000 ticks in `make host-test`) checks P1-P3 and P5-P8 on every tick, including "no braking beyond 4 m/s^2 without AEB" and "never beyond 9 m/s^2". It does not state P2g or P5e as written here.
- The proof library's native self-test evaluates exactly P2g and P5e on 4 x 3,000,000 random ticks: 0 failures.
- **The Item 3 property fuzzer** (`fuzz/fuzz_core_props.c`, libFuzzer + ASan/UBSan, core md5 `7b78cd18…`) evaluates exactly these P2g and P5e predicates (`proofs/mw_proof.c`, run-time build) on every step of every fuzzed execution:
  - **0 failures in 1,160,522 executions** of up to 2,000 steps each. The run ended at 3,434 s wall time when the host was powered off, before its 3,600 s cap (`docs/PHASE5_NOTES.md`, "Item 3").
  - In the re-run of the final corpus (2,602,255 steps), P2g's antecedent (RESCUE) held on 248,376 ticks, and P5e was exercised on both sides: 180,373 `aeb_active` ticks, the same 180,373 predicted-collision ticks.
  - The corpus reached 99.07 % of the core's lines and 97.39 % of its branches.
  - Evidence: `evidence/phase5/fuzz/core_props.log`, `core_props_stats.txt`, `fuzz_summary.txt`. This is testing on concrete traces, not a proof: the CBMC status of both rows stays "no verdict".

## P2: commands from the authority's source only
- **P2e (verified):** under RESCUE the output is exactly the rescue proposal's angle through the P1 limiter.
- **P2a-c (verified):** DRIVER exactly in NORMAL/ASK1/ASK2, otherwise RESCUE or FALLBACK.
- **Non-interference by self-composition** (two runs, a miter). This kind of query is hard for MiniSat: the two runs contain two copies of the same 64-bit divide on the steering path.
  - Mode 1 (DRIVER; the rescue side varies): **no verdict** within the 15 min cap (`cbmc_nonint1.txt`: 900.15 s, exit 124 = timeout, 2.3 GB RSS, so time, not memory). An earlier attempt (`cbmc_nonint1_minisat_stopped.txt`) was stopped by hand without a verdict.
  - Modes 2 (RESCUE; the driver side varies) and 3 (FALLBACK; both vary): **not run**.
  - So P2's "commands from the authority's source only" rests on the one-step functional properties P2a-f, which are verified. P2e pins the RESCUE output to the rescue proposal, and P1 bounds every command. The non-interference form ("the other source cannot influence the output") is unverified for all three authorities.

## P4: handback, and finding F2 (fixed in the fix pass, Dec 15)
- **Lemmas P4b-P4f (verified, one step from any S state; re-run on the fixed core, `evidence/phase5/fix/cbmc_step_P4.txt`):**
  - P4d (start): from rest (timer 0 or no direction), valid input at 60..6000 mrad/s starts a gesture with timer 1, anchor at the current position, direction = sign.
  - P4c (continue): while the input stays valid, jerk-free, does not reverse by more than 120 mrad/s, **and is not a P4f restart**, the gesture keeps its anchor and direction and its timer counts +1 per tick (or the handback happens).
  - P4b (fire): once the timer has reached 299 before the tick and the deflection from the anchor is >= 60 mrad, that tick hands back (DRIVER, HANDBACK, NORMAL).
  - P4e (reset): a reversal faster than 120 mrad/s resets the gesture; the next tick starts a new one (P4d).
  - **P4f (restart, new with the F2 fix):** motion of 60..120 mrad/s against a gesture that has made no progress (deflection from its anchor <= 0) starts a new gesture that way: timer 1, anchor = this position, direction = the new sign, and no handback on that tick.
- **What changed in P4c.** Its precondition gained "and not (motion >= 60 mrad/s against the direction with deflection <= 0)". Before the fix that input continued the old gesture, which is F2. The four other lemmas and P4a are unchanged, word for word.
- **Consequence (by induction on the ticks of the gesture, from these lemmas):** a smooth gesture of 60..6000 mrad/s in one direction, held for 300 ticks with >= 60 mrad deflection from its first tick, hands back on its 300th tick when its first tick finds
  - (a) no gesture (P4d), or
  - (b) a gesture it reverses faster than 120 mrad/s (P4e, then P4d: "within one more tick"), or
  - (c) **(new)** a gesture the other way that has made no progress, the wheel at or behind that gesture's start (P4f), or
  - (d) a gesture the same way whose deflection is >= 0 (P4c: the old anchor is at or behind this gesture's start, and the old timer is at least as long, so the handback comes no later).
  Every later tick of a smooth one-direction gesture is a P4c tick: its rate is with the direction, never against it.
- **Soundness (verified):** P4a (one step) and H4 (by induction): no handback without 300 consecutive ms of valid jerk-free input. A P4f restart sets the timer to 1, so J9 (timer <= the run of valid jerk-free ticks) is preserved; `induct_J` re-checked it on the fixed core.

**F2 (fixed).**
- **What it was.** During an intervention, any wheel motion of >= 60 mrad/s starts a gesture timer. The timer kept counting while the wheel was held still: only lost input, a jerk, or a reversal faster than 120 mrad/s reset it. A later slow handback gesture (60-120 mrad/s) in the other direction was absorbed into the stale gesture. Its deflection was measured from the old anchor with the old sign, so it never reached +60 mrad, and the handback never came.
- **Reproducer.** `make repro-handback-slow` (`tools/repro/handback_slow_gesture.c`, open loop). On the unfixed core (`evidence/phase5/fix_f2_repro_before.txt`, = `item2_repro_handback_slow.txt`): A 600 ms, **B no handback in 2,000 ms**, C 300 ms, D 600 ms. On the fixed core (`evidence/phase5/fix_f2_repro_after.txt`): A 600, **B 600**, C 300, D 600 ms. The program exits 0 only when F2 reproduces, so it now exits 1 (NOT reproduced).
- **The fix** (`core/mw_core.c`, `purposeful_step()`, 7 lines; no new state, integer only, `-Wpadded -Wconversion -Wsign-conversion -mgeneral-regs-only` clean): the deflection is computed before the start test, and the start test gained one alternative, `((rate * dir) <= -MW_CORE_PURP_RATE_MIN_MRAD_S) && (dev <= 0)`. The reset test and the handback test are unchanged (the handback `return` line is byte-identical, so mutant m7 still applies).
- **Regression test** `tests/test_f2_handback.c` (in `make host-test`; on the fixed core 28 checks, 0 failed: `evidence/phase5/fix/host_test.log`; the same test built against the unfixed core: 543 of 568 checks fail, `evidence/phase5/fix_f2_test_on_unfixed.txt`):
  - the reproducer's four cases: A 600, B 600, C 300, D 600 ms;
  - 720 slow gestures after a twitch the other way (twitch 60/80/119/300/1000 mrad/s x 1/5/20 ms, hold 0.3/1/3 s, gesture 60/61/80/100/119/120/121/200 mrad/s, both sides): **720/720 hand back on the fixed core, 180/720 on the unfixed core** (the 180 are the 121 and 200 mrad/s gestures, which reset the old gesture as before). The worst case is 334 ms later than the same gesture from rest: a 20 mrad twitch, undone at 60 mrad/s;
  - 142 inputs that must never hand back, 8 s each in RMF: tremor/oscillation with < 60 mrad peak to peak at 0.25-12 Hz (40 cases), +/-40..150 mrad at 2-12 Hz (15), jerks with and without tremor (3), single and double twitches at 60..6000 mrad/s (84). **142/142 on both cores**;
  - unchanged: a held 100 mrad step hands back on its 300th tick (index 299); a 100 mrad/s gesture from rest 600 ms; with 9 Hz +/-3 mrad tremor on top 607 ms (both cores).
- **Residuals (unchanged by the fix, pinned in the test, identical on both cores):**
  - **R1** a slow gesture against an earlier gesture that made partial progress p (0 < p < 60 mrad) must first bring the wheel back to that gesture's start: at most p/rate later (<= 983 ms at 60 mrad/s) and <= 59 mrad more travel. Measured worst in the grid: +334 ms.
  - **R2** if the wheel crept back behind a gesture's anchor slower than 60 mrad/s (no P4f restart), a later gesture the same way continues the old one and must first undo the creep: 1,600 ms instead of 600 ms for a 100 mrad creep.
  - **R3** the timer counts held ticks (the Phase 4 surgical note): after a twitch and a 1 s hold, a fast move the same way hands back as soon as it is 60 mrad out (60 ms into the move). H4 holds: the input had been valid and jerk-free for >= 300 ms.
- **Real-world impact before the fix: safety (low severity).** No unsafe command resulted: authority stayed with the rescue or fallback, which kept running the R79 minimal-risk manoeuvre. The driver's override for slow gestures was lost; normal-speed gestures (> 120 mrad/s) still overrode.
- **The native self-test shows the same class.** Its `R_SLOW` regime (+/-90 mrad/s, alternating every 4 s) is an F2-class input. Handbacks per 3M-tick seed rose from 56-61 (pre-fix) to 69-74 (fix pass), with 0 property failures (`evidence/phase5/fix_proofs_selftest.log`).
- **`test_core`'s 3M-tick random run** keeps its 24 interventions, 25 handbacks and 23 stops; its phase-tick totals move by <= 29 ticks (`evidence/phase5/fix_host_test_diff.txt`). No existing assertion in `make host-test` changed (`test_surgical_profile` 45/45, its reclaim still 307 ms).

## Re-verification after the fix pass (Dec 15, core md5 `7b78cd18…`)
Every CBMC run that had a SUCCESS verdict on the pre-fix core was repeated on the fixed core, with the same harnesses and flags. The only change to the property code is P4c's narrowed precondition and the new P4f.
- Command: `podman run --rm --memory=5g -v "$PWD":/w:z -w /w -e MW_EV=evidence/phase5/fix mw-verify-tools sh proofs/run.sh reverify` (= `make proofs-reverify`). One container, one CBMC job at a time, 20 min cap per run (10 min for TRACE).
- Evidence: `evidence/phase5/fix/cbmc_*.txt` (each header names core md5 `7b78cd18fb85b5f827970d12370f9f9f`), `evidence/phase5/fix/cbmc_summary.txt`, `evidence/phase5/fix/reverify.log`.
- **Wall times are not comparable with Dec 14.** The two live QEMU smoke runs (Item D) ran on the same host during the STEP groups and TRACE.

| Run | Dec 14, pre-fix core | Fix pass, fixed core |
|---|---|---|
| constants mirror | 0 mismatches | 0 mismatches (18 constants) |
| validators (P8, helpers) | SUCCESS, 0 of 2,861 automatic checks failed, 4.2 s | **SUCCESS**, 0 of 2,856, 3.2 s. The 5 fewer checks are all in `purposeful_step()` (`evidence/phase5/fix/validators_property_diff.txt`) |
| `step_P1` | SUCCESS 3/3, 5.8 s | **SUCCESS** 3/3, 5.5 s |
| `step_P2` | SUCCESS 6/6, 8.2 s | **SUCCESS** 6/6, 18.2 s |
| `step_P3` | SUCCESS 11/11, 8.3 s | **SUCCESS** 11/11, 6.4 s |
| `step_P4` | SUCCESS 5/5 (P4a-e), 11.6 s | **SUCCESS 6/6 (P4a-f)**, 10.2 s |
| `step_P5ad` | SUCCESS 4/4, 5.4 s | **SUCCESS** 4/4, 5.3 s |
| `step_P5fh` | SUCCESS 3/3, 10.0 s | **SUCCESS** 3/3, 10.6 s |
| `step_P6P7` | SUCCESS 4/4, 6.0 s | **SUCCESS** 4/4, 6.3 s |
| `step_O` | SUCCESS 10/10, 80.3 s | **SUCCESS** 10/10, 20.6 s |
| `step_S` (S-base, S-ind) | SUCCESS 10/10, 18.7 s | **SUCCESS** 10/10, 54.0 s |
| `induct_H` (H1-H4) | SUCCESS 9/9, 17.2 s | **SUCCESS** 9/9, 39.6 s |
| `induct_J` (J-base, J-ind) | SUCCESS 11/11, 201.3 s | **SUCCESS** 11/11, 91.5 s |
| TRACE K = 1 / 2 / 3 / 4 | SUCCESS 20/20 each; 13.6 / 15.5 / 29.9 / 40.9 s | **SUCCESS** 20/20 each; 16.7 / 10.1 / 34.0 / 174.3 s (max RSS 3.09 GB). K=5 was not re-run (no verdict before) |
| mutants (8 runs) | 7 caught, m8 survives its H2 run | **7 caught, m8 survives its H2 run**: the same verdict per run (m1 P1b 142 s, m3 P6a 191 s, m4 P3a 64 s, m7 P4a 126 s, m5 P8b 0.2 s, m3 H3 170 s, m4 H2 84 s; m8 H2 SUCCESS 20 s) |
| `step_ub` (alone, after the above) | not run | **SUCCESS**: 0 of 2,674 automatic checks failed (2,544 pointer, 97 arithmetic overflow/conversion, 29 array bounds, 4 division by zero), 1,618 s, max RSS 2.67 GB, `--memory=5g`, 60 min cap, nothing else running |
| not re-run (no verdict before) | P2g, P5e, NONINT mode 1, TRACE K=5 | - |

So every result in the property table holds for the fixed core, by the same method, and the P4 rows now include P4f. History properties H1-H4 still hold by induction with J; J9 survives the P4f restart.

## Memory safety and absence of UB (`step_ub`)
**Verified, one step from any state satisfying S, with any input (fix pass, Dec 15, core md5 `7b78cd18…`).**
- What ran: the `step_ub` group selects every automatic check CBMC generates in `core/mw_core.c` (`--bounds-check --pointer-check --signed-overflow-check --undefined-shift-check --conversion-check --div-by-zero-check --unwind 66 --unwinding-assertions --slice-formula`).
- How it ran: alone, after every other run, `--memory=5g`, 60 min cap, `:z` mount. The QEMU target was up but idle.
- Result: **VERIFICATION SUCCESSFUL, 0 of 2,674 properties failed**, 1,617.95 s wall, 2.67 GB max RSS (`evidence/phase5/fix/cbmc_step_ub.txt`). The 2,674 checks:
  - 2,544 pointer dereference;
  - 97 arithmetic overflow and conversion;
  - 29 array bounds;
  - 4 division by zero (`lane_of`, `mw_rear_decel_required_mm_s2`, `aeb_decel`, `rw_for_accel`).
- Every loop in the core has a constant bound (at most 64 iterations: the prediction ring) and was unwound completely.
- Because S is inductive (`step_S`), this covers one step from every reachable state, for every input. It says nothing about qcc's object code, or about code outside `core/mw_core.c`.
- History: on Dec 14 this group was lost to the `:Z` environment failure and then stopped by hand at 2.5 min (`evidence/phase5/cbmc_step_ub_stopped.txt`). Those runs had no verdict and are not counted. Other evidence, not a proof: `make ubsan-test` (3M random ticks under UBSan trap), the 12M-tick native self-test.

## TRACE harness (item 2b): depth reached
`proofs/run.sh trace-sweep 600`: K = 1, 2, 3, ..., each run capped at 10 min, `--memory=4g`, stopped at the first run without a verdict. Each run checks 20 properties on every step: H1a-d, H2, H2b, H3, H4, H4b, J-base and the 10 J-ind conjuncts. The first tick and the init seed are free, and every input field is free on every step.

| K | Result | Wall time | Max RSS | Evidence |
|---|---|---|---|---|
| 1 | **SUCCESS** (20/20) | 13.6 s | 0.63 GB | `cbmc_trace_k1.txt` |
| 2 | **SUCCESS** (20/20) | 15.5 s | 1.31 GB | `cbmc_trace_k2.txt` |
| 3 | **SUCCESS** (20/20) | 29.9 s | 2.13 GB | `cbmc_trace_k3.txt` |
| 4 | **SUCCESS** (20/20) | 40.9 s | 3.09 GB | `cbmc_trace_k4.txt` |
| 5 | **no verdict**: 10 min cap (exit 124), RSS 4.1 GB at the 4 GB container limit | 600.5 s | 4.10 GB | `cbmc_trace_k5.txt` |

**K reached: 4** (bounded model checking, depth 4 from `mw_core_init`). Memory, not time, is the limit: RSS grows by about 0.8-1 GB per step, so the 4 GB cap ends the sweep at K=5. For scale: from `mw_core_init` the earliest Q1 result is at tick 101, the earliest Q2 start at 601, and the earliest RMF at 5,001. So within any depth CBMC reaches here, only NORMAL and ASK1 occur, and the history properties beyond Q1 hold vacuously within K. The INDUCT results above are what cover the deep phases.

## Mutation sanity (item 2c)
The table below is the Dec 14 run on the pre-fix core; the fix-pass re-run gave the same verdict for each of the 8 runs (see "Re-verification after the fix pass").

Only properties that pass on the real core, at most 8 runs, each a copy under `proofs/mutants/gen/` (diffs: `proofs/mutants/gen/<id>.diff`, regenerated by `mutate.py`). Each run checks only the named property (`--property`), with `--trace --compact-trace`. Evidence: `evidence/phase5/cbmc_mutant_<id>_<harness>.txt`.

| Mutant (copy of the core) | Defect | Harness, property | Result | Time |
|---|---|---|---|---|
| m1_rate_limit | the per-tick road-wheel rate limiter is deleted | STEP, P1b | **caught** (counterexample) | 159.7 s |
| m3_lc_delay_4s | the core uses a 4 s lane-change delay | STEP, P6a | **caught** | 139.3 s |
| m4_warn_to_rmf_4s | the intervention may start 4 s after the first warning | STEP, P3a | **caught** | 50.0 s |
| m7_handback_30ms | a 30 ms gesture hands back | STEP, P4a | **caught** | 154.6 s |
| m5_validator_range | the driver validator accepts twice the hand-wheel range | VALIDATORS, P8b | **caught** (driver P8b: hand wheel -18,000 mrad accepted; rescue P8b still holds) | 0.2 s |
| m3_lc_delay_4s | as above | INDUCT, H3 | **caught** | 208.3 s |
| m4_warn_to_rmf_4s | as above | INDUCT, H2 | **caught** | 75.4 s |
| m8_warn_clock | Q1 no longer starts the first-warning clock (`rmf_t0` left stale) | INDUCT, H2 | **survived** (SUCCESS, 18.6 s) | 18.6 s |

**7 of 8 caught.** About m8: an induction step starts from a state that satisfies J, and J2 already guarantees a correct first-warning clock. So H2 still holds on that one step. The defect breaks J's preservation (J2 after a Q1_START), which this run did not check. Running m8 against J-ind would be a ninth mutant run, beyond the 8-run limit, so it was not run. The native self-test with m8 (gcc, seed 1, 3M ticks; `evidence/phase5/item2_selftest_mutant_m8.txt`) fails 2,041,429 checks, P3f and J2 among them, and never reaches RMF. Lesson: for an induction proof, a history defect is caught by J-ind, not by the history property alone. Not run under the limit: m2a/m2b (P5a, a property that had no verdict when the table was fixed), m6 (needs non-interference mode 2, not run), m7 against H4, m8 against TRACE P3f.

## Spec corrections found along the way (the core was right each time)
1. **ASK2 -> RMF_STOPPING in one tick.** Found by the native self-test. The intervention starts in RMF_HOLD, and when the car is already on the shoulder (or the AI asks to stop at once) the same tick moves on to RMF_STOPPING. Added to the documented graph.
2. **RMF_HOLD -> RMF_STOPPED in one tick.** CBMC P3b counterexample, `evidence/phase5/cbmc_step_P3b_counterexample.txt`. At the 5 s mark with no reachable shoulder, RMF_HOLD becomes RMF_STOPPING. If the car is already below 0.1 m/s, the same tick becomes RMF_STOPPED. Now allowed, and pinned by the new P3k (only with LC_ALLOWED + STOPPED events, already stopped, at the 5 s mark).
3. **J1 was not inductive** (unbounded 64-bit ghost counters: 2^62 - 1 + 1 breaks the bound). The ghost counters now saturate at 2^62 ms (about 146 million years). J was re-checked: 11/11.

## Runs without a verdict (kept, not counted)
| File | What |
|---|---|
| `cbmc_step_monolithic_stopped.txt` | all 61 STEP assertions in one run; stopped after about 25 min without a verdict; replaced by the groups |
| `cbmc_step_P5.txt` | the whole P5 group, P5e included. **Environment failure, not a solver result.** The log stops at "Post-processing" 3 s after start and has no exit or time line, and the run script then got `Permission denied` reading it. A second CBMC container had been started on the same tree, and podman's `:Z` relabels the bind mount with a label private to the newest container, so the first one lost access. The next three groups in that container (`spec`, `ub`, `P2g`) could not read the sources ("no property matches"). Since then: one CBMC container at a time |
| `cbmc_nonint1_minisat_stopped.txt` | non-interference mode 1, first attempt (started 18:00:57Z, parallel to other runs); stopped by hand without a verdict when the plan changed |
| `cbmc_step_P2g_z3_aborted.txt` | one 330 s attempt of P2g with CBMC's Z3 back end (an image layer since removed); ended `VERIFICATION ERROR` (exit 6), no verdict |
| (no file) | P2g was also inside the 25 min monolithic run |
| `cbmc_step_ub_stopped.txt` | `step_ub`, started by mistake at the end of the wrap-up queue (outside the plan) and stopped by hand after about 2.5 min without a verdict |

## Limits (stated, not hidden)
- The results are about the C semantics CBMC gives `core/mw_core.c` on x86_64 LP64. They are not about qcc's object code, the wrapper (`lib/mw_arbiter`, `qnx/arbiterd`), the sensors, the plant or the rescue AI. A wrapper that breaks tick += 1 keeps every one-step result, but the history results assume tick += 1.
- "One step | S" results hold in every reachable state only because S is inductive (S-base, S-ind). S was checked in the `step_S` group, which uses the same harness and flags.
- History results hold by induction (two CBMC-checked cases), not by one CBMC run over unbounded traces.
- P4 is verified as lemmas plus a hand-written induction over the gesture's ticks (above). F2 is fixed; residuals R1-R3 (P4 section) remain and are stated.
- P2g and P5e have no CBMC verdict. Non-interference modes 2 and 3 were not run.
- The memory-safety / UB result (`step_ub`) is one step from any S state on the fixed core, in CBMC's C semantics; it is not a claim about qcc's object code, other compilers' choices for implementation-defined behaviour, or code outside `core/mw_core.c`.
- The `notargets` TRACE variant is an input restriction. No result above uses it.
