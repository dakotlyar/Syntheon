# SPDX-License-Identifier: GPL-3.0-or-later
"""usage: evaluate_yolo.py <workdir> float.onnx candidate.onnx
mAP50 and mAP50-95 of both on the 500 evaluation images (ONNX Runtime CPU provider), and the acceptance rule of Phase 4d §9.2:
the candidate's mAP50 within 1.0 point of the float model's. Exit status 1 if it isn't."""
import json, sys
import numpy as np, onnxruntime as ort
from pycocotools.coco import COCO
from pycocotools.cocoeval import COCOeval

work, float_model, cand_model = sys.argv[1:4]
meta = json.load(open(work + "/meta.json"))
gt = COCO(work + "/annotations/instances_val2017.json")
cats = sorted(gt.getCatIds())

def nms(b, sc, thr):
    x1, y1, x2, y2 = b.T; ar = (x2 - x1) * (y2 - y1); o = sc.argsort()[::-1]; keep = []
    while len(o):
        i = o[0]; keep.append(i)
        if len(o) == 1: break
        r = o[1:]
        w = np.maximum(0, np.minimum(x2[i], x2[r]) - np.maximum(x1[i], x1[r])); h = np.maximum(0, np.minimum(y2[i], y2[r]) - np.maximum(y1[i], y1[r]))
        o = r[w * h / (ar[i] + ar[r] - w * h + 1e-9) <= thr]
    return keep

def evaluate(path):
    so = ort.SessionOptions(); so.intra_op_num_threads = 8
    s = ort.InferenceSession(path, so, providers=["CPUExecutionProvider"]); inp = s.get_inputs()[0].name
    res, ids = [], []
    for f in meta["eval"]:
        r, l, t, w, h = meta["det"][f]; iid = int(f[:-4]); ids.append(iid)
        a = np.load(f"{work}/eval/{f[:-4]}.npy").astype(np.float32) / 255
        out = s.run(None, {inp: a.transpose(2, 0, 1)[None]})[0][0].T
        sc, b = out[:, 4:], out[:, :4]
        i, c = np.nonzero(sc > 0.001); scs = sc[i, c]
        if len(scs) > 3000: t3 = np.argsort(-scs)[:3000]; i, c, scs = i[t3], c[t3], scs[t3]
        bx = np.stack([b[i, 0] - b[i, 2] / 2, b[i, 1] - b[i, 3] / 2, b[i, 0] + b[i, 2] / 2, b[i, 1] + b[i, 3] / 2], 1)
        k = nms(bx + c[:, None] * 4096.0, scs, 0.7)[:300]; bx, scs, c = bx[k], scs[k], c[k]
        bx[:, [0, 2]] = ((bx[:, [0, 2]] - l) / r).clip(0, w); bx[:, [1, 3]] = ((bx[:, [1, 3]] - t) / r).clip(0, h)
        for q in range(len(scs)):
            res.append({"image_id": iid, "category_id": cats[int(c[q])], "bbox": [float(bx[q, 0]), float(bx[q, 1]), float(bx[q, 2] - bx[q, 0]), float(bx[q, 3] - bx[q, 1])], "score": float(scs[q])})
    e = COCOeval(gt, gt.loadRes(res), "bbox"); e.params.imgIds = ids; e.evaluate(); e.accumulate(); e.summarize()
    return 100 * e.stats[1], 100 * e.stats[0]

f50, f5095 = evaluate(float_model)
c50, c5095 = evaluate(cand_model)
print(f"float      mAP50 {f50:.2f}  mAP50-95 {f5095:.2f}")
print(f"candidate  mAP50 {c50:.2f}  mAP50-95 {c5095:.2f}   (mAP50 {c50 - f50:+.2f}, mAP50-95 {c5095 - f5095:+.2f})")
ok = f50 - c50 <= 1.0
print("ACCEPTED: mAP50 within 1.0 point of the float model" if ok else "REJECTED: mAP50 more than 1.0 point under the float model")
sys.exit(0 if ok else 1)
