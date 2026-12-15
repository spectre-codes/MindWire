#!/bin/sh
# SPDX-License-Identifier: MIT
# MINDWIRE Phase 5 item 3: cppcheck's MISRA C:2012 addon on core/ (the only file is core/mw_core.c), inside the
# mw-verify-tools image (cppcheck 2.13.0). Writes evidence/phase5/misra/:
#   cppcheck_misra_raw.txt   every message, one per line (file:line:col: severity: id: message)
#   misra_summary.txt        counts per rule, for core/mw_core.c and (separately) for the headers it includes
#   misra_by_rule.txt        every core/ finding grouped by rule, with line numbers and the source line
# No compliance claim: the open-source addon checks a subset of the rules, and without the MISRA rule texts
# (licensed, not in the repo) it prints rule numbers only.
set -eu
EV=${MISRA_EV:-evidence/phase5/misra}
mkdir -p "$EV" build/misra
{
    echo "# cppcheck MISRA C:2012 addon on core/ ($(date -u +%FT%TZ))"
    cppcheck --version
    echo "core/mw_core.c md5 $(md5sum core/mw_core.c | cut -d' ' -f1)"
    echo "cmd: cppcheck --addon=misra --std=c11 --language=c --platform=unix64 --enable=style,warning,portability,performance --inconclusive -Iinclude --suppress=missingIncludeSystem --template=... --cppcheck-build-dir=build/misra core/mw_core.c"
} > "$EV/run_info.txt"
cppcheck --addon=misra --std=c11 --language=c --platform=unix64 \
    --enable=style,warning,portability,performance --inconclusive -Iinclude \
    --suppress=missingIncludeSystem --cppcheck-build-dir=build/misra \
    --template='{file}:{line}:{column}: {severity}: {id}: {message}' \
    core/mw_core.c > build/misra/stdout.txt 2> "$EV/cppcheck_misra_raw.txt" || true
echo "exit/stdout tail: $(tail -1 build/misra/stdout.txt)" >> "$EV/run_info.txt"
python3 scripts/misra_summary.py "$EV/cppcheck_misra_raw.txt" "$EV"
cat "$EV/misra_summary.txt"
