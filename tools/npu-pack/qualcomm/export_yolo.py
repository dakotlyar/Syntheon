# SPDX-License-Identifier: GPL-3.0-or-later
"""usage: export_yolo.py yolov8n.pt out.onnx   (in the Dockerfile.export image)
The float YOLOv8n of the Qualcomm pack: Ultralytics' v8.3.0 weights, ONNX opset 17, 640 x 640, static shapes."""
import shutil, sys
from ultralytics import YOLO
src, out = sys.argv[1:3]
path = YOLO(src).export(format="onnx", opset=17, imgsz=640, dynamic=False, simplify=True)
shutil.copyfile(path, out)
print("exported", out)
