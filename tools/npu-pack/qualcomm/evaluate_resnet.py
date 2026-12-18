# SPDX-License-Identifier: GPL-3.0-or-later
"""usage: evaluate_resnet.py <float resnet50.onnx> <w8a8 resnet50.onnx> <folder of n<wnid>_<name>.JPEG images>
Top-1 of the float and the w8a8 ResNet-50 on a 1,000-image ImageNet sample (one image per class, the class index = the position
of the wnid in the sorted list of wnids), on the ONNX Runtime CPU provider. Accepted if the w8a8 model is within 1 point of the
float one (Phase 4d §9.2). The images are only read here, to check the model: none is copied into the pack."""
import os, sys
import numpy as np, onnxruntime as ort
sys.path.insert(0, os.path.dirname(__file__))
from pack_common import resnet_input

fl, q, folder = sys.argv[1:4]
files = sorted(f for f in os.listdir(folder) if f.upper().endswith(".JPEG"))
wnids = sorted({f.split("_")[0] for f in files})
if len(files) != 1000 or len(wnids) != 1000:
    sys.exit(f"expected 1000 images of 1000 classes, found {len(files)} / {len(wnids)}")
sf = ort.InferenceSession(fl, providers=["CPUExecutionProvider"])
sq = ort.InferenceSession(q, providers=["CPUExecutionProvider"])
okf = okq = agree = 0
for f in files:
    want = wnids.index(f.split("_")[0])
    x = resnet_input(os.path.join(folder, f))
    xf = x if sf.get_inputs()[0].type == "tensor(uint8)" else x.astype(np.float32) / 255.0
    tf = int(np.argmax(sf.run(None, {sf.get_inputs()[0].name: xf})[0][0]))
    tq = int(np.argmax(sq.run(None, {sq.get_inputs()[0].name: x})[0][0]))
    okf += tf == want; okq += tq == want; agree += tf == tq
print(f"top-1: float {okf / 10:.1f}%  w8a8 {okq / 10:.1f}%  (w8a8 {okq / 10 - okf / 10:+.1f} points); the two agree on {agree / 10:.1f}% of the images")
ok = okf / 10 - okq / 10 <= 1.0
print("ACCEPTED: w8a8 within 1 point of the float model" if ok else "REJECTED: w8a8 more than 1 point under the float model")
sys.exit(0 if ok else 1)
