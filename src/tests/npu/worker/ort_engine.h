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
//
// The AMD path (Phase 4e §1, §3) is the Vitis AI provider through the classic SessionOptionsAppendExecutionProvider, with a
// cache folder and key it fills itself; after the session exists, the provider's operator report is read and the placement
// must be what the pack's check.json says (amd_rules.h) before the known answer runs.

#include "tests/npu/worker/engine_types.h"
#include "tests/npu/worker/win_util.h"

#include <memory>
#include <string>

namespace sb::npu::worker {

class OrtEngine
{
public:
    OrtEngine();
    ~OrtEngine();

    // Loads onnxruntime.dll and the QNN provider from `qnnDir`, registers the provider and finds the NPU device.
    bool init(const win::Path &qnnDir, int expectedArch, Failure *failure);
    // The AMD path (Phase 4e): loads onnxruntime.dll from the pinned Ryzen AI folder and uses the Vitis AI provider that
    // runtime carries. Model::cachePath is then the cache FOLDER and Model::cacheKey names the entry inside it.
    bool initAmd(const win::Path &runtimeDir, const win::Path &vaipConfig, Failure *failure);
    const std::string &ortVersion() const;
    const std::string &providerVersion() const;

    struct Model {
        std::string workload;        // "classify" | "detect"
        win::Path modelPath;      // the .onnx
        win::Path cachePath;      // <key>.onnx under the cache folder (AMD: the cache folder)
        std::string cacheKey;        // AMD only: the entry's name inside the cache folder
        win::Path checkDir;       // check.json and check-input.bin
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
