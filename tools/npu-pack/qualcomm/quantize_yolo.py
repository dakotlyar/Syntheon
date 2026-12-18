# SPDX-License-Identifier: GPL-3.0-or-later
"""usage: quantize_yolo.py yolov8n-float.onnx out.onnx --workdir W [--recipe q1|q2] [--n 500]

The Qualcomm pack's detector (Phase 4d §9.2), with ONNX Runtime 1.30's QNN QDQ quantizer:
  q1 (the pack): 16-bit activations, 8-bit per-channel weights, MinMax over 500 COCO val2017 images, and everything under
                 /model.22/ (the detection head and its decode) kept in float.
  q2 (the fallback, if q1's float head is slow on the NPU): only the decode (DFL, Sigmoid, box decode, the last Concat) in
                 float; the six branch convolutions stay quantized.
Both compile as one HTP graph with CPU fallback off. The model is shipped as .onnx, never as a context binary."""
import argparse, glob, os
import numpy as np, onnx
from onnxruntime.quantization import CalibrationDataReader, CalibrationMethod, QuantType, quantize
from onnxruntime.quantization.execution_providers.qnn import get_qnn_qdq_config, qnn_preprocess_model

p = argparse.ArgumentParser()
p.add_argument("src"); p.add_argument("out")
p.add_argument("--workdir", required=True); p.add_argument("--recipe", default="q1", choices=["q1", "q2"])
p.add_argument("--n", type=int, default=500)
a = p.parse_args()

m = onnx.load(a.src)
del m.metadata_props[:]   # 1.30's qnn_preprocess_model crashes on the metadata Ultralytics adds
onnx.save(m, a.out + ".nometa.onnx")
pre = a.out + ".pre.onnx"
model = pre if qnn_preprocess_model(a.out + ".nometa.onnx", pre) else a.out + ".nometa.onnx"
m = onnx.load(model)
name = m.graph.input[0].name
head = [n for n in m.graph.node if n.name.startswith("/model.22/")]
if a.recipe == "q1":
    exclude = [n.name for n in head]
else:  # q2: the head's own convolutions (and their activations) stay quantized, the rest is float
    exclude = [n.name for n in head if not (n.op_type in ("Conv", "Sigmoid", "Mul") and "/cv" in n.name and "/dfl/" not in n.name)]
print("kept in float:", len(exclude), "of", len(m.graph.node), "nodes")
files = sorted(glob.glob(a.workdir + "/calib/*.npy"))[: a.n]
if len(files) != a.n:
    raise SystemExit(f"need {a.n} calibration images, found {len(files)}")

class Reader(CalibrationDataReader):
    def __init__(self): self.it = iter(files)
    def get_next(self):
        f = next(self.it, None)
        return None if f is None else {name: (np.load(f).astype(np.float32) / 255).transpose(2, 0, 1)[None]}

cfg = get_qnn_qdq_config(model, Reader(), calibrate_method=CalibrationMethod.MinMax, activation_type=QuantType.QUInt16,
                         weight_type=QuantType.QUInt8, per_channel=True, nodes_to_exclude=exclude or None)
quantize(model, a.out, cfg)
for s in (".nometa.onnx", ".pre.onnx"):
    try: os.remove(a.out + s)
    except OSError: pass
print("wrote", a.out, os.path.getsize(a.out), "bytes,", len(files), "calibration images")
