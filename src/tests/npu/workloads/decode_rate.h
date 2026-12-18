// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The decode-only LLM rate (Phase 4d §13.2, §13.8.2): the one place that says how a decode rate is counted.
// The Qualcomm worker uses it with GenieX's profile and the Intel dev-hooks calibration mode uses it with OpenVINO
// GenAI's perf metrics, so the Intel decode anchor and a Qualcomm score are counted by the same rule.
//
// A call is `tokens` generated tokens in `callMs` milliseconds, of which `ttftMs` were the prompt and the first token
// (the first token comes out of the prefill). The decode part is therefore (tokens - 1) tokens in (callMs - ttftMs).
// A call with one token or none adds nothing, and neither does one whose decode time isn't a positive, finite span.
//
// Plain C++ (no Qt): the worker has none.

#include <cstdint>
#include <vector>

namespace sb::npu::workloads {

struct DecodeCall {
    std::int64_t tokens = 0;   // tokens generated in the call, the first one included
    double ttftMs = 0.0;       // prompt processing plus the first token
    double callMs = 0.0;       // the whole call
};

struct DecodeSum {
    std::int64_t tokens = 0;   // sum of (tokens - 1) over the calls that count
    double seconds = 0.0;      // sum of (callMs - ttftMs) over the same calls, in seconds
    int calls = 0;             // how many calls counted
    // tokens / seconds; 0 when nothing counted.
    double rate() const { return seconds > 0.0 ? double(tokens) / seconds : 0.0; }
};

DecodeSum decodeRate(const std::vector<DecodeCall> &calls);

} // namespace sb::npu::workloads
