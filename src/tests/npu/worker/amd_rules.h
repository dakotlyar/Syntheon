// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Small pure rules of the AMD NPU path (Phase 4e design §3, §4), shared by the worker and the app's tests. Plain C++ (no Qt).
//
//  - The placement check. The Vitis AI provider writes an operator report (vitisai_ep_report.json) into the compile cache
//    folder while it compiles (XLNX_ONNX_EP_REPORT_FILE, with enable_cache_file_io_in_mem=0). A model that ran partly on
//    ONNX Runtime's own CPU provider, or in more than one NPU piece, is an Error and never a score. session.disable_cpu_ep_fallback
//    doesn't catch the provider's own CPU operators (they are VITIS_EP_CPU), so they are counted against the pack's limit.
//  - The LLM's fixed prompt: 15 token ids, Llama 3.2's chat template on "The capital of France is", built from the pack's
//    tokenizer.json by tools/npu-pack/verify.py and kept here as a constant (the template adds a dated system block, so a
//    templated prompt isn't stable).

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sb::npu::worker {

struct VitisReport {
    int npuOps = 0;          // deviceStat "NPU"
    int cpuOps = 0;          // deviceStat "CPU": operators ONNX Runtime's own CPU provider got
    int vitisCpuOps = 0;     // deviceStat "VITIS_EP_CPU": the provider's own CPU operators
    int npuSubgraphs = 0;    // subgraphStat on the NPU ("DPU" or "NPU")
    int otherSubgraphs = 0;  // subgraphStat on anything else
};

// Reads deviceStat and subgraphStat out of the report (a 250 KB file whose other keys are skipped). False and *problem when it
// isn't JSON of that shape.
bool parseVitisReport(std::string_view json, VitisReport *out, std::string *problem);

// "" when the model ran as the pack says: no operator on ONNX Runtime's CPU provider, no subgraph off the NPU, exactly
// `expectedSubgraphs` NPU pieces, at least one NPU operator and no more provider-CPU operators than `allowedVitisCpu`.
// Otherwise the Error text.
std::string checkPlacement(const VitisReport &report, int allowedVitisCpu, int expectedSubgraphs);

// Linux: the NPU maps 64 MB buffers into locked memory, and the process's RLIMIT_MEMLOCK must allow them (Phase 4e, Linux spike): the
// classifier fails at 32 MB and works at 64 MB; the LLM fails at 8 MB, HANGS WITHOUT A MESSAGE from 64 to 640 MB, and works at 768 MB and up.
// So below the floor nothing is opened. `limitBytes` is the soft limit (all ones for unlimited). "" when it is enough, else the text.
inline constexpr std::uint64_t kMemlockClassifyBytes = 64ull << 20;
inline constexpr std::uint64_t kMemlockLlmBytes = 768ull << 20;
std::string checkMemlock(std::uint64_t limitBytes, bool llm);

// The LLM's input: Llama 3.2 chat template with no system block on "The capital of France is" (spike S-A1).
inline constexpr int kAmdLlmPromptTokens = 15;
const std::vector<std::int32_t> &amdLlmPromptIds();

} // namespace sb::npu::worker
