#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check arbiterd's slog2 chain head against a 7002 capture (fix pass, item E; docs/PHASE5_NOTES.md).

arbiterd writes to slog2 buffer set "mw_evidence" every 1 s and once at shutdown:
    evhead tick|shutdown index=N hash=<first 16 hex of record N's hash> records=N+1 pubkey_fp=<16 hex>
    evhead tick|shutdown records=0 pubkey_fp=<16 hex>                        (no record yet)
pubkey_fp = the first 16 hex digits of SHA-512 over the 32-byte Ed25519 public key.

Reads `slog2info -b mw_evidence` output on stdin and uses the lines of the LAST arbiterd instance
(from the line after the previous "evhead shutdown" up to the last one). PASS when:
  - every head it logged is a record of the capture: same index, same hash prefix
    (so the capture holds every record arbiterd had signed at each logged second);
  - with a shutdown line (unless --no-shutdown): the capture ends exactly at that head, and
    records = --signed when given;
  - pubkey_fp matches --pubkey (64 hex digits) when given.
Exit 0 PASS, 1 FAIL, 2 usage or no evhead lines.

usage: check_evhead.py CAPTURE.ndjson [--pubkey HEX64] [--signed N] [--no-shutdown] < slog2info.txt
"""
import hashlib
import json
import re
import sys

HEAD = re.compile(r"evhead (tick|shutdown) (?:index=(\d+) hash=([0-9a-f]{16}) )?records=(\d+) pubkey_fp=([0-9a-f]{16})")


def main(argv):
    args = argv[1:]
    if not args or args[0].startswith("-"):
        print(__doc__.strip().splitlines()[-1])
        return 2
    cap, pub, signed, use_shutdown = args[0], None, None, True
    i = 1
    while i < len(args):
        if args[i] == "--pubkey" and i + 1 < len(args):
            pub, i = args[i + 1], i + 2
        elif args[i] == "--signed" and i + 1 < len(args):
            signed, i = int(args[i + 1]), i + 2
        elif args[i] == "--no-shutdown":
            use_shutdown, i = False, i + 1
        else:
            print("check_evhead: unknown argument %r" % args[i])
            return 2

    heads = []
    for line in sys.stdin:
        m = HEAD.search(line)
        if m:
            heads.append((m.group(1), None if m.group(2) is None else int(m.group(2)), m.group(3),
                          int(m.group(4)), m.group(5)))
    last_sd = max([k for k, h in enumerate(heads) if h[0] == "shutdown"], default=None)
    if last_sd is not None:
        prev_sd = max([k for k, h in enumerate(heads[:last_sd]) if h[0] == "shutdown"], default=-1)
        heads = heads[prev_sd + 1:last_sd + 1]
    if not use_shutdown:
        heads = [h for h in heads if h[0] == "tick"]
    if not heads:
        print("check_evhead: no evhead lines on stdin")
        return 2

    rec = {}
    with open(cap, "r", encoding="utf-8", errors="replace") as fh:
        for line in fh:
            if '"t":"evidence"' in line:
                o = json.loads(line)
                rec[int(o["index"])] = o["hash"]
    last = max(rec) if rec else -1
    fails = []
    fps = {h[4] for h in heads}
    if len(fps) != 1:
        fails.append("more than one pubkey_fp in one arbiterd instance: %s" % sorted(fps))
    if pub is not None:
        want = hashlib.sha512(bytes.fromhex(pub)).hexdigest()[:16]
        if want not in fps:
            fails.append("pubkey_fp %s != SHA-512(evidence.pub)[:16] %s" % (",".join(sorted(fps)), want))
    prev = -1
    for kind, idx, h16, n, _ in heads:
        if idx is None:
            if n != 0:
                fails.append("evhead %s records=%d without an index" % (kind, n))
            continue
        if n != idx + 1:
            fails.append("evhead %s index %d records %d (expected %d)" % (kind, idx, n, idx + 1))
        if idx < prev:
            fails.append("evhead index went back: %d after %d" % (idx, prev))
        prev = idx
        if idx not in rec:
            fails.append("evhead %s index %d is not in the capture (it ends at index %d): cut off at the tail"
                         % (kind, idx, last))
        elif not rec[idx].startswith(h16):
            fails.append("evhead %s index %d hash %s != capture %s" % (kind, idx, h16, rec[idx][:16]))
    sd = [h for h in heads if h[0] == "shutdown"]
    if use_shutdown:
        if not sd:
            fails.append("no 'evhead shutdown' line")
        else:
            final = sd[-1][3]
            if final != last + 1:
                fails.append("shutdown head: %d records, the capture holds %d" % (final, last + 1))
            if signed is not None and final != signed:
                fails.append("shutdown head: %d records, arbiterd says it signed %d" % (final, signed))
    ticks = sum(1 for h in heads if h[0] == "tick")
    print("check_evhead: %d tick heads, %s; newest head index %s; capture index 0..%d; pubkey_fp %s"
          % (ticks, ("shutdown head records=%d" % sd[-1][3]) if sd else "no shutdown head used",
             prev if prev >= 0 else "none", last, ",".join(sorted(fps))))
    seen = set()
    for f in fails:                                  # one line per distinct failure
        if f not in seen:
            seen.add(f)
            print("check_evhead: FAIL: " + f)
    print("check_evhead: %s" % ("FAIL" if fails else "PASS"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
