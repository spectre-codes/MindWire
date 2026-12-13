#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Validate NDJSON lines against docs/telemetry_v1.schema.json.

    scripts/check_telemetry.py FILE [FILE ...]

Needs the `jsonschema` package (a throwaway venv is fine:
python3 -m venv /tmp/mwvenv && /tmp/mwvenv/bin/pip install jsonschema).
Prints a count per message type and the first errors; exits 1 on any error.
"""
import collections
import json
import pathlib
import sys

try:
    import jsonschema
except ImportError:
    sys.exit("check_telemetry: needs the jsonschema package (see the docstring)")

ROOT = pathlib.Path(__file__).resolve().parent.parent
SCHEMA = json.loads((ROOT / "docs" / "telemetry_v1.schema.json").read_text())


def main(paths):
    validator = jsonschema.Draft202012Validator(SCHEMA)
    counts = collections.Counter()
    errors = 0
    for path in paths:
        with open(path, encoding="utf-8") as f:
            for n, line in enumerate(f, 1):
                line = line.strip()
                if not line:
                    continue
                try:
                    msg = json.loads(line)
                except json.JSONDecodeError as e:
                    errors += 1
                    print(f"{path}:{n}: not JSON: {e}")
                    continue
                if not all(isinstance(v, int) or not isinstance(v, float) for v in _leaves(msg)):
                    errors += 1
                    print(f"{path}:{n}: has a float (the link is integers only)")
                problems = list(validator.iter_errors(msg))
                if problems:
                    errors += 1
                    if errors <= 10:
                        best = jsonschema.exceptions.best_match(problems)
                        print(f"{path}:{n}: {msg.get('t')}: {best.message} at {list(best.absolute_path)}")
                counts[msg.get("t", "?")] += 1
    print("checked:", ", ".join(f"{k} {v}" for k, v in sorted(counts.items())), f"| errors {errors}")
    return 1 if errors else 0


def _leaves(x):
    if isinstance(x, dict):
        for v in x.values():
            yield from _leaves(v)
    elif isinstance(x, list):
        for v in x:
            yield from _leaves(v)
    else:
        yield x


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    sys.exit(main(sys.argv[1:]))
