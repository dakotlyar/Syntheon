# SPDX-License-Identifier: GPL-3.0-or-later
"""usage: verify_cpu.py <release folder>

The CPU-side answers of the built AMD pack (Phase 4e §3), from the pack as it will be published (the flat release folder):
  - the fixed LLM prompt: the 15 ids the worker keeps as a constant are what the pack's own tokenizer.json gives for the pieces;
  - the LLM's check.json is the measured constant;
  - the classifier's check.json class is what ONNX Runtime's CPU provider gives on the pack's check-input.bin, leading by a margin.
The NPU side (the same answers on the NPU, and the placement) is the AMD laptop's gate. Run `../verify.py --release-dir` first for the
manifest."""
import json, os, sys, tempfile
import numpy as np, onnxruntime as ort
sys.path.insert(0, os.path.dirname(__file__))
from pack_common import CHECK_TEXT, CHECK_TOKENS, NPU_SUBGRAPHS, PROMPT_IDS, VITIS_EP_CPU, prompt_ids_from_tokenizer

folder = sys.argv[1]
asset = lambda m, name: os.path.join(folder, f"amd__{m}__{name}")
bad = 0

ids = prompt_ids_from_tokenizer(asset("llm__llama-3.2-1b-npu__1", "tokenizer.json"))
if ids != PROMPT_IDS:
    print(f"PROMPT   the tokenizer gives {ids}, not the worker's {PROMPT_IDS}", file=sys.stderr); bad += 1
else:
    print(f"ok       the 15 prompt ids are the tokenizer's")

llm = json.load(open(asset("llm__llama-3.2-1b-npu__1", "check.json")))
if llm.get("tokens") != CHECK_TOKENS or llm.get("text") != CHECK_TEXT:
    print("LLMCHECK check.json isn't the measured tokens", file=sys.stderr); bad += 1
else:
    print(f"ok       the LLM's check tokens are the measured {len(CHECK_TOKENS)}")

cj = json.load(open(asset("classify__resnet50-int8__1", "check.json")))
x = np.fromfile(asset("classify__resnet50-int8__1", "check-input.bin"), dtype=np.float32).reshape(1, 224, 224, 3)
s = ort.InferenceSession(asset("classify__resnet50-int8__1", "ResNet_int.onnx"), providers=["CPUExecutionProvider"])
logits = s.run(None, {s.get_inputs()[0].name: x})[0][0].astype(np.float64)
order = np.argsort(-logits)
if int(order[0]) != cj["class"] or logits[order[0]] - logits[order[1]] < 2.0:
    print(f"CLASSIFY the CPU gives class {int(order[0])} (margin {logits[order[0]] - logits[order[1]]:.2f}), check.json says {cj['class']}", file=sys.stderr); bad += 1
else:
    print(f"ok       classify: class {cj['class']}, margin {logits[order[0]] - logits[order[1]]:.2f}")
if cj.get("vitis_ep_cpu") != VITIS_EP_CPU or cj.get("npu_subgraphs") != NPU_SUBGRAPHS:
    print("PLACEMENT check.json's placement isn't the one the NPU's report showed", file=sys.stderr); bad += 1
sys.exit(1 if bad else 0)
