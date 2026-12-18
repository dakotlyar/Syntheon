// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// What the worker's two paths (ONNX Runtime and GenieX) hand back to its command loop. Windows only; no Qt.

#include <atomic>
#include <cstdint>
#include <string>

namespace sb::npu::worker {

struct Failure {
    std::string message;
    // The NPU test can't run here at all (not "it failed"): shown as N/A with this text, and nothing runs first.
    bool notAvailable = false;
};

struct WindowResult {
    std::int64_t units = 0;      // images, or decode tokens
    double seconds = 0.0;        // the measured span (vision: wall; llm: the decode time)
    std::int64_t valid = 0;      // > 0 when the output checks passed
    double ttftMs = 0.0;         // llm only: the first call's time to first token
    double cpuCores = 0.0;       // the worker's CPU time over the window, in cores
    bool stopped = false;        // Stop ended the window early
};

// Set by the command loop's reader thread; polled between inferences and by the token callback.
using StopFlag = std::atomic<bool>;

} // namespace sb::npu::worker
