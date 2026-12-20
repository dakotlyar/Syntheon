# amd-1: Syntheon's model pack for AMD NPUs

Built with Llama.

This is the pack Syntheon downloads for the NPU test on a PC with an AMD Ryzen AI NPU (the XDNA 2 chips: Strix Point, Krackan Point and
Strix Halo). It has two models. There is no object-detection model in it yet, because none that gives right answers on AMD's NPU has
been found, so the test shows detect as not available.

| What | Model | Precision | Source | Licence |
|---|---|---|---|---|
| Classify | ResNet-50 v1.5, `ResNet_int.onnx` | INT8 | AMD's `amd/resnet50` on Hugging Face, revision `9571294ec44368fc28d6967f32e95a15abd742c4`, used as published | Apache-2.0 |
| LLM | Llama 3.2 1B Instruct, AMD's NPU build (34 files, 1.9 GB) | INT4 weights (AWQ), BFP16 activations | AMD's `amd/Llama-3.2-1B-Instruct_rai_1.9.0_npu` on Hugging Face, revision `1f72cf75bdd3c0d8f5c975fd440e9123cefcaab3`, used as published | Llama 3.2 Community License (the file `LICENSE.txt` and `USE_POLICY.md` are in the model's folder), with AMD's changes under the MIT licence |

Llama 3.2 is licensed under the Llama 3.2 Community License, Copyright (c) Meta Platforms, Inc. All Rights Reserved.

Each model also has a pair of small files Syntheon uses to check that the NPU gives the right answer before it scores anything:
`check.json` and, for the classifier, `check-input.bin` (a preprocessed tensor of a CC0 photograph of a golden retriever; the photograph
itself isn't in the pack). For the LLM, `check.json` lists the first token ids the NPU gave for a fixed prompt.

The files are exactly what AMD published, with one exception: files that are empty in AMD's repository (six `.super` files) aren't in the
release, because a release can't carry an empty file. The manifest names them and Syntheon creates them, empty, in its copy of the model.

Every file's size and SHA-256 is in `manifest.json`; Syntheon has the SHA-256 of `manifest.json` built in (`manifest.sha256`) and refuses
anything that doesn't match it.
