# The Qualcomm pack's tool image (Phase 4d §9.2): ONNX Runtime 1.30.0's own QNN quantizer and CPU provider, the COCO scorer,
# and the GGUF reader. No network is needed after the inputs are fetched: run it with --network none.
FROM docker.io/library/python:3.12-slim
RUN pip install --no-cache-dir onnxruntime==1.30.0 onnx==1.23.2 numpy pillow pycocotools gguf sympy
