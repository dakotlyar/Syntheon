// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Copies of a model's files in the administrator-only tree (Phase 4d §14.3 S1 and S4), shared by the vendors' engines.
//
// The engines run elevated on Windows and parse what they are given (ONNX Runtime and QNN compile an .onnx, llama.cpp reads a GGUF,
// OpenVINO reads .xml/.bin and GenAI reads a model folder and its tokenizers), but the pack's files sit in the data folder, which the
// signed-in user's unelevated programs can write. So each model's files are COPIED into
// <machineNpuCacheRoot>/models/<vendor>/<model>-<pin digest>/ (the administrator-only tree, made with ensureSecureFolder and verified
// again before every window), hashed there against the manifest's pins, and the engine is only ever given the copy.
//
// The copy is read at most to the pinned size, from a source that isn't a link, written under a .part name and renamed into place only if
// it is the pinned file. A copy that is already there is re-hashed in full on every start, replaced from the source if it differs, and
// left in place; folders of older pins are pruned. Nothing is deleted below a link.
#include "tests/npu/engine/engine.h"
#include "tests/npu/runtime/runtime_security.h"

#include <QString>
#include <QStringList>

#include <functional>

namespace sb::npu {

struct StagedModel {
    bool ok = false;
    QString error;          // a sentence for the person, when !ok
    bool stopped = false;   // Stop ended it
    LoadedModel model;      // the same model with `path` and `dir` pointing at the copy
};

// <machineNpuCacheRoot>/models/<vendor>   (`root` replaces the per-machine base in tests)
QString stagingRoot(const QString &vendor, const QString &root = {});
// The folder of one model's copy: its name is the model's id and the first 16 hex characters of the digest of every pinned file.
QString stagingDir(const QString &vendor, const LoadedModel &model, const QString &root = {});
StagedModel stageModel(SecurityHost *host, const QString &root, const QString &vendor, const LoadedModel &model,
                       const std::function<bool()> &cancelled = {});
// Chain check of the model's folder like the cache's: "" if fine. Run before every window.
QString verifyStagingFolder(SecurityHost *host, const QString &root, const QString &vendor, const LoadedModel &model);
// Removes folders under the vendor's staging folder that aren't any of `keepDirs` (older pins), never following a link.
int pruneStaging(const QString &root, const QString &vendor, const QStringList &keepDirs);
// Removes every copy of one vendor (Settings > Remove). Refuses, and says so, if Syntheon's folder, the npu-cache folder or the models
// folder is a link or the folders' permissions aren't what they should be.
bool removeStaging(SecurityHost *host, const QString &root, const QString &vendor, QString *error);

} // namespace sb::npu
