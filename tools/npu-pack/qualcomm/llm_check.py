# SPDX-License-Identifier: GPL-3.0-or-later
"""usage: llm_check.py <model.gguf> <check.json> [--tokens N | --verify]   (in the Dockerfile.llm image)
The LLM's check file (Phase 4d §5.3, §13.2). Two things, from the GGUF itself:
  1. the 20 token ids the worker feeds the model (Intel's, TinyLlama's chat template on "The capital of France is", no BOS)
     detokenize, with this GGUF's own vocabulary, to exactly that template text;
  2. the first N greedy token ids the model gives for them on llama.cpp's CPU path. The worker checks the NPU against these
     with the top-1 logit at each step, which is what greedy decoding takes."""
import json, sys
from llama_cpp import Llama

IDS = [529, 29989, 1792, 29989, 29958, 13, 1576, 7483, 310, 3444, 338, 2, 13, 29966, 29989, 465, 22137, 29989, 29958, 13]
TEXT = "<|user|>\nThe capital of France is</s>\n<|assistant|>\n"
path, out = sys.argv[1:3]
verify = "--verify" in sys.argv   # compare with the pack's check.json at `out` instead of writing it
n = int(sys.argv[sys.argv.index("--tokens") + 1]) if "--tokens" in sys.argv else 7
llm = Llama(model_path=path, n_ctx=512, n_gpu_layers=0, seed=1, verbose=False, logits_all=True)
back = llm.detokenize(IDS, special=True).decode("utf-8")
# SentencePiece writes the space before a word as part of the piece: the ids after "</s>" start a new line, so compare as given
if back != TEXT and back.lstrip(" ") != TEXT:
    sys.exit(f"the 20 ids detokenize to {back!r}, not {TEXT!r}")
ids = list(IDS)
got = []
for _ in range(n + 1):
    llm.reset()
    llm.eval(ids)
    nxt = int(llm.scores[llm.n_tokens - 1].argmax())
    got.append(nxt)
    ids.append(nxt)
text = llm.detokenize(got[:n]).decode("utf-8")
print("ids:", got, "text:", repr(text), "| the next one is", got[n], "(2 = end of sequence)")
if verify:
    want = json.load(open(out))["tokens"]
    if want != got[:len(want)]:
        sys.exit(f"the pack's check.json says {want}, this GGUF gives {got[:len(want)]}")
    print("ok: the pack's check.json matches this GGUF's greedy tokens")
else:
    json.dump({"tokens": got[:n], "text": text}, open(out, "w"))
