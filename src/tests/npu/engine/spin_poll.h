// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Intel's "spin_poll" feeding (Phase 4d §15.2 K6, chosen by spike S9): start one inference asynchronously, then poll for its end in a
// tight loop, so the feeding thread never sleeps and the NPU stays at its top clock. A template over the two C-API calls so the
// loop is tested without a runtime.

#include <chrono>

namespace sb::npu {

constexpr int kOvOk = 0;                // ov_status_e::OK
constexpr int kOvResultNotReady = -9;   // ov_status_e::RESULT_NOT_READY: wait_for(0) says "not finished yet"

enum class SpinPoll { Done, Failed, TimedOut };

// `start()` begins the inference, `ready()` is wait_for(request, 0). Anything but OK from start, and anything but OK or
// RESULT_NOT_READY from ready, is a failure; a poll still not finished at `giveUp` ends with TimedOut, so a stuck call can't spin.
template <class Start, class Ready>
SpinPoll spinPollInfer(Start start, Ready ready, std::chrono::steady_clock::time_point giveUp)
{
    if (start() != kOvOk)
        return SpinPoll::Failed;
    for (;;) {
        const int status = ready();
        if (status == kOvOk)
            return SpinPoll::Done;
        if (status != kOvResultNotReady)
            return SpinPoll::Failed;
        if (std::chrono::steady_clock::now() >= giveUp)
            return SpinPoll::TimedOut;
    }
}

} // namespace sb::npu
