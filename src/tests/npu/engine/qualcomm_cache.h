// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The Qualcomm compile cache (Phase 4d §5.2, §14.2 N2): where it lives, what names a cache file, and how it is kept.
//
// A cache file is an ONNX Runtime EP-context model: it holds code the NPU runs and the provider loads, so it is treated
// as code. It lives in the per-machine, administrator-only folder (machineNpuCacheRoot(): %ProgramData%\Syntheon\npu-cache
// on Windows) made with ensureSecureFolder, and the folder chain is verified again before every load, never trusted from
// when it was made.
//
// The name of a file is its key, so a cache made for another chip, driver, runtime or model is never found. S4: a Gen 7
// chip silently accepts a Gen 6 cache and runs 8.5-30% slower, and ONNX Runtime's own compatibility call can't tell. The
// worker checks the architecture inside the file as well, as a second gate.

#include "tests/npu/engine/engine.h"
#include "tests/npu/engine/model_staging.h"
#include "tests/npu/runtime/runtime_pins.h"
#include "tests/npu/runtime/runtime_security.h"

#include <QString>
#include <QStringList>

namespace sb::npu {

// QAIRT, the Qualcomm AI Runtime that onnxruntime-qnn 2.9.0 is built on (its compatibility string says 2.53.0). A
// different QAIRT is a different provider build, which the pinned file digests below also cover.
inline const QString kQualcommQairtVersion = QStringLiteral("2.53.0");

struct QualcommCacheKeyInputs {
    int arch = -1;                 // Hexagon architecture, 73 or 81
    QString socName;               // the NPU's name from the snapshot
    QString driverVersion;         // the NPU driver's version
    QString ortVersion;            // ONNX Runtime's own version string
    QString providerVersion;       // the QNN provider's version
    QString qairtVersion;          // kQualcommQairtVersion
    QString runtimeDigest;         // the pinned runtime's own DLLs (qualcommRuntimeDigest)
    QString modelDigest;           // the model files (modelDigest)
};

// 64 lower-case hex: SHA-256 over every input, each with its name and length, so no two inputs can run together.
QString qualcommCacheKey(const QualcommCacheKeyInputs &inputs);

// SHA-256 over the model's files as the manifest PINS them: every file except the pack's check files (check*), in name order, each with
// its name, size and pinned SHA-256. Nothing is read from the disk, so the key can't be steered by what a user-writable folder holds
// (a swapped model compiled under the real key). "" if the model has no pinned model file or a pin that isn't 64 hex characters.
QString qualcommModelDigest(const LoadedModel &model);

// SHA-256 over the pinned files that decide what the provider compiles to: onnxruntime.dll, the QNN provider and the QAIRT
// HTP libraries, by their pinned digests. "" if the pin table doesn't have them.
QString qualcommRuntimeDigest(const RuntimePin *pin);

// <machineNpuCacheRoot(root)>/qualcomm
QString qualcommCacheDir(const QString &root = {});
// <qualcommCacheDir>/<key>.onnx
QString qualcommCacheFile(const QString &key, const QString &root = {});

// Makes the cache folder (Syntheon, npu-cache, qualcomm) with the administrator-only permissions and verifies the chain.
// `host` null means no permission model here (Linux, tests with no fake): the folders are only made. False and *error
// (a sentence for the person) if it can't be made or the folders aren't what they should be.
bool prepareQualcommCacheFolder(SecurityHost *host, const QString &root, QString *error);
// The same chain check without making anything: "" if fine, else what is wrong. Run before every load.
QString verifyQualcommCacheFolder(SecurityHost *host, const QString &root);

// ---- the model copies (Phase 4d §14.3 S1): the shared code is model_staging.h; these are Qualcomm's names for it, so its folder is
// <machineNpuCacheRoot>/models/qualcomm.
inline QString qualcommStageRoot(const QString &root = {}) { return stagingRoot(QStringLiteral("qualcomm"), root); }
inline QString qualcommStageDir(const LoadedModel &model, const QString &root = {}) { return stagingDir(QStringLiteral("qualcomm"), model, root); }
inline StagedModel stageQualcommModel(SecurityHost *host, const QString &root, const LoadedModel &model, const std::function<bool()> &cancelled = {})
{
    return stageModel(host, root, QStringLiteral("qualcomm"), model, cancelled);
}
inline QString verifyQualcommStageFolder(SecurityHost *host, const QString &root, const LoadedModel &model)
{
    return verifyStagingFolder(host, root, QStringLiteral("qualcomm"), model);
}
inline int pruneQualcommStaging(const QString &root, const QStringList &keepDirs) { return pruneStaging(root, QStringLiteral("qualcomm"), keepDirs); }
inline bool removeQualcommStaging(SecurityHost *host, const QString &root, QString *error) { return removeStaging(host, root, QStringLiteral("qualcomm"), error); }

// Removes every file in the cache folder that isn't named for one of `keepKeys` (older drivers, runtimes and models,
// another chip's copy, a half-written .tmp). Never follows a link. Returns how many it removed.
int pruneQualcommCache(const QString &root, const QStringList &keepKeys);

} // namespace sb::npu
