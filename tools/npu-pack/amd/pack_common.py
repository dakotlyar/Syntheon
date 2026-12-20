# SPDX-License-Identifier: GPL-3.0-or-later
"""Shared by the AMD pack's scripts (Phase 4e §3): the ResNet input AMD's model takes, and the LLM's fixed prompt as token ids, which
the worker keeps as a constant (src/tests/npu/worker/amd_rules.cpp amdLlmPromptIds)."""
import json
import numpy as np
from PIL import Image

# Llama 3.2's chat template with no system block, on "The capital of France is": the same 15 ids the worker feeds. The template that ships
# in the model folder adds a dated system block (strftime_now), so a templated prompt isn't stable and the ids are kept as a constant.
PROMPT_PIECES = ["<|begin_of_text|>", "<|start_header_id|>", "user", "<|end_header_id|>", "\n\n", "The", " capital", " of", " France", " is",
                 "<|eot_id|>", "<|start_header_id|>", "assistant", "<|end_header_id|>", "\n\n"]
PROMPT_IDS = [128000, 128006, 882, 128007, 271, 791, 6864, 315, 9822, 374, 128009, 128006, 78191, 128007, 271]

# The first greedy token ids the NPU gave for PROMPT_IDS with min_length = max_length = 15 + 256 (EOS ignored): the same in 9 of 9 calls,
# default and turbo power mode, from the model folder and from a read-only copy (spike S-A1, the AMD laptop). They are not reproducible
# on a CPU (AMD's build runs only on its NPU), so they are a measured constant: "Paris. The capital of France is".
CHECK_TOKENS = [60704, 13, 220, 578, 6864, 315, 9822, 374]
CHECK_TEXT = "Paris. The capital of France is"

# What the INT8 ResNet-50's operator report looked like on the NPU (spike S-A3): the provider's own CPU operators (the input
# quantize and the output dequantize) and one NPU piece. The worker's placement check allows no more than this.
VITIS_EP_CPU = 2
NPU_SUBGRAPHS = 1


def bytes_to_unicode():
    """GPT-2's byte -> printable character table: how a byte-level BPE vocabulary spells a space ("G with a dot") or a newline."""
    bs = list(range(ord("!"), ord("~") + 1)) + list(range(0xA1, 0xAD)) + list(range(0xAE, 0x100))
    cs, n = bs[:], 0
    for b in range(256):
        if b not in bs:
            bs.append(b); cs.append(256 + n); n += 1
    return dict(zip(bs, (chr(c) for c in cs)))


def prompt_ids_from_tokenizer(tokenizer_json_path):
    """The ids of PROMPT_PIECES from the pack's own tokenizer.json (each piece is one entry of its vocabulary or one added token)."""
    t = json.load(open(tokenizer_json_path, encoding="utf-8"))
    vocab = t["model"]["vocab"]
    added = {a["content"]: a["id"] for a in t["added_tokens"]}
    table = bytes_to_unicode()
    ids = []
    for piece in PROMPT_PIECES:
        if piece in added:
            ids.append(added[piece])
        else:
            spelled = "".join(table[b] for b in piece.encode("utf-8"))
            ids.append(vocab[spelled])
    return ids


def resnet_input(path):
    """float32 [1,224,224,3] (NHWC): shorter side to 256 (bilinear), centre crop 224, RGB, /255, ImageNet mean and std."""
    im = Image.open(path).convert("RGB")
    w, h = im.size
    s = 256 / min(w, h)
    im = im.resize((round(w * s), round(h * s)), Image.BILINEAR)
    w, h = im.size
    left, top = (w - 224) // 2, (h - 224) // 2
    im = im.crop((left, top, left + 224, top + 224))
    a = (np.asarray(im, dtype=np.float32) / 255 - np.array([0.485, 0.456, 0.406], dtype=np.float32)) / np.array([0.229, 0.224, 0.225], dtype=np.float32)
    return np.ascontiguousarray(a[None], dtype=np.float32)
