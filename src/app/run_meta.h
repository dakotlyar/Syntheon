// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/orchestrator.h"

namespace sb {

// The RunMeta both the window and the command line start a run with: this
// build's version, the system snapshot, and the NPU pack source and cache
// root read at start time. One place, so the two can't drift.
RunMeta makeRunMeta(const SystemSnapshot &system, const QString &npuPackSource, const QString &npuCacheRoot);

} // namespace sb
