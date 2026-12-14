#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Count finding F1 in live 7002 captures (docs/PHASE5_NOTES.md, fix pass).

F1 signature: an event line DRIVER_STALE whose values start [driver_age 0, sample_age 1000000, alive 1]
(a fresh proposal that reports its own sample as 1,000,000 ms old). Other DRIVER_STALE events are
counted separately. Only "t":"event" lines are read (each evidence record repeats the code).

usage: scripts/f1_count.py CAPTURE_telemetry.ndjson ...
"""
import json
import os
import sys


def count(path):
    stale = f1 = q1 = 0
    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        for line in fh:
            if '"t":"event"' not in line:
                continue
            try:
                o = json.loads(line)
            except ValueError:
                continue
            code = o.get("code")
            if code == "Q1_START":
                q1 += 1
            elif code == "DRIVER_STALE":
                stale += 1
                v = o.get("values") or []
                if len(v) >= 3 and v[0] == 0 and v[1] == 1000000 and v[2] == 1:
                    f1 += 1
    return stale, f1, q1


def main(argv):
    if len(argv) < 2:
        print(__doc__.strip().splitlines()[-1])
        return 2
    tot = [0, 0, 0]
    print("%-36s %12s %8s %8s" % ("capture", "DRIVER_STALE", "F1", "Q1_START"))
    for p in argv[1:]:
        s, f, q = count(p)
        tot = [tot[0] + s, tot[1] + f, tot[2] + q]
        name = os.path.basename(p).replace("_telemetry.ndjson", "")
        print("%-36s %12d %8d %8d" % (name, s, f, q))
    print("%-36s %12d %8d %8d" % ("total (%d captures)" % (len(argv) - 1), tot[0], tot[1], tot[2]))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
