# SPDX-License-Identifier: GPL-3.0-or-later
"""usage: make_config.py > config.json

Writes amd/config.json (Phase 4e §3, pack amd-1) from the two Hugging Face repositories AT THEIR PINNED REVISIONS: AMD's INT8
ResNet-50 and AMD's Llama 3.2 1B NPU build. Run once, by a person, when the pack's contents change; the file it writes pins every input
by SHA-256 and fetch_inputs.py / make_pack.py refuse anything else. Files Hugging Face stores with Git LFS carry their SHA-256 in the API;
the small ordinary files are downloaded once here to hash them.

Zero-byte files can't be in a pack (the manifest refuses a size of 0, and GitHub releases refuse an empty asset): they are named in the
model's "empty_files" instead, and the app creates them empty in its copy of the model. The Llama model folder has six (*.super); its
runtime crashes in init without them (the AMD laptop's first run)."""
import hashlib, json, sys, urllib.request

RESNET = ("amd/resnet50", "9571294ec44368fc28d6967f32e95a15abd742c4")
LLAMA = ("amd/Llama-3.2-1B-Instruct_rai_1.9.0_npu", "1f72cf75bdd3c0d8f5c975fd440e9123cefcaab3")
IMAGE = {"file": "inputs/golden-retriever.jpg",
         "url": "https://commons.wikimedia.org/wiki/Special:FilePath/Golden_Retriever_adult.jpg",
         "sha256": "7b4cd5b81d8ff5bc36e4aa80682135715d5ad71a56705426ea28079e3a5ef8c3"}


def get(url):
    req = urllib.request.Request(url, headers={"User-Agent": "syntheon-pack-tools/1"})
    with urllib.request.urlopen(req) as r:
        return r.read()


def listing(repo, rev):
    d = json.loads(get(f"https://huggingface.co/api/models/{repo}/revision/{rev}?blobs=true"))
    assert d["sha"] == rev, (d["sha"], rev)
    return d["siblings"]


def url_of(repo, rev, name):
    return f"https://huggingface.co/{repo}/resolve/{rev}/{name}"


def digest(repo, rev, s):
    lfs = s.get("lfs")
    if lfs and lfs.get("sha256"):
        return lfs["sha256"]
    return hashlib.sha256(get(url_of(repo, rev, s["rfilename"]))).hexdigest()


inputs = [IMAGE]
resnet_in = f"hf/resnet50/{RESNET[1]}/"
inputs.append({"file": resnet_in + "ResNet_int.onnx", "url": url_of(*RESNET, "ResNet_int.onnx"),
               "sha256": next(digest(*RESNET, s) for s in listing(*RESNET) if s["rfilename"] == "ResNet_int.onnx")})
llm_in = f"hf/llama-3.2-1b-npu/{LLAMA[1]}/"
llm_files, empty = [], []
for s in sorted(listing(*LLAMA), key=lambda x: x["rfilename"]):
    name = s["rfilename"]
    if name == ".gitattributes":
        continue          # Git's own file, not part of the model
    if s.get("size") == 0:
        empty.append(name)
        continue
    inputs.append({"file": llm_in + name, "url": url_of(*LLAMA, name), "sha256": digest(*LLAMA, s)})
    llm_files.append(name)
# the file the engine opens first (the folder is opened through its genai_config.json), then the rest in name order
llm_files.remove("genai_config.json")
llm_files.insert(0, "genai_config.json")

cfg = {
    "description": "AMD NPU model pack a1 (Phase 4e \\u00a73): AMD's INT8 ResNet-50 (classify) and AMD's Llama 3.2 1B NPU build (llm), no detect model. Release tag amd-1. Same conventions as qualcomm/config.json.",
    "vendor": "amd",
    "pack_version": "a1",
    "tag": "amd-1",
    "release_readme": "RELEASE-README.md",
    "revisions": {"classify": f"{RESNET[0]}@{RESNET[1]}", "llm": f"{LLAMA[0]}@{LLAMA[1]}"},
    "inputs": inputs,
    "models": [
        {"id": "resnet50-int8", "workload": "classify", "precision": "INT8", "version": "1",
         "files": [{"name": "ResNet_int.onnx", "source": resnet_in + "ResNet_int.onnx",
                    "source_sha256": inputs[1]["sha256"]},
                   {"name": "check.json", "source": "checks/classify/check.json"},
                   {"name": "check-input.bin", "source": "checks/classify/check-input.bin"}]},
        {"id": "llama-3.2-1b-npu", "workload": "llm", "precision": "INT4 AWQ", "version": "1", "empty_files": empty,
         "files": [{"name": n, "source": llm_in + n,
                    "source_sha256": next(i["sha256"] for i in inputs if i["file"] == llm_in + n)} for n in llm_files]
                  + [{"name": "check.json", "source": "checks/llm/check.json"}]},
    ],
}
json.dump(cfg, sys.stdout, indent=2)
print()
