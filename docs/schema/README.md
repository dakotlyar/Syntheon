# Syntheon result JSON 1.0

One file describes one run. Write it with [the CLI](../CLI.md) or choose
**Export JSON** on a finished run's Results screen. The format is for export,
not import. Use the [JSON Schema (draft 2020-12)](syntheon-result-1.0.schema.json)
as the field reference; it is also shipped with the release. The
[sample](sample-1.0.json) is made up: it shows a scored CPU test, one Storage
sub-test with no Storage total, and an unavailable NPU. That combination can
produce a usable CPU score and still exit `3`.

## Reading a result

- Check `schema` (`syntheon-result`) and `schemaVersion` (`"1.0"`). Reject
  unsupported major versions. Ignore unknown fields and handle new test IDs
  and metric keys: optional additions bump the minor version; renames,
  removals and type changes bump the major.
- `run` has the app version and build, status, UTC timestamps, requested
  selection, busy check and overall score. `run.source` says how the file
  was exported (`cli` or `gui`), not how the benchmark originally ran.
  `run.exitCode` is only in CLI output. `completed` and `overallPartial: false`
  do **not** mean every request was scored. Check test and sub-test statuses.
- Find a test in `tests` by its `id`, not its position. Use
  `run.requested` for what was asked for and each test's `selection` and
  `options` for the effective selection and settings recorded with its result.
  A requested test can be absent from a later History export if it never ran;
  the saved request can still name it.
- `subtests` is an object keyed by ID. In the sample, find `cpu`, then
  look up `subtests.int.score`. `metrics` is an array; find a metric by its
  full `key` and read its `value`, `unit` and `direction`. A key such as
  `int.rate` is one string, not a nested path. Values can be numbers, text
  or `null`. `series` holds chart data as `[x, y]` pairs.
- Missing or `null` is not zero. Don't graph unmeasured values or invent
  a total for a subset. Read `reason` for a missing or failed result and
  `note` for qualifications such as the standalone Storage warning. Use
  `testVersion` and `formulaVersion` to check scoring compatibility within
  a test; `schemaVersion` only describes the file format.
- NPU results have an `engine` object (or `null`) with runtime, pack and
  performance-request metadata when available. CLI `-r` adds `raw` arrays;
  they can be empty if no windows were emitted, and aren't included in a
  History export.

## Privacy

The export doesn't include the original command line. The writer redacts
recognized user paths and removes URL credentials, queries and fragments. It
filters serial-number, UUID and MAC-address keys from `system`. The export
still contains the hostname, machine label, hardware and OS details, and a
run ID. Review the file before sharing it; it isn't an anonymous report.

## Validate the sample

From the repository root, with Python 3 and `jsonschema` installed:

```sh
python3 packaging/checks/validate-result-json.py \
  docs/schema/syntheon-result-1.0.schema.json docs/schema/sample-1.0.json
```

Pass your result file instead of the sample to check it. The checker also
rejects a test score on a failed or unrun test; schema validity alone
doesn't make numbers comparable.
