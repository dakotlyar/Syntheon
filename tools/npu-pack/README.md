# npu-pack

The NPU test's model-pack tooling (Phase 4c design §6.1, D5/D6). This is where
the benchmark's NPU models are turned into the versioned, SHA-256-pinned tree
that the test downloads on first use (from GitHub releases) — and where that tree is checked before it
goes out.

There are two scripts and they have one job each:

- **`build.py`** — reads the model files you put in a source tree, hashes each
  one, copies them into the exact layout the downloader expects, and writes the
  `manifest.json` (plus its `manifest.sha256` pin). Run it whenever a model
  changes. It fails fast if a declared model's files are missing; pass
  `--partial` to skip the absent models and publish only what's fully present
  (handy for publishing an intermediate subset mid-build).
- **`verify.py`** — the host-side "is this pack correct" check. It re-reads the
  manifest, re-hashes every served file against it, and checks the pin. This is
  what you run before publishing, to be sure the
  tree on disk is exactly what the manifest claims.

A model is only ever published whole: if even one of its files is missing,
`--partial` skips the whole model, never half-lists it.

The model files themselves are big and live *outside* the repo (never commit
them — `P-PATH`), under `~/.cache/syntheon/npu-pack/`. Only the two scripts,
`manifest_common.py` (shared helpers), `config.json` and this README are in
the tree.

## The layout

`build.py` turns a flat source tree into a served tree:

```
~/.cache/syntheon/npu-pack/
  src/                          what you download or quantise (your working files)
    intel/classify/resnet50-int8/resnet50.xml
    intel/classify/resnet50-int8/resnet50.bin
    intel/detect/yolov8n-int8/yolov8n.xml
    ...
  served/                       the published tree — the tree `build.py` writes
    npu-models/
      manifest.json
      manifest.sha256
      1/                         pack_version
        intel/classify/resnet50-int8/1/resnet50.xml
        ...
```

The `1/` inside each model path is the model's own version (the `version` field in `config.json`); the top-level `1/` is the
`pack_version`. The app does not read this tree directly: a release flattens it (see "How packs are published" below).

`manifest.json` matches the §6.1 schema exactly — `schema`, `pack_version`, and
one entry per model with `id`/`vendor`/`workload`/`precision`/`files`, each file
carrying `path`, `size` and a 64-char lowercase `sha256`. The parser in
`src/tests/npu/models/manifest.cpp` is the contract; `build.py` validates its own
output with the same rules before writing it, and `verify.py` does the same on
read.

## The model set (`config.json`)

The Intel pack has three models: `resnet50-int8` (classify, INT8), `yolov8n-int8` (detect, INT8) and `llm-1b-int4` (llm, INT4,
stateful). The files of each are listed in `config.json`. The Qualcomm pack is made by the scripts in
[`qualcomm/`](qualcomm/README.md), which also say what is in it and where each model comes from. AMD's pack is made by the scripts in
[`amd/`](amd/README.md) (Phase 4e), which say what is in it and where each model comes from.

## Where the model files come from

There is no vendor-published INT8 IR for these exact models, so the Intel ones are produced with the OpenVINO + NNCF toolkit; the
tested commands are in [`QUANTIZE.md`](QUANTIZE.md). The files are large and live outside the repo, under
`~/.cache/syntheon/npu-pack/`; never commit them.

## Adding or changing a model

1. Drop the files in `~/.cache/syntheon/npu-pack/src/<vendor>/<workload>/<id>/`.
2. Add or edit the entry in `config.json` (id, vendor, workload, precision, version, bare file names).
3. `python3 tools/npu-pack/build.py`, then `python3 tools/npu-pack/verify.py`.

The scripts take `--source-root`, `--output-root`, `--config`, `--pack-version` and `--partial`. Any change to a model file means
a new `pack_version` and a new calibration of the score.

## How packs are published

Packs are releases of `github.com/dakotlyar/syntheon-packs`, one per pack, tagged `intel-2` and `qualcomm-1` (both published).
A release is flat: `manifest.json` and `manifest.sha256` beside one file per manifest path, each `/` in the path turned into
`__`. For example `intel/classify/resnet50-int8/1/resnet50.xml` is the asset `intel__classify__resnet50-int8__1__resnet50.xml`,
fetched from `https://github.com/dakotlyar/syntheon-packs/releases/download/<tag>/<asset>`.

`build.py` writes the tree with real folders (`served/npu-models/<pack_version>/<path>`); for a release, upload its files under the
flat names (`qualcomm/make_pack.py` writes that folder directly). Check a folder before publishing:

- `verify.py --release-dir <folder>` for a flat release folder;
- `verify.py --output-root <served>` for the `build.py` tree.

## The pin

Each pack's manifest is embedded in the app, and the app compiles in the manifest's SHA-256 (`kPins` in
`src/tests/npu/models/packs.cpp`). A download is checked against the embedded manifest and every file against the manifest, so a
changed release can't change what the app accepts. Intel's pin (`intel-2`) is the calibration pin and does not change:

    49c667e586648da8e80f161e9173c4494f27452eb607221834a951a50e8bf6dd

Qualcomm's pin is `13971567515454612eee678ae1444ffad8313382f6682037fb720efd2023e721`. `build.py` and `make_pack.py` write the
digest to `manifest.sha256`; re-run them or read it back with `verify.py`. A new pack means a new tag, a new embedded manifest
and a new pin, and a pin of all zeros fails closed.
