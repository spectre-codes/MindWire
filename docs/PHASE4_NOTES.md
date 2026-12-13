# MINDWIRE Phase 4A notes: signed evidence, offline verifier, neural runtime, proc telemetry, surgical reuse (Track A, Dec 12 2026)

**Status.** Exit gates pass on the host and in the QNX cross-build:
- `make host-test`: 9 suites, 0 warnings, 0 failures (contracts, core 15,257, plant 47,461, ndjson 62, sim 142,139, phase3 41, verify 29, nn 42, surgical 45 checks).
- `make qnx` (x86_64 and aarch64le daemons, `mw-verify`, `test_nn`) and `build/secpol/mindwire_policy.bin` (`secpolcompile -m`): 0 warnings, forced full rebuild.
- `make ubsan-test` passes too (see the Makefile fix below).

**Nothing in this phase has run on the QNX target.** QEMU was not booted, by instruction. These items are built but not yet observed live:
- arbiterd's signing, its key file and devctl
- the `proc` lines
- the 0660 ctl node
- probe 6

Wire v1, `docs/telemetry_v1.schema.json` and `core/mw_core.c` (md5 `ec9b3c04…`) are unchanged.

## 1. Monocypher 4.0.3, SHA-512 and Ed25519
- **Source.** Downloaded from `github.com/LoupVaillant/Monocypher/releases/download/4.0.3/monocypher-4.0.3.tar.gz`. SHA-256 `8cc9bc34…d8ee66` matches. Vendored verbatim and flat in `third_party/monocypher/`: `monocypher.[ch]`, `monocypher-ed25519.[ch]`, `LICENCE.md` (BSD-2 / CC-0).
- **Build rule.** It has its own rule (`-std=c99 -pedantic -Wall -Wextra -Werror`), without the `-Wpadded`/`-Wconversion`/`-Wcast-align` layout checks. Host objects are `build/host/obj/mono_*.o`; the QNX objects go into `libmw.a`.
  - `lib/mw_sha512.h` includes `monocypher-ed25519.h` inside a `#pragma GCC diagnostic` push/pop that exempts only that header from `-Wpadded` (`crypto_poly1305_ctx` has tail padding). MINDWIRE's own structs keep the check.
- **`lib/mw_sha512.[ch]`** is now only a wrapper: `crypto_sha512_*`, `crypto_ed25519_key_pair/sign/check` and `crypto_wipe`. It contains no cryptography of its own.
- **Digests are identical:**
  - 400 random-length buffers give the same digests from the old FIPS code and from Monocypher.
  - The FIPS vectors in `test_ndjson` (including 10^6 × 'a', streamed) pass unchanged.
  - Replaying the same freeze recording through the old and new `mw_hostsim` gives the same 12 evidence `hash`/`prev_hash` values. Only `sig` changes, from zeros to Ed25519. Every other telemetry line and the replay recording are byte-identical.
- **One definition of what is signed.**
  - `hash` = SHA-512 over the 256-byte record with `hash`/`sig` zeroed (unchanged).
  - `sig` = pure Ed25519 (RFC 8032) over the 64 bytes of `hash`. Struct layout never enters verification.
  - Helpers: `mw_evkey_from_seed`, `mw_evkey_wipe`, `mw_evchain_set_key`, `mw_evidence_hash`, `mw_evidence_sign`, `mw_evidence_sig_ok`, `mw_evidence_verify_signed`.
  - `mw_evchain_append()` keeps its signature. It signs when a key is set.
- **Ed25519 is checked against Monocypher's own upstream vectors**, from `tests/vectors.h` in the verified tarball (generated there with libsodium and ed25519-donna). The checks are seed → public key, signature bytes, check, and that the seed is wiped. One vector has exactly a 64-byte message, which is what the evidence helper signs.

### Keys
- **arbiterd (QNX), as root at startup, before any thread exists:**
  - It reads 32 bytes from `/dev/urandom` in a loop that retries EINTR and short reads. On any failure it exits 1 (fail closed), and supervisord logs it.
  - `crypto_ed25519_key_pair` wipes the seed.
  - The public key goes to the log and to `/tmp/mindwire/evidence.pub` (64 hex digits). It is also served by the read-only devctl `MW_QDCMD_EVID_PUBKEY` (0x45, `mw_qx_pubkey_t`: key, alg, records signed) on `/dev/mindwire/evidence` (uid 1004 / root, as before).
  - Signing happens only in the evidence thread (prio 12, CPU 1). The control thread on CPU 0 still only queues: no crypto, no disk.
  - SIGTERM/SIGINT are blocked in every other thread. The control thread then returns, the evidence thread stops using the key (with an acknowledgement, at most 200 ms), and `crypto_wipe` clears the secret key.
  - **A respawned arbiterd starts a new chain (index 0) with a new key and a new `.pub`.**
- **mw_hostsim:**
  - The key comes from `/dev/urandom` by default.
  - With `--key-seed N`, or under `--replay`, it is a deterministic **TEST key**: SHA-512(`"MINDWIRE mw_hostsim TEST evidence key v1"` ‖ le64(N)), first 32 bytes. Under `--replay`, N defaults to the recording's seed.
  - The public key goes to stderr and to `NAME.pub` next to every recording (`recordings/NAME_TS.pub`) and every `--telemetry-out FILE` (`FILE.pub`).
  - Recordings never contain evidence lines, so `gonogo.py`'s replay identity cannot be affected. A replayed `--telemetry-out` is now byte-identical too, signatures included (checked: two replays, same bytes).
- **The schema's `hello` has no key field** (`additionalProperties: false`), so it was not touched.

## 2. Offline verifier: `tools/mw-verify` (+ `lib/mw_evverify.[ch]`)
`mw-verify --pubkey HEX|FILE [--t-ns auto|tick|tick1] [--quiet] CAPTURE|-` is built for the host (`build/host/mw-verify`) and for QNX x86_64 / aarch64le.

**Checks on every `evidence` line, in capture order:**
1. **Index continuity.** The first record anchors the chain; index 0 must have an all-zero `prev_hash`. Each later record must be exactly the previous index + 1, so a gap, a repeat or a reordering fails.
2. **Linkage.** `prev_hash` equals the previous record's `hash`.
3. **Record hash.**
4. **Ed25519 signature** over the hash. A zero `sig` counts as unsigned and fails.

The verifier uses the shared `lib/mw_sha512` helpers.

**Exit codes and diagnostics:**
- Exit 0 only when there is at least one record and every record passed.
- Exit 1 on any failure, with one `FAIL line N: index I: reason` per failure.
- Exit 2 on a usage or I/O error.

**Line handling:**
- The reader `mw_nj_parse_evidence()` in `lib/mw_ndjson.c` is strict:
  - schema key order
  - lowercase hex, as the schema pattern requires
  - bounded; no read past the line
  - blanks between tokens are tolerated
- Other schema lines are skipped. A line that is neither (for example a damaged `"t"`) fails, so a record cannot vanish quietly.

**t_ns (a gap found in this phase).**
- The record hash covers `t_ns`, but the frozen NDJSON evidence line has no `t_ns` field.
- The record's `t_ns` is plant time (tick × 1 ms):
  - arbiterd stamps the tick it decided on: `t_ns = tick` ms
  - mw_hostsim stamps after its plant step: `t_ns = (tick + 1)` ms
- `mw-verify` rebuilds `t_ns` from the tick. In `auto` mode the first record fixes the convention and every later record must match it.

**Tests** (`tests/test_verify.c`, about 1.3 s, in `host-test`):
- Genuine captures pass under both conventions, mixed with other line types.
- These fail: a wrong key, an unsigned capture, a forced wrong convention, a missing / reordered / repeated record, a forged genesis, and a capture with no evidence. A capture that starts mid-chain passes and is reported as anchored.
- **Every single-bit flip of a middle and of the last record's payload (index, tick, event, values), `prev_hash`, `hash` and `sig` is rejected, and so is every single-bit flip of those lines' text: 12,338 tampers, 0 accepted.**
  - Event-id flips to values of 21 or more (54 of them) have no NDJSON form (the event_code enum), so they cannot appear in a capture. The test counts them separately.

**Live CLI check on a replayed freeze** (12 records, mw_hostsim t_ns): PASS. Each of these exits 1 with its own diagnostic: one changed value digit (hash mismatch), one changed `sig` hex digit (bad signature), one deleted record (`missing index 6..6`), a wrong key.

**Limits (stated, not hidden):**
- A hash chain cannot prove that nothing was cut off after its last record. Compare the record count with the event lines and the report.
- The public key must come from a channel you trust (the `.pub` file or the devctl), never from the capture itself.
- Across an arbiterd respawn the capture holds two chains with two keys. Verify them separately.

## 3. Neural forward pass: `lib/mw_nn.[ch]`, `tests/test_nn.c`
- **ABI.** Implements `include/mw_weights_abi.h` v1 exactly: magic `MWNN`, `(x-mean)/std` from the pool, `MW_NN_DENSE` and dilated `MW_NN_CONV1D_CAUSAL` with left-zero padding, linear/relu/tanh, at most 8 layers, no heap, no globals.
- **`mw_nn_validate()`** checks magic, ABI, id and shape, every pool offset (wrap-safe), layer chaining, `std > 0`, that all pool floats are finite, and scratch.
- **`mw_nn_forward()`** rejects non-finite inputs, non-finite normalised values and non-finite outputs.
- **Tensor rules for Track B** are written in `lib/mw_nn.h`:
  - inputs are time-major, oldest first
  - conv tap `kernel-1` is the newest step, as PyTorch `F.pad(x,(pad,0))` + `Conv1d`
  - a dense layer takes either the newest step or the time-major flatten
- **Classical stays the default.** The Makefile sets `-DMW_HAS_MIND_NET=1` / `-DMW_HAS_RESCUE_NET=1` only when `include/generated/mw_model_mind.h` / `mw_model_rescue.h` exist (`$(wildcard ...)`, passed through `INC` to every MINDWIRE unit; the core still gets `-Iinclude` only, `-mgeneral-regs-only`). Without them, `mw_driver.o` and `mw_planner.o` are byte-identical to the Phase 3 objects, and `test_sim` gives the same numbers. `include/generated/` does not exist yet, so the hooks have not run with real weights.
- **mind_net** (`lib/mw_driver.c`):
  - It keeps a 20 Hz ring of 64 steps × 6 features (HANDOFF C.1; curvature is `curv_upm[2]` = 1 s ahead).
  - Fused score = `min(classical, 1000·sigmoid(logit))`, so the net can only lower the advisory score, which can only trigger a question.
  - The net is ignored when the model is invalid, the window is not yet full, the forward pass fails, or `logvar > 2`. Stale input empties the ring.
- **rescue_net** (`lib/mw_planner.c`):
  - It takes 16 inputs and gives 10 outputs.
  - The classical plan is always computed first. The net replaces it only when every output is finite and in wire range.
  - Its lane-change request counts only in RMF_HOLD after the 5 s countdown. Its stop request counts only on the shoulder.
  - The arbiter still validates every proposal and demotes the AI on missed predictions.
- **`test_nn`** (42 checks, about 1 ms):
  - Dense and dilated causal conv match hand-computed values to within 1e-4, including tap and causality checks.
  - 30 rejection cases (bad magic/ABI, bounds and offset wrap, chaining, scratch, std ≤ 0, NaN/Inf weights, inputs and outputs).
  - `test_nn --vectors ml/vectors_<name>.json` checks Track B's PyTorch outputs against the compiled-in model; the format is in the file header. Exit codes: 0 pass, 1 mismatch, 2 cannot check.
  - Built for host, x86_64 and aarch64le (`build/<arch>/test_nn`), so the 1e-4 check can run on both target arches once Track B ships.

## 4. `proc` telemetry and the surgical reuse test
- **Writer.** `mw_nj_proc()` writes exactly the schema's `proc` object (name/state enums, at most 16 entries). The JSON Schema check passed: 17 proc lines, 12 signed evidence lines, 3,600 state lines, 0 errors.
- **Message flow stays one way, telemetryd → supervisord:**
  - supervisord keeps a 32-entry ring of process events (start, stop, continue, death, respawning), guarded by its existing mutex. Its own start is the first entry. The probe run is not reported (not a schema process).
  - telemetryd drains up to 8 events every 20 ms with `MW_QDCMD_CTL_PROCS` (0x71, `mw_qx_procs_t`). The handler never waits: it uses `pthread_mutex_trylock` and answers EAGAIN when busy.
  - telemetryd writes one `proc` line per event: the whole table after that event. A new 7002 client gets the current table right after `hello`.
- **The ctl node is now 0660** (`0:1000`), in supervisord's attach and in `mount_point` in `qnx/secpol/mindwire_policy.txt` (`rw-rw----`).
  - telemetryd opens ctl O_RDWR. The drain needs the read side; a write-only fd gets EBADF.
  - `ctl_open` still refuses every uid except root and 1004.
  - So probe 6 (uid 1000) is expected to get EACCES with no policy and EPERM under the policy (`telemetry_t` is still the only type that may connect). **This is expected, not yet re-run live.**
- **Surgical profile** (`tests/test_surgical_profile.c`, 45 checks, 0.02 s): the unmodified core runs a tele-operated surgical console profile through a unit-mapping adapter. 1 core mm = 1 tool µm; time and angles are unscaled; the mapping table is in the file header.
  1. **Alert tracking:** DRIVER authority throughout. One scripted detector false alarm is answered.
  2. **Tremor/freeze:** two questions, then a park 5,000 ms after Q1, never toward a "vessel" alongside, then stopped.
  3. **Assist prediction drift:** the assist is demoted to FALLBACK 649 ms after the drift starts.
  4. **Reclaim:** tremor and jerks never reclaim; a purposeful gesture does, 307 ms after it starts.
  5. **Adapter:** a NaN handle reading counts as lost input.
  - It is a demonstration of reuse, not a medical device or a surgical claim.
  - A finding about the core: its purposeful-input timer keeps running while the hand is still, inside the 120 mrad/s dead band. A held step of at least 60 mrad for 300 ms therefore counts as purposeful. The test moves the handle the other way first so its timing starts clean.

## Other changes
- **`Makefile`:**
  - Monocypher rule and `MONO_INC`
  - `NN_DEFS` auto-enable
  - `lib/mw_evverify.c` and `lib/mw_nn.c` in `LIBS`
  - `verify` target
  - `test_verify`, `test_nn` and `test_surgical_profile` in `host-test`
  - QNX `mw-verify` and `test_nn`
- **`ubsan-test` fix (the failure predates this phase).** It ran the core's random run for only 1M ticks, which never reaches the deep phases (`test_core.c:726` failed with untouched sources and the old flags). It now runs 3M ticks, like `host-test`, and passes in 1.5 s. The UBSan `ndjson` build now also covers the evidence reader and the proc writer.
- **`test_ndjson`:** exact proc-line bytes, refusal of more than 16 entries and of unknown names/states, a field-by-field evidence round trip, 9 refused line edits, and 300,000 mutated evidence lines ending at a PROT_NONE page.
- **telemetryd** build string is now `mindwire qnx phase4 wire v1` (hello `build`). mw_hostsim's is unchanged.

## Files
| File | What |
|---|---|
| `third_party/monocypher/*` | Monocypher 4.0.3, verbatim (5 files) |
| `lib/mw_sha512.[ch]` | Monocypher wrappers, evidence chain, Ed25519 helpers, hex |
| `lib/mw_evverify.[ch]`, `tools/mw-verify/mw_verify.c` | capture verifier (library + CLI) |
| `lib/mw_ndjson.[ch]` | + `mw_nj_proc()`, `mw_nj_parse_evidence()` |
| `lib/mw_nn.[ch]`, `lib/mw_driver.[ch]`, `lib/mw_planner.[ch]` | forward pass; `#ifdef` hooks (classical default) |
| `host/sim/mw_hostsim.c` | signing, `--key-seed`, `.pub` sidecars |
| `qnx/arbiterd/arbiterd.c` | urandom key, signing in the evidence thread, pubkey devctl, clean-exit wipe |
| `qnx/supervisord/supervisord.c`, `qnx/telemetryd/telemetryd.c` | proc-event ring + drain, `proc` lines, ctl 0660 / O_RDWR |
| `qnx/common/mw_qxwire.h`, `mw_qnxd.h` | `mw_qx_pubkey_t`, `mw_qx_procs_t` (static-asserted), devctls 0x45 / 0x71 |
| `qnx/secpol/mindwire_policy.txt` | ctl `mount_point` → `rw-rw----` |
| `tests/test_verify.c`, `tests/test_nn.c`, `tests/test_surgical_profile.c` | new suites in `host-test` |

## Open, for the next live session (user boots QEMU)
- Phase 3 smoke with the Phase 4 binaries. Expected additions:
  - `/tmp/mindwire/evidence.pub` exists
  - `mw-verify --pubkey` on the captured `_telemetry.ndjson` passes with `t_ns = tick ms (arbiterd)`
  - `proc` lines appear on kill/respawn and pass the schema
  - probe 6 is still EACCES (no policy) and EPERM (policy)
  - arbiterd logs "secret key wiped" on supervisord shutdown
- Track B: ship `include/generated/mw_model_*.h` and `ml/vectors_*.json`, then run `test_nn --vectors` on x86_64 and aarch64le.
- `scripts/qnx_phase3_smoke.sh` does not run `mw-verify` yet. Add it when the live session runs.
