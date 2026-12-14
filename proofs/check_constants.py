#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# MINDWIRE Phase 5 item 2: every MWP_CORE_<X> mirror in proofs/mw_proof.h must equal MW_CORE_<X> in
# core/mw_core.c (text after the name, comments and blanks removed). Exit 1 on any mismatch or a
# missing name, so the proofs never run against a stale copy of a core-private constant.
import re
import sys

core = open(sys.argv[1] if len(sys.argv) > 1 else "core/mw_core.c").read()
hdr = open(sys.argv[2] if len(sys.argv) > 2 else "proofs/mw_proof.h").read()


def defines(text, prefix):
    out = {}
    for m in re.finditer(r"^#define\s+(" + prefix + r"[A-Z0-9_]+)\s+(.*)$", text, re.M):
        val = re.sub(r"/\*.*?\*/", "", m.group(2))
        out[m.group(1)] = re.sub(r"\s+", "", val)
    return out


c = defines(core, "MW_CORE_")
h = defines(hdr, "MWP_CORE_")
bad = 0
for name, val in sorted(h.items()):
    cname = "MW_CORE_" + name[len("MWP_CORE_"):]
    if cname not in c:
        print("MISSING %s (no %s in core)" % (name, cname))
        bad += 1
    elif c[cname] != val:
        print("MISMATCH %s=%s core %s=%s" % (name, val, cname, c[cname]))
        bad += 1
print("check_constants: %d mirrored core constants, %d mismatches" % (len(h), bad))
sys.exit(1 if bad else 0)
