# SPDX-License-Identifier: GPL-3.0-or-later
"""usage: verify_cpu.py <release dir>   (in the Dockerfile image, no network)
Re-runs the CPU-side known answers from the BUILT pack (Phase 4d §9.2), not from the work folder: the files are linked, under
their pack paths, into a scratch folder (so resnet50.data sits beside resnet50.onnx as the model names it), and
  classify  the CPU provider's top-1 on check-input.bin is check.json's class, strictly ahead of the rest;
  detect    every box in check.json is found by the worker's own decoding rule (score >= 0.25, IoU >= 0.5, same class).
The LLM's tokens are checked by llm_check.py --verify in the Dockerfile.llm image. The NPU side is the Qualcomm gate's."""
import json, os, sys, tempfile
import numpy as np, onnxruntime as ort
sys.path.insert(0, os.path.dirname(__file__))
from pack_common import check_detections, decode_yolo

rel = sys.argv[1]
manifest = json.load(open(os.path.join(rel, "manifest.json")))
tmp = tempfile.mkdtemp()
for mo in manifest["models"]:
    for fo in mo["files"]:
        dest = os.path.join(tmp, fo["path"])
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        os.symlink(os.path.abspath(os.path.join(rel, fo["path"].replace("/", "__"))), dest)
bad = 0
for mo in manifest["models"]:
    if mo["workload"] == "llm":
        continue
    d = os.path.join(tmp, os.path.dirname(mo["files"][0]["path"]))
    model = os.path.join(d, [f["path"] for f in mo["files"] if f["path"].endswith(".onnx")][0].rsplit("/", 1)[1])
    check = json.load(open(os.path.join(d, "check.json")))
    raw = open(os.path.join(d, "check-input.bin"), "rb").read()
    s = ort.InferenceSession(model, providers=["CPUExecutionProvider"])
    i = s.get_inputs()[0]
    x = np.frombuffer(raw, np.uint8 if i.type == "tensor(uint8)" else np.float32).reshape(i.shape).copy()
    out = s.run(None, {i.name: x})[0]
    if mo["workload"] == "classify":
        v = out[0].astype(np.int64); order = np.argsort(-v)
        ok = int(order[0]) == check["class"] and v[order[0]] > v[order[1]]
        print(f"classify: class {int(order[0])} (want {check['class']}), logits {v[order[0]]} vs {v[order[1]]}: {'ok' if ok else 'FAIL'}")
    else:
        b = check["boxes"]
        expected = [tuple(b[k:k + 4]) + (int(b[k + 4]),) for k in range(0, len(b), 5)]
        why = check_detections(decode_yolo(out), expected)
        ok = not why
        print(f"detect: {len(expected)} boxes: {'ok' if ok else 'FAIL ' + why}")
    bad += not ok
sys.exit(1 if bad else 0)
