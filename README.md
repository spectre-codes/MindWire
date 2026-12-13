# MINDWIRE

**Eyes open. Hands on the wheel. No one driving.**

MINDWIRE runs on QNX 8.0 in a car's central computer. It checks, many times a second, that someone is still answering the road. When it isn't sure, it asks a safe steering question. If nobody answers, it steers the car to the shoulder under UN R79's Risk Mitigation Function rules. The rescue AI is held to the same rule as the driver.

Status: Phase 1 (contracts) and Phase 2 Track A (core, plant, host runner, go/no-go tooling) done; the
go/no-go on real driving is pending. See `docs/HANDOFF.md` and `docs/ARCHITECTURE.md`.
Host runner: `make hostsim && build/host/mw_hostsim --scenario highway_truck` (ports 7001/7002, like QEMU).

## Build

```sh
make host-test                                  # host gcc: contract check
source ~/qnx-hackathon/qnx800/qnxsdp-env.sh
make qnx                                        # qcc x86_64 + aarch64le
scripts/gate0.sh                                # Gate 0, including the QEMU target if reachable
```

Target: QNX SDP 8.0, QEMU x86_64 (aarch64le builds are compile-checked). Toolchain: qcc (`gcc_ntox86_64`, `gcc_ntoaarch64le`).

## Layout

| Path | What |
|---|---|
| `include/` | Frozen contracts: units, wire structs, core API, weights ABI, seqlock, QNX constants |
| `core/` | Pure integer decision core (proven with CBMC) |
| `qnx/` | QNX daemons and tools |
| `host/` | Bridge and browser apps (cockpit, phone wheel) |
| `ml/` | Model training and weight export |
| `proofs/`, `fuzz/`, `tests/` | CBMC harnesses, libFuzzer harnesses, host tests |
| `docs/` | Architecture, telemetry schema |

## Disclaimers

QNX SDP 8.0 is not QNX OS for Safety, and nothing in this project inherits a safety certification. MINDWIRE is a research demo, not a medical device, and it doesn't diagnose anything. Seizure episodes in the demo are acted or scripted and labelled as such. Timing numbers are measured in QEMU and include host jitter.

## License

MIT, see `LICENSE`.
