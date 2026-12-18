# SPDX-License-Identifier: GPL-3.0-or-later
"""Shared by the Qualcomm pack's scripts (Phase 4d §9.2): the pre-processing each model takes and a Python mirror of the
worker's YOLO decoding (src/tests/npu/worker/known_answer.cpp), so a check file is made with the rule that checks it."""
import numpy as np
from PIL import Image

SCORE_MIN = 0.25      # kDetectScoreMin
IOU_MIN = 0.5         # kDetectIouMin
NMS_IOU = 0.7


def letterbox(path, size=640):
    """RGB, longest side to `size`, pad 114, as the quantization's calibration images were prepared."""
    im = Image.open(path).convert("RGB")
    w, h = im.size
    r = min(size / h, size / w)
    nw, nh = round(w * r), round(h * r)
    im = im.resize((nw, nh), Image.BILINEAR)
    dw, dh = (size - nw) / 2, (size - nh) / 2
    left, top = round(dw - 0.1), round(dh - 0.1)
    a = np.full((size, size, 3), 114, np.uint8)
    a[top:top + nh, left:left + nw] = np.asarray(im)
    return a, r, left, top, w, h


def yolo_input(path):
    """float32 [1,3,640,640] in 0..1: the detector's input tensor."""
    a, *_ = letterbox(path)
    return (a.astype(np.float32) / 255.0).transpose(2, 0, 1)[None].copy()


def resnet_input(path):
    """uint8 [1,3,224,224]: shorter side to 256 (bilinear), centre crop 224, RGB. The model's input is the 8-bit image
    itself (scale 1/255)."""
    im = Image.open(path).convert("RGB")
    w, h = im.size
    sc = 256 / min(w, h)
    im = im.resize((round(w * sc), round(h * sc)), Image.BILINEAR)
    w, h = im.size
    left, top = (w - 224) // 2, (h - 224) // 2
    im = im.crop((left, top, left + 224, top + 224))
    return np.asarray(im).transpose(2, 0, 1)[None].astype(np.uint8).copy()


def _iou(a, b):
    ix = max(0.0, min(a[2], b[2]) - max(a[0], b[0]))
    iy = max(0.0, min(a[3], b[3]) - max(a[1], b[1]))
    inter = ix * iy
    ua = max(0.0, a[2] - a[0]) * max(0.0, a[3] - a[1]) + max(0.0, b[2] - b[0]) * max(0.0, b[3] - b[1]) - inter
    return inter / ua if ua > 0 else 0.0


def decode_yolo(out):
    """out: [1, 4+classes, anchors] (centre x, y, w, h in pixels, then the class scores). One class per anchor (the best),
    score >= SCORE_MIN, per-class NMS at 0.7: exactly known_answer.cpp's decodeYolo()."""
    o = np.asarray(out, np.float32)[0]
    if not np.isfinite(o).all():
        raise ValueError("the output has a value that isn't a number")
    boxes, scores = o[:4].T, o[4:].T
    cls = scores.argmax(1)
    best = scores[np.arange(len(cls)), cls]
    keep = np.nonzero(best >= SCORE_MIN)[0]
    cand = []
    for i in keep:
        cx, cy, w, h = (float(v) for v in boxes[i])
        cand.append((cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2, float(best[i]), int(cls[i])))
    cand.sort(key=lambda d: -d[4])
    kept = []
    for c in cand:
        if not any(k[5] == c[5] and _iou(k, c) > NMS_IOU for k in kept):
            kept.append(c)
    return kept   # (x1, y1, x2, y2, score, class)


def check_detections(found, expected):
    """known_answer.cpp's checkDetections(): '' if every expected (x1,y1,x2,y2,class) has a detection of the same class,
    score >= SCORE_MIN and IoU >= IOU_MIN."""
    for n, e in enumerate(expected):
        if not any(d[5] == e[4] and d[4] >= SCORE_MIN and _iou(d, e) >= IOU_MIN for d in found):
            return f"missed box {n + 1} of {len(expected)} (class {e[4]})"
    return ""
