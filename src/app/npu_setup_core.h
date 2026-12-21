// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "core/result.h"
#include "tests/npu/detect/detect.h"
#include "tests/npu/engine/engine.h"
#include "tests/npu/models/pack_fetcher.h"
#include "tests/npu/runtime/runtime_installer.h"

#include <QString>

#include <functional>
#include <memory>

namespace sb {

// The part of the NPU setup that doesn't need a window (Phase 4d §4.3, Phase 5 §7): the install of the
// pinned runtime, the download of the pinned model pack, and the check that the NPU answers. The setup
// dialog's controller and the command line's `-f` both go through this one function, so every 4d/4e
// check (the secure runtime folders, link refusal, the archive's SHA-256, the member list, each file's
// hash, the Visual C++ check, the staged model copies, the full check before an elevated engine
// compiles) is the library code underneath, with nothing to copy and nothing to drop. No argument and no
// environment variable picks a URL, a folder or a pin here.

// The system side, behind small functions so the tests run a fake installer and never a real one.
struct NpuSetupBackend {
    // The whole install of the runtime (files, then the Visual C++ step), or only the Visual C++ step.
    std::function<npu::InstallResult(const npu::RuntimePin &, bool vcOnly, const npu::CancelFn &,
                                     const std::function<void(const npu::InstallProgress &)> &)> install;
    // Does the Visual C++ runtime need installing for this CPU ("x86_64" | "arm64")?
    std::function<bool(const QString &arch)> vcMissing;
    // The models: the pack's files into the data folder.
    std::function<npu::FetchResult(const npu::Pack &, const QString &source, const QString &cacheRoot, const QString &vendor,
                                   const npu::CancelFn &, const std::function<void(const npu::FetchProgress &)> &)> models;
    // "" when the NPU answered, else the reason (for the log and the dialog's details).
    std::function<QString(npu::NpuVendor, const npu::CancelFn &)> check;
    // The pin for a vendor on this PC.
    std::function<const npu::RuntimePin *(npu::NpuVendor)> pinFor;
    // detect() on this PC.
    std::function<npu::NpuDetect()> detect;
    QString root;   // the runtimes' parent (tests); "" = the real data location
};

// install, vcMissing, models and pinFor as the real thing does them. (detect and check are the caller's:
// they need the system snapshot.)
NpuSetupBackend realNpuSetupBackend();

// The pack embedded in this build for a vendor (its manifest is checked against the pin when it is loaded).
npu::Pack embeddedNpuPack(npu::NpuVendor vendor, bool *ok);

// The real "does the NPU answer" check, after an install: the runtime's files are re-checked in full, then the
// runtime loads and compiles the classify model. "" if all is well.
QString realNpuCheck(npu::NpuVendor vendor, const npu::NpuDetect &det, const SystemSnapshot &snapshot, const npu::CancelFn &cancelled,
                     const npu::Pack &pack, const QString &cacheRoot, const npu::RuntimePin &pin, const QString &runtimesParent);

// The part of the setup's last step that needs the models (Phase 4d §14.3): every model file is checked against its pin (the full SHA-256,
// not only the size), then the engine, made by `makeTheEngine`, is started on the pack. A Qualcomm engine is first given what a test run
// gives it (the chip, the driver, all three models) or it could never start. "" if all is well or there are no models yet, else why not.
QString npuSetupModelCheck(npu::NpuVendor vendor, const npu::NpuDetect &det, const SystemSnapshot &snapshot, const std::function<bool()> &cancelled,
                           const npu::Pack &pack, const QString &cacheRoot,
                           const std::function<std::unique_ptr<npu::INpuEngine>(QString *)> &makeTheEngine, const QString &machineRoot = {},
                           bool forceStaging = false);

// A vendor's runtime that comes under the vendor's own licence (AMD, Qualcomm): the link and the one line shown before
// Install in the window, and the switch the command line accepts it with (-A, -Q). "" for a vendor without one.
// No checkbox and no stored setting: installing means accepting.
QString npuLicenseUrl(npu::NpuVendor vendor);
QString npuLicenseExtraUrl(npu::NpuVendor vendor);  // Qualcomm: the onnxruntime-qnn project's licence
QString npuLicenseLine(npu::NpuVendor vendor);

// What to do, decided by the caller.
struct NpuSetupSteps {
    bool installDone = false;  // the runtime's files are in already
    bool vcNeeded = false;     // Windows: Microsoft's Visual C++ runtime has to be installed
    bool vcDone = false;
    bool modelsDone = false;
    bool withModels = false;   // download the model pack
};

struct NpuSetupHooks {
    std::function<void(const QString &stage)> onStage;                  // "vc" | "models" | "check"
    std::function<void(const npu::InstallProgress &)> onInstall;
    std::function<void(const npu::FetchProgress &)> onModels;
};

struct NpuSetupOutcome {
    npu::InstallResult install;
    npu::FetchResult models;
    QString checkError;
    // "" = all done, else "install" | "vc" | "models" | "check" (a cancel reads "install", with install.kind Cancelled).
    QString failedStage;
};

// Runs the steps in order and stops at the first that fails. Blocking: call it from a worker thread. The
// hooks are called from this thread.
NpuSetupOutcome runNpuSetup(const NpuSetupBackend &backend, const npu::RuntimePin &pin, npu::NpuVendor vendor, const SystemSnapshot &snapshot,
                            const npu::Pack &pack, const QString &packSource, const QString &cacheRoot, const NpuSetupSteps &steps,
                            const npu::CancelFn &cancelled, const NpuSetupHooks &hooks = {});

} // namespace sb
