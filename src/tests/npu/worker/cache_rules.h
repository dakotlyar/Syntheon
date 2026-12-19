// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Small pure rules about the Qualcomm compile cache (Phase 4d §5.2), shared by the worker and the app.
// Plain C++ (no Qt).

#include <string>

namespace sb::npu::worker {

// The Hexagon architecture in an ORT EP-context file's compatibility string, which
// GetCompatibilityInfoFromModel returns as "v2:<schema>:<qairt>:<backend>:<arch>:0:0:0" (S4: "v2:6:2.53.0:5.53.0:73:0:0:0").
// -1 if it isn't that shape: the cache is then not trusted and is rebuilt.
int hexagonArchFromCompat(const std::string &compat);

// The Hexagon architecture of a Snapdragon, from its SoC name ("X1E78100" -> 73). -1 for a chip this table doesn't know:
// an unknown chip is "isn't supported yet", never a guess (EC-P4).
int hexagonArchForSoc(const std::string &socName);

// How the NPU is asked for its top speed before the image windows (Phase 4d §15.3, from spikes S10 and S11). Per Hexagon
// architecture: v73 (Snapdragon X) is plain ORT burst and nothing more (the extra step costs it about 2% on classify); v81
// (Snapdragon X2) needs `request_top_state`: a GenieX session opened and closed on HTP0 in burst, before any image window, on
// every worker run. An architecture this table doesn't know gets plain burst.
struct PerfRequest {
    bool topStateStep = false;   // run request_top_state at init
    const char *id = "";         // recorded on the result (metric npu.perf_request)
};
PerfRequest perfRequestForArch(int arch);

} // namespace sb::npu::worker
