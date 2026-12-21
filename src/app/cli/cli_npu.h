// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "app/npu_setup_core.h"
#include "core/result.h"

#include <QString>

#include <functional>

namespace sb::cli {

// `-f` for the NPU (Phase 5 §7): installs the missing pinned runtime and downloads the missing pinned model
// pack, with nobody at the screen. It never prompts, never installs a driver, and never runs the one root
// command a Linux PC may need. The work is runNpuSetup(): the same code, with the same pins, URLs, hashes and
// folders, as the setup dialog; nothing here takes a URL, a folder or a pin from an argument or the environment.
struct NpuFetchRequest {
    NpuSetupBackend backend;       // detect and pinFor are required; check is the real one when empty
    SystemSnapshot snapshot;
    QString packSource;            // the settings' pack source (https:// or file://); "" = the default
    QString cacheRoot;             // the data folder
    bool acceptAmd = false;        // -A
    bool acceptQualcomm = false;   // -Q
    npu::CancelFn cancelled;
    std::function<void(const QString &)> say;   // stderr lines
};

struct NpuFetchOutcome {
    bool ran = false;     // something was installed or downloaded: probe the NPU again
    QString note;         // why the NPU can't run now (replaces the probe's own reason); "" = nothing to add
};

NpuFetchOutcome fetchNpu(const NpuFetchRequest &request);

// Without -f: what to add to the NPU's "not available" text when something that -f would fetch is missing.
QString npuFetchHint(const npu::NpuDetect &det);

} // namespace sb::cli
