# SPDX-License-Identifier: GPL-3.0-or-later
"""usage: make_check_files.py --out DIR --resnet resnet50.onnx --resnet-image a.jpg --yolo yolov8n-q1.onnx --yolo-float yolov8n-float.onnx --yolo-image b.jpg

The known-answer files of the image models (Phase 4d §5.3): for each model a `check-input.bin` (exactly the input tensor's
bytes: the classifier's uint8 [1,3,224,224], the detector's float32 [1,3,640,640]) and a `check.json` with the answer the model
must give.
  classify  {"class": N}                                   the class the model gives, which must lead every other by a margin
  detect    {"boxes": [x1,y1,x2,y2,class, ...]}            pixels in the 640 x 640 input; only detections with score >= 0.7 and no side under 32 px
                                                           (the worker needs >= 0.25 and IoU >= 0.5, so a quantization or
                                                           driver difference has room, and a few pixels can't ruin the overlap), each also found by the float model
The answers come from ONNX Runtime's CPU provider, with the same decoding the worker uses (pack_common.decode_yolo). The
pictures are CC0; only these tensors go into the pack, never the pictures."""
import argparse, json, os, sys
import numpy as np, onnxruntime as ort
sys.path.insert(0, os.path.dirname(__file__))
from pack_common import check_detections, decode_yolo, resnet_input, yolo_input

p = argparse.ArgumentParser()
p.add_argument("--out", required=True)
p.add_argument("--resnet", required=True); p.add_argument("--resnet-image", required=True)
p.add_argument("--yolo", required=True); p.add_argument("--yolo-float", required=True); p.add_argument("--yolo-image", required=True)
a = p.parse_args()
cpu = ["CPUExecutionProvider"]

# ---- classify
x = resnet_input(a.resnet_image)
assert x.dtype == np.uint8 and x.shape == (1, 3, 224, 224)
s = ort.InferenceSession(a.resnet, providers=cpu)
logits = s.run(None, {s.get_inputs()[0].name: x})[0][0].astype(np.int64)
order = np.argsort(-logits)
top, second = int(order[0]), int(order[1])
margin = int(logits[top] - logits[second])
print(f"classify: class {top}, logits {logits[top]} vs {logits[second]} (margin {margin})")
if margin < 8:
    sys.exit("the check image doesn't lead by enough: pick another")
d = os.path.join(a.out, "classify"); os.makedirs(d, exist_ok=True)
open(os.path.join(d, "check-input.bin"), "wb").write(x.tobytes())
json.dump({"class": top}, open(os.path.join(d, "check.json"), "w"))

# ---- detect
x = yolo_input(a.yolo_image)
assert x.dtype == np.float32 and x.shape == (1, 3, 640, 640)
sq = ort.InferenceSession(a.yolo, providers=cpu); sf = ort.InferenceSession(a.yolo_float, providers=cpu)
oq = sq.run(None, {sq.get_inputs()[0].name: x})[0]
of = sf.run(None, {sf.get_inputs()[0].name: x})[0]
dq, df = decode_yolo(oq), decode_yolo(of)
strong = [d for d in dq if d[4] >= 0.7 and min(d[2] - d[0], d[3] - d[1]) >= 32]
expected = [(d[0], d[1], d[2], d[3], d[5]) for d in strong]
for d in strong:
    print("detect: class %d score %.3f box %s" % (d[5], d[4], [round(v, 1) for v in d[:4]]))
if not expected:
    sys.exit("no large detection with a score of 0.7 or more: pick another picture")
bad = check_detections(df, expected)
if bad:
    sys.exit("the float model doesn't find what the quantized one does: " + bad)
print(f"detect: {len(strong)} expected boxes; the quantized model finds {len(dq)} in all, the float model {len(df)}")
d = os.path.join(a.out, "detect"); os.makedirs(d, exist_ok=True)
open(os.path.join(d, "check-input.bin"), "wb").write(x.tobytes())
boxes = []
for e in expected:
    boxes += [round(float(e[0]), 1), round(float(e[1]), 1), round(float(e[2]), 1), round(float(e[3]), 1), int(e[4])]
json.dump({"boxes": boxes}, open(os.path.join(d, "check.json"), "w"))
