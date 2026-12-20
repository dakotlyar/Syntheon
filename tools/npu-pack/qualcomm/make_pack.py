# SPDX-License-Identifier: GPL-3.0-or-later
"""usage: make_pack.py <workdir> <output dir> [--config config.json]
Builds a pack's release folder (Qualcomm's by default; AMD's with --config ../amd/config.json, whose "vendor" names it) (Phase 4d §3.1, §9.2): every file of config.json by its flat release name (the
manifest path with "/" turned into "__"), the manifest.json whose exact bytes the app pins, manifest.sha256 (that pin) and
CONTENTS.md (path, size, sha256). Every path must pass the app's strict rule (manifest_common.is_strict_pack_path), and a model's
first file is the one the engine opens (the .onnx, the .gguf). Nothing is published: the folder is only written."""
import argparse, hashlib, json, os, shutil, sys
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
from manifest_common import is_strict_pack_path, serialise_manifest, sha256_of, validate_manifest  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument("work", type=Path); ap.add_argument("out", type=Path)
ap.add_argument("--config", type=Path, default=Path(__file__).with_name("config.json"))
a = ap.parse_args()
cfg = json.loads(a.config.read_text())
vendor = cfg.get("vendor", "qualcomm")
# Every downloaded input must be exactly the one config.json pins, before anything is built from it (an optional one only if present).
for item in cfg.get("inputs", []):
    p = a.work / item["file"]
    if not p.is_file():
        if item.get("optional"):
            continue
        sys.exit(f"missing input {item['file']}: run fetch_inputs.py")
    got = sha256_of(p)
    if got != item["sha256"]:
        sys.exit(f"input {item['file']} has SHA-256 {got}, not the pinned {item['sha256']}: refused")
a.out.mkdir(parents=True, exist_ok=True)
models, rows, failed = [], [], 0
for mo in cfg["models"]:
    files = []
    for fo in mo["files"]:
        rel = f"{vendor}/{mo['workload']}/{mo['id']}/{mo['version']}/{fo['name']}"
        why = is_strict_pack_path(rel)
        if why:
            print(f"PATH RULE FAILS  {rel}: {why}", file=sys.stderr); failed += 1; continue
        src = a.work / fo["source"]
        if not src.is_file():
            sys.exit(f"missing source {src}")
        digest, size = sha256_of(src), src.stat().st_size
        if fo.get("source_sha256") and digest != fo["source_sha256"]:
            sys.exit(f"{fo['source']} has SHA-256 {digest}, not the pinned {fo['source_sha256']}: refused")
        asset = rel.replace("/", "__")
        dest = a.out / asset
        if not (dest.is_file() and dest.stat().st_size == size and sha256_of(dest) == digest):
            shutil.copyfile(src, dest)
        files.append({"path": rel, "size": size, "sha256": digest})
        rows.append((rel, size, digest))
    entry = {"id": mo["id"], "vendor": vendor, "workload": mo["workload"], "precision": mo["precision"], "files": files}
    if mo.get("empty_files"):
        entry["empty_files"] = mo["empty_files"]   # zero-byte files the model needs: names only, the app creates them (Phase 4e)
    models.append(entry)
if failed:
    sys.exit(f"{failed} path(s) fail the strict rule")
manifest = {"schema": 1, "pack_version": cfg["pack_version"], "models": models}
errors = validate_manifest(manifest)
if errors:
    sys.exit("invalid manifest: " + "; ".join(errors))
raw = serialise_manifest(manifest).encode("utf-8")
(a.out / "manifest.json").write_bytes(raw)
pin = hashlib.sha256(raw).hexdigest()
(a.out / "manifest.sha256").write_text(pin + "\n")
lines = [f"# {cfg['tag']} contents", "", f"manifest.json sha256 `{pin}` (pack_version `{cfg['pack_version']}`)", "",
         "| path | size | sha256 |", "|---|---:|---|"]
lines += [f"| `{r}` | {s:,} | `{h}` |" for r, s, h in rows]
total = sum(s for _, s, _ in rows)
lines += ["", f"{len(rows)} files, {total:,} bytes ({total / 1e6:.1f} MB). Not published."]
# Notices that go beside the pack in its release (licences, "Built with ..."): a file of the recipe, copied as README.md. Not a pack file.
if cfg.get("release_readme"):
    shutil.copyfile(a.config.parent / cfg["release_readme"], a.out / "README.md")
(a.out / "CONTENTS.md").write_text("\n".join(lines) + "\n")
print("\n".join(lines))
