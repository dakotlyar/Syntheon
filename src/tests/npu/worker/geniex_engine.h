// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The worker's GenieX path for the LLM (Phase 4d §5.4, §13.2): geniex.dll loaded by full path from the pinned runtime
// folder, 13 functions by GetProcAddress, only the BSD-licensed geniex.h at build time. Windows only; no Qt.
//
//  - Device "HTP0", always named (the default device is not the NPU path, and on Gen 7 fails); power mode burst.
//  - The input is token ids, not text (GenieX's tokenizer adds a BOS and a stray space token).
//  - The window, the counting and the rules are §13.2, in llm_window.h; this file only runs the calls.

#include "tests/npu/worker/engine_types.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace sb::npu::worker {

class GenieEngine
{
public:
    GenieEngine();
    ~GenieEngine();

    // Loads geniex.dll from `libDir` (its plugin folder is `libDir\llama_cpp`) and starts GenieX.
    bool load(const std::wstring &libDir, Failure *failure);
    // Creates the model on HTP0. Failure means the NPU can't be opened for the LLM test (N/A).
    bool create(const std::string &modelUtf8, Failure *failure);
    void destroy();
    bool created() const;
    // GenieX's own version string, "" until load() has run.
    const std::string &version() const;

    // Greedy decoding of the fixed prompt, one token at a time through the model's own logits, must start with `expected`.
    bool knownAnswer(const std::vector<std::int32_t> &expected, Failure *failure);

    bool runWindow(double seconds, const StopFlag &stop, WindowResult *out, Failure *failure);

    // The 20 token ids of the fixed prompt (Intel's, §13.2).
    static const std::vector<std::int32_t> &promptIds();

private:
    struct Impl;
    std::unique_ptr<Impl> d;
};

} // namespace sb::npu::worker
