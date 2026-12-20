#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""npu-pack verify: the host-side "is the served pack correct" check.

Re-reads npu-models/manifest.json, validates it the same way the app's parser
does (manifest.cpp), re-hashes every served file against the manifest's
SHA-256, and checks the manifest.sha256 sidecar (the calibration pin, §20 N5).
Run it on the pack host — or wherever the tree is staged — before and after
publishing. Exit 0 means the tree is exactly what the manifest claims; any
mismatch, missing file or bad digest is a non-zero exit with the path named.

With --release-dir the folder is a flat release folder (Phase 4d §3.1: manifest.json beside one file per manifest path, named
with "/" turned into "__", as tools/npu-pack/qualcomm/make_pack.py writes it): the manifest, its pin, every file's size and SHA-256,
that nothing else is in the folder, and, for a Qualcomm pack, the shape of each model's check files (check.json and
check-input.bin). The CPU-side answers are checked by qualcomm/verify_cpu.py.

Usage:
  verify.py [--output-root DIR]
  verify.py --release-dir DIR
"""
import argparse
import hashlib
import json
import sys
from pathlib import Path

from manifest_common import CACHE_ROOT, is_hex64, sha256_of, validate_manifest


# What a Qualcomm model's check files must look like (src/tests/npu/worker/known_answer.h): the input tensor's exact size.
CHECK_INPUT_BYTES = {"classify": 1 * 3 * 224 * 224, "detect": 4 * 1 * 3 * 640 * 640}
# AMD's ResNet-50 takes a float32 NHWC tensor (1, 224, 224, 3), ImageNet-normalised (Phase 4e).
AMD_CHECK_INPUT_BYTES = {"classify": 4 * 1 * 224 * 224 * 3}


def verify_release(folder):
    manifest_path = folder / "manifest.json"
    if not manifest_path.is_file():
        print(f"verify: {manifest_path} not found", file=sys.stderr)
        return 1
    raw = manifest_path.read_bytes()
    try:
        manifest = json.loads(raw)
    except json.JSONDecodeError as e:
        print(f"verify: manifest.json isn't valid JSON: {e}", file=sys.stderr)
        return 1
    errors = validate_manifest(manifest)   # includes the app's strict path rule
    if errors:
        print("verify: invalid manifest — " + "; ".join(errors), file=sys.stderr)
        return 1
    bad, expected_assets = 0, {"manifest.json", "manifest.sha256", "CONTENTS.md", "README.md"}   # README.md: the notices beside a release
    for mo in manifest["models"]:
        names = {fo["path"].rsplit("/", 1)[-1]: fo for fo in mo["files"]}
        for fo in mo["files"]:
            asset = fo["path"].replace("/", "__")
            expected_assets.add(asset)
            p = folder / asset
            if not p.is_file():
                print(f"  MISSING  {asset}", file=sys.stderr); bad += 1; continue
            if p.stat().st_size != fo["size"] or sha256_of(p) != fo["sha256"].lower():
                print(f"  BAD      {asset} (size or SHA-256 differs from the manifest)", file=sys.stderr); bad += 1
            else:
                print(f"  ok       {fo['path']}  ({fo['size']} bytes)")
        if mo["vendor"] in ("qualcomm", "amd"):
            bad += check_files_shape(folder, mo, names)
    for extra in sorted(p.name for p in folder.iterdir() if p.name not in expected_assets):
        print(f"  EXTRA    {extra} isn't in the manifest", file=sys.stderr); bad += 1
    sidecar = folder / "manifest.sha256"
    got = hashlib.sha256(raw).hexdigest()
    if not sidecar.is_file() or sidecar.read_text().strip().lower() != got:
        print(f"  SIDECAR  manifest.sha256 is missing or isn't {got}", file=sys.stderr); bad += 1
    else:
        print(f"  ok       manifest.sha256 = {got}")
    if bad:
        print(f"verify: {bad} problem(s)", file=sys.stderr)
        return 1
    print("verify: ok — the release folder is exactly what its manifest says")
    return 0


def check_files_shape(folder, mo, names):
    """A Qualcomm model's known-answer files: present, the right shape (the worker reads them with a flat-JSON parser)."""
    bad = 0
    workload = mo["workload"]
    def read(name):
        fo = names.get(name)
        return (folder / fo["path"].replace("/", "__")) if fo else None
    cj = read("check.json")
    if not cj or not cj.is_file():
        print(f"  CHECK    {mo['id']}: no check.json", file=sys.stderr); return 1
    try:
        check = json.loads(cj.read_text())
    except json.JSONDecodeError:
        print(f"  CHECK    {mo['id']}: check.json isn't JSON", file=sys.stderr); return 1
    if not isinstance(check, dict) or any(isinstance(v, dict) for v in check.values()):
        print(f"  CHECK    {mo['id']}: check.json must be a flat object", file=sys.stderr); return 1
    def isnum(v): return isinstance(v, (int, float)) and not isinstance(v, bool)
    if workload == "classify":
        ok = isinstance(check.get("class"), int) and 0 <= check["class"] < 1000
    elif workload == "detect":
        b = check.get("boxes")
        ok = isinstance(b, list) and len(b) > 0 and len(b) % 5 == 0 and all(isnum(v) for v in b)
    else:
        t = check.get("tokens")
        ok = isinstance(t, list) and len(t) >= 1 and all(isinstance(v, int) and v >= 0 for v in t)
    if not ok:
        print(f"  CHECK    {mo['id']}: check.json doesn't have the {workload} answer in the expected form", file=sys.stderr); bad += 1
    sizes = AMD_CHECK_INPUT_BYTES if mo["vendor"] == "amd" else CHECK_INPUT_BYTES
    if workload in sizes:
        inp = read("check-input.bin")
        if not inp or not inp.is_file() or inp.stat().st_size != sizes[workload]:
            print(f"  CHECK    {mo['id']}: check-input.bin must be exactly {sizes[workload]} bytes", file=sys.stderr); bad += 1
    if mo["vendor"] == "amd" and workload == "classify":
        # What the worker's placement check reads (src/tests/npu/worker/ort_engine.cpp): how many of the provider's own CPU operators
        # the model may have and how many NPU pieces it is.
        if not all(isinstance(check.get(k), int) and check[k] >= 0 for k in ("vitis_ep_cpu", "npu_subgraphs")):
            print(f"  CHECK    {mo['id']}: check.json needs vitis_ep_cpu and npu_subgraphs for the placement check", file=sys.stderr); bad += 1
    first = mo["files"][0]["path"]
    # The Qualcomm LLM's first file is the .gguf the engine opens; AMD's LLM is opened as a folder, whose genai_config.json is first.
    if not first.endswith((".gguf", ".onnx")) and not (mo["vendor"] == "amd" and workload == "llm" and first.endswith("/genai_config.json")):
        print(f"  CHECK    {mo['id']}: the first file ({first}) is the one the engine opens: a .onnx or .gguf", file=sys.stderr); bad += 1
    return bad


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--output-root", type=Path, default=CACHE_ROOT / "served")
    ap.add_argument("--release-dir", type=Path, help="a flat release folder (qualcomm/make_pack.py's output)")
    args = ap.parse_args()
    if args.release_dir:
        return verify_release(args.release_dir)

    root = args.output_root
    manifest_path = root / "npu-models" / "manifest.json"
    if not manifest_path.is_file():
        print(f"verify: {manifest_path} not found", file=sys.stderr)
        return 1

    raw = manifest_path.read_bytes()
    try:
        manifest = json.loads(raw)
    except json.JSONDecodeError as e:
        print(f"verify: {manifest_path} isn't valid JSON: {e}", file=sys.stderr)
        return 1

    errors = validate_manifest(manifest)
    if errors:
        print("verify: invalid manifest — " + "; ".join(errors), file=sys.stderr)
        return 1

    version = manifest["pack_version"]
    base = root / "npu-models" / version
    if not base.is_dir():
        print(f"verify: served tree {base} is missing (pack_version {version})", file=sys.stderr)
        return 1

    bad, checked, total = 0, 0, 0
    for mo in manifest["models"]:
        for fo in mo["files"]:
            checked += 1
            p = base / fo["path"]
            if not p.is_file():
                print(f"  MISSING  {fo['path']}", file=sys.stderr)
                bad += 1
                continue
            if p.stat().st_size != fo["size"]:
                print(f"  SIZEDIFF {fo['path']} (served {p.stat().st_size}, manifest {fo['size']})",
                      file=sys.stderr)
                bad += 1
            digest = sha256_of(p)
            if digest != fo["sha256"].lower():
                print(f"  BADHASH  {fo['path']} (served {digest})", file=sys.stderr)
                bad += 1
            else:
                print(f"  ok       {fo['path']}  ({fo['size']} bytes)")
            total += fo["size"]

    sidecar = root / "npu-models" / "manifest.sha256"
    if sidecar.is_file():
        want = sidecar.read_text(encoding="utf-8").strip().lower()
        if not is_hex64(want):
            print(f"  SIDECAR  manifest.sha256 isn't a 64-char hex digest", file=sys.stderr)
            bad += 1
        else:
            got = hashlib.sha256(raw).hexdigest()
            if want != got:
                print(f"  SIDECAR  manifest.sha256 is {want}, manifest.json hashes to {got}",
                      file=sys.stderr)
                bad += 1
            else:
                print(f"  ok       manifest.sha256 matches ({got[:16]}…)")
    else:
        print("  note     no manifest.sha256 sidecar (the calibration pin isn't generated)")

    if bad:
        print(f"verify: {bad} problem(s) across {checked} file(s)", file=sys.stderr)
        return 1
    print(f"verify: ok — {checked} file(s), {total} bytes total ({total / 1e9:.3f} GB)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
