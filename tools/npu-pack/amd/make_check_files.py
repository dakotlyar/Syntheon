# SPDX-License-Identifier: GPL-3.0-or-later
"""usage: make_check_files.py <workdir>

The known-answer files of the AMD pack (Phase 4e §3), written to <workdir>/checks/:
  classify/check-input.bin  the float32 NHWC tensor [1,224,224,3] of a CC0 photograph (the picture itself is never in the pack)
  classify/check.json       {"class": N, "vitis_ep_cpu": 2, "npu_subgraphs": 1}: the class the INT8 model gives on ONNX Runtime's CPU
                            provider, which must lead the runner-up by a margin, and the placement the NPU's operator report must show
  llm/check.json            {"tokens": [8 ids], "text": "..."}: what the NPU measured (pack_common.CHECK_TOKENS)
The class is from the CPU. Whether the NPU agrees on this picture isn't known until the AMD laptop runs it (a miss is an Error on that
PC, never a score)."""
import json, os, sys
import numpy as np, onnxruntime as ort
sys.path.insert(0, os.path.dirname(__file__))
from pack_common import CHECK_TEXT, CHECK_TOKENS, NPU_SUBGRAPHS, VITIS_EP_CPU, resnet_input

work = sys.argv[1]
cfg = json.load(open(os.path.join(os.path.dirname(__file__), "config.json")))
model = next(i["file"] for i in cfg["inputs"] if i["file"].endswith("ResNet_int.onnx"))
x = resnet_input(os.path.join(work, "inputs", "golden-retriever.jpg"))
assert x.dtype == np.float32 and x.shape == (1, 224, 224, 3)
s = ort.InferenceSession(os.path.join(work, model), providers=["CPUExecutionProvider"])
logits = s.run(None, {s.get_inputs()[0].name: x})[0][0].astype(np.float64)
order = np.argsort(-logits)
top, second = int(order[0]), int(order[1])
margin = float(logits[top] - logits[second])
print(f"classify: class {top}, logit {logits[top]:.3f} vs {logits[second]:.3f} (margin {margin:.3f}), second is class {second}")
if margin < 2.0:
    sys.exit("the check image doesn't lead by enough: pick another")
os.makedirs(os.path.join(work, "checks/classify"), exist_ok=True)
open(os.path.join(work, "checks/classify/check-input.bin"), "wb").write(x.tobytes())
json.dump({"class": top, "vitis_ep_cpu": VITIS_EP_CPU, "npu_subgraphs": NPU_SUBGRAPHS}, open(os.path.join(work, "checks/classify/check.json"), "w"))
os.makedirs(os.path.join(work, "checks/llm"), exist_ok=True)
json.dump({"tokens": CHECK_TOKENS, "text": CHECK_TEXT}, open(os.path.join(work, "checks/llm/check.json"), "w"))
print("wrote", os.path.join(work, "checks"))
