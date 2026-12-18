# SPDX-License-Identifier: GPL-3.0-or-later
"""usage: prepare_coco.py <val2017.zip> <annotations_trainval2017.zip> <workdir>
Picks 500 calibration and 500 disjoint evaluation images from COCO val2017 (seed 0 shuffle of the sorted names), letterboxes
them to 640 (pad 114) and writes them as uint8 .npy under <workdir>/calib and <workdir>/eval, plus meta.json and the
annotations. COCO images are used only to build and check the pack: none ships (their licences are per image)."""
import io, json, os, random, sys, zipfile
import numpy as np
from PIL import Image
sys.path.insert(0, os.path.dirname(__file__))
from pack_common import letterbox

val, ann, work = sys.argv[1:4]
zf = zipfile.ZipFile(val)
names = sorted(n for n in zf.namelist() if n.endswith(".jpg"))
rnd = random.Random(0)
shuffled = [os.path.basename(n) for n in names]
rnd.shuffle(shuffled)
calib, ev = shuffled[:500], shuffled[500:1000]
meta = {"calib": calib, "eval": ev, "det": {}}
for sub, lst in (("calib", calib), ("eval", ev)):
    os.makedirs(f"{work}/{sub}", exist_ok=True)
    for f in lst:
        tmp = f"{work}/_img.jpg"
        with open(tmp, "wb") as t:
            t.write(zf.read("val2017/" + f))
        a, r, l, t_, w, h = letterbox(tmp)
        np.save(f"{work}/{sub}/{f[:-4]}.npy", a)
        meta["det"][f] = [r, l, t_, w, h]
os.remove(f"{work}/_img.jpg")
json.dump(meta, open(f"{work}/meta.json", "w"))
with zipfile.ZipFile(ann) as z:
    os.makedirs(f"{work}/annotations", exist_ok=True)
    with open(f"{work}/annotations/instances_val2017.json", "wb") as o:
        o.write(z.read("annotations/instances_val2017.json"))
print(len(calib), len(ev))
