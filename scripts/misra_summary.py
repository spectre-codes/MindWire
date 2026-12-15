#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# MINDWIRE Phase 5 item 3: counts per MISRA rule from cppcheck's raw output (scripts/misra_core.sh).
#   python3 scripts/misra_summary.py RAW.txt EVDIR   -> EVDIR/misra_summary.txt, EVDIR/misra_by_rule.txt
import collections
import re
import sys

LINE = re.compile(r"^(?P<file>[^:]+):(?P<line>\d+):(?P<col>\d+): (?P<sev>\w+): (?P<id>[\w.-]+): (?P<msg>.*)$")


def rule_key(r):
    m = re.match(r"misra-c2012-(\d+)\.(\d+)", r)
    return (int(m.group(1)), int(m.group(2))) if m else (999, 0)


def main():
    raw, ev = sys.argv[1], sys.argv[2]
    rows = []
    for ln in open(raw, errors="replace"):
        m = LINE.match(ln.strip())
        if m:
            rows.append(m.groupdict())
    src = {}
    try:
        src = {i + 1: t.rstrip("\n") for i, t in enumerate(open("core/mw_core.c"))}
    except OSError:
        pass
    core = [r for r in rows if r["file"].startswith("core/") and r["id"].startswith("misra-")]
    hdr = [r for r in rows if not r["file"].startswith("core/") and r["id"].startswith("misra-")]
    other = [r for r in rows if not r["id"].startswith("misra-")]
    cc = collections.Counter(r["id"] for r in core)
    hc = collections.Counter((r["id"], r["file"]) for r in hdr)
    with open(ev + "/misra_summary.txt", "w") as f:
        f.write("cppcheck MISRA C:2012 addon, core/mw_core.c: %d findings over %d rules\n" % (len(core), len(cc)))
        f.write("(source: %s; this is a count of addon messages, not a compliance statement)\n\n" % raw)
        f.write("%-18s %6s  %s\n" % ("rule", "count", "lines in core/mw_core.c"))
        for rid in sorted(cc, key=rule_key):
            lines = sorted({int(r["line"]) for r in core if r["id"] == rid})
            shown = ",".join(str(x) for x in lines[:12]) + (",... (%d lines)" % len(lines) if len(lines) > 12 else "")
            f.write("%-18s %6d  %s\n" % (rid, cc[rid], shown))
        f.write("\nfindings reported in included headers (outside core/, listed for context, not counted above): %d\n" % len(hdr))
        for (rid, fn), n in sorted(hc.items(), key=lambda kv: (rule_key(kv[0][0]), kv[0][1])):
            f.write("  %-18s %-22s %d\n" % (rid, fn, n))
        f.write("\ncppcheck's own (non-MISRA) messages: %d\n" % len(other))
        for r in other:
            f.write("  %s:%s: %s: %s: %s\n" % (r["file"], r["line"], r["sev"], r["id"], r["msg"]))
    with open(ev + "/misra_by_rule.txt", "w") as f:
        for rid in sorted(cc, key=rule_key):
            f.write("== %s (%d)\n" % (rid, cc[rid]))
            for r in sorted((r for r in core if r["id"] == rid), key=lambda r: (int(r["line"]), int(r["col"]))):
                f.write("  %5s:%-3s %s\n" % (r["line"], r["col"], src.get(int(r["line"]), "").strip()[:150]))


if __name__ == "__main__":
    main()
