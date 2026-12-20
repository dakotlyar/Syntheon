# SPDX-License-Identifier: GPL-3.0-or-later
"""usage: fetch_inputs.py <workdir> [--optional] [--config config.json]   (AMD's pack: --config ../amd/config.json)
Downloads the pack's inputs into <workdir> (the only step that needs the network; every container step after it runs with
--network none) and unpacks the ones config.json says to. Every download is hashed and must be the SHA-256 config.json lists, or it
is deleted and the script stops: a mirror, a proxy or a hijacked URL can't hand the build anything else. A file already there is
re-hashed, never trusted. Zip members with an absolute path, '..' or a link are refused, and each archive goes into a folder of its
own. --optional also fetches the optional inputs (the ImageNet sample)."""
import hashlib, json, os, shutil, stat, sys, urllib.request, zipfile
from pathlib import Path

CONFIG = Path(__file__).with_name("config.json")


def sha256_of(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def fetch(url, dest, want):
    tmp = dest.with_name(dest.name + ".part")
    req = urllib.request.Request(url, headers={"User-Agent": "syntheon-pack-tools/1"})
    with urllib.request.urlopen(req) as r, open(tmp, "wb") as out:
        shutil.copyfileobj(r, out, 1 << 20)
    got = sha256_of(tmp)
    if got != want:
        tmp.unlink()
        sys.exit(f"{dest.name}: the download has SHA-256 {got}, not the pinned {want}: refused and deleted")
    os.replace(tmp, dest)


def safe_unpack(archive, folder):
    """Unpacks into an EMPTY folder of its own, refusing anything that could land outside it."""
    if folder.exists():
        shutil.rmtree(folder)
    folder.mkdir(parents=True)
    root = folder.resolve()
    with zipfile.ZipFile(archive) as z:
        for info in z.infolist():
            name = info.filename
            mode = (info.external_attr >> 16) & 0xFFFF
            if name.startswith(("/", "\\")) or ".." in Path(name).parts or ":" in name or stat.S_ISLNK(mode):
                sys.exit(f"{archive.name}: refuses member {name!r} (absolute, '..', a drive or a link)")
            target = (folder / name).resolve()
            if root != target and root not in target.parents:
                sys.exit(f"{archive.name}: member {name!r} would land outside the folder")
        z.extractall(folder)


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    work = Path(sys.argv[1])
    optional = "--optional" in sys.argv
    config = Path(sys.argv[sys.argv.index("--config") + 1]) if "--config" in sys.argv else CONFIG
    for item in json.loads(config.read_text())["inputs"]:
        if item.get("optional") and not optional:
            continue
        dest = work / item["file"]
        dest.parent.mkdir(parents=True, exist_ok=True)
        if dest.is_file() and sha256_of(dest) == item["sha256"]:
            print(f"ok       {item['file']}")
        else:
            dest.unlink(missing_ok=True)
            print(f"fetching {item['file']}")
            fetch(item["url"], dest, item["sha256"])
        if item.get("unpack"):
            safe_unpack(dest, work / item["unpack"])
    print("every input is the pinned one")


if __name__ == "__main__":
    main()
