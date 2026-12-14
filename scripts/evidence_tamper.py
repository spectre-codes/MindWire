#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Make a tampered copy of a capture: exactly one hex digit of one evidence line changed.

    scripts/evidence_tamper.py CAPTURE OUT --field hash|sig|prev_hash [--record N] [--pos K]

--record  which evidence record, counted in capture order (default: the middle one)
--pos     which hex digit of the field (default 37); the digit is XORed with 1
Every other byte of OUT equals CAPTURE (checked before writing). Prints one line:
  tampered line L (evidence index I, CODE): FIELD hex digit K 'x' -> 'y'
Used by scripts/qnx_phase3_smoke.sh to show that mw-verify rejects the copy.
Python stdlib only.
"""
import argparse
import json
import sys


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("capture")
    ap.add_argument("out")
    ap.add_argument("--field", choices=["hash", "sig", "prev_hash"], required=True)
    ap.add_argument("--record", type=int, default=None)
    ap.add_argument("--pos", type=int, default=37)
    a = ap.parse_args()
    with open(a.capture, "rb") as f:
        lines = f.read().split(b"\n")
    ev = [i for i, l in enumerate(lines) if b'"t":"evidence"' in l]
    if not ev:
        sys.exit("evidence_tamper: no evidence line in the capture")
    k = len(ev) // 2 if a.record is None else a.record
    if not 0 <= k < len(ev):
        sys.exit(f"evidence_tamper: --record {k} outside 0..{len(ev) - 1}")
    ln = ev[k]
    line = lines[ln]
    m = json.loads(line)
    key = b'"' + a.field.encode() + b'":"'
    start = line.index(key) + len(key)
    width = len(m[a.field])
    if not 0 <= a.pos < width:
        sys.exit(f"evidence_tamper: --pos {a.pos} outside 0..{width - 1}")
    at = start + a.pos
    old = chr(line[at])
    new = format(int(old, 16) ^ 1, "x")
    tampered = line[:at] + new.encode() + line[at + 1:]
    diff = [i for i in range(len(line)) if line[i] != tampered[i]]
    assert len(tampered) == len(line) and diff == [at], "exactly one byte must change"
    lines[ln] = tampered
    with open(a.out, "wb") as f:
        f.write(b"\n".join(lines))
    print(f"tampered line {ln + 1} (evidence index {m['index']}, {m['code']}): {a.field} hex digit {a.pos} "
          f"'{old}' -> '{new}'")
    return 0


if __name__ == "__main__":
    sys.exit(main())
