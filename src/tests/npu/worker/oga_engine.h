// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The worker's ORT GenAI path for the AMD LLM (Phase 4e design §4): onnxruntime-genai.dll loaded by full path from the pinned
// runtime folder, the entry points looked up by name, only the MIT C header at build time. Windows only; no Qt.
//
//  - The input is token ids (the fixed 15 of amdLlmPromptIds()), appended with OgaGenerator_AppendTokens.
//  - Greedy, with min_length = max_length = prompt + 256 so the model can't stop early and EOS can't end a call (spike S-A1:
//    256 new tokens on every call). A call that ends any other way is an Error (llm_window.h).
//  - ttft = AppendTokens through the first token; decode = the rest. The window and the rules are llm_window.h's.

#include "tests/npu/worker/engine_types.h"
#include "tests/npu/worker/win_util.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace sb::npu::worker {

class OgaEngine
{
public:
    OgaEngine();
    ~OgaEngine();

    bool load(const win::Path &libDir, Failure *failure);
    // Opens the model folder (genai_config.json inside). Failure means the NPU can't be used for the LLM (N/A).
    bool create(const std::string &modelFolderUtf8, Failure *failure);
    void destroy();
    bool created() const;

    // Greedy decoding of the fixed prompt: the first expected.size() token ids must be `expected`.
    bool knownAnswer(const std::vector<std::int32_t> &expected, Failure *failure);

    bool runWindow(double seconds, const StopFlag &stop, WindowResult *out, Failure *failure);

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

} // namespace sb::npu::worker
