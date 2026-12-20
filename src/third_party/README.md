# Third-party headers

Only the public C headers of three vendor libraries live here, so the Qualcomm NPU worker
(`src/tests/npu/worker`) can call them without linking anything. The libraries themselves are
never in the tree or in a package: the app downloads them from the vendors' own release pages
at the user's request and loads them by full path from its own folder (Phase 4d §4, §5.1).

| Folder | What | Version | Licence |
|---|---|---|---|
| `onnxruntime/` | `onnxruntime_c_api.h`, `onnxruntime_ep_c_api.h`, `onnxruntime_error_code.h` from ONNX Runtime's `include/` | 1.30.0 (`ORT_API_VERSION` 30) | MIT (`LICENSE`) |
| `onnxruntime_genai/` | `ort_genai_c.h`, ONNX Runtime GenAI's C API (the AMD NPU worker only uses the function types, and looks the functions up by name) | 0.18.0-dev, the version in the `onnxruntime-genai.dll` of AMD's Ryzen AI 1.9.0 package | MIT (`LICENSE`) |
| `geniex/` | `geniex.h` from the GenieX SDK's `include/` | 0.13.0 | BSD-3-Clause (`LICENSE`, the header's own SPDX line) |

The headers are byte-for-byte what the vendors' release archives carry. No QNN header is here and
none is ever opened. Both licences are listed in THIRD-PARTY-NOTICES.txt.
