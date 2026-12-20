// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The Qualcomm LLM window's rules (Phase 4d §13.2), as plain functions over a window's calls so they are tested with a
// fake GenieX profile. Nothing here talks to GenieX: the worker fills a LlmCall from GenieX's profile data after each
// call and asks for the verdict when the window ends.
//
// Spec (the owner's Q5 = C, decode only): 20 input ids, greedy, ignore_eos, 256 tokens a call, back to back for 5 s, the
// token callback cuts the call that is running at the deadline. Rate = Σ(tokens - 1) ÷ Σ decode time (decodeRate()).
// An uncut call must have ended on its length with exactly 256 tokens; anything else is an Error. A window is
// valid only if it decoded at least 8 tokens.

#include <cstdint>
#include <string>
#include <vector>

namespace sb::npu::worker {

inline constexpr int kLlmPromptTokens = 20;
inline constexpr int kLlmMaxTokens = 256;
inline constexpr std::int64_t kLlmMinDecodeTokens = 8;
// The LLM must run on the NPU, not the CPU (§5.4): the worker's CPU time over the window, in cores, must stay at or
// under this. S5c: 1.0 on the NPU, 11 with device=CPU.
inline constexpr double kLlmMaxCpuCores = 1.5;

struct LlmCall {
    std::int64_t generatedTokens = 0;   // GenieX profile: generated_tokens
    std::int64_t promptTokens = 0;      // GenieX profile: prompt_tokens
    std::string stopReason;             // "length", "eos", "user", ...
    double ttftMs = 0.0;                // profile ttft
    double decodeMs = 0.0;              // profile decode_time
};

struct LlmVerdict {
    bool ok = false;
    std::string error;                  // when !ok
    std::int64_t decodeTokens = 0;
    double decodeSeconds = 0.0;
    double ttftMs = 0.0;                // the first call's
    int calls = 0;
    bool cutLast = false;               // the last call was cut at the deadline
};

// `stopped`: the window was ended by Stop, so the last call is cut and the rules about a full window don't apply (the
// workload layer reports Cancelled, never a score).
LlmVerdict evaluateLlmWindow(const std::vector<LlmCall> &calls, bool stopped, int promptTokens = kLlmPromptTokens);

// "" if the window stayed within the CPU limit, else the Error text.
std::string checkCpuCores(double cpuSeconds, double wallSeconds);

} // namespace sb::npu::worker
