#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Checks result files against docs/schema/syntheon-result-1.0.schema.json.

  python3 packaging/checks/validate-result-json.py <schema> <result.json> [<result.json> ...]

Besides the schema, one rule the schema can't say: a test that did not produce
a score (anything but ok/partial) must have score null, never 0. Needs the
`jsonschema` package (pip install jsonschema).
"""
import json
import sys

from jsonschema import Draft202012Validator


def main() -> int:
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    schema = json.load(open(sys.argv[1], encoding="utf-8"))
    Draft202012Validator.check_schema(schema)
    validator = Draft202012Validator(schema)
    bad = 0
    for path in sys.argv[2:]:
        doc = json.load(open(path, encoding="utf-8"))
        errors = sorted(validator.iter_errors(doc), key=lambda e: list(e.absolute_path))
        for e in errors:
            where = "/".join(str(p) for p in e.absolute_path) or "(top)"
            print(f"{path}: {where}: {e.message[:200]}")
        for t in doc.get("tests", []):
            if t.get("status") not in ("ok", "partial") and t.get("score") is not None:
                errors.append(t)
                print(f"{path}: tests[{t.get('id')}]: status {t.get('status')} has a score")
        if errors:
            bad += 1
        else:
            print(f"{path}: ok ({len(doc.get('tests', []))} tests)")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
