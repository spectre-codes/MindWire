#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Summarise live smoke logs (scripts/qnx_phase3_smoke.sh) into one evidence file.

    scripts/live_summary.py OUT RUN.txt [RUN.txt ...] [--title TEXT] [--note TEXT ...]

For every run: the verdict line, every CHECK (PASS/FAIL + detail), the Phase 4
results (mw-verify, key, proc, tamper), finding-F1 classifications, and the
timing figures, every one labelled as a QEMU measurement. Nothing is
recomputed: each line is copied from the run log it names. Python stdlib only.
"""
import argparse
import re
import sys

CHECK = re.compile(r"^CHECK (.*?)\s+(PASS|FAIL)(?: (.*))?$")
LOOP = re.compile(r"^\[[0-9.]+\] (plantd|arbiterd|driver_detd)\[\d+\]: 1 kHz loop: (.*)$")
QEMU = "QEMU/KVM (4 vCPU on the dev host), not bare-metal WCET"


def summarise(path):
    out = []
    lines = open(path, encoding="utf-8", errors="replace").read().splitlines()
    mode = "secpol policy pushed (MW_SECPOL=1)" if "_secpol" in path else "no secpol policy"
    result = next((l for l in reversed(lines) if l.startswith("== result:")), "== result: (run incomplete)")
    head = next((l for l in lines if l.startswith("== MINDWIRE")), "")
    out += [f"## {path}", f"mode: {mode}", head, result]
    checks = [CHECK.match(l) for l in lines]
    checks = [m for m in checks if m]
    npass = sum(1 for m in checks if m.group(2) == "PASS")
    out.append(f"CHECK lines: {len(checks)} ({npass} PASS, {len(checks) - npass} FAIL); the drive script's own CHECK "
               "lines are included and also roll up into the smoke's one 'live runs' check")
    out.append("")
    out.append("### checks (in run order)")
    for m in checks:
        out.append(f"{m.group(2)}  {m.group(1)}" + (f"  | {m.group(3)}" if m.group(3) else ""))
    out.append("")
    out.append("### Phase 4 lines copied from the log")
    keys = ("mw-verify:", "mw-pubkey", "tampered line", "secret key wiped", "rescue_kill: proc", "-> F1 signature",
            "not the F1 signature", "MINDWIRE processes left", "policy id", "probe 6", "PROBE 6")
    seen = set()
    for l in lines:
        if any(k in l for k in keys) and l not in seen:
            seen.add(l)
            out.append("  " + l.strip())
    out.append("")
    out.append(f"### timing figures ({QEMU})")
    last = {}
    for l in lines:
        m = LOOP.match(l)
        if m:
            last[m.group(1)] = m.group(2)
    for d in ("plantd", "arbiterd", "driver_detd"):
        if d in last:
            out.append(f"  QEMU {d} (whole run, last 10 s report): {last[d]}")
    for l in lines:
        if ("arbiterd gap worst" in l or "1 kHz control loop keeps ticking" in l or "telemetry kept flowing" in l
                or "AI_GONE after the kill" in l or "ms after the ctl was sent" in l or "Q1 at" in l):
            out.append("  QEMU | " + l.strip())
    out.append("")
    return out, len(checks) - npass


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("runs", nargs="+")
    ap.add_argument("--title", default="MINDWIRE live session on QNX 8.0.0 (QEMU)")
    ap.add_argument("--note", action="append", default=[])
    a = ap.parse_args()
    body, total_fail = [], 0
    for r in a.runs:
        b, f = summarise(r)
        body += b
        total_fail += f
    hdr = [f"# {a.title}",
           f"# Every timing figure below is a {QEMU}.",
           f"# Runs: {len(a.runs)}; FAIL lines over all runs: {total_fail} (drive-level failures are counted twice:"
           " their own line and the smoke's 'live runs' roll-up).",
           "# Each section copies the CHECK lines of one smoke log verbatim (PASS/FAIL | detail).", ""]
    hdr += [f"NOTE {n}" for n in a.note] + ([""] if a.note else [])
    with open(a.out, "w", encoding="utf-8") as f:
        f.write("\n".join(hdr + body) + "\n")
    print(f"live_summary: {a.out}: {len(a.runs)} runs, {total_fail} failed checks")
    return 0


if __name__ == "__main__":
    sys.exit(main())
