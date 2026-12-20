// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The AMD compile cache (Phase 4e §3): where it lives and what names an entry. The Vitis AI provider compiles the INT8 classify
// model on this PC the first time (18-35 s on Windows) into <cache dir>/<key>/ and loads from there after that; nothing is
// shipped, because a cache is tied to the chip, the driver and the runtime. Like Qualcomm's, the folder is per-machine and
// administrator-only (machineNpuCacheRoot(): %ProgramData%\Syntheon\npu-cache), and its folder chain is verified before every
// load. The key is what makes a cache made for another chip, driver, runtime or model never found.
//
// The model copies' folder is the shared staging code (model_staging.h): <machineNpuCacheRoot>/models/amd.

#include "tests/npu/engine/engine.h"
#include "tests/npu/engine/model_staging.h"
#include "tests/npu/runtime/runtime_pins.h"
#include "tests/npu/runtime/runtime_security.h"

#include <QString>
#include <QStringList>

namespace sb::npu {

struct AmdCacheKeyInputs {
    QString pciId;            // "1022:17f0"
    QString deviceName;       // the NPU's name from the snapshot
    QString driverVersion;    // the NPU driver's version, Windows' four-part form
    QString ortVersion;       // ONNX Runtime's own version string
    QString runtimeId;        // the pin's folder name ("ryzenai-1.9.0")
    QString runtimeDigest;    // the pinned runtime's own files (amdRuntimeDigest)
    QString modelDigest;      // the model files (qualcommModelDigest: the same rule, from the manifest's pins)
};

// 64 lower-case hex: SHA-256 over every input, each with its name and length. Any one input changing gives another key.
QString amdCacheKey(const AmdCacheKeyInputs &inputs);

// SHA-256 over the pinned files that decide what the provider compiles to and runs on: every .dll and .json (Windows) or shared object (Linux) of the runtime by its
// pinned digest. "" if the pin has none.
QString amdRuntimeDigest(const RuntimePin *pin);

// <machineNpuCacheRoot(root)>/amd
QString amdCacheDir(const QString &root = {});

// Makes the cache folder with the administrator-only permissions and verifies the chain; `host` null = no permission model.
bool prepareAmdCacheFolder(SecurityHost *host, const QString &root, QString *error);
// The same chain check without making anything: "" if fine, else what is wrong. Run before every load.
QString verifyAmdCacheFolder(SecurityHost *host, const QString &root);

// Removes every entry folder that isn't one of `keepKeys` (older drivers, runtimes, models, another chip's) and every loose file.
// Never follows a link. Returns how many it removed.
int pruneAmdCache(const QString &root, const QStringList &keepKeys);

inline QString amdStageRoot(const QString &root = {}) { return stagingRoot(QStringLiteral("amd"), root); }
inline StagedModel stageAmdModel(SecurityHost *host, const QString &root, const LoadedModel &model, const std::function<bool()> &cancelled = {})
{
    return stageModel(host, root, QStringLiteral("amd"), model, cancelled);
}
inline QString verifyAmdStageFolder(SecurityHost *host, const QString &root, const LoadedModel &model)
{
    return verifyStagingFolder(host, root, QStringLiteral("amd"), model);
}
inline int pruneAmdStaging(const QString &root, const QStringList &keepDirs) { return pruneStaging(root, QStringLiteral("amd"), keepDirs); }

} // namespace sb::npu
