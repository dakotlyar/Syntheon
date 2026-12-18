// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The worker's ONNX Runtime path for the two image models (Phase 4d §5.2): classify and detect on the Hexagon NPU
// through ONNX Runtime's C API and its QNN execution provider, both loaded by full path from the pinned runtime
// folder. Windows only; no Qt.
//
//  - session.disable_cpu_ep_fallback=1: a model that can't run whole on the NPU fails; it never runs on the CPU.
//  - htp_performance_mode=burst, htp_graph_finalization_optimization_mode=3.
//  - Always from the compile cache: compile once into <cache>.tmp, rename it into place, then load the cache. Every
//    scored run takes the same path (S4: never slower, session creation 10x quicker). The name of the cache file is
//    the app's key; before loading, the arch inside the file (GetCompatibilityInfoFromModel) must be this chip's, or
//    the file is deleted and rebuilt (S4: a v81 chip silently accepts a v73 cache and runs 8-30% slower).
//  - A known answer on a real input before any window (§5.3).

#include "tests/npu/worker/engine_types.h"

#include <memory>
#include <string>

namespace sb::npu::worker {

class OrtEngine
{
public:
    OrtEngine();
    ~OrtEngine();

    // Loads onnxruntime.dll and the QNN provider from `qnnDir`, registers the provider and finds the NPU device.
    bool init(const std::wstring &qnnDir, int expectedArch, Failure *failure);
    const std::string &ortVersion() const;
    const std::string &providerVersion() const;

    struct Model {
        std::string workload;        // "classify" | "detect"
        std::wstring modelPath;      // the .onnx
        std::wstring cachePath;      // <key>.onnx under the cache folder
        std::wstring checkDir;       // check.json and check-input.bin
    };
    // Builds (or reuses) the cache, creates the session from it and runs the known answer. Replaces the previous model.
    bool load(const Model &model, Failure *failure, const StopFlag &stop);

    // One window of `seconds` on the loaded model.
    bool runWindow(double seconds, const StopFlag &stop, WindowResult *out, Failure *failure);

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

} // namespace sb::npu::worker
