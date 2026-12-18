# The Qualcomm model pack (`qualcomm-1`)

How the NPU test's Qualcomm models are made, checked and laid out (Phase 4d §9.2). Nothing here publishes: the scripts write a
folder, and putting it on GitHub is a separate step that needs the project owner's yes.

## What is in the pack

| Workload | Model | Precision | Source | Licence |
|---|---|---|---|---|
| classify | ResNet-50, Qualcomm AI Hub's ONNX export (`resnet50.onnx` + `resnet50.data`) | W8A8 | `qaihub-public-assets.s3.us-west-2.amazonaws.com/qai-hub-models/models/resnet50/releases/v0.69.0/resnet50-onnx-w8a8.zip`, sha256 `9f13e188ccc38774d71700dd0901926fd52ea9ac276d6c2316f95caa55867486`, used as published | BSD-3-Clause (huggingface.co/qualcomm/ResNet50) |
| detect | YOLOv8n, recipe **q1** below | 8-bit weights, 16-bit activations, head in float | Ultralytics `yolov8n.pt` from the v8.3.0 assets release (sha256 `f59b3d833e2ff32e194b5bb8e08d211dc7c5bdf144b90d2c8412c47ccfc83b36`) | AGPL-3.0 (Ultralytics) |
| llm | TinyLlama 1.1B Chat v1.0, `tinyllama-1.1b-chat-v1.0.Q4_0.gguf` (the one file GenieX's `llama_cpp` plugin opens) | Q4_0 | `TheBloke/TinyLlama-1.1B-Chat-v1.0-GGUF` on Hugging Face, sha256 `da3087fb14aede55fde6eb81a0e55e886810e43509ec82ecdc7aa5d62a03b556` | Apache-2.0 |

Each image model also carries its known-answer files, `check.json` and `check-input.bin`; the LLM carries `check.json`. Paths are
`qualcomm/<workload>/<model id>/1/<file>` and the first file of a model is the one the engine opens. `pack_version` is `q1`, the
release tag `qualcomm-1`. The release folder uses the flat names (`/` turned into `__`).

The licence texts (BSD-3, AGPL-3.0 for YOLOv8n, Apache-2.0) and these sources go into the `syntheon-packs` repository's README.
No picture, COCO file or ImageNet file is in the pack.

## The known-answer files

| File | What | Where it comes from |
|---|---|---|
| classify `check-input.bin` | the 8-bit tensor `[1,3,224,224]` (shorter side 256, centre crop 224, RGB) | a CC0 photograph of a golden retriever: Wikimedia Commons, `File:Golden Retriever adult.jpg`, CC0, sha256 of the file used `7b4cd5b81d8ff5bc36e4aa80682135715d5ad71a56705426ea28079e3a5ef8c3` |
| classify `check.json` | `{"class": 207}` | the model on ONNX Runtime's CPU provider; the class leads the runner-up by 15 of 255 logit steps |
| detect `check-input.bin` | the float tensor `[1,3,640,640]` (letterboxed, pad 114, /255) | a CC0 photograph of a bus: Wikimedia Commons, `File:GO Transit Bus July 2019 Toronto 02.jpg`, CC0, sha256 `5a7df59f678a789c2e33de9d3b6e8d41b212da3300cbb6998f06bdf839c04500` |
| detect `check.json` | `{"boxes":[x1,y1,x2,y2,class, …]}` in the 640 x 640 input | the q1 model's detections with score >= 0.7 and no side under 32 px (a bus and a car), each also found by the float model |
| llm `check.json` | `{"tokens":[…7 ids…], "text":"…"}` | the greedy tokens of the 20 fixed input ids on llama.cpp's CPU path, "The capital of France is Paris." |

Only the tensors are in the pack, never the photographs. The worker's rule: the classifier's top class must be the stored one and
strictly ahead; every stored box must be found with the same class, score >= 0.25 and IoU >= 0.5; the first stored tokens must be
the greedy tokens (the top logit at each step).

## Recipe for the detector (q1, and q2 as the fallback)

ONNX Runtime 1.30's QNN QDQ quantizer, MinMax calibration over **500 COCO val2017 images** (seed 0 shuffle of the sorted names; the
next 500 are held out for the check), per-channel 8-bit weights, 16-bit activations.
- **q1:** everything under `/model.22/` (the six head branches and the decode) stays float. mAP50 −0.51 against the float model.
- **q2** (only if q1's float head turns out slow on the NPU): only the decode stays float. mAP50 −0.52, 3.7 MB.

Accepted when mAP50 on the 500 held-out images is within 1.0 point of the float model's (`evaluate_yolo.py`). Both fit one HTP graph
with CPU fallback off on both Hexagon generations (spike S6). The model ships as `.onnx`, never as a context binary.
COCO images (annotations CC BY 4.0, images under per-image Creative Commons terms) are only read here, to calibrate and score.

## Steps (every container step runs with `--network none`; only fetching the inputs and building the images use the network)

```
docker build -t npu-pack-tools -f Dockerfile .            # ONNX Runtime 1.30.0, onnx, pycocotools, gguf
docker build -t npu-pack-export -f Dockerfile.export .    # Ultralytics + torch (CPU), for the float export only
docker build -t npu-pack-llm -f Dockerfile.llm .          # llama.cpp (CPU), for the LLM's check tokens only
```
Inputs in a work folder `W`: `fetch_inputs.py W` (on the host, stdlib only) downloads them and hashes each one against the SHA-256
`config.json` pins for it (`yolov8n.pt`, COCO `val2017.zip` and `annotations_trainval2017.zip`, the two ResNet zips, the GGUF, the two
CC0 photographs; `--optional` adds the ImageNet sample). A download with another hash is deleted and the script stops; a zip member
with an absolute path, `..`, a drive or a link is refused, and each archive is unpacked into a folder of its own. `make_pack.py` checks
the same hashes again, and each downloaded or recipe-made file's `source_sha256`, and refuses to build on any mismatch.
After that nothing needs the network: run each step below as
`docker run --rm --network none --user $(id -u):$(id -g) -e HOME=/tmp -v W:/w -v …/tools/npu-pack:/t:ro <image> python -I /t/qualcomm/<script> …`
with `W` at `/w` and this folder at `/t`:

1. `export_yolo.py` (export image): the float ONNX. Its bytes differ run to run only in metadata, which the next step strips.
2. `prepare_coco.py`: the 500 + 500 letterboxed `.npy` files.
3. `quantize_yolo.py --recipe q1` (add `--recipe q2` for the fallback): `yolov8n-q1.onnx`, sha256
   `14375413af3683223029ddd596556353ad1ff2d4fdc5015a24774ece750f73e6` (the spike's, byte for byte).
4. `evaluate_yolo.py`: float against q1 (or q2), exit 1 if outside 1.0 point.
5. `evaluate_resnet.py` (optional): top-1 of the float and w8a8 ResNet on the ImageNet sample, below.
6. `make_check_files.py` and `llm_check.py` (LLM image): the check files.
7. `make_pack.py W OUT` (on the host, stdlib only): the flat release folder, `manifest.json`, `manifest.sha256`, `CONTENTS.md`.
8. `../verify.py --release-dir OUT`, `verify_cpu.py OUT` and `llm_check.py … --verify` (LLM image): the pack against its manifest,
   and the CPU-side answers from the built pack. The NPU side is the Qualcomm gate's (§7.1).

## The ImageNet sample used for the ResNet's accuracy check

`evaluate_resnet.py` wants 1,000 images, one per ImageNet class, and reads them from `EliSchwartz/imagenet-sample-images`
(GitHub, branch `master`, zip sha256 `bb004c97beb293cd64522a5414e56d624646b3a67239298a207604cc56737026`, 1,000 JPEGs + a README).
**That repository has no licence file and its README says nothing about licensing**, and the pictures are ImageNet images, which
ImageNet's terms make available for non-commercial research and education only. So they are treated as untrusted and unlicensed
input: unpacked into a folder of their own, read once by this script to compute top-1 on the CPU, and never copied, converted or
shipped. The check files above deliberately come from CC0 photographs instead. If that use isn't wanted, skip step 5: it is an
extra check on the unmodified w8a8 model Qualcomm already publishes (result on 2026-12-18: float 89.2 %, w8a8 88.7 %, 98.5 % agree).

`test_pack_tools.py` (a CTest) checks that a download or a source that isn't the pinned file is refused.
