# The AMD model pack (`amd-1`)

How the NPU test's AMD models are fetched, checked and laid out (Phase 4e §3). Nothing here publishes: the scripts write a folder, and
putting it on GitHub is a separate step that needs the project owner's yes. The release folder, the app's embedded manifest and the pin
are described at the end.

## What is in the pack

| Workload | Model | Precision | Source | Licence |
|---|---|---|---|---|
| classify | ResNet-50 v1.5, `ResNet_int.onnx` | INT8 | AMD's `amd/resnet50` on Hugging Face at revision `9571294ec44368fc28d6967f32e95a15abd742c4`, used as published | Apache-2.0 |
| llm | Llama 3.2 1B Instruct, AMD's NPU build (34 files, 1.9 GB) | INT4 weights (AWQ), BFP16 activations | AMD's `amd/Llama-3.2-1B-Instruct_rai_1.9.0_npu` at revision `1f72cf75bdd3c0d8f5c975fd440e9123cefcaab3`, used as published | Llama 3.2 Community License (`LICENSE.txt`, `USE_POLICY.md` in the model's folder); AMD's changes MIT |

There is no detect model: the Qualcomm YOLOv8n gives garbage on AMD's NPU, and AMD's own `yolov8m` runs but loses detections (both OSes'
spikes), so the NPU test shows detect as not available on AMD. The models can't be shared with the other vendors' packs either (the
Qualcomm W8A8 ResNet gives class 650 for 207 on AMD's NPU with no error).

Paths are `amd/<workload>/<model id>/1/<file>` and the first file of a model is the one the engine opens (the classifier's `.onnx`; the
LLM's `genai_config.json`, since ORT GenAI opens the folder). `pack_version` is `a1`, the release tag `amd-1`. The release folder uses the
flat names (`/` turned into `__`) and carries a `README.md` with the notices ("Built with Llama", the licences).

**Files left out.** The Llama folder has six zero-byte `*.super` files. A manifest can't list an empty file and a GitHub release can't
carry one, so they are in `config.json` under `omitted_empty` and not in the pack. **Not yet proven:** that ORT GenAI loads the model
without them. The spikes copied all 41 files. The AMD laptop's gate answers it (a missing file would show as the LLM not opening, which is
N/A for the test, never a wrong score); if they are needed, the pack's fetcher has to learn to create an empty file.

## The known-answer files

| File | What | Where it comes from |
|---|---|---|
| classify `check-input.bin` | the float32 NHWC tensor `[1,224,224,3]` (shorter side 256, centre crop 224, RGB, /255, ImageNet mean and std) | the same CC0 golden retriever as the Qualcomm pack's (`File:Golden Retriever adult.jpg`, sha256 `7b4cd5b8…ef8c3`) |
| classify `check.json` | `{"class": 207, "vitis_ep_cpu": 2, "npu_subgraphs": 1}` | the class: the model on ONNX Runtime's CPU provider, leading the runner-up by 3.75 logits. The two counts: what the provider's operator report showed for this model on the NPU (spike S-A3) |
| llm `check.json` | `{"tokens":[60704,13,220,578,6864,315,9822,374], "text":"Paris. The capital of France is"}` | measured on the NPU, the same in 9 of 9 calls (spike S-A1) for the 15 fixed prompt ids. AMD's build only runs on its NPU, so this can't be made on a CPU |

The worker's rules are in `src/tests/npu/worker`: the top class must be the stored one and strictly ahead, the placement must be one NPU
piece with no operator on ONNX Runtime's CPU provider and no more provider-CPU operators than stored, and the LLM's first greedy tokens
must be the stored ones. **Not yet proven:** that the NPU gives class 207 on this picture. The spike proved it for another (`dog.jpg`,
class 258, CPU and NPU agreeing) whose licence isn't known. A miss is an Error on that PC with the check text, never a score.

## Steps

```
python3 make_config.py > config.json                  # once, when the contents change: pins every input at its revision
python3 ../qualcomm/fetch_inputs.py W --config config.json   # downloads (the only networked step), every file hashed against the pin
python3 -I make_check_files.py W                      # needs numpy, pillow, onnxruntime: the check files, in W/checks
python3 ../qualcomm/make_pack.py W OUT --config config.json   # the flat release folder, manifest.json, manifest.sha256, CONTENTS.md, README.md
python3 ../verify.py --release-dir OUT                # the folder against its manifest, and the check files' shape
python3 -I verify_cpu.py OUT                          # the CPU-side answers: the prompt ids from the pack's own tokenizer.json, the class
```

Built on 2026-12-19: 38 files, 2,098,894,149 bytes, manifest SHA-256 `6c32dabf3013a6932f823bfd24fa77abadcd072ab70b10a97a26fa6ef308da8f`.

## From the folder to the pin

1. The embedded manifest `src/tests/npu/models/packs/amd-1.json` is a byte-for-byte copy of `OUT/manifest.json`.
2. The release is made in `syntheon-packs` (immutable, tag `amd-1`) from the folder, by whoever may publish.
3. After the AMD laptop's gate the pin in `src/tests/npu/models/packs.cpp` is set from all zeros to the manifest's SHA-256, in a commit of
   its own. Until then `loadPack()` refuses it and the NPU test on AMD says the model pack isn't downloaded.
