#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Claim audit for README.md and docs/DEVPOST.md.

    scripts/claim_audit.py [--out evidence/phase5/b7_claim_audit.txt]

Text is read in logical units: a table row, a bullet or numbered item with its wrapped lines, or a paragraph.
For every unit (outside code blocks) that holds a number:
  - the evidence files named on that line (backticked repo paths, globs expanded; a path written
    `_014210_secpol.txt` after a full one is completed from it);
  - each number is looked up in those files (commas, unicode minus and a trailing % ignored;
    also tried without the thousands separator and as an integer of a decimal, e.g. 1,327 / 1327);
  - FOUND = in a named file; MISSING = a named file exists but the number is not in it;
    VERSION = a version, port or licence number (QNX 8.0.0, Monocypher 4.0.3, port 7002, CC BY 3.0, ...),
    not a measured claim; NO FILE = no evidence file in the unit (listed for review).
Banned words (case-insensitive): proven safe, certified, production-ready, verified, only project,
zero rivals, quantized, tick-identical, revolutionary, seamless, groundbreaking, "ACSF Category B2".
A substring match: it shows that the number is written in the named file, not that it means the same thing
there; small numbers can match by coincidence, so the FOUND lines were also read by hand.
Exit 1 on any MISSING or banned word.
"""
import glob
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
DOCS = ["README.md", "docs/DEVPOST.md"]
BANNED = ["proven safe", "certified", "production-ready", "verified", "only project", "zero rivals", "quantized",
          "tick-identical", "revolutionary", "seamless", "groundbreaking", "acsf category b2"]
NUM = re.compile("(?<![\\w.,])[-\u2212]?\\d+(?:,\\d{3})*(?:\\.\\d+)?(?![\\w])")
PATH = re.compile(r"`([A-Za-z0-9_./*{},\-]+)`")
TRIVIAL = {str(i) for i in range(0, 11)}
_cache = {}


def text_of(p):
    if p not in _cache:
        try:
            _cache[p] = p.read_text(encoding="utf-8", errors="replace").replace("−", "-")
        except (IsADirectoryError, OSError):
            _cache[p] = ""
    return _cache[p]


def files_on(line):
    out, last_dir = [], None
    for raw in PATH.findall(line):
        cands = [raw]
        if raw.startswith("_") and last_dir is not None:
            cands = [str(last_dir / (last_dir_stem + raw))]
        for c in cands:
            hits = [pathlib.Path(h) for h in glob.glob(str(ROOT / c))]
            for h in hits:
                if h.is_dir():
                    hits += [x for x in h.rglob("*.txt")]
            for h in hits:
                if h.is_file():
                    out.append(h)
            if hits:
                p = pathlib.Path(c)
                last_dir = (ROOT / p).parent
                m = re.match(r"(.*?_\d{8})_", p.name)
                globals()["last_dir_stem"] = m.group(1) if m else p.stem
    return out


last_dir_stem = ""


def variants(n):
    s = n.replace("−", "-").rstrip("%")
    plain = s.replace(",", "")
    v = {s, plain}
    if "." in plain:
        v.add(plain.rstrip("0").rstrip(".") or "0")
    return v


def main(argv):
    out_path = ROOT / (argv[argv.index("--out") + 1] if "--out" in argv else "evidence/phase5/b7_claim_audit.txt")
    lines_out, missing, nofile, found, banned_hits = [], 0, 0, 0, []
    for doc in DOCS:
        in_code = False
        lines_out.append(f"=== {doc}")
        units, cur = [], None                               # (first line number, text)
        for i, line in enumerate((ROOT / doc).read_text(encoding="utf-8").splitlines(), 1):
            low = line.lower()
            for b in BANNED:
                if re.search(r"\b" + re.escape(b) + r"\b", low):
                    banned_hits.append(f"{doc}:{i}: '{b}': {line.strip()[:100]}")
            st = line.strip()
            if st.startswith("```"):
                in_code = not in_code
                cur = None
                continue
            if in_code or not st:
                cur = None
                continue
            starts = st.startswith(("|", "#", "- ")) or re.match(r"\d+\. ", st)
            if cur is None or starts or cur[1].lstrip().startswith(("|", "#")):
                cur = [i, line]
                units.append(cur)
            else:
                cur[1] += " " + st
        for i, line in units:
            scan = PATH.sub(" ", line)                      # numbers inside paths are not claims
            scan = re.sub(r"https?://\S+", " ", scan)
            nums = [n for n in NUM.findall(scan) if n.replace("−", "-").lstrip("-") not in TRIVIAL]
            if not nums:
                continue
            files = files_on(line)
            corpus = "\n".join(text_of(f) for f in files)
            for n in nums:
                pos = scan.find(n)
                ctx = scan[max(0, pos - 14):pos].lower()
                if re.search(r"(qnx( os| sdp)?|sdp|os|monocypher|clang|cppcheck|node|by|ports?|on|wire v|(?<![a-z])r)\s*$", ctx) \
                        or re.search(r"(7001|7002|17001|17002)", n):
                    lines_out.append(f"  VERSION  {doc}:{i}  {n}")
                    continue
                if not files:
                    nofile += 1
                    lines_out.append(f"  NO FILE  {doc}:{i}  {n}")
                    continue
                ok = any(v in corpus for v in variants(n))
                if ok:
                    found += 1
                    lines_out.append(f"  FOUND    {doc}:{i}  {n}  <- {', '.join(sorted({str(f.relative_to(ROOT)) for f in files})[:3])}")
                else:
                    missing += 1
                    lines_out.append(f"  MISSING  {doc}:{i}  {n}  not in {', '.join(sorted({str(f.relative_to(ROOT)) for f in files})[:4])}")
    lines_out.append("")
    lines_out.append("banned words: " + ("none" if not banned_hits else str(len(banned_hits))))
    lines_out += ["  " + b for b in banned_hits]
    summary = f"numbers checked: FOUND {found}, MISSING {missing}, NO FILE {nofile}; banned words {len(banned_hits)}"
    lines_out.append(summary)
    out_path.write_text("\n".join(lines_out) + "\n", encoding="utf-8")
    print(summary)
    print(f"saved: {out_path.relative_to(ROOT)}")
    return 1 if (missing or banned_hits) else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
