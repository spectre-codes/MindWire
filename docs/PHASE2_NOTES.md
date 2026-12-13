# Phase 2 working notes (Track A)

Scope (user, Dec 11): HANDOFF items 1, 2, 3 and the go/no-go script. Item 4
(`host/bridge/`, `host/web/`) belongs to Track C. Contracts in `include/` stay
frozen (wire v1): nothing below changes a header.

## Layout

| Path | What | Reused in Phase 3 by |
|---|---|---|
| `core/mw_core.c` | pure integer decision core (`include/mw_core.h`) | arbiterd, WASM page, CBMC |
| `lib/mw_plant.[ch]` | portable plant: road, traffic, ego, red twin | plantd |
| `lib/mw_score.[ch]` | classical advisory score (per-driver RLS + evidence) | driver_detd |
| `lib/mw_synth.[ch]` | scripted driver patterns (freeze, automatism, clonic, ...) | driver_detd / supervisord |
| `lib/mw_planner.[ch]` | classical rescue planner with path predictions | rescue_aid (classical first) |
| `lib/mw_ndjson.[ch]` | bounded NDJSON parser (wheel, ctl) and writers | driver_detd, telemetryd |
| `lib/mw_sha512.[ch]` | SHA-512 for the evidence hash chain (Monocypher replaces it in Phase 4) | arbiterd |
| `host/sim/mw_hostsim.c` | Linux runner, same ports as QNX: 7001 wheel in, 7002 telemetry out + ctl in | (host only) |
| `tests/test_*.c` | host unit and property tests | |
| `scripts/gonogo.py` | Phase 2 gate on recorded driving | |

## Conventions decided

- Steering sign: positive hand wheel / road wheel = steer left (ISO 8855). `d` is + left.
  Track C must map phone tilt and mouse so that positive `wheel_mrad` steers left.
- Core-private tuning constants live in `core/mw_core.c` as `MW_CORE_*`, not in `mw_units.h`.
- The core re-validates `in->driver` and `in->rescue` every tick; an invalid proposal counts as absent.
- Longitudinal under DRIVER: pedals map to accel; both pedals 0 holds speed (the plant has no drag,
  like cruise control). Driver braking maps to at most 4 m/s^2; harder braking only via AEB (P5).
- Wheel input lost = proposal invalid, not alive, too old, INPUT_VALID clear, or sample age > 200 ms.

## Steering question (core)

- First 100 ms after the cue do not count (ISO 17488 counts responses 100-2,500 ms).
- Hand-wheel reference = most-away position from the cue side, tracked from 100 ms until a start.
- Start: hand wheel >= 15 mrad toward the cue from that reference, within 1.5 s.
- Wrong side: before a start, the car moves >= 200 mm away from the cue.
- Oscillation: more than 2 direction reversals of the filtered hand-wheel rate (deadband), or a jerk.
- Pass: started, and the car moved >= 100 mm toward the cue (from its position at the cue) within 3.0 s.
- Lane-keeping support holds the car at its position at the cue during a question, so only the driver can answer.
- ASK2 carries the spoken check-in. RMF starts only after Q2 fails AND at least 5 s after the first
  warning (pending GRVA/2026/33). Purposeful input held 300 ms during the check-in cancels.
- `rmf_t0` holds the first-warning tick until RMF_START, then the intervention start tick.

## Score (lib, advisory)

- Recovers only on positive evidence of driver corrections; decays on unanswered path error and on
  prolonged stillness. Support masking a frozen driver must not raise the score.
- Probe questions for the go/no-go: the driver layer forces the score low until Q1 starts.

## Host runner

- Single-threaded 1 kHz loop, non-blocking sockets polled each tick, deterministic.
- World holds until the first wheel sample arrives.
- Recording (`recordings/*.jsonl`) logs the tick each wheel/ctl line was applied, so `--replay` is bit-exact.
- Evidence: real SHA-512 hash chain over `mw_evidence_t`; `sig` is all zeros until Phase 4 signing.

## Progress

- [x] core compiles: -Werror -Wpadded, -Wconversion clean, -fanalyzer clean, builds with -mgeneral-regs-only (no FP)
- [x] core tests: tests/test_core.c, 15k checks + 3M-tick randomised P1-P3,P5-P8 run; clean under UBSan (trap mode,
      because this Fedora box lacks the libasan/libubsan runtimes)
- Core decisions made while building: lost input steers L*kappa plus full support; 10 s refractory after a
  question before the score may ask again; LC target area chosen once at LC_ALLOWED (no shoulder then = stop in
  lane); AEB and PROP_REJECTED events are raised by the wrapper (edge of out->aeb_active, IPC validation);
  STOPPED authority is FALLBACK.
- [x] plant (lib/mw_plant.[ch]) + wrapper glue (lib/mw_arbiter.[ch], shared with arbiterd) + tests/test_plant.c
      Closed loop highway_truck: freeze 12.0 s, twin hits truck 18.9 s, RMF 20.0 s, truck blocks LC 2.6 s,
      two LCs, stopped on shoulder 47.4 s, MINDWIRE car never crashes.
- Plant decisions: crown -0.06 m/s^2 + OU gusts (sigma 0.10, tau 3 s); 2 lanes + 3 m shoulder, ego starts in
  lane 1; truck paces the ego's blind spot until 6 s after hazards, then overtakes at 90 km/h; no arbiter
  command for 10 ms = plant holds lane and brakes 1.5 m/s^2; twin EDSS after any check fails for 3 s.
  Twin eyes check = EYES_OPEN && FACE_SEEN, so the driver layer must set both when no camera runs.
- [x] score (lib/mw_score), synth patterns (lib/mw_synth), driver layer with probes (lib/mw_driver),
      classical planner (lib/mw_planner), whole-system tick (lib/mw_sim), tests/test_sim.c
- Synthetic results (seeded, NOT go/no-go evidence): alert model 15 min x2 + 5 min, 68 probes all pass,
  0 score-triggered questions; freeze Q1 at 6.9 s (curve) / 14.2 s (straight, truck); clonic 3.0 s;
  stuck throttle 13.1 s; slow drift: no question (check-in + support only, as the brief says).
  Known gap: automatism is not caught by the classical score (car crashes at 31.6 s in the test);
  mind_net is meant to close it. Reported, not asserted.
- Score design (final): driver-only shadow path (support cannot mask a frozen driver); unanswered predicted
  drift (1.5 s preview, band 2.5 x calm wander, 0.35..0.6 m, grace 1.0 s, 400 pm/s); answered = wheel moved
  >= 4 mrad the right way, or past the hold angle, or the error shrinks vs the demand's lane, or active intent
  (>= 8 mrad past a 2 s baseline toward the deviation); lane crossing must settle in 5 s (200 pm/s);
  oscillation 4 fast reversals in 1 s (400 pm/s); recovery 300 pm/s only with movement in the last 3.5 s.
  RLS residual energy (res_e) is computed and logged but not used (it did not separate patterns).
- Core changes from this round: score-triggered Q waits for |v_lat| <= 250 mm/s (max 3 s), and v >= 8 m/s;
  Q2 waits for steady too unless input is lost; wrong side needs 400 mm away; support ramps 0 at 600 ->
  full at 300.
- [x] ndjson (lib/mw_ndjson) + sha512/evidence chain (lib/mw_sha512) + tests/test_ndjson.c: SHA-512 vectors
      incl. 10^6 'a' streamed; 1-bit tamper fails; 5M random/mutated lines ending at a PROT_NONE page: no
      read past len; clean under UBSan trap mode. t_host_ms accepts epoch ms (up to 2^53), stored mod 2^32.
- Gap for Phase 3: mw_plant_state_t has no twin-check field, so telemetryd cannot fill twin_checks from shm.
  Options: bits 8-11 of twin.status (needs wire v2) or a plantd devctl.
- [x] host runner (host/sim/mw_hostsim.c): 180 s session replays bit-identical; telemetry passed jsonschema
- [x] scripts/gonogo.py: alert self-test PASS; injected freeze -> FAIL (Q1 reason 1 + intervention)
- [x] docs/HANDOFF.md rewritten as the three-track master handoff (Dec 11). The real go/no-go on the
      user's own mouse driving is still open (needs Track C's bridge + cockpit).
