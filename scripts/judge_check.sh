#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# scripts/judge_check.sh: what CI (.github/workflows/ci.yml) runs, for a judge on any Linux box with gcc + python3.
# No QNX SDP needed. Steps:
#   1. make host-test
#   2. mw-verify PASS on tests/sample/sample_capture.ndjson (a cut of the live QNX run
#      evidence/phase3_20261215_023917_secpol_telemetry.ndjson: every non-state line, every 100th state line)
#   3. a copy with ONE hex digit of one evidence hash changed: mw-verify must FAIL
#   4. every line of the sample against docs/telemetry_v1.schema.json (needs python3 jsonschema)
set -u
cd "$(dirname "$0")/.."
S=tests/sample/sample_capture.ndjson
K=tests/sample/sample_capture.pub
T=$(mktemp --suffix=.ndjson)
trap 'rm -f "$T"' EXIT
fail=0
step() { echo; echo "== $*"; }

step "1. make host-test"
if make host-test > /tmp/judge_host_test.log 2>&1; then
  grep -E "OK|checks|PASS" /tmp/judge_host_test.log | grep -vE "^\s+[0-9(]" | tail -12
  echo "host-test: PASS"
else
  tail -20 /tmp/judge_host_test.log; echo "host-test: FAIL"; fail=1
fi

step "2. mw-verify on the sample (expect PASS)"
make -s verify >/dev/null || fail=1
if ./build/host/mw-verify --pubkey "$K" "$S"; then echo "verify: PASS (as expected)"; else echo "verify: FAIL (unexpected)"; fail=1; fi

step "3. one hex digit of one evidence hash changed (expect FAIL)"
python3 scripts/evidence_tamper.py "$S" "$T" --field hash || fail=1
if ./build/host/mw-verify --pubkey "$K" "$T"; then echo "tamper: accepted (unexpected)"; fail=1; else echo "tamper: rejected (as expected)"; fi

step "4. schema check (docs/telemetry_v1.schema.json)"
if python3 -c "import jsonschema" 2>/dev/null; then
  python3 scripts/check_telemetry.py "$S" || fail=1
else
  echo "schema: python3 jsonschema missing (pip install jsonschema)"; fail=1
fi

echo
if [ "$fail" = 0 ]; then echo "JUDGE CHECK: PASS"; else echo "JUDGE CHECK: FAIL"; fi
exit $fail
