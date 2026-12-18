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

// ---- the model copies (Phase 4d §14.3 S1)
//
// The worker is elevated and parses what it is given (ONNX Runtime and QNN compile the .onnx, llama.cpp reads the GGUF, the app's own
// parser reads the check files), but the pack's files sit in the data folder, which the signed-in user's unelevated programs can write.
// So each model's files are COPIED into <machineNpuCacheRoot>/models/<model>-<pin digest>/ (the administrator-only tree, made with
// ensureSecureFolder and verified again before every window), hashed there against the pin, and the worker is only ever given the copy.
// The copy is read at most to the pinned size, from a source that isn't a link, and written under a .part name then renamed. A copy
// that is already there is re-hashed against the pin on every start (a size check alone would trust the folder's permissions only):
// ~750 MB for the three models, once per run, outside every timed window. All copies stay; Remove deletes them.
struct StagedModel {
    bool ok = false;
    QString error;       // a sentence for the person, when !ok
    bool stopped = false;   // Stop ended it
    LoadedModel model;   // the same model with `path` and `dir` pointing at the copy
};
// <machineNpuCacheRoot>/models
QString qualcommStageRoot(const QString &root = {});
// The folder of one model's copy (its name is the model's id and the first 16 hex characters of the digest of every pinned file).
QString qualcommStageDir(const LoadedModel &model, const QString &root = {});
StagedModel stageQualcommModel(SecurityHost *host, const QString &root, const LoadedModel &model, const std::function<bool()> &cancelled = {});
// Chain check of the models folder (and the model's folder) like verifyQualcommCacheFolder: "" if fine.
QString verifyQualcommStageFolder(SecurityHost *host, const QString &root, const LoadedModel &model);
// Removes folders under the models folder that aren't any of `keepDirs` (older pins), never following a link.
int pruneQualcommStaging(const QString &root, const QStringList &keepDirs);
// Removes every copy (Settings > Remove). Refuses, and says so, if the folders' permissions aren't what they should be.
bool removeQualcommStaging(SecurityHost *host, const QString &root, QString *error);

// Removes every file in the cache folder that isn't named for one of `keepKeys` (older drivers, runtimes and models,
// another chip's copy, a half-written .tmp). Never follows a link. Returns how many it removed.
int pruneQualcommCache(const QString &root, const QStringList &keepKeys);

} // namespace sb::npu
