// SPDX-License-Identifier: GPL-3.0-or-later
#include "tests/npu/workloads/decode_rate.h"

#include <cmath>

namespace sb::npu::workloads {

DecodeSum decodeRate(const std::vector<DecodeCall> &calls)
{
    DecodeSum sum;
    for (const DecodeCall &c : calls) {
        if (c.tokens <= 1)
            continue;   // nothing was decoded after the first token
        const double decodeMs = c.callMs - c.ttftMs;
        if (!std::isfinite(decodeMs) || !(decodeMs > 0.0))
            continue;   // not a real span: never fold tokens in without time
        sum.tokens += c.tokens - 1;
        sum.seconds += decodeMs / 1000.0;
        ++sum.calls;
    }
    return sum;
}

} // namespace sb::npu::workloads
