// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/worker/llm_window.h"

#include "tests/npu/workloads/decode_rate.h"

#include <cmath>

namespace sb::npu::worker {

LlmVerdict evaluateLlmWindow(const std::vector<LlmCall> &calls, bool stopped, int promptTokens)
{
    LlmVerdict v;
    if (calls.empty()) {
        v.error = "the LLM made no calls in the window";
        return v;
    }
    std::vector<workloads::DecodeCall> decode;
    for (std::size_t i = 0; i < calls.size(); ++i) {
        const LlmCall &c = calls[i];
        if (c.promptTokens != promptTokens) {
            v.error = "the LLM read " + std::to_string(c.promptTokens) + " prompt tokens, not " + std::to_string(promptTokens);
            return v;
        }
        const bool cut = c.stopReason == "user";
        if (cut) {
            // Only the call running at the deadline (or at Stop) is cut: the last one.
            if (i + 1 != calls.size()) {
                v.error = "the LLM was stopped before the end of a window";
                return v;
            }
            v.cutLast = true;
        } else if (c.stopReason != "length" || c.generatedTokens != kLlmMaxTokens) {
            v.error = "the LLM stopped early (" + std::to_string(c.generatedTokens) + " tokens, " + (c.stopReason.empty() ? "no reason" : c.stopReason) + ")";
            return v;
        }
        decode.push_back({c.generatedTokens, c.ttftMs, c.ttftMs + c.decodeMs});
    }
    const workloads::DecodeSum sum = workloads::decodeRate(decode);
    v.decodeTokens = sum.tokens;
    v.decodeSeconds = sum.seconds;
    v.ttftMs = calls.front().ttftMs;
    v.calls = int(calls.size());
    if (!stopped && sum.tokens < kLlmMinDecodeTokens) {
        v.error = "the LLM decoded only " + std::to_string(sum.tokens) + " tokens in the window";
        return v;
    }
    v.ok = true;
    return v;
}

std::string checkCpuCores(double cpuSeconds, double wallSeconds)
{
    if (!(wallSeconds > 0.0) || !std::isfinite(wallSeconds) || !std::isfinite(cpuSeconds))
        return "the LLM window's CPU use couldn't be measured";
    if (cpuSeconds / wallSeconds > kLlmMaxCpuCores)
        return "The LLM didn't run on the NPU";
    return {};
}

} // namespace sb::npu::worker
