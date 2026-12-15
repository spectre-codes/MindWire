# MINDWIRE MISRA C:2012 report: cppcheck addon on `core/` (Phase 5 item 3, Track A, Dec 15 2026)

This report lists what cppcheck's open-source MISRA C:2012 addon reports on `core/` and records each finding as a deviation: its reason, and whether it is safe. **It is not a compliance claim.**
- The addon implements 131 rule checks. The list is in `evidence/phase5/misra/addon_rules.txt`.
- No tool here checked the other rules or any Directive.
- The MISRA rule texts are licensed and not in the repo. The rule headlines below are short paraphrases.

## What ran
- **Code:** `core/mw_core.c`, the only file in `core/`, md5 `7b78cd18fb85b5f827970d12370f9f9f`, the same core as in `docs/PROOFS.md`. `core/` was not changed.
- **Tool:** cppcheck 2.13.0 with its MISRA addon, in the `mw-verify-tools` image (Ubuntu 24.04). Run with `make misra` (= `scripts/misra_core.sh`, then `scripts/misra_summary.py`).
- **Command:** `cppcheck --addon=misra --std=c11 --language=c --platform=unix64 --enable=style,warning,portability,performance --inconclusive -Iinclude --suppress=missingIncludeSystem core/mw_core.c`. The exact form is in `evidence/phase5/misra/run_info.txt`.
- **Evidence** (`evidence/phase5/misra/`):

| File | Content |
|---|---|
| `cppcheck_misra_raw.txt` | every message: 112 lines; 105 MISRA (74 in `core/`, 31 in the included headers) and 7 cppcheck style messages; no addon errors or bail-outs |
| `misra_summary.txt` | counts per rule |
| `misra_by_rule.txt` | every `core/` finding with its line and source text |
| `addon_rules.txt` | the rules the addon checks |

## Summary: `core/mw_core.c`, 74 findings over 6 rules
| Rule | Category | Headline (paraphrased) | Count | Decision | Safe? |
|---|---|---|---|---|---|
| 8.7 | Advisory | no external linkage for something used in one translation unit only | 3 | deviation: the tool sees one TU, and the three functions are public API used elsewhere | yes |
| 10.1 | Required | operands of an appropriate essential type (here: `<<` on a signed operand) | 4 | deviation | yes (constants 2^40 and 2^50, defined behaviour) |
| 10.6 | Required | no composite expression assigned to a wider essential type | 14 | deviation | yes (selection between constants or values that fit; nothing is computed in the narrower type) |
| 11.9 | Required | `NULL` is the only integer null-pointer constant | 2 | deviation | yes (`p == 0` and `p == NULL` are the same comparison) |
| 12.2 | Required | shift amount below the width of the left operand's essential type | 19 | deviation | yes on every MINDWIRE target (32-bit `int`); not portable to a 16-bit `int` |
| 15.5 | Advisory | one exit point at the end of a function | 32 | deviation | yes |

The headers the core includes (`include/mw_core.h`, `mw_units.h`, `mw_wire.h`) add 31 findings of rule 2.5 (Advisory, unused macro). They are listed at the end for context and are not counted above.

## Deviation records
`core/` is frozen in Phase 5, so no finding was fixed. Each record says what a fix would look like if `core/` or `include/` is opened again.

### D-8.7: three public functions keep external linkage (3)
- **Lines:**
  - 214 `mw_validate_driver_prop`
  - 250 `mw_validate_rescue_prop`
  - 288 `mw_rear_decel_required_mm_s2`
- **Reason:** all three are declared in `include/mw_core.h`, the frozen public contract, and called from other translation units:
  - `lib/mw_sim.c` and `lib/mw_planner.c`;
  - `qnx/arbiterd/arbiterd.c`, which runs the validators at IPC receive;
  - `tools/fault_matrix.c`, `tests/test_core.c`, `tests/test_surgical_profile.c` and `proofs/`.

  cppcheck analysed `core/mw_core.c` alone, so it saw no other caller. This is a single-TU analysis limit, not a design choice.
- **Safe:** yes. Internal linkage would break the arbiter's IPC validation.

### D-10.1: left shift of a signed constant (4)
- **Lines:**
  - 290 `-((int64_t)1 << 40)`, `(int64_t)1 << 40` (gap clamp in `mw_rear_decel_required_mm_s2`);
  - 329 and 367 `MW_CORE_S_ABS_MAX_MM` = `((int64_t)1 << 50)` (position clamps);
  - 391 `(int64_t)1 << 40` (side-window distance clamp).
- **Reason:** MISRA wants the left operand of `<<` to be essentially unsigned. Each case is a constant power of two built by shifting a positive `int64_t`.
- **Safe:** yes.
  - C11 6.5.7p4 defines `E1 << E2` for a non-negative signed `E1` when the result is representable. 2^40 and 2^50 fit in `int64_t`, so the compiler folds them to constants.
  - CBMC's `--undefined-shift-check` found no failure in one step from any state satisfying S, with any input (`step_ub`, 2,674 checks, `evidence/phase5/fix/cbmc_step_ub.txt`).
- **Fix if reopened:** `INT64_C(1099511627776)` / `INT64_C(1125899906842624)`, or `(int64_t)((uint64_t)1u << 40)`.

### D-10.6: a conditional's value assigned to a wider type (14)
- **Lines:** 344, 349, 351, 474, 527, 529, 531, 566, 596, 791, 808, 809, 974, 1038.
- **What they are.** Every one is an assignment of a `?:` whose second and third operands are:
  - the constants `1u`/`0u` (344, 349, 351, 808, 809), which give `uint32_t` flags;
  - cue or phase constants from `mw_wire.h` (527, 529, 531, 974);
  - `1`/`-1`/`0` (566, 596);
  - the trust constants 500/200 (791) or `-MW_RMF_DECEL_NOMINAL_MM_S2`/`0` (1038);
  - in one case (474) an `int32_t` parameter and an `int32_t` constant, assigned to `int64_t`.
- **Reason.** MISRA gives a small constant the essential type of the smallest type that holds it (for example `1u` is essentially `unsigned char`). The `?:` therefore has a narrower essential type than its target.
  - Under MISRA's definition, a `?:` is a composite expression only when its second or third operand is composite. In none of these is either operand composite (they are constants or a plain object), so these look like over-approximations by the addon.
  - We record them as deviations anyway: without the rule text in the repo we cannot settle it.
- **Safe:** yes. Rule 10.6 guards against arithmetic done in the narrow type and widened too late, for example `u16 * u16` assigned to `u32`. Here nothing is computed: one of two values that fit the target is selected and then widened.
- **Fix if reopened:** cast each constant to the target type, e.g. `(uint32_t)1u`.

### D-11.9: `p == 0` instead of `p == NULL` (2)
- **Lines:** 219 and 254, the NULL guards of the two validators.
- **Reason:** the core includes only `<stdint.h>` and the project headers, and `NULL` comes from `<stddef.h>`.
- **Safe:** yes. Comparing a pointer with the integer constant 0 is a null-pointer comparison (C11 6.3.2.3), so the result is the same.
  - P8d is "NULL => MW_E_TYPE". CBMC verified it for both validators (`docs/PROOFS.md`, VALIDATORS), and the item 3 property fuzzer checks P8 on every step.
- **Fix if reopened:** `#include <stddef.h>` and `p == NULL`.

### D-12.2: event/flag bits `1u << n` with n >= 8 (19)
- **Lines:** 216-217 (`MW_DRV_F_SRC_*`), 743, 745, 747, 755, 781, 819, 878, 900, 902, 904, 911, 913, 939, 984, 1157, 1159, 1161.
- **What they are.** Every one is a use of a frozen macro from `include/mw_wire.h`:
  - `MW_EV_*` = `(1u << 0)` .. `(1u << 20)`;
  - `MW_DRV_F_SRC_*` = `(1u << 8)` .. `(1u << 11)`.
- **Reason:** MISRA's essential type of `1u` is `unsigned char` (8 bits), so any shift by 8 or more is flagged. In C, `1u` is `unsigned int`.
- **Safe on every MINDWIRE target:** yes.
  - gcc and qcc on x86_64 and aarch64le have a 32-bit `unsigned int`, so `1u << 20` is well defined.
  - CBMC's undefined-shift check (`step_ub`) and the UBSan runs (`make ubsan-test`, and the item 3 fuzz targets built with `-fsanitize=undefined`) found no shift fault.
- **Not portable:** on a platform with a 16-bit `int`, `1u << 16` and above would be undefined. Nothing in `include/` asserts the width of `int`.
- **Fix if reopened:** `((uint32_t)1u << n)` in `mw_wire.h`, plus `_Static_assert(UINT_MAX >= 0xFFFFFFFFu, ...)`.

### D-15.5: early returns (32)
- **Lines:** 187 (`lane_of`); 220-278 (13 rejection returns in the two validators); 296, 299, 303 (`mw_rear_decel_required_mm_s2` saturations); 508; 574-608 (question result codes); 631, 643; 705, 709; 929, 932 (authority selection); 1021.
- **Reason:** the validators and guards reject as soon as a check fails ("invalid = absent"). One exit would need a status variable threaded through 10-15 checks, which reads worse and is easier to get wrong.
- **Safe:** yes. This rule is Advisory.
  - Every path through these functions is inside the CBMC one-step results (P8a-d for the validators; P1-P7, O1-O10 and `step_ub` for the rest), and every loop was unwound completely.
  - The item 3 fuzzers run all of these paths with sanitizers on.

## Context: findings in the included headers (not counted above)
Rule 2.5 (Advisory, unused macro declarations): `include/mw_wire.h` 28, `include/mw_units.h` 2, `include/mw_core.h` 1.
- The headers are the shared wire contract of all seven daemons, the libraries and the host tools, so `core/mw_core.c` uses only some of their macros.
- **Safe:** yes. Unused macros generate no code.

## cppcheck's own messages (not MISRA)
- **6 × `variableScope` (style):** a local could be declared in an inner block (lines 445, 570, 571, 681, 703, 926). No behaviour change.
- **1 × `unusedStructMember`:** `mw_tgt_view::_pad0` (line 362). This is explicit padding, required by the build's `-Wpadded`.

## Limits (stated, not hidden)
- The open-source addon is a subset checker: 131 rule checks.
  - Rules outside `addon_rules.txt`, and all Directives (for example Dir 4.1 run-time failures, Dir 4.6 basic numerical types), were not checked by any tool here.
  - Some run-time aspects are covered by other evidence: `step_ub` (CBMC) and the sanitizer fuzzing in `docs/PHASE5_NOTES.md` item 3.
- The addon analysed one translation unit. Rules about linkage and identifiers across units (5.x, 8.x) are only as good as that view, as D-8.7 shows.
- The MISRA findings in the 7 daemons, `lib/` and the host tools were not looked at: the item covers `core/` only.
- "Safe" means: no behaviour change or undefined behaviour on the MINDWIRE targets (gcc/qcc, x86_64 and aarch64le, 32-bit `int`), with the evidence named in each record. It is not an assessor's sign-off.
