# MINDWIRE Phase 3 notes: QNX 8.0 daemons (Track A, Dec 11 2026)

**Status.** Steps 1-5 build clean for x86_64 and aarch64le (`make qnx`: `-Wall -Wextra -Werror -Wshadow
-Wcast-align -Wformat=2 -Wstrict-prototypes`, 0 warnings). `make host-test` passes, including
`tests/test_phase3.c` (41 checks). **Step 6 passed live on the QNX 8.0.0 QEMU target (Dec 11 2026, 0 failed
checks): first `evidence/phase3_20261211_225410.txt`, then on the final code (secpol-aware daemons, spawn
priority, stamp-ahead fix) `evidence/phase3_20261211_232132.txt` (54 checks), each with `_telemetry.ndjson`.**
Step 7 (secpol fast path) passed live too: see the section below. All timing figures are QEMU numbers (KVM, 4 vCPU), not bare-metal WCET.

## Step 6 live result (`evidence/phase3_20261211_225410.txt`; final code: `..._232132.txt`, same results)
Fixed world: plant seed 445397932 (`MW_SEED`), the same world as `mw_hostsim --seed 445397931`.
| Check | Result |
|---|---|
| host gates, deploy, system up | PASS (`make host-test`, `make qnx`, 5 paths, telemetryd, jailed rescue_aid) |
| uids after the drop | plantd 1003, arbiterd 1002, driver_detd 1001, rescue_aid 1000, telemetryd 1004, supervisord 0 |
| priorities / CPUs (pidin) | plantd 64f cpu0; arbiterd 65f cpu0 + pool 3 x 20f; driver_detd 19f cpu2; rescue_aid SPORADIC 16/10 cpu3; telemetryd 15f; supervisord 18f |
| breakout probes, direct and via supervisord's handle | 7/7 denied both ways: EACCES, EPERM, EPERM, EPERM, EPERM (FIFO 17, 21 and 66 each), EACCES, ESRCH |
| acted freeze (live wheel on 7001, then still) | Q1 13.1 s, RMF 18.1 s, R79 lane change approved, stopped on the shoulder 43.1 s after the freeze; no crash in 2,888 states. **mw_hostsim in the same world: 13.1 / 18.1 / 43.1 s** |
| rescue_kill (SIGKILL rescue_aid while it holds authority) | AI_GONE 10 ms after the command's tick; FALLBACK in 314/1,722 RMF states; stopped on the shoulder; supervisord respawned it once; plantd logged 3 revoke calls |
| cpu_hog (hogd: 4 threads FIFO 14, one per CPU) | rescue completed; 1,000 ticks/s over 46 s, 0 late ticks during the hog; longest telemetry gap 19 ms |
| telemetry | 0 bad lines; `docs/telemetry_v1.schema.json` PASS |

1 kHz loops over the whole run (160,000 gaps): plantd worst 5.591 ms (in the first 10 s after start), p99
1.13 ms, 1 gap > 2 ms; arbiterd worst 5.588 ms, p99 1.12 ms, 2 gaps > 2 ms. driver_detd (19, not a control
loop): worst 15.2 ms, 10 gaps > 2 ms, the worst ones between 1522 s and 1542 s, partly before the hog started.
Not explained yet; it is reported as measured.

## Step 7 live result: secpol fast path (`evidence/phase3_20261211_231158_secpol.txt`; final code: `..._232437_secpol.txt`, 60 checks; 0 failed in both)
`MW_SECPOL=1 scripts/qnx_phase3_smoke.sh` copies `build/secpol/mindwire_policy.bin` (from
`qnx/secpol/mindwire_policy.txt`, compiled with `secpolcompile -m`, so it is mutable) and the SDP's
`secpolpush` to the target. It links `/proc/boot/secpol.bin` to the policy, pushes it, checks that a new SSH
login still works, starts `on -T supervisord_t supervisord`, and then runs every Step 6 check plus the checks
below. **The policy lives in RAM: restarting QEMU removes it.** The target was restarted afterwards and
re-checked without a policy.

| Check under the policy | Result |
|---|---|
| a new SSH login works after the push | PASS (it failed until the sshd rule below was added) |
| types | supervisord `supervisord_t`, rescue_aid `rescue_t` (their start lines, from `secpol_type_id()`); the other daemons by `secpol_posix_spawnattr_settypeid()` in supervisord |
| `secpol_resmgr_attach()` | the policy's `mount_point` owner and mode applied on all 5 paths (logged by each daemon) |
| channel MAC, same uid 1000 | `on -T driver_t ... ls -l /dev/mindwire/steer` works; `on -T hogd_t ...` gets EPERM (the path is mode 0666, so only the type differs) |
| probes, both ways, rescue_aid as `rescue_t` | 7/7 denied. Probes 1 and 6 now get **EPERM: the policy refuses the connect** before the uid check (EACCES without a policy). secpolmonitor shows the policy refusing setuid(0), IO, PRIORITY 17/21/66 and the rack/ctl connects |
| freeze / rescue_kill / cpu_hog | identical to Step 6: Q1 13.1 s, RMF 18.1 s, stopped 43.1 s; AI_GONE 8 ms after the kill, then FALLBACK, a respawn into `rescue_t`, 3 revoke calls; 1,000 ticks/s, 0 late ticks during the hog; schema PASS |

What the policy does:
- **Mandatory access control on the five channels.** Only `plantd_t` may attach rack/plant, only `arbiterd_t`
  steer/evidence, and only `supervisord_t` ctl. Only `arbiterd_t` may connect to the rack, and only
  `telemetry_t` to evidence and ctl. The plant and steer channels are open to the daemon types that use them.
  This is on top of the uid/mode checks, which still apply.
- **rescue_aid is confined by the policy, not only by its own calls.** `rescue_t`: everything not listed is
  denied and locked. While root it may set uid 1000, gid 0 (`setgroups(0, NULL)`) and 1000, and priorities
  1..16. After the drop it keeps only priorities 1..16, and spawn/fork are left unlocked so that its own DENY
  call takes effect.
- **The trusted daemons keep root's default abilities** (`default_priv`) and drop them in code as before.
  Narrowing them type by type with `secpolmonitor -ap` is follow-up work.
- **The already-running base system (type 0) is unchanged** (`allow default self:ability { default_priv }`).

What the live run found (each fixed and re-run):
1. **SSH lock-out.** sshd is secpol-aware: under a policy it switches its pre-auth child to a derived type
   instead of a uid. With no `derive_type default privsep ...` rule, every new login died with
   `fatal: unable to resolve privilege separation type: Security type invalid [preauth]` (slog2info). The child
   still drops to the sshd user, so `sshd_privsep_t` may set exactly uid/gid 15 while root, and nothing else.
   Recovery the first time was a QEMU restart. After that, an SSH ControlMaster connection opened before the
   push kept a working shell while the rule was fixed.
2. **Spawning into `rescue_t` was refused** (`rescue_t lacks ability PRIORITY(18) as root`). A child starts at
   supervisord's priority 18, which is above the cap the policy locks. supervisord now spawns every child at 10,
   and each daemon sets its own priority as before.
3. **The jail failed closed** (`rescue_t lacks ability SETGID(0) as root`): `setgroups(0, NULL)` is checked as
   setgid 0, so `setgid:0,1000` is allowed in the root domain.
4. Without a policy file, `secpol_get_type_name(NULL, ...)` gives nothing; the type lookup now opens it.

Risks and limits (stated, not hidden):
- `allow_attach default /...` (the documented rule for pushing into a booted system) also gives type-0
  non-root processes PATHSPACE. No MINDWIRE process is type 0 under the policy.
- Typed processes may connect only to type-0 channels and to those the policy names: a new system service with
  its own type would need a rule.
- Once the policy is pushed, an untyped `supervisord` start (the Step 6 smoke) still types its children. The
  smoke always pushes before it starts, and a QEMU restart returns to no policy.
- Observation: secpolmonitor logs one refused `PRIORITY(18)` check for each rescue_aid that supervisord (18)
  kills: the first one in rescue_kill, the respawned one at shutdown. Most likely the kernel boosting a dying
  process toward its killer's priority, refused by the cap (inferred from the timing, not verified). The process
  dies either way.
- Final secpol run: arbiterd worst gap 16.2 ms (p99 1.12 ms, 3 gaps > 2 ms) and one plant read failure,
  reported as measured in QEMU. Every check passed.
- The runmask gap remains (see Known issues).

**Test design (why the runs look the way they do).**
- All three runs use the acted freeze: wheel motion on 7001 for `MW_DRIVE_S` (4 s), then the volunteer holds
  still. `--freeze scripted` (`ctl driver freeze`) is still available, but whether the classical score catches
  that pattern depends on the world and on timing jitter. mw_hostsim shows the same thing: at world start it
  is never caught, and after driving it is caught in some worlds but not others (seed study, Dec 11).
- A random world seed plus an open-loop test wheel crashed the car in some worlds (live run 2) for reasons that
  had nothing to do with the daemons. The smoke now pins the world (`MW_SEED`), and it is the world where the
  host reference and QNX agree to the millisecond.
- The host reference for a check is `mw_hostsim` on other ports, driven by the same `qnx_phase3_drive.py`.

## Files (all new; Phase 1/2 files unchanged except `Makefile`)
| File | What |
|---|---|
| `qnx/common/mw_qnxd.[ch]` | QNX helpers: logging, `SCHED_*`/runmask, uid drop, 1 kHz pulse timer, signed `ClockCycles()` gap stats, resource-manager setup with an extended OCB (client PID + euid), plant grant client |
| `qnx/common/mw_slot.h` | portable C11 lock-free hand-offs: latest-value slot, SPSC event queue, evidence store |
| `qnx/common/mw_qxwire.h` | private QNX-only layouts: twin bits, `mw_qx_telem_t` (176 B), `mw_qx_plant_ctl_t` (16 B), signal numbers |
| `qnx/{plantd,arbiterd,driver_detd,rescue_aid,supervisord,telemetryd,hogd}/*.c` | the 7 daemons |
| `tests/test_phase3.c` | layouts, twin-bit round trip, NDJSON byte identity, lock-free stress |
| `scripts/qnx_phase3_smoke.sh`, `scripts/qnx_phase3_drive.py` | Step 6 live smoke (target side over SSH, host side over TCP 7001/7002); `MW_SECPOL=1` = Step 7 |
| `qnx/secpol/mindwire_policy.txt` | Step 7 secpol policy (compiled by `make qnx` into `build/secpol/mindwire_policy.bin`, mutable) |
| `Makefile` | `libmw.a` from the existing QNX objects; one rule per daemon (`-lsecpol`; `-lsocket` for driver_detd, telemetryd); the policy; `test_phase3` in `host-test` |

Core, lib, include, `docs/telemetry_v1.schema.json` and every `mw_wire.h` size are unchanged; the daemons link
the already-compiled `build/<arch>/obj/mw_*.o` through `libmw.a`.

## Processes
| Daemon | uid | Priority / policy | CPU | Serves | Uses |
|---|---|---|---|---|---|
| plantd | 1003 | loop + rack 64 FIFO; plant pool 20 fixed | 0 (pool 1) | `/dev/mindwire/rack` (0600, uid 1002 only), `/dev/mindwire/plant` (grants) | - |
| arbiterd | 1002 | ctrl 65 FIFO; IPC pool 3 x 20 `_NTO_CHF_FIXED_PRIORITY`; evidence 12 | 0 (pool, evidence 1) | `/dev/mindwire/steer` (per-devctl uid), `/dev/mindwire/evidence` (0440) | plant grant, rack |
| driver_detd | 1001 | 19 FIFO | 2 | TCP 7001 (wheel in) | plant grant, steer, plant RUN |
| rescue_aid | 1000 | `SCHED_SPORADIC` 16/10, 4 ms per 20 ms | 3 | - | plant grant, steer (filtered status) |
| supervisord | 0 | 18 FIFO | 1 | `/dev/mindwire/ctl` (0620, writes from root/1004 only) | plant (scenario, probe handle) |
| telemetryd | 1004 | 15 FIFO | 1 | TCP 7002 (telemetry out, ctl in) | plant grant, steer telem, evidence, ctl |
| hogd | 1000 | 10-14 FIFO (default 14), one thread per CPU | all | - | - |

Daemons that need more than 63 (plantd, arbiterd) keep `PROCMGR_AID_PRIORITY` in the non-root domain with
`PROCMGR_AOP_ALLOW` before `setuid()`. The others drop without it.

## Decisions
1. **Twin checks (HANDOFF B.2 gap).**
   - plantd ORs `MW_TWIN_EYES|HANDS|ACTIVE` into bits 8-10 of `twin.status`, inside the same seqlock write.
   - `mw_nj_state()` names only bits 0-6, and telemetryd also masks the bits off after unpacking them.
   - `test_phase3` proves the bytes are identical to mw_hostsim's on all 3,600 state lines of a highway_truck
     freeze run. It also proves the plant never sets a status bit above 6.
   - `MW_WIRE_VERSION` stays 1 and the schema is unchanged. `MW_TWIN_EDSS` is not carried because the schema
     has no field for it.
2. **Private devctls (qnx/ only).**
   - `0x44` `MW_QDCMD_STEER_TELEM`: uid 1004 or root. Returns the status, the driver input source, and
     queue/drop counters.
   - `0x61` `MW_QDCMD_PLANT_SCENARIO`: root only.
   - `0x62` `MW_QDCMD_PLANT_RUN`: uid 1001 or root.
3. **The plant tick is the clock; a new world holds.**
   - Like mw_hostsim, a world reset leaves the world holding at tick 0.
   - It runs on RUN: driver_detd's first wheel sample, or a scripted pattern.
   - driver_detd steps once at the held tick, sends that proposal, and only then asks plantd to run. The core
     starts the first question at once when there is no driver proposal in NORMAL (`drv_ok == 0`), so it must
     never step a world without one.
   - arbiterd steps the core once per new plant tick and never on the held tick. A reset (the tick goes back or
     the scenario changes) re-initialises the core.
4. **Receive stamps and liveness.**
   - The IPC pool stamps proposals with the tick it reads from the world mapping, not from the control thread's
     copy. That copy can lag a reset by 1 ms, which would make the held-tick proposal count as missing.
   - The other side of that stamp: when the control thread runs late, a fresh proposal can be stamped a few
     ticks *ahead* of the tick it is stepping. Up to 50 ticks ahead (`RX_AHEAD_MAX`, over 3 x the worst lag
     measured) counts as age 0; further ahead means an older world. Found live right after a QEMU boot
     (`evidence/phase3_20261211_231538.txt`): discarding such proposals raised DRIVER_STALE and asked Q1 while the
     driver was steering. arbiterd logs how often it happens ("stamped ahead N (max M ticks)"), and the drive
     script now checks "no question while the driver is still driving". Residual edge: a world that lived
     under 50 ms, then reset, could hand one old proposal to the new world (the pid binding still applies).
     **Erratum (Phase 5, Dec 14):** the DRIVER_STALE events in `231538` carry driver_age 0 and sample age
     1,000,000. That is driver_detd's own stamp-ahead (finding F1 in `docs/PHASE5_NOTES.md`), not this discard.
     F1 still fires with "stamped ahead 0".
   - Only the proposal from the PID currently bound to the role is used. A dead process's last proposal is
     never used after a respawn.
   - Liveness = an open, role-bound steer connection. arbiterd learns of a death through `io_close_ocb`.
   - A SIGSTOPped rescue_aid stays "alive" and goes stale by age (AI_STALE), as in `mw_sim`.
5. **No locks between the control thread and anything else.**
   - Slot writers claim an entry by CAS. A writer that finds its entry still owned by a lapped, preempted writer
     takes the next ticket. The host stress hit this 135-252 times per 1.6 M writes; with a plain seqlock those
     would be torn copies.
   - Evidence store: a release fence before the record data, for ARM.
   - The control thread takes no lock. supervisord's mutex guards only its own process table.
6. **Faults come from supervisord as signals; the only messages are supervisord to plantd.**

   | Signal | Target | Effect |
   |---|---|---|
   | `SIGRTMIN+0` | driver_detd | driver mode |
   | `SIGRTMIN+1` | driver_detd | link_drop, ms |
   | `SIGRTMIN+2` | rescue_aid | NaN proposals, ms |
   | `SIGRTMIN+3` | rescue_aid | imagined gap |
   | `SIGKILL` / `SIGSTOP` / `SIGCONT` | rescue_aid, driver_detd | kill, stop, continue |

   - Children start with the RT signals blocked (posix_spawn sigmask). A signal sent before the child polls
     stays pending; it can never terminate the child.
   - `scenario` queues `live` first. RT signals are FIFO, and driver_detd's reset keeps the current mode, so
     `scenario` followed by `driver freeze` always ends in freeze, whatever arrives first.
   - After a `driver_kill` respawn, supervisord re-sends the mode, as `mw_sim` keeps it.
7. **Jail order.** Exactly as the brief:
   1. runmask CPU3, `SCHED_SPORADIC`, and a fixed-priority timer channel
   2. `RLIMIT_CORE=0`
   3. while still root: `PROCMGR_AID_PRIORITY` ALLOW|SUBRANGE 1..16|LOCK in both domains (the priority cap)
   4. `setgroups`/`setgid`, then `setuid(1000)`
   5. one `procmgr_ability()` call with DENY|LOCK in both domains for SPAWN, FORK, SETUID, IO, MEM_PHYS,
      INTERRUPT, PATHSPACE, SCHEDULE

   Any failure exits with status 3 before any input is read.
8. **Breakout probes.** The expected results are stated before running:

   | # | Attempt | Expected errno |
   |---|---|---|
   | 1 | open rack for write | EACCES (uid/mode), or EPERM when the secpol policy refuses the connect first |
   | 2 | `setuid(0)` | EPERM |
   | 3 | `posix_spawn` | EPERM |
   | 4 | `ThreadCtl(_NTO_TCTL_IO)` | EPERM |
   | 5 | FIFO 17 (above its cap), 21 (io-sock), 66 (above the control loops): each | EPERM |
   | 6 | open ctl for write | EACCES, or EPERM under the policy (as 1) |
   | 7 | `mmap_handle_pid` of another process's handle | ESRCH |

   Probe 7 runs two ways:
   - supervisord passes a real handle that plantd minted for supervisord's PID (`chaos breakout_probe`)
   - run directly, it uses its own unused grant claimed under a wrong creator PID

   Exit status = probes not denied as expected.

9. **Priority cap (measured on the target, Dec 11).** Without it, a non-root thread may use any priority up to
   63 without `PROCMGR_AID_PRIORITY` (procnto has no `-P`); live run 1 showed rescue_aid reaching FIFO 21.
   | rescue_aid's own call | FIFO 17..63 | FIFO 64+ |
   |---|---|---|
   | none, or DENY\|LOCK PRIORITY | allowed | EPERM |
   | ALLOW\|SUBRANGE(1,16)\|LOCK, as root before `setuid` | **EPERM** (10 and 16 still allowed) | EPERM |
   | the same call after `setuid` | allowed (the call itself fails with EPERM) | EPERM |
   So the jail makes the call as root, before the uid drop (step 3 above). Probe 5 checks 17, 21 and 66.
10. **A new world never takes the old world's actuator command.** plantd uses an arbiter command only if its
    tick is in the current world and at most 10 ticks old (`ACT_MAX_LAG_TICKS`). Before this, the command parked
    after a stop (unlock + eCall) was applied to the next world at tick 0 (live run 1: `unlocked`/`ecall_sent`
    in NORMAL). The drive script checks for it ("no body state carried over from the last world").

## Known issues and open questions
- **Runmask.** No ability guards a thread changing its own runmask: rescue_aid can move itself off CPU 3 (probe
  INFO 5c: ALLOWED, with and without the secpol policy). Its priority stays capped at 16, below everything it
  could disturb except hogd. Fix candidates: adaptive partitioning, or a runmask-pinning supervisor check.
- **Evidence under cpu_hog.** The evidence thread (12) is below the hog (14), so during the hog events and
  evidence lines are delayed, not lost:
  - the queue holds 1024 events, and overflow is counted in `ev_dropped`
  - the control loops (64/65), the pool (20), supervisord (18), telemetryd (15) and rescue_aid's normal
    priority (16) stay above the hog
  - sshd and shells (10) starve, so the smoke uses TCP only while the hog runs
  - hogd exits by itself after 60 s.
- **Probe score display.** During a probe (volunteer_protocol only) the state line's `score_pm` reads 0 on QNX,
  because that is the proposal's probe trigger. mw_hostsim shows the detector's own score. Display only.
- **Probes per world.** driver_detd turns on probes (20-40 s) for every volunteer_protocol world, or always
  with `--probes`. mw_hostsim decides once at start and carries the setting across resets.
- **Not handled yet:**
  - the death of plantd or arbiterd: supervisord respawns them, but clients keep stale grants and fds
  - `proc` telemetry lines
  - `driver replay:` (host-only, rejected with ENOTSUP)
  - `record` (a no-op on the target)
- **QEMU timing.** All gap numbers will include host jitter (Gate 0 idle: worst 1.58 ms, p99 1.02 ms). They are
  not bare-metal WCET.

## Commands
```
make host-test                       # 6 suites, incl. test_phase3
source ~/qnx-hackathon/qnx800/qnxsdp-env.sh && make qnx    # daemons for both arches + build/secpol/mindwire_policy.bin
MW_PYTHON=<python with jsonschema> scripts/qnx_phase3_smoke.sh   # Step 6; needs QEMU up; evidence/phase3_<time>.txt
MW_SECPOL=1 MW_PYTHON=... scripts/qnx_phase3_smoke.sh            # Step 7: pushes the policy (restart QEMU to remove it)
MW_SKIP_BUILD=1 MW_RUNS="freeze" scripts/qnx_phase3_smoke.sh     # one run, no rebuild
# host reference for the same world, other ports:
build/host/mw_hostsim --scenario highway_truck --seed 445397931 --port-input 17001 --port-telem 17002 &
scripts/qnx_phase3_drive.py --input-port 17001 --telem-port 17002 --out /path/prefix freeze
```
