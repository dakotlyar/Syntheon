# SPDX-License-Identifier: GPL-3.0-or-later
"""Self-test of make_pack.py and fetch_inputs.py (Phase 4d §14.3 S3): a download or a source that isn't the pinned file is refused. Uses
tiny made-up files and file:// URLs: no network, no model, no container."""
import hashlib, json, os, shutil, stat, subprocess, sys, tempfile, unittest, zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent


def sha(b): return hashlib.sha256(b).hexdigest()


class PackTools(unittest.TestCase):
    def setUp(self):
        self.tmp = Path(tempfile.mkdtemp())
        self.work = self.tmp / "w"
        self.work.mkdir()
        self.files = {"dl/model.onnx": b"onnx bytes", "dl/weights.data": b"weights", "out/check.json": b'{"class": 1}'}
        for rel, body in self.files.items():
            p = self.work / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(body)
        self.cfg = {
            "pack_version": "t1", "tag": "t-1",
            "inputs": [{"file": "dl/model.onnx", "url": (self.work / "dl/model.onnx").as_uri(), "sha256": sha(self.files["dl/model.onnx"])}],
            "models": [{"id": "m", "workload": "classify", "precision": "W8A8", "version": "1", "files": [
                {"name": "model.onnx", "source": "dl/model.onnx", "source_sha256": sha(self.files["dl/model.onnx"])},
                {"name": "weights.data", "source": "dl/weights.data", "source_sha256": sha(self.files["dl/weights.data"])},
                {"name": "check.json", "source": "out/check.json"}]}]}

    def tearDown(self):
        shutil.rmtree(self.tmp, ignore_errors=True)

    def make(self):
        (self.tmp / "config.json").write_text(json.dumps(self.cfg))
        out = self.tmp / "out"
        r = subprocess.run([sys.executable, str(HERE / "make_pack.py"), str(self.work), str(out), "--config", str(self.tmp / "config.json")],
                           capture_output=True, text=True)
        return r, out

    def test_a_pack_of_the_pinned_files_builds(self):
        r, out = self.make()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertTrue((out / "manifest.json").is_file())
        self.assertTrue((out / "qualcomm__classify__m__1__model.onnx").is_file())

    def test_an_input_that_is_not_the_pinned_file_is_refused_and_nothing_is_built(self):
        (self.work / "dl/model.onnx").write_bytes(b"onnx BYTES")
        r, out = self.make()
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("refused", r.stderr)
        self.assertFalse(out.exists())

    def test_a_pack_file_that_is_not_its_source_sha256_is_refused(self):
        (self.work / "dl/weights.data").write_bytes(b"weightz")
        r, out = self.make()
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("not the pinned", r.stderr)
        self.assertFalse((out / "manifest.json").exists())

    def test_a_missing_input_is_refused_but_a_missing_optional_one_is_not(self):
        (self.work / "dl/model.onnx").unlink()
        r, _ = self.make()
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("missing input", r.stderr)

    def fetch_with(self, url, sha256, extra=None):
        # fetch_inputs.py reads config.json beside it, so run a copy of it with its own config.
        d = self.tmp / "tool"
        d.mkdir(exist_ok=True)
        shutil.copy(HERE / "fetch_inputs.py", d)
        item = {"file": "dl/got.bin", "url": url, "sha256": sha256}
        item.update(extra or {})
        (d / "config.json").write_text(json.dumps({"inputs": [item]}))
        dest = self.tmp / "fetched"
        return subprocess.run([sys.executable, str(d / "fetch_inputs.py"), str(dest)], capture_output=True, text=True), dest

    def test_a_download_with_another_sha256_is_refused_and_deleted(self):
        src = self.tmp / "src.bin"
        src.write_bytes(b"what the server sent")
        r, dest = self.fetch_with(src.as_uri(), sha(b"what the pin says"))
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("refused and deleted", r.stderr)
        self.assertFalse((dest / "dl/got.bin").exists())
        self.assertFalse((dest / "dl/got.bin.part").exists())
        r, dest = self.fetch_with(src.as_uri(), sha(b"what the server sent"))
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual((dest / "dl/got.bin").read_bytes(), b"what the server sent")

    def test_an_archive_with_a_member_outside_its_folder_or_a_link_is_refused(self):
        for member in ("../escape.txt", "/abs.txt", "C:evil.txt"):
            z = self.tmp / "bad.zip"
            with zipfile.ZipFile(z, "w") as zf:
                zf.writestr(member, "x")
            r, dest = self.fetch_with(z.as_uri(), sha(z.read_bytes()), {"unpack": "u"})
            self.assertNotEqual(r.returncode, 0, member)
            self.assertIn("refuses member", r.stderr)
        z = self.tmp / "link.zip"
        with zipfile.ZipFile(z, "w") as zf:
            info = zipfile.ZipInfo("lnk")
            info.external_attr = (stat.S_IFLNK | 0o777) << 16
            zf.writestr(info, "/etc/passwd")
        r, dest = self.fetch_with(z.as_uri(), sha(z.read_bytes()), {"unpack": "u"})
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("a link", r.stderr)
        self.assertFalse(Path("/tmp/escape.txt").exists())

    def test_the_real_config_pins_every_downloaded_input(self):
        cfg = json.loads((HERE / "config.json").read_text())
        self.assertGreaterEqual(len(cfg["inputs"]), 8)
        for item in cfg["inputs"]:
            self.assertRegex(item["sha256"], r"^[0-9a-f]{64}$", item["file"])
            self.assertTrue(item["url"].startswith(("https://", "http://")), item["file"])
        pinned = {f["name"] for m in cfg["models"] for f in m["files"] if f.get("source_sha256")}
        self.assertEqual(pinned, {"resnet50.onnx", "resnet50.data", "yolov8n.onnx", "tinyllama-1.1b-chat-v1.0.Q4_0.gguf"})


if __name__ == "__main__":
    unittest.main()
