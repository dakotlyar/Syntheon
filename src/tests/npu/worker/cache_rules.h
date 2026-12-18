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

} // namespace sb::npu::worker
